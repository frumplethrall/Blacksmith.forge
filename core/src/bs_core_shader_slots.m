/*
 * Blacksmith/core/src/bs_core_shader_slots.m
 * Core Lane 3 (core_shader), Layer 3.0e: plain Objective-C (-std=c23 -fno-objc-arc)
 * Option A striped generation-tagged pools for bs_lib_id, bs_pso_id, and bs_cpso_id,
 * per-PSO reflection manifests & ICB/draw-ID flags, and core_resource retire accounting.
 *
 * Calls down strictly to bs_core_resource_slots.m and Bellows host memory (bs_mem_host_*).
 */
#include "bs_core_shader_internal.h"
#include "bs_bellows_mem_ops.h"

#include "bs_bellows_lock.h"
#include <stddef.h>
#include <stdint.h>

#define CORE_SH_SLOT_STRIPES 64u

enum core_sh_pso_state {
    CORE_SH_PSO_FREE      = 0u,
    CORE_SH_PSO_SUBMITTED = 1u,
    CORE_SH_PSO_READY     = 2u,
    CORE_SH_PSO_FAILED    = 3u,
};

typedef struct sh_lib_entry {
    id<MTLLibrary> published_lib;
    id<MTLLibrary> compile_lib;
    uint32_t       gen;
    uint8_t        state;
    uint8_t        uses_disc_ts;
    uint8_t        _pad[2];
} sh_lib_entry_t;

typedef struct sh_pso_entry {
    id<MTLRenderPipelineState> obj;
    bs_core_pso_manifest_t    *manifest; /* Lazy cold 256B block; kept reusable until destroy */
    uint32_t                   gen;
    uint8_t                    state;
    uint8_t                    icb_ok;
    uint8_t                    draw_id_slot;
    uint8_t                    uses_disc_ts;
} sh_pso_entry_t;

typedef struct sh_cpso_entry {
    id<MTLComputePipelineState> obj;
    bs_core_pso_manifest_t     *manifest; /* Lazy cold 256B block; allocated only when populated */
    uint32_t                    gen;
    uint8_t                     state;
    uint8_t                     _pad[3];
} sh_cpso_entry_t;

struct core_shader_slots {
    bs_core_res_t                  *res;
    uint32_t                        any_draw_id_slot;
    alignas(128) core_padded_lock_t slot_locks[CORE_SH_SLOT_STRIPES];
    core_slot_pool_t                libs;
    core_slot_pool_t                psos;
    core_slot_pool_t                cpsos;
};

static bs_lock_t *sh_stripe_lock(const core_shader_slots_t *st, uint32_t slot) {
    return (bs_lock_t *)&st->slot_locks[slot & (CORE_SH_SLOT_STRIPES - 1u)].lock;
}

static bs_core_pso_manifest_t *sh_manifest_prealloc(bs_core_pso_manifest_t *const *slot_ptr,
                                                    const bs_core_pso_manifest_t *mf) {
    if (!mf || (!mf->valid && !mf->pass_sig.valid)) return NULL;
    if (__atomic_load_n(slot_ptr, __ATOMIC_ACQUIRE) != NULL) return NULL;
    return (bs_core_pso_manifest_t *)bs_mem_host_calloc(NULL, 1u, sizeof(bs_core_pso_manifest_t));
}

static void sh_manifest_clear_locked(bs_core_pso_manifest_t *m) {
    if (!m) return;
    m->valid          = 0u;
    m->pass_sig.valid = 0u;
}

static uint32_t sh_next_gen(uint32_t g) {
    uint32_t n = g + 1u;
    return (n == 0u) ? 1u : n;
}

static uint32_t sh_pso_next_gen(uint32_t g) {
    uint32_t n = (g + 1u) & 0x00FFFFFFu;
    return (n == 0u) ? 1u : n;
}

uint8_t core_shader_compute_tbdr_meta(uint32_t pso_flags, uint32_t blend_enable,
                                      uint32_t extra_cnt, const uint32_t *extra_blend_en,
                                      int is_mesh, int no_rast) {
    uint32_t any_blend = (blend_enable != 0u) ? 1u : 0u;
    if (!any_blend && extra_blend_en) {
        uint32_t ec = (extra_cnt <= BS_CORE_MAX_COLOR_ATTS - 1u)
                          ? extra_cnt : (BS_CORE_MAX_COLOR_ATTS - 1u);
        for (uint32_t i = 0u; i < ec; i++) {
            if (extra_blend_en[i] != 0u) {
                any_blend = 1u;
                break;
            }
        }
    }
    uint32_t has_discard = ((pso_flags & (BS_CORE_PSO_FLAG_FS_DISCARD | BS_CORE_PSO_FLAG_ALPHA_TO_COVERAGE)) != 0u) ? 1u : 0u;
    uint32_t has_depth_o = ((pso_flags & BS_CORE_PSO_FLAG_FS_DEPTH_OUT)   != 0u) ? 1u : 0u;
    uint32_t has_flex    = ((pso_flags & BS_CORE_PSO_FLAG_FLEX_COLOR_MAP) != 0u) ? 1u : 0u;
    uint32_t lane = no_rast     ? BS_PSO_TBDR_LANE_SPECIAL
                  : any_blend   ? BS_PSO_TBDR_LANE_BLENDED
                  : has_discard ? BS_PSO_TBDR_LANE_DISCARD
                  :               BS_PSO_TBDR_LANE_OPAQUE;
    uint32_t meta = lane & BS_PSO_TBDR_LANE_MASK;
    if (has_discard) meta |= BS_PSO_TBDR_FLAG_DISCARD;
    if (any_blend)   meta |= BS_PSO_TBDR_FLAG_BLENDED;
    if (has_depth_o) meta |= BS_PSO_TBDR_FLAG_DEPTH_WR;
    if (has_flex)    meta |= BS_PSO_TBDR_FLAG_FLEX_MAP;
    if (is_mesh)     meta |= BS_PSO_TBDR_FLAG_MESH;
    if (no_rast)     meta |= BS_PSO_TBDR_FLAG_RAST_OFF;
    return (uint8_t)meta;
}

/* ============================================================================
 * Lifecycle
 * ============================================================================ */

core_shader_slots_t *core_shader_slots_create(bs_core_res_t *res) {
    if (!res) return NULL;
    core_shader_slots_t *st = (core_shader_slots_t *)bs_mem_host_alloc(
        NULL, sizeof(struct core_shader_slots), 128u);
    if (!st) return NULL;
    (void)bs_mem_zero(NULL, st, sizeof(struct core_shader_slots));
    st->res              = res;
    st->any_draw_id_slot = BS_CORE_SLOT_UNSET;
    for (uint32_t i = 0u; i < CORE_SH_SLOT_STRIPES; i++) {
        st->slot_locks[i].lock = (bs_lock_t)BS_LOCK_INIT;
    }
    core_slot_pool_init(&st->libs,  (uint32_t)sizeof(sh_lib_entry_t),  8u, BS_CORE_SLOT_LIBRARY);
    core_slot_pool_init(&st->psos,  (uint32_t)sizeof(sh_pso_entry_t),  7u, BS_CORE_SLOT_PSO);
    core_slot_pool_init(&st->cpsos, (uint32_t)sizeof(sh_cpso_entry_t), 7u, BS_CORE_SLOT_COMPUTE_PSO);
    return st;
}

void core_shader_slots_clear_compile_libs(core_shader_slots_t *st) {
    if (!st) return;
    @autoreleasepool {
        uint32_t hw = core_slot_pool_high_water(&st->libs);
        for (uint32_t i = 1u; i < hw; i++) {
            sh_lib_entry_t *e = (sh_lib_entry_t *)core_slot_pool_at(&st->libs, i);
            if (!e) continue;
            bs_lock_t *lk = sh_stripe_lock(st, i);
            bs_lock_lock(lk);
            id<MTLLibrary> comp = e->compile_lib;
            e->compile_lib = nil;
            bs_lock_unlock(lk);
            [comp release];
        }
    }
}

void core_shader_slots_destroy(core_shader_slots_t *st) {
    if (!st) return;
    @autoreleasepool {
        uint32_t lib_hw = core_slot_pool_high_water(&st->libs);
        for (uint32_t i = 1u; i < lib_hw; i++) {
            sh_lib_entry_t *e = (sh_lib_entry_t *)core_slot_pool_at(&st->libs, i);
            if (!e) continue;
            id<MTLLibrary> pub  = e->published_lib;
            id<MTLLibrary> comp = e->compile_lib;
            e->published_lib = nil;
            e->compile_lib   = nil;
            if (pub) {
                core_resource_release_on_teardown(st->res, BS_CORE_SLOT_LIBRARY, pub);
                [pub release];
            }
            [comp release];
        }
        uint32_t pso_hw = core_slot_pool_high_water(&st->psos);
        for (uint32_t i = 1u; i < pso_hw; i++) {
            sh_pso_entry_t *e = (sh_pso_entry_t *)core_slot_pool_at(&st->psos, i);
            if (!e) continue;
            id<MTLRenderPipelineState> obj = e->obj;
            bs_core_pso_manifest_t *mf     = e->manifest;
            e->obj      = nil;
            e->manifest = NULL;
            if (obj) {
                core_resource_release_on_teardown(st->res, BS_CORE_SLOT_PSO, obj);
                [obj release];
            }
            bs_mem_host_free(NULL, mf);
        }
        uint32_t cpso_hw = core_slot_pool_high_water(&st->cpsos);
        for (uint32_t i = 1u; i < cpso_hw; i++) {
            sh_cpso_entry_t *e = (sh_cpso_entry_t *)core_slot_pool_at(&st->cpsos, i);
            if (!e) continue;
            id<MTLComputePipelineState> obj = e->obj;
            bs_core_pso_manifest_t *mf      = e->manifest;
            e->obj      = nil;
            e->manifest = NULL;
            if (obj) {
                core_resource_release_on_teardown(st->res, BS_CORE_SLOT_COMPUTE_PSO, obj);
                [obj release];
            }
            bs_mem_host_free(NULL, mf);
        }
    }
    core_slot_pool_destroy(&st->libs);
    core_slot_pool_destroy(&st->psos);
    core_slot_pool_destroy(&st->cpsos);
    bs_mem_host_free(NULL, st);
}

/* ============================================================================
 * Library Option A Pool (bs_lib_id)
 * ============================================================================ */

bs_lib_id core_shader_slots_alloc_lib(core_shader_slots_t *st, uint8_t init_state) {
    if (!st) return (bs_lib_id){ 0ull };
    uint32_t slot = core_slot_pool_alloc(&st->libs);
    sh_lib_entry_t *e = (sh_lib_entry_t *)core_slot_pool_at(&st->libs, slot);
    if (slot == 0u || !e) return (bs_lib_id){ 0ull };
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    uint32_t gen = sh_next_gen(e->gen);
    e->gen           = gen;
    e->state         = init_state;
    e->published_lib = nil;
    e->compile_lib   = nil;
    e->uses_disc_ts  = 1u;
    bs_lock_unlock(lk);
    return (bs_lib_id){ CORE_SH_PACK_ID(slot, gen) };
}

int core_shader_slots_mark_lib_submitted(core_shader_slots_t *st, bs_lib_id lid) {
    uint32_t slot = CORE_SH_ID_SLOT(lid.raw);
    uint32_t gen  = CORE_SH_ID_GEN(lid.raw);
    sh_lib_entry_t *e = (st && gen != 0u) ? (sh_lib_entry_t *)core_slot_pool_at(&st->libs, slot) : NULL;
    if (!e) return 0;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    int ok = 0;
    bs_lock_lock(lk);
    if (e->gen == gen && e->state == CORE_SH_LIB_RESERVED) {
        e->state = CORE_SH_LIB_SUBMITTED;
        ok = 1;
    }
    bs_lock_unlock(lk);
    return ok;
}

void core_shader_slots_publish_compile_lib(core_shader_slots_t *st, bs_lib_id lid,
                                           id<MTLLibrary> lib, uint8_t uses_ts) {
    uint32_t slot = CORE_SH_ID_SLOT(lid.raw);
    uint32_t gen  = CORE_SH_ID_GEN(lid.raw);
    sh_lib_entry_t *e = (st && gen != 0u) ? (sh_lib_entry_t *)core_slot_pool_at(&st->libs, slot) : NULL;
    if (!e) return;
    id<MTLLibrary> old_comp = nil;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    if (e->gen == gen) {
        old_comp        = e->compile_lib;
        e->compile_lib  = lib ? [lib retain] : nil;
        e->uses_disc_ts = uses_ts;
        e->state        = lib ? CORE_SH_LIB_COMPILED : CORE_SH_LIB_FAILED;
    }
    bs_lock_unlock(lk);
    [old_comp release];
}

int core_shader_slots_install_lib(core_shader_slots_t *st, bs_lib_id lid, id<MTLLibrary> lib) {
    uint32_t slot = CORE_SH_ID_SLOT(lid.raw);
    uint32_t gen  = CORE_SH_ID_GEN(lid.raw);
    sh_lib_entry_t *e = (st && lib && gen != 0u)
                            ? (sh_lib_entry_t *)core_slot_pool_at(&st->libs, slot) : NULL;
    if (!e) return 0;
    int installed = 0;
    id<MTLLibrary> old_pub = nil;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    if (e->gen == gen) {
        old_pub          = e->published_lib;
        e->published_lib = [lib retain];
        e->state         = CORE_SH_LIB_COMPILED;
        installed        = 1;
    }
    bs_lock_unlock(lk);
    if (installed) {
        core_resource_commit_install(st->res, BS_CORE_SLOT_LIBRARY, slot, gen, lib, old_pub, gen);
    }
    [old_pub release];
    return installed;
}

id<MTLLibrary> NS_RETURNS_RETAINED core_shader_slots_snapshot_lib(
    core_shader_slots_t *st, bs_lib_id lid, uint8_t *out_ts) {
    uint32_t slot = CORE_SH_ID_SLOT(lid.raw);
    uint32_t gen  = CORE_SH_ID_GEN(lid.raw);
    sh_lib_entry_t *e = (st && gen != 0u) ? (sh_lib_entry_t *)core_slot_pool_at(&st->libs, slot) : NULL;
    if (!e) return nil;
    id<MTLLibrary> lib = nil;
    uint8_t ts = 1u;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    if (e->gen == gen) {
        id<MTLLibrary> src = e->published_lib ? e->published_lib : e->compile_lib;
        if (src) {
            lib = [src retain];
            ts  = e->uses_disc_ts;
        }
    }
    bs_lock_unlock(lk);
    if (lib && out_ts) *out_ts = ts;
    return lib;
}

uint8_t core_shader_slots_lib_state(const core_shader_slots_t *st, bs_lib_id lid) {
    uint32_t slot = CORE_SH_ID_SLOT(lid.raw);
    uint32_t gen  = CORE_SH_ID_GEN(lid.raw);
    const sh_lib_entry_t *e = (st && gen != 0u)
                                  ? (const sh_lib_entry_t *)core_slot_pool_at(&st->libs, slot) : NULL;
    if (!e) return CORE_SH_LIB_DEAD;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    uint8_t s = (e->gen == gen) ? e->state : (uint8_t)CORE_SH_LIB_DEAD;
    bs_lock_unlock(lk);
    return s;
}

void core_shader_slots_vt_destroy_lib(bs_core_shader_t *sh, bs_lib_id lid, uint64_t retire_serial) {
    if (!sh || !sh->slots) return;
    core_shader_slots_t *st = sh->slots;
    uint32_t slot = CORE_SH_ID_SLOT(lid.raw);
    uint32_t gen  = CORE_SH_ID_GEN(lid.raw);
    sh_lib_entry_t *e = (gen != 0u) ? (sh_lib_entry_t *)core_slot_pool_at(&st->libs, slot) : NULL;
    if (!e) return;

    id<MTLLibrary> pub  = nil;
    id<MTLLibrary> comp = nil;
    int freed = 0;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    if (e->gen == gen) {
        pub              = e->published_lib;
        comp             = e->compile_lib;
        e->published_lib = nil;
        e->compile_lib   = nil;
        e->state         = CORE_SH_LIB_FREE;
        e->gen           = sh_next_gen(e->gen);
        freed            = 1;
    }
    bs_lock_unlock(lk);
    if (freed) core_slot_pool_free(&st->libs, slot);
    if (pub) {
        core_resource_retire_destroyed(st->res, BS_CORE_SLOT_LIBRARY, slot, gen, pub, retire_serial);
        [pub release];
    }
    [comp release];
}

int core_shader_slots_vt_is_lib_ready(const bs_core_shader_t *sh, bs_lib_id lid) {
    if (!sh || !sh->slots) return 0;
    const core_shader_slots_t *st = sh->slots;
    uint32_t slot = CORE_SH_ID_SLOT(lid.raw);
    uint32_t gen  = CORE_SH_ID_GEN(lid.raw);
    const sh_lib_entry_t *e = (gen != 0u)
                                  ? (const sh_lib_entry_t *)core_slot_pool_at(&st->libs, slot) : NULL;
    if (!e) return 0;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    int ready = (e->gen == gen && e->published_lib != nil) ? 1 : 0;
    bs_lock_unlock(lk);
    return ready;
}

id<MTLLibrary> NS_RETURNS_RETAINED core_shader_copy_lib(const bs_core_shader_t *sh, bs_lib_id lid) {
    if (!sh || !sh->slots) return nil;
    return core_shader_slots_snapshot_lib(sh->slots, lid, NULL);
}

/* ============================================================================
 * Render PSO Option A Pool (bs_pso_id)
 * ============================================================================ */

bs_pso_id core_shader_slots_alloc_pso(core_shader_slots_t *st, uint8_t tbdr_meta) {
    if (!st) return (bs_pso_id){ 0ull };
    uint32_t slot = core_slot_pool_alloc(&st->psos);
    sh_pso_entry_t *e = (sh_pso_entry_t *)core_slot_pool_at(&st->psos, slot);
    if (slot == 0u || !e) return (bs_pso_id){ 0ull };
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    uint32_t gen = sh_pso_next_gen(e->gen);
    e->gen          = gen;
    e->obj          = nil;
    e->state        = CORE_SH_PSO_SUBMITTED;
    e->icb_ok       = 0u;
    e->draw_id_slot = BS_CORE_SLOT_UNSET;
    e->uses_disc_ts = 1u;
    sh_manifest_clear_locked(e->manifest);
    bs_lock_unlock(lk);
    return (bs_pso_id){ CORE_SH_PACK_PSO_ID(slot, gen, tbdr_meta) };
}

void core_shader_slots_set_pso_meta(core_shader_slots_t *st, bs_pso_id pid,
                                    uint8_t icb_ok, uint8_t draw_id_slot, uint8_t uses_ts,
                                    const bs_core_pso_manifest_t *mf) {
    uint32_t slot = CORE_SH_ID_SLOT(pid.raw);
    uint32_t gen  = CORE_SH_ID_PSO_GEN(pid.raw);
    sh_pso_entry_t *e = (st && gen != 0u) ? (sh_pso_entry_t *)core_slot_pool_at(&st->psos, slot) : NULL;
    if (!e) return;
    uint8_t eff_did = (draw_id_slot < 31u) ? draw_id_slot : BS_CORE_SLOT_UNSET;
    if (eff_did < 31u) {
        __atomic_store_n(&st->any_draw_id_slot, (uint32_t)eff_did, __ATOMIC_RELEASE);
    }
    bs_core_pso_manifest_t *fresh = sh_manifest_prealloc(&e->manifest, mf);
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    if (e->gen == gen) {
        e->icb_ok       = icb_ok;
        e->draw_id_slot = eff_did;
        e->uses_disc_ts = uses_ts;
        if (mf && (mf->valid || mf->pass_sig.valid)) {
            if (!e->manifest && fresh) {
                __atomic_store_n(&e->manifest, fresh, __ATOMIC_RELEASE);
                fresh = NULL;
            }
            if (e->manifest) {
                (void)bs_mem_copy(NULL, e->manifest, sizeof(*e->manifest), mf, sizeof(*mf));
            }
        } else {
            sh_manifest_clear_locked(e->manifest);
        }
    }
    bs_lock_unlock(lk);
    bs_mem_host_free(NULL, fresh);
}

int core_shader_slots_install_pso(core_shader_slots_t *st, bs_pso_id pid,
                                  id<MTLRenderPipelineState> pso) {
    uint32_t slot = CORE_SH_ID_SLOT(pid.raw);
    uint32_t gen  = CORE_SH_ID_PSO_GEN(pid.raw);
    sh_pso_entry_t *e = (st && pso && gen != 0u)
                            ? (sh_pso_entry_t *)core_slot_pool_at(&st->psos, slot) : NULL;
    if (!e) return 0;
    int installed = 0;
    id<MTLRenderPipelineState> old_obj = nil;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    if (e->gen == gen) {
        old_obj  = e->obj;
        e->obj   = [pso retain];
        e->state = CORE_SH_PSO_READY;
        installed = 1;
    }
    bs_lock_unlock(lk);
    if (installed) {
        core_resource_commit_install(st->res, BS_CORE_SLOT_PSO, slot, gen, pso, old_obj, gen);
    }
    [old_obj release];
    return installed;
}

bs_pso_id core_shader_install_sync_pso(bs_core_shader_t *sh, id<MTLRenderPipelineState> pso,
                                       uint8_t supports_icb, uint8_t draw_id_slot,
                                       uint8_t uses_disc_ts, uint8_t tbdr_meta,
                                       const bs_core_pso_manifest_t *manifest) {
    if (!sh || !sh->slots || !pso) return (bs_pso_id){ 0ull };
    bs_pso_id pid = core_shader_slots_alloc_pso(sh->slots, tbdr_meta);
    if (!BS_PSO_ID_IS_VALID(pid)) return pid;
    core_shader_slots_set_pso_meta(sh->slots, pid, supports_icb, draw_id_slot, uses_disc_ts, manifest);
    if (!core_shader_slots_install_pso(sh->slots, pid, pso)) {
        core_shader_slots_vt_destroy_pso(sh, pid, 0ull);
        return (bs_pso_id){ 0ull };
    }
    return pid;
}

void core_shader_slots_mark_pso_failed(core_shader_slots_t *st, bs_pso_id pid) {
    uint32_t slot = CORE_SH_ID_SLOT(pid.raw);
    uint32_t gen  = CORE_SH_ID_PSO_GEN(pid.raw);
    sh_pso_entry_t *e = (st && gen != 0u) ? (sh_pso_entry_t *)core_slot_pool_at(&st->psos, slot) : NULL;
    if (!e) return;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    if (e->gen == gen && e->state == CORE_SH_PSO_SUBMITTED) {
        e->state = CORE_SH_PSO_FAILED;
    }
    bs_lock_unlock(lk);
}

int core_shader_slots_is_pso_failed(const core_shader_slots_t *st, bs_pso_id pid) {
    uint32_t slot = CORE_SH_ID_SLOT(pid.raw);
    uint32_t gen  = CORE_SH_ID_PSO_GEN(pid.raw);
    const sh_pso_entry_t *e = (st && gen != 0u)
                                  ? (const sh_pso_entry_t *)core_slot_pool_at(&st->psos, slot) : NULL;
    if (!e) return 1;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    int failed = (e->gen != gen || e->state == CORE_SH_PSO_FAILED) ? 1 : 0;
    bs_lock_unlock(lk);
    return failed;
}

void core_shader_slots_vt_destroy_pso(bs_core_shader_t *sh, bs_pso_id pid, uint64_t retire_serial) {
    if (!sh || !sh->slots) return;
    core_shader_slots_t *st = sh->slots;
    uint32_t slot = CORE_SH_ID_SLOT(pid.raw);
    uint32_t gen  = CORE_SH_ID_PSO_GEN(pid.raw);
    sh_pso_entry_t *e = (gen != 0u) ? (sh_pso_entry_t *)core_slot_pool_at(&st->psos, slot) : NULL;
    if (!e) return;

    id<MTLRenderPipelineState> old = nil;
    int freed = 0;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    if (e->gen == gen) {
        old      = e->obj;
        e->obj   = nil;
        e->state = CORE_SH_PSO_FREE;
        e->gen   = sh_pso_next_gen(e->gen);
        sh_manifest_clear_locked(e->manifest);
        freed    = 1;
    }
    bs_lock_unlock(lk);
    if (freed) core_slot_pool_free(&st->psos, slot);
    if (old) {
        core_resource_retire_destroyed(st->res, BS_CORE_SLOT_PSO, slot, gen, old, retire_serial);
        [old release];
    }
}

int core_shader_slots_vt_is_pso_ready(const bs_core_shader_t *sh, bs_pso_id pid) {
    if (!sh || !sh->slots) return 0;
    const core_shader_slots_t *st = sh->slots;
    uint32_t slot = CORE_SH_ID_SLOT(pid.raw);
    uint32_t gen  = CORE_SH_ID_PSO_GEN(pid.raw);
    const sh_pso_entry_t *e = (gen != 0u)
                                  ? (const sh_pso_entry_t *)core_slot_pool_at(&st->psos, slot) : NULL;
    if (!e) return 0;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    int ready = (e->gen == gen && e->obj != nil) ? 1 : 0;
    bs_lock_unlock(lk);
    return ready;
}

id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_copy_pso(
    const bs_core_shader_t *sh, bs_pso_id pid) {
    return core_shader_copy_pso_info(sh, pid, NULL, NULL);
}

id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_copy_pso_info(
    const bs_core_shader_t *sh, bs_pso_id pid,
    core_shader_pso_info_t *out_info, bs_core_pso_manifest_t *opt_manifest) {
    if (out_info) {
        out_info->draw_id_slot = BS_CORE_SLOT_UNSET;
        out_info->icb_ok       = 0u;
        out_info->uses_disc_ts = 1u;
        out_info->_pad         = 0u;
    }
    if (opt_manifest) {
        opt_manifest->valid          = 0u;
        opt_manifest->pass_sig.valid = 0u;
    }
    if (!sh || !sh->slots) return nil;
    const core_shader_slots_t *st = sh->slots;
    uint32_t slot = CORE_SH_ID_SLOT(pid.raw);
    uint32_t gen  = CORE_SH_ID_PSO_GEN(pid.raw);
    const sh_pso_entry_t *e = (gen != 0u)
                                  ? (const sh_pso_entry_t *)core_slot_pool_at(&st->psos, slot) : NULL;
    if (!e) return nil;
    id<MTLRenderPipelineState> pso = nil;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    if (e->gen == gen && e->obj) {
        pso = [e->obj retain];
        if (out_info) {
            out_info->draw_id_slot = e->draw_id_slot;
            out_info->icb_ok       = e->icb_ok;
            out_info->uses_disc_ts = e->uses_disc_ts;
        }
        if (opt_manifest && e->manifest && (e->manifest->valid || e->manifest->pass_sig.valid)) {
            (void)bs_mem_copy(NULL, opt_manifest, sizeof(*opt_manifest),
                              e->manifest, sizeof(*e->manifest));
        }
    }
    bs_lock_unlock(lk);
    return pso;
}

int core_shader_pso_supports_icb(const bs_core_shader_t *sh, bs_pso_id pid) {
    if (!sh || !sh->slots) return 0;
    const core_shader_slots_t *st = sh->slots;
    uint32_t slot = CORE_SH_ID_SLOT(pid.raw);
    uint32_t gen  = CORE_SH_ID_PSO_GEN(pid.raw);
    const sh_pso_entry_t *e = (gen != 0u)
                                  ? (const sh_pso_entry_t *)core_slot_pool_at(&st->psos, slot) : NULL;
    if (!e) return 0;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    int v = (e->gen == gen && e->icb_ok) ? 1 : 0;
    bs_lock_unlock(lk);
    return v;
}

uint32_t core_shader_pso_draw_id_slot(const bs_core_shader_t *sh, bs_pso_id pid) {
    if (!sh || !sh->slots) return BS_CORE_SLOT_UNSET;
    const core_shader_slots_t *st = sh->slots;
    uint32_t slot = CORE_SH_ID_SLOT(pid.raw);
    uint32_t gen  = CORE_SH_ID_PSO_GEN(pid.raw);
    const sh_pso_entry_t *e = (gen != 0u)
                                  ? (const sh_pso_entry_t *)core_slot_pool_at(&st->psos, slot) : NULL;
    if (!e) return BS_CORE_SLOT_UNSET;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    uint32_t v = (e->gen == gen) ? (uint32_t)e->draw_id_slot : BS_CORE_SLOT_UNSET;
    bs_lock_unlock(lk);
    return v;
}

int core_shader_pso_uses_disc_ts(const bs_core_shader_t *sh, bs_pso_id pid) {
    if (!sh || !sh->slots) return 1;
    const core_shader_slots_t *st = sh->slots;
    uint32_t slot = CORE_SH_ID_SLOT(pid.raw);
    uint32_t gen  = CORE_SH_ID_PSO_GEN(pid.raw);
    const sh_pso_entry_t *e = (gen != 0u)
                                  ? (const sh_pso_entry_t *)core_slot_pool_at(&st->psos, slot) : NULL;
    if (!e) return 1;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    int v = (e->gen == gen) ? (e->uses_disc_ts ? 1 : 0) : 1;
    bs_lock_unlock(lk);
    return v;
}

uint32_t core_shader_any_draw_id_slot(const bs_core_shader_t *sh) {
    if (!sh || !sh->slots) return BS_CORE_SLOT_UNSET;
    return __atomic_load_n(&sh->slots->any_draw_id_slot, __ATOMIC_ACQUIRE);
}

int core_shader_pso_get_manifest(const bs_core_shader_t *sh, bs_pso_id pid,
                                 bs_core_pso_manifest_t *out) {
    if (!out) return 0;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    if (!sh || !sh->slots) return 0;
    const core_shader_slots_t *st = sh->slots;
    uint32_t slot = CORE_SH_ID_SLOT(pid.raw);
    uint32_t gen  = CORE_SH_ID_PSO_GEN(pid.raw);
    const sh_pso_entry_t *e = (gen != 0u)
                                  ? (const sh_pso_entry_t *)core_slot_pool_at(&st->psos, slot) : NULL;
    if (!e) return 0;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    if (e->gen == gen && e->manifest && (e->manifest->valid || e->manifest->pass_sig.valid)) {
        (void)bs_mem_copy(NULL, out, sizeof(*out), e->manifest, sizeof(*e->manifest));
    }
    bs_lock_unlock(lk);
    return (out->valid || out->pass_sig.valid) ? 1 : 0;
}

/* ============================================================================
 * Compute PSO Option A Pool (bs_cpso_id)
 * ============================================================================ */

bs_cpso_id core_shader_slots_alloc_cpso(core_shader_slots_t *st) {
    if (!st) return (bs_cpso_id){ 0ull };
    uint32_t slot = core_slot_pool_alloc(&st->cpsos);
    sh_cpso_entry_t *e = (sh_cpso_entry_t *)core_slot_pool_at(&st->cpsos, slot);
    if (slot == 0u || !e) return (bs_cpso_id){ 0ull };
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    uint32_t gen = sh_next_gen(e->gen);
    e->gen   = gen;
    e->obj   = nil;
    e->state = CORE_SH_PSO_SUBMITTED;
    sh_manifest_clear_locked(e->manifest);
    bs_lock_unlock(lk);
    return (bs_cpso_id){ CORE_SH_PACK_ID(slot, gen) };
}

void core_shader_slots_set_cpso_meta(core_shader_slots_t *st, bs_cpso_id cid,
                                     const bs_core_pso_manifest_t *mf) {
    uint32_t slot = CORE_SH_ID_SLOT(cid.raw);
    uint32_t gen  = CORE_SH_ID_GEN(cid.raw);
    sh_cpso_entry_t *e = (st && gen != 0u) ? (sh_cpso_entry_t *)core_slot_pool_at(&st->cpsos, slot) : NULL;
    if (!e) return;
    bs_core_pso_manifest_t *fresh = sh_manifest_prealloc(&e->manifest, mf);
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    if (e->gen == gen) {
        if (mf && (mf->valid || mf->pass_sig.valid)) {
            if (!e->manifest && fresh) {
                __atomic_store_n(&e->manifest, fresh, __ATOMIC_RELEASE);
                fresh = NULL;
            }
            if (e->manifest) {
                (void)bs_mem_copy(NULL, e->manifest, sizeof(*e->manifest), mf, sizeof(*mf));
            }
        } else {
            sh_manifest_clear_locked(e->manifest);
        }
    }
    bs_lock_unlock(lk);
    bs_mem_host_free(NULL, fresh);
}

int core_shader_slots_install_cpso(core_shader_slots_t *st, bs_cpso_id cid,
                                   id<MTLComputePipelineState> cpso) {
    uint32_t slot = CORE_SH_ID_SLOT(cid.raw);
    uint32_t gen  = CORE_SH_ID_GEN(cid.raw);
    sh_cpso_entry_t *e = (st && cpso && gen != 0u)
                             ? (sh_cpso_entry_t *)core_slot_pool_at(&st->cpsos, slot) : NULL;
    if (!e) return 0;
    int installed = 0;
    id<MTLComputePipelineState> old_obj = nil;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    if (e->gen == gen) {
        old_obj   = e->obj;
        e->obj    = [cpso retain];
        e->state  = CORE_SH_PSO_READY;
        installed = 1;
    }
    bs_lock_unlock(lk);
    if (installed) {
        core_resource_commit_install(st->res, BS_CORE_SLOT_COMPUTE_PSO, slot, gen, cpso, old_obj, gen);
    }
    [old_obj release];
    return installed;
}

bs_cpso_id core_shader_install_sync_cpso(bs_core_shader_t *sh, id<MTLComputePipelineState> cpso,
                                         const bs_core_pso_manifest_t *manifest) {
    if (!sh || !sh->slots || !cpso) return (bs_cpso_id){ 0ull };
    bs_cpso_id cid = core_shader_slots_alloc_cpso(sh->slots);
    if (!BS_CPSO_ID_IS_VALID(cid)) return cid;
    core_shader_slots_set_cpso_meta(sh->slots, cid, manifest);
    if (!core_shader_slots_install_cpso(sh->slots, cid, cpso)) {
        core_shader_slots_vt_destroy_cpso(sh, cid, 0ull);
        return (bs_cpso_id){ 0ull };
    }
    return cid;
}

void core_shader_slots_mark_cpso_failed(core_shader_slots_t *st, bs_cpso_id cid) {
    uint32_t slot = CORE_SH_ID_SLOT(cid.raw);
    uint32_t gen  = CORE_SH_ID_GEN(cid.raw);
    sh_cpso_entry_t *e = (st && gen != 0u) ? (sh_cpso_entry_t *)core_slot_pool_at(&st->cpsos, slot) : NULL;
    if (!e) return;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    if (e->gen == gen && e->state == CORE_SH_PSO_SUBMITTED) {
        e->state = CORE_SH_PSO_FAILED;
    }
    bs_lock_unlock(lk);
}

int core_shader_slots_is_cpso_failed(const core_shader_slots_t *st, bs_cpso_id cid) {
    uint32_t slot = CORE_SH_ID_SLOT(cid.raw);
    uint32_t gen  = CORE_SH_ID_GEN(cid.raw);
    const sh_cpso_entry_t *e = (st && gen != 0u)
                                   ? (const sh_cpso_entry_t *)core_slot_pool_at(&st->cpsos, slot) : NULL;
    if (!e) return 1;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    int failed = (e->gen != gen || e->state == CORE_SH_PSO_FAILED) ? 1 : 0;
    bs_lock_unlock(lk);
    return failed;
}

void core_shader_slots_vt_destroy_cpso(bs_core_shader_t *sh, bs_cpso_id cid, uint64_t retire_serial) {
    if (!sh || !sh->slots) return;
    core_shader_slots_t *st = sh->slots;
    uint32_t slot = CORE_SH_ID_SLOT(cid.raw);
    uint32_t gen  = CORE_SH_ID_GEN(cid.raw);
    sh_cpso_entry_t *e = (gen != 0u) ? (sh_cpso_entry_t *)core_slot_pool_at(&st->cpsos, slot) : NULL;
    if (!e) return;

    id<MTLComputePipelineState> old = nil;
    int freed = 0;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    if (e->gen == gen) {
        old      = e->obj;
        e->obj   = nil;
        e->state = CORE_SH_PSO_FREE;
        e->gen   = sh_next_gen(e->gen);
        sh_manifest_clear_locked(e->manifest);
        freed    = 1;
    }
    bs_lock_unlock(lk);
    if (freed) core_slot_pool_free(&st->cpsos, slot);
    if (old) {
        core_resource_retire_destroyed(st->res, BS_CORE_SLOT_COMPUTE_PSO, slot, gen, old, retire_serial);
        [old release];
    }
}

int core_shader_slots_vt_is_cpso_ready(const bs_core_shader_t *sh, bs_cpso_id cid) {
    if (!sh || !sh->slots) return 0;
    const core_shader_slots_t *st = sh->slots;
    uint32_t slot = CORE_SH_ID_SLOT(cid.raw);
    uint32_t gen  = CORE_SH_ID_GEN(cid.raw);
    const sh_cpso_entry_t *e = (gen != 0u)
                                   ? (const sh_cpso_entry_t *)core_slot_pool_at(&st->cpsos, slot) : NULL;
    if (!e) return 0;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    int ready = (e->gen == gen && e->obj != nil) ? 1 : 0;
    bs_lock_unlock(lk);
    return ready;
}

id<MTLComputePipelineState> NS_RETURNS_RETAINED core_shader_copy_cpso(
    const bs_core_shader_t *sh, bs_cpso_id cid) {
    if (!sh || !sh->slots) return nil;
    const core_shader_slots_t *st = sh->slots;
    uint32_t slot = CORE_SH_ID_SLOT(cid.raw);
    uint32_t gen  = CORE_SH_ID_GEN(cid.raw);
    const sh_cpso_entry_t *e = (gen != 0u)
                                   ? (const sh_cpso_entry_t *)core_slot_pool_at(&st->cpsos, slot) : NULL;
    if (!e) return nil;
    id<MTLComputePipelineState> cpso = nil;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    if (e->gen == gen && e->obj) cpso = [e->obj retain];
    bs_lock_unlock(lk);
    return cpso;
}

uint32_t core_shader_slots_vt_cpso_max_threads(const bs_core_shader_t *sh, bs_cpso_id cid) {
    id<MTLComputePipelineState> cpso = core_shader_copy_cpso(sh, cid);
    if (!cpso) return 0u;
    uint32_t max_t = (uint32_t)cpso.maxTotalThreadsPerThreadgroup;
    [cpso release];
    return max_t;
}

int core_shader_cpso_get_manifest(const bs_core_shader_t *sh, bs_cpso_id cid,
                                  bs_core_pso_manifest_t *out) {
    if (!out) return 0;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    if (!sh || !sh->slots) return 0;
    const core_shader_slots_t *st = sh->slots;
    uint32_t slot = CORE_SH_ID_SLOT(cid.raw);
    uint32_t gen  = CORE_SH_ID_GEN(cid.raw);
    const sh_cpso_entry_t *e = (gen != 0u)
                                   ? (const sh_cpso_entry_t *)core_slot_pool_at(&st->cpsos, slot) : NULL;
    if (!e) return 0;
    bs_lock_t *lk = sh_stripe_lock(st, slot);
    bs_lock_lock(lk);
    if (e->gen == gen && e->manifest && e->manifest->valid) {
        (void)bs_mem_copy(NULL, out, sizeof(*out), e->manifest, sizeof(*e->manifest));
    }
    bs_lock_unlock(lk);
    return out->valid ? 1 : 0;
}
