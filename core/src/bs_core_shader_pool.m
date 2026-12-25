/*
 * Blacksmith/core/src/bs_core_shader_pool.m
 * Core Lane 3 (core_shader), Layer 3.1: plain Objective-C (-std=c23 -fno-objc-arc)
 * dedicated P-core pthread shader & PSO compile worker pool, 1 Small + 3 Large library
 * queues, urgent driver-blocked promotion, gameplay-mode throttling, serializer shard
 * flush, and event-driven library -> PSO dependency chaining.
 *
 * Strictly depends downward on core_shader_{slots,jobs,build,ring} and core_sync
 * (zero bs_core_t, zero C++, zero raw libc heap, zero pthread_mutex/pthread_cond).
 */
#include "bs_core_shader_internal.h"
#include "bs_bellows_futex.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include "bs_bellows_lock.h"
#include <stdio.h>
#include <string.h>

#define CORE_MAX_COMPILE_WORKERS   16u
#define CORE_LARGE_LIB_QUEUES      3u
#define CORE_SH_Q_INIT_CAP         32u

/* ============================================================================
 * Pure-C23 Pointer Deque & Pointer Vector
 * ============================================================================ */

typedef void (*sh_item_free_fn_t)(void *item);

typedef struct sh_ptr_q {
    void **items;
    size_t cap;
    size_t head;
    size_t count;
} sh_ptr_q_t;

typedef struct sh_ptr_vec {
    void **items;
    size_t cap;
    size_t count;
} sh_ptr_vec_t;

static int sh_ptr_q_grow(sh_ptr_q_t *q) {
    size_t ncap = (q->cap > 0u) ? (q->cap * 2u) : CORE_SH_Q_INIT_CAP;
    void **nitems = (void **)bs_mem_host_calloc(NULL, ncap, sizeof(void *));
    if (!nitems) return 0;
    size_t mask = q->cap - 1u;
    for (size_t i = 0u; i < q->count; i++) {
        nitems[i] = q->items[(q->head + i) & mask];
    }
    bs_mem_host_free(NULL, q->items);
    q->items = nitems;
    q->cap   = ncap;
    q->head  = 0u;
    return 1;
}

static int sh_ptr_q_push(sh_ptr_q_t *q, void *item) {
    if (q->count == q->cap && !sh_ptr_q_grow(q)) return 0;
    q->items[(q->head + q->count) & (q->cap - 1u)] = item;
    q->count++;
    return 1;
}

static void *sh_ptr_q_pop(sh_ptr_q_t *q) {
    if (q->count == 0u) return NULL;
    void *item = q->items[q->head];
    q->items[q->head] = NULL;
    q->head = (q->head + 1u) & (q->cap - 1u);
    q->count--;
    return item;
}

static void *sh_ptr_q_at(const sh_ptr_q_t *q, size_t idx) {
    return q->items[(q->head + idx) & (q->cap - 1u)];
}

static void *sh_ptr_q_erase_at(sh_ptr_q_t *q, size_t idx) {
    if (idx >= q->count) return NULL;
    size_t mask = q->cap - 1u;
    void *out = q->items[(q->head + idx) & mask];
    for (size_t i = idx; i + 1u < q->count; i++) {
        q->items[(q->head + i) & mask] = q->items[(q->head + i + 1u) & mask];
    }
    q->count--;
    q->items[(q->head + q->count) & mask] = NULL;
    return out;
}

static void sh_ptr_q_clear(sh_ptr_q_t *q, sh_item_free_fn_t free_fn) {
    while (q->count > 0u) {
        void *it = sh_ptr_q_pop(q);
        if (free_fn) free_fn(it);
    }
}

static void sh_ptr_q_destroy(sh_ptr_q_t *q, sh_item_free_fn_t free_fn) {
    sh_ptr_q_clear(q, free_fn);
    bs_mem_host_free(NULL, q->items);
    *q = (sh_ptr_q_t){ 0 };
}

static int sh_ptr_vec_push(sh_ptr_vec_t *v, void *item) {
    if (v->count == v->cap) {
        size_t ncap = (v->cap > 0u) ? (v->cap * 2u) : CORE_SH_Q_INIT_CAP;
        void **nitems = (void **)bs_mem_host_calloc(NULL, ncap, sizeof(void *));
        if (!nitems) return 0;
        if (v->count > 0u) {
            (void)bs_mem_copy(NULL, nitems, ncap * sizeof(void *),
                              v->items, v->count * sizeof(void *));
        }
        bs_mem_host_free(NULL, v->items);
        v->items = nitems;
        v->cap   = ncap;
    }
    v->items[v->count++] = item;
    return 1;
}

static void sh_ptr_vec_clear(sh_ptr_vec_t *v, sh_item_free_fn_t free_fn) {
    for (size_t i = 0u; i < v->count; i++) {
        if (free_fn) free_fn(v->items[i]);
        v->items[i] = NULL;
    }
    v->count = 0u;
}

static void sh_ptr_vec_destroy(sh_ptr_vec_t *v, sh_item_free_fn_t free_fn) {
    sh_ptr_vec_clear(v, free_fn);
    bs_mem_host_free(NULL, v->items);
    *v = (sh_ptr_vec_t){ 0 };
}

/* ============================================================================
 * Heap-Allocated Compile Job Nodes (Zero Large-Struct Moves / Copies)
 * ============================================================================ */

typedef struct sh_lib_job {
    bs_lib_id lid;
    uint32_t  is_air;
    uint32_t  ver_tag;
    uint32_t  byte_len;
    NSData   *code_copy;
} sh_lib_job_t;

typedef struct sh_pso_job {
    bs_pso_id             pid;
    bs_lib_id             vlib_id;
    bs_lib_id             flib_id;
    bs_core_pso_desc_t    pkt;
    id<MTLLibrary>        vlib;
    id<MTLLibrary>        flib;
    uint8_t               resolved_mask;
    uint8_t               uses_disc_ts;
    uint8_t               xpc_retried;
    bs_core_spec_const_t *vs_spec;
    uint32_t              vs_cnt;
    bs_core_spec_const_t *fs_spec;
    uint32_t              fs_cnt;
} sh_pso_job_t;

typedef struct sh_mesh_pso_job {
    bs_pso_id               pid;
    bs_lib_id               olib_id;
    bs_lib_id               mlib_id;
    bs_lib_id               flib_id;
    bs_core_mesh_pso_desc_t pkt;
    id<MTLLibrary>          olib;
    id<MTLLibrary>          mlib;
    id<MTLLibrary>          flib;
    uint8_t                 resolved_mask;
    uint8_t                 xpc_retried;
    bs_core_spec_const_t   *obj_spec;
    uint32_t                obj_cnt;
    bs_core_spec_const_t   *mesh_spec;
    uint32_t                mesh_cnt;
    bs_core_spec_const_t   *fs_spec;
    uint32_t                fs_cnt;
} sh_mesh_pso_job_t;

typedef struct sh_cpso_job {
    bs_cpso_id                 cid;
    bs_lib_id                  clib_id;
    bs_core_compute_pso_desc_t pkt;
    id<MTLLibrary>             clib;
    uint8_t                    resolved_mask;
    uint8_t                    xpc_retried;
    bs_core_spec_const_t      *cs_spec;
    uint32_t                   cs_cnt;
} sh_cpso_job_t;

static bs_core_spec_const_t *sh_dup_specs(const bs_core_spec_const_t *src, uint32_t cnt) {
    if (!src || cnt == 0u) return NULL;
    bs_core_spec_const_t *dst = (bs_core_spec_const_t *)bs_mem_host_calloc(
        NULL, cnt, sizeof(bs_core_spec_const_t));
    if (!dst) return NULL;
    (void)bs_mem_copy(NULL, dst, (size_t)cnt * sizeof(bs_core_spec_const_t),
                      src, (size_t)cnt * sizeof(bs_core_spec_const_t));
    return dst;
}

static void sh_lib_job_free(void *p) {
    sh_lib_job_t *j = (sh_lib_job_t *)p;
    if (!j) return;
    [j->code_copy release];
    j->code_copy = nil;
    bs_mem_host_free(NULL, j);
}

static void sh_pso_job_free(void *p) {
    sh_pso_job_t *j = (sh_pso_job_t *)p;
    if (!j) return;
    [j->vlib release];
    [j->flib release];
    bs_mem_host_free(NULL, j->vs_spec);
    bs_mem_host_free(NULL, j->fs_spec);
    bs_mem_host_free(NULL, j);
}

static void sh_mesh_pso_job_free(void *p) {
    sh_mesh_pso_job_t *j = (sh_mesh_pso_job_t *)p;
    if (!j) return;
    [j->olib release];
    [j->mlib release];
    [j->flib release];
    bs_mem_host_free(NULL, j->obj_spec);
    bs_mem_host_free(NULL, j->mesh_spec);
    bs_mem_host_free(NULL, j->fs_spec);
    bs_mem_host_free(NULL, j);
}

static void sh_cpso_job_free(void *p) {
    sh_cpso_job_t *j = (sh_cpso_job_t *)p;
    if (!j) return;
    [j->clib release];
    bs_mem_host_free(NULL, j->cs_spec);
    bs_mem_host_free(NULL, j);
}

typedef struct sh_xpc_retry_item {
    int   kind; /* 2=pso, 3=cpso, 4=mpso */
    void *job;
} sh_xpc_retry_item_t;

static void sh_xpc_retry_item_free(void *p) {
    sh_xpc_retry_item_t *ri = (sh_xpc_retry_item_t *)p;
    if (!ri) return;
    if (ri->kind == 2)      sh_pso_job_free(ri->job);
    else if (ri->kind == 3) sh_cpso_job_free(ri->job);
    else if (ri->kind == 4) sh_mesh_pso_job_free(ri->job);
    bs_mem_host_free(NULL, ri);
}

/* ============================================================================
 * Pool Struct & Worker Coordination
 * ============================================================================ */

typedef struct sh_worker_arg {
    core_shader_pool_t *pool;
    uint32_t            wid;
} sh_worker_arg_t;

struct core_shader_pool {
    bs_core_shader_t                 *sh;
    core_shader_ring_t               *compiled_ring;
    uint32_t                          compile_inflight;
    uint64_t                          stat_orphan_pso_failed;
    uint64_t                          stat_orphan_cpso_failed;
    int                               shutdown_done;

    bs_lock_t                         lock;
    bs_waitword_t                     work_ww;
    bs_os_thread_t                   *threads[CORE_MAX_COMPILE_WORKERS];
    sh_worker_arg_t                   wargs[CORE_MAX_COMPILE_WORKERS];
    core_shader_flusher_t            *flusher;
    uint32_t                          main_captured;

    uint32_t                          nworkers;
    uint32_t                          max_active_workers;
    uint32_t                          hw_max_mtl_comp_tasks;
    uint32_t                          max_mtl_comp_tasks;
    uint32_t                          active_compiles;
    uint32_t                          super_cores;
    uint32_t                          active_libs;
    uint32_t                          active_large[CORE_LARGE_LIB_QUEUES];
    uint64_t                          urgent_pso_raw;
    uint64_t                          urgent_cpso_raw;
    uint64_t                          urgent_lib_raw[3];

    double                            last_present_ms;
    uint32_t                          fast_flip_streak;
    uint32_t                          gameplay_mode;
    uint32_t                          stat_urgent_boosts;
    int                               stop;
    int                               no_inc_flush;
    int                               pso_stats;
    int                               pso_timing;

    sh_ptr_q_t                        small_lib_q;
    sh_ptr_q_t                        large_lib_q[CORE_LARGE_LIB_QUEUES];
    sh_ptr_q_t                        pso_q;
    sh_ptr_q_t                        mpso_q;
    sh_ptr_q_t                        cpso_q;
    sh_ptr_q_t                        xpc_retry_q;
    uint32_t                          xpc_retry_active;
    sh_ptr_vec_t                      wait_psos;
    sh_ptr_vec_t                      wait_mpsos;
    sh_ptr_vec_t                      wait_cpsos;
};

static void sh_worker_main(void *arg);
static void  sh_pool_drop_orphans(core_shader_pool_t *pool);

static void sh_inflight_dec(core_shader_pool_t *pool) {
    if (!pool) return;
    __atomic_fetch_sub(&pool->compile_inflight, 1u, __ATOMIC_RELEASE);
    core_shader_ring_notify_progress(pool->compiled_ring);
}

static void sh_push_compiled(core_shader_pool_t *pool, uint32_t kind, uint64_t raw_id, id obj) {
    if (!pool || !pool->compiled_ring || !obj || raw_id == 0ull) return;
    uint32_t gen = (kind == 1u) ? CORE_SH_ID_PSO_GEN(raw_id) : CORE_SH_ID_GEN(raw_id);
    core_shader_ring_push(pool->compiled_ring, &pool->sh->stop_requested,
                          kind, CORE_SH_ID_SLOT(raw_id), gen, obj);
}

static int sh_pool_ring_install_cb(void *ctx, uint32_t kind, uint32_t slot, uint32_t gen, id obj) {
    bs_core_shader_t *sh = (bs_core_shader_t *)ctx;
    if (!sh || !sh->slots || !obj) return 0;
    uint64_t raw = CORE_SH_PACK_ID(slot, gen);
    if (kind == 0u) {
        return core_shader_slots_install_lib(sh->slots, (bs_lib_id){ raw }, (id<MTLLibrary>)obj);
    }
    if (kind == 1u) {
        return core_shader_slots_install_pso(sh->slots, (bs_pso_id){ raw }, (id<MTLRenderPipelineState>)obj);
    }
    if (kind == 2u) {
        return core_shader_slots_install_cpso(sh->slots, (bs_cpso_id){ raw }, (id<MTLComputePipelineState>)obj);
    }
    bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                     "compiled_ring_unknown_kind", __func__, slot, gen,
                     BS_NIB_FMT_U32, "kind", kind);
    return 0;
}

uint32_t core_shader_pool_vt_drain_compiled(bs_core_shader_t *sh) {
    if (!sh || !sh->pool || !sh->pool->compiled_ring) return 0u;
    return core_shader_ring_drain(sh->pool->compiled_ring, sh_pool_ring_install_cb,
                                  sh, sh->pool->pso_timing ? 1 : 0);
}

void core_shader_pool_vt_flush_compiles(bs_core_shader_t *sh) {
    if (!sh || !sh->pool || !sh->pool->compiled_ring) return;
    core_shader_pool_t *pool = sh->pool;
    core_shader_ring_t *ring = pool->compiled_ring;
    double stop_t0_ms = 0.0;
    while (__atomic_load_n(&pool->compile_inflight, __ATOMIC_ACQUIRE) > 0u) {
        uint64_t seq = core_shader_ring_progress_seq(ring);
        (void)core_shader_pool_vt_drain_compiled(sh);
        sh_pool_drop_orphans(pool);
        if (__atomic_load_n(&pool->compile_inflight, __ATOMIC_ACQUIRE) == 0u) break;
        uint32_t slice_ms = 50u;
        if (__atomic_load_n(&sh->stop_requested, __ATOMIC_ACQUIRE)) {
            double now = core_sync_mono_ms();
            if (stop_t0_ms == 0.0) stop_t0_ms = now;
            double elapsed = now - stop_t0_ms;
            if (elapsed >= 5000.0) break;
            double rem = 5000.0 - elapsed;
            if (rem < (double)slice_ms) slice_ms = (rem >= 1.0) ? (uint32_t)rem : 1u;
        }
        (void)core_shader_ring_wait_progress(ring, seq, NULL, slice_ms);
    }
    (void)core_shader_pool_vt_drain_compiled(sh);
}

void core_shader_pool_vt_fail_pso(bs_core_shader_t *sh, bs_pso_id pid) {
    if (!sh || !sh->slots || !BS_PSO_ID_IS_VALID(pid)) return;
    core_shader_slots_mark_pso_failed(sh->slots, pid);
    if (sh->pool && sh->pool->compiled_ring) {
        core_shader_ring_notify_progress(sh->pool->compiled_ring);
    }
}

void core_shader_pool_vt_fail_cpso(bs_core_shader_t *sh, bs_cpso_id cid) {
    if (!sh || !sh->slots || !BS_CPSO_ID_IS_VALID(cid)) return;
    core_shader_slots_mark_cpso_failed(sh->slots, cid);
    if (sh->pool && sh->pool->compiled_ring) {
        core_shader_ring_notify_progress(sh->pool->compiled_ring);
    }
}

void core_shader_pool_vt_request_stop(bs_core_shader_t *sh) {
    if (!sh) return;
    __atomic_store_n(&sh->stop_requested, 1, __ATOMIC_SEQ_CST);
    core_shader_jobs_stop(sh);
    if (sh->pool && sh->pool->compiled_ring) {
        core_shader_ring_wake_stop(sh->pool->compiled_ring);
    }
}

void core_shader_pool_add_fail_stats(const core_shader_pool_t *pool,
                                     bs_core_shader_build_stats_t *out) {
    if (!pool || !out) return;
    out->pso_compile_failed  += __atomic_load_n(&pool->stat_orphan_pso_failed, __ATOMIC_ACQUIRE);
    out->cpso_compile_failed += __atomic_load_n(&pool->stat_orphan_cpso_failed, __ATOMIC_ACQUIRE);
    out->pool_workers         = __atomic_load_n(&pool->max_active_workers, __ATOMIC_ACQUIRE);
    out->gameplay_mode_active = __atomic_load_n(&pool->gameplay_mode, __ATOMIC_ACQUIRE) ? 1u : 0u;
    core_shader_flusher_fill_stats(pool->flusher, out);
}

/* ============================================================================
 * Dependency Binding & Library -> PSO Chaining
 * ============================================================================ */

typedef struct sh_lib_delivery {
    bs_lib_id      lid;
    id<MTLLibrary> lib;
    uint8_t        uses_ts;
} sh_lib_delivery_t;

typedef struct sh_lib_req_set {
    uint64_t        lib_ids[3];
    id<MTLLibrary> *lib_ptrs[3];
    uint32_t        count;
    uint8_t         ts_mask;
    uint8_t        *resolved_mask;
    uint8_t        *uses_ts;
} sh_lib_req_set_t;

static void sh_pso_job_reqs(sh_pso_job_t *j, sh_lib_req_set_t *r) {
    (void)bs_mem_zero(NULL, r, sizeof(*r));
    r->lib_ids[0]    = j->vlib_id.raw;
    r->lib_ids[1]    = j->flib_id.raw;
    r->lib_ptrs[0]   = &j->vlib;
    r->lib_ptrs[1]   = &j->flib;
    r->count         = 2u;
    r->ts_mask       = 0x3u;
    r->resolved_mask = &j->resolved_mask;
    r->uses_ts       = &j->uses_disc_ts;
}

static void sh_mesh_job_reqs(sh_mesh_pso_job_t *j, sh_lib_req_set_t *r) {
    (void)bs_mem_zero(NULL, r, sizeof(*r));
    r->lib_ids[0]    = j->olib_id.raw;
    r->lib_ids[1]    = j->mlib_id.raw;
    r->lib_ids[2]    = j->flib_id.raw;
    r->lib_ptrs[0]   = &j->olib;
    r->lib_ptrs[1]   = &j->mlib;
    r->lib_ptrs[2]   = &j->flib;
    r->count         = 3u;
    r->ts_mask       = 0x0u;
    r->resolved_mask = &j->resolved_mask;
    r->uses_ts       = NULL;
}

static void sh_cpso_job_reqs(sh_cpso_job_t *j, sh_lib_req_set_t *r) {
    (void)bs_mem_zero(NULL, r, sizeof(*r));
    r->lib_ids[0]    = j->clib_id.raw;
    r->lib_ptrs[0]   = &j->clib;
    r->count         = 1u;
    r->resolved_mask = &j->resolved_mask;
}

static int sh_try_bind_libs(core_shader_slots_t *st, const sh_lib_req_set_t *req,
                            const sh_lib_delivery_t *deliv) {
    uint8_t req_mask = 0u;
    for (uint32_t i = 0u; i < req->count; i++) {
        uint64_t lid_raw = req->lib_ids[i];
        if (lid_raw == 0ull) continue;
        uint8_t bit = (uint8_t)(1u << i);
        req_mask |= bit;
        if ((*req->resolved_mask & bit) != 0u) continue;
        if (deliv && deliv->lid.raw != 0ull && lid_raw == deliv->lid.raw) {
            id<MTLLibrary> old = *(req->lib_ptrs[i]);
            *(req->lib_ptrs[i]) = deliv->lib ? [deliv->lib retain] : nil;
            [old release];
            *req->resolved_mask |= bit;
            if (req->uses_ts && (req->ts_mask & bit)) *req->uses_ts |= deliv->uses_ts;
            continue;
        }
        uint8_t ts = 1u;
        id<MTLLibrary> snap = core_shader_slots_snapshot_lib(st, (bs_lib_id){ lid_raw }, &ts);
        if (snap) {
            id<MTLLibrary> old = *(req->lib_ptrs[i]);
            *(req->lib_ptrs[i]) = snap;
            [old release];
            *req->resolved_mask |= bit;
            if (req->uses_ts && (req->ts_mask & bit)) *req->uses_ts |= ts;
        }
    }
    return ((*req->resolved_mask & req_mask) == req_mask) ? 1 : 0;
}

static int sh_any_unresolved_lib_dead(const core_shader_slots_t *st,
                                      const sh_lib_req_set_t *req, int idle_libs) {
    for (uint32_t i = 0u; i < req->count; i++) {
        uint64_t lid_raw = req->lib_ids[i];
        if (lid_raw == 0ull || (*req->resolved_mask & (1u << i)) != 0u) continue;
        uint8_t state = core_shader_slots_lib_state(st, (bs_lib_id){ lid_raw });
        if (idle_libs ? (state != CORE_SH_LIB_SUBMITTED)
                      : (state == CORE_SH_LIB_FAILED || state == CORE_SH_LIB_DEAD ||
                         state == CORE_SH_LIB_FREE)) {
            return 1;
        }
    }
    return 0;
}

static void sh_sweep_waiters_locked(core_shader_slots_t *st, sh_ptr_vec_t *waiters,
                                    sh_ptr_q_t *ready_q, uint32_t job_kind,
                                    const sh_lib_delivery_t *deliv) {
    size_t w = 0u;
    for (size_t i = 0u; i < waiters->count; i++) {
        void *it = waiters->items[i];
        sh_lib_req_set_t req;
        if (job_kind == 2u)      sh_pso_job_reqs((sh_pso_job_t *)it, &req);
        else if (job_kind == 4u) sh_mesh_job_reqs((sh_mesh_pso_job_t *)it, &req);
        else                     sh_cpso_job_reqs((sh_cpso_job_t *)it, &req);

        if (sh_try_bind_libs(st, &req, deliv)) {
            if (!sh_ptr_q_push(ready_q, it)) {
                waiters->items[w++] = it;
            }
        } else {
            waiters->items[w++] = it;
        }
    }
    waiters->count = w;
}

static void sh_deliver_lib_and_wake_locked(core_shader_pool_t *pool, const sh_lib_delivery_t *deliv) {
    core_shader_slots_t *st = pool->sh->slots;
    sh_sweep_waiters_locked(st, &pool->wait_psos,  &pool->pso_q,  2u, deliv);
    sh_sweep_waiters_locked(st, &pool->wait_mpsos, &pool->mpso_q, 4u, deliv);
    sh_sweep_waiters_locked(st, &pool->wait_cpsos, &pool->cpso_q, 3u, deliv);
}

/* ============================================================================
 * Queue Predicates, Tier Classification & Idle Shard Flush
 * ============================================================================ */

static int sh_libs_empty_locked(const core_shader_pool_t *pool) {
    if (pool->small_lib_q.count > 0u) return 0;
    for (uint32_t q = 0u; q < CORE_LARGE_LIB_QUEUES; q++) {
        if (pool->large_lib_q[q].count > 0u) return 0;
    }
    return 1;
}

static uint32_t sh_active_large_total_locked(const core_shader_pool_t *pool) {
    uint32_t tot = 0u;
    for (uint32_t q = 0u; q < CORE_LARGE_LIB_QUEUES; q++) tot += pool->active_large[q];
    return tot;
}

static int sh_has_urgent_locked(const core_shader_pool_t *pool) {
    return ((pool->urgent_cpso_raw != 0ull && pool->cpso_q.count > 0u) ||
            (pool->urgent_pso_raw  != 0ull && (pool->pso_q.count > 0u || pool->mpso_q.count > 0u)) ||
            (pool->urgent_lib_raw[0] != 0ull || pool->urgent_lib_raw[1] != 0ull ||
             pool->urgent_lib_raw[2] != 0ull)) ? 1 : 0;
}

static int sh_q_has_wait_cpso_lib_locked(const sh_ptr_q_t *dq, const sh_ptr_vec_t *wait_cpsos) {
    for (size_t i = 0u; i < dq->count; i++) {
        const sh_lib_job_t *lj = (const sh_lib_job_t *)sh_ptr_q_at(dq, i);
        for (size_t j = 0u; j < wait_cpsos->count; j++) {
            const sh_cpso_job_t *cj = (const sh_cpso_job_t *)wait_cpsos->items[j];
            if (cj->clib_id.raw == lj->lid.raw) return 1;
        }
    }
    return 0;
}

static int sh_has_wait_cpso_lib_locked(const core_shader_pool_t *pool) {
    if (pool->wait_cpsos.count == 0u) return 0;
    if (sh_q_has_wait_cpso_lib_locked(&pool->small_lib_q, &pool->wait_cpsos)) return 1;
    for (uint32_t q = 0u; q < CORE_LARGE_LIB_QUEUES; q++) {
        if (sh_q_has_wait_cpso_lib_locked(&pool->large_lib_q[q], &pool->wait_cpsos)) return 1;
    }
    return 0;
}

static int sh_compile_slots_full_locked(const core_shader_pool_t *pool) {
    if (pool->xpc_retry_active != 0u || pool->xpc_retry_q.count > 0u) return 1;
    if (!core_shader_flusher_is_in_flight(pool->flusher)) return 0;
    uint32_t cap = (pool->max_mtl_comp_tasks > 1u) ? (pool->max_mtl_comp_tasks - 1u) : 1u;
    return (pool->active_compiles >= cap) ? 1 : 0;
}

static int sh_can_run_work_locked(const core_shader_pool_t *pool) {
    if (pool->xpc_retry_q.count > 0u && pool->xpc_retry_active == 0u && pool->active_compiles == 0u) {
        return 1;
    }
    if (!sh_compile_slots_full_locked(pool) &&
        (pool->pso_q.count > 0u || pool->mpso_q.count > 0u || pool->cpso_q.count > 0u)) {
        return 1;
    }
    if (pool->small_lib_q.count > 0u) return 1;
    int has_large = 0;
    for (uint32_t q = 0u; q < CORE_LARGE_LIB_QUEUES; q++) {
        if (pool->large_lib_q[q].count > 0u) { has_large = 1; break; }
    }
    if (!has_large) return 0;
    if (sh_has_urgent_locked(pool) || sh_has_wait_cpso_lib_locked(pool)) return 1;
    if (__atomic_load_n(&pool->gameplay_mode, __ATOMIC_ACQUIRE) &&
        sh_active_large_total_locked(pool) >= 2u) {
        return 0;
    }
    return 1;
}

static int sh_lib_queue_tier(const sh_lib_job_t *j) {
    if (j->is_air || j->byte_len < 65536u) return -1;
    if (j->byte_len < 196608u) return 0;
    if (j->byte_len < 524288u) return 1;
    return 2;
}

void core_shader_pool_vt_note_present(bs_core_shader_t *sh) {
    if (!sh || !sh->pool) return;
    core_shader_pool_t *pool = sh->pool;
    double now = core_sync_mono_ms();
    bs_lock_lock(&pool->lock);
    if (pool->last_present_ms > 0.0 && (now - pool->last_present_ms) <= 60.0) {
        if (pool->fast_flip_streak < 16u) pool->fast_flip_streak++;
    } else {
        pool->fast_flip_streak = 0u;
    }
    pool->last_present_ms = now;
    uint32_t streak = pool->fast_flip_streak;
    bs_lock_unlock(&pool->lock);
    uint32_t infl = __atomic_load_n(&pool->compile_inflight, __ATOMIC_RELAXED);
    uint32_t want_gp = (streak >= 8u && infl <= 16u) ? 1u : 0u;
    uint32_t prev_gp = __atomic_exchange_n(&pool->gameplay_mode, want_gp, __ATOMIC_RELEASE);
    if (prev_gp && !want_gp) bs_waitword_wake_all(&pool->work_ww);
}

static id<MTL4Compiler> NS_RETURNS_RETAINED sh_acquire_compiler(core_shader_pool_t *pool,
                                                                uint32_t wid,
                                                                void **out_gen) {
    id<MTL4Compiler> comp = core_shader_flusher_acquire(pool->flusher, wid, out_gen);
    if (!comp) {
        id<MTL4Compiler> main_c = core_shader_compiler(pool->sh);
        comp = main_c ? [main_c retain] : nil;
    }
    return comp;
}

static void sh_finish_compile_slot(core_shader_pool_t *pool, void *gen_tok,
                                   int cold, uint64_t akey, int is_xpc_retry) {
    if (gen_tok) {
        core_shader_flusher_release(pool->flusher, gen_tok, cold, akey);
    } else if (cold) {
        __atomic_fetch_add(&pool->main_captured, 1u, __ATOMIC_RELAXED);
    }
    int wake = 0;
    bs_lock_lock(&pool->lock);
    if (is_xpc_retry) pool->xpc_retry_active = 0u;
    if (pool->active_compiles > 0u) pool->active_compiles--;
    if (pool->xpc_retry_q.count > 0u && pool->xpc_retry_active == 0u && pool->active_compiles == 0u) {
        wake = 1;
    } else if (!sh_compile_slots_full_locked(pool) &&
               (pool->pso_q.count > 0u || pool->mpso_q.count > 0u || pool->cpso_q.count > 0u)) {
        wake = is_xpc_retry ? 2 : 1;
    }
    bs_lock_unlock(&pool->lock);
    if (wake == 2)      bs_waitword_wake_all(&pool->work_ww);
    else if (wake == 1) bs_waitword_wake_one(&pool->work_ww);
}

static int sh_requeue_xpc_retry(core_shader_pool_t *pool, int kind, void *job,
                                uint32_t slot, uint32_t gen, void *gen_tok, uint64_t akey) {
    sh_xpc_retry_item_t *ri = (sh_xpc_retry_item_t *)bs_mem_host_calloc(
        NULL, 1u, sizeof(sh_xpc_retry_item_t));
    if (!ri) return 0;
    ri->kind = kind;
    ri->job  = job;
    int pushed = 0;
    int wake_retry = 0;
    bs_lock_lock(&pool->lock);
    if (!pool->stop) {
        pushed = sh_ptr_q_push(&pool->xpc_retry_q, ri);
        if (pushed) {
            if (pool->active_compiles > 0u) pool->active_compiles--;
            if (pool->xpc_retry_active == 0u && pool->active_compiles == 0u) wake_retry = 1;
        }
    }
    bs_lock_unlock(&pool->lock);
    if (!pushed) {
        bs_mem_host_free(NULL, ri);
        return 0;
    }
    if (gen_tok) core_shader_flusher_release(pool->flusher, gen_tok, 0, akey);
    static const char *const kTag[3] = {
        "pso_xpc_retry", "cpso_xpc_retry", "mesh_pso_xpc_retry"
    };
    uint32_t ti = (kind == 2) ? 0u : ((kind == 3) ? 1u : 2u);
    bs_nibbler_fault(pool->sh->nibbler, "core.shader", BS_NIB_LEVEL_WARN,
                     kTag[ti], __func__, slot, gen,
                     BS_NIB_FMT_I32, "err_code", (uint32_t)MTLLibraryErrorInternal);
    if (wake_retry) bs_waitword_wake_one(&pool->work_ww);
    return 1;
}

/* ============================================================================
 * Urgent Promotion, Wait-on-PSO/CPSO & Orphan Drop
 * ============================================================================ */

static int sh_clear_gameplay_if_burst_locked(core_shader_pool_t *pool) {
    if (__atomic_load_n(&pool->compile_inflight, __ATOMIC_RELAXED) > 16u &&
        __atomic_exchange_n(&pool->gameplay_mode, 0u, __ATOMIC_RELEASE) != 0u) {
        return 1;
    }
    return 0;
}

static void sh_boost_render_pso(core_shader_pool_t *pool, bs_pso_id pid) {
    if (!pool || !BS_PSO_ID_IS_VALID(pid)) return;
    bs_lock_lock(&pool->lock);
    pool->stat_urgent_boosts++;
    __atomic_store_n(&pool->gameplay_mode, 0u, __ATOMIC_RELEASE);
    pool->urgent_pso_raw = pid.raw;
    for (size_t i = 0u; i < pool->wait_psos.count; i++) {
        const sh_pso_job_t *j = (const sh_pso_job_t *)pool->wait_psos.items[i];
        if (j->pid.raw == pid.raw) {
            pool->urgent_lib_raw[0] = j->vlib_id.raw;
            pool->urgent_lib_raw[1] = j->flib_id.raw;
            pool->urgent_lib_raw[2] = 0ull;
            break;
        }
    }
    for (size_t i = 0u; i < pool->wait_mpsos.count; i++) {
        const sh_mesh_pso_job_t *j = (const sh_mesh_pso_job_t *)pool->wait_mpsos.items[i];
        if (j->pid.raw == pid.raw) {
            pool->urgent_lib_raw[0] = j->olib_id.raw;
            pool->urgent_lib_raw[1] = j->mlib_id.raw;
            pool->urgent_lib_raw[2] = j->flib_id.raw;
            break;
        }
    }
    bs_lock_unlock(&pool->lock);
    bs_waitword_wake_all(&pool->work_ww);
    if (pool->pso_timing) {
        bs_nibbler_fault(pool->sh->nibbler, "core.shader", BS_NIB_LEVEL_INFO,
                         "pso_boost", __func__, CORE_SH_ID_SLOT(pid.raw), 0u,
                         BS_NIB_FMT_U32, "at_ms", (uint32_t)core_sync_mono_ms());
    }
}

static void sh_boost_compute_pso(core_shader_pool_t *pool, bs_cpso_id cid) {
    if (!pool || !BS_CPSO_ID_IS_VALID(cid)) return;
    bs_lock_lock(&pool->lock);
    pool->stat_urgent_boosts++;
    __atomic_store_n(&pool->gameplay_mode, 0u, __ATOMIC_RELEASE);
    pool->urgent_cpso_raw = cid.raw;
    for (size_t i = 0u; i < pool->wait_cpsos.count; i++) {
        const sh_cpso_job_t *j = (const sh_cpso_job_t *)pool->wait_cpsos.items[i];
        if (j->cid.raw == cid.raw) {
            pool->urgent_lib_raw[0] = j->clib_id.raw;
            pool->urgent_lib_raw[1] = 0ull;
            pool->urgent_lib_raw[2] = 0ull;
            break;
        }
    }
    bs_lock_unlock(&pool->lock);
    bs_waitword_wake_all(&pool->work_ww);
    if (pool->pso_timing) {
        bs_nibbler_fault(pool->sh->nibbler, "core.shader", BS_NIB_LEVEL_INFO,
                         "cpso_boost", __func__, CORE_SH_ID_SLOT(cid.raw), 1u,
                         BS_NIB_FMT_U32, "at_ms", (uint32_t)core_sync_mono_ms());
    }
}

static int sh_wait_pair_step(bs_core_shader_t *sh, uint64_t *io_raw, uint32_t *io_slot,
                             uint32_t *io_gen, uint64_t *io_alt,
                             int (*is_ready_fn)(const bs_core_shader_t *, uint64_t),
                             int (*is_failed_fn)(const bs_core_shader_t *, uint64_t)) {
    if ((*io_raw != 0ull && is_ready_fn(sh, *io_raw)) || (*io_alt != 0ull && is_ready_fn(sh, *io_alt))) return 1;
    if (*io_alt != 0ull && is_failed_fn(sh, *io_alt)) {
        *io_alt = 0ull;
        if (*io_raw != 0ull && !is_failed_fn(sh, *io_raw)) sh_boost_render_pso(sh->pool, (bs_pso_id){ *io_raw });
    }
    if (*io_raw != 0ull && is_failed_fn(sh, *io_raw)) {
        if (*io_alt == 0ull) return 1;
        *io_raw = *io_alt; *io_alt = 0ull;
        *io_slot = CORE_SH_ID_SLOT(*io_raw); *io_gen = CORE_SH_ID_PSO_GEN(*io_raw);
    }
    return (*io_raw == 0ull && *io_alt == 0ull) ? 1 : 0;
}

static void sh_wait_compiled_handles(bs_core_shader_t *sh, const char *label, uint64_t raw_id,
                                     uint32_t diag_gen, uint64_t alt_raw,
                                     int (*is_ready_fn)(const bs_core_shader_t *, uint64_t),
                                     int (*is_failed_fn)(const bs_core_shader_t *, uint64_t)) {
    if (!sh || !sh->pool || !sh->pool->compiled_ring) return;
    uint32_t slot = CORE_SH_ID_SLOT(raw_id), gen = diag_gen;
    if (sh_wait_pair_step(sh, &raw_id, &slot, &gen, &alt_raw, is_ready_fn, is_failed_fn)) return;
    core_shader_pool_t *pool = sh->pool;
    core_shader_ring_t *ring = pool->compiled_ring;
    double t0_ms = core_sync_mono_ms(), idle_t0_ms = 0.0;
    uint32_t log_stage = 0u;
    while (!__atomic_load_n(&sh->stop_requested, __ATOMIC_ACQUIRE) &&
           !sh_wait_pair_step(sh, &raw_id, &slot, &gen, &alt_raw, is_ready_fn, is_failed_fn)) {
        uint64_t seq = core_shader_ring_progress_seq(ring);
        if (core_shader_pool_vt_drain_compiled(sh) == 0u) {
            sh_pool_drop_orphans(pool);
            if (sh_wait_pair_step(sh, &raw_id, &slot, &gen, &alt_raw, is_ready_fn, is_failed_fn)) break;
            uint32_t inf = __atomic_load_n(&pool->compile_inflight, __ATOMIC_ACQUIRE);
            double now_ms = core_sync_mono_ms();
            if (inf == 0u) {
                if (idle_t0_ms == 0.0) idle_t0_ms = now_ms;
                if ((now_ms - idle_t0_ms) >= 2000.0) {
                    bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_WARN,
                                     "compile_wait_timeout_idle", label, slot, gen,
                                     BS_NIB_FMT_U32, "inflight", 0u);
                    break;
                }
            } else {
                idle_t0_ms = 0.0;
                double elapsed = now_ms - t0_ms;
                if ((log_stage == 0u && elapsed >= 5000.0) ||
                    (log_stage == 1u && elapsed >= 15000.0) ||
                    (log_stage == 2u && elapsed >= 30000.0)) {
                    log_stage++;
                    bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_WARN,
                                     "compile_wait_still_busy", label, slot, gen,
                                     BS_NIB_FMT_U32, "inflight", inf);
                }
                if (elapsed >= 60000.0) {
                    bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_WARN,
                                     "compile_wait_timeout", label, slot, gen,
                                     BS_NIB_FMT_U32, "inflight", inf);
                    break;
                }
            }
            (void)core_shader_ring_wait_progress(ring, seq, &sh->stop_requested, (inf == 0u) ? 50u : 250u);
        }
    }
    if (sh->nibbler && bs_nibbler_get_mode(sh->nibbler) == BS_NIBBLER_CAPTURE) {
        double dt_ms = core_sync_mono_ms() - t0_ms;
        if (dt_ms > 0.0) {
            bs_nibbler_emit_station(sh->nibbler, "core.contract", "pso_compile_wait", 2000u,
                                    (uint64_t)(dt_ms * 1000.0), slot, gen, label);
        }
    }
}

static int sh_wait_pso_ready(const bs_core_shader_t *sh, uint64_t r)   { return core_shader_slots_vt_is_pso_ready(sh, (bs_pso_id){ r }); }
static int sh_wait_pso_failed(const bs_core_shader_t *sh, uint64_t r)  { return core_shader_slots_is_pso_failed(sh->slots, (bs_pso_id){ r }); }
static int sh_wait_cpso_ready(const bs_core_shader_t *sh, uint64_t r)  { return core_shader_slots_vt_is_cpso_ready(sh, (bs_cpso_id){ r }); }
static int sh_wait_cpso_failed(const bs_core_shader_t *sh, uint64_t r) { return core_shader_slots_is_cpso_failed(sh->slots, (bs_cpso_id){ r }); }

id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_wait_pso(bs_core_shader_t *sh, bs_pso_id pid) {
    if (!sh || !sh->slots || !BS_PSO_ID_IS_VALID(pid) || core_shader_slots_is_pso_failed(sh->slots, pid)) {
        return nil;
    }
    sh_boost_render_pso(sh->pool, pid);
    sh_wait_compiled_handles(sh, __func__, pid.raw, CORE_SH_ID_PSO_GEN(pid.raw), 0ull,
                             sh_wait_pso_ready, sh_wait_pso_failed);
    return core_shader_copy_pso(sh, pid);
}

id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_wait_pso_or_standin(
    bs_core_shader_t *sh, bs_pso_id pid, bs_pso_id sid,
    core_shader_pso_info_t *out_info, bs_core_pso_manifest_t *opt_manifest, int *out_used_standin) {
    if (out_used_standin) *out_used_standin = 0;
    if (!sh || !sh->slots) return nil;
    int p_ok = (BS_PSO_ID_IS_VALID(pid) && !core_shader_slots_is_pso_failed(sh->slots, pid)) ? 1 : 0;
    int s_ok = (BS_PSO_ID_IS_VALID(sid) && !core_shader_slots_is_pso_failed(sh->slots, sid)) ? 1 : 0;
    if (!p_ok && !s_ok) return nil;
    sh_boost_render_pso(sh->pool, s_ok ? sid : pid);
    uint64_t primary = p_ok ? pid.raw : sid.raw;
    uint64_t alt     = (p_ok && s_ok) ? sid.raw : 0ull;
    sh_wait_compiled_handles(sh, __func__, primary, CORE_SH_ID_PSO_GEN(primary), alt,
                             sh_wait_pso_ready, sh_wait_pso_failed);
    id<MTLRenderPipelineState> pso = p_ok ? core_shader_copy_pso_info(sh, pid, out_info, opt_manifest) : nil;
    if (pso || !s_ok) return pso;
    pso = core_shader_copy_pso_info(sh, sid, out_info, opt_manifest);
    if (pso && out_used_standin) *out_used_standin = 1;
    return pso;
}

id<MTLComputePipelineState> NS_RETURNS_RETAINED core_shader_wait_cpso(bs_core_shader_t *sh, bs_cpso_id cid) {
    if (!sh || !sh->slots || !BS_CPSO_ID_IS_VALID(cid) || core_shader_slots_is_cpso_failed(sh->slots, cid)) {
        return nil;
    }
    sh_boost_compute_pso(sh->pool, cid);
    sh_wait_compiled_handles(sh, __func__, cid.raw, CORE_SH_ID_GEN(cid.raw), 0ull,
                             sh_wait_cpso_ready, sh_wait_cpso_failed);
    return core_shader_copy_cpso(sh, cid);
}

typedef struct sh_orphan_drop {
    uint32_t kind;
    uint64_t raw_id;
} sh_orphan_drop_t;

static void sh_drop_orphan_vec_locked(core_shader_slots_t *st, sh_ptr_vec_t *waiters,
                                      uint32_t job_kind, int idle_libs, sh_orphan_drop_t *drops,
                                      uint32_t *drop_cnt, uint32_t drop_cap,
                                      sh_ptr_vec_t *to_free) {
    size_t w = 0u;
    for (size_t i = 0u; i < waiters->count; i++) {
        void *it = waiters->items[i];
        sh_lib_req_set_t req;
        uint64_t raw_id = 0ull;
        uint32_t ring_kind = 1u;
        if (job_kind == 2u) {
            sh_pso_job_t *j = (sh_pso_job_t *)it;
            sh_pso_job_reqs(j, &req);
            raw_id = j->pid.raw;
        } else if (job_kind == 4u) {
            sh_mesh_pso_job_t *j = (sh_mesh_pso_job_t *)it;
            sh_mesh_job_reqs(j, &req);
            raw_id = j->pid.raw;
        } else {
            sh_cpso_job_t *j = (sh_cpso_job_t *)it;
            sh_cpso_job_reqs(j, &req);
            raw_id = j->cid.raw;
            ring_kind = 2u;
        }
        if (sh_any_unresolved_lib_dead(st, &req, idle_libs) && *drop_cnt < drop_cap) {
            drops[(*drop_cnt)++] = (sh_orphan_drop_t){ ring_kind, raw_id };
            (void)sh_ptr_vec_push(to_free, it);
        } else {
            waiters->items[w++] = it;
        }
    }
    waiters->count = w;
}

static void sh_pool_drop_orphans(core_shader_pool_t *pool) {
    bs_core_shader_t *sh = pool->sh;
    sh_orphan_drop_t drops[128];
    uint32_t drop_cnt = 0u;
    sh_ptr_vec_t free_pso = { NULL, 0u, 0u };
    sh_ptr_vec_t free_mpso = { NULL, 0u, 0u };
    sh_ptr_vec_t free_cpso = { NULL, 0u, 0u };
    int woke_ready = 0;

    bs_lock_lock(&pool->lock);
    int idle_libs = (sh_libs_empty_locked(pool) && pool->active_libs == 0u) ? 1 : 0;
    if (pool->wait_psos.count > 0u || pool->wait_mpsos.count > 0u || pool->wait_cpsos.count > 0u) {
        size_t prev_ready = pool->pso_q.count + pool->mpso_q.count + pool->cpso_q.count;
        sh_deliver_lib_and_wake_locked(pool, NULL);
        woke_ready = (pool->pso_q.count + pool->mpso_q.count + pool->cpso_q.count > prev_ready) ? 1 : 0;
        sh_drop_orphan_vec_locked(sh->slots, &pool->wait_psos,  2u, idle_libs, drops, &drop_cnt, 128u, &free_pso);
        sh_drop_orphan_vec_locked(sh->slots, &pool->wait_mpsos, 4u, idle_libs, drops, &drop_cnt, 128u, &free_mpso);
        sh_drop_orphan_vec_locked(sh->slots, &pool->wait_cpsos, 3u, idle_libs, drops, &drop_cnt, 128u, &free_cpso);
    }
    bs_lock_unlock(&pool->lock);

    sh_ptr_vec_destroy(&free_pso,  sh_pso_job_free);
    sh_ptr_vec_destroy(&free_mpso, sh_mesh_pso_job_free);
    sh_ptr_vec_destroy(&free_cpso, sh_cpso_job_free);

    if (woke_ready) bs_waitword_wake_all(&pool->work_ww);
    for (uint32_t i = 0u; i < drop_cnt; i++) {
        if (drops[i].kind == 1u) {
            __atomic_fetch_add(&pool->stat_orphan_pso_failed, 1ull, __ATOMIC_RELEASE);
            core_shader_pool_vt_fail_pso(sh, (bs_pso_id){ drops[i].raw_id });
        } else {
            __atomic_fetch_add(&pool->stat_orphan_cpso_failed, 1ull, __ATOMIC_RELEASE);
            core_shader_pool_vt_fail_cpso(sh, (bs_cpso_id){ drops[i].raw_id });
        }
        sh_inflight_dec(pool);
    }
}

/* ============================================================================
 * Worker Pop & Execution
 * ============================================================================ */

typedef struct sh_popped_work {
    int                kind; /* 1=lib, 2=pso, 3=cpso, 4=mpso */
    int                lib_tier;
    int                is_urgent;
    int                gp_bg_large;
    sh_lib_job_t      *lj;
    sh_pso_job_t      *pj;
    sh_mesh_pso_job_t *mj;
    sh_cpso_job_t     *cj;
} sh_popped_work_t;

static sh_lib_job_t *sh_scan_urgent_lib_q_locked(sh_ptr_q_t *dq, uint64_t u[3]) {
    for (size_t i = 0u; i < dq->count; i++) {
        const sh_lib_job_t *lj = (const sh_lib_job_t *)sh_ptr_q_at(dq, i);
        if ((u[0] && lj->lid.raw == u[0]) ||
            (u[1] && lj->lid.raw == u[1]) ||
            (u[2] && lj->lid.raw == u[2])) {
            sh_lib_job_t *out = (sh_lib_job_t *)sh_ptr_q_erase_at(dq, i);
            for (int k = 0; k < 3; k++) {
                if (u[k] == out->lid.raw) u[k] = 0ull;
            }
            return out;
        }
    }
    return NULL;
}

static sh_lib_job_t *sh_pop_urgent_lib_locked(core_shader_pool_t *pool, int *out_tier) {
    if (!pool->urgent_lib_raw[0] && !pool->urgent_lib_raw[1] && !pool->urgent_lib_raw[2]) return NULL;
    sh_lib_job_t *j = sh_scan_urgent_lib_q_locked(&pool->small_lib_q, pool->urgent_lib_raw);
    if (j) { *out_tier = -1; return j; }
    for (uint32_t q = 0u; q < CORE_LARGE_LIB_QUEUES; q++) {
        j = sh_scan_urgent_lib_q_locked(&pool->large_lib_q[q], pool->urgent_lib_raw);
        if (j) { *out_tier = (int)q; return j; }
    }
    return NULL;
}

static sh_lib_job_t *sh_scan_cpso_lib_q_locked(sh_ptr_q_t *dq, const sh_ptr_vec_t *wait_cpsos) {
    for (size_t i = 0u; i < dq->count; i++) {
        const sh_lib_job_t *lj = (const sh_lib_job_t *)sh_ptr_q_at(dq, i);
        for (size_t j = 0u; j < wait_cpsos->count; j++) {
            const sh_cpso_job_t *cj = (const sh_cpso_job_t *)wait_cpsos->items[j];
            if (cj->clib_id.raw == lj->lid.raw) {
                return (sh_lib_job_t *)sh_ptr_q_erase_at(dq, i);
            }
        }
    }
    return NULL;
}

static sh_lib_job_t *sh_pop_wait_cpso_lib_locked(core_shader_pool_t *pool, int *out_tier) {
    if (pool->wait_cpsos.count == 0u) return NULL;
    sh_lib_job_t *j = sh_scan_cpso_lib_q_locked(&pool->small_lib_q, &pool->wait_cpsos);
    if (j) { *out_tier = -1; return j; }
    for (uint32_t q = 0u; q < CORE_LARGE_LIB_QUEUES; q++) {
        j = sh_scan_cpso_lib_q_locked(&pool->large_lib_q[q], &pool->wait_cpsos);
        if (j) { *out_tier = (int)q; return j; }
    }
    return NULL;
}

static int sh_pop_urgent_locked(core_shader_pool_t *pool, sh_popped_work_t *w) {
    int comp_ok = !sh_compile_slots_full_locked(pool);
    if (comp_ok && pool->urgent_cpso_raw != 0ull && pool->cpso_q.count > 0u) {
        for (size_t i = 0u; i < pool->cpso_q.count; i++) {
            const sh_cpso_job_t *j = (const sh_cpso_job_t *)sh_ptr_q_at(&pool->cpso_q, i);
            if (j->cid.raw == pool->urgent_cpso_raw) {
                w->cj = (sh_cpso_job_t *)sh_ptr_q_erase_at(&pool->cpso_q, i);
                pool->urgent_cpso_raw = 0ull;
                pool->active_compiles++;
                w->kind = 3; w->is_urgent = 1;
                return 1;
            }
        }
    }
    if (comp_ok && pool->urgent_pso_raw != 0ull) {
        for (size_t i = 0u; i < pool->pso_q.count; i++) {
            const sh_pso_job_t *j = (const sh_pso_job_t *)sh_ptr_q_at(&pool->pso_q, i);
            if (j->pid.raw == pool->urgent_pso_raw) {
                w->pj = (sh_pso_job_t *)sh_ptr_q_erase_at(&pool->pso_q, i);
                pool->urgent_pso_raw = 0ull;
                pool->active_compiles++;
                w->kind = 2; w->is_urgent = 1;
                return 1;
            }
        }
        for (size_t i = 0u; i < pool->mpso_q.count; i++) {
            const sh_mesh_pso_job_t *j = (const sh_mesh_pso_job_t *)sh_ptr_q_at(&pool->mpso_q, i);
            if (j->pid.raw == pool->urgent_pso_raw) {
                w->mj = (sh_mesh_pso_job_t *)sh_ptr_q_erase_at(&pool->mpso_q, i);
                pool->urgent_pso_raw = 0ull;
                pool->active_compiles++;
                w->kind = 4; w->is_urgent = 1;
                return 1;
            }
        }
    }
    sh_lib_job_t *lj = sh_pop_urgent_lib_locked(pool, &w->lib_tier);
    if (!lj) lj = sh_pop_wait_cpso_lib_locked(pool, &w->lib_tier);
    if (lj) {
        w->lj = lj;
        pool->active_libs++;
        if (w->lib_tier >= 0) pool->active_large[w->lib_tier]++;
        w->kind = 1; w->is_urgent = 1;
        return 1;
    }
    return 0;
}

static int sh_try_pop_lib_tier_locked(core_shader_pool_t *pool, int tier,
                                      int gp_throttle_large, sh_popped_work_t *w) {
    if (tier < 0) {
        if (pool->small_lib_q.count == 0u) return 0;
        w->lj = (sh_lib_job_t *)sh_ptr_q_pop(&pool->small_lib_q);
        w->lib_tier = -1;
        pool->active_libs++;
        w->kind = 1;
        return 1;
    }
    if (gp_throttle_large || pool->large_lib_q[tier].count == 0u) return 0;
    int has_lighter = (pool->small_lib_q.count > 0u || pool->large_lib_q[0].count > 0u ||
                       pool->large_lib_q[1].count > 0u || pool->pso_q.count > 0u ||
                       pool->mpso_q.count > 0u || pool->cpso_q.count > 0u) ? 1 : 0;
    if (tier == 2 && has_lighter && pool->active_large[2] >= 4u) return 0;
    w->lj = (sh_lib_job_t *)sh_ptr_q_pop(&pool->large_lib_q[tier]);
    w->lib_tier = tier;
    pool->active_libs++;
    pool->active_large[tier]++;
    w->kind = 1;
    return 1;
}

static void sh_pop_work_locked(core_shader_pool_t *pool, int home_tier, sh_popped_work_t *w) {
    if (pool->xpc_retry_q.count > 0u && pool->xpc_retry_active == 0u && pool->active_compiles == 0u) {
        sh_xpc_retry_item_t *ri = (sh_xpc_retry_item_t *)sh_ptr_q_pop(&pool->xpc_retry_q);
        if (ri) {
            if (ri->kind == 2 && ri->job)      { w->pj = (sh_pso_job_t *)ri->job;      w->kind = 2; }
            else if (ri->kind == 3 && ri->job) { w->cj = (sh_cpso_job_t *)ri->job;     w->kind = 3; }
            else if (ri->kind == 4 && ri->job) { w->mj = (sh_mesh_pso_job_t *)ri->job; w->kind = 4; }
            bs_mem_host_free(NULL, ri);
            if (w->kind != 0) {
                pool->xpc_retry_active = 1u;
                pool->active_compiles++;
            }
            return;
        }
    }
    if (!sh_pop_urgent_locked(pool, w)) {
        int gp_throttle = (__atomic_load_n(&pool->gameplay_mode, __ATOMIC_ACQUIRE) != 0u &&
                           sh_active_large_total_locked(pool) >= 2u) ? 1 : 0;
        if (!sh_try_pop_lib_tier_locked(pool, home_tier, gp_throttle, w) &&
            !sh_compile_slots_full_locked(pool)) {
            if (pool->cpso_q.count > 0u) {
                w->cj = (sh_cpso_job_t *)sh_ptr_q_pop(&pool->cpso_q);
                pool->active_compiles++; w->kind = 3;
            } else if (pool->pso_q.count > 0u) {
                w->pj = (sh_pso_job_t *)sh_ptr_q_pop(&pool->pso_q);
                pool->active_compiles++; w->kind = 2;
            } else if (pool->mpso_q.count > 0u) {
                w->mj = (sh_mesh_pso_job_t *)sh_ptr_q_pop(&pool->mpso_q);
                pool->active_compiles++; w->kind = 4;
            }
        }
        if (w->kind == 0) {
            static const int kStealOrder[4] = { -1, 0, 1, 2 };
            for (int si = 0; si < 4 && w->kind == 0; si++) {
                if (kStealOrder[si] != home_tier) {
                    (void)sh_try_pop_lib_tier_locked(pool, kStealOrder[si], gp_throttle, w);
                }
            }
        }
        if (w->kind == 0 && !gp_throttle && pool->large_lib_q[2].count > 0u) {
            w->lj = (sh_lib_job_t *)sh_ptr_q_pop(&pool->large_lib_q[2]);
            w->lib_tier = 2;
            pool->active_libs++;
            pool->active_large[2]++;
            w->kind = 1;
        }
    }
    w->gp_bg_large = (!w->is_urgent && w->kind == 1 && w->lib_tier >= 0 &&
                      __atomic_load_n(&pool->gameplay_mode, __ATOMIC_RELAXED) != 0u) ? 1 : 0;
}

static void sh_exec_lib_work(core_shader_pool_t *pool, uint32_t wid,
                             sh_lib_job_t *lj, int lib_tier) {
    bs_core_shader_t *sh = pool->sh;
    double lt0 = pool->pso_timing ? core_sync_mono_ms() : 0.0;
    uint8_t uses_ts = 1u;
    id<MTLLibrary> lib = core_shader_exec_lib(
        sh, nil, CORE_SH_ID_SLOT(lj->lid.raw), CORE_SH_ID_GEN(lj->lid.raw),
        lj->is_air, lj->ver_tag, lj->code_copy, &uses_ts);
    core_shader_slots_publish_compile_lib(sh->slots, lj->lid, lib, uses_ts);
    if (lib) sh_push_compiled(pool, 0u, lj->lid.raw, lib);
    else     core_shader_ring_notify_progress(pool->compiled_ring);
    if (pool->pso_timing) {
        uint32_t dur_us = (uint32_t)((core_sync_mono_ms() - lt0) * 1000.0);
        bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_INFO,
                         "lib_job_time", __func__, CORE_SH_ID_SLOT(lj->lid.raw), wid,
                         BS_NIB_FMT_U32, "dur_us", dur_us);
    }

    int wake_mode = 0;
    bs_lock_lock(&pool->lock);
    if (pool->active_libs > 0u) pool->active_libs--;
    int freed_large = (lib_tier >= 0) ? 1 : 0;
    if (freed_large && pool->active_large[lib_tier] > 0u) pool->active_large[lib_tier]--;
    size_t unlocked = 0u;
    if (pool->wait_psos.count > 0u || pool->wait_mpsos.count > 0u || pool->wait_cpsos.count > 0u) {
        sh_lib_delivery_t deliv = { lj->lid, lib, uses_ts };
        size_t prev_ready = pool->pso_q.count + pool->mpso_q.count + pool->cpso_q.count;
        sh_deliver_lib_and_wake_locked(pool, &deliv);
        size_t now_ready = pool->pso_q.count + pool->mpso_q.count + pool->cpso_q.count;
        if (now_ready > prev_ready) unlocked = now_ready - prev_ready;
    }
    if (freed_large || unlocked > 1u) wake_mode = 2;
    else if (unlocked == 1u)          wake_mode = 1;
    bs_lock_unlock(&pool->lock);

    int lib_failed = (lib == nil) ? 1 : 0;
    [lib release];
    sh_lib_job_free(lj);
    if (lib_failed) sh_pool_drop_orphans(pool);
    if (wake_mode == 2)      bs_waitword_wake_all(&pool->work_ww);
    else if (wake_mode == 1) bs_waitword_wake_one(&pool->work_ww);
    sh_inflight_dec(pool);
}

static uint8_t sh_resolve_draw_id_slot(const bs_core_shader_t *sh, uint32_t pso_flags, uint32_t draw_id_slot) {
    if ((pso_flags & BS_CORE_PSO_FLAG_USES_DRAW_ID) == 0u) return BS_CORE_SLOT_UNSET;
    bs_core_hw_scope_t hs;
    core_shader_copy_hw_scope(sh, &hs);
    uint32_t max_bufs = hs.max_arg_buf_binds ? hs.max_arg_buf_binds : 31u;
    return (draw_id_slot < max_bufs) ? (uint8_t)draw_id_slot : BS_CORE_SLOT_UNSET;
}

static void sh_exec_pso_work(core_shader_pool_t *pool, uint32_t wid, sh_pso_job_t *pj) {
    bs_core_shader_t *sh = pool->sh;
    uint64_t akey = core_shader_archive_key_gfx(&pj->pkt, pj->vlib, pj->flib,
                                                pj->vs_spec, pj->vs_cnt, pj->fs_spec, pj->fs_cnt);
    double t0 = core_sync_mono_ms();
    uint8_t icb_ok = 0u;
    int cold = 0;
    int xpc_crash = 0;
    int is_retry = (pj->xpc_retried != 0u) ? 1 : 0;
    bs_core_pso_manifest_t mf;
    void *gen_tok = NULL;
    id<MTL4Compiler> compiler = sh_acquire_compiler(pool, wid, &gen_tok);
    id<MTLRenderPipelineState> pso = core_shader_exec_pso(
        sh, compiler, &pj->pkt, pj->vlib, pj->flib,
        pj->vs_spec, pj->vs_cnt, pj->fs_spec, pj->fs_cnt, &icb_ok, &cold, &mf,
        is_retry ? NULL : &xpc_crash);
    if (!pso && !is_retry && xpc_crash) {
        pj->xpc_retried = 1u;
        if (sh_requeue_xpc_retry(pool, 2, pj, pj->pkt.slot, pj->pkt.gen, gen_tok, akey)) {
            [compiler release];
            return;
        }
        bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                         "pso_compile_fail", __func__, pj->pkt.slot, pj->pkt.gen,
                         BS_NIB_FMT_I32, "err_code", (uint32_t)MTLLibraryErrorInternal);
    }
    if (pso && is_retry) {
        bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_INFO,
                         "pso_xpc_recovered", __func__, pj->pkt.slot, pj->pkt.gen,
                         BS_NIB_FMT_U32, "worker", wid);
    }
    uint8_t did_slot = sh_resolve_draw_id_slot(sh, pj->pkt.pso_flags, pj->pkt.draw_id_buf_slot);
    core_shader_slots_set_pso_meta(sh->slots, pj->pid, icb_ok, did_slot, pj->uses_disc_ts, pso ? &mf : NULL);
    if (pso) sh_push_compiled(pool, 1u, pj->pid.raw, pso);
    else     core_shader_pool_vt_fail_pso(sh, pj->pid);
    if (pool->pso_timing) {
        uint32_t dur_us = (uint32_t)((core_sync_mono_ms() - t0) * 1000.0);
        bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_INFO,
                         "pso_job_time", __func__, pj->pkt.slot, wid,
                         BS_NIB_FMT_U32, "dur_us", dur_us);
    }
    [pso release];
    [compiler release];
    sh_pso_job_free(pj);
    sh_finish_compile_slot(pool, gen_tok, cold, akey, is_retry);
    sh_inflight_dec(pool);
}

static void sh_exec_mesh_work(core_shader_pool_t *pool, uint32_t wid, sh_mesh_pso_job_t *mj) {
    bs_core_shader_t *sh = pool->sh;
    uint64_t akey = core_shader_archive_key_mesh(&mj->pkt, mj->olib, mj->mlib, mj->flib,
                                                 mj->obj_spec, mj->obj_cnt,
                                                 mj->mesh_spec, mj->mesh_cnt,
                                                 mj->fs_spec, mj->fs_cnt);
    int cold = 0;
    int xpc_crash = 0;
    int is_retry = (mj->xpc_retried != 0u) ? 1 : 0;
    bs_core_pso_manifest_t mf;
    void *gen_tok = NULL;
    id<MTL4Compiler> compiler = sh_acquire_compiler(pool, wid, &gen_tok);
    id<MTLRenderPipelineState> pso = core_shader_exec_mesh_pso(
        sh, compiler, &mj->pkt, mj->olib, mj->mlib, mj->flib,
        mj->obj_spec, mj->obj_cnt, mj->mesh_spec, mj->mesh_cnt,
        mj->fs_spec, mj->fs_cnt, &cold, &mf, is_retry ? NULL : &xpc_crash);
    if (!pso && !is_retry && xpc_crash) {
        mj->xpc_retried = 1u;
        if (sh_requeue_xpc_retry(pool, 4, mj, mj->pkt.slot, mj->pkt.gen, gen_tok, akey)) {
            [compiler release];
            return;
        }
        bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                         "mesh_pso_compile_fail", __func__, mj->pkt.slot, mj->pkt.gen,
                         BS_NIB_FMT_I32, "err_code", (uint32_t)MTLLibraryErrorInternal);
    }
    if (pso && is_retry) {
        bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_INFO,
                         "mesh_pso_xpc_recovered", __func__, mj->pkt.slot, mj->pkt.gen,
                         BS_NIB_FMT_U32, "worker", wid);
    }
    uint8_t did_slot = sh_resolve_draw_id_slot(sh, mj->pkt.pso_flags, mj->pkt.draw_id_buf_slot);
    core_shader_slots_set_pso_meta(sh->slots, mj->pid, 0u, did_slot, 1u, pso ? &mf : NULL);
    if (pso) sh_push_compiled(pool, 1u, mj->pid.raw, pso);
    else     core_shader_pool_vt_fail_pso(sh, mj->pid);
    [pso release];
    [compiler release];
    sh_mesh_pso_job_free(mj);
    sh_finish_compile_slot(pool, gen_tok, cold, akey, is_retry);
    sh_inflight_dec(pool);
}

static void sh_exec_cpso_work(core_shader_pool_t *pool, uint32_t wid, sh_cpso_job_t *cj) {
    bs_core_shader_t *sh = pool->sh;
    uint64_t akey = core_shader_archive_key_comp(&cj->pkt, cj->clib, cj->cs_spec, cj->cs_cnt);
    int cold = 0;
    int xpc_crash = 0;
    int is_retry = (cj->xpc_retried != 0u) ? 1 : 0;
    bs_core_pso_manifest_t mf;
    void *gen_tok = NULL;
    id<MTL4Compiler> compiler = sh_acquire_compiler(pool, wid, &gen_tok);
    id<MTLComputePipelineState> pso = core_shader_exec_cpso(
        sh, compiler, &cj->pkt, cj->clib, cj->cs_spec, cj->cs_cnt, &cold, &mf,
        is_retry ? NULL : &xpc_crash);
    if (!pso && !is_retry && xpc_crash) {
        cj->xpc_retried = 1u;
        if (sh_requeue_xpc_retry(pool, 3, cj, cj->pkt.slot, cj->pkt.gen, gen_tok, akey)) {
            [compiler release];
            return;
        }
        bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                         "cpso_compile_fail", __func__, cj->pkt.slot, cj->pkt.gen,
                         BS_NIB_FMT_I32, "err_code", (uint32_t)MTLLibraryErrorInternal);
    }
    if (pso && is_retry) {
        bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_INFO,
                         "cpso_xpc_recovered", __func__, cj->pkt.slot, cj->pkt.gen,
                         BS_NIB_FMT_U32, "worker", wid);
    }
    core_shader_slots_set_cpso_meta(sh->slots, cj->cid, pso ? &mf : NULL);
    if (pso) sh_push_compiled(pool, 2u, cj->cid.raw, pso);
    else     core_shader_pool_vt_fail_cpso(sh, cj->cid);
    [pso release];
    [compiler release];
    sh_cpso_job_free(cj);
    sh_finish_compile_slot(pool, gen_tok, cold, akey, is_retry);
    sh_inflight_dec(pool);
}

static int sh_worker_wake_pred(void *p) {
    sh_worker_arg_t    *wa   = (sh_worker_arg_t *)p;
    core_shader_pool_t *pool = wa->pool;
    bs_lock_lock(&pool->lock);
    int ready = (pool->stop ||
                 (wa->wid < pool->max_active_workers && sh_can_run_work_locked(pool))) ? 1 : 0;
    bs_lock_unlock(&pool->lock);
    return ready;
}

static void sh_worker_main(void *arg) {
    sh_worker_arg_t    *wa   = (sh_worker_arg_t *)arg;
    core_shader_pool_t *pool = wa->pool;
    uint32_t            wid  = wa->wid;
    bs_os_qos_t cur_qos = BS_OS_QOS_USER_INITIATED;
    int cur_prio = (wid < __atomic_load_n(&pool->super_cores, __ATOMIC_ACQUIRE)) ? 0 : -2;
    bs_os_thread_set_qos(cur_qos, cur_prio);

    for (;;) {
        (void)bs_waitword_wait(&pool->work_ww, sh_worker_wake_pred, wa, BS_FUTEX_INFINITE);
        @autoreleasepool {
            sh_popped_work_t w = { 0, -1, 0, 0, NULL, NULL, NULL, NULL };
            int base_prio;
            bs_lock_lock(&pool->lock);
            if (pool->stop) {
                bs_lock_unlock(&pool->lock);
                return;
            }
            base_prio = (wid < __atomic_load_n(&pool->super_cores, __ATOMIC_RELAXED)) ? 0 : -2;
            uint32_t active_w = pool->max_active_workers;
            if (wid < active_w && sh_can_run_work_locked(pool)) {
                uint32_t small_lane_cnt = (active_w >= 6u) ? (active_w / 3u) : 1u;
                int home_tier = (wid < small_lane_cnt)
                                    ? -1 : (int)((wid - small_lane_cnt) % CORE_LARGE_LIB_QUEUES);
                sh_pop_work_locked(pool, home_tier, &w);
            }
            bs_lock_unlock(&pool->lock);

            if (w.kind == 0) continue;
            bs_os_qos_t want_qos = w.gp_bg_large ? BS_OS_QOS_UTILITY : BS_OS_QOS_USER_INITIATED;
            int want_prio = (want_qos == BS_OS_QOS_USER_INITIATED) ? base_prio : 0;
            if (want_qos != cur_qos || want_prio != cur_prio) {
                bs_os_thread_set_qos(want_qos, want_prio);
                cur_qos  = want_qos;
                cur_prio = want_prio;
            }
            if (w.kind == 1)      sh_exec_lib_work(pool, wid, w.lj, w.lib_tier);
            else if (w.kind == 2) sh_exec_pso_work(pool, wid, w.pj);
            else if (w.kind == 3) sh_exec_cpso_work(pool, wid, w.cj);
            else if (w.kind == 4) sh_exec_mesh_work(pool, wid, w.mj);
        }
    }
}

/* ============================================================================
 * Public Submission Entry Points (Option A)
 * ============================================================================ */

bs_lib_id core_shader_reserve_lib(bs_core_shader_t *sh) {
    if (!sh || !sh->slots) return (bs_lib_id){ 0ull };
    return core_shader_slots_alloc_lib(sh->slots, CORE_SH_LIB_RESERVED);
}

static int sh_is_valid_air_payload(uint32_t is_air_flags, const void *code_bytes, uint32_t code_len) {
    if ((is_air_flags & BS_CORE_LIB_FLAG_AIR_BINARY) == 0u || !code_bytes || code_len < 4u) return 0;
    const uint8_t *b = (const uint8_t *)code_bytes;
    return (b[0] == 'M' && b[1] == 'T' && b[2] == 'L' && b[3] == 'B') ? 1 : 0;
}

int core_shader_submit_lib_into(bs_core_shader_t *sh, bs_lib_id lid,
                                uint32_t is_air_flags, uint32_t msl_ver,
                                const void *code_bytes, uint32_t code_len) {
    (void)msl_ver;
    if (!sh || !sh->slots || !sh->pool || !BS_LIB_ID_IS_VALID(lid) ||
        !sh_is_valid_air_payload(is_air_flags, code_bytes, code_len)) {
        bs_nibbler_fault(sh ? sh->nibbler : NULL, "core.shader", BS_NIB_LEVEL_ERROR,
                         "submit_lib_non_air_rejected", __func__, CORE_SH_ID_SLOT(lid.raw), code_len,
                         BS_NIB_FMT_HEX, "flags", is_air_flags);
        return BS_CORE_ERR_INVALID;
    }
    core_shader_pool_t *pool = sh->pool;
    sh_lib_job_t *job = (sh_lib_job_t *)bs_mem_host_calloc(NULL, 1u, sizeof(sh_lib_job_t));
    if (!job) return BS_CORE_ERR_DEVICE;
    job->lid      = lid;
    job->is_air   = is_air_flags;
    job->ver_tag  = 0u;
    job->byte_len = code_len;
    @autoreleasepool {
        job->code_copy = [[NSData alloc] initWithBytes:code_bytes length:code_len];
    }
    if (!job->code_copy) {
        bs_mem_host_free(NULL, job);
        return BS_CORE_ERR_DEVICE;
    }
    (void)core_shader_slots_mark_lib_submitted(sh->slots, lid);

    __atomic_fetch_add(&pool->compile_inflight, 1u, __ATOMIC_RELAXED);
    int tier = sh_lib_queue_tier(job);
    int woke_gp = 0;
    bs_lock_lock(&pool->lock);
    int pushed = (tier < 0) ? sh_ptr_q_push(&pool->small_lib_q, job)
                            : sh_ptr_q_push(&pool->large_lib_q[tier], job);
    if (pushed) woke_gp = sh_clear_gameplay_if_burst_locked(pool);
    bs_lock_unlock(&pool->lock);
    if (!pushed) {
        sh_lib_job_free(job);
        sh_inflight_dec(pool);
        return BS_CORE_ERR_DEVICE;
    }
    if (woke_gp) bs_waitword_wake_all(&pool->work_ww);
    else         bs_waitword_wake_one(&pool->work_ww);
    return BS_CORE_OK;
}

bs_lib_id core_shader_pool_vt_submit_lib(bs_core_shader_t *sh, uint32_t is_air_flags,
                                         uint32_t msl_ver, const void *code_bytes, uint32_t code_len) {
    if (!sh || !sh->slots || !sh->pool ||
        !sh_is_valid_air_payload(is_air_flags, code_bytes, code_len)) {
        bs_nibbler_fault(sh ? sh->nibbler : NULL, "core.shader", BS_NIB_LEVEL_ERROR,
                         "submit_lib_non_air_rejected", __func__, 0u, code_len,
                         BS_NIB_FMT_HEX, "flags", is_air_flags);
        return (bs_lib_id){ 0ull };
    }
    bs_lib_id lid = core_shader_slots_alloc_lib(sh->slots, CORE_SH_LIB_SUBMITTED);
    if (!BS_LIB_ID_IS_VALID(lid)) return lid;
    if (core_shader_submit_lib_into(sh, lid, is_air_flags, msl_ver, code_bytes, code_len) != BS_CORE_OK) {
        core_shader_slots_vt_destroy_lib(sh, lid, 0ull);
        return (bs_lib_id){ 0ull };
    }
    return lid;
}

static int sh_enqueue_pso_like(core_shader_pool_t *pool, void *job, uint32_t job_kind,
                               sh_ptr_q_t *ready_q, sh_ptr_vec_t *wait_v,
                               int *out_ready, int *out_woke_gp) {
    sh_lib_req_set_t req;
    if (job_kind == 2u)      sh_pso_job_reqs((sh_pso_job_t *)job, &req);
    else if (job_kind == 4u) sh_mesh_job_reqs((sh_mesh_pso_job_t *)job, &req);
    else                     sh_cpso_job_reqs((sh_cpso_job_t *)job, &req);

    int ok = 0;
    int ready = 0;
    int woke_gp = 0;
    bs_lock_lock(&pool->lock);
    if (sh_try_bind_libs(pool->sh->slots, &req, NULL)) {
        ok    = sh_ptr_q_push(ready_q, job);
        ready = 1;
    } else {
        ok    = sh_ptr_vec_push(wait_v, job);
    }
    if (ok) woke_gp = sh_clear_gameplay_if_burst_locked(pool);
    bs_lock_unlock(&pool->lock);
    if (out_ready)   *out_ready   = ready;
    if (out_woke_gp) *out_woke_gp = woke_gp;
    return ok;
}

bs_pso_id core_shader_pool_vt_submit_pso(bs_core_shader_t *sh, const bs_core_pso_desc_t *desc,
                                         bs_lib_id vlib, bs_lib_id flib,
                                         const bs_core_spec_const_t *vs_specs, uint32_t vs_cnt,
                                         const bs_core_spec_const_t *fs_specs, uint32_t fs_cnt) {
    if (!sh || !sh->slots || !sh->pool || !desc || !BS_LIB_ID_IS_VALID(vlib)) {
        return (bs_pso_id){ 0ull };
    }
    int no_rast = ((desc->pso_flags & BS_CORE_PSO_FLAG_RASTER_DISCARD) != 0u) ? 1 : 0;
    uint8_t tbdr_meta = core_shader_compute_tbdr_meta(desc->pso_flags, desc->blend_enable,
                                                      desc->extra_color_count,
                                                      desc->extra_blend_enable, 0, no_rast);
    bs_pso_id pid = core_shader_slots_alloc_pso(sh->slots, tbdr_meta);
    if (!BS_PSO_ID_IS_VALID(pid)) return pid;

    sh_pso_job_t *job = (sh_pso_job_t *)bs_mem_host_calloc(NULL, 1u, sizeof(sh_pso_job_t));
    if (!job) {
        core_shader_slots_vt_destroy_pso(sh, pid, 0ull);
        return (bs_pso_id){ 0ull };
    }
    job->pid     = pid;
    job->vlib_id = vlib;
    job->flib_id = (desc->fs_entry[0] != '\0') ? (BS_LIB_ID_IS_VALID(flib) ? flib : vlib) : (bs_lib_id){ 0ull };
    (void)bs_mem_copy(NULL, &job->pkt, sizeof(job->pkt), desc, sizeof(*desc));
    job->vs_spec = sh_dup_specs(vs_specs, vs_cnt);
    job->vs_cnt  = job->vs_spec ? vs_cnt : 0u;
    job->fs_spec = sh_dup_specs(fs_specs, fs_cnt);
    job->fs_cnt  = job->fs_spec ? fs_cnt : 0u;

    core_shader_pool_t *pool = sh->pool;
    __atomic_fetch_add(&pool->compile_inflight, 1u, __ATOMIC_RELAXED);
    int ready = 0, woke_gp = 0;
    if (!sh_enqueue_pso_like(pool, job, 2u, &pool->pso_q, &pool->wait_psos, &ready, &woke_gp)) {
        sh_pso_job_free(job);
        sh_inflight_dec(pool);
        core_shader_slots_vt_destroy_pso(sh, pid, 0ull);
        return (bs_pso_id){ 0ull };
    }
    if (woke_gp)    bs_waitword_wake_all(&pool->work_ww);
    else if (ready) bs_waitword_wake_one(&pool->work_ww);
    return pid;
}

bs_pso_id core_shader_pool_vt_submit_mesh_pso(bs_core_shader_t *sh,
                                              const bs_core_mesh_pso_desc_t *desc,
                                              bs_lib_id olib, bs_lib_id mlib, bs_lib_id flib,
                                              const bs_core_spec_const_t *obj_specs, uint32_t obj_cnt,
                                              const bs_core_spec_const_t *mesh_specs, uint32_t mesh_cnt,
                                              const bs_core_spec_const_t *fs_specs, uint32_t fs_cnt) {
    if (!sh || !sh->slots || !sh->pool || !desc || !BS_LIB_ID_IS_VALID(mlib)) {
        return (bs_pso_id){ 0ull };
    }
    if (sh->res) {
        bs_core_caps_t caps;
        bs_core_resource_get_contract_v1()->get_caps(sh->res, &caps);
        if ((caps.flags & BS_CORE_CAP_MESH) == 0u) {
            bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_WARN,
                             "temper_mesh_fenced", __func__, 0u, 0u,
                             BS_NIB_FMT_U32, "gpu_family", caps.gpu_family);
            return (bs_pso_id){ 0ull };
        }
    }
    int has_fs = (desc->fs_entry[0] != '\0') ? 1 : 0;
    int no_rast = (desc->raster_discard != 0u ||
                   (desc->pso_flags & BS_CORE_PSO_FLAG_RASTER_DISCARD) != 0u || !has_fs) ? 1 : 0;
    uint8_t tbdr_meta = core_shader_compute_tbdr_meta(desc->pso_flags, desc->blend_enable,
                                                      desc->extra_color_count,
                                                      desc->extra_blend_enable, 1, no_rast);
    bs_pso_id pid = core_shader_slots_alloc_pso(sh->slots, tbdr_meta);
    if (!BS_PSO_ID_IS_VALID(pid)) return pid;

    sh_mesh_pso_job_t *job = (sh_mesh_pso_job_t *)bs_mem_host_calloc(NULL, 1u, sizeof(sh_mesh_pso_job_t));
    if (!job) {
        core_shader_slots_vt_destroy_pso(sh, pid, 0ull);
        return (bs_pso_id){ 0ull };
    }
    job->pid       = pid;
    job->olib_id   = (desc->obj_entry[0] != '\0') ? olib : (bs_lib_id){ 0ull };
    job->mlib_id   = mlib;
    job->flib_id   = (desc->fs_entry[0]  != '\0') ? flib : (bs_lib_id){ 0ull };
    (void)bs_mem_copy(NULL, &job->pkt, sizeof(job->pkt), desc, sizeof(*desc));
    job->obj_spec  = sh_dup_specs(obj_specs, obj_cnt);
    job->obj_cnt   = job->obj_spec ? obj_cnt : 0u;
    job->mesh_spec = sh_dup_specs(mesh_specs, mesh_cnt);
    job->mesh_cnt  = job->mesh_spec ? mesh_cnt : 0u;
    job->fs_spec   = sh_dup_specs(fs_specs, fs_cnt);
    job->fs_cnt    = job->fs_spec ? fs_cnt : 0u;

    core_shader_pool_t *pool = sh->pool;
    __atomic_fetch_add(&pool->compile_inflight, 1u, __ATOMIC_RELAXED);
    int ready = 0, woke_gp = 0;
    if (!sh_enqueue_pso_like(pool, job, 4u, &pool->mpso_q, &pool->wait_mpsos, &ready, &woke_gp)) {
        sh_mesh_pso_job_free(job);
        sh_inflight_dec(pool);
        core_shader_slots_vt_destroy_pso(sh, pid, 0ull);
        return (bs_pso_id){ 0ull };
    }
    if (woke_gp)    bs_waitword_wake_all(&pool->work_ww);
    else if (ready) bs_waitword_wake_one(&pool->work_ww);
    return pid;
}

bs_cpso_id core_shader_pool_vt_submit_cpso(bs_core_shader_t *sh,
                                           const bs_core_compute_pso_desc_t *desc,
                                           bs_lib_id clib,
                                           const bs_core_spec_const_t *cs_specs, uint32_t cs_cnt) {
    if (!sh || !sh->slots || !sh->pool || !desc || !BS_LIB_ID_IS_VALID(clib)) {
        return (bs_cpso_id){ 0ull };
    }
    bs_cpso_id cid = core_shader_slots_alloc_cpso(sh->slots);
    if (!BS_CPSO_ID_IS_VALID(cid)) return cid;

    sh_cpso_job_t *job = (sh_cpso_job_t *)bs_mem_host_calloc(NULL, 1u, sizeof(sh_cpso_job_t));
    if (!job) {
        core_shader_slots_vt_destroy_cpso(sh, cid, 0ull);
        return (bs_cpso_id){ 0ull };
    }
    job->cid     = cid;
    job->clib_id = clib;
    (void)bs_mem_copy(NULL, &job->pkt, sizeof(job->pkt), desc, sizeof(*desc));
    job->cs_spec = sh_dup_specs(cs_specs, cs_cnt);
    job->cs_cnt  = job->cs_spec ? cs_cnt : 0u;

    core_shader_pool_t *pool = sh->pool;
    __atomic_fetch_add(&pool->compile_inflight, 1u, __ATOMIC_RELAXED);
    int ready = 0, woke_gp = 0;
    if (!sh_enqueue_pso_like(pool, job, 3u, &pool->cpso_q, &pool->wait_cpsos, &ready, &woke_gp)) {
        sh_cpso_job_free(job);
        sh_inflight_dec(pool);
        core_shader_slots_vt_destroy_cpso(sh, cid, 0ull);
        return (bs_cpso_id){ 0ull };
    }
    if (woke_gp || !ready) bs_waitword_wake_all(&pool->work_ww);
    else                   bs_waitword_wake_one(&pool->work_ww);
    return cid;
}

/* ============================================================================
 * Pool Lifecycle (Create, Idempotent Shutdown & Destroy)
 * ============================================================================ */

static void sh_flush_pool_cache_on_shutdown(core_shader_pool_t *pool) {
    bs_core_shader_t *sh = pool->sh;
    uint32_t main_cap = __atomic_load_n(&pool->main_captured, __ATOMIC_RELAXED);
    core_shader_flusher_shutdown(pool->flusher, main_cap);
    bs_core_shader_build_stats_t sbst;
    (void)bs_mem_zero(NULL, &sbst, sizeof(sbst));
    core_shader_build_fill_stats(sh->build, &sbst);
    core_shader_jobs_fill_stats(sh->jobs, &sbst);
    if (sh->nibbler && (sbst.archive_hits + sbst.archive_misses) > 0ull) {
        uint32_t h16 = (sbst.archive_hits   > 0xFFFFull) ? 0xFFFFu : (uint32_t)sbst.archive_hits;
        uint32_t m16 = (sbst.archive_misses > 0xFFFFull) ? 0xFFFFu : (uint32_t)sbst.archive_misses;
        bs_nibbler_fault(sh->nibbler, "core.cache", BS_NIB_LEVEL_INFO,
                         "pso_cache_summary", __func__,
                         sbst.archive_shards_loaded,
                         sh->pso_cache_epoch,
                         BS_NIB_FMT_U16_PAIR, "hits_misses", (h16 << 16) | m16);
    }
}

core_shader_pool_t *core_shader_pool_create(bs_core_shader_t *sh, const core_shader_cfg_t *cfg) {
    if (!sh || !sh->device) return NULL;
    uint32_t non_eff = 2u, super_cores = 2u;
    core_shader_detect_cpu_topology(&non_eff, &super_cores);
    long conc = (non_eff > 1u) ? (long)(non_eff - 1u) : 1;
    if (conc > (long)CORE_MAX_COMPILE_WORKERS) conc = (long)CORE_MAX_COMPILE_WORKERS;

    core_shader_pool_t *pool = (core_shader_pool_t *)bs_mem_host_calloc(
        NULL, 1u, sizeof(struct core_shader_pool));
    if (!pool) return NULL;
    pool->sh            = sh;
    pool->compiled_ring = core_shader_ring_create(sh->nibbler);
    pool->super_cores   = super_cores;
    pool->no_inc_flush  = (cfg && cfg->no_inc_flush) ? 1 : 0;
    pool->pso_stats     = (cfg && cfg->pso_stats) ? 1 : 0;
    pool->pso_timing    = (cfg && cfg->pso_timing) ? 1 : 0;
    pool->lock          = (bs_lock_t)BS_LOCK_INIT;
    pool->work_ww       = (bs_waitword_t)BS_WAITWORD_INIT;
    if (!pool->compiled_ring) {
        bs_mem_host_free(NULL, pool);
        return NULL;
    }

    int want_cache = core_shader_cache_path(sh) ? 1 : 0;
    double pool_t0 = core_sync_mono_ms();
    NSUInteger mtl_max = [sh->device maximumConcurrentCompilationTaskCount];
    pool->hw_max_mtl_comp_tasks = (mtl_max > 0u) ? (uint32_t)mtl_max : (uint32_t)conc;
    pool->max_mtl_comp_tasks    = pool->hw_max_mtl_comp_tasks;
    __atomic_store_n(&pool->max_active_workers, (uint32_t)conc, __ATOMIC_RELEASE);
    pool->flusher = core_shader_flusher_create(sh, (uint32_t)conc, pool->no_inc_flush, &pool->work_ww);
    if (!pool->flusher) {
        core_shader_pool_destroy(pool);
        return NULL;
    }
    for (long i = 0; i < conc && pool->nworkers < CORE_MAX_COMPILE_WORKERS; i++) {
        uint32_t wi = pool->nworkers;
        pool->wargs[wi].pool = pool;
        pool->wargs[wi].wid  = wi;
        pool->threads[wi] = bs_os_thread_spawn(sh_worker_main, &pool->wargs[wi]);
        if (pool->threads[wi]) {
            pool->nworkers++;
        } else {
            bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_ERROR,
                             "worker_thread_spawn_fail", __func__, wi, 0u,
                             BS_NIB_FMT_U32, "worker", wi);
        }
    }
    if (pool->pso_timing) {
        uint32_t dur_us = (uint32_t)((core_sync_mono_ms() - pool_t0) * 1000.0);
        bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_INFO,
                         "shader_pool_init_time", __func__, pool->nworkers, (uint32_t)want_cache,
                         BS_NIB_FMT_U32, "dur_us", dur_us);
    }
    if (pool->nworkers == 0u) {
        core_shader_pool_destroy(pool);
        return NULL;
    }
    bs_lock_lock(&pool->lock);
    __atomic_store_n(&pool->max_active_workers, pool->nworkers, __ATOMIC_RELEASE);
    bs_lock_unlock(&pool->lock);
    return pool;
}

void core_shader_pool_apply_temper(core_shader_pool_t *pool,
                                   const bs_temper_profile_t *profile) {
    if (!pool || !profile) return;
    uint32_t non_eff = profile->super_cores + profile->perf_cores;
    if (non_eff == 0u) non_eff = profile->total_logical_cpus;
    uint32_t want = (non_eff > 1u) ? (non_eff - 1u) : 1u;
    if (want > CORE_MAX_COMPILE_WORKERS) want = CORE_MAX_COMPILE_WORKERS;
    bs_lock_lock(&pool->lock);
    if (pool->nworkers > 0u && want > pool->nworkers) want = pool->nworkers;
    if (want < 1u) want = 1u;
    __atomic_store_n(&pool->max_active_workers, want, __ATOMIC_RELEASE);
    uint32_t hw_tasks = pool->hw_max_mtl_comp_tasks ? pool->hw_max_mtl_comp_tasks : want;
    pool->max_mtl_comp_tasks = (want < hw_tasks) ? want : hw_tasks;
    __atomic_store_n(&pool->super_cores,
                     (profile->super_cores <= want) ? profile->super_cores : want,
                     __ATOMIC_RELEASE);
    bs_lock_unlock(&pool->lock);
    bs_waitword_wake_all(&pool->work_ww);
}

static void sh_pool_release_queues(core_shader_pool_t *pool, int destroy) {
    void (*qfn)(sh_ptr_q_t *, sh_item_free_fn_t)   = destroy ? sh_ptr_q_destroy : sh_ptr_q_clear;
    void (*vfn)(sh_ptr_vec_t *, sh_item_free_fn_t) = destroy ? sh_ptr_vec_destroy : sh_ptr_vec_clear;
    qfn(&pool->small_lib_q, sh_lib_job_free);
    for (uint32_t qi = 0u; qi < CORE_LARGE_LIB_QUEUES; qi++) qfn(&pool->large_lib_q[qi], sh_lib_job_free);
    qfn(&pool->pso_q,  sh_pso_job_free);
    qfn(&pool->mpso_q, sh_mesh_pso_job_free);
    qfn(&pool->cpso_q, sh_cpso_job_free);
    qfn(&pool->xpc_retry_q, sh_xpc_retry_item_free);
    vfn(&pool->wait_psos,  sh_pso_job_free);
    vfn(&pool->wait_mpsos, sh_mesh_pso_job_free);
    vfn(&pool->wait_cpsos, sh_cpso_job_free);
}

void core_shader_pool_shutdown(bs_core_shader_t *sh) {
    if (!sh || !sh->pool) return;
    core_shader_pool_t *pool = sh->pool;
    if (__atomic_exchange_n(&pool->shutdown_done, 1, __ATOMIC_ACQ_REL) != 0) return;

    @autoreleasepool {
        core_shader_pool_vt_flush_compiles(sh);
        bs_lock_lock(&pool->lock);
        pool->stop = 1;
        sh_pool_release_queues(pool, 0);
        bs_lock_unlock(&pool->lock);
        bs_waitword_wake_all(&pool->work_ww);
        core_shader_jobs_stop(sh);
        for (uint32_t i = 0u; i < pool->nworkers; i++) {
            bs_os_thread_join(pool->threads[i]);
            pool->threads[i] = NULL;
        }
        pool->nworkers = 0u;

        if (pool->pso_stats) {
            bs_core_shader_build_stats_t js;
            (void)bs_mem_zero(NULL, &js, sizeof(js));
            core_shader_jobs_fill_stats(sh->jobs, &js);
            bs_nibbler_fault(sh->nibbler, "core.shader", BS_NIB_LEVEL_INFO,
                             "pso_pool_summary", __func__, js.jobs_total, js.spec_hits,
                             BS_NIB_FMT_U16_PAIR, "air_dedup",
                             ((js.lib_air_loaded & 0xFFFFu) << 16) | (js.lib_dedup_hits & 0xFFFFu));
        }
        sh_flush_pool_cache_on_shutdown(pool);
        core_shader_slots_clear_compile_libs(sh->slots);
        (void)core_shader_pool_vt_drain_compiled(sh);
    }
}

void core_shader_pool_destroy(core_shader_pool_t *pool) {
    if (!pool) return;
    @autoreleasepool {
        if (pool->sh && !__atomic_load_n(&pool->shutdown_done, __ATOMIC_ACQUIRE) &&
            pool->nworkers > 0u) {
            core_shader_pool_shutdown(pool->sh);
        }
        core_shader_flusher_destroy(pool->flusher);
        pool->flusher = NULL;
        sh_pool_release_queues(pool, 1);
        if (pool->compiled_ring) {
            core_shader_ring_destroy(pool->compiled_ring);
            pool->compiled_ring = NULL;
        }
    }
    bs_mem_host_free(NULL, pool);
}
