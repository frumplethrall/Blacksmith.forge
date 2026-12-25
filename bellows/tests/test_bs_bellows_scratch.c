/*
 * Blacksmith/bellows/tests/test_bs_bellows_scratch.c
 * Real-boundary concurrency and lifecycle tests for Bellows bs_scratch_pool_t.
 */
#include "bs_bellows_futex.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_mem_scratch.h"
#include "bs_bellows_os.h"

#include <stdatomic.h>
#include <stdio.h>

typedef struct race_worker_ctx {
    bs_scratch_pool_t *pool;
    bs_waitword_t     *go_ww;
    _Atomic uint32_t  *ready_cnt;
    _Atomic uint32_t  *go_flag;
    uint32_t           seed;
} race_worker_ctx_t;

static int pred_go_flag(void *arg) {
    const _Atomic uint32_t *f = (const _Atomic uint32_t *)arg;
    return atomic_load_explicit(f, memory_order_acquire) != 0u;
}

static void race_worker_fn(void *arg) {
    race_worker_ctx_t *c = (race_worker_ctx_t *)arg;
    uint8_t *p = (uint8_t *)bs_scratch_pool_alloc(c->pool, 1024u, 16u);
    if (p) p[0] = (uint8_t)(c->seed & 0xFFu);
    atomic_fetch_add_explicit(c->ready_cnt, 1u, memory_order_release);
    (void)bs_waitword_wait(c->go_ww, pred_go_flag, c->go_flag, BS_FUTEX_INFINITE);
    /* All allocs done; exit immediately so scratch_tls_dtor races with destroy. */
}

static int test_concurrent_exit_vs_destroy(void) {
    for (uint32_t round = 0u; round < 96u; round++) {
        bs_scratch_pool_t *pool = bs_scratch_pool_create();
        if (!pool) {
            fprintf(stderr, "[FAIL] T1: create failed at round %u\n", round);
            return 1;
        }
        bs_waitword_t go_ww = BS_WAITWORD_INIT;
        _Atomic uint32_t ready = 0u, go = 0u;
        bs_os_thread_t *ths[8];
        race_worker_ctx_t ctxs[8];
        for (uint32_t i = 0u; i < 8u; i++) {
            ctxs[i].pool = pool;
            ctxs[i].go_ww = &go_ww;
            ctxs[i].ready_cnt = &ready;
            ctxs[i].go_flag = &go;
            ctxs[i].seed = round * 8u + i;
            ths[i] = bs_os_thread_spawn(race_worker_fn, &ctxs[i]);
            if (!ths[i]) return 1;
        }
        while (atomic_load_explicit(&ready, memory_order_acquire) < 8u) {
            bs_os_thread_yield();
        }
        atomic_store_explicit(&go, 1u, memory_order_release);
        bs_waitword_wake_all(&go_ww);
        /* Sweep micro-delays so destroy lands while workers are inside scratch_tls_dtor. */
        uint64_t wait_ns = (uint64_t)(round & 31u) * 2000ull;
        uint64_t t0 = bs_os_uptime_ns();
        while ((bs_os_uptime_ns() - t0) < wait_ns) {}
        bs_scratch_pool_destroy(pool);
        for (uint32_t i = 0u; i < 8u; i++) bs_os_thread_join(ths[i]);
    }
    printf("[PASS] T1_SCRATCH_CONCURRENT_EXIT_DESTROY\n");
    return 0;
}

typedef struct key_worker_ctx {
    bs_scratch_pool_t *pool;
    int                ok;
} key_worker_ctx_t;

static void key_worker_fn(void *arg) {
    key_worker_ctx_t *c = (key_worker_ctx_t *)arg;
    void *p = bs_scratch_pool_alloc(c->pool, 256u, 16u);
    c->ok = (p != NULL) ? 1 : 0;
}

static int test_key_recycle_past_512_limit(void) {
    /* Exceeds Darwin 512 pthread_key_t cap; leaking keys fails before round 512. */
    for (uint32_t i = 0u; i < 600u; i++) {
        bs_scratch_pool_t *pool = bs_scratch_pool_create();
        if (!pool) {
            fprintf(stderr, "[FAIL] T2: create failed at round %u\n", i);
            return 1;
        }
        key_worker_ctx_t kw = { pool, 0 };
        bs_os_thread_t *th = bs_os_thread_spawn(key_worker_fn, &kw);
        if (!th) return 1;
        bs_os_thread_join(th);
        bs_scratch_pool_destroy(pool);
        if (!kw.ok) {
            fprintf(stderr, "[FAIL] T2: alloc failed (pthread_key exhaustion?) at round %u\n", i);
            return 1;
        }
    }
    printf("[PASS] T2_SCRATCH_KEY_RECYCLE_600\n");
    return 0;
}

typedef struct persist_ctx {
    bs_scratch_pool_t *pool;
    bs_waitword_t      ww;
    _Atomic uint32_t   ready;
    _Atomic uint32_t   allow_exit;
} persist_ctx_t;

static int pred_allow_exit(void *arg) {
    persist_ctx_t *c = (persist_ctx_t *)arg;
    return atomic_load_explicit(&c->allow_exit, memory_order_acquire) != 0u;
}

static void persist_worker_fn(void *arg) {
    persist_ctx_t *c = (persist_ctx_t *)arg;
    (void)bs_scratch_pool_alloc(c->pool, 512u, 16u);
    atomic_store_explicit(&c->ready, 1u, memory_order_release);
    (void)bs_waitword_wait(&c->ww, pred_allow_exit, c, BS_FUTEX_INFINITE);
}

static int test_destroy_before_persistent_thread_exit(void) {
    for (uint32_t r = 0u; r < 16u; r++) {
        bs_scratch_pool_t *pool = bs_scratch_pool_create();
        if (!pool) return 1;
        persist_ctx_t pc;
        (void)bs_mem_zero(NULL, &pc, sizeof(pc));
        pc.pool = pool;
        bs_os_thread_t *th = bs_os_thread_spawn(persist_worker_fn, &pc);
        if (!th) {
            bs_scratch_pool_destroy(pool);
            return 1;
        }
        while (atomic_load_explicit(&pc.ready, memory_order_acquire) == 0u) {
            bs_os_thread_yield();
        }
        /* Destroy pool while worker is still alive, then let worker exit and run dtor */
        bs_scratch_pool_destroy(pool);
        atomic_store_explicit(&pc.allow_exit, 1u, memory_order_release);
        bs_waitword_wake_one(&pc.ww);
        bs_os_thread_join(th);
    }
    printf("[PASS] T3_SCRATCH_DESTROY_BEFORE_WORKER_EXIT\n");
    return 0;
}

int main(void) {
    int fails = 0;
    fails += test_concurrent_exit_vs_destroy();
    fails += test_key_recycle_past_512_limit();
    fails += test_destroy_before_persistent_thread_exit();
    printf("BS_BELLOWS_SCRATCH: fails=%d\n", fails);
    return fails ? 1 : 0;
}
