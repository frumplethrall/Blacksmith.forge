/*
 * Blacksmith/core/src/bs_core_display_inspect.m
 * Core Lane 6 (core_display, Layer 6.1): plain Objective-C (-std=c23 -fno-objc-arc).
 *
 * Owns MTLCaptureManager (.gputrace live capture), Option A texture inspection,
 * async written-texture NaN/Inf/All-Zero Nibbler probe ring, and PNG/PPM snapshot.
 */
#include "bs_core_display_internal.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "bs_bellows_lock.h"
#include "bs_bellows_os.h"
#include <stddef.h>
#include <stdint.h>

static_assert(MTLPixelFormatR8Unorm == 10u && MTLPixelFormatRGBA8Unorm == 70u &&
              MTLPixelFormatBGRA8Unorm == 80u && MTLPixelFormatRGB10A2Unorm == 90u &&
              MTLPixelFormatRG11B10Float == 92u && MTLPixelFormatRGB9E5Float == 93u &&
              MTLPixelFormatRGBA16Float == 115u && MTLPixelFormatRGBA32Float == 125u &&
              MTLPixelFormatDepth16Unorm == 250u && MTLPixelFormatDepth32Float == 252u &&
              MTLPixelFormatBC1_RGBA == 130u && MTLPixelFormatBC7_RGBAUnorm_sRGB == 153u,
              "bs_core_display_decode.c numeric MTLPixelFormat constants drifted");

#define DISP_ID_SLOT(raw) ((uint32_t)((raw) & 0xFFFFFFFFull))
#define DISP_ID_GEN(raw)  ((uint32_t)((raw) >> 32))

int core_disp_inspect_is_stopped(const bs_core_display_t *d) {
    if (!d) return 1;
    if (__atomic_load_n(&d->local_stop, __ATOMIC_ACQUIRE)) return 1;
    if (d->cfg.stop_flag && __atomic_load_n(d->cfg.stop_flag, __ATOMIC_ACQUIRE)) return 1;
    return 0;
}

int core_disp_inspect_capture_on(const bs_core_display_t *d) {
    return (d && d->nibbler && bs_nibbler_get_mode(d->nibbler) == BS_NIBBLER_CAPTURE) ? 1 : 0;
}

static bs_lock_t *disp_queue_lock(bs_core_display_t *d) {
    return d->cfg.queue_lock ? d->cfg.queue_lock : &d->local_queue_lock;
}

static id<MTLTexture> NS_RETURNS_RETAINED disp_resolve_inspect_tex(
    bs_core_display_t *d, bs_tex_id tex_id, uint8_t is_drawable) {
    if (!d) return nil;
    if (is_drawable) {
        id<MTLTexture> tex = nil;
        bs_lock_lock(&d->perf_lock);
        if (d->last_presented_tex) tex = [d->last_presented_tex retain];
        bs_lock_unlock(&d->perf_lock);
        if (tex) return tex;
        bs_lock_lock(&d->drawable_lock);
        if (d->cur_drawable) tex = [d->cur_drawable.texture retain];
        bs_lock_unlock(&d->drawable_lock);
        return tex;
    }
    return BS_TEX_ID_IS_VALID(tex_id) ? core_resource_copy_tex(d->res, tex_id) : nil;
}

static void disp_probe_clear_ring(core_disp_probe_slot_t *rs) {
    if (!rs) return;
    for (uint32_t i = 0u; i < rs->item_cnt && i < CORE_DISP_PROBE_BATCH_MAX; i++) {
        [rs->items[i].tex release];
        rs->items[i].tex = nil;
    }
    rs->item_cnt    = 0u;
    rs->pending_val = 0ull;
}

void core_disp_inspect_init(bs_core_display_t *d) {
    if (!d) return;
    (void)bs_mem_zero(NULL, &d->inspect, sizeof(d->inspect));
    d->inspect.probe_lock = (bs_lock_t)BS_LOCK_INIT;
}

void core_disp_inspect_destroy(bs_core_display_t *d) {
    if (!d) return;
    core_display_drain_probe(d, 1);
    core_disp_inspect_t *ext = &d->inspect;
    uint64_t done_sig = ext->probe_ev ? ext->probe_ev.signaledValue : UINT64_MAX;
    uint64_t ret_ser  = d->sync ? bs_core_sync_get_contract_v1()->submitted_serial(d->sync) : 0ull;
    @autoreleasepool {
        for (uint32_t r = 0u; r < CORE_DISP_PROBE_RING_SLOTS; r++) {
            int busy = (ext->ring[r].pending_val > done_sig) ? 1 : 0;
            disp_probe_clear_ring(&ext->ring[r]);
            if (ext->ring[r].buf) {
                if (busy && d->res) {
                    core_resource_mem_free_mtl_buf(d->res, ext->ring[r].buf, 0);
                    core_resource_retire_obj(d->res, ext->ring[r].buf, BS_CORE_SLOT_BUFFER,
                                             0u, 0u, ret_ser);
                } else {
                    core_resource_mem_free_mtl_buf(d->res, ext->ring[r].buf, 1);
                }
                [ext->ring[r].buf release];
                ext->ring[r].buf     = nil;
                ext->ring[r].buf_cap = 0ull;
            }
            if (busy && d->res) {
                if (ext->ring[r].cb) {
                    core_resource_retire_obj(d->res, ext->ring[r].cb, BS_CORE_SLOT_BUFFER,
                                             0u, 0u, ret_ser);
                }
                if (ext->ring[r].alloc) {
                    core_resource_retire_obj(d->res, ext->ring[r].alloc, BS_CORE_SLOT_BUFFER,
                                             0u, 0u, ret_ser);
                }
            }
            [ext->ring[r].cb release];
            [ext->ring[r].alloc release];
            ext->ring[r].cb    = nil;
            ext->ring[r].alloc = nil;
        }
        [ext->probe_ev release];
        ext->probe_ev = nil;
    }
}

int core_disp_vt_capture_begin(bs_core_display_t *d, const char *gputrace_path) {
    if (!d || !d->device || !gputrace_path || gputrace_path[0] == '\0') return BS_CORE_ERR_INVALID;
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&d->inspect.capture_active, &expected, 1u, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return BS_CORE_ERR_INVALID;
    }
    @autoreleasepool {
        MTLCaptureManager *mgr = [MTLCaptureManager sharedCaptureManager];
        if (!mgr || ![mgr supportsDestination:MTLCaptureDestinationGPUTraceDocument]) {
            __atomic_store_n(&d->inspect.capture_active, 0u, __ATOMIC_RELEASE);
            return BS_CORE_ERR_DEVICE;
        }
        NSString *nsPath = [NSString stringWithUTF8String:gputrace_path];
        if (!nsPath) {
            __atomic_store_n(&d->inspect.capture_active, 0u, __ATOMIC_RELEASE);
            return BS_CORE_ERR_INVALID;
        }
        (void)bs_os_remove_tree(gputrace_path);
        MTLCaptureDescriptor *desc = [[MTLCaptureDescriptor alloc] init];
        if (!desc) {
            __atomic_store_n(&d->inspect.capture_active, 0u, __ATOMIC_RELEASE);
            return BS_CORE_ERR_DEVICE;
        }
        desc.captureObject = d->device;
        desc.destination   = MTLCaptureDestinationGPUTraceDocument;
        desc.outputURL     = [NSURL fileURLWithPath:nsPath];
        NSError *err = nil;
        BOOL started = [mgr startCaptureWithDescriptor:desc error:&err];
        [desc release];
        if (!started) {
            __atomic_store_n(&d->inspect.capture_active, 0u, __ATOMIC_RELEASE);
            bs_nibbler_fault(d->nibbler, "core.display", BS_NIB_LEVEL_ERROR,
                             "capture_begin_fail", __func__, 0u, 0u,
                             BS_NIB_FMT_I32, "err_code", err ? (uint32_t)err.code : 0u);
            return BS_CORE_ERR_DEVICE;
        }
        return BS_CORE_OK;
    }
}

int core_disp_vt_capture_end(bs_core_display_t *d) {
    if (!d) return BS_CORE_ERR_INVALID;
    if (__atomic_exchange_n(&d->inspect.capture_active, 0u, __ATOMIC_ACQ_REL) == 0u) return BS_CORE_OK;
    @autoreleasepool {
        MTLCaptureManager *mgr = [MTLCaptureManager sharedCaptureManager];
        if (mgr && mgr.isCapturing) [mgr stopCapture];
    }
    return BS_CORE_OK;
}

int core_disp_vt_inspect_texture(bs_core_display_t *d, bs_tex_id tex_id, uint8_t is_drawable,
                                 uint32_t mip_level, uint32_t slice_or_z,
                                 bs_core_tex_stats_t *out_stats) {
    if (!d || !out_stats) return BS_CORE_ERR_INVALID;
    (void)bs_mem_zero(NULL, out_stats, sizeof(*out_stats));
    id<MTLTexture> tex = disp_resolve_inspect_tex(d, tex_id, is_drawable);
    if (!tex) return BS_CORE_ERR_INVALID;

    out_stats->width        = (uint32_t)tex.width;
    out_stats->height       = (uint32_t)tex.height;
    out_stats->depth        = (uint32_t)tex.depth;
    out_stats->array_layers = (uint32_t)tex.arrayLength;
    out_stats->mip_levels   = (uint32_t)tex.mipmapLevelCount;
    out_stats->texture_type = (uint32_t)tex.textureType;
    out_stats->pixel_format = (uint32_t)tex.pixelFormat;

    if (tex.storageMode == MTLStorageModeMemoryless || tex.sampleCount > 1u ||
        tex.textureType == MTLTextureTypeTextureBuffer) {
        [tex release];
        return BS_CORE_OK;
    }
    const core_disp_fmt_entry_t *fe =
        core_disp_lookup_fmt((uint32_t)tex.pixelFormat, tex.textureType == MTLTextureType3D ? 1 : 0);
    if (!fe) {
        [tex release];
        return BS_CORE_OK;
    }

    uint32_t mip    = (mip_level < out_stats->mip_levels) ? mip_level : (out_stats->mip_levels - 1u);
    uint32_t mw     = (out_stats->width  >> mip) ? (out_stats->width  >> mip) : 1u;
    uint32_t mh     = (out_stats->height >> mip) ? (out_stats->height >> mip) : 1u;
    uint32_t max_sl = core_resource_tex_slice_count(tex, mip);
    uint32_t csl    = (slice_or_z < max_sl) ? slice_or_z : (max_sl - 1u);

    core_disp_region_plan_t plan = { 0 };
    core_disp_plan_region(mw, mh, fe, CORE_DISP_INSPECT_GRID, &plan);
    uint32_t cells = plan.nx * plan.ny;
    uint64_t alloc_bytes = (uint64_t)plan.bytes * (uint64_t)cells;
    if (plan.bytes == 0u || alloc_bytes == 0ull || alloc_bytes > (uint64_t)UINT32_MAX) {
        [tex release];
        return BS_CORE_ERR_INVALID;
    }
    uint8_t *cpu = (uint8_t *)bs_mem_host_alloc(NULL, alloc_bytes, 16u);
    if (!cpu) {
        [tex release];
        return BS_CORE_ERR_DEVICE;
    }

    bs_core_cmd_tex_rb_region_t reg = { 0 };
    reg.slice     = (tex.textureType == MTLTextureType3D) ? 0u : csl;
    reg.mip_level = mip;
    reg.z_origin  = (tex.textureType == MTLTextureType3D) ? csl : 0u;
    reg.w         = plan.rw;
    reg.h         = plan.rh;
    reg.bpr       = plan.bpr;

    int rc = BS_CORE_OK;
    for (uint32_t k = 0u; k < cells && rc == BS_CORE_OK; k++) {
        uint8_t *cell = cpu + (size_t)k * (size_t)plan.bytes;
        reg.x_origin = plan.xo + (k % plan.nx) * plan.step_x;
        reg.y_origin = plan.yo + (k / plan.nx) * plan.step_y;
        rc = core_cmd_enc_readback_cpu_tex_region(d->cmd, tex, &reg, cell, plan.bytes);
        if (rc == BS_CORE_OK && core_disp_cell_has_data(cell, &plan, fe->unit_bytes)) {
            out_stats->regions_nonzero++;
        }
    }
    if (rc == BS_CORE_OK) {
        out_stats->format_known    = 1u;
        out_stats->regions_sampled = cells;
        if (fe->dec) core_disp_accumulate_tex_stats(cpu, plan.rw, plan.rh * cells, plan.bpr, fe, out_stats);
        else         core_disp_accumulate_bc_stats(cpu, plan.ux, plan.uy * cells, plan.bpr, fe->unit_bytes, out_stats);
    } else {
        out_stats->regions_nonzero = 0u;
    }
    bs_mem_host_free(NULL, cpu);
    [tex release];
    return rc;
}

static uint32_t disp_pack_sanity_det(uint64_t bad_cnt, uint64_t total_cnt,
                                     uint32_t tex_type, uint32_t mtl_fmt, int is_present) {
    uint32_t pct = (total_cnt > 0ull) ? (uint32_t)((bad_cnt * 100ull + total_cnt - 1ull) / total_cnt) : 0u;
    if (pct > 100u) pct = 100u;
    uint32_t tk = core_resource_map_mtl_tex_kind((MTLTextureType)tex_type);
    return ((pct & 0x7Fu) << 24) | ((tk & 0xFu) << 20) | ((mtl_fmt & 0xFFFu) << 8) | (is_present ? 1u : 0u);
}

static void disp_probe_analyze_item(bs_core_display_t *d, const core_disp_probe_item_t *it,
                                    const uint8_t *base) {
    static const char *const kProbeFn = "core_disp_inspect_probe_written_tex";
    bs_core_tex_stats_t st;
    (void)bs_mem_zero(NULL, &st, sizeof(st));
    st.texture_type = it->tex_type;
    st.pixel_format = it->pixel_format;
    const uint8_t *src = base + it->buf_off;
    uint32_t cells = (it->plan.nx * it->plan.ny) ? (it->plan.nx * it->plan.ny) : 1u;
    if (it->fe->dec) core_disp_accumulate_tex_stats(src, it->plan.rw, it->plan.rh * cells, it->plan.bpr, it->fe, &st);
    else             core_disp_accumulate_bc_stats(src, it->plan.ux, it->plan.uy * cells, it->plan.bpr, it->fe->unit_bytes, &st);
    if (st.sampled_texels == 0u) return;

    if (st.nan_texels > 0u) {
        uint32_t det = disp_pack_sanity_det(st.nan_texels, st.sampled_texels,
                                            st.texture_type, st.pixel_format, it->is_present);
        core_cmd_diag_report(d->nibbler, NULL, BS_CORE_CONTRACT_OUTPUT_NAN,
                             it->slot, it->gen, det, kProbeFn);
    }
    if (st.inf_texels > 0u) {
        uint32_t det = disp_pack_sanity_det(st.inf_texels, st.sampled_texels,
                                            st.texture_type, st.pixel_format, it->is_present);
        core_cmd_diag_report(d->nibbler, NULL, BS_CORE_CONTRACT_OUTPUT_INF,
                             it->slot, it->gen, det, kProbeFn);
    }
    int is_all_zero = (st.nan_texels == 0u && st.inf_texels == 0u &&
                       st.zero_texels == st.sampled_texels) ? 1 : 0;
    if (it->is_present) {
        if (is_all_zero) {
            d->inspect.present_zero_streak++;
            if (d->inspect.present_zero_streak >= 2u) {
                uint32_t det = disp_pack_sanity_det(st.zero_texels, st.sampled_texels,
                                                    st.texture_type, st.pixel_format, 1);
                core_cmd_diag_report(d->nibbler, NULL, BS_CORE_CONTRACT_OUTPUT_ALL_ZERO,
                                     it->slot, it->gen, det, kProbeFn);
            }
        } else {
            d->inspect.present_zero_streak = 0u;
        }
    } else if (is_all_zero && st.sampled_texels >= 64u) {
        uint32_t det = disp_pack_sanity_det(st.zero_texels, st.sampled_texels,
                                            st.texture_type, st.pixel_format, 0);
        core_cmd_diag_report(d->nibbler, NULL, BS_CORE_CONTRACT_OUTPUT_ALL_ZERO,
                             it->slot, it->gen, det, kProbeFn);
    }
}

static void disp_probe_consume_ready_locked(bs_core_display_t *d) {
    core_disp_inspect_t *ext = &d->inspect;
    if (!ext->probe_ev || __atomic_load_n(&ext->active_mask, __ATOMIC_ACQUIRE) == 0u) return;
    uint64_t done = ext->probe_ev.signaledValue;
    int cap_on = core_disp_inspect_capture_on(d);
    for (uint32_t r = 0u; r < CORE_DISP_PROBE_RING_SLOTS; r++) {
        core_disp_probe_slot_t *rs = &ext->ring[r];
        if (rs->pending_val == 0ull || done < rs->pending_val) continue;
        const uint8_t *base = rs->buf ? (const uint8_t *)core_resource_buf_contents(rs->buf) : NULL;
        if (base && cap_on) {
            for (uint32_t i = 0u; i < rs->item_cnt && i < CORE_DISP_PROBE_BATCH_MAX; i++) {
                disp_probe_analyze_item(d, &rs->items[i], base);
            }
        }
        disp_probe_clear_ring(rs);
        __atomic_fetch_and(&ext->active_mask, ~(1u << r), __ATOMIC_RELEASE);
    }
}

static int disp_probe_plan_target(bs_core_display_t *d, bs_tex_id tex_id, uint8_t is_present,
                                  uint64_t *io_off, core_disp_probe_item_t *out) {
    id<MTLTexture> tex = disp_resolve_inspect_tex(d, tex_id, is_present);
    id<MTLHeap> heap = tex ? tex.heap : nil;
    if (!tex || tex.storageMode == MTLStorageModeMemoryless || tex.sampleCount > 1u ||
        tex.textureType == MTLTextureTypeTextureBuffer || tex.width == 0u || tex.height == 0u ||
        (heap != nil && (heap.type == MTLHeapTypePlacement || [tex isAliasable]))) {
        [tex release];
        return 0;
    }
    const core_disp_fmt_entry_t *fe =
        core_disp_lookup_fmt((uint32_t)tex.pixelFormat, tex.textureType == MTLTextureType3D ? 1 : 0);
    if (!fe) {
        [tex release];
        return 0;
    }
    core_disp_region_plan_t plan = { 0 };
    core_disp_plan_region((uint32_t)tex.width, (uint32_t)tex.height, fe, CORE_DISP_PROBE_GRID, &plan);
    uint32_t cells = (plan.nx * plan.ny) ? (plan.nx * plan.ny) : 1u;
    uint64_t total_item_bytes = (uint64_t)plan.bytes * (uint64_t)cells;
    uint64_t off = (*io_off + 255ull) & ~255ull;
    if (total_item_bytes == 0ull || off + total_item_bytes > UINT32_MAX) {
        [tex release];
        return 0;
    }
    out->tex          = tex; /* transfers +1 */
    out->fe           = fe;
    out->plan         = plan;
    out->slot         = is_present ? 0u : DISP_ID_SLOT(tex_id.raw);
    out->gen          = is_present ? 0u : DISP_ID_GEN(tex_id.raw);
    out->buf_off      = (uint32_t)off;
    out->slice        = (tex.textureType == MTLTextureType3D && tex.depth > 1u)
                            ? (uint32_t)(tex.depth / 2u) : 0u;
    out->tex_type     = (uint32_t)tex.textureType;
    out->pixel_format = (uint32_t)tex.pixelFormat;
    out->is_present   = is_present;
    *io_off           = off + total_item_bytes;
    return 1;
}

static int disp_probe_ensure_ring_slot(bs_core_display_t *d, core_disp_probe_slot_t *rs,
                                       uint64_t need_bytes) {
    core_disp_inspect_t *ext = &d->inspect;
    if (!d->device || !d->res || need_bytes == 0ull) return 0;
    if (!ext->probe_ev) {
        ext->probe_ev = [d->device newSharedEvent];
        if (!ext->probe_ev) return 0;
    }
    if (!rs->alloc) {
        rs->alloc = [d->device newCommandAllocator];
        if (!rs->alloc) return 0;
    }
    if (!rs->cb) {
        rs->cb = [d->device newCommandBuffer];
        if (!rs->cb) return 0;
    }
    if (!rs->buf || rs->buf_cap < need_bytes) {
        uint64_t alloc_sz = (need_bytes + 65535ull) & ~65535ull;
        id<MTLBuffer> nb = core_resource_mem_alloc_mtl_buf(d->res, alloc_sz, MTLResourceStorageModeShared, 1);
        if (!nb) return 0;
        if (rs->buf) {
            core_resource_mem_free_mtl_buf(d->res, rs->buf, 1);
            [rs->buf release];
        }
        rs->buf     = nb; /* transfers +1 */
        rs->buf_cap = alloc_sz;
    }
    return 1;
}

static void disp_probe_encode_and_commit(bs_core_display_t *d, uint32_t ridx, uint64_t total_bytes) {
    core_disp_inspect_t *ext   = &d->inspect;
    core_disp_probe_slot_t *rs = &ext->ring[ridx];
    if (!disp_probe_ensure_ring_slot(d, rs, total_bytes)) {
        bs_nibbler_fault(d->nibbler, "core.display", BS_NIB_LEVEL_WARN,
                         "probe_ring_alloc_fail", __func__, ridx, 0u,
                         BS_NIB_FMT_U32, "bytes", (uint32_t)total_bytes);
        disp_probe_clear_ring(rs);
        return;
    }
    [rs->alloc reset];
    [rs->cb beginCommandBufferWithAllocator:rs->alloc];
    id<MTL4ComputeCommandEncoder> enc = [rs->cb computeCommandEncoder];
    if (!enc) {
        bs_nibbler_fault(d->nibbler, "core.display", BS_NIB_LEVEL_WARN,
                         "probe_enc_open_fail", __func__, ridx, rs->item_cnt,
                         BS_NIB_FMT_U32, "items", rs->item_cnt);
        [rs->cb endCommandBuffer];
        disp_probe_clear_ring(rs);
        return;
    }
    [enc barrierAfterQueueStages:(MTLStageFragment | MTLStageDispatch | MTLStageBlit)
                    beforeStages:MTLStageBlit
               visibilityOptions:MTL4VisibilityOptionDevice];
    for (uint32_t i = 0u; i < rs->item_cnt; i++) {
        const core_disp_probe_item_t *it = &rs->items[i];
        int is_1d = (it->tex.textureType == MTLTextureType1D ||
                     it->tex.textureType == MTLTextureType1DArray);
        NSUInteger dst_bpr = is_1d ? 0u : (NSUInteger)it->plan.bpr;
        NSUInteger dst_bpi = (it->tex.textureType == MTLTextureType3D)
                                 ? ((NSUInteger)it->plan.bpr * (NSUInteger)it->plan.rh) : 0u;
        NSUInteger slc     = (it->tex.textureType == MTLTextureType3D) ? 0u : (NSUInteger)it->slice;
        NSUInteger z_org   = (it->tex.textureType == MTLTextureType3D) ? (NSUInteger)it->slice : 0u;
        uint32_t cells = (it->plan.nx * it->plan.ny) ? (it->plan.nx * it->plan.ny) : 1u;
        for (uint32_t k = 0u; k < cells; k++) {
            uint32_t cx = it->plan.xo + (k % it->plan.nx) * it->plan.step_x;
            uint32_t cy = it->plan.yo + (k / it->plan.nx) * it->plan.step_y;
            NSUInteger dst_off = (NSUInteger)it->buf_off + (NSUInteger)k * (NSUInteger)it->plan.bytes;
            [enc copyFromTexture:it->tex sourceSlice:slc sourceLevel:0
                    sourceOrigin:MTLOriginMake(cx, cy, z_org)
                      sourceSize:MTLSizeMake(it->plan.rw, it->plan.rh, 1)
                        toBuffer:rs->buf destinationOffset:dst_off
          destinationBytesPerRow:dst_bpr destinationBytesPerImage:dst_bpi];
        }
    }
    [enc endEncoding];
    [rs->cb endCommandBuffer];

    core_resource_commit_residency_if_dirty(d->res);
    uint64_t target_val = ++ext->probe_seq;
    rs->pending_val     = target_val;
    __atomic_fetch_or(&ext->active_mask, (1u << ridx), __ATOMIC_RELEASE);

    id<MTL4CommandBuffer> cb = rs->cb;
    bs_lock_t *qlk = disp_queue_lock(d);
    bs_lock_lock(qlk);
    [d->queue commit:&cb count:1];
    [d->queue signalEvent:ext->probe_ev value:target_val];
    bs_lock_unlock(qlk);
}

void core_disp_inspect_poll_probe(bs_core_display_t *d) {
    if (__builtin_expect(!d || __atomic_load_n(&d->inspect.active_mask, __ATOMIC_ACQUIRE) == 0u, 1)) {
        return;
    }
    core_disp_inspect_t *ext = &d->inspect;
    if (!bs_lock_trylock(&ext->probe_lock)) return;
    if (!ext->draining) {
        @autoreleasepool {
            disp_probe_consume_ready_locked(d);
        }
    }
    bs_lock_unlock(&ext->probe_lock);
}

void core_display_drain_probe(bs_core_display_t *d, int wait_ready) {
    if (!d) return;
    core_disp_inspect_t *ext = &d->inspect;
    bs_lock_lock(&ext->probe_lock);
    ext->draining++;
    uint64_t max_val = 0ull;
    for (uint32_t r = 0u; r < CORE_DISP_PROBE_RING_SLOTS; r++) {
        if (ext->ring[r].pending_val > max_val) max_val = ext->ring[r].pending_val;
    }
    id<MTLSharedEvent> ev = ext->probe_ev ? [ext->probe_ev retain] : nil;
    bs_lock_unlock(&ext->probe_lock);

    if (wait_ready && ev && max_val > 0ull) {
        (void)core_sync_wait_shared_event(ev,
                                          d->sync ? core_sync_event_listener(d->sync) : nil,
                                          max_val, 2000u, NULL);
    }
    [ev release];

    bs_lock_lock(&ext->probe_lock);
    @autoreleasepool {
        disp_probe_consume_ready_locked(d);
    }
    if (ext->draining > 0u) ext->draining--;
    bs_lock_unlock(&ext->probe_lock);
}

void core_disp_inspect_probe_written_tex(bs_core_display_t *d) {
    if (!d || !d->device || !d->queue || !core_disp_inspect_capture_on(d) ||
        core_disp_inspect_is_stopped(d)) {
        return;
    }
    core_disp_inspect_t *ext = &d->inspect;
    if (!bs_lock_trylock(&ext->probe_lock)) return;
    if (ext->draining) {
        bs_lock_unlock(&ext->probe_lock);
        return;
    }
    @autoreleasepool {
        disp_probe_consume_ready_locked(d);
        uint32_t ridx = CORE_DISP_PROBE_RING_SLOTS;
        for (uint32_t r = 0u; r < CORE_DISP_PROBE_RING_SLOTS; r++) {
            if (ext->ring[r].pending_val == 0ull) { ridx = r; break; }
        }
        if (ridx < CORE_DISP_PROBE_RING_SLOTS) {
            core_disp_probe_slot_t *rs = &ext->ring[ridx];
            rs->item_cnt = 0u;
            uint64_t total_bytes = 0ull;
            uint32_t step = ext->probe_step++;
            bs_tex_id zero_tid = { 0ull };
            if ((step & 3u) == 0u &&
                disp_probe_plan_target(d, zero_tid, 1u, &total_bytes, &rs->items[rs->item_cnt])) {
                rs->item_cnt++;
            }
            uint64_t first_raw = 0ull;
            for (uint32_t k = 0u; k < 2u && rs->item_cnt < CORE_DISP_PROBE_BATCH_MAX; k++) {
                bs_tex_id tid = { 0ull };
                if (!core_resource_next_written_tex(d->res, &ext->probe_cursor, &tid)) break;
                if (k == 0u) first_raw = tid.raw;
                else if (tid.raw == first_raw) break;
                if (disp_probe_plan_target(d, tid, 0u, &total_bytes, &rs->items[rs->item_cnt])) {
                    rs->item_cnt++;
                }
            }
            if (rs->item_cnt > 0u) {
                disp_probe_encode_and_commit(d, ridx, total_bytes);
            }
        }
    }
    bs_lock_unlock(&ext->probe_lock);
}

int core_disp_inspect_write_mtl_tex(bs_core_display_t *d, id<MTLTexture> tex, const char *out_path) {
    if (!d || !tex || !out_path || out_path[0] == '\0') {
        uint32_t mask = (d ? 1u : 0u) | (tex ? 2u : 0u) | ((out_path && out_path[0] != '\0') ? 4u : 0u);
        bs_nibbler_fault(d ? d->nibbler : NULL, "core.display", BS_NIB_LEVEL_ERROR,
                         "snap_invalid_args", __func__, 0u, 0u,
                         BS_NIB_FMT_HEX, "arg_mask", mask);
        return BS_CORE_ERR_INVALID;
    }
    if (tex.storageMode == MTLStorageModeMemoryless || tex.sampleCount > 1u ||
        tex.textureType == MTLTextureTypeTextureBuffer) {
        bs_nibbler_fault(d->nibbler, "core.display", BS_NIB_LEVEL_ERROR,
                         "snap_unsupported_tex", __func__,
                         (uint32_t)tex.storageMode, (uint32_t)tex.sampleCount,
                         BS_NIB_FMT_U32, "tex_type", (uint32_t)tex.textureType);
        return BS_CORE_ERR_INVALID;
    }
    const core_disp_fmt_entry_t *fe =
        core_disp_lookup_fmt((uint32_t)tex.pixelFormat, tex.textureType == MTLTextureType3D ? 1 : 0);
    if (!fe || !fe->dec || fe->block_dim != 1u) {
        bs_nibbler_fault(d->nibbler, "core.display", BS_NIB_LEVEL_ERROR,
                         "snap_unsupported_fmt", __func__, 0u, 0u,
                         BS_NIB_FMT_U32, "mtl_fmt", (uint32_t)tex.pixelFormat);
        return BS_CORE_ERR_INVALID;
    }
    uint32_t w = (uint32_t)tex.width, h = (uint32_t)tex.height;
    if (w == 0u || h == 0u) {
        bs_nibbler_fault(d->nibbler, "core.display", BS_NIB_LEVEL_ERROR,
                         "snap_zero_extent", __func__, w, h,
                         BS_NIB_FMT_U16_PAIR, "dims", ((w & 0xFFFFu) << 16) | (h & 0xFFFFu));
        return BS_CORE_ERR_INVALID;
    }
    uint64_t bpr64       = (((uint64_t)w * (uint64_t)fe->unit_bytes) + 255ull) & ~255ull;
    uint64_t total_bytes = bpr64 * (uint64_t)h;
    if (bpr64 == 0ull || bpr64 > (uint64_t)UINT32_MAX ||
        total_bytes == 0ull || total_bytes > (uint64_t)UINT32_MAX) {
        bs_nibbler_fault(d->nibbler, "core.display", BS_NIB_LEVEL_ERROR,
                         "snap_size_overflow", __func__, w, h,
                         BS_NIB_FMT_U32, "bpr", (uint32_t)bpr64);
        return BS_CORE_ERR_INVALID;
    }
    uint32_t bpr = (uint32_t)bpr64;

    if (d->sync) {
        uint64_t done_n = bs_core_sync_get_contract_v1()->wait_idle(d->sync, 5000u);
        if (d->cfg.stat_last_done_n) {
            __atomic_store_n(d->cfg.stat_last_done_n, done_n, __ATOMIC_RELAXED);
        }
        core_resource_reap_retired(d->res, done_n);
        core_resource_commit_residency_if_dirty(d->res);
    }
    int rc = BS_CORE_OK;
    @autoreleasepool {
        uint8_t *raw = (uint8_t *)bs_mem_host_alloc(NULL, total_bytes, 16u);
        if (!raw) {
            bs_nibbler_fault(d->nibbler, "core.display", BS_NIB_LEVEL_ERROR,
                             "snap_host_alloc_fail", __func__, w, h,
                             BS_NIB_FMT_U32, "bytes", (uint32_t)total_bytes);
            return BS_CORE_ERR_DEVICE;
        }
        bs_core_cmd_tex_rb_region_t reg = { .w = w, .h = h, .bpr = bpr };
        rc = core_cmd_enc_readback_cpu_tex_region(d->cmd, tex, &reg, raw, (uint32_t)total_bytes);
        if (rc != BS_CORE_OK) {
            bs_nibbler_fault(d->nibbler, "core.display", BS_NIB_LEVEL_ERROR,
                             "snap_gpu_readback_fail", __func__, w, h,
                             BS_NIB_FMT_I32, "rc", (uint32_t)rc);
        } else {
            rc = core_disp_write_image_file(d->nibbler, out_path, raw, w, h, bpr, fe);
        }
        bs_mem_host_free(NULL, raw);
    }
    return rc;
}

int core_disp_vt_snapshot_texture(bs_core_display_t *d, bs_tex_id tex_id, uint8_t is_drawable,
                                  const char *out_path) {
    if (!d || !out_path || out_path[0] == '\0') {
        bs_nibbler_fault(d ? d->nibbler : NULL, "core.display", BS_NIB_LEVEL_ERROR,
                         "snapshot_invalid_args", __func__,
                         (uint32_t)(tex_id.raw & 0xFFFFFFFFull),
                         (uint32_t)(tex_id.raw >> 32), BS_NIB_FMT_U32, "drawable", is_drawable);
        return BS_CORE_ERR_INVALID;
    }
    int rc = BS_CORE_ERR_INVALID;
    @autoreleasepool {
        id<MTLTexture> tex = disp_resolve_inspect_tex(d, tex_id, is_drawable);
        if (!tex) {
            bs_nibbler_fault(d->nibbler, "core.display", BS_NIB_LEVEL_ERROR,
                             "snapshot_unresolved_tex", __func__,
                             (uint32_t)(tex_id.raw & 0xFFFFFFFFull),
                             (uint32_t)(tex_id.raw >> 32), BS_NIB_FMT_U32, "drawable", is_drawable);
            return BS_CORE_ERR_INVALID;
        }
        rc = core_disp_inspect_write_mtl_tex(d, tex, out_path);
        [tex release];
    }
    return rc;
}
