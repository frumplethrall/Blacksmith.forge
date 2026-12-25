/*
 * Blacksmith/core/src/bs_core_shader_flush.m
 * Core Lane 3 (core_shader), Layer 3.0d: plain Objective-C (-std=c23 -fno-objc-arc)
 * epoch-rotated MTL4PipelineDataSetSerializer / per-worker MTL4Compiler generation
 * manager and dedicated E-core (BS_OS_QOS_UTILITY) background archive flusher.
 *
 * Isolates concurrent Metal 4 pipeline compilation from serializeAsArchiveAndFlushToURL:
 * by swapping to a freshly constructed (serializer, w_compilers[]) generation and
 * draining only in-flight jobs on the retired generation before writing it to disk —
 * zero P-core compile worker stalls during disk serialization.
 *
 * Strictly depends downward on bs_core_shader_build.m, core_sync, Bellows, and Nibbler.
 */
#include "bs_core_shader_internal.h"
#include "bs_bellows_futex.h"
#include "bs_bellows_hash.h"
#include "bs_bellows_lock.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#define CORE_SH_FLUSH_MAX_WORKERS     16u
#define CORE_SH_IDLE_FLUSH_MIN_COLD   256u
#define CORE_SH_INC_FLUSH_DEBOUNCE_MS 60000.0
#define CORE_SH_MAX_SESSION_INC_FLUSH 16u
#define CORE_SH_KEY_SET_INIT_CAP      256u

/* ============================================================================
 * Pure-C23 Open-Addressed Archive-Key Dedup Hash Set
 * ============================================================================ */

typedef struct sh_key_set {
    uint64_t *keys;
    size_t    cap;
    size_t    count;
} sh_key_set_t;

static int sh_key_set_grow(sh_key_set_t *s) {
    size_t ncap = (s->cap > 0u) ? (s->cap * 2u) : CORE_SH_KEY_SET_INIT_CAP;
    uint64_t *nk = (uint64_t *)bs_mem_host_calloc(NULL, ncap, sizeof(uint64_t));
    if (!nk) return 0;
    size_t mask = ncap - 1u;
    for (size_t i = 0u; i < s->cap; i++) {
        uint64_t k = s->keys[i];
        if (k == 0ull) continue;
        size_t idx = (size_t)(bs_hash_mix64(k) & (uint64_t)mask);
        while (nk[idx] != 0ull) idx = (idx + 1u) & mask;
        nk[idx] = k;
    }
    bs_mem_host_free(NULL, s->keys);
    s->keys = nk;
    s->cap  = ncap;
    return 1;
}

static int sh_key_set_insert(sh_key_set_t *s, uint64_t key) {
    if (key == 0ull) return 1;
    if ((s->count + 1u) * 10u >= s->cap * 7u && !sh_key_set_grow(s)) return 1;
    size_t mask = s->cap - 1u;
    size_t idx = (size_t)(bs_hash_mix64(key) & (uint64_t)mask);
    while (s->keys[idx] != 0ull) {
        if (s->keys[idx] == key) return 0;
        idx = (idx + 1u) & mask;
    }
    s->keys[idx] = key;
    s->count++;
    return 1;
}

static void sh_key_set_destroy(sh_key_set_t *s) {
    bs_mem_host_free(NULL, s->keys);
    s->keys  = NULL;
    s->cap   = 0u;
    s->count = 0u;
}

/* ============================================================================
 * Epoch-Rotated Compiler + Serializer Generation Bundle
 * ============================================================================ */

typedef struct sh_compiler_gen {
    id<MTL4PipelineDataSetSerializer> serializer;
    id<MTL4Compiler>                  w_compilers[CORE_SH_FLUSH_MAX_WORKERS];
    uint32_t                          nworkers;
    uint32_t                          active_uses;   /* guarded by fl->lock */
    int                               retired;       /* guarded by fl->lock */
    uint32_t                          captured_cold; /* atomic */
    uint32_t                          captured_any;  /* atomic */
} sh_compiler_gen_t;

struct core_shader_flush {
    bs_core_shader_t  *sh;
    uint32_t           nworkers;
    int                want_cache;
    int                no_inc_flush;

    bs_lock_t          lock;
    bs_waitword_t      flush_ww;
    bs_waitword_t     *pool_wake_ww;
    bs_os_thread_t    *flush_thread;
    sh_compiler_gen_t *cur_gen;
    sh_compiler_gen_t *pending_old_gen;
    int                flush_requested; /* guarded by lock */
    int                flush_in_flight; /* atomic */
    int                stop;            /* guarded by lock */
    int                shutdown_done;   /* atomic */
    double             last_flush_ms;   /* guarded by lock */
    uint32_t           flushed_shards;  /* guarded by lock / shutdown */
    uint32_t           inc_flushes;     /* atomic */
    uint32_t           archive_dedups;  /* atomic */

    bs_lock_t          key_lock;
    sh_key_set_t       archived_pso_keys;
};

static void sh_compiler_gen_destroy(sh_compiler_gen_t *g) {
    if (!g) return;
    @autoreleasepool {
        for (uint32_t i = 0u; i < CORE_SH_FLUSH_MAX_WORKERS; i++) {
            [g->w_compilers[i] release];
            g->w_compilers[i] = nil;
        }
        [g->serializer release];
        g->serializer = nil;
    }
    bs_mem_host_free(NULL, g);
}

static sh_compiler_gen_t *sh_compiler_gen_create(bs_core_shader_t *sh,
                                                 uint32_t nworkers,
                                                 int want_cache) {
    if (!sh || !sh->device || nworkers == 0u || nworkers > CORE_SH_FLUSH_MAX_WORKERS) return NULL;
    sh_compiler_gen_t *g = (sh_compiler_gen_t *)bs_mem_host_calloc(
        NULL, 1u, sizeof(sh_compiler_gen_t));
    if (!g) return NULL;
    g->nworkers = nworkers;
    @autoreleasepool {
        if (want_cache) {
            MTL4PipelineDataSetSerializerDescriptor *wsd =
                [[MTL4PipelineDataSetSerializerDescriptor alloc] init];
            wsd.configuration = MTL4PipelineDataSetSerializerConfigurationCaptureBinaries;
            g->serializer = [sh->device newPipelineDataSetSerializerWithDescriptor:wsd];
            [wsd release];
        }
        for (uint32_t wi = 0u; wi < nworkers; wi++) {
            MTL4CompilerDescriptor *wcd = [[MTL4CompilerDescriptor alloc] init];
            wcd.label = [NSString stringWithFormat:@"bs.core.compiler.w%u", wi];
            if (g->serializer) wcd.pipelineDataSetSerializer = g->serializer;
            NSError *werr = nil;
            g->w_compilers[wi] = [sh->device newCompilerWithDescriptor:wcd error:&werr];
            [wcd release];
            if (!g->w_compilers[wi]) {
                bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                                 "worker_compiler_create_fail", __func__, wi, 0u,
                                 BS_NIB_FMT_I32, "err_code", (uint32_t)(werr ? werr.code : 0));
            }
        }
    }
    return g;
}

static int sh_flusher_record_key(core_shader_flusher_t *fl, uint64_t key) {
    if (!fl || key == 0ull) return 1;
    bs_lock_lock(&fl->key_lock);
    int inserted = sh_key_set_insert(&fl->archived_pso_keys, key);
    bs_lock_unlock(&fl->key_lock);
    if (!inserted) {
        __atomic_fetch_add(&fl->archive_dedups, 1u, __ATOMIC_RELAXED);
        return 0;
    }
    return 1;
}

/* ============================================================================
 * Dedicated E-Core Background Archive Flusher Thread
 * ============================================================================ */

static int sh_flusher_wake_pred(void *p) {
    core_shader_flusher_t *fl = (core_shader_flusher_t *)p;
    bs_lock_lock(&fl->lock);
    int ready = (fl->stop || fl->flush_requested) ? 1 : 0;
    bs_lock_unlock(&fl->lock);
    return ready;
}

static int sh_flusher_drain_pred(void *p) {
    core_shader_flusher_t *fl = (core_shader_flusher_t *)p;
    bs_lock_lock(&fl->lock);
    int drained = (!fl->pending_old_gen || fl->pending_old_gen->active_uses == 0u) ? 1 : 0;
    bs_lock_unlock(&fl->lock);
    return drained;
}

static void sh_flusher_run_rotation(core_shader_flusher_t *fl) {
    sh_compiler_gen_t *next_gen = sh_compiler_gen_create(fl->sh, fl->nworkers, 1);
    if (!next_gen || !next_gen->serializer) {
        sh_compiler_gen_destroy(next_gen);
        bs_lock_lock(&fl->lock);
        fl->flush_requested = 0;
        __atomic_store_n(&fl->flush_in_flight, 0, __ATOMIC_RELEASE);
        bs_lock_unlock(&fl->lock);
        if (fl->pool_wake_ww) bs_waitword_wake_all(fl->pool_wake_ww);
        return;
    }

    sh_compiler_gen_t *old_gen = NULL;
    bs_lock_lock(&fl->lock);
    if (fl->stop) {
        fl->flush_requested = 0;
        __atomic_store_n(&fl->flush_in_flight, 0, __ATOMIC_RELEASE);
        bs_lock_unlock(&fl->lock);
        sh_compiler_gen_destroy(next_gen);
        if (fl->pool_wake_ww) bs_waitword_wake_all(fl->pool_wake_ww);
        return;
    }
    old_gen             = fl->cur_gen;
    fl->cur_gen         = next_gen;
    old_gen->retired    = 1;
    fl->pending_old_gen = old_gen;
    bs_lock_unlock(&fl->lock);

    (void)bs_waitword_wait(&fl->flush_ww, sh_flusher_drain_pred, fl, BS_FUTEX_INFINITE);

    int ok = (old_gen->serializer != nil)
        ? core_shader_flush_serializer(fl->sh, old_gen->serializer)
        : 0;
    sh_compiler_gen_destroy(old_gen);

    bs_lock_lock(&fl->lock);
    fl->pending_old_gen = NULL;
    fl->flush_requested = 0;
    if (ok) {
        fl->last_flush_ms = core_sync_mono_ms();
        fl->flushed_shards++;
        __atomic_fetch_add(&fl->inc_flushes, 1u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&fl->flush_in_flight, 0, __ATOMIC_RELEASE);
    bs_lock_unlock(&fl->lock);
    if (fl->pool_wake_ww) bs_waitword_wake_all(fl->pool_wake_ww);
}

static void sh_flush_thread_main(void *arg) {
    core_shader_flusher_t *fl = (core_shader_flusher_t *)arg;
    bs_os_thread_set_qos(BS_OS_QOS_UTILITY, 0);
    for (;;) {
        (void)bs_waitword_wait(&fl->flush_ww, sh_flusher_wake_pred, fl, BS_FUTEX_INFINITE);
        bs_lock_lock(&fl->lock);
        if (fl->stop) {
            fl->flush_requested = 0;
            __atomic_store_n(&fl->flush_in_flight, 0, __ATOMIC_RELEASE);
            bs_lock_unlock(&fl->lock);
            return;
        }
        int do_flush = fl->flush_requested;
        bs_lock_unlock(&fl->lock);
        if (!do_flush) continue;
        @autoreleasepool {
            sh_flusher_run_rotation(fl);
        }
    }
}

/* ============================================================================
 * Intra-Lane Public API
 * ============================================================================ */

core_shader_flusher_t *core_shader_flusher_create(bs_core_shader_t *sh,
                                                  uint32_t nworkers,
                                                  int no_inc_flush,
                                                  bs_waitword_t *pool_wake_ww) {
    if (!sh || !sh->device || nworkers == 0u || nworkers > CORE_SH_FLUSH_MAX_WORKERS) return NULL;
    core_shader_flusher_t *fl = (core_shader_flusher_t *)bs_mem_host_calloc(
        NULL, 1u, sizeof(struct core_shader_flush));
    if (!fl) return NULL;
    fl->sh           = sh;
    fl->nworkers     = nworkers;
    fl->want_cache   = core_shader_cache_path(sh) ? 1 : 0;
    fl->no_inc_flush = no_inc_flush ? 1 : 0;
    fl->lock         = (bs_lock_t)BS_LOCK_INIT;
    fl->flush_ww     = (bs_waitword_t)BS_WAITWORD_INIT;
    fl->pool_wake_ww = pool_wake_ww;
    fl->key_lock     = (bs_lock_t)BS_LOCK_INIT;

    fl->cur_gen = sh_compiler_gen_create(sh, nworkers, fl->want_cache);
    if (!fl->cur_gen) {
        bs_mem_host_free(NULL, fl);
        return NULL;
    }
    if (fl->want_cache && !fl->no_inc_flush && fl->cur_gen->serializer != nil) {
        fl->flush_thread = bs_os_thread_spawn(sh_flush_thread_main, fl);
        if (!fl->flush_thread) {
            bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_WARN,
                             "flush_thread_spawn_fail", __func__, 0u, 0u,
                             BS_NIB_FMT_U32, "nworkers", nworkers);
        }
    }
    return fl;
}

id<MTL4Compiler> NS_RETURNS_RETAINED core_shader_flusher_acquire(
    core_shader_flusher_t *fl, uint32_t wid, void **out_gen) {
    if (out_gen) *out_gen = NULL;
    if (!fl) return nil;
    id<MTL4Compiler> comp = nil;
    bs_lock_lock(&fl->lock);
    sh_compiler_gen_t *g = fl->cur_gen;
    if (g && wid < g->nworkers && g->w_compilers[wid] != nil) {
        g->active_uses++;
        comp = [g->w_compilers[wid] retain];
        if (out_gen) *out_gen = g;
    }
    bs_lock_unlock(&fl->lock);
    return comp;
}

void core_shader_flusher_release(core_shader_flusher_t *fl,
                                 void *gen_tok,
                                 int cold_compiled,
                                 uint64_t archive_key) {
    if (!fl || !gen_tok) return;
    sh_compiler_gen_t *g = (sh_compiler_gen_t *)gen_tok;
    if (cold_compiled) {
        __atomic_fetch_add(&g->captured_any, 1u, __ATOMIC_RELEASE);
        if (sh_flusher_record_key(fl, archive_key)) {
            __atomic_fetch_add(&g->captured_cold, 1u, __ATOMIC_RELEASE);
        }
    }

    int wake = 0;
    bs_lock_lock(&fl->lock);
    if (g->active_uses > 0u) g->active_uses--;
    if (g->retired && g->active_uses == 0u) {
        wake = 1;
    } else if (g == fl->cur_gen && !fl->no_inc_flush && fl->flush_thread != NULL &&
               !fl->flush_requested && !fl->stop &&
               __atomic_load_n(&fl->inc_flushes, __ATOMIC_ACQUIRE) < CORE_SH_MAX_SESSION_INC_FLUSH) {
        uint32_t cold_now = __atomic_load_n(&g->captured_cold, __ATOMIC_ACQUIRE);
        if (cold_now >= CORE_SH_IDLE_FLUSH_MIN_COLD) {
            double now = core_sync_mono_ms();
            if (fl->last_flush_ms == 0.0 ||
                (now - fl->last_flush_ms) >= CORE_SH_INC_FLUSH_DEBOUNCE_MS) {
                fl->flush_requested = 1;
                __atomic_store_n(&fl->flush_in_flight, 1, __ATOMIC_RELEASE);
                wake = 1;
            }
        }
    }
    bs_lock_unlock(&fl->lock);
    if (wake) bs_waitword_wake_one(&fl->flush_ww);
}

int core_shader_flusher_is_in_flight(const core_shader_flusher_t *fl) {
    return (fl && __atomic_load_n(&fl->flush_in_flight, __ATOMIC_ACQUIRE)) ? 1 : 0;
}

void core_shader_flusher_shutdown(core_shader_flusher_t *fl, uint32_t main_captured) {
    if (!fl || __atomic_exchange_n(&fl->shutdown_done, 1, __ATOMIC_ACQ_REL) != 0) return;

    bs_lock_lock(&fl->lock);
    fl->stop = 1;
    bs_lock_unlock(&fl->lock);
    bs_waitword_wake_all(&fl->flush_ww);
    if (fl->flush_thread) {
        bs_os_thread_join(fl->flush_thread);
        fl->flush_thread = NULL;
    }

    bs_core_shader_t *sh = fl->sh;
    int had_existing_archive = core_shader_has_archive(sh);
    core_shader_release_archive(sh);
    if (!core_shader_cache_path(sh)) return;

    sh_compiler_gen_t *g = fl->cur_gen;
    if (g && g->serializer != nil) {
        uint32_t pending = __atomic_load_n(&g->captured_cold, __ATOMIC_ACQUIRE);
        if (!had_existing_archive) {
            uint32_t any_cap = __atomic_load_n(&g->captured_any, __ATOMIC_ACQUIRE);
            if (any_cap > pending) pending = any_cap;
        }
        if (pending > 0u && core_shader_flush_serializer(sh, g->serializer)) {
            fl->flushed_shards++;
        }
    }
    if (main_captured > 0u) {
        (void)core_shader_flush_main_serializer(sh);
    }
    core_shader_prune_shards(sh);
}

void core_shader_flusher_destroy(core_shader_flusher_t *fl) {
    if (!fl) return;
    if (!__atomic_load_n(&fl->shutdown_done, __ATOMIC_ACQUIRE)) {
        core_shader_flusher_shutdown(fl, 0u);
    }
    sh_compiler_gen_destroy(fl->cur_gen);
    fl->cur_gen = NULL;
    sh_key_set_destroy(&fl->archived_pso_keys);
    bs_mem_host_free(NULL, fl);
}

void core_shader_flusher_fill_stats(const core_shader_flusher_t *fl,
                                    bs_core_shader_build_stats_t *out) {
    if (!fl || !out) return;
    out->archive_inc_flushes     = __atomic_load_n(&fl->inc_flushes, __ATOMIC_ACQUIRE);
    out->archive_flush_in_flight =
        __atomic_load_n(&fl->flush_in_flight, __ATOMIC_ACQUIRE) ? 1u : 0u;
}
