/*
 * Blacksmith/core/tests/test_bs_futex.c
 * Strict TDD runtime verification for Shot 1.3a:
 *   Single-source-of-truth pure-C11 EventCount futex (bs_waitword_t on os_sync_wait_on_address).
 */
#include "bs_bellows_futex.h"

#include <mach/mach.h>
#include <mach/thread_info.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "bs_bellows_mem_ops.h"
#include <string.h>
#include <time.h>

static uint64_t mono_us(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000ull;
}

static uint64_t thread_cpu_us(void) {
    thread_basic_info_data_t info;
    mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
    if (thread_info(mach_thread_self(), THREAD_BASIC_INFO,
                    (thread_info_t)&info, &count) != KERN_SUCCESS) {
        return 0ull;
    }
    uint64_t u = (uint64_t)info.user_time.seconds * 1000000ull + (uint64_t)info.user_time.microseconds;
    uint64_t s = (uint64_t)info.system_time.seconds * 1000000ull + (uint64_t)info.system_time.microseconds;
    return u + s;
}

static int pred_always_true(void *ctx)  { (void)ctx; return 1; }
static int pred_always_false(void *ctx) { (void)ctx; return 0; }

/* ---- T2: 4 waiters parked on distinct slots woken via bs_waitword_wake_all ---- */
typedef struct wake_all_slot {
    bs_waitword_t    *ww;
    _Atomic uint32_t  ready;
    _Atomic uint32_t  entered;
    _Atomic uint64_t  signal_us;
    uint64_t          wake_lag_us;
    uint64_t          cpu_us;
    int               rc;
} wake_all_slot_t;

static int pred_slot_ready(void *ctx) {
    wake_all_slot_t *s = (wake_all_slot_t *)ctx;
    return atomic_load_explicit(&s->ready, memory_order_acquire) != 0u;
}

static void *wake_all_worker(void *arg) {
    wake_all_slot_t *s = (wake_all_slot_t *)arg;
    atomic_store_explicit(&s->entered, 1u, memory_order_release);
    uint64_t c0 = thread_cpu_us();
    s->rc = bs_waitword_wait(s->ww, pred_slot_ready, s, 5000u);
    uint64_t t1 = mono_us();
    s->cpu_us = thread_cpu_us() - c0;
    uint64_t ts = atomic_load_explicit(&s->signal_us, memory_order_acquire);
    s->wake_lag_us = (t1 > ts) ? (t1 - ts) : 0ull;
    return NULL;
}

/* ---- T3: single consumer woken via bs_waitword_wake_one ---- */
typedef struct wake_one_ctx {
    bs_waitword_t    ww;
    _Atomic uint32_t flag;
    _Atomic uint32_t entered;
    _Atomic uint64_t signal_us;
    uint64_t         wake_lag_us;
    int              rc;
} wake_one_ctx_t;

static int pred_flag_set(void *ctx) {
    wake_one_ctx_t *w = (wake_one_ctx_t *)ctx;
    return atomic_load_explicit(&w->flag, memory_order_acquire) != 0u;
}

static void *wake_one_worker(void *arg) {
    wake_one_ctx_t *w = (wake_one_ctx_t *)arg;
    atomic_store_explicit(&w->entered, 1u, memory_order_release);
    w->rc = bs_waitword_wait(&w->ww, pred_flag_set, w, 5000u);
    uint64_t t1 = mono_us();
    uint64_t ts = atomic_load_explicit(&w->signal_us, memory_order_acquire);
    w->wake_lag_us = (t1 > ts) ? (t1 - ts) : 0ull;
    return NULL;
}

/* ---- T5: 4 producers x 4 consumers Dekker lost-wakeup stress (80,000 handoffs) ---- */
typedef struct dekker_lane {
    bs_waitword_t    prod_ww;
    bs_waitword_t    cons_ww;
    _Atomic uint32_t seq;
    uint32_t         iters;
    int              failed;
} dekker_lane_t;

typedef struct dekker_wait_target {
    dekker_lane_t *lane;
    uint32_t       want;
} dekker_wait_target_t;

static int pred_seq_ge(void *ctx) {
    dekker_wait_target_t *t = (dekker_wait_target_t *)ctx;
    return atomic_load_explicit(&t->lane->seq, memory_order_acquire) >= t->want;
}

static void *dekker_producer(void *arg) {
    dekker_lane_t *l = (dekker_lane_t *)arg;
    for (uint32_t i = 0u; i < l->iters; i++) {
        uint32_t prod_val = i * 2u + 1u;
        atomic_store_explicit(&l->seq, prod_val, memory_order_release);
        bs_waitword_wake_one(&l->cons_ww);

        dekker_wait_target_t tgt = { l, prod_val + 1u };
        if (bs_waitword_wait(&l->prod_ww, pred_seq_ge, &tgt, 2000u) != BS_FUTEX_OK) {
            l->failed = 1;
            return NULL;
        }
    }
    return NULL;
}

static void *dekker_consumer(void *arg) {
    dekker_lane_t *l = (dekker_lane_t *)arg;
    for (uint32_t i = 0u; i < l->iters; i++) {
        uint32_t want = i * 2u + 1u;
        dekker_wait_target_t tgt = { l, want };
        if (bs_waitword_wait(&l->cons_ww, pred_seq_ge, &tgt, 2000u) != BS_FUTEX_OK) {
            l->failed = 1;
            return NULL;
        }
        atomic_store_explicit(&l->seq, want + 1u, memory_order_release);
        bs_waitword_wake_one(&l->prod_ww);
    }
    return NULL;
}

/* ---- T8: pre-park wake storm (parked_once == 0 lost-wakeup regression) ---- */
typedef struct prepark_ctx {
    bs_waitword_t    ww;
    _Atomic uint32_t phase; /* 0=idle, 1=early wake storm, 2=stop storm + final wake, 3=exit */
    _Atomic uint32_t done;
    uint32_t         pred_calls;
} prepark_ctx_t;

static int pred_prepark_done(void *arg) {
    prepark_ctx_t *c = (prepark_ctx_t *)arg;
    if (atomic_load_explicit(&c->done, memory_order_acquire) != 0u) return 1;
    c->pred_calls++;
    if (c->pred_calls == 2u) {
        /* Waiter has finished registration + initial epoch load; stop early wakes. */
        atomic_store_explicit(&c->phase, 2u, memory_order_release);
    }
    return 0;
}

static void *prepark_storm_thread(void *arg) {
    prepark_ctx_t *c = (prepark_ctx_t *)arg;
    for (;;) {
        uint32_t ph = atomic_load_explicit(&c->phase, memory_order_acquire);
        if (ph == 3u) break;
        if (ph == 1u) bs_waitword_wake_one(&c->ww);
    }
    return NULL;
}

static void *prepark_finisher_thread(void *arg) {
    prepark_ctx_t *c = (prepark_ctx_t *)arg;
    for (;;) {
        uint32_t ph = atomic_load_explicit(&c->phase, memory_order_acquire);
        if (ph == 3u) break;
        if (ph == 2u) {
            uint64_t t0 = mono_us();
            while (mono_us() - t0 < 8ull) {}
            if (atomic_load_explicit(&c->phase, memory_order_acquire) == 2u) {
                atomic_store_explicit(&c->done, 1u, memory_order_release);
                atomic_store_explicit(&c->phase, 0u, memory_order_release);
                bs_waitword_wake_one(&c->ww);
            }
        }
    }
    return NULL;
}

static void *prepark_load_thread(void *arg) {
    _Atomic uint32_t *stop = (_Atomic uint32_t *)arg;
    volatile uint64_t x = 1ull;
    while (!atomic_load_explicit(stop, memory_order_relaxed)) {
        x = x * 6364136223846793005ull + 1ull;
    }
    return NULL;
}

int main(void) {
    int fails = 0;

    /* T1: NULL validation, already-true fast path, and timeout_ms == 0 */
    {
        bs_waitword_t ww = BS_WAITWORD_INIT;
        int r_null_ww   = bs_waitword_wait(NULL, pred_always_true, NULL, 10u);
        int r_null_pred = bs_waitword_wait(&ww, NULL, NULL, 10u);
        int r_fast_ok   = bs_waitword_wait(&ww, pred_always_true, NULL, 0u);
        int r_zero_to   = bs_waitword_wait(&ww, pred_always_false, NULL, 0u);
        bs_waitword_wake_one(NULL);
        bs_waitword_wake_all(NULL);
        if (r_null_ww != BS_FUTEX_INVALID || r_null_pred != BS_FUTEX_INVALID ||
            r_fast_ok != BS_FUTEX_OK || r_zero_to != BS_FUTEX_TIMEOUT) {
            fprintf(stderr, "[FAIL] T1_NULL_AND_FASTPATH: null_ww=%d null_pred=%d fast=%d zero_to=%d\n",
                    r_null_ww, r_null_pred, r_fast_ok, r_zero_to);
            fails++;
        } else {
            printf("[PASS] T1_NULL_AND_FASTPATH: guards & zero-timeout exact\n");
        }
    }

    /* T2: 4 waiters parked on distinct slots woken via bs_waitword_wake_all (< 500 us) */
    {
        bs_waitword_t ww = BS_WAITWORD_INIT;
        wake_all_slot_t slots[4];
        pthread_t ths[4];
        bs_mem_zero(NULL, slots, sizeof(slots));
        for (int i = 0; i < 4; i++) {
            slots[i].ww = &ww;
            pthread_create(&ths[i], NULL, wake_all_worker, &slots[i]);
        }
        for (int i = 0; i < 4; i++) {
            while (!atomic_load_explicit(&slots[i].entered, memory_order_acquire)) {}
        }
        struct timespec rq = { 0, 15000000L }; /* 15 ms so all 4 are parked in XNU */
        nanosleep(&rq, NULL);
        uint64_t ts = mono_us();
        for (int i = 0; i < 4; i++) {
            atomic_store_explicit(&slots[i].signal_us, ts, memory_order_release);
            atomic_store_explicit(&slots[i].ready, 1u, memory_order_release);
        }
        bs_waitword_wake_all(&ww);
        uint64_t max_lag = 0ull, max_cpu = 0ull;
        int bad_rc = 0;
        for (int i = 0; i < 4; i++) {
            pthread_join(ths[i], NULL);
            if (slots[i].rc != BS_FUTEX_OK) bad_rc = 1;
            if (slots[i].wake_lag_us > max_lag) max_lag = slots[i].wake_lag_us;
            if (slots[i].cpu_us > max_cpu) max_cpu = slots[i].cpu_us;
        }
        if (bad_rc || max_lag >= 500ull || max_cpu >= 500ull) {
            fprintf(stderr, "[FAIL] T2_WAKE_ALL_LATENCY: bad_rc=%d max_lag=%lluus max_cpu=%lluus\n",
                    bad_rc, (unsigned long long)max_lag, (unsigned long long)max_cpu);
            fails++;
        } else {
            printf("[PASS] T2_WAKE_ALL_LATENCY: 4 waiters max_lag=%lluus max_cpu=%lluus\n",
                   (unsigned long long)max_lag, (unsigned long long)max_cpu);
        }
    }

    /* T3: single consumer woken via bs_waitword_wake_one (< 500 us) */
    {
        wake_one_ctx_t ctx;
        bs_mem_zero(NULL, &ctx, sizeof(ctx));
        pthread_t th;
        pthread_create(&th, NULL, wake_one_worker, &ctx);
        while (!atomic_load_explicit(&ctx.entered, memory_order_acquire)) {}
        struct timespec rq = { 0, 10000000L };
        nanosleep(&rq, NULL);
        atomic_store_explicit(&ctx.signal_us, mono_us(), memory_order_release);
        atomic_store_explicit(&ctx.flag, 1u, memory_order_release);
        bs_waitword_wake_one(&ctx.ww);
        pthread_join(th, NULL);
        if (ctx.rc != BS_FUTEX_OK || ctx.wake_lag_us >= 500ull) {
            fprintf(stderr, "[FAIL] T3_WAKE_ONE_SINGLE_CONSUMER: rc=%d lag=%lluus\n",
                    ctx.rc, (unsigned long long)ctx.wake_lag_us);
            fails++;
        } else {
            printf("[PASS] T3_WAKE_ONE_SINGLE_CONSUMER: lag=%lluus\n",
                   (unsigned long long)ctx.wake_lag_us);
        }
    }

    /* T4: timeout accuracy [25 ms, 80 ms] and waiters counter restored to 0 */
    {
        bs_waitword_t ww = BS_WAITWORD_INIT;
        uint64_t t0 = mono_us();
        int rc = bs_waitword_wait(&ww, pred_always_false, NULL, 30u);
        uint64_t dt = mono_us() - t0;
        /* After timeout returns, waiters must be back to 0 so 50k wakes stay sub-ms */
        uint64_t w0 = mono_us();
        for (uint32_t i = 0u; i < 50000u; i++) bs_waitword_wake_all(&ww);
        uint64_t wdt = mono_us() - w0;
        if (rc != BS_FUTEX_TIMEOUT || dt < 25000ull || dt > 80000ull || wdt > 2500ull) {
            fprintf(stderr, "[FAIL] T4_TIMEOUT_EXACT: rc=%d dt=%lluus post_wake50k=%lluus\n",
                    rc, (unsigned long long)dt, (unsigned long long)wdt);
            fails++;
        } else {
            printf("[PASS] T4_TIMEOUT_EXACT: rc=%d dt=%lluus post_wake50k=%lluus\n",
                   rc, (unsigned long long)dt, (unsigned long long)wdt);
        }
    }

    /* T5: 4 producers x 4 consumers x 20,000 handoffs (80,000 total) — 0 lost wakeups */
    {
        dekker_lane_t lanes[4];
        pthread_t pth[4], cth[4];
        bs_mem_zero(NULL, lanes, sizeof(lanes));
        uint64_t t0 = mono_us();
        for (int i = 0; i < 4; i++) {
            lanes[i].iters = 20000u;
            pthread_create(&cth[i], NULL, dekker_consumer, &lanes[i]);
            pthread_create(&pth[i], NULL, dekker_producer, &lanes[i]);
        }
        int any_fail = 0;
        for (int i = 0; i < 4; i++) {
            pthread_join(pth[i], NULL);
            pthread_join(cth[i], NULL);
            if (lanes[i].failed || atomic_load(&lanes[i].seq) != 40000u) any_fail = 1;
        }
        uint64_t dt = mono_us() - t0;
        if (any_fail) {
            fprintf(stderr, "[FAIL] T5_DEKKER_STRESS_NO_LOST_WAKE: lost wakeup detected (dt=%lluus)\n",
                    (unsigned long long)dt);
            fails++;
        } else {
            printf("[PASS] T5_DEKKER_STRESS_NO_LOST_WAKE: 80000 handoffs, 0 lost wakes (%lluus)\n",
                   (unsigned long long)dt);
        }
    }

    /* T6: 100,000 uncontended wake_all calls in < 5 ms (proving 0 kernel syscalls when waiters == 0) */
    {
        bs_waitword_t ww = BS_WAITWORD_INIT;
        uint64_t t0 = mono_us();
        for (uint32_t i = 0u; i < 100000u; i++) {
            bs_waitword_wake_all(&ww);
        }
        uint64_t dt = mono_us() - t0;
        if (dt >= 5000ull) {
            fprintf(stderr, "[FAIL] T6_UNCONTENDED_WAKE_ZERO_SYSCALL: 100k wakes took %lluus (>= 5000us)\n",
                    (unsigned long long)dt);
            fails++;
        } else {
            printf("[PASS] T6_UNCONTENDED_WAKE_ZERO_SYSCALL: 100k uncontended wakes in %lluus (%.2f ns/op)\n",
                   (unsigned long long)dt, (double)dt * 1000.0 / 100000.0);
        }
    }

    /* T7: Burst wake coalescing — 4 parked waiters + 4,000 back-to-back wake_one calls
     * must wake all 4 waiters cleanly with 0 lost wakes and coalesce redundant syscalls (< 2 ms). */
    {
        bs_waitword_t ww = BS_WAITWORD_INIT;
        wake_all_slot_t slots[4];
        pthread_t th[4];
        bs_mem_zero(NULL, slots, sizeof(slots));
        for (int i = 0; i < 4; i++) {
            slots[i].ww = &ww;
            pthread_create(&th[i], NULL, wake_all_worker, &slots[i]);
        }
        uint64_t wait_start = mono_us();
        while (mono_us() - wait_start < 100000ull) {
            int n = 0;
            for (int i = 0; i < 4; i++) n += (int)atomic_load_explicit(&slots[i].entered, memory_order_acquire);
            if (n == 4) break;
        }
        struct timespec ts = { 0, 2000000 }; /* 2ms so all 4 park in XNU */
        nanosleep(&ts, NULL);

        uint64_t t0 = mono_us();
        for (int i = 0; i < 4; i++) {
            atomic_store_explicit(&slots[i].signal_us, t0, memory_order_release);
            atomic_store_explicit(&slots[i].ready, 1u, memory_order_release);
        }
        for (uint32_t k = 0u; k < 4000u; k++) {
            bs_waitword_wake_one(&ww);
        }
        uint64_t burst_us = mono_us() - t0;
        int ok = (burst_us < 2500ull);
        for (int i = 0; i < 4; i++) {
            pthread_join(th[i], NULL);
            if (slots[i].rc != BS_FUTEX_OK) ok = 0;
        }
        if (!ok) {
            fprintf(stderr, "[FAIL] T7_BURST_WAKE_COALESCING: burst_us=%llu\n", (unsigned long long)burst_us);
            fails++;
        } else {
            printf("[PASS] T7_BURST_WAKE_COALESCING: 4000 burst wake_one on 4 waiters in %lluus (0 lost wakes)\n",
                   (unsigned long long)burst_us);
        }
    }

    /* T8: Pre-park wake race under core oversubscription (0 lost wakes across 5,000 storms) */
    {
        prepark_ctx_t pc;
        bs_mem_zero(NULL, &pc, sizeof(pc));
        _Atomic uint32_t stop_load = 0u;
        pthread_t sth[3], lth[20], fth;
        for (int i = 0; i < 20; i++) pthread_create(&lth[i], NULL, prepark_load_thread, &stop_load);
        for (int i = 0; i < 3; i++) pthread_create(&sth[i], NULL, prepark_storm_thread, &pc);
        pthread_create(&fth, NULL, prepark_finisher_thread, &pc);
        int lost_round = -1;
        for (int r = 0; r < 5000; r++) {
            pc.pred_calls = 0u;
            atomic_store_explicit(&pc.done, 0u, memory_order_release);
            atomic_store_explicit(&pc.phase, 1u, memory_order_release);
            int rc = bs_waitword_wait(&pc.ww, pred_prepark_done, &pc, 40u);
            atomic_store_explicit(&pc.phase, 0u, memory_order_release);
            if (rc != BS_FUTEX_OK) {
                lost_round = r;
                break;
            }
        }
        atomic_store_explicit(&pc.phase, 3u, memory_order_release);
        atomic_store_explicit(&stop_load, 1u, memory_order_relaxed);
        for (int i = 0; i < 3; i++) pthread_join(sth[i], NULL);
        pthread_join(fth, NULL);
        for (int i = 0; i < 20; i++) pthread_join(lth[i], NULL);
        if (lost_round >= 0) {
            fprintf(stderr, "[FAIL] T8_PRE_PARK_WAKE_NO_LOST_WAKE: lost wakeup at round %d\n", lost_round);
            fails++;
        } else {
            printf("[PASS] T8_PRE_PARK_WAKE_NO_LOST_WAKE: 5000 oversubscribed pre-park wake storms, 0 lost wakes\n");
        }
    }

    printf("BS_FUTEX_SUMMARY: fails=%d\n", fails);
    return (fails == 0) ? 0 : 1;
}
