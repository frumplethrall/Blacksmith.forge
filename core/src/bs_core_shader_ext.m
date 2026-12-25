/*
 * Blacksmith/core/src/bs_core_shader_ext.m
 * Core Lane 3 (core_shader), Layer 3.0f: plain Objective-C (-std=c23 -fno-objc-arc)
 * Option A striped pools and Metal 4 builders for depth-stencil states (bs_ds_id),
 * binary functions (bs_bin_func_id), visible function tables (bs_vft_id), TBDR tile
 * PSOs (bs_tile_pso_id), RT intersection function tables (bs_ift_id), and dynamic/
 * static linked, stitched-DAG, and multiview PSOs.
 *
 * Strictly depends downward on core_shader_{slots,build,reflect} and core_resource
 * (zero bs_core_t, zero C++, zero raw libc heap, zero ARC).
 */
#include "bs_core_shader_internal.h"
#include "bs_bellows_mem_ops.h"

#include "bs_bellows_lock.h"
#include <stddef.h>
#include <stdint.h>

#define CORE_SH_EXT_STRIPES 64u

typedef struct sh_ext_entry {
    id       obj;
    uint32_t gen;
} sh_ext_entry_t;

typedef struct sh_ds_entry {
    id<MTLDepthStencilState> obj;
    id<MTLDepthStencilState> depth_only;
    id<MTLDepthStencilState> stencil_only;
    uint32_t                 gen;
    uint8_t                  depth_active;
    uint8_t                  stencil_active;
    uint8_t                  _pad[2];
} sh_ds_entry_t;

struct core_shader_ext {
    bs_core_res_t                  *res;
    id<MTLDepthStencilState>        ds_noop;
    alignas(128) core_padded_lock_t slot_locks[CORE_SH_EXT_STRIPES];
    core_slot_pool_t                ds_states;
    core_slot_pool_t                bin_funcs;
    core_slot_pool_t                vfts;
    core_slot_pool_t                tile_psos;
    core_slot_pool_t                ifts;
    core_slot_pool_t                ml_psos;
};

static uint32_t sh_ext_next_gen(uint32_t g) {
    uint32_t n = g + 1u;
    return (n == 0u) ? 1u : n;
}

static int sh_ext_capture_on(const bs_core_shader_t *sh) {
    return (sh && sh->nibbler && bs_nibbler_get_mode(sh->nibbler) == BS_NIBBLER_CAPTURE) ? 1 : 0;
}

static void sh_ext_pool_destroy(core_shader_ext_t *ext, core_slot_pool_t *p) {
    uint32_t hw = core_slot_pool_high_water(p);
    for (uint32_t i = 1u; i < hw; i++) {
        sh_ext_entry_t *e = (sh_ext_entry_t *)core_slot_pool_at(p, i);
        if (!e) continue;
        id obj = e->obj;
        e->obj = nil;
        if (obj) {
            core_resource_release_on_teardown(ext->res, p->slot_kind, obj);
            [obj release];
        }
    }
    core_slot_pool_destroy(p);
}

static void sh_ds_pool_destroy(core_shader_ext_t *ext) {
    uint32_t hw = core_slot_pool_high_water(&ext->ds_states);
    for (uint32_t i = 1u; i < hw; i++) {
        sh_ds_entry_t *e = (sh_ds_entry_t *)core_slot_pool_at(&ext->ds_states, i);
        if (!e) continue;
        id<MTLDepthStencilState> obj   = e->obj;
        id<MTLDepthStencilState> d_obj = e->depth_only;
        id<MTLDepthStencilState> s_obj = e->stencil_only;
        e->obj          = nil;
        e->depth_only   = nil;
        e->stencil_only = nil;
        if (d_obj) {
            core_resource_release_on_teardown(ext->res, ~0u, d_obj);
            [d_obj release];
        }
        if (s_obj) {
            core_resource_release_on_teardown(ext->res, ~0u, s_obj);
            [s_obj release];
        }
        if (obj) {
            core_resource_release_on_teardown(ext->res, BS_CORE_SLOT_DEPTH_STENCIL, obj);
            [obj release];
        }
    }
    core_slot_pool_destroy(&ext->ds_states);
}

static uint64_t sh_ext_pool_install(core_shader_ext_t *ext, core_slot_pool_t *p, id obj) {
    if (!ext || !p || !obj) return 0ull;
    int added = core_resource_prepare_obj(ext->res, p->slot_kind, obj);
    uint32_t slot = core_slot_pool_alloc(p);
    sh_ext_entry_t *e = (sh_ext_entry_t *)core_slot_pool_at(p, slot);
    if (slot == 0u || !e) {
        core_resource_abort_prepare(ext->res, p->slot_kind, obj, added);
        return 0ull;
    }
    bs_lock_t *lk = &ext->slot_locks[slot & (CORE_SH_EXT_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    uint32_t gen = sh_ext_next_gen(e->gen);
    e->gen = gen;
    e->obj = [obj retain];
    bs_lock_unlock(lk);
    core_resource_commit_install(ext->res, p->slot_kind, slot, gen, obj, nil, 0u);
    return CORE_SH_PACK_ID(slot, gen);
}

static void sh_ext_pool_retire(core_shader_ext_t *ext, core_slot_pool_t *p,
                               uint64_t raw_id, uint64_t retire_serial) {
    if (!ext || !p || raw_id == 0ull) return;
    uint32_t slot = CORE_SH_ID_SLOT(raw_id);
    uint32_t gen  = CORE_SH_ID_GEN(raw_id);
    sh_ext_entry_t *e = (gen != 0u) ? (sh_ext_entry_t *)core_slot_pool_at(p, slot) : NULL;
    if (!e) return;
    id old = nil;
    int freed = 0;
    bs_lock_t *lk = &ext->slot_locks[slot & (CORE_SH_EXT_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    if (e->gen == gen) {
        old    = e->obj;
        e->obj = nil;
        e->gen = sh_ext_next_gen(gen);
        freed  = 1;
    }
    bs_lock_unlock(lk);
    if (freed) core_slot_pool_free(p, slot);
    if (old) {
        core_resource_retire_destroyed(ext->res, p->slot_kind, slot, gen, old, retire_serial);
        [old release];
    }
}

static id NS_RETURNS_RETAINED sh_ext_pool_copy(const core_shader_ext_t *ext,
                                               const core_slot_pool_t *p, uint64_t raw_id) {
    if (!ext || !p || raw_id == 0ull) return nil;
    uint32_t slot = CORE_SH_ID_SLOT(raw_id);
    uint32_t gen  = CORE_SH_ID_GEN(raw_id);
    const sh_ext_entry_t *e = (gen != 0u) ? (const sh_ext_entry_t *)core_slot_pool_at(p, slot) : NULL;
    if (!e) return nil;
    id obj = nil;
    bs_lock_t *lk = (bs_lock_t *)&ext->slot_locks[slot & (CORE_SH_EXT_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    if (e->gen == gen && e->obj) obj = [e->obj retain];
    bs_lock_unlock(lk);
    return obj;
}

static int sh_ext_pool_is_ready(const core_shader_ext_t *ext, const core_slot_pool_t *p, uint64_t raw_id) {
    if (!ext || !p || raw_id == 0ull) return 0;
    uint32_t slot = CORE_SH_ID_SLOT(raw_id);
    uint32_t gen  = CORE_SH_ID_GEN(raw_id);
    const sh_ext_entry_t *e = (gen != 0u) ? (const sh_ext_entry_t *)core_slot_pool_at(p, slot) : NULL;
    if (!e) return 0;
    bs_lock_t *lk = (bs_lock_t *)&ext->slot_locks[slot & (CORE_SH_EXT_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    int ok = (e->gen == gen && e->obj != nil) ? 1 : 0;
    bs_lock_unlock(lk);
    return ok;
}

/* ============================================================================
 * Lifecycle & Core-Private Retained (+1) Getters
 * ============================================================================ */

static MTLStencilDescriptor *NS_RETURNS_RETAINED make_stencil_desc(const bs_core_stencil_face_t *f) {
    MTLStencilDescriptor *sd = [[MTLStencilDescriptor alloc] init];
    sd.stencilFailureOperation   = (MTLStencilOperation)(f->fail_op & 7u);
    sd.depthFailureOperation     = (MTLStencilOperation)(f->depth_fail_op & 7u);
    sd.depthStencilPassOperation = (MTLStencilOperation)(f->pass_op & 7u);
    sd.stencilCompareFunction    = (MTLCompareFunction)(f->compare_func & 7u);
    sd.readMask                  = f->read_mask;
    sd.writeMask                 = f->write_mask;
    return sd;
}

static id<MTLDepthStencilState> NS_RETURNS_RETAINED make_ds_state(
    id<MTLDevice> dev, uint32_t cmp, uint8_t dwrite, uint8_t stencil_en,
    const bs_core_stencil_face_t *front, const bs_core_stencil_face_t *back) {
    if (!dev) return nil;
    id<MTLDepthStencilState> ds = nil;
    @autoreleasepool {
        MTLDepthStencilDescriptor *dd = [[MTLDepthStencilDescriptor alloc] init];
        dd.depthCompareFunction = (MTLCompareFunction)(cmp & 7u);
        dd.depthWriteEnabled    = dwrite ? YES : NO;
        if (stencil_en && front && back) {
            MTLStencilDescriptor *fs = make_stencil_desc(front);
            MTLStencilDescriptor *bs = make_stencil_desc(back);
            dd.frontFaceStencil = fs;
            dd.backFaceStencil  = bs;
            [fs release];
            [bs release];
        }
        ds = [dev newDepthStencilStateWithDescriptor:dd];
        [dd release];
    }
    return ds;
}

core_shader_ext_t *core_shader_ext_create(id<MTLDevice> device, bs_core_res_t *res) {
    if (!device || !res) return NULL;
    core_shader_ext_t *ext = (core_shader_ext_t *)bs_mem_host_alloc(
        NULL, sizeof(struct core_shader_ext), 128u);
    if (!ext) return NULL;
    (void)bs_mem_zero(NULL, ext, sizeof(struct core_shader_ext));
    ext->res     = res;
    ext->ds_noop = make_ds_state(device, 7u /* Always */, 0u, 0u, NULL, NULL);
    for (uint32_t i = 0u; i < CORE_SH_EXT_STRIPES; i++) {
        ext->slot_locks[i].lock = (bs_lock_t)BS_LOCK_INIT;
    }
    if (!ext->ds_noop) {
        core_shader_ext_destroy(ext);
        return NULL;
    }
    core_slot_pool_init(&ext->ds_states, (uint32_t)sizeof(sh_ds_entry_t),  6u, BS_CORE_SLOT_DEPTH_STENCIL);
    core_slot_pool_init(&ext->bin_funcs, (uint32_t)sizeof(sh_ext_entry_t), 6u, BS_CORE_SLOT_BINARY_FUNC);
    core_slot_pool_init(&ext->vfts,      (uint32_t)sizeof(sh_ext_entry_t), 6u, BS_CORE_SLOT_VIS_FUNC_TABLE);
    core_slot_pool_init(&ext->tile_psos, (uint32_t)sizeof(sh_ext_entry_t), 6u, BS_CORE_SLOT_TILE_PSO);
    core_slot_pool_init(&ext->ifts,      (uint32_t)sizeof(sh_ext_entry_t), 6u, BS_CORE_SLOT_ISECT_FUNC_TABLE);
    core_slot_pool_init(&ext->ml_psos,   (uint32_t)sizeof(sh_ext_entry_t), 6u, BS_CORE_SLOT_ML_PSO);
    return ext;
}

void core_shader_ext_destroy(core_shader_ext_t *ext) {
    if (!ext) return;
    @autoreleasepool {
        [ext->ds_noop release];
        ext->ds_noop = nil;
        sh_ds_pool_destroy(ext);
        sh_ext_pool_destroy(ext, &ext->bin_funcs);
        sh_ext_pool_destroy(ext, &ext->vfts);
        sh_ext_pool_destroy(ext, &ext->tile_psos);
        sh_ext_pool_destroy(ext, &ext->ifts);
        sh_ext_pool_destroy(ext, &ext->ml_psos);
    }
    bs_mem_host_free(NULL, ext);
}

id<MTLDepthStencilState> NS_RETURNS_RETAINED core_shader_copy_ds(
    const bs_core_shader_t *sh, bs_ds_id dsid, uint32_t aspect_mask) {
    if (!sh || !sh->ext || dsid.raw == 0ull) return nil;
    core_shader_ext_t *ext = sh->ext;
    uint32_t slot = CORE_SH_ID_SLOT(dsid.raw);
    uint32_t gen  = CORE_SH_ID_GEN(dsid.raw);
    const sh_ds_entry_t *e = (gen != 0u)
                                 ? (const sh_ds_entry_t *)core_slot_pool_at(&ext->ds_states, slot) : NULL;
    if (!e) return nil;
    id<MTLDepthStencilState> obj = nil;
    bs_lock_t *lk = &ext->slot_locks[slot & (CORE_SH_EXT_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    if (e->gen == gen && e->obj) {
        id<MTLDepthStencilState> pick = e->obj;
        if (aspect_mask == 0u) {
            pick = ext->ds_noop;
        } else if (aspect_mask == 1u) {
            if (e->stencil_active) pick = e->depth_only ? e->depth_only : ext->ds_noop;
        } else if (aspect_mask == 2u) {
            if (e->depth_active) pick = e->stencil_only ? e->stencil_only : ext->ds_noop;
        }
        obj = [pick retain];
    }
    bs_lock_unlock(lk);
    return obj;
}

id<MTL4BinaryFunction> NS_RETURNS_RETAINED core_shader_copy_bin_func(
    const bs_core_shader_t *sh, bs_bin_func_id bfid) {
    return (sh && sh->ext) ? (id<MTL4BinaryFunction>)sh_ext_pool_copy(sh->ext, &sh->ext->bin_funcs, bfid.raw) : nil;
}

id<MTLVisibleFunctionTable> NS_RETURNS_RETAINED core_shader_copy_vft(
    const bs_core_shader_t *sh, bs_vft_id vid) {
    return (sh && sh->ext) ? (id<MTLVisibleFunctionTable>)sh_ext_pool_copy(sh->ext, &sh->ext->vfts, vid.raw) : nil;
}

id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_copy_tile_pso(
    const bs_core_shader_t *sh, bs_tile_pso_id tid) {
    return (sh && sh->ext) ? (id<MTLRenderPipelineState>)sh_ext_pool_copy(sh->ext, &sh->ext->tile_psos, tid.raw) : nil;
}

id<MTLIntersectionFunctionTable> NS_RETURNS_RETAINED core_shader_copy_ift(
    const bs_core_shader_t *sh, bs_ift_id iid) {
    return (sh && sh->ext) ? (id<MTLIntersectionFunctionTable>)sh_ext_pool_copy(sh->ext, &sh->ext->ifts, iid.raw) : nil;
}

id<MTL4MachineLearningPipelineState> NS_RETURNS_RETAINED core_shader_copy_ml_pso(
    const bs_core_shader_t *sh, bs_ml_pso_id mid) {
    return (sh && sh->ext)
               ? (id<MTL4MachineLearningPipelineState>)sh_ext_pool_copy(sh->ext, &sh->ext->ml_psos, mid.raw)
               : nil;
}

/* ============================================================================
 * Depth-Stencil States (bs_ds_id)
 * ============================================================================ */

static uint64_t sh_ext_install_ds_slot(core_shader_ext_t *ext, id<MTLDepthStencilState> ds,
                                       id<MTLDepthStencilState> ds_d, id<MTLDepthStencilState> ds_s,
                                       uint8_t depth_active, uint8_t stencil_active) {
    if (!ext || !ds) return 0ull;
    int added = core_resource_prepare_obj(ext->res, BS_CORE_SLOT_DEPTH_STENCIL, ds);
    uint32_t slot = core_slot_pool_alloc(&ext->ds_states);
    sh_ds_entry_t *e = (sh_ds_entry_t *)core_slot_pool_at(&ext->ds_states, slot);
    if (slot == 0u || !e) {
        core_resource_abort_prepare(ext->res, BS_CORE_SLOT_DEPTH_STENCIL, ds, added);
        return 0ull;
    }
    bs_lock_t *lk = &ext->slot_locks[slot & (CORE_SH_EXT_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    uint32_t gen = sh_ext_next_gen(e->gen);
    e->gen            = gen;
    e->obj            = [ds retain];
    e->depth_only     = ds_d ? [ds_d retain] : nil;
    e->stencil_only   = ds_s ? [ds_s retain] : nil;
    e->depth_active   = depth_active;
    e->stencil_active = stencil_active;
    bs_lock_unlock(lk);
    core_resource_commit_install(ext->res, BS_CORE_SLOT_DEPTH_STENCIL, slot, gen, ds, nil, 0u);
    if (ds_d) core_resource_note_live_obj(ext->res);
    if (ds_s) core_resource_note_live_obj(ext->res);
    return CORE_SH_PACK_ID(slot, gen);
}

bs_ds_id core_shader_ext_vt_create_ds(bs_core_shader_t *sh, const bs_core_ds_stencil_desc_t *p) {
    if (!sh || !sh->ext || !sh->device || !p) return (bs_ds_id){ 0ull };
    uint8_t depth_active   = ((p->depth_compare_func & 7u) != 7u || p->depth_write_enable != 0u) ? 1u : 0u;
    uint8_t stencil_active = p->stencil_enable ? 1u : 0u;
    id<MTLDepthStencilState> ds   = make_ds_state(sh->device, p->depth_compare_func,
                                                  p->depth_write_enable, stencil_active,
                                                  &p->front, &p->back);
    id<MTLDepthStencilState> ds_d = nil;
    id<MTLDepthStencilState> ds_s = nil;
    if (ds && depth_active && stencil_active) {
        ds_d = make_ds_state(sh->device, p->depth_compare_func, p->depth_write_enable, 0u, NULL, NULL);
        ds_s = make_ds_state(sh->device, 7u /* Always */, 0u, 1u, &p->front, &p->back);
        if (!ds_d || !ds_s) {
            [ds_d release]; [ds_s release]; [ds release];
            ds = nil; ds_d = nil; ds_s = nil;
        }
    }
    if (!ds) {
        bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                         "ds_state_alloc_fail", __func__, 0u, 0u,
                         BS_NIB_FMT_U32, "stencil", p->stencil_enable);
        return (bs_ds_id){ 0ull };
    }
    uint64_t raw = sh_ext_install_ds_slot(sh->ext, ds, ds_d, ds_s, depth_active, stencil_active);
    [ds_d release];
    [ds_s release];
    [ds release];
    return (bs_ds_id){ raw };
}

void core_shader_ext_vt_destroy_ds(bs_core_shader_t *sh, bs_ds_id dsid, uint64_t retire_serial) {
    if (!sh || !sh->ext || dsid.raw == 0ull) return;
    core_shader_ext_t *ext = sh->ext;
    uint32_t slot = CORE_SH_ID_SLOT(dsid.raw);
    uint32_t gen  = CORE_SH_ID_GEN(dsid.raw);
    sh_ds_entry_t *e = (gen != 0u) ? (sh_ds_entry_t *)core_slot_pool_at(&ext->ds_states, slot) : NULL;
    if (!e) return;
    id<MTLDepthStencilState> old = nil, old_d = nil, old_s = nil;
    int freed = 0;
    bs_lock_t *lk = &ext->slot_locks[slot & (CORE_SH_EXT_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    if (e->gen == gen) {
        old               = e->obj;
        old_d             = e->depth_only;
        old_s             = e->stencil_only;
        e->obj            = nil;
        e->depth_only     = nil;
        e->stencil_only   = nil;
        e->depth_active   = 0u;
        e->stencil_active = 0u;
        e->gen            = sh_ext_next_gen(gen);
        freed             = 1;
    }
    bs_lock_unlock(lk);
    if (freed) core_slot_pool_free(&ext->ds_states, slot);
    if (old) {
        core_resource_retire_destroyed(ext->res, BS_CORE_SLOT_DEPTH_STENCIL, slot, gen, old, retire_serial);
        [old release];
    }
    if (old_d) {
        core_resource_retire_obj(ext->res, old_d, ~0u, 0u, 0u, retire_serial);
        [old_d release];
    }
    if (old_s) {
        core_resource_retire_obj(ext->res, old_s, ~0u, 0u, 0u, retire_serial);
        [old_s release];
    }
}

/* ============================================================================
 * Binary Functions & Dynamic/Static Linking Helpers
 * ============================================================================ */

bs_bin_func_id core_shader_ext_vt_compile_bin_func(bs_core_shader_t *sh, bs_lib_id lib_id,
                                                   const bs_core_binary_func_desc_t *desc,
                                                   const bs_core_spec_const_t *specs, uint32_t spec_cnt) {
    id<MTL4Compiler> compiler = sh ? core_shader_compiler(sh) : nil;
    if (!sh || !sh->ext || !compiler || !desc || desc->entry[0] == '\0') return (bs_bin_func_id){ 0ull };
    id<MTLLibrary> lib = core_shader_copy_lib(sh, lib_id);
    if (!lib) return (bs_bin_func_id){ 0ull };

    id<MTL4BinaryFunction> bf = nil;
    @autoreleasepool {
        MTL4FunctionDescriptor *fd = core_shader_make_func_desc(sh->nibbler, lib, desc->entry, specs, spec_cnt);
        if (fd) {
            MTL4BinaryFunctionDescriptor *bfd = [[MTL4BinaryFunctionDescriptor alloc] init];
            bfd.name = (desc->bin_name[0] != '\0')
                           ? [NSString stringWithUTF8String:desc->bin_name]
                           : [NSString stringWithUTF8String:desc->entry];
            bfd.functionDescriptor = fd;
            [fd release];
            MTL4BinaryFunctionOptions opts = MTL4BinaryFunctionOptionNone;
            if (desc->options & BS_CORE_BINFUNC_PIPELINE_INDEPENDENT) {
                opts |= MTL4BinaryFunctionOptionPipelineIndependent;
            }
            bfd.options = opts;
            NSError *err = nil;
            bf = [compiler newBinaryFunctionWithDescriptor:bfd
                                       compilerTaskOptions:core_shader_lookup_opts(sh)
                                                     error:&err];
            [bfd release];
            if (!bf) {
                bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                                 "bin_func_compile_fail", __func__, desc->slot, 0u,
                                 BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
            }
        }
    }
    [lib release];
    if (!bf) return (bs_bin_func_id){ 0ull };
    uint64_t raw = sh_ext_pool_install(sh->ext, &sh->ext->bin_funcs, bf);
    [bf release];
    return (bs_bin_func_id){ raw };
}

void core_shader_ext_vt_destroy_bin_func(bs_core_shader_t *sh, bs_bin_func_id bfid,
                                         uint64_t retire_serial) {
    if (sh && sh->ext) sh_ext_pool_retire(sh->ext, &sh->ext->bin_funcs, bfid.raw, retire_serial);
}

int core_shader_ext_vt_is_bin_func_ready(const bs_core_shader_t *sh, bs_bin_func_id bfid) {
    return (sh && sh->ext) ? sh_ext_pool_is_ready(sh->ext, &sh->ext->bin_funcs, bfid.raw) : 0;
}

static bs_pso_id install_sync_render_pso(bs_core_shader_t *sh, const bs_core_pso_desc_t *pkt,
                                         id<MTLRenderPipelineState> pso) {
    if (!sh || !pkt || !pso) return (bs_pso_id){ 0ull };
    bs_core_pso_manifest_t mf;
    (void)bs_mem_zero(NULL, &mf, sizeof(mf));
    bs_core_hw_scope_t hs;
    core_shader_copy_hw_scope(sh, &hs);
    uint32_t max_bufs = hs.max_arg_buf_binds ? hs.max_arg_buf_binds : 31u;
    uint8_t did_slot = ((pkt->pso_flags & BS_CORE_PSO_FLAG_USES_DRAW_ID) != 0u &&
                        pkt->draw_id_buf_slot < max_bufs)
                           ? (uint8_t)pkt->draw_id_buf_slot : BS_CORE_SLOT_UNSET;
    if (sh_ext_capture_on(sh)) {
        core_shader_extract_render_manifest(pso.reflection, &hs, (uint32_t)did_slot, &mf);
    }
    core_shader_pass_sig_from_pso(pkt, &mf.pass_sig);
    int no_rast = ((pkt->pso_flags & BS_CORE_PSO_FLAG_RASTER_DISCARD) != 0u) ? 1 : 0;
    uint8_t tbdr_meta = core_shader_compute_tbdr_meta(pkt->pso_flags, pkt->blend_enable,
                                                      pkt->extra_color_count,
                                                      pkt->extra_blend_enable, 0, no_rast);
    return core_shader_install_sync_pso(sh, pso, 0u, did_slot, 1u, tbdr_meta, &mf);
}

static MTL4StaticLinkingDescriptor *NS_RETURNS_RETAINED build_static_linking_desc(
    const bs_core_shader_t *sh, const bs_core_func_ref_t *refs,
    const bs_lib_id *lib_ids, uint32_t count, int export_handles) {
    if (!refs || !lib_ids || count == 0u) return nil;
    NSMutableArray<MTL4FunctionDescriptor *> *arr = [NSMutableArray array];
    uint32_t cnt = (count <= 8u) ? count : 8u;
    for (uint32_t i = 0u; i < cnt; i++) {
        id<MTLLibrary> sl = core_shader_copy_lib(sh, lib_ids[i]);
        if (!sl) continue;
        MTL4FunctionDescriptor *fd = core_shader_make_func_desc(sh ? sh->nibbler : NULL, sl, refs[i].entry, NULL, 0u);
        [sl release];
        if (fd) {
            [arr addObject:fd];
            [fd release];
        }
    }
    if (arr.count == 0u) return nil;
    MTL4StaticLinkingDescriptor *sld = [[MTL4StaticLinkingDescriptor alloc] init];
    if (export_handles) sld.functionDescriptors        = arr;
    else                sld.privateFunctionDescriptors = arr;
    return sld;
}

static NSArray<id<MTL4BinaryFunction>> *build_bin_func_array(const bs_core_shader_t *sh,
                                                             const bs_bin_func_id *bins,
                                                             uint32_t count) {
    NSMutableArray<id<MTL4BinaryFunction>> *arr = [NSMutableArray array];
    if (!bins) return arr;
    uint32_t cnt = (count <= BS_CORE_MAX_LINKED_FUNCS) ? count : BS_CORE_MAX_LINKED_FUNCS;
    for (uint32_t i = 0u; i < cnt; i++) {
        id<MTL4BinaryFunction> bf = core_shader_copy_bin_func(sh, bins[i]);
        if (bf) {
            [arr addObject:bf];
            [bf release];
        }
    }
    return arr;
}

/* ============================================================================
 * Linked, Stitched, Tile & Multiview PSO Builders
 * ============================================================================ */

bs_pso_id core_shader_ext_vt_create_linked_pso(
    bs_core_shader_t *sh, const bs_core_linked_pso_desc_t *desc,
    bs_lib_id vlib_id, bs_lib_id flib_id,
    const bs_lib_id *vs_static_libs, uint32_t vs_static_cnt,
    const bs_lib_id *fs_static_libs, uint32_t fs_static_cnt,
    const bs_bin_func_id *vs_bins, uint32_t vs_bin_cnt,
    const bs_bin_func_id *fs_bins, uint32_t fs_bin_cnt) {
    id<MTL4Compiler> compiler = sh ? core_shader_compiler(sh) : nil;
    if (!sh || !compiler || !desc) return (bs_pso_id){ 0ull };
    const bs_core_pso_desc_t *pkt = &desc->pso;
    int has_fs = (pkt->fs_entry[0] != '\0') ? 1 : 0;
    id<MTLLibrary> vlib = core_shader_copy_lib(sh, vlib_id);
    id<MTLLibrary> flib = has_fs ? core_shader_copy_lib(sh, flib_id) : nil;
    if (!vlib || (has_fs && !flib)) {
        [vlib release];
        [flib release];
        return (bs_pso_id){ 0ull };
    }

    id<MTLRenderPipelineState> pso = nil;
    @autoreleasepool {
        MTL4RenderPipelineDescriptor *rpd = core_shader_build_rpd(
            sh, pkt, vlib, flib, has_fs, 0, NULL, 0u, NULL, 0u);
        if (rpd) {
            rpd.supportIndirectCommandBuffers = MTL4IndirectCommandBufferSupportStateDisabled;
            rpd.supportVertexBinaryLinking    = (desc->support_binary_linking & 1u) ? YES : NO;
            rpd.supportFragmentBinaryLinking  = (desc->support_binary_linking & 2u) ? YES : NO;

            MTL4StaticLinkingDescriptor *vsld = build_static_linking_desc(
                sh, desc->vs_static, vs_static_libs, vs_static_cnt, 0);
            if (vsld) { rpd.vertexStaticLinkingDescriptor = vsld; [vsld release]; }
            MTL4StaticLinkingDescriptor *fsld = build_static_linking_desc(
                sh, desc->fs_static, fs_static_libs, fs_static_cnt, 0);
            if (fsld) { rpd.fragmentStaticLinkingDescriptor = fsld; [fsld release]; }

            MTL4RenderPipelineDynamicLinkingDescriptor *dld = nil;
            if (vs_bin_cnt > 0u || fs_bin_cnt > 0u) {
                dld = [[MTL4RenderPipelineDynamicLinkingDescriptor alloc] init];
                if (vs_bin_cnt > 0u) {
                    dld.vertexLinkingDescriptor.binaryLinkedFunctions =
                        build_bin_func_array(sh, vs_bins, vs_bin_cnt);
                    if (desc->max_call_stack_depth > 0u) {
                        dld.vertexLinkingDescriptor.maxCallStackDepth = desc->max_call_stack_depth;
                    }
                }
                if (fs_bin_cnt > 0u) {
                    dld.fragmentLinkingDescriptor.binaryLinkedFunctions =
                        build_bin_func_array(sh, fs_bins, fs_bin_cnt);
                    if (desc->max_call_stack_depth > 0u) {
                        dld.fragmentLinkingDescriptor.maxCallStackDepth = desc->max_call_stack_depth;
                    }
                }
            }
            NSError *err = nil;
            pso = [compiler newRenderPipelineStateWithDescriptor:rpd
                                        dynamicLinkingDescriptor:dld
                                             compilerTaskOptions:core_shader_lookup_opts(sh)
                                                           error:&err];
            [dld release];
            [rpd release];
            if (!pso) {
                bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                                 "linked_pso_compile_fail", __func__, pkt->slot, 0u,
                                 BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
            }
        }
    }
    [vlib release];
    [flib release];
    bs_pso_id pid = install_sync_render_pso(sh, pkt, pso);
    [pso release];
    return pid;
}

bs_cpso_id core_shader_ext_vt_create_linked_cpso(
    bs_core_shader_t *sh, const bs_core_linked_compute_pso_desc_t *desc,
    bs_lib_id clib_id, const bs_lib_id *static_libs, uint32_t static_cnt,
    const bs_bin_func_id *bins, uint32_t bin_cnt) {
    id<MTL4Compiler> compiler = sh ? core_shader_compiler(sh) : nil;
    if (!sh || !compiler || !desc) return (bs_cpso_id){ 0ull };
    const bs_core_compute_pso_desc_t *pkt = &desc->pso;
    id<MTLLibrary> clib = core_shader_copy_lib(sh, clib_id);
    if (!clib) return (bs_cpso_id){ 0ull };

    id<MTLComputePipelineState> cpso = nil;
    @autoreleasepool {
        MTL4ComputePipelineDescriptor *cpd = core_shader_build_comp_desc(
            sh, pkt, clib, desc->spec_consts, desc->spec_const_count);
        if (cpd) {
            cpd.supportBinaryLinking = (desc->support_binary_linking != 0u || bin_cnt > 0u) ? YES : NO;
            MTL4StaticLinkingDescriptor *sld = build_static_linking_desc(
                sh, desc->statics, static_libs, static_cnt, 1);
            if (sld) { cpd.staticLinkingDescriptor = sld; [sld release]; }

            MTL4PipelineStageDynamicLinkingDescriptor *dld = nil;
            if (bin_cnt > 0u) {
                dld = [[MTL4PipelineStageDynamicLinkingDescriptor alloc] init];
                dld.binaryLinkedFunctions = build_bin_func_array(sh, bins, bin_cnt);
                if (desc->max_call_stack_depth > 0u) dld.maxCallStackDepth = desc->max_call_stack_depth;
            }
            NSError *err = nil;
            cpso = [compiler newComputePipelineStateWithDescriptor:cpd
                                          dynamicLinkingDescriptor:dld
                                               compilerTaskOptions:core_shader_lookup_opts(sh)
                                                             error:&err];
            [dld release];
            [cpd release];
            if (!cpso) {
                bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                                 "linked_cpso_compile_fail", __func__, pkt->slot, 0u,
                                 BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
            }
        }
    }
    [clib release];
    if (!cpso) return (bs_cpso_id){ 0ull };
    bs_core_pso_manifest_t mf;
    (void)bs_mem_zero(NULL, &mf, sizeof(mf));
    if (sh_ext_capture_on(sh)) {
        bs_core_hw_scope_t hs;
        core_shader_copy_hw_scope(sh, &hs);
        core_shader_extract_compute_manifest(cpso.reflection, &hs, &mf);
    }
    bs_cpso_id cid = core_shader_install_sync_cpso(sh, cpso, &mf);
    [cpso release];
    return cid;
}

static MTL4StitchedFunctionDescriptor *NS_RETURNS_RETAINED build_stitched_func_desc(
    id<MTLLibrary> slib, const bs_core_stitched_func_desc_t *fs_stitch) {
    NSMutableArray<MTL4FunctionDescriptor *> *fdescs = [NSMutableArray array];
    for (uint32_t i = 0u; i < fs_stitch->fn_count; i++) {
        MTL4FunctionDescriptor *fd = core_shader_make_func_desc(NULL, slib, fs_stitch->fn_names[i], NULL, 0u);
        if (fd) {
            [fdescs addObject:fd];
            [fd release];
        }
    }
    NSMutableArray<MTLFunctionStitchingFunctionNode *> *built_nodes = [NSMutableArray array];
    for (uint32_t i = 0u; i < fs_stitch->node_count; i++) {
        const bs_core_stitch_node_t *sn = &fs_stitch->nodes[i];
        NSMutableArray<id<MTLFunctionStitchingNode>> *args = [NSMutableArray array];
        uint32_t ac = (sn->arg_count <= 8u) ? sn->arg_count : 8u;
        for (uint32_t a = 0u; a < ac; a++) {
            int32_t src = sn->arg_sources[a];
            if (src < 0) {
                NSUInteger in_idx = (NSUInteger)(-(src + 1));
                MTLFunctionStitchingInputNode *in_node =
                    [[MTLFunctionStitchingInputNode alloc] initWithArgumentIndex:in_idx];
                [args addObject:in_node];
                [in_node release];
            } else if ((uint32_t)src < built_nodes.count) {
                [args addObject:built_nodes[(NSUInteger)src]];
            } else {
                return nil;
            }
        }
        MTLFunctionStitchingFunctionNode *fn =
            [[MTLFunctionStitchingFunctionNode alloc] initWithName:[NSString stringWithUTF8String:sn->func_name]
                                                         arguments:args
                                               controlDependencies:@[]];
        [built_nodes addObject:fn];
        [fn release];
    }
    MTLFunctionStitchingFunctionNode *out_node = built_nodes.lastObject;
    NSArray<MTLFunctionStitchingFunctionNode *> *inner_nodes =
        (built_nodes.count > 1u)
            ? [built_nodes subarrayWithRange:NSMakeRange(0, built_nodes.count - 1u)]
            : @[];
    MTLFunctionStitchingGraph *graph =
        [[MTLFunctionStitchingGraph alloc] initWithFunctionName:[NSString stringWithUTF8String:fs_stitch->stitched_name]
                                                          nodes:inner_nodes
                                                     outputNode:out_node
                                                     attributes:@[]];
    MTL4StitchedFunctionDescriptor *sfd = [[MTL4StitchedFunctionDescriptor alloc] init];
    sfd.functionGraph       = graph;
    sfd.functionDescriptors = fdescs;
    [graph release];
    return sfd;
}

bs_pso_id core_shader_ext_vt_create_stitched_pso(
    bs_core_shader_t *sh, const bs_core_pso_desc_t *base_pso,
    const bs_core_stitched_func_desc_t *fs_stitch,
    bs_lib_id vlib_id, bs_lib_id flib_id, bs_lib_id slib_id) {
    id<MTL4Compiler> compiler = sh ? core_shader_compiler(sh) : nil;
    if (!sh || !compiler || !base_pso || !fs_stitch ||
        fs_stitch->node_count == 0u || fs_stitch->node_count > 8u ||
        fs_stitch->fn_count == 0u || fs_stitch->fn_count > 8u) {
        return (bs_pso_id){ 0ull };
    }
    int has_fs = (base_pso->fs_entry[0] != '\0') ? 1 : 0;
    id<MTLLibrary> vlib = core_shader_copy_lib(sh, vlib_id);
    id<MTLLibrary> flib = has_fs ? core_shader_copy_lib(sh, flib_id) : nil;
    id<MTLLibrary> slib = core_shader_copy_lib(sh, slib_id);
    if (!vlib || !slib || (has_fs && !flib)) {
        [vlib release];
        [flib release];
        [slib release];
        return (bs_pso_id){ 0ull };
    }

    id<MTLRenderPipelineState> pso = nil;
    @autoreleasepool {
        MTL4StitchedFunctionDescriptor *sfd = build_stitched_func_desc(slib, fs_stitch);
        if (sfd) {
            MTL4RenderPipelineDescriptor *rpd = core_shader_build_rpd(
                sh, base_pso, vlib, flib, has_fs, 0, NULL, 0u, NULL, 0u);
            if (rpd) {
                rpd.supportIndirectCommandBuffers = MTL4IndirectCommandBufferSupportStateDisabled;
                MTL4StaticLinkingDescriptor *sld = [[MTL4StaticLinkingDescriptor alloc] init];
                sld.functionDescriptors = @[ sfd ];
                rpd.fragmentStaticLinkingDescriptor = sld;
                [sld release];

                NSError *err = nil;
                pso = [compiler newRenderPipelineStateWithDescriptor:rpd
                                                 compilerTaskOptions:core_shader_lookup_opts(sh)
                                                               error:&err];
                [rpd release];
                if (!pso) {
                    bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                                     "stitched_pso_compile_fail", __func__, base_pso->slot, 0u,
                                     BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
                }
            }
            [sfd release];
        }
    }
    [vlib release];
    [flib release];
    [slib release];
    bs_pso_id pid = install_sync_render_pso(sh, base_pso, pso);
    [pso release];
    return pid;
}

bs_tile_pso_id core_shader_ext_vt_create_tile_pso(bs_core_shader_t *sh,
                                                  const bs_core_tile_pso_desc_t *desc,
                                                  bs_lib_id lib_id) {
    id<MTL4Compiler> compiler = sh ? core_shader_compiler(sh) : nil;
    if (!sh || !sh->ext || !compiler || !desc || desc->tile_entry[0] == '\0') {
        return (bs_tile_pso_id){ 0ull };
    }
    if (sh->res) {
        bs_core_caps_t caps;
        bs_core_resource_get_contract_v1()->get_caps(sh->res, &caps);
        if ((caps.flags & BS_CORE_CAP_TILE_SHADERS) == 0u) {
            bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_WARN,
                             "temper_tile_fenced", __func__, 0u, 0u,
                             BS_NIB_FMT_U32, "gpu_family", caps.gpu_family);
            return (bs_tile_pso_id){ 0ull };
        }
    }
    id<MTLLibrary> lib = core_shader_copy_lib(sh, lib_id);
    if (!lib) return (bs_tile_pso_id){ 0ull };

    id<MTLRenderPipelineState> pso = nil;
    @autoreleasepool {
        MTL4FunctionDescriptor *tfd = core_shader_make_func_desc(sh->nibbler, lib, desc->tile_entry, NULL, 0u);
        if (tfd) {
            MTL4TileRenderPipelineDescriptor *tpd = [[MTL4TileRenderPipelineDescriptor alloc] init];
            tpd.tileFunctionDescriptor         = tfd;
            [tfd release];
            tpd.rasterSampleCount              = (desc->sample_count > 0u) ? desc->sample_count : 1u;
            tpd.threadgroupSizeMatchesTileSize = desc->threadgroup_matches_tile ? YES : NO;
            if (desc->max_threads_per_tg > 0u) tpd.maxTotalThreadsPerThreadgroup = desc->max_threads_per_tg;
            uint32_t cc = (desc->color_count <= BS_CORE_MAX_COLOR_ATTS) ? desc->color_count : BS_CORE_MAX_COLOR_ATTS;
            for (uint32_t i = 0u; i < cc; i++) {
                tpd.colorAttachments[i].pixelFormat = (MTLPixelFormat)desc->color_formats[i];
            }
            NSError *err = nil;
            pso = [compiler newRenderPipelineStateWithDescriptor:tpd
                                             compilerTaskOptions:core_shader_lookup_opts(sh)
                                                           error:&err];
            [tpd release];
            if (!pso) {
                bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                                 "tile_pso_compile_fail", __func__, desc->slot, 0u,
                                 BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
            }
        }
    }
    [lib release];
    if (!pso) return (bs_tile_pso_id){ 0ull };
    uint64_t raw = sh_ext_pool_install(sh->ext, &sh->ext->tile_psos, pso);
    [pso release];
    return (bs_tile_pso_id){ raw };
}

void core_shader_ext_vt_destroy_tile_pso(bs_core_shader_t *sh, bs_tile_pso_id tid,
                                         uint64_t retire_serial) {
    if (sh && sh->ext) sh_ext_pool_retire(sh->ext, &sh->ext->tile_psos, tid.raw, retire_serial);
}

int core_shader_ext_vt_is_tile_pso_ready(const bs_core_shader_t *sh, bs_tile_pso_id tid) {
    return (sh && sh->ext) ? sh_ext_pool_is_ready(sh->ext, &sh->ext->tile_psos, tid.raw) : 0;
}

bs_pso_id core_shader_ext_vt_create_multiview_pso(bs_core_shader_t *sh,
                                                  const bs_core_pso_desc_t *p,
                                                  bs_lib_id vlib_id, bs_lib_id flib_id,
                                                  uint32_t max_amp) {
    id<MTL4Compiler> compiler = sh ? core_shader_compiler(sh) : nil;
    if (!sh || !compiler || !p) return (bs_pso_id){ 0ull };
    if (max_amp > 1u && sh->res) {
        bs_core_caps_t caps;
        bs_core_resource_get_contract_v1()->get_caps(sh->res, &caps);
        if ((caps.flags & BS_CORE_CAP_MULTIVIEW) == 0u) {
            bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_WARN,
                             "temper_multiview_fenced", __func__, max_amp, 0u,
                             BS_NIB_FMT_U32, "gpu_family", caps.gpu_family);
            return (bs_pso_id){ 0ull };
        }
    }
    int has_fs = (p->fs_entry[0] != '\0') ? 1 : 0;
    id<MTLLibrary> vlib = core_shader_copy_lib(sh, vlib_id);
    id<MTLLibrary> flib = has_fs ? core_shader_copy_lib(sh, flib_id) : nil;
    if (!vlib || (has_fs && !flib)) {
        [vlib release];
        [flib release];
        return (bs_pso_id){ 0ull };
    }

    id<MTLRenderPipelineState> pso = nil;
    @autoreleasepool {
        MTL4RenderPipelineDescriptor *rpd = core_shader_build_rpd(
            sh, p, vlib, flib, has_fs, 0, NULL, 0u, NULL, 0u);
        if (rpd) {
            rpd.supportIndirectCommandBuffers = MTL4IndirectCommandBufferSupportStateDisabled;
            rpd.maxVertexAmplificationCount   = (max_amp > 0u) ? (NSUInteger)max_amp : 1u;
            NSError *err = nil;
            pso = [compiler newRenderPipelineStateWithDescriptor:rpd
                                             compilerTaskOptions:core_shader_lookup_opts(sh)
                                                           error:&err];
            [rpd release];
            if (!pso) {
                bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                                 "multiview_pso_compile_fail", __func__, p->slot, max_amp,
                                 BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
            }
        }
    }
    [vlib release];
    [flib release];
    bs_pso_id pid = install_sync_render_pso(sh, p, pso);
    [pso release];
    return pid;
}

/* ============================================================================
 * Visible Function Tables (bs_vft_id) & RT Intersection Function Tables (bs_ift_id)
 * ============================================================================ */

static id<MTLFunctionHandle> resolve_one_func_handle(
    const bs_core_shader_t *sh,
    id<MTLComputePipelineState> cpso, id<MTLRenderPipelineState> rpso,
    MTLRenderStages stage, bs_bin_func_id bfid, const char *name) {
    if (BS_BIN_FUNC_ID_IS_VALID(bfid)) {
        id<MTL4BinaryFunction> bf = core_shader_copy_bin_func(sh, bfid);
        if (!bf) return nil;
        id<MTLFunctionHandle> fh = cpso
            ? [cpso functionHandleWithBinaryFunction:bf]
            : (rpso ? [rpso functionHandleWithBinaryFunction:bf stage:stage] : nil);
        [bf release];
        return fh;
    }
    if (name && name[0] != '\0') {
        NSString *nm = [NSString stringWithUTF8String:name];
        return cpso ? [cpso functionHandleWithName:nm]
                    : (rpso ? [rpso functionHandleWithName:nm stage:stage] : nil);
    }
    return nil;
}

bs_vft_id core_shader_ext_vt_create_vft(bs_core_shader_t *sh,
                                        const bs_core_vis_func_table_desc_t *desc,
                                        bs_pso_id rpso_id, bs_cpso_id cpso_id,
                                        const bs_bin_func_id *bins, uint32_t bin_cnt) {
    int has_opt_a_bins = (bins && bin_cnt > 0u) ? 1 : 0;
    uint32_t max_fc = (desc && (desc->bin_slots_ptr || has_opt_a_bins))
                          ? BS_CORE_MAX_LINKED_FUNCS : 16u;
    if (!sh || !sh->ext || !desc || desc->func_count == 0u || desc->func_count > max_fc) {
        return (bs_vft_id){ 0ull };
    }
    const char (*fnames)[48] = desc->bin_slots_ptr ? NULL : desc->func_names;
    const uint32_t *raw_bslots = desc->bin_slots_ptr ? desc->bin_slots_ptr : desc->bin_slots;

    id<MTLVisibleFunctionTable> vft = nil;
    int ok = 1;
    @autoreleasepool {
        MTLVisibleFunctionTableDescriptor *vtd =
            [MTLVisibleFunctionTableDescriptor visibleFunctionTableDescriptor];
        vtd.functionCount = desc->func_count;
        id<MTLComputePipelineState> cpso = desc->is_compute ? core_shader_copy_cpso(sh, cpso_id) : nil;
        id<MTLRenderPipelineState>  rpso = desc->is_compute ? nil : core_shader_copy_pso(sh, rpso_id);
        MTLRenderStages stg = (desc->stage_mask & BS_CORE_STAGE_VERTEX_BIT)
                                  ? MTLRenderStageVertex : MTLRenderStageFragment;
        if (desc->is_compute) {
            if (cpso) vft = [cpso newVisibleFunctionTableWithDescriptor:vtd];
        } else {
            if (rpso) vft = [rpso newVisibleFunctionTableWithDescriptor:vtd stage:stg];
        }
        if (vft) {
            for (uint32_t i = 0u; i < desc->func_count; i++) {
                bs_bin_func_id bid = (bins && i < bin_cnt) ? bins[i] : (bs_bin_func_id){ 0ull };
                const char *nm = (fnames && i < 16u) ? fnames[i] : NULL;
                uint32_t raw_slot = (raw_bslots && (desc->bin_slots_ptr || i < 16u))
                                        ? raw_bslots[i] : 0u;
                id<MTLFunctionHandle> fh = resolve_one_func_handle(sh, cpso, rpso, stg, bid, nm);
                int requested = (raw_slot != 0u ||
                                 BS_BIN_FUNC_ID_IS_VALID(bid) || (nm && nm[0] != '\0')) ? 1 : 0;
                if (fh) {
                    [vft setFunction:fh atIndex:i];
                } else if (requested) {
                    bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                                     "vft_resolve_handle_fail", __func__, desc->slot, i,
                                     BS_NIB_FMT_U32, "entry_idx", i);
                    ok = 0;
                    break;
                }
            }
        }
        [cpso release];
        [rpso release];
    }
    if (!vft || !ok) {
        [vft release];
        return (bs_vft_id){ 0ull };
    }
    uint64_t raw = sh_ext_pool_install(sh->ext, &sh->ext->vfts, vft);
    [vft release];
    return (bs_vft_id){ raw };
}

void core_shader_ext_vt_destroy_vft(bs_core_shader_t *sh, bs_vft_id vid, uint64_t retire_serial) {
    if (sh && sh->ext) sh_ext_pool_retire(sh->ext, &sh->ext->vfts, vid.raw, retire_serial);
}

bs_ift_id core_shader_ext_vt_create_ift(bs_core_shader_t *sh,
                                        const bs_core_rt_isect_table_desc_t *desc,
                                        bs_pso_id rpso_id, bs_cpso_id cpso_id,
                                        const bs_bin_func_id *bins, uint32_t bin_cnt) {
    if (!sh || !sh->ext || !desc || desc->func_count == 0u || desc->func_count > 16u) {
        return (bs_ift_id){ 0ull };
    }
    id<MTLIntersectionFunctionTable> ift = nil;
    int ok = 1;
    @autoreleasepool {
        MTLIntersectionFunctionTableDescriptor *itd =
            [MTLIntersectionFunctionTableDescriptor intersectionFunctionTableDescriptor];
        itd.functionCount = desc->func_count;
        id<MTLComputePipelineState> cpso = desc->is_compute ? core_shader_copy_cpso(sh, cpso_id) : nil;
        id<MTLRenderPipelineState>  rpso = desc->is_compute ? nil : core_shader_copy_pso(sh, rpso_id);
        MTLRenderStages stg = (desc->stage_mask & BS_CORE_STAGE_VERTEX_BIT)
                                  ? MTLRenderStageVertex : MTLRenderStageFragment;
        if (desc->is_compute) {
            if (cpso) ift = [cpso newIntersectionFunctionTableWithDescriptor:itd];
        } else {
            if (rpso) ift = [rpso newIntersectionFunctionTableWithDescriptor:itd stage:stg];
        }
        if (ift) {
            for (uint32_t i = 0u; i < desc->func_count; i++) {
                bs_bin_func_id bid = (bins && i < bin_cnt) ? bins[i] : (bs_bin_func_id){ 0ull };
                const char *nm = desc->func_names[i];
                id<MTLFunctionHandle> fh = resolve_one_func_handle(sh, cpso, rpso, stg, bid, nm);
                int requested = (desc->bin_slots[i] != 0u || BS_BIN_FUNC_ID_IS_VALID(bid) ||
                                 nm[0] != '\0') ? 1 : 0;
                if (fh) {
                    [ift setFunction:fh atIndex:i];
                } else if (requested) {
                    bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                                     "ift_resolve_handle_fail", __func__, desc->slot, i,
                                     BS_NIB_FMT_U32, "entry_idx", i);
                    ok = 0;
                    break;
                }
            }
        }
        [cpso release];
        [rpso release];
    }
    if (!ift || !ok) {
        [ift release];
        return (bs_ift_id){ 0ull };
    }
    uint64_t raw = sh_ext_pool_install(sh->ext, &sh->ext->ifts, ift);
    [ift release];
    return (bs_ift_id){ raw };
}

void core_shader_ext_vt_destroy_ift(bs_core_shader_t *sh, bs_ift_id iid, uint64_t retire_serial) {
    if (sh && sh->ext) sh_ext_pool_retire(sh->ext, &sh->ext->ifts, iid.raw, retire_serial);
}

bs_ml_pso_id core_shader_ext_vt_install_ml_pso(bs_core_shader_t *sh,
                                               const bs_core_ml_pso_desc_t *desc,
                                               bs_lib_id lib_id,
                                               uint64_t *out_intermediates_bytes) {
    bs_ml_pso_id invalid = { 0ull };
    id<MTL4Compiler> compiler = sh ? core_shader_compiler(sh) : nil;
    if (!sh || !sh->ext || !compiler || !desc || !BS_LIB_ID_IS_VALID(lib_id) ||
        desc->entry[0] == '\0' || desc->input_count > 8u) {
        return invalid;
    }
    if (sh->res) {
        bs_core_caps_t caps;
        bs_core_resource_get_contract_v1()->get_caps(sh->res, &caps);
        if ((caps.flags & BS_CORE_CAP_TENSOR) == 0u) {
            bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_WARN,
                             "temper_ml_pso_fenced", __func__, 0u, 0u,
                             BS_NIB_FMT_U32, "gpu_family", caps.gpu_family);
            return invalid;
        }
    }
    id<MTLLibrary> lib = core_shader_copy_lib(sh, lib_id);
    if (!lib) return invalid;

    id<MTL4MachineLearningPipelineState> pso = nil;
    @autoreleasepool {
        MTL4MachineLearningPipelineDescriptor *mpd = [[MTL4MachineLearningPipelineDescriptor alloc] init];
        MTL4FunctionDescriptor *fd = core_shader_make_func_desc(sh->nibbler, lib, desc->entry, NULL, 0u);
        mpd.machineLearningFunctionDescriptor = fd;
        [fd release];

        int ok = (fd != nil) ? 1 : 0;
        for (uint32_t i = 0u; i < desc->input_count && ok; i++) {
            uint32_t r = desc->input_ranks[i];
            if (r == 0u || r > 8u || desc->input_buf_idx[i] >= 31u) { ok = 0; break; }
            NSInteger vals[8];
            for (uint32_t k = 0u; k < r; k++) {
                if (desc->input_dims[i][k] <= 0) { ok = 0; break; }
                vals[k] = (NSInteger)desc->input_dims[i][k];
            }
            if (!ok) break;
            MTLTensorExtents *ext = [[MTLTensorExtents alloc] initWithRank:r values:vals];
            if (!ext) { ok = 0; break; }
            [mpd setInputDimensions:ext atBufferIndex:(NSInteger)desc->input_buf_idx[i]];
            [ext release];
        }
        if (ok) {
            NSError *err = nil;
            pso = [compiler newMachineLearningPipelineStateWithDescriptor:mpd error:&err];
            if (!pso) {
                bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                                 "ml_pso_compile_fail", __func__, desc->slot, 0u,
                                 BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
            }
        }
        [mpd release];
    }
    [lib release];
    if (!pso) return invalid;
    if (out_intermediates_bytes) *out_intermediates_bytes = (uint64_t)pso.intermediatesHeapSize;
    uint64_t raw = sh_ext_pool_install(sh->ext, &sh->ext->ml_psos, pso);
    [pso release];
    return (bs_ml_pso_id){ raw };
}

void core_shader_ext_vt_destroy_ml_pso(bs_core_shader_t *sh, bs_ml_pso_id mid,
                                       uint64_t retire_serial) {
    if (sh && sh->ext) sh_ext_pool_retire(sh->ext, &sh->ext->ml_psos, mid.raw, retire_serial);
}

uint64_t core_shader_ext_vt_ml_pso_inter_bytes(const bs_core_shader_t *sh, bs_ml_pso_id mid) {
    id<MTL4MachineLearningPipelineState> pso = core_shader_copy_ml_pso(sh, mid);
    if (!pso) return 0ull;
    uint64_t sz = (uint64_t)pso.intermediatesHeapSize;
    [pso release];
    return sz;
}
