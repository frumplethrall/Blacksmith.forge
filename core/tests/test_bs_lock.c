/*
 * Blacksmith/core/tests/test_bs_lock.c
 * Contract & stress verification for Layer-0 pure-C23 bs_lock_t (os_unfair_lock).
 */
#include "bs_bellows_lock.h"
#include "bs_bellows_mem_ops.h"

#include <pthread.h>
#include <pthread/qos.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

static uint64_t mono_us(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000ull;
}

typedef struct lock_stress_ctx {
    bs_lock_t    *lock;
    _Atomic int  *go;
    uint32_t      iters;
    uint64_t     *a;
    uint64_t     *b;
    int          *torn;
} lock_stress_ctx_t;

static void *stress_worker(void *arg) {
    lock_stress_ctx_t *c = (lock_stress_ctx_t *)arg;
    while (!atomic_load_explicit(c->go, memory_order_acquire)) {}
    for (uint32_t i = 0u; i < c->iters; i++) {
        bs_lock_lock(c->lock);
        uint64_t va = *c->a;
        uint64_t vb = *c->b;
        if (va != vb) *c->torn = 1;
        *c->a = va + 1ull;
        *c->b = vb + 1ull;
        bs_lock_unlock(c->lock);
    }
    return NULL;
}

typedef struct trylock_ctx {
    bs_lock_t   *lock;
    _Atomic int  held;
    _Atomic int  release;
} trylock_ctx_t;

static void *trylock_holder(void *arg) {
    trylock_ctx_t *tc = (trylock_ctx_t *)arg;
    bs_lock_lock(tc->lock);
    atomic_store_explicit(&tc->held, 1, memory_order_release);
    while (!atomic_load_explicit(&tc->release, memory_order_acquire)) {
        struct timespec ts = { 0, 100000 };
        nanosleep(&ts, NULL);
    }
    bs_lock_unlock(tc->lock);
    return NULL;
}

typedef struct {
    bs_rwlock_t *rw;
    _Atomic int *go;
    int          is_writer;
    uint32_t     iters;
    uint64_t    *a;
    uint64_t    *b;
    _Atomic int *torn;
} rwlock_stress_ctx_t;

static void *rw_stress_worker(void *arg) {
    rwlock_stress_ctx_t *c = (rwlock_stress_ctx_t *)arg;
    while (!atomic_load_explicit(c->go, memory_order_acquire)) {}
    for (uint32_t i = 0u; i < c->iters; i++) {
        if (c->is_writer) {
            bs_rwlock_wrlock(c->rw);
            (*c->a)++;
            (*c->b)++;
            bs_rwlock_unlock(c->rw);
        } else {
            bs_rwlock_rdlock(c->rw);
            if (*c->a != *c->b) atomic_store_explicit(c->torn, 1, memory_order_relaxed);
            bs_rwlock_unlock(c->rw);
        }
    }
    return NULL;
}

int main(void) {
    int fails = 0;

    /* T1: NULL safety, zero-init, and cross-thread trylock exclusion */
    {
        bs_lock_lock(NULL);
        bs_lock_unlock(NULL);
        int null_try = bs_lock_trylock(NULL);

        bs_lock_t l = BS_LOCK_INIT;
        int ok1 = bs_lock_trylock(&l);
        bs_lock_unlock(&l);

        bs_lock_t *heap_l = (bs_lock_t *)bs_mem_host_calloc(NULL, 1u, sizeof(bs_lock_t));
        int ok2 = (heap_l != NULL) && bs_lock_trylock(heap_l);
        if (heap_l) {
            if (ok2) bs_lock_unlock(heap_l);
            bs_mem_host_free(NULL, heap_l);
        }

        trylock_ctx_t tc = { &l, 0, 0 };
        pthread_t th;
        pthread_create(&th, NULL, trylock_holder, &tc);
        while (!atomic_load_explicit(&tc.held, memory_order_acquire)) {}
        int busy_try = bs_lock_trylock(&l);
        atomic_store_explicit(&tc.release, 1, memory_order_release);
        pthread_join(th, NULL);
        int after_try = bs_lock_trylock(&l);
        if (after_try) bs_lock_unlock(&l);

        if (null_try != 0 || ok1 != 1 || ok2 != 1 || busy_try != 0 || after_try != 1) {
            fprintf(stderr, "[FAIL] T1_API_AND_TRYLOCK: null=%d ok1=%d ok2=%d busy=%d after=%d\n",
                    null_try, ok1, ok2, busy_try, after_try);
            fails++;
        } else {
            printf("[PASS] T1_API_AND_TRYLOCK: 4-byte zero-init, NULL guards, trylock exact\n");
        }
    }

    /* T2: 8-thread x 100,000 mutual-exclusion invariant stress (800,000 total) */
    {
        bs_lock_t l = BS_LOCK_INIT;
        _Atomic int go = 0;
        uint64_t a = 0ull, b = 0ull;
        int torn = 0;
        pthread_t th[8];
        lock_stress_ctx_t ctx[8];
        for (int i = 0; i < 8; i++) {
            ctx[i] = (lock_stress_ctx_t){ &l, &go, 100000u, &a, &b, &torn };
            pthread_create(&th[i], NULL, stress_worker, &ctx[i]);
        }
        uint64_t t0 = mono_us();
        atomic_store_explicit(&go, 1, memory_order_release);
        for (int i = 0; i < 8; i++) pthread_join(th[i], NULL);
        uint64_t dt = mono_us() - t0;
        if (torn || a != 800000ull || b != 800000ull) {
            fprintf(stderr, "[FAIL] T2_8THREAD_MUTEX_STRESS: torn=%d a=%llu b=%llu\n",
                    torn, (unsigned long long)a, (unsigned long long)b);
            fails++;
        } else {
            printf("[PASS] T2_8THREAD_MUTEX_STRESS: 800000 locked pairs, 0 torn reads (%lluus, %.1f ns/op)\n",
                   (unsigned long long)dt, (double)dt * 1000.0 / 800000.0);
        }
    }

    /* T3: Uncontended fast-path latency (< 5 ms for 100k lock+unlock pairs) */
    {
        bs_lock_t l = BS_LOCK_INIT;
        uint64_t t0 = mono_us();
        for (uint32_t i = 0u; i < 100000u; i++) {
            bs_lock_lock(&l);
            bs_lock_unlock(&l);
        }
        uint64_t dt = mono_us() - t0;
        if (dt >= 5000ull) {
            fprintf(stderr, "[FAIL] T3_UNCONTENDED_FASTPATH: 100k ops took %lluus (>= 5000us)\n",
                    (unsigned long long)dt);
            fails++;
        } else {
            printf("[PASS] T3_UNCONTENDED_FASTPATH: 100k lock+unlock in %lluus (%.2f ns/op)\n",
                   (unsigned long long)dt, (double)dt * 1000.0 / 100000.0);
        }
    }

    /* T4: Opaque bs_rwlock_t NULL guards + 4-reader / 2-writer stress */
    {
        bs_rwlock_rdlock(NULL);
        bs_rwlock_wrlock(NULL);
        bs_rwlock_unlock(NULL);
        bs_rwlock_destroy(NULL);

        bs_rwlock_t *rw = bs_rwlock_create(NULL);
        if (!rw) {
            fprintf(stderr, "[FAIL] T4_RWLOCK_CREATE: returned NULL\n");
            fails++;
        } else {
            _Atomic int go = 0;
            _Atomic int torn = 0;
            uint64_t a = 0ull, b = 0ull;
            pthread_t th[6];
            rwlock_stress_ctx_t ctx[6];
            for (int i = 0; i < 6; i++) {
                ctx[i] = (rwlock_stress_ctx_t){ rw, &go, (i < 2) ? 1 : 0, 50000u, &a, &b, &torn };
                pthread_create(&th[i], NULL, rw_stress_worker, &ctx[i]);
            }
            atomic_store_explicit(&go, 1, memory_order_release);
            for (int i = 0; i < 6; i++) pthread_join(th[i], NULL);
            bs_rwlock_destroy(rw);
            if (atomic_load(&torn) != 0 || a != 100000ull || b != 100000ull) {
                fprintf(stderr, "[FAIL] T4_RWLOCK_STRESS: torn=%d a=%llu b=%llu\n",
                        atomic_load(&torn), (unsigned long long)a, (unsigned long long)b);
                fails++;
            } else {
                printf("[PASS] T4_RWLOCK_API_AND_STRESS: NULL guards + 4R/2W 100000 writes, 0 torn reads\n");
            }
        }
    }

    printf("BS_LOCK_SUMMARY: fails=%d\n", fails);
    return (fails == 0) ? 0 : 1;
}
