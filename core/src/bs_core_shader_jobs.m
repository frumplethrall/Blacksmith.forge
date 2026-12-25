/*
 * Blacksmith/core/src/bs_core_shader_jobs.m
 * Core Lane 3 (core_shader), Layer 3.0d: plain Objective-C (-std=c23 -fno-objc-arc)
 * in-memory SHA-256 zero-blob MTLLibrary / CPSO / bounded-LRU Metal 4 Blend-Base
 * specialization caches, ICB-reject cache, and single-pass compile-job runners.
 *
 * Strictly depends downward on bs_core_shader_build.m and bs_core_shader_reflect.m
 * (zero bs_core_t, zero raw libc heap, zero ARC).
 */
#include "bs_core_shader_internal.h"
#include "bs_bellows_futex.h"
#include "bs_bellows_hash.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include "bs_bellows_lock.h"
#include <stdio.h>
#include <string.h>

#define CORE_LIB_DEDUP_CAP  1024u
#define CORE_CPSO_DEDUP_CAP 1024u
#define CORE_BASE_PSO_CAP   256u
#define CORE_ICB_REJ_CAP    512u
#define CORE_DEDUP_PROBES   16u

#define CORE_LIB_FLAG_NO_ICB  0u
#define CORE_LIB_FLAG_NO_SPEC 1u

typedef struct core_lib_dedup_entry {
    uint64_t       hash;
    uint64_t       last_use;
    uint32_t       byte_len;
    uint8_t        sha256[BS_HASH_SHA256_LEN];
    id<MTLLibrary> lib;
} core_lib_dedup_entry_t;

typedef struct core_cpso_dedup_entry {
    uint64_t                    hash;
    uint64_t                    last_use;
    const void                 *lib_ptr;
    uint32_t                    wg[3];
    char                        entry[64];
    id<MTLLibrary>              lib_ref;
    id<MTLComputePipelineState> pso;
} core_cpso_dedup_entry_t;

typedef struct core_icb_rej_entry {
    uint64_t       hash;
    uint64_t       last_use;
    const void    *vlib_ptr;
    const void    *flib_ptr;
    id<MTLLibrary> vlib_ref;
    id<MTLLibrary> flib_ref;
    uint8_t        kind;
} core_icb_rej_entry_t;

typedef struct core_base_pso_entry {
    uint64_t                   hash;
    uint64_t                   last_use;
    uint64_t                   gen;
    const void                *vlib_ptr;
    const void                *flib_ptr;
    id<MTLLibrary>             vlib_ref;
    id<MTLLibrary>             flib_ref;
    char                       vs_entry[48];
    char                       fs_entry[48];
    uint32_t                   color_format;
    uint32_t                   color_write_mask;
    uint32_t                   sample_count;
    uint32_t                   pso_flags;
    uint32_t                   extra_color_count;
    uint32_t                   extra_color_formats[BS_CORE_MAX_COLOR_ATTS - 1u];
    uint32_t                   extra_write_mask[BS_CORE_MAX_COLOR_ATTS - 1u];
    bs_core_vtx_desc_t         vtx_desc;
    uint32_t                   state; /* 0=seen_once, 1=building, 2=ready, 3=failed */
    id<MTLRenderPipelineState> base_pso;
} core_base_pso_entry_t;

_Static_assert(sizeof(((core_base_pso_entry_t *)0)->vs_entry) ==
               sizeof(((bs_core_pso_desc_t *)0)->vs_entry), "vs_entry width mismatch");
_Static_assert(sizeof(((core_base_pso_entry_t *)0)->fs_entry) ==
               sizeof(((bs_core_pso_desc_t *)0)->fs_entry), "fs_entry width mismatch");

struct core_shader_jobs {
    bs_lock_t           dedup_lock;
    uint64_t                 dedup_clock;
    core_lib_dedup_entry_t  *lib_dedup;
    core_cpso_dedup_entry_t *cpso_dedup;
    core_icb_rej_entry_t    *icb_rej;

    bs_lock_t           base_lock;
    bs_waitword_t            base_ww;
    uint64_t                 base_clock;
    core_base_pso_entry_t   *base_psos;

    int                      stop;
    int                      no_specialize;
    int                      pso_timing;

    uint64_t                 stat_archive_hits;
    uint64_t                 stat_archive_misses;
    uint64_t                 stat_lib_compile_failed;
    uint64_t                 stat_pso_compile_failed;
    uint64_t                 stat_mesh_pso_compile_failed;
    uint64_t                 stat_cpso_compile_failed;
    uint32_t                 stat_total;
    uint32_t                 stat_base_built;
    uint32_t                 stat_spec_hits;
    uint32_t                 stat_spec_fallback;
    uint32_t                 stat_lib_dedup_hits;
    uint32_t                 stat_lib_msl_compiled;
    uint32_t                 stat_lib_air_loaded;
};

static int jobs_capture_on(const bs_core_shader_t *sh) {
    return (sh && sh->nibbler && bs_nibbler_get_mode(sh->nibbler) == BS_NIBBLER_CAPTURE) ? 1 : 0;
}

static void jobs_note_archive_lookup(bs_core_shader_t *sh, int hit) {
    if (!sh || !sh->jobs || !core_shader_cache_path(sh)) return;
    uint64_t *ctr = hit ? &sh->jobs->stat_archive_hits : &sh->jobs->stat_archive_misses;
    __atomic_fetch_add(ctr, 1ull, __ATOMIC_RELAXED);
}

/* ============================================================================
 * Lifecycle, Stop & Stats
 * ============================================================================ */

static void jobs_release_tables(core_shader_jobs_t *cc) {
    @autoreleasepool {
        if (cc->lib_dedup) {
            for (uint32_t i = 0u; i < CORE_LIB_DEDUP_CAP; i++) {
                [cc->lib_dedup[i].lib release];
            }
            bs_mem_host_free(NULL, cc->lib_dedup);
            cc->lib_dedup = NULL;
        }
        if (cc->cpso_dedup) {
            for (uint32_t i = 0u; i < CORE_CPSO_DEDUP_CAP; i++) {
                [cc->cpso_dedup[i].lib_ref release];
                [cc->cpso_dedup[i].pso release];
            }
            bs_mem_host_free(NULL, cc->cpso_dedup);
            cc->cpso_dedup = NULL;
        }
        if (cc->icb_rej) {
            for (uint32_t i = 0u; i < CORE_ICB_REJ_CAP; i++) {
                [cc->icb_rej[i].vlib_ref release];
                [cc->icb_rej[i].flib_ref release];
            }
            bs_mem_host_free(NULL, cc->icb_rej);
            cc->icb_rej = NULL;
        }
        if (cc->base_psos) {
            for (uint32_t i = 0u; i < CORE_BASE_PSO_CAP; i++) {
                [cc->base_psos[i].vlib_ref release];
                [cc->base_psos[i].flib_ref release];
                [cc->base_psos[i].base_pso release];
            }
            bs_mem_host_free(NULL, cc->base_psos);
            cc->base_psos = NULL;
        }
    }
}

core_shader_jobs_t *core_shader_jobs_create(int no_specialize, int pso_timing) {
    core_shader_jobs_t *cc = (core_shader_jobs_t *)bs_mem_host_calloc(
        NULL, 1u, sizeof(struct core_shader_jobs));
    if (!cc) return NULL;
    cc->dedup_lock    = (bs_lock_t)BS_LOCK_INIT;
    cc->base_lock     = (bs_lock_t)BS_LOCK_INIT;
    cc->base_ww       = (bs_waitword_t)BS_WAITWORD_INIT;
    cc->no_specialize = no_specialize ? 1 : 0;
    cc->pso_timing    = pso_timing ? 1 : 0;
    cc->lib_dedup     = (core_lib_dedup_entry_t *)bs_mem_host_calloc(
        NULL, CORE_LIB_DEDUP_CAP, sizeof(core_lib_dedup_entry_t));
    cc->cpso_dedup    = (core_cpso_dedup_entry_t *)bs_mem_host_calloc(
        NULL, CORE_CPSO_DEDUP_CAP, sizeof(core_cpso_dedup_entry_t));
    cc->icb_rej       = (core_icb_rej_entry_t *)bs_mem_host_calloc(
        NULL, CORE_ICB_REJ_CAP, sizeof(core_icb_rej_entry_t));
    cc->base_psos     = (core_base_pso_entry_t *)bs_mem_host_calloc(
        NULL, CORE_BASE_PSO_CAP, sizeof(core_base_pso_entry_t));
    if (!cc->lib_dedup || !cc->cpso_dedup || !cc->icb_rej || !cc->base_psos) {
        core_shader_jobs_destroy(cc);
        return NULL;
    }
    return cc;
}

void core_shader_jobs_stop(bs_core_shader_t *sh) {
    if (!sh || !sh->jobs) return;
    core_shader_jobs_t *cc = sh->jobs;
    bs_lock_lock(&cc->base_lock);
    cc->stop = 1;
    bs_lock_unlock(&cc->base_lock);
    bs_waitword_wake_all(&cc->base_ww);
}

void core_shader_jobs_destroy(core_shader_jobs_t *cc) {
    if (!cc) return;
    jobs_release_tables(cc);
    bs_mem_host_free(NULL, cc);
}

void core_shader_jobs_fill_stats(const core_shader_jobs_t *cc,
                                 bs_core_shader_build_stats_t *out) {
    if (!cc || !out) return;
    out->archive_hits            = __atomic_load_n(&cc->stat_archive_hits, __ATOMIC_ACQUIRE);
    out->archive_misses          = __atomic_load_n(&cc->stat_archive_misses, __ATOMIC_ACQUIRE);
    out->lib_compile_failed      = __atomic_load_n(&cc->stat_lib_compile_failed, __ATOMIC_ACQUIRE);
    out->pso_compile_failed      = __atomic_load_n(&cc->stat_pso_compile_failed, __ATOMIC_ACQUIRE);
    out->mesh_pso_compile_failed = __atomic_load_n(&cc->stat_mesh_pso_compile_failed, __ATOMIC_ACQUIRE);
    out->cpso_compile_failed     = __atomic_load_n(&cc->stat_cpso_compile_failed, __ATOMIC_ACQUIRE);
    out->jobs_total              = __atomic_load_n(&cc->stat_total, __ATOMIC_RELAXED);
    out->base_built              = __atomic_load_n(&cc->stat_base_built, __ATOMIC_RELAXED);
    out->spec_hits               = __atomic_load_n(&cc->stat_spec_hits, __ATOMIC_RELAXED);
    out->spec_fallback           = __atomic_load_n(&cc->stat_spec_fallback, __ATOMIC_RELAXED);
    out->lib_dedup_hits          = __atomic_load_n(&cc->stat_lib_dedup_hits, __ATOMIC_RELAXED);
    out->lib_msl_compiled        = __atomic_load_n(&cc->stat_lib_msl_compiled, __ATOMIC_RELAXED);
    out->lib_air_loaded          = __atomic_load_n(&cc->stat_lib_air_loaded, __ATOMIC_RELAXED);
}

/* ============================================================================
 * Library Feature / ICB-Reject Flag Cache
 * ============================================================================ */

static uint64_t core_lib_flag_hash(const void *vptr, const void *fptr, uint8_t kind) {
    uint64_t h = BS_HASH_FNV64_SEED;
    h = bs_hash_fnv64_u64(h, (uint64_t)(uintptr_t)vptr);
    h = bs_hash_fnv64_u64(h, (uint64_t)(uintptr_t)fptr);
    h = bs_hash_fnv64_u64(h, (uint64_t)kind);
    return h ? h : 1ull;
}

static int core_icb_entry_match(const core_icb_rej_entry_t *e, uint64_t h,
                                uint8_t kind, const void *vp, const void *fp,
                                id<MTLLibrary> vlib, id<MTLLibrary> flib) {
    return (e->hash == h && e->kind == kind &&
            e->vlib_ptr == vp && e->flib_ptr == fp &&
            e->vlib_ref == vlib && e->flib_ref == flib) ? 1 : 0;
}

static int core_lib_has_flag(core_shader_jobs_t *cc, id<MTLLibrary> vlib,
                             id<MTLLibrary> flib, uint8_t kind) {
    if (!cc || !cc->icb_rej || !vlib) return 0;
    const void *vp = (const void *)vlib;
    const void *fp = (const void *)flib;
    uint64_t h = core_lib_flag_hash(vp, fp, kind);
    uint32_t mask = CORE_ICB_REJ_CAP - 1u;
    uint32_t base = (uint32_t)(h & mask);
    int found = 0;
    bs_lock_lock(&cc->dedup_lock);
    for (uint32_t p = 0u; p < CORE_DEDUP_PROBES; p++) {
        core_icb_rej_entry_t *e = &cc->icb_rej[(base + p) & mask];
        if (e->hash != 0ull && core_icb_entry_match(e, h, kind, vp, fp, vlib, flib)) {
            e->last_use = ++cc->dedup_clock;
            found = 1;
            break;
        }
    }
    bs_lock_unlock(&cc->dedup_lock);
    return found;
}

static void core_lib_note_flag(core_shader_jobs_t *cc, id<MTLLibrary> vlib,
                               id<MTLLibrary> flib, uint8_t kind) {
    if (!cc || !cc->icb_rej || !vlib) return;
    const void *vp = (const void *)vlib;
    const void *fp = (const void *)flib;
    uint64_t h = core_lib_flag_hash(vp, fp, kind);
    uint32_t mask = CORE_ICB_REJ_CAP - 1u;
    uint32_t base = (uint32_t)(h & mask);

    id<MTLLibrary> old_v = nil;
    id<MTLLibrary> old_f = nil;
    bs_lock_lock(&cc->dedup_lock);
    uint32_t chosen = base;
    uint32_t empty_idx = UINT32_MAX;
    uint64_t oldest = UINT64_MAX;
    int matched = 0;
    for (uint32_t p = 0u; p < CORE_DEDUP_PROBES; p++) {
        uint32_t idx = (base + p) & mask;
        core_icb_rej_entry_t *e = &cc->icb_rej[idx];
        if (e->hash == 0ull) {
            if (empty_idx == UINT32_MAX) empty_idx = idx;
            continue;
        }
        if (core_icb_entry_match(e, h, kind, vp, fp, vlib, flib)) {
            chosen = idx;
            matched = 1;
            break;
        }
        if (e->last_use < oldest) {
            oldest = e->last_use;
            chosen = idx;
        }
    }
    if (!matched && empty_idx != UINT32_MAX) chosen = empty_idx;
    core_icb_rej_entry_t *dst = &cc->icb_rej[chosen];
    old_v         = dst->vlib_ref;
    old_f         = dst->flib_ref;
    dst->hash     = h;
    dst->last_use = ++cc->dedup_clock;
    dst->vlib_ptr = vp;
    dst->flib_ptr = fp;
    dst->vlib_ref = [vlib retain];
    dst->flib_ref = flib ? [flib retain] : nil;
    dst->kind     = kind;
    bs_lock_unlock(&cc->dedup_lock);
    [old_v release];
    [old_f release];
}

/* ============================================================================
 * SHA-256 Library Dedup Cache & AIR Library Loading
 * ============================================================================ */

static int core_lib_dedup_match(const core_lib_dedup_entry_t *de, uint64_t chash,
                                uint32_t clen,
                                const uint8_t digest[BS_HASH_SHA256_LEN]) {
    return (de->hash == chash && de->byte_len == clen &&
            de->lib != nil &&
            bs_mem_cmp(de->sha256, digest, BS_HASH_SHA256_LEN) == 0) ? 1 : 0;
}

static id<MTLLibrary> NS_RETURNS_RETAINED lib_dedup_lookup(
    core_shader_jobs_t *cc, uint64_t chash, uint32_t clen,
    const uint8_t digest[BS_HASH_SHA256_LEN]) {
    if (!cc || !cc->lib_dedup) return nil;
    uint32_t mask = CORE_LIB_DEDUP_CAP - 1u;
    uint32_t base = (uint32_t)(chash & mask);
    id<MTLLibrary> lib = nil;
    bs_lock_lock(&cc->dedup_lock);
    for (uint32_t p = 0u; p < CORE_DEDUP_PROBES; p++) {
        core_lib_dedup_entry_t *e = &cc->lib_dedup[(base + p) & mask];
        if (e->hash != 0ull && core_lib_dedup_match(e, chash, clen, digest)) {
            e->last_use = ++cc->dedup_clock;
            lib = [e->lib retain];
            break;
        }
    }
    bs_lock_unlock(&cc->dedup_lock);
    return lib;
}

static void lib_dedup_store(core_shader_jobs_t *cc, uint64_t chash, uint32_t clen,
                            const uint8_t digest[BS_HASH_SHA256_LEN], id<MTLLibrary> lib) {
    if (!cc || !cc->lib_dedup || !lib) return;
    uint32_t mask = CORE_LIB_DEDUP_CAP - 1u;
    uint32_t base = (uint32_t)(chash & mask);
    id<MTLLibrary> old_lib = nil;
    bs_lock_lock(&cc->dedup_lock);
    uint32_t chosen = base;
    uint32_t empty_idx = UINT32_MAX;
    uint64_t oldest = UINT64_MAX;
    int matched = 0;
    for (uint32_t p = 0u; p < CORE_DEDUP_PROBES; p++) {
        uint32_t idx = (base + p) & mask;
        core_lib_dedup_entry_t *e = &cc->lib_dedup[idx];
        if (e->hash == 0ull) {
            if (empty_idx == UINT32_MAX) empty_idx = idx;
            continue;
        }
        if (core_lib_dedup_match(e, chash, clen, digest)) {
            chosen = idx;
            matched = 1;
            break;
        }
        if (e->last_use < oldest) {
            oldest = e->last_use;
            chosen = idx;
        }
    }
    if (!matched && empty_idx != UINT32_MAX) chosen = empty_idx;
    core_lib_dedup_entry_t *dst = &cc->lib_dedup[chosen];
    old_lib       = dst->lib;
    dst->hash     = chash;
    dst->last_use = ++cc->dedup_clock;
    dst->byte_len = clen;
    (void)bs_mem_copy(NULL, dst->sha256, sizeof(dst->sha256), digest, BS_HASH_SHA256_LEN);
    dst->lib      = [lib retain];
    bs_lock_unlock(&cc->dedup_lock);
    [old_lib release];
}

id<MTLLibrary> NS_RETURNS_RETAINED core_shader_exec_lib(
    bs_core_shader_t *sh, id<MTL4Compiler> compiler,
    uint32_t slot, uint32_t gen, uint32_t is_air, uint32_t ver_tag,
    NSData *code_copy, uint8_t *out_uses_ts) {
    (void)compiler;
    (void)ver_tag;
    if (!sh || !code_copy) return nil;
    core_shader_jobs_t *cc = sh->jobs;
    id<MTLLibrary> lib = nil;
    @autoreleasepool {
        uint32_t clen = (uint32_t)code_copy.length;
        const uint8_t *bytes = (const uint8_t *)code_copy.bytes;
        const uint32_t bin_air    = (is_air & BS_CORE_LIB_FLAG_AIR_BINARY) ? 1u : 0u;
        const uint32_t no_disc_ts = (is_air & BS_CORE_LIB_FLAG_NO_DISC_TS) ? 1u : 0u;
        if (out_uses_ts) *out_uses_ts = no_disc_ts ? 0u : 1u;
        if (!bin_air || !bytes || clen < 4u ||
            bytes[0] != 'M' || bytes[1] != 'T' || bytes[2] != 'L' || bytes[3] != 'B') {
            if (cc) __atomic_fetch_add(&cc->stat_lib_compile_failed, 1ull, __ATOMIC_RELEASE);
            bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                             "lib_non_air_rejected", __func__, slot, gen,
                             BS_NIB_FMT_HEX, "flags", is_air);
            return nil;
        }
        uint8_t digest[BS_HASH_SHA256_LEN];
        bs_hash_sha256(bytes, code_copy.length, digest);
        uint64_t chash = bs_hash_sha256_u64(digest);

        int want_log = core_shader_has_log_state(sh);
        if (!want_log) {
            lib = lib_dedup_lookup(cc, chash, clen, digest);
        }
        int dedup_miss = (lib == nil) ? 1 : 0;
        if (!dedup_miss) {
            if (cc) __atomic_fetch_add(&cc->stat_lib_dedup_hits, 1u, __ATOMIC_RELAXED);
        } else {
            NSError *err = nil;
            lib = core_shader_compile_lib_bytes(sh, code_copy, &err);
            if (lib) {
                if (cc) __atomic_fetch_add(&cc->stat_lib_air_loaded, 1u, __ATOMIC_RELAXED);
            } else {
                if (cc) __atomic_fetch_add(&cc->stat_lib_compile_failed, 1ull, __ATOMIC_RELEASE);
                bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                                 "air_lib_load_fail", __func__, slot, gen,
                                 BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
            }
        }
        if (lib && cc &&
            ((is_air & BS_CORE_LIB_FLAG_NO_SPEC) != 0u ||
             (clen >= 11u &&
              (bs_mem_find(bytes, clen, "intersection_query", 18u) != NULL ||
               bs_mem_find(bytes, clen, "intersector", 11u) != NULL)))) {
            core_lib_note_flag(cc, lib, nil, CORE_LIB_FLAG_NO_SPEC);
        }
        if (dedup_miss && lib && cc) {
            lib_dedup_store(cc, chash, clen, digest, lib);
        }
    }
    return lib;
}

/* ============================================================================
 * Bounded-LRU Metal 4 Blend-Base Specialization Cache
 * ============================================================================ */

static void core_vtx_desc_copy_norm(bs_core_vtx_desc_t *dst, const bs_core_vtx_desc_t *src) {
    (void)bs_mem_zero(NULL, dst, sizeof(*dst));
    uint32_t na = (src->attr_count <= BS_CORE_MAX_VTX_ATTRS) ? src->attr_count : BS_CORE_MAX_VTX_ATTRS;
    uint32_t nb = (src->bind_count <= BS_CORE_MAX_VTX_BINDS) ? src->bind_count : BS_CORE_MAX_VTX_BINDS;
    dst->attr_count = na;
    dst->bind_count = nb;
    for (uint32_t i = 0u; i < na; i++) dst->attrs[i] = src->attrs[i];
    for (uint32_t i = 0u; i < nb; i++) dst->binds[i] = src->binds[i];
}

static uint64_t core_base_pso_hash(const core_base_pso_entry_t *k) {
    uint64_t h = BS_HASH_FNV64_SEED;
    h = bs_hash_fnv64_u64(h, (uint64_t)(uintptr_t)k->vlib_ptr);
    h = bs_hash_fnv64_u64(h, (uint64_t)(uintptr_t)k->flib_ptr);
    h = bs_hash_fnv64_cstr(h, k->vs_entry, sizeof(k->vs_entry));
    h = bs_hash_fnv64_cstr(h, k->fs_entry, sizeof(k->fs_entry));
    h = bs_hash_fnv64_u64(h, ((uint64_t)k->color_format << 32) | k->color_write_mask);
    h = bs_hash_fnv64_u64(h, ((uint64_t)k->sample_count << 32) | k->pso_flags);
    uint32_t ec = (k->extra_color_count <= BS_CORE_MAX_COLOR_ATTS - 1u)
                      ? k->extra_color_count : (BS_CORE_MAX_COLOR_ATTS - 1u);
    h = bs_hash_fnv64_u64(h, (uint64_t)ec);
    for (uint32_t i = 0u; i < ec; i++) {
        h = bs_hash_fnv64_u64(h, ((uint64_t)k->extra_color_formats[i] << 32) | k->extra_write_mask[i]);
    }
    uint32_t na = (k->vtx_desc.attr_count <= BS_CORE_MAX_VTX_ATTRS)
                      ? k->vtx_desc.attr_count : BS_CORE_MAX_VTX_ATTRS;
    uint32_t nb = (k->vtx_desc.bind_count <= BS_CORE_MAX_VTX_BINDS)
                      ? k->vtx_desc.bind_count : BS_CORE_MAX_VTX_BINDS;
    h = bs_hash_fnv64_u64(h, ((uint64_t)na << 32) | nb);
    for (uint32_t i = 0u; i < na; i++) {
        const bs_core_vtx_attr_t *a = &k->vtx_desc.attrs[i];
        h = bs_hash_fnv64_u64(h, ((uint64_t)a->location << 48) |
                                 ((uint64_t)a->buffer_index << 32) | (uint64_t)a->mtl_format);
        h = bs_hash_fnv64_u64(h, (uint64_t)a->offset);
    }
    for (uint32_t i = 0u; i < nb; i++) {
        const bs_core_vtx_bind_t *b = &k->vtx_desc.binds[i];
        h = bs_hash_fnv64_u64(h, ((uint64_t)b->stride << 32) | (uint64_t)b->step_function);
        h = bs_hash_fnv64_u64(h, ((uint64_t)b->buffer_index << 32) | (uint64_t)b->step_rate);
    }
    return h ? h : 1ull;
}

static int core_vtx_desc_eq(const bs_core_vtx_desc_t *a, const bs_core_vtx_desc_t *b) {
    uint32_t na   = (a->attr_count <= BS_CORE_MAX_VTX_ATTRS) ? a->attr_count : BS_CORE_MAX_VTX_ATTRS;
    uint32_t nb   = (a->bind_count <= BS_CORE_MAX_VTX_BINDS) ? a->bind_count : BS_CORE_MAX_VTX_BINDS;
    uint32_t mb_a = (b->attr_count <= BS_CORE_MAX_VTX_ATTRS) ? b->attr_count : BS_CORE_MAX_VTX_ATTRS;
    uint32_t mb_b = (b->bind_count <= BS_CORE_MAX_VTX_BINDS) ? b->bind_count : BS_CORE_MAX_VTX_BINDS;
    if (na != mb_a || nb != mb_b) return 0;
    for (uint32_t i = 0u; i < na; i++) {
        if (a->attrs[i].location     != b->attrs[i].location     ||
            a->attrs[i].buffer_index != b->attrs[i].buffer_index ||
            a->attrs[i].mtl_format   != b->attrs[i].mtl_format   ||
            a->attrs[i].offset       != b->attrs[i].offset) {
            return 0;
        }
    }
    for (uint32_t i = 0u; i < nb; i++) {
        if (a->binds[i].stride        != b->binds[i].stride        ||
            a->binds[i].step_function != b->binds[i].step_function ||
            a->binds[i].buffer_index  != b->binds[i].buffer_index  ||
            a->binds[i].step_rate     != b->binds[i].step_rate) {
            return 0;
        }
    }
    return 1;
}

static int core_base_pso_eq(const core_base_pso_entry_t *a, const core_base_pso_entry_t *b) {
    if (a->hash != b->hash ||
        a->vlib_ptr != b->vlib_ptr ||
        a->flib_ptr != b->flib_ptr ||
        a->color_format != b->color_format ||
        a->color_write_mask != b->color_write_mask ||
        a->sample_count != b->sample_count ||
        a->pso_flags != b->pso_flags ||
        a->extra_color_count != b->extra_color_count ||
        strncmp(a->vs_entry, b->vs_entry, sizeof(a->vs_entry)) != 0 ||
        strncmp(a->fs_entry, b->fs_entry, sizeof(a->fs_entry)) != 0) {
        return 0;
    }
    uint32_t ec = (a->extra_color_count <= BS_CORE_MAX_COLOR_ATTS - 1u)
                      ? a->extra_color_count : (BS_CORE_MAX_COLOR_ATTS - 1u);
    for (uint32_t i = 0u; i < ec; i++) {
        if (a->extra_color_formats[i] != b->extra_color_formats[i] ||
            a->extra_write_mask[i]    != b->extra_write_mask[i]) {
            return 0;
        }
    }
    return core_vtx_desc_eq(&a->vtx_desc, &b->vtx_desc);
}

typedef struct base_pso_wait_ctx {
    core_shader_jobs_t *cc;
    uint32_t            idx;
    uint64_t            gen;
} base_pso_wait_ctx_t;

static int base_pso_ready_pred(void *p) {
    const base_pso_wait_ctx_t *w = (const base_pso_wait_ctx_t *)p;
    bs_lock_lock(&w->cc->base_lock);
    const core_base_pso_entry_t *e = &w->cc->base_psos[w->idx];
    int done = (w->cc->stop != 0 || e->gen != w->gen || e->state != 1u) ? 1 : 0;
    bs_lock_unlock(&w->cc->base_lock);
    return done;
}

static uint32_t base_pso_pick_victim_locked(const core_shader_jobs_t *cc, uint64_t hash) {
    uint32_t mask = CORE_BASE_PSO_CAP - 1u;
    uint32_t base = (uint32_t)(hash & mask);
    uint32_t victim_idx = UINT32_MAX;
    uint64_t oldest_use = UINT64_MAX;
    for (uint32_t p = 0u; p < CORE_DEDUP_PROBES; p++) {
        uint32_t idx = (base + p) & mask;
        const core_base_pso_entry_t *e = &cc->base_psos[idx];
        if (e->hash == 0ull) return idx;
        if (e->state != 1u && e->last_use < oldest_use) {
            oldest_use = e->last_use;
            victim_idx = idx;
        }
    }
    return victim_idx;
}

static int core_blend_uses_dual_src(uint32_t bf) {
    if (bf == 0u) return 0;
    for (uint32_t sh = 0u; sh < 20u; sh += 5u) {
        uint32_t f = (bf >> sh) & 31u;
        if (f >= (uint32_t)MTLBlendFactorSource1Color &&
            f <= (uint32_t)MTLBlendFactorOneMinusSource1Alpha) return 1;
    }
    return 0;
}

static int core_base_pso_build_key(core_shader_jobs_t *cc, const bs_core_pso_desc_t *pkt,
                                   id<MTLLibrary> vlib, id<MTLLibrary> flib,
                                   int has_fs, uint32_t vs_cnt, uint32_t fs_cnt,
                                   core_base_pso_entry_t *key) {
    if (!cc || !cc->base_psos || cc->no_specialize || !has_fs || (vs_cnt != 0u) || (fs_cnt != 0u) ||
        core_lib_has_flag(cc, vlib, nil, CORE_LIB_FLAG_NO_SPEC) ||
        core_lib_has_flag(cc, flib, nil, CORE_LIB_FLAG_NO_SPEC) ||
        (pkt->pso_flags & BS_CORE_PSO_FLAG_RASTER_DISCARD) != 0u ||
        ((pkt->blend_enable & 1u) != 0u && core_blend_uses_dual_src(pkt->blend_factors)) ||
        pkt->color_format == 0u ||
        (pkt->color_format != 0xFFFFFFFFu && pkt->color_format >= 1000u) ||
        (pkt->color_format != 0xFFFFFFFFu && pkt->color_write_mask != 0u &&
         (pkt->color_write_mask & 0xFu) == 0u)) {
        return 0;
    }
    uint32_t ec_chk = (pkt->extra_color_count <= BS_CORE_MAX_COLOR_ATTS - 1u)
                        ? pkt->extra_color_count : (BS_CORE_MAX_COLOR_ATTS - 1u);
    int has_active_color = (pkt->color_format != 0xFFFFFFFFu) ? 1 : 0;
    for (uint32_t i = 0u; i < ec_chk; i++) {
        uint32_t ef = pkt->extra_color_formats[i];
        if (ef == 0xFFFFFFFFu) continue;
        if (ef >= 1000u ||
            (pkt->extra_write_mask[i] != 0u && (pkt->extra_write_mask[i] & 0xFu) == 0u)) {
            return 0;
        }
        if (ef > 0u) has_active_color = 1;
    }
    if (!has_active_color) return 0;
    (void)bs_mem_zero(NULL, key, sizeof(*key));
    key->vlib_ptr          = (const void *)vlib;
    key->flib_ptr          = (const void *)flib;
    size_t vs_n = strnlen(pkt->vs_entry, sizeof(key->vs_entry) - 1u);
    size_t fs_n = strnlen(pkt->fs_entry, sizeof(key->fs_entry) - 1u);
    if (vs_n > 0u) (void)bs_mem_copy(NULL, key->vs_entry, sizeof(key->vs_entry) - 1u, pkt->vs_entry, vs_n);
    if (fs_n > 0u) (void)bs_mem_copy(NULL, key->fs_entry, sizeof(key->fs_entry) - 1u, pkt->fs_entry, fs_n);
    key->color_format      = pkt->color_format;
    key->color_write_mask  = pkt->color_write_mask;
    key->sample_count      = (pkt->sample_count > 0u) ? pkt->sample_count : 1u;
    key->pso_flags         = pkt->pso_flags;
    key->extra_color_count = ec_chk;
    for (uint32_t i = 0u; i < ec_chk; i++) {
        key->extra_color_formats[i] = pkt->extra_color_formats[i];
        key->extra_write_mask[i]    = pkt->extra_write_mask[i];
    }
    core_vtx_desc_copy_norm(&key->vtx_desc, &pkt->vtx_desc);
    key->hash = core_base_pso_hash(key);
    return 1;
}

static core_base_pso_entry_t *base_pso_find_locked(core_shader_jobs_t *cc,
                                                   const core_base_pso_entry_t *key) {
    uint32_t mask = CORE_BASE_PSO_CAP - 1u;
    uint32_t base = (uint32_t)(key->hash & mask);
    for (uint32_t p = 0u; p < CORE_DEDUP_PROBES; p++) {
        core_base_pso_entry_t *e = &cc->base_psos[(base + p) & mask];
        if (e->hash != 0ull && core_base_pso_eq(e, key)) return e;
    }
    return NULL;
}

static id<MTLRenderPipelineState> NS_RETURNS_RETAINED build_and_publish_base_pso(
    bs_core_shader_t *sh, core_shader_jobs_t *cc, id<MTL4Compiler> compiler,
    const bs_core_pso_desc_t *pkt, id<MTLLibrary> vlib, id<MTLLibrary> flib,
    int has_fs, int try_icb,
    const bs_core_spec_const_t *vs_spec, uint32_t vs_cnt,
    const bs_core_spec_const_t *fs_spec, uint32_t fs_cnt,
    uint32_t slot_idx, uint64_t slot_gen, int *out_xpc_crash) {
    if (out_xpc_crash) *out_xpc_crash = 0;
    MTL4RenderPipelineDescriptor *urpd = core_shader_build_rpd(
        sh, pkt, vlib, flib, has_fs, 1, vs_spec, vs_cnt, fs_spec, fs_cnt);
    if (!urpd) {
        bs_lock_lock(&cc->base_lock);
        if (cc->base_psos[slot_idx].gen == slot_gen) cc->base_psos[slot_idx].state = 3u;
        bs_lock_unlock(&cc->base_lock);
        bs_waitword_wake_all(&cc->base_ww);
        return nil;
    }
    if (!try_icb) {
        urpd.supportIndirectCommandBuffers = MTL4IndirectCommandBufferSupportStateDisabled;
    }
    NSError *berr = nil;
    id<MTLRenderPipelineState> bp = core_shader_lookup_render_icb(sh, urpd);
    if (!bp) bp = core_shader_build_render_icb_cold(compiler, urpd, try_icb, &berr, NULL);
    int xpc_crash = (!bp && core_shader_err_is_xpc_crash(berr)) ? 1 : 0;
    if (out_xpc_crash) *out_xpc_crash = xpc_crash;
    if (bp && try_icb &&
        urpd.supportIndirectCommandBuffers == MTL4IndirectCommandBufferSupportStateDisabled) {
        core_lib_note_flag(cc, vlib, flib, CORE_LIB_FLAG_NO_ICB);
    }
    [urpd release];

    id<MTLRenderPipelineState> old_bp = nil;
    id<MTLRenderPipelineState> ret_bp = nil;
    bs_lock_lock(&cc->base_lock);
    if (cc->base_psos[slot_idx].gen == slot_gen) {
        if (bp) {
            old_bp = cc->base_psos[slot_idx].base_pso;
            cc->base_psos[slot_idx].base_pso = [bp retain];
            cc->base_psos[slot_idx].state    = 2u;
            ret_bp = bp;
            bp = nil;
            __atomic_fetch_add(&cc->stat_base_built, 1u, __ATOMIC_RELAXED);
        } else {
            cc->base_psos[slot_idx].state = xpc_crash ? 0u : 3u;
        }
    }
    bs_lock_unlock(&cc->base_lock);
    [old_bp release];
    [bp release];
    bs_waitword_wake_all(&cc->base_ww);
    return ret_bp;
}

static id<MTLRenderPipelineState> NS_RETURNS_RETAINED acquire_blend_base_pso(
    bs_core_shader_t *sh, core_shader_jobs_t *cc, id<MTL4Compiler> compiler,
    const bs_core_pso_desc_t *pkt, id<MTLLibrary> vlib, id<MTLLibrary> flib,
    int has_fs, int try_icb,
    const bs_core_spec_const_t *vs_spec, uint32_t vs_cnt,
    const bs_core_spec_const_t *fs_spec, uint32_t fs_cnt,
    int *out_xpc_crash) {
    if (out_xpc_crash) *out_xpc_crash = 0;
    if (!cc || !cc->base_psos) return nil;
    core_base_pso_entry_t key;
    if (!core_base_pso_build_key(cc, pkt, vlib, flib, has_fs, vs_cnt, fs_cnt, &key)) {
        return nil;
    }

    id<MTLRenderPipelineState> base_pso = nil;
    id<MTLLibrary> old_v = nil;
    id<MTLLibrary> old_f = nil;
    id<MTLRenderPipelineState> old_bp = nil;
    int should_build = 0;
    int should_wait  = 0;
    uint32_t slot_idx = UINT32_MAX;
    uint64_t slot_gen = 0ull;

    bs_lock_lock(&cc->base_lock);
    core_base_pso_entry_t *hit = base_pso_find_locked(cc, &key);
    if (!hit) {
        uint32_t victim = base_pso_pick_victim_locked(cc, key.hash);
        if (victim != UINT32_MAX) {
            core_base_pso_entry_t *dst = &cc->base_psos[victim];
            uint64_t next_gen = dst->gen + 1ull;
            old_v  = dst->vlib_ref;
            old_f  = dst->flib_ref;
            old_bp = dst->base_pso;
            (void)bs_mem_copy(NULL, dst, sizeof(*dst), &key, sizeof(key));
            dst->vlib_ref = [vlib retain];
            dst->flib_ref = flib ? [flib retain] : nil;
            dst->base_pso = nil;
            dst->gen      = next_gen;
            dst->last_use = ++cc->base_clock;
            dst->state    = 0u;
        }
    } else {
        hit->last_use = ++cc->base_clock;
        slot_idx = (uint32_t)(hit - cc->base_psos);
        slot_gen = hit->gen;
        if (hit->state == 0u) {
            hit->state   = 1u;
            should_build = 1;
        } else if (hit->state == 1u && !cc->stop) {
            should_wait  = 1;
        } else if (hit->state == 2u) {
            base_pso     = [hit->base_pso retain];
        }
    }
    bs_lock_unlock(&cc->base_lock);
    [old_v release];
    [old_f release];
    [old_bp release];

    if (should_wait && slot_idx != UINT32_MAX) {
        base_pso_wait_ctx_t wctx = { cc, slot_idx, slot_gen };
        (void)bs_waitword_wait(&cc->base_ww, base_pso_ready_pred, &wctx, BS_FUTEX_INFINITE);
        bs_lock_lock(&cc->base_lock);
        if (cc->base_psos[slot_idx].gen == slot_gen && cc->base_psos[slot_idx].state == 2u) {
            cc->base_psos[slot_idx].last_use = ++cc->base_clock;
            base_pso = [cc->base_psos[slot_idx].base_pso retain];
        }
        bs_lock_unlock(&cc->base_lock);
    }

    if (should_build && slot_idx != UINT32_MAX) {
        base_pso = build_and_publish_base_pso(sh, cc, compiler, pkt, vlib, flib, has_fs, try_icb,
                                              vs_spec, vs_cnt, fs_spec, fs_cnt,
                                              slot_idx, slot_gen, out_xpc_crash);
    }
    return base_pso;
}

/* ============================================================================
 * Render, Mesh & Compute PSO Single-Pass Compile Runners
 * ============================================================================ */

static size_t jobs_cstr_len(const char *s, size_t cap) {
    size_t n = 0u;
    while (n < cap && s[n] != '\0') n++;
    return n;
}

static uint32_t jobs_pso_did_slot(const bs_core_hw_scope_t *hs,
                                  uint32_t pso_flags, uint32_t draw_id_buf_slot) {
    uint32_t max_buf = (hs && hs->max_arg_buf_binds) ? hs->max_arg_buf_binds : 31u;
    return ((pso_flags & BS_CORE_PSO_FLAG_USES_DRAW_ID) != 0u && draw_id_buf_slot < max_buf)
               ? draw_id_buf_slot : BS_CORE_SLOT_UNSET;
}

static void jobs_extract_render_manifest_if_capture(bs_core_shader_t *sh,
                                                    id<MTLRenderPipelineState> pso,
                                                    id<MTLRenderPipelineState> base_pso,
                                                    uint32_t pso_flags, uint32_t draw_id_buf_slot,
                                                    bs_core_pso_manifest_t *out_manifest) {
    if (!out_manifest || !pso || !jobs_capture_on(sh)) return;
    bs_core_hw_scope_t hs;
    core_shader_copy_hw_scope(sh, &hs);
    MTLRenderPipelineReflection *ref = pso.reflection ? pso.reflection
                                                      : (base_pso ? base_pso.reflection : nil);
    core_shader_extract_render_manifest(
        ref, &hs, jobs_pso_did_slot(&hs, pso_flags, draw_id_buf_slot), out_manifest);
}

static void jobs_note_compile_fail(bs_core_shader_t *sh, uint32_t kind, const char *fn_name,
                                   uint32_t slot, uint32_t gen, NSError *err,
                                   int is_xpc, int *out_xpc_crash) {
    if (is_xpc && out_xpc_crash) {
        *out_xpc_crash = 1;
        return;
    }
    core_shader_jobs_t *cc = sh ? sh->jobs : NULL;
    static const char *const kTag[3] = {
        "pso_compile_fail", "mesh_pso_compile_fail", "cpso_compile_fail"
    };
    if (cc) {
        if (kind == 0u)      __atomic_fetch_add(&cc->stat_pso_compile_failed, 1ull, __ATOMIC_RELEASE);
        else if (kind == 1u) __atomic_fetch_add(&cc->stat_mesh_pso_compile_failed, 1ull, __ATOMIC_RELEASE);
        else                 __atomic_fetch_add(&cc->stat_cpso_compile_failed, 1ull, __ATOMIC_RELEASE);
    }
    uint32_t code = err ? (uint32_t)err.code : (is_xpc ? (uint32_t)MTLLibraryErrorInternal : 0u);
    bs_nibbler_fault(sh ? sh->nibbler : NULL, "core.shader", BS_NIB_LEVEL_ERROR,
                     kTag[kind < 3u ? kind : 0u], fn_name, slot, gen,
                     BS_NIB_FMT_I32, "err_code", code);
}

id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_exec_pso(
    bs_core_shader_t *sh, id<MTL4Compiler> compiler,
    const bs_core_pso_desc_t *pkt, id<MTLLibrary> vlib, id<MTLLibrary> flib,
    const bs_core_spec_const_t *vs_spec, uint32_t vs_cnt,
    const bs_core_spec_const_t *fs_spec, uint32_t fs_cnt,
    uint8_t *out_icb_ok, int *out_cold_compiled,
    bs_core_pso_manifest_t *out_manifest, int *out_xpc_crash) {
    if (out_icb_ok) *out_icb_ok = 0u;
    if (out_cold_compiled) *out_cold_compiled = 0;
    if (out_xpc_crash) *out_xpc_crash = 0;
    if (out_manifest) (void)bs_mem_zero(NULL, out_manifest, sizeof(*out_manifest));
    if (!sh || !pkt) return nil;
    core_shader_jobs_t *cc = sh->jobs;
    id<MTLRenderPipelineState> pso = nil;
    @autoreleasepool {
        int has_fs = (pkt->fs_entry[0] != '\0') ? 1 : 0;
        if (!vlib || (has_fs && !flib)) {
            if (cc) __atomic_fetch_add(&cc->stat_pso_compile_failed, 1ull, __ATOMIC_RELEASE);
            bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_WARN,
                             "pso_missing_lib", __func__, pkt->slot, pkt->gen,
                             BS_NIB_FMT_HEX, "lib_mask", (vlib ? 1u : 0u) | (flib ? 2u : 0u));
            return nil;
        }
        if (cc) __atomic_fetch_add(&cc->stat_total, 1u, __ATOMIC_RELAXED);
        int try_icb = !core_lib_has_flag(cc, vlib, flib, CORE_LIB_FLAG_NO_ICB);
        MTL4RenderPipelineDescriptor *rpd = core_shader_build_rpd(
            sh, pkt, vlib, flib, has_fs, 0, vs_spec, vs_cnt, fs_spec, fs_cnt);
        if (!rpd || !rpd.vertexFunctionDescriptor || (has_fs && !rpd.fragmentFunctionDescriptor)) {
            [rpd release];
            if (cc) __atomic_fetch_add(&cc->stat_pso_compile_failed, 1ull, __ATOMIC_RELEASE);
            bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                             "pso_nil_func_desc", __func__, pkt->slot, pkt->gen,
                             BS_NIB_FMT_U32, "has_fs", (uint32_t)has_fs);
            return nil;
        }
        if (!try_icb) rpd.supportIndirectCommandBuffers = MTL4IndirectCommandBufferSupportStateDisabled;
        pso = core_shader_lookup_render_icb(sh, rpd);
        int archive_hit = (pso != nil) ? 1 : 0;
        jobs_note_archive_lookup(sh, archive_hit);

        int xpc_crash = 0;
        id<MTLRenderPipelineState> base_pso = archive_hit ? nil
            : acquire_blend_base_pso(sh, cc, compiler, pkt, vlib, flib, has_fs, try_icb,
                                     vs_spec, vs_cnt, fs_spec, fs_cnt, &xpc_crash);
        NSError *err = nil;
        if (base_pso) {
            pso = [compiler newRenderPipelineStateBySpecializationWithDescriptor:rpd
                                                                        pipeline:base_pso
                                                                           error:&err];
            if (pso) {
                if (cc) __atomic_fetch_add(&cc->stat_spec_hits, 1u, __ATOMIC_RELAXED);
            } else if (core_shader_err_is_xpc_crash(err)) {
                xpc_crash = 1;
            } else {
                err = nil;
                if (cc) __atomic_fetch_add(&cc->stat_spec_fallback, 1u, __ATOMIC_RELAXED);
            }
        }
        bs_core_pso_icb_timing_t tm = { -1.0, 0.0, 0.0, (cc && cc->pso_timing) ? 1 : 0, pkt->slot, sh->nibbler };
        if (!pso && !xpc_crash) {
            pso = core_shader_build_render_icb_cold(compiler, rpd, try_icb, &err,
                                                    (cc && cc->pso_timing) ? &tm : NULL);
            if (!pso && core_shader_err_is_xpc_crash(err)) xpc_crash = 1;
            if (pso && try_icb &&
                rpd.supportIndirectCommandBuffers == MTL4IndirectCommandBufferSupportStateDisabled) {
                core_lib_note_flag(cc, vlib, flib, CORE_LIB_FLAG_NO_ICB);
            }
        }
        if (cc && cc->pso_timing) {
            bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_INFO, "pso_compile_time",
                             __func__, pkt->slot, pkt->gen, BS_NIB_FMT_U32, "dur_us",
                             (uint32_t)((tm.first_ms + tm.retry_ms) * 1000.0));
        }
        if (out_icb_ok) {
            *out_icb_ok = (pso != nil &&
                           rpd.supportIndirectCommandBuffers == MTL4IndirectCommandBufferSupportStateEnabled &&
                           pso.supportIndirectCommandBuffers) ? 1u : 0u;
        }
        if (out_cold_compiled) *out_cold_compiled = (pso != nil && !archive_hit) ? 1 : 0;
        if (out_manifest && pso) {
            jobs_extract_render_manifest_if_capture(
                sh, pso, base_pso, pkt->pso_flags, pkt->draw_id_buf_slot, out_manifest);
            core_shader_pass_sig_from_pso(pkt, &out_manifest->pass_sig);
        }
        if (!pso) jobs_note_compile_fail(sh, 0u, __func__, pkt->slot, pkt->gen, err, xpc_crash, out_xpc_crash);
        [base_pso release];
        [rpd release];
    }
    return pso;
}

id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_exec_mesh_pso(
    bs_core_shader_t *sh, id<MTL4Compiler> compiler,
    const bs_core_mesh_pso_desc_t *pkt,
    id<MTLLibrary> olib, id<MTLLibrary> mlib, id<MTLLibrary> flib,
    const bs_core_spec_const_t *obj_spec, uint32_t obj_cnt,
    const bs_core_spec_const_t *mesh_spec, uint32_t mesh_cnt,
    const bs_core_spec_const_t *fs_spec, uint32_t fs_cnt,
    int *out_cold_compiled, bs_core_pso_manifest_t *out_manifest, int *out_xpc_crash) {
    if (out_cold_compiled) *out_cold_compiled = 0;
    if (out_xpc_crash) *out_xpc_crash = 0;
    if (out_manifest) (void)bs_mem_zero(NULL, out_manifest, sizeof(*out_manifest));
    if (!sh || !pkt) return nil;
    core_shader_jobs_t *cc = sh->jobs;
    id<MTLRenderPipelineState> pso = nil;
    @autoreleasepool {
        int has_obj = (pkt->obj_entry[0] != '\0') ? 1 : 0;
        int has_fs  = (pkt->fs_entry[0]  != '\0') ? 1 : 0;
        if (!mlib || (has_obj && !olib) || (has_fs && !flib)) {
            if (cc) __atomic_fetch_add(&cc->stat_mesh_pso_compile_failed, 1ull, __ATOMIC_RELEASE);
            bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                             "mesh_pso_missing_lib", __func__, pkt->slot, pkt->gen,
                             BS_NIB_FMT_HEX, "lib_mask", (olib ? 1u : 0u) | (mlib ? 2u : 0u) | (flib ? 4u : 0u));
            return nil;
        }
        if (cc) __atomic_fetch_add(&cc->stat_total, 1u, __ATOMIC_RELAXED);

        MTL4MeshRenderPipelineDescriptor *mpd = core_shader_build_mesh_desc(
            sh, pkt, olib, mlib, flib, has_obj, has_fs,
            obj_spec, obj_cnt, mesh_spec, mesh_cnt, fs_spec, fs_cnt);
        if (!mpd || !mpd.meshFunctionDescriptor ||
            (has_obj && !mpd.objectFunctionDescriptor) ||
            (has_fs && !mpd.fragmentFunctionDescriptor)) {
            [mpd release];
            if (cc) __atomic_fetch_add(&cc->stat_mesh_pso_compile_failed, 1ull, __ATOMIC_RELEASE);
            bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                             "mesh_pso_nil_func_desc", __func__, pkt->slot, pkt->gen,
                             BS_NIB_FMT_HEX, "stage_mask", (has_obj ? 1u : 0u) | (has_fs ? 2u : 0u));
            return nil;
        }
        NSError *err = nil;
        pso = core_shader_lookup_render(sh, mpd);
        int archive_hit = (pso != nil) ? 1 : 0;
        jobs_note_archive_lookup(sh, archive_hit);
        if (!pso) {
            pso = [compiler newRenderPipelineStateWithDescriptor:mpd
                                             compilerTaskOptions:nil
                                                           error:&err];
        }
        [mpd release];
        if (out_cold_compiled) *out_cold_compiled = (pso != nil && !archive_hit) ? 1 : 0;
        if (out_manifest && pso) {
            jobs_extract_render_manifest_if_capture(
                sh, pso, nil, pkt->pso_flags, pkt->draw_id_buf_slot, out_manifest);
            core_shader_pass_sig_from_mesh_pso(pkt, &out_manifest->pass_sig);
        }
        if (!pso) {
            jobs_note_compile_fail(sh, 1u, __func__, pkt->slot, pkt->gen, err,
                                   core_shader_err_is_xpc_crash(err), out_xpc_crash);
        }
    }
    return pso;
}

static int cpso_dedup_match(const core_cpso_dedup_entry_t *de, uint64_t chash,
                            const void *lptr, const bs_core_compute_pso_desc_t *pkt) {
    if (de->hash != chash || de->lib_ptr != lptr || de->pso == nil ||
        de->wg[0] != pkt->wg_x || de->wg[1] != pkt->wg_y || de->wg[2] != pkt->wg_z) {
        return 0;
    }
    size_t n = jobs_cstr_len(pkt->cs_entry, sizeof(pkt->cs_entry));
    return (n < sizeof(de->entry) && de->entry[n] == '\0' &&
            (n == 0u || bs_mem_cmp(de->entry, pkt->cs_entry, n) == 0)) ? 1 : 0;
}

static id<MTLComputePipelineState> NS_RETURNS_RETAINED cpso_dedup_lookup(
    core_shader_jobs_t *cc, uint64_t chash, const void *lptr,
    const bs_core_compute_pso_desc_t *pkt) {
    if (!cc || !cc->cpso_dedup) return nil;
    uint32_t mask = CORE_CPSO_DEDUP_CAP - 1u;
    uint32_t base = (uint32_t)(chash & mask);
    id<MTLComputePipelineState> pso = nil;
    bs_lock_lock(&cc->dedup_lock);
    for (uint32_t p = 0u; p < CORE_DEDUP_PROBES; p++) {
        core_cpso_dedup_entry_t *e = &cc->cpso_dedup[(base + p) & mask];
        if (e->hash != 0ull && cpso_dedup_match(e, chash, lptr, pkt)) {
            e->last_use = ++cc->dedup_clock;
            pso = [e->pso retain];
            break;
        }
    }
    bs_lock_unlock(&cc->dedup_lock);
    return pso;
}

static void cpso_dedup_store(core_shader_jobs_t *cc, uint64_t chash, const void *lptr,
                             const bs_core_compute_pso_desc_t *pkt,
                             id<MTLLibrary> clib, id<MTLComputePipelineState> pso) {
    if (!cc || !cc->cpso_dedup || !pso) return;
    uint32_t mask = CORE_CPSO_DEDUP_CAP - 1u;
    uint32_t base = (uint32_t)(chash & mask);
    id<MTLLibrary> old_lib = nil;
    id<MTLComputePipelineState> old_pso = nil;
    bs_lock_lock(&cc->dedup_lock);
    uint32_t chosen = base;
    uint32_t empty_idx = UINT32_MAX;
    uint64_t oldest = UINT64_MAX;
    int matched = 0;
    for (uint32_t p = 0u; p < CORE_DEDUP_PROBES; p++) {
        uint32_t idx = (base + p) & mask;
        core_cpso_dedup_entry_t *e = &cc->cpso_dedup[idx];
        if (e->hash == 0ull) {
            if (empty_idx == UINT32_MAX) empty_idx = idx;
            continue;
        }
        if (cpso_dedup_match(e, chash, lptr, pkt)) {
            chosen = idx;
            matched = 1;
            break;
        }
        if (e->last_use < oldest) {
            oldest = e->last_use;
            chosen = idx;
        }
    }
    if (!matched && empty_idx != UINT32_MAX) chosen = empty_idx;
    core_cpso_dedup_entry_t *dst = &cc->cpso_dedup[chosen];
    old_lib       = dst->lib_ref;
    old_pso       = dst->pso;
    dst->hash     = chash;
    dst->last_use = ++cc->dedup_clock;
    dst->lib_ptr  = lptr;
    dst->wg[0]    = pkt->wg_x;
    dst->wg[1]    = pkt->wg_y;
    dst->wg[2]    = pkt->wg_z;
    size_t elen = jobs_cstr_len(pkt->cs_entry, sizeof(pkt->cs_entry));
    if (elen >= sizeof(dst->entry)) elen = sizeof(dst->entry) - 1u;
    if (elen > 0u) (void)bs_mem_copy(NULL, dst->entry, sizeof(dst->entry) - 1u, pkt->cs_entry, elen);
    dst->entry[elen] = '\0';
    dst->lib_ref  = [clib retain];
    dst->pso      = [pso retain];
    bs_lock_unlock(&cc->dedup_lock);
    [old_lib release];
    [old_pso release];
}

id<MTLComputePipelineState> NS_RETURNS_RETAINED core_shader_exec_cpso(
    bs_core_shader_t *sh, id<MTL4Compiler> compiler,
    const bs_core_compute_pso_desc_t *pkt, id<MTLLibrary> clib,
    const bs_core_spec_const_t *cs_spec, uint32_t cs_cnt,
    int *out_cold_compiled, bs_core_pso_manifest_t *out_manifest, int *out_xpc_crash) {
    if (out_cold_compiled) *out_cold_compiled = 0;
    if (out_xpc_crash) *out_xpc_crash = 0;
    if (out_manifest) (void)bs_mem_zero(NULL, out_manifest, sizeof(*out_manifest));
    if (!sh || !pkt) return nil;
    core_shader_jobs_t *cc = sh->jobs;
    if (!clib) {
        if (cc) __atomic_fetch_add(&cc->stat_cpso_compile_failed, 1ull, __ATOMIC_RELEASE);
        bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                         "cpso_missing_lib", __func__, pkt->slot, pkt->gen,
                         BS_NIB_FMT_U32, "slot", pkt->slot);
        return nil;
    }
    id<MTLComputePipelineState> pso = nil;
    @autoreleasepool {
        if (cc) __atomic_fetch_add(&cc->stat_total, 1u, __ATOMIC_RELAXED);
        const void *lptr = (const void *)clib;
        uint64_t chash = BS_HASH_FNV64_SEED;
        chash = bs_hash_fnv64_u64(chash, (uint64_t)(uintptr_t)lptr);
        chash = bs_hash_fnv64_u64(chash, ((uint64_t)pkt->wg_x << 32) | pkt->wg_y);
        chash = bs_hash_fnv64_u64(chash, (uint64_t)pkt->wg_z);
        chash = bs_hash_fnv64_cstr(chash, pkt->cs_entry, sizeof(pkt->cs_entry) - 1u);
        if (chash == 0ull) chash = 1ull;

        int has_cs_spec = (cs_cnt != 0u) ? 1 : 0;
        if (!has_cs_spec) {
            pso = cpso_dedup_lookup(cc, chash, lptr, pkt);
        }
        if (!pso) {
            MTL4ComputePipelineDescriptor *cpd = core_shader_build_comp_desc(sh, pkt, clib, cs_spec, cs_cnt);
            NSError *err = nil;
            int archive_hit = 0;
            if (cpd && cpd.computeFunctionDescriptor) {
                pso = core_shader_lookup_compute(sh, cpd);
                archive_hit = (pso != nil) ? 1 : 0;
                jobs_note_archive_lookup(sh, archive_hit);
                if (!pso) {
                    pso = [compiler newComputePipelineStateWithDescriptor:cpd
                                                      compilerTaskOptions:nil
                                                                    error:&err];
                }
            }
            [cpd release];
            if (pso) {
                if (!has_cs_spec) cpso_dedup_store(cc, chash, lptr, pkt, clib, pso);
                if (out_cold_compiled) *out_cold_compiled = !archive_hit ? 1 : 0;
            } else {
                jobs_note_compile_fail(sh, 2u, __func__, pkt->slot, pkt->gen, err,
                                       core_shader_err_is_xpc_crash(err), out_xpc_crash);
            }
        }
        if (jobs_capture_on(sh) && out_manifest && pso) {
            bs_core_hw_scope_t hs;
            core_shader_copy_hw_scope(sh, &hs);
            core_shader_extract_compute_manifest(pso.reflection, &hs, out_manifest);
        }
    }
    return pso;
}
