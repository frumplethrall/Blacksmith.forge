/*
 * Blacksmith/forge/src/bs_forge_async.c
 * Multi-producer / multi-consumer P-core async worker pool for Forge subsystems.
 * Compiler-enforced opaque module: zero host-internal coupling, zero mutable globals.
 */
#include "bs_forge_async.h"
#include "bs_forge.h"
#include "bs_bellows_futex.h"
#include "bs_bellows_lock.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#define BS_FORGE_INLINE_JOB_MAX  256u
#define BS_FORGE_IDLE_RETIRE_MS  500u

typedef struct bs_forge_worker_arg {
    struct bs_forge_async *pool;
    uint32_t               slot;
} bs_forge_worker_arg_t;

typedef struct bs_forge_async_job {
    uint32_t target_subsys_id;
    uint32_t job_kind;
    uint32_t len;
    uint8_t  inline_buf[BS_FORGE_INLINE_JOB_MAX];
    void    *heap_buf; /* Used only if len > BS_FORGE_INLINE_JOB_MAX */
} bs_forge_async_job_t;

struct bs_forge_async {
    bs_mem_t                  *mem;
    bs_forge_async_dispatch_fn dispatch;
    void                      *dispatch_ctx;

    bs_lock_t              mtx;
    bs_waitword_t          work_ww;
    bs_waitword_t          space_ww;
    bs_waitword_t          idle_ww;
    bs_waitword_t          reclaim_ww;
    uint32_t               reclaiming_count;
    int                    sync_init;

    bs_forge_async_job_t  *ring;
    uint32_t               cap;
    uint32_t               head;
    uint32_t               tail;
    uint32_t               count;
    uint32_t               pending_total;
    int                    stop;

    uint32_t               min_workers;
    uint32_t               max_workers;
    uint32_t               super_cores;
    uint32_t               active_workers;
    uint32_t               peak_workers;
    uint32_t               idle_workers;
    uint8_t                worker_state[BS_FORGE_MAX_WORKERS]; /* 0=empty, 1=running, 2=exited_needs_join, 3=reclaiming */
    bs_forge_worker_arg_t  worker_args[BS_FORGE_MAX_WORKERS];
    bs_os_thread_t        *workers[BS_FORGE_MAX_WORKERS];

    uint64_t               jobs_submitted;
    uint64_t               jobs_completed;
    uint64_t               jobs_dropped;
};

static int async_work_pred(void *p) {
    const bs_forge_async_t *pool = (const bs_forge_async_t *)p;
    return (__atomic_load_n(&pool->count, __ATOMIC_ACQUIRE) > 0u ||
            __atomic_load_n(&pool->stop, __ATOMIC_ACQUIRE) != 0) ? 1 : 0;
}

static int async_space_pred(void *p) {
    const bs_forge_async_t *pool = (const bs_forge_async_t *)p;
    return (__atomic_load_n(&pool->count, __ATOMIC_ACQUIRE) < pool->cap ||
            __atomic_load_n(&pool->stop, __ATOMIC_ACQUIRE) != 0) ? 1 : 0;
}

static int async_idle_pred(void *p) {
    const bs_forge_async_t *pool = (const bs_forge_async_t *)p;
    return (__atomic_load_n(&pool->pending_total, __ATOMIC_ACQUIRE) == 0u ||
            __atomic_load_n(&pool->stop, __ATOMIC_ACQUIRE) != 0) ? 1 : 0;
}

static int async_reclaim_idle_pred(void *p) {
    const bs_forge_async_t *pool = (const bs_forge_async_t *)p;
    return (__atomic_load_n(&pool->reclaiming_count, __ATOMIC_ACQUIRE) == 0u) ? 1 : 0;
}

static void bs_forge_worker_main(void *arg) {
    bs_forge_worker_arg_t *wa = (bs_forge_worker_arg_t *)arg;
    bs_forge_async_t *pool    = wa->pool;
    uint32_t          slot    = wa->slot;
    /* Target Super cores (perflevel0) first, then scale burst slots onto Performance cores (still off Efficiency). */
    int rel_prio = (slot < pool->super_cores) ? 0 : -2;
    bs_os_thread_set_qos(BS_OS_QOS_USER_INITIATED, rel_prio);
    uint32_t wait_ms = (slot < pool->min_workers) ? BS_FUTEX_INFINITE : BS_FORGE_IDLE_RETIRE_MS;
    for (;;) {
        bs_forge_async_job_t job;
        bs_lock_lock(&pool->mtx);
        while (pool->count == 0u && !pool->stop) {
            pool->idle_workers++;
            bs_lock_unlock(&pool->mtx);
            int wrc = bs_waitword_wait(&pool->work_ww, async_work_pred, pool, wait_ms);
            bs_lock_lock(&pool->mtx);
            pool->idle_workers--;
            if (wrc == BS_FUTEX_TIMEOUT && slot >= pool->min_workers &&
                pool->count == 0u && !pool->stop) {
                (void)__atomic_sub_fetch(&pool->active_workers, 1u, __ATOMIC_ACQ_REL);
                pool->worker_state[slot] = 2u; /* exited, ready for join */
                bs_lock_unlock(&pool->mtx);
                return;
            }
        }
        if (pool->count == 0u && pool->stop) {
            (void)__atomic_sub_fetch(&pool->active_workers, 1u, __ATOMIC_ACQ_REL);
            pool->worker_state[slot] = 2u;
            bs_lock_unlock(&pool->mtx);
            break;
        }
        (void)bs_mem_copy(pool->mem, &job, sizeof(job), &pool->ring[pool->head], sizeof(job));
        pool->head = (pool->head + 1u) % pool->cap;
        __atomic_store_n(&pool->count, pool->count - 1u, __ATOMIC_RELEASE);
        bs_lock_unlock(&pool->mtx);
        bs_waitword_wake_one(&pool->space_ww);

        const void *payload = job.heap_buf ? job.heap_buf : (job.len > 0u ? (const void *)job.inline_buf : NULL);
        if (pool->dispatch) {
            pool->dispatch(pool->dispatch_ctx, job.target_subsys_id, job.job_kind, payload, job.len);
        }

        if (job.heap_buf) {
            bs_mem_host_free(pool->mem, job.heap_buf);
        }
        __atomic_fetch_add(&pool->jobs_completed, 1ull, __ATOMIC_RELAXED);

        if (__atomic_sub_fetch(&pool->pending_total, 1u, __ATOMIC_ACQ_REL) == 0u) {
            bs_waitword_wake_all(&pool->idle_ww);
        }
    }
}

static int bs_forge_spawn_worker(bs_forge_async_t *pool, int check_demand) {
    bs_lock_lock(&pool->mtx);
    if (pool->stop) {
        bs_lock_unlock(&pool->mtx);
        return BS_FORGE_ERR_INVALID;
    }
    if (check_demand) {
        uint32_t cur_cnt = __atomic_load_n(&pool->count, __ATOMIC_ACQUIRE);
        uint32_t cur_act = __atomic_load_n(&pool->active_workers, __ATOMIC_ACQUIRE);
        if (pool->idle_workers >= cur_cnt || cur_act >= pool->max_workers) {
            bs_lock_unlock(&pool->mtx);
            return BS_FORGE_OK;
        }
    }

    /* Prefer lowest-index slot (0..super_cores-1 fill Super cores before Performance spill slots). */
    int chosen = -1;
    for (uint32_t i = 0u; i < pool->max_workers; i++) {
        if (pool->worker_state[i] == 0u) {
            chosen = (int)i;
            break;
        }
    }

    int did_reclaim = 0;
    if (chosen < 0) {
        for (uint32_t i = 0u; i < pool->max_workers; i++) {
            if (pool->worker_state[i] == 2u) {
                bs_os_thread_t *to_join = pool->workers[i];
                pool->workers[i]        = NULL;
                pool->worker_state[i]   = 3u; /* reclaiming outside pool->mtx */
                __atomic_fetch_add(&pool->reclaiming_count, 1u, __ATOMIC_ACQ_REL);
                bs_lock_unlock(&pool->mtx);

                bs_os_thread_join(to_join);

                bs_lock_lock(&pool->mtx);
                did_reclaim = 1;
                chosen = (int)i;
                break;
            }
        }
    }

    if (chosen < 0) {
        bs_lock_unlock(&pool->mtx);
        return BS_FORGE_ERR_FULL;
    }

    uint32_t slot = (uint32_t)chosen;
    int rc = BS_FORGE_OK;
    int skip_spawn = 0;
    if (did_reclaim && check_demand && !pool->stop) {
        uint32_t cur_cnt = __atomic_load_n(&pool->count, __ATOMIC_ACQUIRE);
        uint32_t cur_act = __atomic_load_n(&pool->active_workers, __ATOMIC_ACQUIRE);
        if (pool->idle_workers >= cur_cnt || cur_act >= pool->max_workers) skip_spawn = 1;
    }
    if (pool->stop) {
        pool->worker_state[slot] = 0u;
        rc = BS_FORGE_ERR_INVALID;
    } else if (skip_spawn) {
        pool->worker_state[slot] = 0u;
    } else {
        pool->worker_args[slot].pool = pool;
        pool->worker_args[slot].slot = slot;
        pool->worker_state[slot]     = 1u;
        uint32_t act = __atomic_add_fetch(&pool->active_workers, 1u, __ATOMIC_ACQ_REL);
        pool->workers[slot] = bs_os_thread_spawn(bs_forge_worker_main,
                                                 &pool->worker_args[slot]);
        if (!pool->workers[slot]) {
            __atomic_sub_fetch(&pool->active_workers, 1u, __ATOMIC_ACQ_REL);
            pool->worker_state[slot] = 0u;
            rc = BS_FORGE_ERR_NOMEM;
        } else {
            uint32_t pk = __atomic_load_n(&pool->peak_workers, __ATOMIC_RELAXED);
            if (act > pk) {
                __atomic_store_n(&pool->peak_workers, act, __ATOMIC_RELEASE);
            }
        }
    }

    if (did_reclaim) {
        if (__atomic_sub_fetch(&pool->reclaiming_count, 1u, __ATOMIC_ACQ_REL) == 0u) {
            bs_waitword_wake_all(&pool->reclaim_ww);
        }
    }
    bs_lock_unlock(&pool->mtx);
    return rc;
}

bs_forge_async_t *bs_forge_async_create(uint32_t min_workers, uint32_t max_workers,
                                        uint32_t super_cores, uint32_t queue_cap,
                                        bs_forge_async_dispatch_fn dispatch,
                                        void *dispatch_ctx) {
    if (max_workers == 0u || max_workers > BS_FORGE_MAX_WORKERS || queue_cap == 0u || !dispatch) {
        return NULL;
    }
    if (min_workers == 0u) min_workers = 1u;
    if (min_workers > max_workers) min_workers = max_workers;

    bs_mem_t *mem = NULL;
    bs_forge_async_t *pool = (bs_forge_async_t *)bs_mem_host_calloc(mem, 1u, sizeof(*pool));
    if (!pool) return NULL;
    pool->mem = mem;

    pool->ring = (bs_forge_async_job_t *)bs_mem_host_calloc(mem, queue_cap, sizeof(bs_forge_async_job_t));
    if (!pool->ring) {
        bs_mem_host_free(mem, pool);
        return NULL;
    }
    pool->dispatch     = dispatch;
    pool->dispatch_ctx = dispatch_ctx;
    pool->cap          = queue_cap;
    pool->min_workers  = min_workers;
    pool->max_workers  = max_workers;
    pool->super_cores  = super_cores ? super_cores : max_workers;

    pool->mtx        = (bs_lock_t)BS_LOCK_INIT;
    pool->work_ww    = (bs_waitword_t)BS_WAITWORD_INIT;
    pool->space_ww   = (bs_waitword_t)BS_WAITWORD_INIT;
    pool->idle_ww    = (bs_waitword_t)BS_WAITWORD_INIT;
    pool->reclaim_ww = (bs_waitword_t)BS_WAITWORD_INIT;
    pool->sync_init  = 1;

    for (uint32_t i = 0u; i < min_workers; i++) {
        if (bs_forge_spawn_worker(pool, 0) != BS_FORGE_OK) {
            bs_forge_async_destroy(pool);
            return NULL;
        }
    }
    return pool;
}

void bs_forge_async_destroy(bs_forge_async_t *pool) {
    if (!pool) return;
    bs_mem_t *mem = pool->mem;
    if (!pool->sync_init) {
        bs_mem_host_free(mem, pool->ring);
        bs_mem_host_free(mem, pool);
        return;
    }

    bs_os_thread_t *to_join[BS_FORGE_MAX_WORKERS];
    uint32_t        join_cnt = 0u;

    bs_lock_lock(&pool->mtx);
    __atomic_store_n(&pool->stop, 1, __ATOMIC_RELEASE);
    for (uint32_t i = 0u; i < BS_FORGE_MAX_WORKERS; i++) {
        if (pool->worker_state[i] == 1u || pool->worker_state[i] == 2u) {
            to_join[join_cnt++]   = pool->workers[i];
            pool->workers[i]      = NULL;
            pool->worker_state[i] = 0u;
        }
    }
    bs_lock_unlock(&pool->mtx);
    bs_waitword_wake_all(&pool->work_ww);
    bs_waitword_wake_all(&pool->space_ww);
    bs_waitword_wake_all(&pool->idle_ww);

    for (uint32_t i = 0u; i < join_cnt; i++) {
        bs_os_thread_join(to_join[i]);
    }
    (void)bs_waitword_wait(&pool->reclaim_ww, async_reclaim_idle_pred, pool, BS_FUTEX_INFINITE);
    /* Barrier: ensure the last reclaimer has finished wake_all + unlock before freeing pool. */
    bs_lock_lock(&pool->mtx);
    bs_lock_unlock(&pool->mtx);
    __atomic_store_n(&pool->active_workers, 0u, __ATOMIC_RELEASE);

    /* Free any unconsumed heap buffers */
    while (pool->count > 0u) {
        bs_forge_async_job_t *j = &pool->ring[pool->head];
        if (j->heap_buf) bs_mem_host_free(mem, j->heap_buf);
        pool->head = (pool->head + 1u) % pool->cap;
        pool->count--;
    }

    bs_mem_host_free(mem, pool->ring);
    pool->ring = NULL;
    pool->sync_init = 0;
    bs_mem_host_free(mem, pool);
}

int bs_forge_async_enqueue(bs_forge_async_t *pool, uint32_t target_subsys_id,
                           uint32_t job_kind, const void *data, uint32_t len) {
    if (!pool || !pool->sync_init || (len > 0u && !data)) return BS_FORGE_ERR_INVALID;

    bs_forge_async_job_t job;
    (void)bs_mem_zero(pool->mem, &job, sizeof(job));
    job.target_subsys_id = target_subsys_id;
    job.job_kind         = job_kind;
    job.len              = len;
    if (len > 0u && data) {
        if (len <= BS_FORGE_INLINE_JOB_MAX) {
            (void)bs_mem_copy(pool->mem, job.inline_buf, sizeof(job.inline_buf), data, len);
        } else {
            job.heap_buf = bs_mem_host_alloc(pool->mem, len, 16u);
            if (!job.heap_buf) {
                __atomic_fetch_add(&pool->jobs_dropped, 1ull, __ATOMIC_RELAXED);
                return BS_FORGE_ERR_NOMEM;
            }
            (void)bs_mem_copy(pool->mem, job.heap_buf, len, data, len);
        }
    }

    bs_lock_lock(&pool->mtx);
    while (pool->count == pool->cap && !pool->stop) {
        bs_lock_unlock(&pool->mtx);
        (void)bs_waitword_wait(&pool->space_ww, async_space_pred, pool, BS_FUTEX_INFINITE);
        bs_lock_lock(&pool->mtx);
    }
    if (pool->stop) {
        bs_lock_unlock(&pool->mtx);
        if (job.heap_buf) bs_mem_host_free(pool->mem, job.heap_buf);
        __atomic_fetch_add(&pool->jobs_dropped, 1ull, __ATOMIC_RELAXED);
        return BS_FORGE_ERR_INVALID;
    }
    (void)bs_mem_copy(pool->mem, &pool->ring[pool->tail], sizeof(job), &job, sizeof(job));
    pool->tail = (pool->tail + 1u) % pool->cap;
    __atomic_fetch_add(&pool->pending_total, 1u, __ATOMIC_RELEASE);
    uint32_t new_cnt = pool->count + 1u;
    __atomic_store_n(&pool->count, new_cnt, __ATOMIC_RELEASE);
    uint32_t cur_act = __atomic_load_n(&pool->active_workers, __ATOMIC_ACQUIRE);
    int need_spawn = (pool->idle_workers < new_cnt && cur_act < pool->max_workers);
    bs_lock_unlock(&pool->mtx);
    bs_waitword_wake_one(&pool->work_ww);
    if (need_spawn) {
        (void)bs_forge_spawn_worker(pool, 1);
    }

    __atomic_fetch_add(&pool->jobs_submitted, 1ull, __ATOMIC_RELAXED);
    return BS_FORGE_OK;
}

void bs_forge_async_flush(bs_forge_async_t *pool) {
    if (!pool || !pool->sync_init) return;
    (void)bs_waitword_wait(&pool->idle_ww, async_idle_pred, pool, BS_FUTEX_INFINITE);
}

void bs_forge_async_get_stats(const bs_forge_async_t *pool, bs_forge_async_stats_t *out) {
    if (!out) return;
    (void)bs_mem_zero(pool ? pool->mem : NULL, out, sizeof(*out));
    if (!pool) return;
    out->jobs_submitted = __atomic_load_n(&pool->jobs_submitted, __ATOMIC_RELAXED);
    out->jobs_completed = __atomic_load_n(&pool->jobs_completed, __ATOMIC_RELAXED);
    out->jobs_dropped   = __atomic_load_n(&pool->jobs_dropped, __ATOMIC_RELAXED);
    out->workers_active = __atomic_load_n(&pool->active_workers, __ATOMIC_ACQUIRE);
    out->workers_peak   = __atomic_load_n(&pool->peak_workers, __ATOMIC_ACQUIRE);
    out->workers_max    = pool->max_workers;
}
