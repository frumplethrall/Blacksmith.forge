/*
 * Blacksmith/core/src/bs_core_display_flip.m
 * Core Lane 6 (core_display, Layer 6.2): plain Objective-C (-std=c23 -fno-objc-arc).
 *
 * Owns CAMetalLayer configuration, 8-chamber IOSurface/private flip magazine,
 * opaque-alpha copy kernels, latest-wins async chaingun presenter, overlay channel
 * pumping, live perf ring telemetry, and refcounted C23 callback lifetime gate.
 */
#include "bs_core_display_internal.h"
#include "bs_bellows_os.h"

#include <CoreGraphics/CoreGraphics.h>
#include <IOSurface/IOSurface.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <dispatch/dispatch.h>
#include "bs_bellows_lock.h"
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* ============================================================================
 * Refcounted Async Callback Gate & Inflight Waitword
 * ============================================================================ */

core_disp_cb_gate_t *core_disp_cb_gate_create(bs_core_display_t *d) {
    core_disp_cb_gate_t *g = (core_disp_cb_gate_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*g));
    if (!g) return NULL;
    g->lock   = (bs_lock_t)BS_LOCK_INIT;
    g->refcnt = 1;
    g->disp   = d;
    return g;
}

void core_disp_cb_gate_retain(core_disp_cb_gate_t *gate) {
    if (gate) (void)__atomic_fetch_add(&gate->refcnt, 1, __ATOMIC_RELAXED);
}

void core_disp_cb_gate_release(core_disp_cb_gate_t *gate) {
    if (gate && __atomic_fetch_sub(&gate->refcnt, 1, __ATOMIC_ACQ_REL) == 1) {
        bs_mem_host_free(NULL, gate);
    }
}

void core_disp_cb_gate_close(core_disp_cb_gate_t *gate) {
    if (!gate) return;
    bs_lock_lock(&gate->lock);
    gate->stopped = 1;
    gate->disp    = NULL;
    bs_lock_unlock(&gate->lock);
}

void core_disp_inflight_dec(bs_core_display_t *d) {
    if (!d) return;
    uint32_t cur = __atomic_load_n(&d->present_inflight, __ATOMIC_ACQUIRE);
    while (cur > 0u) {
        if (__atomic_compare_exchange_n(&d->present_inflight, &cur, cur - 1u, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            if (cur == 1u) bs_waitword_wake_all(&d->inflight_ww);
            return;
        }
    }
}

static int disp_inflight_zero_pred(void *p) {
    const bs_core_display_t *d = (const bs_core_display_t *)p;
    return (__atomic_load_n(&d->present_inflight, __ATOMIC_ACQUIRE) == 0u) ? 1 : 0;
}

static void disp_wait_inflight_zero(bs_core_display_t *d, uint32_t timeout_ms) {
    if (d) (void)bs_waitword_wait(&d->inflight_ww, disp_inflight_zero_pred, d, timeout_ms);
}

static void disp_eject_latest(bs_core_display_t *d) {
    if (!d) return;
    if (d->cb_gate) bs_lock_lock(&d->cb_gate->lock);
    int32_t prev = __atomic_exchange_n(&d->latest_ready_idx, -1, __ATOMIC_ACQ_REL);
    if (prev >= 0 && prev < (int32_t)CORE_DISP_FLIP_MAG_SLOTS) {
        __atomic_store_n(&d->flip_busy[prev], 0u, __ATOMIC_RELEASE);
        core_disp_inflight_dec(d);
    }
    if (d->cb_gate) bs_lock_unlock(&d->cb_gate->lock);
}

static void disp_set_last_presented_tex(bs_core_display_t *d, id<MTLTexture> tex) {
    if (!d) return;
    id<MTLTexture> next = tex ? [tex retain] : nil;
    bs_lock_lock(&d->perf_lock);
    id<MTLTexture> old    = d->last_presented_tex;
    d->last_presented_tex = next;
    bs_lock_unlock(&d->perf_lock);
    [old release];
}

/* ============================================================================
 * CAMetalLayer Helpers & Opaque-Alpha Compute Copy
 * ============================================================================ */

static int disp_layer_supports_fmt(MTLPixelFormat fmt) {
    return (fmt == MTLPixelFormatBGRA8Unorm ||
            fmt == MTLPixelFormatBGRA8Unorm_sRGB ||
            fmt == MTLPixelFormatRGBA16Float);
}

static void disp_layer_apply_fmt(CAMetalLayer *mlayer, MTLPixelFormat mf) {
    if (!mlayer || !disp_layer_supports_fmt(mf) || mlayer.pixelFormat == mf) return;
    mlayer.pixelFormat = mf;
    if (mf == MTLPixelFormatRGBA16Float) {
        mlayer.wantsExtendedDynamicRangeContent = YES;
        CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearSRGB);
        if (cs) {
            mlayer.colorspace = cs;
            CGColorSpaceRelease(cs);
        }
    } else {
        mlayer.wantsExtendedDynamicRangeContent = NO;
        mlayer.colorspace = NULL;
    }
}

static int disp_fmts_same_channel_order(MTLPixelFormat a, MTLPixelFormat b) {
    if (a == b) return 1;
    if ((a == MTLPixelFormatBGRA8Unorm && b == MTLPixelFormatBGRA8Unorm_sRGB) ||
        (a == MTLPixelFormatBGRA8Unorm_sRGB && b == MTLPixelFormatBGRA8Unorm)) {
        return 1;
    }
    if ((a == MTLPixelFormatRGBA8Unorm && b == MTLPixelFormatRGBA8Unorm_sRGB) ||
        (a == MTLPixelFormatRGBA8Unorm_sRGB && b == MTLPixelFormatRGBA8Unorm)) {
        return 1;
    }
    return 0;
}

static id<MTLTexture> NS_RETURNS_RETAINED disp_copy_match_fmt(id<MTLTexture> src,
                                                              MTLPixelFormat dst_fmt) {
    if (!src) return nil;
    if (src.pixelFormat == dst_fmt) return [src retain];
    if (disp_fmts_same_channel_order(src.pixelFormat, dst_fmt) &&
        (src.usage & MTLTextureUsagePixelFormatView) != 0) {
        return [src newTextureViewWithPixelFormat:dst_fmt];
    }
    return nil;
}

id<CAMetalDrawable> NS_RETURNS_NOT_RETAINED core_disp_next_drawable(bs_core_display_t *d,
                                                                    CAMetalLayer *mlayer,
                                                                    const char *op) {
    if (!mlayer) return nil;
    uint64_t t0 = (d && d->nibbler) ? bs_nibbler_station_begin(d->nibbler) : 0ull;
    id<CAMetalDrawable> dr = [mlayer nextDrawable];
    if (__builtin_expect(t0 != 0ull, 0)) {
        bs_nibbler_station_end(d->nibbler, "core.contract", "drawable_wait", 4000u, t0, 0u, 0u, op);
    }
    return dr;
}

static void disp_iosurf_fmt_info(MTLPixelFormat src_fmt, MTLPixelFormat *out_mtl_fmt,
                                 uint8_t *out_edr) {
    if (src_fmt == MTLPixelFormatRGBA16Float) {
        *out_mtl_fmt = MTLPixelFormatRGBA16Float;
        *out_edr     = 1u;
    } else if (src_fmt == MTLPixelFormatRGBA8Unorm || src_fmt == MTLPixelFormatRGBA8Unorm_sRGB) {
        *out_mtl_fmt = MTLPixelFormatRGBA8Unorm;
        *out_edr     = 0u;
    } else {
        *out_mtl_fmt = MTLPixelFormatBGRA8Unorm;
        *out_edr     = 0u;
    }
}

static void disp_ensure_opaque_copy(bs_core_display_t *d) {
    if (!d || !d->device || d->opaque_copy_init) return;
    d->opaque_copy_init = 1u;
    NSError *err = nil;
    id<MTLLibrary> lib = core_shader_new_air_lib(
        d->device, core_display_flip_air_bytes(), core_display_flip_air_len(), &err);
    id<MTLFunction> fn_lin  = lib ? [lib newFunctionWithName:@"bs_pres_opaque_copy"]      : nil;
    id<MTLFunction> fn_srgb = lib ? [lib newFunctionWithName:@"bs_pres_opaque_copy_srgb"] : nil;
    [lib release];
    if (!fn_lin || !fn_srgb) {
        bs_nibbler_fault(d->nibbler, "core.display", BS_NIB_LEVEL_ERROR,
                         "opaque_copy_lib_fail", __func__, 0u, 0u,
                         BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
        [fn_lin release];
        [fn_srgb release];
        return;
    }
    id<MTLComputePipelineState> pso_lin  = [d->device newComputePipelineStateWithFunction:fn_lin  error:&err];
    id<MTLComputePipelineState> pso_srgb = [d->device newComputePipelineStateWithFunction:fn_srgb error:&err];
    [fn_lin release];
    [fn_srgb release];
    if (!pso_lin || !pso_srgb) {
        bs_nibbler_fault(d->nibbler, "core.display", BS_NIB_LEVEL_ERROR,
                         "opaque_copy_cpso_fail", __func__, 0u, 0u,
                         BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
        [pso_lin release];
        [pso_srgb release];
        return;
    }

    MTL4ArgumentTableDescriptor *atd = [[MTL4ArgumentTableDescriptor alloc] init];
    atd.maxBufferBindCount       = 0;
    atd.maxTextureBindCount      = 2;
    atd.maxSamplerStateBindCount = 0;
    atd.initializeBindings       = YES;
    for (uint32_t i = 0u; i < CORE_DISP_FLIP_MAG_SLOTS; i++) {
        d->opaque_at[i] = [d->device newArgumentTableWithDescriptor:atd error:&err];
        if (!d->opaque_at[i]) {
            bs_nibbler_fault(d->nibbler, "core.display", BS_NIB_LEVEL_ERROR,
                             "opaque_copy_argtable_fail", __func__, i, 0u,
                             BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
            for (uint32_t j = 0u; j < i; j++) {
                [d->opaque_at[j] release];
                d->opaque_at[j] = nil;
            }
            [atd release];
            [pso_lin release];
            [pso_srgb release];
            return;
        }
    }
    [atd release];
    d->opaque_copy_pso      = pso_lin;
    d->opaque_copy_srgb_pso = pso_srgb;
}

static void disp_release_opaque_copy(bs_core_display_t *d) {
    if (!d) return;
    [d->opaque_copy_pso release];
    [d->opaque_copy_srgb_pso release];
    d->opaque_copy_pso      = nil;
    d->opaque_copy_srgb_pso = nil;
    for (uint32_t i = 0u; i < CORE_DISP_FLIP_MAG_SLOTS; i++) {
        [d->opaque_at[i] release];
        d->opaque_at[i] = nil;
    }
    d->opaque_copy_init = 0u;
}

static void disp_release_flip_mag(bs_core_display_t *d) {
    if (!d) return;
    id<MTLTexture>      old_views[CORE_DISP_FLIP_MAG_SLOTS]  = { nil };
    id<MTLTexture>      old_mags[CORE_DISP_FLIP_MAG_SLOTS]   = { nil };
    bs_mem_iosurface_t *old_surfs[CORE_DISP_FLIP_MAG_SLOTS]  = { NULL };
    id<MTLTexture>      old_last = nil;

    if (d->cb_gate) bs_lock_lock(&d->cb_gate->lock);
    __atomic_fetch_add(&d->flip_mag_gen, 1u, __ATOMIC_ACQ_REL);
    __atomic_store_n(&d->latest_ready_idx, -1, __ATOMIC_RELEASE);
    __atomic_store_n(&d->present_inflight, 0u, __ATOMIC_RELEASE);
    bs_waitword_wake_all(&d->inflight_ww);
    for (uint32_t i = 0u; i < CORE_DISP_FLIP_MAG_SLOTS; i++) {
        old_views[i]        = d->flip_mag_view[i];
        old_mags[i]         = d->flip_mag[i];
        old_surfs[i]        = d->flip_iosurf[i];
        d->flip_mag_view[i] = nil;
        d->flip_mag[i]      = nil;
        d->flip_iosurf[i]   = NULL;
        __atomic_store_n(&d->flip_busy[i], 0u, __ATOMIC_RELEASE);
    }
    d->displayed_idx         = -1;
    d->prev_displayed_idx    = -1;
    d->flip_pending_idx      = -1;
    d->mailbox_pending_frame = 0ull;
    if (d->cb_gate) bs_lock_unlock(&d->cb_gate->lock);

    bs_lock_lock(&d->perf_lock);
    for (uint32_t i = 0u; i < CORE_DISP_FLIP_MAG_SLOTS; i++) {
        if (old_mags[i] && d->last_presented_tex == old_mags[i]) {
            old_last              = d->last_presented_tex;
            d->last_presented_tex = nil;
        }
    }
    bs_lock_unlock(&d->perf_lock);
    [old_last release];

    for (uint32_t i = 0u; i < CORE_DISP_FLIP_MAG_SLOTS; i++) {
        if (old_views[i]) [old_views[i] release];
        if (old_mags[i]) {
            core_resource_remove_residency(d->res, old_mags[i]);
            [old_mags[i] release];
        }
        if (old_surfs[i]) bs_mem_iosurface_destroy(old_surfs[i]);
    }
}

static void disp_drain_present_q_safely(bs_core_display_t *d) {
    if (!d || !d->cb_gate) return;
    dispatch_queue_t pq = NULL;
    bs_lock_lock(&d->cb_gate->lock);
    if (!d->cb_gate->stopped && d->present_dispatch_q) {
        pq = d->present_dispatch_q;
        dispatch_retain(pq);
    }
    bs_lock_unlock(&d->cb_gate->lock);
    if (pq) {
        dispatch_sync(pq, ^{});
        dispatch_release(pq);
    }
}

static void disp_ensure_iosurf_flip_mag(bs_core_display_t *d, uint32_t sw, uint32_t sh,
                                        MTLPixelFormat src_fmt) {
    @autoreleasepool {
        MTLPixelFormat dst_fmt = MTLPixelFormatBGRA8Unorm;
        uint8_t is_edr = 0u;
        disp_iosurf_fmt_info(src_fmt, &dst_fmt, &is_edr);
        if (d->flip_w == sw && d->flip_h == sh && d->flip_fmt == (uint32_t)dst_fmt && d->flip_mag[0]) {
            return;
        }
        disp_eject_latest(d);
        disp_wait_inflight_zero(d, 100u);
        disp_drain_present_q_safely(d);
        disp_release_flip_mag(d);

        MTLTextureDescriptor *td = [[MTLTextureDescriptor alloc] init];
        td.textureType = MTLTextureType2D;
        td.pixelFormat = dst_fmt;
        td.width       = sw;
        td.height      = sh;
        td.storageMode = MTLStorageModeShared;
        td.usage       = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite |
                         MTLTextureUsageRenderTarget | MTLTextureUsagePixelFormatView;

        bs_temper_profile_t tp_copy;
        int have_tp = 0;
        bs_lock_lock(&d->perf_lock);
        if (d->has_temper_fence) {
            (void)bs_mem_copy(NULL, &tp_copy, sizeof(tp_copy),
                              &d->temper_profile, sizeof(d->temper_profile));
            have_tp = 1;
        }
        bs_lock_unlock(&d->perf_lock);

        bs_mem_iosurface_t *new_surfs[CORE_DISP_FLIP_MAG_SLOTS] = { NULL };
        id<MTLTexture>      new_mags[CORE_DISP_FLIP_MAG_SLOTS]  = { nil };
        for (uint32_t i = 0u; i < CORE_DISP_FLIP_MAG_SLOTS; i++) {
            bs_mem_iosurface_t *ms = bs_mem_iosurface_create_for_temper(
                NULL, have_tp ? &tp_copy : NULL, sw, sh, (uint32_t)dst_fmt);
            if (!ms) continue;
            void *raw = bs_mem_iosurface_ref(ms);
            id<MTLTexture> tex = raw ? core_resource_wrap_iosurface_mtl_tex(d->res, td, raw, 0u) : nil;
            if (!tex) {
                bs_mem_iosurface_destroy(ms);
                continue;
            }
            new_surfs[i] = ms;
            new_mags[i]  = tex; /* transfers +1 */
        }
        [td release];
        core_resource_commit_residency_if_dirty(d->res);
        if (d->cb_gate) bs_lock_lock(&d->cb_gate->lock);
        for (uint32_t i = 0u; i < CORE_DISP_FLIP_MAG_SLOTS; i++) {
            d->flip_iosurf[i] = new_surfs[i];
            d->flip_mag[i]    = new_mags[i];
            __atomic_store_n(&d->flip_busy[i], 0u, __ATOMIC_RELEASE);
        }
        d->flip_w      = sw;
        d->flip_h      = sh;
        d->flip_fmt    = (uint32_t)dst_fmt;
        d->flip_is_edr = is_edr;
        if (d->cb_gate) bs_lock_unlock(&d->cb_gate->lock);
    }
}

/* ============================================================================
 * Overlay Metal Layer Pump & Latest-Wins Async Chaingun Presenter
 * ============================================================================ */

static int disp_encode_clear_overlay_layer(id<MTLDevice> dev, id<MTLCommandQueue> pq,
                                           CAMetalLayer *ol) {
    if (!dev || !pq || !ol) return 0;
    if (ol.device != dev) {
        ol.device               = dev;
        ol.pixelFormat          = MTLPixelFormatBGRA8Unorm;
        ol.framebufferOnly      = NO;
        ol.maximumDrawableCount = 2;
        ol.displaySyncEnabled   = YES;
        ol.opaque               = NO;
    }
    id<CAMetalDrawable> odr = [ol nextDrawable];
    if (!odr) return 0;
    id<MTLCommandBuffer> ocb = [pq commandBuffer];
    if (!ocb) return 0;
    MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
    rpd.colorAttachments[0].texture     = odr.texture;
    rpd.colorAttachments[0].loadAction  = MTLLoadActionClear;
    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
    rpd.colorAttachments[0].clearColor  = MTLClearColorMake(0.0, 0.0, 0.0, 0.0);
    id<MTLRenderCommandEncoder> re = [ocb renderCommandEncoderWithDescriptor:rpd];
    if (!re) return 0;
    [re endEncoding];
    [ocb presentDrawable:odr];
    [ocb commit];
    return 1;
}

static void disp_overlay_pump_cb(void *ctx) {
    core_disp_cb_gate_t *gate = (core_disp_cb_gate_t *)ctx;
    if (!gate) return;
    @autoreleasepool {
        core_display_overlay_needs_cb_t   needs_cb  = NULL;
        void                             *needs_ctx = NULL;
        core_display_overlay_visible_cb_t vis_cb    = NULL;
        void                             *vis_ctx   = NULL;
        id<MTLDevice>        dev = nil;
        id<MTLCommandQueue>  pq  = nil;
        CAMetalLayer        *ol  = nil;
        uint8_t  was_act = 0u;
        uint64_t last_pres = 0ull, interval_ns = 16666666ull;
        int      alive = 0;

        bs_lock_lock(&gate->lock);
        if (!gate->stopped && gate->disp && !core_disp_inspect_is_stopped(gate->disp)) {
            bs_core_display_t *gd = gate->disp;
            needs_cb  = gd->cfg.overlay_needs_present_cb;
            needs_ctx = gd->cfg.overlay_needs_present_ctx;
            vis_cb    = gd->cfg.overlay_set_visible_cb;
            vis_ctx   = gd->cfg.overlay_set_visible_ctx;
            was_act   = gd->overlay_was_active;
            last_pres = gd->overlay_last_ns;
            uint64_t hz = (gd->cfg.overlay_max_hz > 0u) ? (uint64_t)gd->cfg.overlay_max_hz : 60ull;
            interval_ns = 1000000000ull / hz;
            dev       = gd->device ? [gd->device retain] : nil;
            pq        = gd->present_mtl_queue ? [gd->present_mtl_queue retain] : nil;
            ol        = gd->overlay_metal_layer ? [gd->overlay_metal_layer retain] : nil;
            alive     = (dev && pq && ol) ? 1 : 0;
        }
        bs_lock_unlock(&gate->lock);

        if (alive) {
            int active     = needs_cb ? (needs_cb(needs_ctx) != 0) : 1;
            int need_clear = (!active && was_act != 0u);
            int becoming   = (active && was_act == 0u);
            uint64_t now   = bs_os_uptime_ns();
            int due_pres   = (becoming || need_clear ||
                              (active && (last_pres == 0ull || (now - last_pres) >= interval_ns)));
            if (due_pres) {
                if (becoming && vis_cb) vis_cb(vis_ctx, 1u);
                int did_present = disp_encode_clear_overlay_layer(dev, pq, ol);
                bs_lock_lock(&gate->lock);
                if (!gate->stopped && gate->disp) {
                    bs_core_display_t *gd = gate->disp;
                    if (did_present && gd->cfg.stat_overlay_presents) {
                        __atomic_fetch_add(gd->cfg.stat_overlay_presents, 1ull, __ATOMIC_RELEASE);
                    }
                    gd->overlay_last_ns = now;
                    __atomic_store_n(&gd->overlay_was_active, active ? 1u : 0u, __ATOMIC_RELEASE);
                }
                bs_lock_unlock(&gate->lock);
                if (need_clear && vis_cb) vis_cb(vis_ctx, 0u);
            }
        }
        [ol release];
        [pq release];
        [dev release];

        bs_lock_lock(&gate->lock);
        if (!gate->stopped && gate->disp) {
            __atomic_store_n(&gate->disp->overlay_inflight, 0u, __ATOMIC_RELEASE);
        }
        bs_lock_unlock(&gate->lock);
    }
    core_disp_cb_gate_release(gate);
}

static void disp_run_overlay_pump(bs_core_display_t *d, int force_sync) {
    if (!d || !d->cb_gate || core_disp_inspect_is_stopped(d)) return;
    dispatch_queue_t oq = NULL;
    bs_lock_lock(&d->cb_gate->lock);
    if (!d->cb_gate->stopped && d->overlay_metal_layer &&
        d->overlay_dispatch_q && d->present_mtl_queue) {
        oq = d->overlay_dispatch_q;
        dispatch_retain(oq);
    }
    bs_lock_unlock(&d->cb_gate->lock);
    if (!oq) return;

    uint64_t now_ns = 0ull;
    if (force_sync) {
        dispatch_sync(oq, ^{});
        now_ns = bs_os_uptime_ns();
    } else {
        constexpr uint64_t kOverlayProbeMinNs = 4000000ull;
        now_ns = bs_os_uptime_ns();
        uint64_t prev_p = __atomic_load_n(&d->overlay_last_probe_ns, __ATOMIC_ACQUIRE);
        if (prev_p != 0ull && (now_ns - prev_p) < kOverlayProbeMinNs) {
            dispatch_release(oq);
            return;
        }
    }
    if (__atomic_exchange_n(&d->overlay_inflight, 1u, __ATOMIC_ACQ_REL) != 0u) {
        if (force_sync) dispatch_sync(oq, ^{});
        dispatch_release(oq);
        return;
    }
    __atomic_store_n(&d->overlay_last_probe_ns, now_ns, __ATOMIC_RELEASE);

    core_disp_cb_gate_t *gate = d->cb_gate;
    core_disp_cb_gate_retain(gate);
    if (force_sync) dispatch_sync_f(oq, gate, disp_overlay_pump_cb);
    else            dispatch_async_f(oq, gate, disp_overlay_pump_cb);
    dispatch_release(oq);
}

void core_disp_pump_overlay(bs_core_display_t *d) {
    disp_run_overlay_pump(d, 0);
}

void core_disp_vt_drain_present(bs_core_display_t *d) {
    if (!d || !d->cb_gate) return;
    if (d->sync) core_sync_flush_event_queue(d->sync);
    dispatch_queue_t pq = NULL, oq = NULL;
    bs_lock_lock(&d->cb_gate->lock);
    if (!d->cb_gate->stopped) {
        if (d->present_dispatch_q) { pq = d->present_dispatch_q; dispatch_retain(pq); }
        if (d->overlay_dispatch_q) { oq = d->overlay_dispatch_q; dispatch_retain(oq); }
    }
    bs_lock_unlock(&d->cb_gate->lock);
    if (pq) {
        disp_wait_inflight_zero(d, 500u);
        dispatch_sync(pq, ^{});
        dispatch_release(pq);
    }
    if (oq) {
        if (__atomic_load_n(&d->overlay_last_probe_ns, __ATOMIC_ACQUIRE) != 0ull) {
            disp_run_overlay_pump(d, 1);
        } else {
            dispatch_sync(oq, ^{});
        }
        dispatch_release(oq);
    }
}

static void disp_drain_surface_cb(core_disp_cb_gate_t *gate, int32_t cur, uint32_t mag_gen,
                                  core_display_surface_cb_t surf_cb, void *surf_ctx,
                                  IOSurfaceRef surf, uint32_t fw, uint32_t fh, uint32_t fedr) {
    @autoreleasepool {
        if (surf) {
            surf_cb(surf_ctx, (void *)surf, fw, fh, fedr);
            CFRelease(surf);
        }
        bs_lock_lock(&gate->lock);
        bs_core_display_t *gd = (!gate->stopped) ? gate->disp : NULL;
        if (gd && __atomic_load_n(&gd->flip_mag_gen, __ATOMIC_ACQUIRE) == mag_gen) {
            int32_t retire_idx     = gd->prev_displayed_idx;
            gd->prev_displayed_idx = gd->displayed_idx;
            gd->displayed_idx      = cur;
            if (retire_idx >= 0 && retire_idx < (int32_t)CORE_DISP_FLIP_MAG_SLOTS) {
                __atomic_store_n(&gd->flip_busy[retire_idx], 0u, __ATOMIC_RELEASE);
            }
            core_disp_inflight_dec(gd);
        }
        bs_lock_unlock(&gate->lock);
    }
}

static id<MTLTexture> NS_RETURNS_RETAINED disp_copy_cached_mag_view(core_disp_cb_gate_t *gate,
                                                                    int32_t cur,
                                                                    id<MTLTexture> mb_tex,
                                                                    MTLPixelFormat dst_fmt) {
    id<MTLTexture> cached = nil;
    bs_lock_lock(&gate->lock);
    bs_core_display_t *gd = (!gate->stopped) ? gate->disp : NULL;
    if (gd && cur >= 0 && cur < (int32_t)CORE_DISP_FLIP_MAG_SLOTS) {
        id<MTLTexture> v = gd->flip_mag_view[cur];
        if (v && v.parentTexture == mb_tex && v.pixelFormat == dst_fmt) {
            cached = [v retain];
        }
    }
    bs_lock_unlock(&gate->lock);
    if (cached) return cached;

    id<MTLTexture> fresh = disp_copy_match_fmt(mb_tex, dst_fmt);
    if (!fresh) return nil;
    id<MTLTexture> old_v = nil;
    bs_lock_lock(&gate->lock);
    gd = (!gate->stopped) ? gate->disp : NULL;
    if (gd && cur >= 0 && cur < (int32_t)CORE_DISP_FLIP_MAG_SLOTS && gd->flip_mag[cur] == mb_tex) {
        old_v               = gd->flip_mag_view[cur];
        gd->flip_mag_view[cur] = [fresh retain];
    }
    bs_lock_unlock(&gate->lock);
    [old_v release];
    return fresh;
}

static void disp_drain_release_slot(core_disp_cb_gate_t *gate, int32_t slot_idx, uint32_t mag_gen) {
    bs_lock_lock(&gate->lock);
    bs_core_display_t *gd = (!gate->stopped) ? gate->disp : NULL;
    if (gd && __atomic_load_n(&gd->flip_mag_gen, __ATOMIC_ACQUIRE) == mag_gen &&
        slot_idx >= 0 && slot_idx < (int32_t)CORE_DISP_FLIP_MAG_SLOTS) {
        __atomic_store_n(&gd->flip_busy[slot_idx], 0u, __ATOMIC_RELEASE);
        core_disp_inflight_dec(gd);
    }
    bs_lock_unlock(&gate->lock);
}

static int disp_drain_try_newer(core_disp_cb_gate_t *gate, int32_t *io_cur, uint32_t mag_gen,
                                MTLPixelFormat dr_fmt, id<MTLTexture> *out_newer) {
    int alive = 0;
    bs_lock_lock(&gate->lock);
    bs_core_display_t *gd = (!gate->stopped) ? gate->disp : NULL;
    if (gd) {
        alive = 1;
        if (__atomic_load_n(&gd->flip_mag_gen, __ATOMIC_ACQUIRE) == mag_gen) {
            int32_t peek = __atomic_load_n(&gd->latest_ready_idx, __ATOMIC_ACQUIRE);
            if (peek >= 0 && peek < (int32_t)CORE_DISP_FLIP_MAG_SLOTS) {
                id<MTLTexture> cand = gd->flip_mag[peek];
                if (cand && disp_fmts_same_channel_order(cand.pixelFormat, dr_fmt)) {
                    int32_t newer = __atomic_exchange_n(&gd->latest_ready_idx, -1, __ATOMIC_ACQ_REL);
                    if (newer >= 0 && newer < (int32_t)CORE_DISP_FLIP_MAG_SLOTS) {
                        id<MTLTexture> newer_tex = gd->flip_mag[newer];
                        if (newer_tex && disp_fmts_same_channel_order(newer_tex.pixelFormat, dr_fmt)) {
                            __atomic_store_n(&gd->flip_busy[*io_cur], 0u, __ATOMIC_RELEASE);
                            core_disp_inflight_dec(gd);
                            *io_cur    = newer;
                            *out_newer = [newer_tex retain];
                        } else {
                            __atomic_store_n(&gd->flip_busy[newer], 0u, __ATOMIC_RELEASE);
                            core_disp_inflight_dec(gd);
                        }
                    }
                }
            }
        }
    }
    bs_lock_unlock(&gate->lock);
    return alive;
}

static int disp_drain_metal_drawable(core_disp_cb_gate_t *gate, int32_t cur, uint32_t mag_gen,
                                     CAMetalLayer *mlayer, id<MTLCommandQueue> pq,
                                     id<MTLTexture> mb_tex_in) {
    id<MTLTexture> mb_tex      = mb_tex_in;
    id<MTLTexture> owned_newer = nil;
    int keep_running = 1;
    @autoreleasepool {
        disp_layer_apply_fmt(mlayer, mb_tex.pixelFormat);
        uint64_t dr_t0 = 0ull;
        bs_lock_lock(&gate->lock);
        if (!gate->stopped && gate->disp && gate->disp->nibbler) {
            dr_t0 = bs_nibbler_station_begin(gate->disp->nibbler);
        }
        bs_lock_unlock(&gate->lock);
        id<CAMetalDrawable> dr = [mlayer nextDrawable];
        if (__builtin_expect(dr_t0 != 0ull, 0)) {
            bs_lock_lock(&gate->lock);
            if (!gate->stopped && gate->disp && gate->disp->nibbler) {
                bs_nibbler_station_end(gate->disp->nibbler, "core.contract", "drawable_wait",
                                       4000u, dr_t0, 0u, 0u, __func__);
            }
            bs_lock_unlock(&gate->lock);
        }
        if (!dr) {
            disp_drain_release_slot(gate, cur, mag_gen);
            return 1;
        }
        MTLPixelFormat dr_fmt = dr.texture.pixelFormat;
        if (!disp_drain_try_newer(gate, &cur, mag_gen, dr_fmt, &owned_newer)) {
            [owned_newer release];
            return 0;
        }
        if (owned_newer) mb_tex = owned_newer;

        id<MTLTexture> owned_view = (mb_tex.pixelFormat == dr_fmt)
                                        ? nil : disp_copy_cached_mag_view(gate, cur, mb_tex, dr_fmt);
        id<MTLTexture> copy_src   = (mb_tex.pixelFormat == dr_fmt) ? mb_tex : owned_view;
        id<MTLCommandBuffer> pcb  = copy_src ? [pq commandBuffer] : nil;
        NSUInteger cw = (mb_tex.width  < dr.texture.width)  ? mb_tex.width  : dr.texture.width;
        NSUInteger ch = (mb_tex.height < dr.texture.height) ? mb_tex.height : dr.texture.height;
        if (!pcb || !copy_src) {
            [owned_view release];
            [owned_newer release];
            disp_drain_release_slot(gate, cur, mag_gen);
            return keep_running;
        }
        if (cw > 0 && ch > 0) {
            id<MTLBlitCommandEncoder> be = [pcb blitCommandEncoder];
            if (be) {
                [be copyFromTexture:copy_src sourceSlice:0 sourceLevel:0
                       sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(cw, ch, 1)
                          toTexture:dr.texture destinationSlice:0 destinationLevel:0
                  destinationOrigin:MTLOriginMake(0, 0, 0)];
                [be endEncoding];
            }
        }
        [owned_view release];
        int32_t slot_idx = cur;
        core_disp_cb_gate_retain(gate);
        [pcb presentDrawable:dr];
        [pcb addCompletedHandler:^(__unused id<MTLCommandBuffer> completed) {
            disp_drain_release_slot(gate, slot_idx, mag_gen);
            core_disp_cb_gate_release(gate);
        }];
        [pcb commit];
    }
    [owned_newer release];
    return keep_running;
}

void core_disp_drain_latest(core_disp_cb_gate_t *gate) {
    if (!gate) return;
    for (;;) {
        bs_lock_lock(&gate->lock);
        bs_core_display_t *gd = (!gate->stopped) ? gate->disp : NULL;
        if (!gd) {
            bs_lock_unlock(&gate->lock);
            return;
        }
        uint32_t mag_gen = __atomic_load_n(&gd->flip_mag_gen, __ATOMIC_ACQUIRE);
        int32_t cur = __atomic_exchange_n(&gd->latest_ready_idx, -1, __ATOMIC_ACQ_REL);
        if (cur < 0) {
            __atomic_store_n(&gd->presenter_scheduled, 0u, __ATOMIC_RELEASE);
            if (__atomic_load_n(&gd->latest_ready_idx, __ATOMIC_ACQUIRE) >= 0 &&
                __atomic_exchange_n(&gd->presenter_scheduled, 1u, __ATOMIC_ACQ_REL) == 0u) {
                bs_lock_unlock(&gate->lock);
                continue;
            }
            bs_lock_unlock(&gate->lock);
            return;
        }
        if (core_disp_inspect_is_stopped(gd) || cur >= (int32_t)CORE_DISP_FLIP_MAG_SLOTS) {
            if (cur < (int32_t)CORE_DISP_FLIP_MAG_SLOTS) {
                __atomic_store_n(&gd->flip_busy[cur], 0u, __ATOMIC_RELEASE);
            }
            core_disp_inflight_dec(gd);
            bs_lock_unlock(&gate->lock);
            continue;
        }
        if (gd->cfg.present_surface_cb) {
            core_display_surface_cb_t surf_cb = gd->cfg.present_surface_cb;
            void *surf_ctx = gd->cfg.present_surface_ctx;
            uint64_t now_ns = bs_os_uptime_ns();
            int paced_skip = 0;
            if (gd->cfg.max_present_hz > 0u && gd->last_surface_present_ns != 0ull) {
                uint64_t min_dt = 1000000000ull / (uint64_t)gd->cfg.max_present_hz;
                if ((now_ns - gd->last_surface_present_ns) < min_dt) paced_skip = 1;
            }
            if (paced_skip) {
                __atomic_store_n(&gd->flip_busy[cur], 0u, __ATOMIC_RELEASE);
                core_disp_inflight_dec(gd);
                bs_lock_unlock(&gate->lock);
                continue;
            }
            gd->last_surface_present_ns = now_ns;
            IOSurfaceRef surf = gd->flip_iosurf[cur]
                                    ? (IOSurfaceRef)bs_mem_iosurface_ref(gd->flip_iosurf[cur]) : NULL;
            if (surf) CFRetain(surf);
            uint32_t fw = gd->flip_w, fh = gd->flip_h, fedr = (uint32_t)gd->flip_is_edr;
            bs_lock_unlock(&gate->lock);
            disp_drain_surface_cb(gate, cur, mag_gen, surf_cb, surf_ctx, surf, fw, fh, fedr);
            continue;
        }
        CAMetalLayer        *mlayer = [gd->metal_layer retain];
        id<MTLCommandQueue>  pq     = [gd->present_mtl_queue retain];
        id<MTLTexture>       mb_tex = [gd->flip_mag[cur] retain];
        if (!mlayer || !pq || !mb_tex) {
            __atomic_store_n(&gd->flip_busy[cur], 0u, __ATOMIC_RELEASE);
            core_disp_inflight_dec(gd);
            bs_lock_unlock(&gate->lock);
            [mlayer release];
            [pq release];
            [mb_tex release];
            continue;
        }
        bs_lock_unlock(&gate->lock);
        int keep = disp_drain_metal_drawable(gate, cur, mag_gen, mlayer, pq, mb_tex);
        [mlayer release];
        [pq release];
        [mb_tex release];
        if (!keep) return;
    }
}

void core_disp_drain_latest_cb(void *ctx) {
    core_disp_cb_gate_t *gate = (core_disp_cb_gate_t *)ctx;
    if (!gate) return;
    core_disp_drain_latest(gate);
    core_disp_cb_gate_release(gate);
}

/* ============================================================================
 * Layer Init/Teardown, Perf Telemetry, Present Flip/Copy & Resize
 * ============================================================================ */

static int disp_is_metal_layer(void *ptr) {
    if (!ptr) return 0;
    id obj = (id)ptr;
    return ([obj respondsToSelector:@selector(nextDrawable)] &&
            [obj respondsToSelector:@selector(setPixelFormat:)] &&
            [obj respondsToSelector:@selector(setDrawableSize:)]) ? 1 : 0;
}

void core_disp_flip_init_layers(bs_core_display_t *d) {
    if (!d) return;
    dispatch_queue_attr_t pattr = dispatch_queue_attr_make_with_qos_class(
        DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0);

    if (d->cfg.present_surface_cb) {
        d->present_dispatch_q = dispatch_queue_create("bs.core.mailbox_present", pattr);
    } else if (disp_is_metal_layer(d->cfg.metal_layer)) {
        d->metal_layer = [(CAMetalLayer *)d->cfg.metal_layer retain];
        d->metal_layer.device               = d->device;
        d->metal_layer.pixelFormat          = MTLPixelFormatBGRA8Unorm;
        d->metal_layer.framebufferOnly      = NO;
        d->metal_layer.maximumDrawableCount = 3;
        d->metal_layer.displaySyncEnabled   = YES;
        if (d->queue && [d->metal_layer respondsToSelector:@selector(residencySet)]) {
            id<MTLResidencySet> lrs = d->metal_layer.residencySet;
            if (lrs) [d->queue addResidencySet:lrs];
        }
        d->layer_w = (uint32_t)d->metal_layer.drawableSize.width;
        d->layer_h = (uint32_t)d->metal_layer.drawableSize.height;
        if (!d->present_dispatch_q) {
            d->present_dispatch_q = dispatch_queue_create("bs.core.mailbox_present", pattr);
        }
        if (!d->present_mtl_queue) {
            d->present_mtl_queue = [d->device newCommandQueue];
        }
    }

    if (disp_is_metal_layer(d->cfg.overlay_metal_layer)) {
        d->overlay_metal_layer = [(CAMetalLayer *)d->cfg.overlay_metal_layer retain];
        d->overlay_metal_layer.device               = d->device;
        d->overlay_metal_layer.pixelFormat          = MTLPixelFormatBGRA8Unorm;
        d->overlay_metal_layer.framebufferOnly      = NO;
        d->overlay_metal_layer.maximumDrawableCount = 2;
        d->overlay_metal_layer.displaySyncEnabled   = YES;
        d->overlay_metal_layer.opaque               = NO;
        d->overlay_dispatch_q = dispatch_queue_create("bs.core.overlay_present", pattr);
        if (!d->present_mtl_queue) {
            d->present_mtl_queue = [d->device newCommandQueue];
        }
    }
}

void core_disp_flip_detach_layer(bs_core_display_t *d) {
    if (!d || !d->cb_gate) return;
    disp_eject_latest(d);
    dispatch_queue_t pq = NULL;
    bs_lock_lock(&d->cb_gate->lock);
    if (d->present_dispatch_q) { pq = d->present_dispatch_q; dispatch_retain(pq); }
    bs_lock_unlock(&d->cb_gate->lock);
    if (pq) {
        dispatch_sync(pq, ^{});
        disp_wait_inflight_zero(d, 500u);
        dispatch_release(pq);
    }
    bs_lock_t *qlk = d->cfg.queue_lock ? d->cfg.queue_lock : &d->local_queue_lock;
    bs_lock_lock(qlk);
    bs_lock_lock(&d->cb_gate->lock);
    CAMetalLayer *old_ml = d->metal_layer;
    d->metal_layer       = nil;
    d->cfg.metal_layer   = NULL;
    d->layer_w           = 0u;
    d->layer_h           = 0u;
    bs_lock_unlock(&d->cb_gate->lock);
    if (old_ml) {
        if (d->queue && [old_ml respondsToSelector:@selector(residencySet)]) {
            id<MTLResidencySet> lrs = old_ml.residencySet;
            if (lrs) [d->queue removeResidencySet:lrs];
        }
        [old_ml release];
    }
    bs_lock_lock(&d->drawable_lock);
    id<CAMetalDrawable> old_dr = d->cur_drawable;
    d->cur_drawable = nil;
    bs_lock_unlock(&d->drawable_lock);
    [old_dr release];
    bs_lock_unlock(qlk);
}

int core_disp_flip_query_layer_extent(bs_core_display_t *d, uint32_t *out_w, uint32_t *out_h) {
    if (!d || !d->cb_gate || !out_w || !out_h) return 0;
    *out_w = 0u;
    *out_h = 0u;
    CAMetalLayer *ml = nil;
    bs_lock_lock(&d->cb_gate->lock);
    if (!d->cb_gate->stopped && d->metal_layer) ml = [d->metal_layer retain];
    bs_lock_unlock(&d->cb_gate->lock);
    if (!ml) return 0;
    CGSize ds = ml.drawableSize;
    uint32_t w = (ds.width >= 1.0) ? (uint32_t)ds.width : 0u;
    uint32_t h = (ds.height >= 1.0) ? (uint32_t)ds.height : 0u;
    if (w == 0u || h == 0u) {
        CGRect b = ml.bounds;
        CGFloat sc = (ml.contentsScale > 0.0) ? ml.contentsScale : 1.0;
        w = (b.size.width * sc >= 1.0) ? (uint32_t)(b.size.width * sc + 0.5) : 0u;
        h = (b.size.height * sc >= 1.0) ? (uint32_t)(b.size.height * sc + 0.5) : 0u;
    }
    [ml release];
    if (w == 0u || h == 0u) return 0;
    *out_w = w;
    *out_h = h;
    return 1;
}

void core_disp_flip_teardown(bs_core_display_t *d) {
    if (!d) return;
    __atomic_store_n(&d->local_stop, 1, __ATOMIC_RELEASE);
    if (d->sync) {
        const bs_core_sync_contract_v1_t *svt = bs_core_sync_get_contract_v1();
        svt->request_stop(d->sync);
        uint64_t done_n = svt->wait_idle(d->sync, 2000u);
        if (d->cfg.stat_last_done_n) {
            __atomic_store_n(d->cfg.stat_last_done_n, done_n, __ATOMIC_RELAXED);
        }
        core_resource_reap_retired(d->res, done_n);
        core_resource_commit_residency_if_dirty(d->res);
        core_sync_flush_event_queue(d->sync);
    }
    disp_eject_latest(d);
    dispatch_queue_t oq = NULL, pq = NULL;
    if (d->cb_gate) bs_lock_lock(&d->cb_gate->lock);
    if (d->overlay_dispatch_q) { oq = d->overlay_dispatch_q; dispatch_retain(oq); }
    if (d->present_dispatch_q) { pq = d->present_dispatch_q; dispatch_retain(pq); }
    if (d->cb_gate) bs_lock_unlock(&d->cb_gate->lock);
    if (pq) {
        dispatch_sync(pq, ^{});
        disp_wait_inflight_zero(d, 500u);
    }
    if (oq) dispatch_sync(oq, ^{});
    /* Close callback gate BEFORE releasing queues/layers so late listeners cannot retain freed queues. */
    core_disp_cb_gate_close(d->cb_gate);
    if (oq) {
        dispatch_sync(oq, ^{});
        dispatch_release(oq);
    }
    if (pq) {
        dispatch_sync(pq, ^{});
        dispatch_release(pq);
    }
    if (d->overlay_dispatch_q) {
        dispatch_release(d->overlay_dispatch_q);
        d->overlay_dispatch_q = NULL;
    }
    if (d->overlay_metal_layer) {
        d->overlay_metal_layer.device = nil;
        [d->overlay_metal_layer release];
        d->overlay_metal_layer = nil;
    }
    if (d->present_dispatch_q) {
        dispatch_release(d->present_dispatch_q);
        d->present_dispatch_q = NULL;
    }

    disp_release_flip_mag(d);
    disp_release_opaque_copy(d);
    [d->present_mtl_queue release];
    d->present_mtl_queue = nil;
    bs_lock_lock(&d->drawable_lock);
    id<CAMetalDrawable> old_dr = d->cur_drawable;
    d->cur_drawable = nil;
    bs_lock_unlock(&d->drawable_lock);
    [old_dr release];
    if (d->metal_layer) {
        if (d->queue && [d->metal_layer respondsToSelector:@selector(residencySet)]) {
            id<MTLResidencySet> lrs = d->metal_layer.residencySet;
            if (lrs) [d->queue removeResidencySet:lrs];
        }
        [d->metal_layer release];
        d->metal_layer = nil;
    }
    [d->snap_tex release];
    d->snap_tex = nil;
    disp_set_last_presented_tex(d, nil);

    bs_lock_lock(&d->compute_queue_lock);
    __atomic_store_n(&d->compute_ready, 0u, __ATOMIC_RELEASE);
    id<MTL4CommandQueue> cq = d->compute_queue;
    d->compute_queue = nil;
    bs_lock_unlock(&d->compute_queue_lock);
    if (cq) {
        if (d->res) core_resource_detach_queue(d->res, cq);
        [cq release];
    }
}

static void disp_record_perf_sample_ex(bs_core_display_t *d, id<MTLTexture> presented_tex,
                                       int update_dims, uint32_t w, uint32_t h, uint32_t edr) {
    uint64_t now_ns = bs_os_uptime_ns();
    id<MTLTexture> next_last = presented_tex ? [presented_tex retain] : nil;
    id<MTLTexture> old_last  = nil;
    bs_lock_lock(&d->perf_lock);
    if (update_dims) {
        d->perf_last_w   = w;
        d->perf_last_h   = h;
        d->perf_last_edr = edr;
    }
    if (next_last) {
        old_last              = d->last_presented_tex;
        d->last_presented_tex = next_last;
    }
    if (d->perf_last_ns != 0ull && now_ns > d->perf_last_ns) {
        float dt_ms = (float)((double)(now_ns - d->perf_last_ns) * 1e-6);
        if (dt_ms > 1000.0f) dt_ms = 1000.0f;
        if (dt_ms > 0.001f) {
            d->perf_ring_ms[d->perf_ring_head] = dt_ms;
            d->perf_ring_head = (d->perf_ring_head + 1u) % BS_CORE_PERF_RING_CAP;
            if (d->perf_ring_count < BS_CORE_PERF_RING_CAP) d->perf_ring_count++;
            d->perf_total_frames++;
            d->perf_total_ms += (double)dt_ms;
            if (dt_ms > d->perf_max_frame_ms) d->perf_max_frame_ms = dt_ms;
            d->perf_ema_ms = (d->perf_ema_ms <= 0.0f)
                                 ? dt_ms : (d->perf_ema_ms * 0.85f + dt_ms * 0.15f);
        }
    }
    d->perf_last_ns = now_ns;
    bs_lock_unlock(&d->perf_lock);
    [old_last release];
}

void core_disp_vt_get_live_perf(const bs_core_display_t *d, bs_core_live_perf_t *out) {
    if (!out) return;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    if (!d) return;

    if (d->device) {
        out->gpu_allocated_bytes = (uint64_t)[d->device currentAllocatedSize];
    }
    bs_lock_t *plk = (bs_lock_t *)&d->perf_lock;
    bs_lock_lock(plk);
    if (d->gpu_name[0] != '\0') {
        size_t n = (sizeof(out->gpu_name) < sizeof(d->gpu_name))
                       ? sizeof(out->gpu_name) : sizeof(d->gpu_name);
        (void)bs_mem_copy(NULL, out->gpu_name, sizeof(out->gpu_name), d->gpu_name, n);
        out->gpu_name[sizeof(out->gpu_name) - 1u] = '\0';
    }
    uint32_t cnt          = d->perf_ring_count;
    uint64_t total_frames = d->perf_total_frames;
    double   total_ms     = d->perf_total_ms;
    float    max_ms       = d->perf_max_frame_ms;
    float    ema_ms       = d->perf_ema_ms;
    out->gpu_ms           = d->perf_gpu_ms;
    out->render_w         = d->perf_last_w;
    out->render_h         = d->perf_last_h;
    out->is_edr           = d->perf_last_edr;
    if (cnt > BS_CORE_PERF_RING_CAP) cnt = BS_CORE_PERF_RING_CAP;
    uint32_t start = (d->perf_ring_head + BS_CORE_PERF_RING_CAP - cnt) % BS_CORE_PERF_RING_CAP;
    for (uint32_t i = 0u; i < cnt; i++) {
        out->graph_ms[i] = d->perf_ring_ms[(start + i) % BS_CORE_PERF_RING_CAP];
    }
    bs_lock_unlock(plk);

    out->sample_count = cnt;
    out->total_frames = total_frames;
    if (cnt > 0u) {
        out->frame_ms = out->graph_ms[cnt - 1u];
        if (ema_ms > 0.001f) out->fps_active = 1000.0f / ema_ms;
        if (total_frames > 0ull && total_ms > 0.001) {
            out->fps_avg = (float)((double)total_frames * 1000.0 / total_ms);
        }
        if (max_ms > 0.001f) out->fps_min = 1000.0f / max_ms;
        float sorted[BS_CORE_PERF_RING_CAP];
        for (uint32_t i = 0u; i < cnt; i++) {
            float v = out->graph_ms[i];
            uint32_t j = i;
            while (j > 0u && sorted[j - 1u] > v) {
                sorted[j] = sorted[j - 1u];
                j--;
            }
            sorted[j] = v;
        }
        uint32_t low_n = (cnt + 99u) / 100u;
        if (low_n < 1u) low_n = 1u;
        if (low_n > cnt) low_n = cnt;
        double slow_sum = 0.0;
        for (uint32_t i = cnt - low_n; i < cnt; i++) slow_sum += (double)sorted[i];
        double slow_avg = slow_sum / (double)low_n;
        if (slow_avg > 0.001) out->fps_1pct_low = (float)(1000.0 / slow_avg);
    }
}

void core_disp_vt_reset_live_perf(bs_core_display_t *d) {
    if (!d) return;
    bs_lock_lock(&d->perf_lock);
    d->perf_last_ns      = 0ull;
    d->perf_total_frames = 0ull;
    d->perf_total_ms     = 0.0;
    d->perf_max_frame_ms = 0.0f;
    d->perf_ema_ms       = 0.0f;
    d->perf_gpu_ms       = 0.0f;
    d->perf_ring_head    = 0u;
    d->perf_ring_count   = 0u;
    bs_lock_unlock(&d->perf_lock);
}

static void disp_record_present_ex(bs_core_display_t *d, int is_flip,
                                   id<MTLTexture> presented_tex, int update_dims,
                                   uint32_t w, uint32_t h, uint32_t edr) {
    disp_record_perf_sample_ex(d, presented_tex, update_dims, w, h, edr);
    uint64_t f = 0ull, cp = 0ull;
    if (is_flip) {
        f  = d->cfg.stat_present_flips
                 ? (__atomic_fetch_add(d->cfg.stat_present_flips, 1ull, __ATOMIC_RELAXED) + 1ull) : 1ull;
        cp = d->cfg.stat_present_copies
                 ? __atomic_load_n(d->cfg.stat_present_copies, __ATOMIC_RELAXED) : 0ull;
    } else {
        cp = d->cfg.stat_present_copies
                 ? (__atomic_fetch_add(d->cfg.stat_present_copies, 1ull, __ATOMIC_RELAXED) + 1ull) : 1ull;
        f  = d->cfg.stat_present_flips
                 ? __atomic_load_n(d->cfg.stat_present_flips, __ATOMIC_RELAXED) : 0ull;
    }
    if (d->cfg.present_cb) d->cfg.present_cb(d->cfg.present_ctx, f + cp);
}

void core_disp_vt_present_flip(bs_core_display_t *d, bs_core_cmd_enc_t *enc_or_null) {
    if (!d) return;
    bs_core_cmd_enc_t *enc = enc_or_null ? enc_or_null : core_cmd_primary_enc(d->cmd);
    if (enc) core_cmd_enc_close_encoders(enc);
    if (d->shader) bs_core_shader_get_contract_v1()->note_present(d->shader);
    @autoreleasepool {
        bs_lock_lock(&d->drawable_lock);
        id<MTLTexture> dr_tex = d->cur_drawable ? [d->cur_drawable.texture retain] : nil;
        bs_lock_unlock(&d->drawable_lock);
        uint32_t sw  = dr_tex ? (uint32_t)dr_tex.width  : 0u;
        uint32_t sh  = dr_tex ? (uint32_t)dr_tex.height : 0u;
        uint32_t edr = (dr_tex && dr_tex.pixelFormat == MTLPixelFormatRGBA16Float) ? 1u : 0u;
        if (__builtin_expect(d->cfg.snap_path != NULL && dr_tex != nil, 0)) {
            uint64_t f  = d->cfg.stat_present_flips
                              ? __atomic_load_n(d->cfg.stat_present_flips, __ATOMIC_RELAXED) : 0ull;
            uint64_t cp = d->cfg.stat_present_copies
                              ? __atomic_load_n(d->cfg.stat_present_copies, __ATOMIC_RELAXED) : 0ull;
            if ((f + cp + 1ull) == d->cfg.snap_frame) {
                id<MTLTexture> old_snap = d->snap_tex;
                d->snap_tex = [dr_tex retain];
                [old_snap release];
            }
        }
        disp_record_present_ex(d, 1, dr_tex, dr_tex != nil, sw, sh, edr);
        [dr_tex release];
    }
}

static int32_t disp_acquire_flip_slot(bs_core_display_t *d) {
    int32_t prev = d->flip_pending_idx;
    if (prev >= 0 && prev < (int32_t)CORE_DISP_FLIP_MAG_SLOTS) {
        d->flip_pending_idx      = -1;
        d->mailbox_pending_frame = 0ull;
        __atomic_store_n(&d->flip_busy[prev], 0u, __ATOMIC_RELEASE);
    }
    for (uint32_t k = 0u; k < CORE_DISP_FLIP_MAG_SLOTS; k++) {
        uint32_t cand = (d->flip_cursor + k) % CORE_DISP_FLIP_MAG_SLOTS;
        if (d->flip_mag[cand] &&
            __atomic_exchange_n(&d->flip_busy[cand], 1u, __ATOMIC_ACQ_REL) == 0u) {
            d->flip_cursor = (cand + 1u) % CORE_DISP_FLIP_MAG_SLOTS;
            return (int32_t)cand;
        }
    }
    return -1;
}

static void disp_copy_mailbox(bs_core_display_t *d, bs_core_cmd_enc_t *enc,
                              bs_tex_id back_tex_id, uint64_t frame_n, id<MTLTexture> src,
                              uint32_t sw, uint32_t sh, uint32_t edr) {
    int need_conv = !disp_layer_supports_fmt(src.pixelFormat);
    MTLPixelFormat mag_fmt = need_conv ? MTLPixelFormatBGRA8Unorm : src.pixelFormat;
    uint32_t sf = (uint32_t)mag_fmt;
    MTLTextureUsage need_usage = src.usage | MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget |
                                 (need_conv ? MTLTextureUsageShaderWrite : 0);
    if (!d->flip_mag[0] || d->flip_w != sw || d->flip_h != sh || d->flip_fmt != sf ||
        (d->flip_mag[0].usage & need_usage) != need_usage) {
        disp_eject_latest(d);
        disp_wait_inflight_zero(d, 100u);
        disp_drain_present_q_safely(d);
        disp_release_flip_mag(d);
        MTLTextureDescriptor *td = [[MTLTextureDescriptor alloc] init];
        td.textureType = MTLTextureType2D; td.pixelFormat = mag_fmt;
        td.width = sw; td.height = sh; td.storageMode = MTLStorageModePrivate;
        td.usage = need_usage;
        id<MTLTexture> new_mags[CORE_DISP_FLIP_MAG_SLOTS] = { nil };
        for (uint32_t i = 0u; i < CORE_DISP_FLIP_MAG_SLOTS; i++) {
            new_mags[i] = core_resource_alloc_mtl_tex(d->res, td);
        }
        [td release];
        core_resource_commit_residency_if_dirty(d->res);
        if (d->cb_gate) bs_lock_lock(&d->cb_gate->lock);
        for (uint32_t i = 0u; i < CORE_DISP_FLIP_MAG_SLOTS; i++) {
            d->flip_mag[i] = new_mags[i];
            __atomic_store_n(&d->flip_busy[i], 0u, __ATOMIC_RELEASE);
        }
        d->flip_w = sw; d->flip_h = sh; d->flip_fmt = sf;
        if (d->cb_gate) bs_lock_unlock(&d->cb_gate->lock);
    }
    int32_t free_idx = disp_acquire_flip_slot(d);
    if (free_idx < 0) {
        disp_record_present_ex(d, 0, src, 1, sw, sh, edr);
        return;
    }
    int is_flip = 0;
    int can_zero_copy_flip =
        (!need_conv && src.storageMode == MTLStorageModePrivate && src.textureType == MTLTextureType2D &&
         src.sampleCount == 1u && src.mipmapLevelCount == 1u && src.arrayLength == 1u &&
         src.heap == nil && src.parentTexture == nil && src.buffer == nil &&
         (src.usage & MTLTextureUsageRenderTarget) != 0);
    if (can_zero_copy_flip) {
        id<MTLTexture> spare = d->flip_mag[free_idx];
        int swapped = core_resource_tex_swap_backing(d->res, back_tex_id, src, spare);
        if (swapped) {
            id<MTLTexture> old_view = nil;
            if (d->cb_gate) bs_lock_lock(&d->cb_gate->lock);
            old_view                = d->flip_mag_view[free_idx];
            d->flip_mag_view[free_idx] = nil;
            d->flip_mag[free_idx]   = [src retain];
            if (d->cb_gate) bs_lock_unlock(&d->cb_gate->lock);
            [old_view release];
            [spare release];
            core_cmd_bump_tex_epoch(d->cmd);
            core_cmd_enc_note_present_swap(enc, back_tex_id);
            is_flip = 1;
        } else {
            core_cmd_enc_blit_present_tex(enc, src, spare, sw, sh);
        }
    } else if (need_conv && (src.usage & MTLTextureUsageShaderRead) != 0) {
        disp_ensure_opaque_copy(d);
        int is_srgb = (src.pixelFormat == MTLPixelFormatRGBA8Unorm_sRGB);
        id<MTLComputePipelineState> pso = is_srgb ? d->opaque_copy_srgb_pso : d->opaque_copy_pso;
        id<MTL4ArgumentTable>       at  = d->opaque_at[free_idx];
        if (pso && at) {
            core_cmd_enc_blit_present_opaque(enc, pso, at, src, d->flip_mag[free_idx], sw, sh);
        } else {
            __atomic_store_n(&d->flip_busy[free_idx], 0u, __ATOMIC_RELEASE);
            disp_record_present_ex(d, 0, src, 1, sw, sh, edr);
            return;
        }
    } else {
        core_cmd_enc_blit_present_tex(enc, src, d->flip_mag[free_idx], sw, sh);
    }
    d->flip_pending_idx      = free_idx;
    d->mailbox_pending_frame = frame_n;
    disp_record_present_ex(d, is_flip, d->flip_mag[free_idx], 1, sw, sh, edr);
}

static id<MTLTexture> NS_RETURNS_NOT_RETAINED disp_copy_iosurf_slot(
    bs_core_display_t *d, bs_core_cmd_enc_t *enc, uint64_t frame_n, id<MTLTexture> src) {
    uint32_t sw = (uint32_t)src.width, sh = (uint32_t)src.height;
    disp_ensure_iosurf_flip_mag(d, sw, sh, src.pixelFormat);
    disp_ensure_opaque_copy(d);
    int32_t free_idx = disp_acquire_flip_slot(d);
    if (free_idx < 0) return src;

    id<MTLTexture> dst = d->flip_mag[free_idx];
    int is_srgb = (src.pixelFormat == MTLPixelFormatBGRA8Unorm_sRGB ||
                   src.pixelFormat == MTLPixelFormatRGBA8Unorm_sRGB);
    id<MTLComputePipelineState> pso = is_srgb ? d->opaque_copy_srgb_pso : d->opaque_copy_pso;
    id<MTL4ArgumentTable>       at  = d->opaque_at[free_idx];
    if (pso && at && (src.usage & MTLTextureUsageShaderRead) != 0) {
        core_cmd_enc_blit_present_opaque(enc, pso, at, src, dst, sw, sh);
        d->flip_pending_idx      = free_idx;
        d->mailbox_pending_frame = frame_n;
        return dst;
    }
    id<MTLTexture> copy_src = disp_copy_match_fmt(src, dst.pixelFormat);
    if (copy_src) {
        core_cmd_enc_blit_present_tex(enc, copy_src, dst, sw, sh);
        [copy_src release];
        d->flip_pending_idx      = free_idx;
        d->mailbox_pending_frame = frame_n;
        return dst;
    }
    __atomic_store_n(&d->flip_busy[free_idx], 0u, __ATOMIC_RELEASE);
    return src;
}

static void disp_copy_to_drawable(bs_core_display_t *d, bs_core_cmd_enc_t *enc,
                                  CAMetalLayer *mlayer, id<MTLTexture> src) {
    bs_lock_lock(&d->drawable_lock);
    id<CAMetalDrawable> dr = d->cur_drawable ? [d->cur_drawable retain] : nil;
    bs_lock_unlock(&d->drawable_lock);
    if (!dr) {
        disp_layer_apply_fmt(mlayer, src.pixelFormat);
        id<CAMetalDrawable> fresh = core_disp_next_drawable(d, mlayer, __func__);
        id<CAMetalDrawable> owned = fresh ? [fresh retain] : nil;
        bs_lock_lock(&d->drawable_lock);
        if (!d->cur_drawable && owned) {
            d->cur_drawable = owned;
            owned = nil;
        }
        dr = d->cur_drawable ? [d->cur_drawable retain] : nil;
        bs_lock_unlock(&d->drawable_lock);
        [owned release];
    }
    if (!dr) return;
    id<MTLTexture> dst = dr.texture;
    NSUInteger cw = (src.width  < dst.width)  ? src.width  : dst.width;
    NSUInteger ch = (src.height < dst.height) ? src.height : dst.height;
    if (cw > 0u && ch > 0u) {
        id<MTLTexture> copy_src = disp_copy_match_fmt(src, dst.pixelFormat);
        if (copy_src) {
            core_cmd_enc_blit_present_tex(enc, copy_src, dst, cw, ch);
            [copy_src release];
        } else if ((src.usage & MTLTextureUsageShaderRead) != 0 &&
                   (dst.usage & MTLTextureUsageShaderWrite) != 0) {
            disp_ensure_opaque_copy(d);
            int is_srgb = (src.pixelFormat == MTLPixelFormatRGBA8Unorm_sRGB ||
                           src.pixelFormat == MTLPixelFormatBGRA8Unorm_sRGB);
            id<MTLComputePipelineState> pso = is_srgb ? d->opaque_copy_srgb_pso : d->opaque_copy_pso;
            if (pso && d->opaque_at[0]) {
                core_cmd_enc_blit_present_opaque(enc, pso, d->opaque_at[0], src, dst, cw, ch);
            }
        }
    }
    [dr release];
}

void core_disp_vt_present_copy(bs_core_display_t *d, bs_core_cmd_enc_t *enc_or_null,
                               bs_tex_id back_tex_id, uint64_t frame_n) {
    if (!d || !d->cb_gate) return;
    bs_core_cmd_enc_t *enc = enc_or_null ? enc_or_null : core_cmd_primary_enc(d->cmd);
    if (!enc) return;
    @autoreleasepool {
        core_cmd_enc_ensure_cmdbuf(enc);
        core_cmd_enc_close_encoders(enc);
        if (d->shader) bs_core_shader_get_contract_v1()->note_present(d->shader);

        id<MTLTexture> src = BS_TEX_ID_IS_VALID(back_tex_id)
                                 ? core_resource_copy_tex(d->res, back_tex_id) : nil;
        uint32_t sw = src ? (uint32_t)src.width  : 0u;
        uint32_t sh = src ? (uint32_t)src.height : 0u;
        uint32_t edr = (src && src.pixelFormat == MTLPixelFormatRGBA16Float) ? 1u : 0u;
        if (__builtin_expect(d->cfg.snap_path != NULL && frame_n == d->cfg.snap_frame, 0) && src) {
            id<MTLTexture> old_snap = d->snap_tex;
            d->snap_tex = [src retain];
            [old_snap release];
        }
        CAMetalLayer *mlayer = nil;
        int has_surf = 0, use_mailbox = 0;
        bs_lock_lock(&d->cb_gate->lock);
        if (!d->cb_gate->stopped) {
            has_surf = (d->cfg.present_surface_cb != NULL && d->present_dispatch_q != NULL);
            if (!has_surf && d->metal_layer) {
                mlayer      = [d->metal_layer retain];
                use_mailbox = (d->cfg.disable_vsync && d->present_dispatch_q && d->present_mtl_queue);
            }
        }
        bs_lock_unlock(&d->cb_gate->lock);

        if (has_surf && src) {
            id<MTLTexture> pres = disp_copy_iosurf_slot(d, enc, frame_n, src);
            disp_record_present_ex(d, 0, pres, 1, sw, sh, edr);
            [src release];
            return;
        }
        if (mlayer && src) {
            if (use_mailbox) {
                disp_copy_mailbox(d, enc, back_tex_id, frame_n, src, sw, sh, edr);
                [mlayer release];
                [src release];
                return;
            }
            disp_copy_to_drawable(d, enc, mlayer, src);
        }
        [mlayer release];
        disp_record_present_ex(d, 0, src, src != nil, sw, sh, edr);
        [src release];
    }
}

void core_disp_vt_resize_layer(bs_core_display_t *d, uint32_t w, uint32_t h) {
    if (!d || !d->cb_gate || w == 0u || h == 0u) return;
    CAMetalLayer *mlayer = nil;
    bs_lock_lock(&d->cb_gate->lock);
    d->layer_w = w;
    d->layer_h = h;
    if (!d->cb_gate->stopped && d->metal_layer) mlayer = [d->metal_layer retain];
    bs_lock_unlock(&d->cb_gate->lock);
    if (mlayer) {
        mlayer.drawableSize = CGSizeMake((CGFloat)w, (CGFloat)h);
        [mlayer release];
    }
}

int core_disp_vt_pump_overlay_metal_layer(bs_core_display_t *d, void *metal_layer) {
    if (!d || !d->device || !d->cb_gate || !metal_layer || core_disp_inspect_is_stopped(d)) {
        return BS_CORE_ERR_INVALID;
    }
    int rc = BS_CORE_OK;
    @autoreleasepool {
        if (!disp_is_metal_layer(metal_layer)) return BS_CORE_ERR_INVALID;
        bs_lock_t *qlk = d->cfg.queue_lock ? d->cfg.queue_lock : &d->local_queue_lock;
        id<MTLCommandQueue> pq = nil;
        bs_lock_lock(qlk);
        bs_lock_lock(&d->cb_gate->lock);
        if (!d->cb_gate->stopped) {
            if (!d->present_mtl_queue) d->present_mtl_queue = [d->device newCommandQueue];
            pq = d->present_mtl_queue ? [d->present_mtl_queue retain] : nil;
        }
        bs_lock_unlock(&d->cb_gate->lock);
        bs_lock_unlock(qlk);
        if (!pq) return BS_CORE_ERR_DEVICE;
        CAMetalLayer *ol = (CAMetalLayer *)metal_layer;
        if (!disp_encode_clear_overlay_layer(d->device, pq, ol)) {
            rc = BS_CORE_ERR_DEVICE;
        } else if (d->cfg.stat_overlay_presents) {
            __atomic_fetch_add(d->cfg.stat_overlay_presents, 1ull, __ATOMIC_RELAXED);
        }
        [pq release];
    }
    return rc;
}
