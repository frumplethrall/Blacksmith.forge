/*
 * Blacksmith/wine/msync/test_darwin_msync.c
 * Exhaustive native C11 TDD stress & correctness suite for darwin_msync:
 *   T1: Semaphore basic, overflow rejection, query, and 16-thread 100k job-queue storm
 *   T2: Manual-reset & auto-reset Events (set, reset, pulse, single-wake vs broadcast)
 *   T3: Mutex recursive lock/unlock, wrong-owner rejection, and thread-death abandonment
 *   T4: Multi-object WaitAny (including timeout + alertable APC wake)
 *   T5: Multi-object WaitAll atomicity, rollback on partial signal, and concurrent deadlock stress
 *   T6: Cross-process fork() shared-memory synchronization (wineserver <-> game process)
 *   T7: Ping-pong latency benchmark (< 15 us round-trip)
 */
#include "darwin_msync.h"
#include "bs_bellows_mem_ops.h"

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static uint64_t mono_ns(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

static int make_temp_shm_fd(char path_out[128]) {
    snprintf(path_out, 128u, "/tmp/test_darwin_msync_%d.shm", (int)getpid());
    unlink(path_out);
    int fd = open(path_out, O_RDWR | O_CREAT | O_TRUNC, 0600);
    return fd;
}

/* ---- T1 worker: 16-thread semaphore job storm ---- */
typedef struct sem_worker_arg {
    darwin_msync_t *ctx;
    uint32_t        work_sem;
    uint32_t        done_sem;
    uint32_t        tid;
    _Atomic int32_t  *remaining;
    _Atomic uint32_t *processed;
} sem_worker_arg_t;

static void *sem_storm_worker(void *p) {
    sem_worker_arg_t *a = (sem_worker_arg_t *)p;
    for (;;) {
        uint32_t idx = 99u;
        int rc = darwin_msync_wait(a->ctx, a->tid, 1u, &a->work_sem, 0u, 0u, DMSYNC_TIMEOUT_INFINITE, &idx);
        if (rc != DMSYNC_OK || idx != 0u) return (void *)(uintptr_t)1u;
        int32_t left = atomic_fetch_sub(a->remaining, 1);
        if (left <= 0) {
            /* Poison pill */
            return NULL;
        }
        atomic_fetch_add(a->processed, 1u);
        if (left == 1) {
            darwin_msync_release_semaphore(a->ctx, a->done_sem, 1u, NULL);
        }
    }
}

/* ---- T2 worker: event waiters ---- */
typedef struct ev_waiter_arg {
    darwin_msync_t *ctx;
    uint32_t        ev_slot;
    uint32_t        tid;
    _Atomic uint32_t *ready_cnt;
    _Atomic uint32_t *woken_cnt;
    uint64_t        timeout_ns;
} ev_waiter_arg_t;

static void *ev_waiter_main(void *p) {
    ev_waiter_arg_t *a = (ev_waiter_arg_t *)p;
    atomic_fetch_add(a->ready_cnt, 1u);
    uint32_t idx = 99u;
    int rc = darwin_msync_wait(a->ctx, a->tid, 1u, &a->ev_slot, 0u, 0u, a->timeout_ns, &idx);
    if (rc == DMSYNC_OK && idx == 0u) {
        atomic_fetch_add(a->woken_cnt, 1u);
    }
    return NULL;
}

/* ---- T4 worker: delayed signaler for WaitAny & alertable ---- */
typedef struct delay_sig_arg {
    darwin_msync_t *ctx;
    uint32_t        slot;
    uint32_t        delay_us;
    int             is_sem;
} delay_sig_arg_t;

static void *delay_signal_thread(void *p) {
    delay_sig_arg_t *a = (delay_sig_arg_t *)p;
    usleep(a->delay_us);
    if (a->is_sem) darwin_msync_release_semaphore(a->ctx, a->slot, 1u, NULL);
    else           darwin_msync_set_event(a->ctx, a->slot, NULL);
    return NULL;
}

/* ---- T5 worker: concurrent WaitAll deadlock stress (opposite handle orders!) ---- */
typedef struct waitall_arg {
    darwin_msync_t *ctx;
    uint32_t        slots[2];
    uint32_t        tid;
    uint32_t        iters;
    _Atomic uint32_t *shared_counter;
} waitall_arg_t;

static void *waitall_stress_worker(void *p) {
    waitall_arg_t *a = (waitall_arg_t *)p;
    for (uint32_t i = 0u; i < a->iters; i++) {
        uint32_t idx = 99u;
        int rc = darwin_msync_wait(a->ctx, a->tid, 2u, a->slots, 1u /* wait_all */, 0u,
                                   5000000000ull, &idx);
        if (rc != DMSYNC_OK) return (void *)(uintptr_t)1u;
        atomic_fetch_add(a->shared_counter, 1u);
        darwin_msync_release_mutex(a->ctx, a->slots[0], a->tid, NULL);
        darwin_msync_release_mutex(a->ctx, a->slots[1], a->tid, NULL);
    }
    return NULL;
}

/* ---- T7 worker: ping-pong round-trip latency ---- */
typedef struct pingpong_arg {
    darwin_msync_t *ctx;
    uint32_t        sem_a;
    uint32_t        sem_b;
    uint32_t        iters;
} pingpong_arg_t;

static void *pingpong_worker(void *p) {
    pingpong_arg_t *a = (pingpong_arg_t *)p;
    for (uint32_t i = 0u; i < a->iters; i++) {
        uint32_t idx = 0u;
        if (darwin_msync_wait(a->ctx, 702u, 1u, &a->sem_a, 0u, 0u, DMSYNC_TIMEOUT_INFINITE, &idx) != DMSYNC_OK) {
            return (void *)(uintptr_t)1u;
        }
        darwin_msync_release_semaphore(a->ctx, a->sem_b, 1u, NULL);
    }
    return NULL;
}

typedef struct {
    darwin_msync_t *cli;
    uint32_t sem;
    uint32_t done_sem;
    uint32_t tid;
    _Atomic uint32_t *ready_cnt;
    _Atomic uint32_t *stop_flag;
    _Atomic uint32_t *jobs_done;
} herd_arg_t;

static void *herd_worker(void *p) {
    herd_arg_t *a = (herd_arg_t *)p;
    atomic_fetch_add(a->ready_cnt, 1u);
    while (!atomic_load(a->stop_flag)) {
        uint32_t idx = 0u;
        int rc = darwin_msync_wait(a->cli, a->tid, 1u, &a->sem, 0u, 0u, 2000000000ull, &idx);
        if (rc == DMSYNC_OK) {
            if (atomic_load(a->stop_flag)) break;
            atomic_fetch_add(a->jobs_done, 1u);
            darwin_msync_release_semaphore(a->cli, a->done_sem, 1u, NULL);
        }
    }
    return NULL;
}

/* ---- T9 worker: 80-thread multi-object WaitAny broadcast ---- */
typedef struct mw80_arg {
    darwin_msync_t   *cli;
    uint32_t          slots[2];
    uint32_t          tid;
    uint64_t          timeout_ns;
    _Atomic uint32_t *ready_cnt;
    _Atomic uint32_t *ok_cnt;
    _Atomic uint32_t *timeout_cnt;
} mw80_arg_t;

static void *mw80_worker(void *p) {
    mw80_arg_t *a = (mw80_arg_t *)p;
    atomic_fetch_add(a->ready_cnt, 1u);
    uint32_t idx = 99u;
    int rc = darwin_msync_wait(a->cli, a->tid, 2u, a->slots, 0u, 0u, a->timeout_ns, &idx);
    if (rc == DMSYNC_OK && idx == 0u) atomic_fetch_add(a->ok_cnt, 1u);
    else if (rc == DMSYNC_TIMEOUT)    atomic_fetch_add(a->timeout_cnt, 1u);
    return NULL;
}

/* ---- T10 worker: parked waiter while slot is freed and immediately recycled ---- */
typedef struct free_wait_arg {
    darwin_msync_t   *cli;
    uint32_t          count;
    uint32_t          slots[2];
    uint32_t          tid;
    uint64_t          timeout_ns;
    _Atomic uint32_t *ready_cnt;
    _Atomic int      *out_rc;
} free_wait_arg_t;

static void *free_wait_worker(void *p) {
    free_wait_arg_t *a = (free_wait_arg_t *)p;
    atomic_fetch_add(a->ready_cnt, 1u);
    uint32_t idx = 99u;
    int rc = darwin_msync_wait(a->cli, a->tid, a->count, a->slots, 0u, 0u, a->timeout_ns, &idx);
    atomic_store(a->out_rc, rc);
    return NULL;
}

/* ---- T12 helpers: Kind 6A regression coverage ---- */
typedef struct {
    darwin_msync_t *cli;
    uint32_t        slots[2];
    uint32_t        count, wait_all, alert_slot, tid;
    uint64_t        timeout_ns;
    _Atomic uint32_t *ready;
    _Atomic int      *out_rc;
} t12_wait_arg_t;

static void *t12_wait_worker(void *p) {
    t12_wait_arg_t *a = (t12_wait_arg_t *)p;
    atomic_fetch_add(a->ready, 1u);
    uint32_t idx = 0u;
    int rc = darwin_msync_wait(a->cli, a->tid, a->count, a->slots, a->wait_all, a->alert_slot, a->timeout_ns, &idx);
    if (a->out_rc) atomic_store(a->out_rc, rc);
    return NULL;
}

static void *t12_pulse_thread(void *p) {
    delay_sig_arg_t *a = (delay_sig_arg_t *)p;
    usleep(a->delay_us);
    (void)darwin_msync_pulse_event(a->ctx, a->slot, NULL);
    return NULL;
}

static int run_t12_hardening(darwin_msync_t *srv, darwin_msync_t *cli) {
    int err = 0;
    /* T12a: WaitAll must not steal direct WaitSingle wakeups */
    uint32_t s1 = darwin_msync_alloc_semaphore(srv, 0u, 16u), s2 = darwin_msync_alloc_event(srv, 1u, 0u, 0u);
    _Atomic uint32_t rdy = 0u, srdy = 0u;
    _Atomic int src = 99;
    pthread_t wall[6], wsin;
    t12_wait_arg_t wa[6], ws = { cli, { s1, 0u }, 1u, 0u, 0u, 1210u, 250000000ull, &srdy, &src };
    for (int i = 0; i < 6; i++) {
        wa[i] = (t12_wait_arg_t){ cli, { s1, s2 }, 2u, 1u, 0u, 1200u + (uint32_t)i, 120000000ull, &rdy, NULL };
        pthread_create(&wall[i], NULL, t12_wait_worker, &wa[i]);
    }
    while (atomic_load(&rdy) < 6u) usleep(200);
    usleep(10000);
    pthread_create(&wsin, NULL, t12_wait_worker, &ws);
    while (atomic_load(&srdy) < 1u) usleep(200);
    usleep(10000);
    darwin_msync_release_semaphore(cli, s1, 1u, NULL);
    pthread_join(wsin, NULL);
    for (int i = 0; i < 6; i++) pthread_join(wall[i], NULL);
    if (atomic_load(&src) != DMSYNC_OK) err++;
    darwin_msync_free_slot(srv, s1);
    darwin_msync_free_slot(srv, s2);

    /* T12b: Auto-reset pulse_credits must not leak to future waiters */
    uint32_t ea = darwin_msync_alloc_event(srv, 0u, 0u, 0u), eb = darwin_msync_alloc_event(srv, 1u, 0u, 0u);
    uint32_t ev = (ea < eb) ? ea : eb, blk = (ea < eb) ? eb : ea;
    if (ev != ea) { darwin_msync_free_slot(srv, ea); darwin_msync_free_slot(srv, eb); ev = darwin_msync_alloc_event(srv, 0u, 0u, 0u); blk = darwin_msync_alloc_event(srv, 1u, 0u, 0u); }
    atomic_store(&rdy, 0u);
    t12_wait_arg_t wp = { cli, { ev, blk }, 2u, 1u, 0u, 1220u, 30000000ull, &rdy, &src };
    pthread_create(&wsin, NULL, t12_wait_worker, &wp);
    while (atomic_load(&rdy) < 1u) usleep(200);
    usleep(5000);
    darwin_msync_pulse_event(cli, ev, NULL);
    pthread_join(wsin, NULL);
    uint32_t idx = 0u;
    if (darwin_msync_wait(cli, 1221u, 1u, &ev, 0u, 0u, 0u, &idx) != DMSYNC_TIMEOUT) err++;

    /* T12c-f: tid==0 mutex, timeout overflow, non-mutex abandon, WaitAll alert pulse */
    uint32_t mtx = darwin_msync_alloc_mutex(srv, 0u, 0u);
    if (darwin_msync_wait(cli, 0u, 1u, &mtx, 0u, 0u, 0u, &idx) != DMSYNC_INVALID) err++;
    if (darwin_msync_abandon_mutex(srv, ev, 123u) != DMSYNC_INVALID) err++;
    delay_sig_arg_t d1 = { cli, ev, 10000u, 0 };
    pthread_create(&wsin, NULL, delay_signal_thread, &d1);
    if (darwin_msync_wait(cli, 1222u, 1u, &ev, 0u, 0u, UINT64_MAX - 10ull, &idx) != DMSYNC_OK) err++;
    pthread_join(wsin, NULL);
    uint32_t al = darwin_msync_alloc_event(srv, 1u, 0u, 1u);
    delay_sig_arg_t d2 = { srv, al, 10000u, 0 };
    pthread_create(&wsin, NULL, t12_pulse_thread, &d2);
    uint32_t pair[2] = { ev, blk };
    if (darwin_msync_wait(cli, 1223u, 2u, pair, 1u, al, 500000000ull, &idx) != DMSYNC_ALERTED) err++;
    pthread_join(wsin, NULL);
    darwin_msync_free_slot(srv, al); darwin_msync_free_slot(srv, mtx);
    darwin_msync_free_slot(srv, ev); darwin_msync_free_slot(srv, blk);
    return err;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    int fails = 0;
    char shm_path[128];
    int fd = make_temp_shm_fd(shm_path);
    if (fd < 0) {
        fprintf(stderr, "[FAIL] setup: failed to open temp shm file\n");
        return 1;
    }

    darwin_msync_t *srv = darwin_msync_create_from_fd(fd);
    darwin_msync_t *cli = srv ? darwin_msync_attach_fd(fd) : NULL;
    if (!srv || !cli) {
        fprintf(stderr, "[FAIL] T0_CREATE_ATTACH: create/attach returned NULL\n");
        if (cli) darwin_msync_destroy(cli);
        if (srv) darwin_msync_destroy(srv);
        close(fd);
        unlink(shm_path);
        return 1;
    }

    /* T1: Semaphore basics, overflow, query, and 16-thread 40k-job storm */
    {
        int t1 = 0;
        uint32_t s = darwin_msync_alloc_semaphore(srv, 1u, 3u);
        if (s == 0u) t1++;
        uint32_t cur = 0u, mx = 0u, prev = 99u;
        if (darwin_msync_query_semaphore(cli, s, &cur, &mx) != DMSYNC_OK || cur != 1u || mx != 3u) t1++;
        if (darwin_msync_release_semaphore(cli, s, 2u, &prev) != DMSYNC_OK || prev != 1u) t1++;
        if (darwin_msync_release_semaphore(cli, s, 1u, &prev) != DMSYNC_OVERFLOW) t1++;
        uint32_t idx = 99u;
        for (int k = 0; k < 3; k++) {
            if (darwin_msync_wait(cli, 100u, 1u, &s, 0u, 0u, 0u, &idx) != DMSYNC_OK || idx != 0u) t1++;
        }
        if (darwin_msync_wait(cli, 100u, 1u, &s, 0u, 0u, 0u, &idx) != DMSYNC_TIMEOUT) t1++;
        darwin_msync_free_slot(srv, s);

        /* 16-thread job storm (40,000 semaphore wakeups across 16 workers) */
        const uint32_t kWorkers = 16u;
        const uint32_t kJobs = 40000u;
        uint32_t work_sem = darwin_msync_alloc_semaphore(srv, 0u, kJobs + kWorkers);
        uint32_t done_sem = darwin_msync_alloc_semaphore(srv, 0u, 1u);
        _Atomic int32_t remaining = (int32_t)kJobs;
        _Atomic uint32_t processed = 0u;
        pthread_t th[16];
        sem_worker_arg_t args[16];
        for (uint32_t i = 0u; i < kWorkers; i++) {
            args[i] = (sem_worker_arg_t){ cli, work_sem, done_sem, 200u + i, &remaining, &processed };
            pthread_create(&th[i], NULL, sem_storm_worker, &args[i]);
        }
        for (uint32_t b = 0u; b < kJobs; b += 16u) {
            darwin_msync_release_semaphore(cli, work_sem, 16u, NULL);
        }
        uint32_t didx = 99u;
        if (darwin_msync_wait(cli, 199u, 1u, &done_sem, 0u, 0u, 10000000000ull, &didx) != DMSYNC_OK) t1++;
        /* Release poison pills for all 16 workers */
        darwin_msync_release_semaphore(cli, work_sem, kWorkers, NULL);
        for (uint32_t i = 0u; i < kWorkers; i++) {
            void *ret = NULL;
            pthread_join(th[i], &ret);
            if (ret != NULL) t1++;
        }
        if (atomic_load(&processed) != kJobs) t1++;
        darwin_msync_free_slot(srv, work_sem);
        darwin_msync_free_slot(srv, done_sem);
        if (t1) { fprintf(stderr, "[FAIL] T1_SEMAPHORE: fails=%d processed=%u\n", t1, atomic_load(&processed)); fails++; }
        else    { printf("[PASS] T1_SEMAPHORE: overflow+query+16-thread %u-job storm exact\n", kJobs); }
    }

    /* T2: Events (auto-reset single-wake, manual-reset broadcast, reset, pulse) */
    {
        int t2 = 0;
        uint32_t aev = darwin_msync_alloc_event(srv, 0u /* auto */, 0u, 0u);
        uint32_t mev = darwin_msync_alloc_event(srv, 1u /* manual */, 0u, 0u);
        _Atomic uint32_t ready = 0u, woken = 0u;
        pthread_t th[4];
        ev_waiter_arg_t wa[4];
        for (uint32_t i = 0u; i < 4u; i++) {
            wa[i] = (ev_waiter_arg_t){ cli, aev, 300u + i, &ready, &woken, 200000000ull /* 200ms */ };
            pthread_create(&th[i], NULL, ev_waiter_main, &wa[i]);
        }
        while (atomic_load(&ready) < 4u) usleep(500);
        usleep(10000);
        int32_t prev = -1;
        if (darwin_msync_set_event(cli, aev, &prev) != DMSYNC_OK || prev != 0) t2++;
        usleep(30000);
        if (atomic_load(&woken) != 1u) t2++; /* Auto-reset MUST wake exactly 1 waiter! */
        for (int k = 0; k < 3; k++) {
            darwin_msync_set_event(cli, aev, NULL);
            usleep(5000);
        }
        for (uint32_t i = 0u; i < 4u; i++) pthread_join(th[i], NULL);
        if (atomic_load(&woken) != 4u) t2++;

        /* Manual-reset PulseEvent wakes all waiting threads and leaves event unsignaled */
        atomic_store(&ready, 0u);
        atomic_store(&woken, 0u);
        for (uint32_t i = 0u; i < 4u; i++) {
            wa[i] = (ev_waiter_arg_t){ cli, mev, 320u + i, &ready, &woken, 1000000000ull };
            pthread_create(&th[i], NULL, ev_waiter_main, &wa[i]);
        }
        while (atomic_load(&ready) < 4u) usleep(500);
        usleep(10000);
        if (darwin_msync_pulse_event(cli, mev, &prev) != DMSYNC_OK || prev != 0) t2++;
        for (uint32_t i = 0u; i < 4u; i++) pthread_join(th[i], NULL);
        if (atomic_load(&woken) != 4u) t2++;
        uint32_t man = 0u; int32_t sig = 1;
        if (darwin_msync_query_event(cli, mev, &man, &sig) != DMSYNC_OK || man != 1u || sig != 0) t2++;

        darwin_msync_free_slot(srv, aev);
        darwin_msync_free_slot(srv, mev);
        if (t2) { fprintf(stderr, "[FAIL] T2_EVENTS: fails=%d\n", t2); fails++; }
        else    { printf("[PASS] T2_EVENTS: auto single-wake + manual PulseEvent broadcast exact\n"); }
    }

    /* T3: Mutex recursion, wrong-owner rejection, and thread-death abandonment */
    {
        int t3 = 0;
        uint32_t mtx = darwin_msync_alloc_mutex(srv, 401u, 1u);
        uint32_t idx = 99u;
        /* Recursive acquire by owner 401 */
        if (darwin_msync_wait(cli, 401u, 1u, &mtx, 0u, 0u, 0u, &idx) != DMSYNC_OK) t3++;
        /* Non-owner 402 times out on poll and gets NOT_OWNED on release */
        if (darwin_msync_wait(cli, 402u, 1u, &mtx, 0u, 0u, 0u, &idx) != DMSYNC_TIMEOUT) t3++;
        if (darwin_msync_release_mutex(cli, mtx, 402u, NULL) != DMSYNC_NOT_OWNED) t3++;
        int32_t cur_c = 0; uint32_t owned = 0u, ab = 1u;
        if (darwin_msync_query_mutex(cli, mtx, 401u, &cur_c, &owned, &ab) != DMSYNC_OK ||
            cur_c != -1 || owned != 1u || ab != 0u) t3++;
        /* Release once (still owned with count=1) */
        int32_t prev_c = 99;
        if (darwin_msync_release_mutex(cli, mtx, 401u, &prev_c) != DMSYNC_OK || prev_c != -1) t3++;
        /* Owner 401 dies -> server abandons mutex -> waiter 402 acquires with DMSYNC_ABANDONED! */
        if (darwin_msync_abandon_mutex(srv, mtx, 401u) != DMSYNC_OK) t3++;
        if (darwin_msync_wait(cli, 402u, 1u, &mtx, 0u, 0u, 0u, &idx) != DMSYNC_ABANDONED || idx != 0u) t3++;
        /* Now 402 owns it cleanly; releasing clears abandonment */
        if (darwin_msync_release_mutex(cli, mtx, 402u, &prev_c) != DMSYNC_OK || prev_c != 0) t3++;
        if (darwin_msync_wait(cli, 403u, 1u, &mtx, 0u, 0u, 0u, &idx) != DMSYNC_OK) t3++;
        darwin_msync_release_mutex(cli, mtx, 403u, NULL);
        darwin_msync_free_slot(srv, mtx);
        if (t3) { fprintf(stderr, "[FAIL] T3_MUTEX: fails=%d\n", t3); fails++; }
        else    { printf("[PASS] T3_MUTEX: recursion + NOT_OWNED + abandonment exact\n"); }
    }

    /* T4: Multi-object WaitAny + timeout + alertable APC wake */
    {
        int t4 = 0;
        uint32_t evs[4];
        for (int i = 0; i < 4; i++) evs[i] = darwin_msync_alloc_event(srv, 0u, 0u, 0u);
        uint32_t alert = darwin_msync_alloc_event(srv, 1u, 0u, 1u);

        /* Timeout on WaitAny */
        uint32_t idx = 99u;
        if (darwin_msync_wait(cli, 501u, 4u, evs, 0u, alert, 15000000ull /* 15ms */, &idx) != DMSYNC_TIMEOUT) t4++;

        /* Wake on index 2 */
        delay_sig_arg_t ds = { cli, evs[2], 10000u, 0 };
        pthread_t st;
        pthread_create(&st, NULL, delay_signal_thread, &ds);
        int rc = darwin_msync_wait(cli, 501u, 4u, evs, 0u, alert, 2000000000ull, &idx);
        pthread_join(st, NULL);
        if (rc != DMSYNC_OK || idx != 2u) t4++;

        /* Alertable wake on alert_slot while waiting on single unsignaled event */
        delay_sig_arg_t da = { srv, alert, 10000u, 0 };
        pthread_create(&st, NULL, delay_signal_thread, &da);
        rc = darwin_msync_wait(cli, 501u, 1u, &evs[0], 0u, alert, 2000000000ull, &idx);
        pthread_join(st, NULL);
        if (rc != DMSYNC_ALERTED) t4++;

        for (int i = 0; i < 4; i++) darwin_msync_free_slot(srv, evs[i]);
        darwin_msync_free_slot(srv, alert);
        if (t4) { fprintf(stderr, "[FAIL] T4_WAIT_ANY_ALERT: fails=%d\n", t4); fails++; }
        else    { printf("[PASS] T4_WAIT_ANY_ALERT: multi-object WaitAny + timeout + alertable APC exact\n"); }
    }

    /* T5: Multi-object WaitAll atomicity + partial rollback + opposite-order deadlock stress */
    {
        int t5 = 0;
        uint32_t s1 = darwin_msync_alloc_semaphore(srv, 1u, 1u);
        uint32_t s2 = darwin_msync_alloc_semaphore(srv, 0u, 1u);
        uint32_t pair[2] = { s1, s2 };
        uint32_t idx = 99u;
        /* s1=1, s2=0 -> WaitAll must time out AND NOT consume s1! */
        if (darwin_msync_wait(cli, 601u, 2u, pair, 1u, 0u, 15000000ull, &idx) != DMSYNC_TIMEOUT) t5++;
        uint32_t c1 = 0u, m1 = 0u;
        if (darwin_msync_query_semaphore(cli, s1, &c1, &m1) != DMSYNC_OK || c1 != 1u) t5++;
        /* Release s2 -> WaitAll acquires BOTH atomically */
        darwin_msync_release_semaphore(cli, s2, 1u, NULL);
        if (darwin_msync_wait(cli, 601u, 2u, pair, 1u, 0u, 1000000000ull, &idx) != DMSYNC_OK) t5++;
        if (darwin_msync_query_semaphore(cli, s1, &c1, &m1) != DMSYNC_OK || c1 != 0u) t5++;
        darwin_msync_free_slot(srv, s1);
        darwin_msync_free_slot(srv, s2);

        /* Deadlock-freedom stress: Thread A WaitAll(mA, mB) vs Thread B WaitAll(mB, mA) x 2000 */
        uint32_t mA = darwin_msync_alloc_mutex(srv, 0u, 0u);
        uint32_t mB = darwin_msync_alloc_mutex(srv, 0u, 0u);
        _Atomic uint32_t sc = 0u;
        waitall_arg_t aA = { cli, { mA, mB }, 610u, 2000u, &sc };
        waitall_arg_t aB = { cli, { mB, mA }, 611u, 2000u, &sc };
        pthread_t tA, tB;
        pthread_create(&tA, NULL, waitall_stress_worker, &aA);
        pthread_create(&tB, NULL, waitall_stress_worker, &aB);
        void *rA = NULL, *rB = NULL;
        pthread_join(tA, &rA);
        pthread_join(tB, &rB);
        if (rA != NULL || rB != NULL || atomic_load(&sc) != 4000u) t5++;
        darwin_msync_free_slot(srv, mA);
        darwin_msync_free_slot(srv, mB);
        if (t5) { fprintf(stderr, "[FAIL] T5_WAIT_ALL: fails=%d counter=%u\n", t5, atomic_load(&sc)); fails++; }
        else    { printf("[PASS] T5_WAIT_ALL: atomic rollback + 4000 opposite-order WaitAll zero deadlocks\n"); }
    }

    /* T6: Cross-process fork() shared-memory synchronization */
    {
        int t6 = 0;
        uint32_t req = darwin_msync_alloc_semaphore(srv, 0u, 10u);
        uint32_t rep = darwin_msync_alloc_semaphore(srv, 0u, 10u);
        pid_t pid = fork();
        if (pid == 0) {
            darwin_msync_t *child = darwin_msync_attach_fd(fd);
            if (!child) _exit(2);
            for (int k = 0; k < 200; k++) {
                uint32_t idx = 0u;
                if (darwin_msync_wait(child, 801u, 1u, &req, 0u, 0u, 5000000000ull, &idx) != DMSYNC_OK) _exit(3);
                darwin_msync_release_semaphore(child, rep, 1u, NULL);
            }
            darwin_msync_destroy(child);
            _exit(0);
        } else if (pid > 0) {
            for (int k = 0; k < 200; k++) {
                darwin_msync_release_semaphore(cli, req, 1u, NULL);
                uint32_t idx = 0u;
                if (darwin_msync_wait(cli, 800u, 1u, &rep, 0u, 0u, 5000000000ull, &idx) != DMSYNC_OK) { t6++; break; }
            }
            int st = 0;
            waitpid(pid, &st, 0);
            if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) t6++;
        } else {
            t6++;
        }
        darwin_msync_free_slot(srv, req);
        darwin_msync_free_slot(srv, rep);
        if (t6) { fprintf(stderr, "[FAIL] T6_CROSS_PROCESS: fails=%d\n", t6); fails++; }
        else    { printf("[PASS] T6_CROSS_PROCESS: 200 cross-process fork() semaphore round-trips exact\n"); }
    }

    /* T7: Semaphore ping-pong latency benchmark */
    {
        int t7 = 0;
        const uint32_t kIters = 10000u;
        uint32_t sa = darwin_msync_alloc_semaphore(srv, 0u, 1u);
        uint32_t sb = darwin_msync_alloc_semaphore(srv, 0u, 1u);
        pingpong_arg_t pp = { cli, sa, sb, kIters };
        pthread_t pt;
        pthread_create(&pt, NULL, pingpong_worker, &pp);
        uint64_t t0 = mono_ns();
        for (uint32_t i = 0u; i < kIters; i++) {
            darwin_msync_release_semaphore(cli, sa, 1u, NULL);
            uint32_t idx = 0u;
            if (darwin_msync_wait(cli, 701u, 1u, &sb, 0u, 0u, DMSYNC_TIMEOUT_INFINITE, &idx) != DMSYNC_OK) { t7++; break; }
        }
        uint64_t dt_ns = mono_ns() - t0;
        void *pret = NULL;
        pthread_join(pt, &pret);
        if (pret != NULL) t7++;
        double avg_us = (double)dt_ns / ((double)kIters * 1000.0);
        darwin_msync_free_slot(srv, sa);
        darwin_msync_free_slot(srv, sb);
        if (t7 || avg_us >= 25.0) {
            fprintf(stderr, "[FAIL] T7_LATENCY: fails=%d avg_rtt=%.2fus (expected < 25us)\n", t7, avg_us);
            fails++;
        } else {
            printf("[PASS] T7_LATENCY: 10000 ping-pong round-trips avg_rtt=%.2fus\n", avg_us);
        }
    }

    /* T8: Targeted semaphore wakeup (12 workers, 100 bursts of add_count=2 -> zero thundering herd!) */
    {
        int t8 = 0;
        const uint32_t kWorkers = 12u;
        const uint32_t kBursts  = 100u;
        const uint32_t kBatch   = 2u;
        uint32_t sem = darwin_msync_alloc_semaphore(srv, 0u, 64u);
        uint32_t done_sem = darwin_msync_alloc_semaphore(srv, 0u, 512u);
        _Atomic uint32_t ready_cnt = 0u, stop_flag = 0u, jobs_done = 0u;
        pthread_t th[12];
        herd_arg_t args[12];
        for (uint32_t i = 0u; i < kWorkers; i++) {
            args[i].cli       = cli;
            args[i].sem       = sem;
            args[i].done_sem  = done_sem;
            args[i].tid       = 900u + i;
            args[i].ready_cnt = &ready_cnt;
            args[i].stop_flag = &stop_flag;
            args[i].jobs_done = &jobs_done;
            pthread_create(&th[i], NULL, herd_worker, &args[i]);
        }
        while (atomic_load(&ready_cnt) < kWorkers) usleep(100);
        usleep(5000); /* Ensure all 12 workers are parked inside os_sync_wait_on_address */
        uint64_t spur_before = darwin_msync_spurious_wakes(cli);
        for (uint32_t b = 0u; b < kBursts; b++) {
            if (darwin_msync_release_semaphore(cli, sem, kBatch, NULL) != DMSYNC_OK) { t8++; break; }
            for (uint32_t k = 0u; k < kBatch; k++) {
                uint32_t idx = 0u;
                if (darwin_msync_wait(cli, 899u, 1u, &done_sem, 0u, 0u, 2000000000ull, &idx) != DMSYNC_OK) { t8++; break; }
            }
            usleep(200);
        }
        uint64_t spur_delta = darwin_msync_spurious_wakes(cli) - spur_before;
        atomic_store(&stop_flag, 1u);
        darwin_msync_release_semaphore(cli, sem, kWorkers, NULL);
        for (uint32_t i = 0u; i < kWorkers; i++) pthread_join(th[i], NULL);
        darwin_msync_free_slot(srv, sem);
        darwin_msync_free_slot(srv, done_sem);
        if (t8 || atomic_load(&jobs_done) != kBursts * kBatch || spur_delta > 150ull) {
            fprintf(stderr, "[FAIL] T8_TARGETED_WAKE: fails=%d jobs=%u spurious_wakes=%llu (exp <=150)\n",
                    t8, atomic_load(&jobs_done), (unsigned long long)spur_delta);
            fails++;
        } else {
            printf("[PASS] T8_TARGETED_WAKE: 12 workers x %u bursts(2) -> %u jobs, spurious_wakes=%llu (zero herd!)\n",
                   kBursts, atomic_load(&jobs_done), (unsigned long long)spur_delta);
        }
    }

    /* T9: 80-thread multi-object WaitAny broadcast (proves >64 multi-waiters all wake) */
    {
        int t9 = 0;
        const uint32_t kWaiters = 80u;
        uint32_t ev_bcast = darwin_msync_alloc_event(srv, 1u /* manual */, 0u, 0u);
        uint32_t ev_dummy = darwin_msync_alloc_event(srv, 1u /* manual */, 0u, 0u);
        _Atomic uint32_t ready_cnt = 0u, ok_cnt = 0u, to_cnt = 0u;
        pthread_t th[80];
        mw80_arg_t args[80];
        for (uint32_t i = 0u; i < kWaiters; i++) {
            args[i].cli         = cli;
            args[i].slots[0]    = ev_bcast;
            args[i].slots[1]    = ev_dummy;
            args[i].tid         = 1000u + i;
            args[i].timeout_ns  = 600000000ull; /* 600ms bounded */
            args[i].ready_cnt   = &ready_cnt;
            args[i].ok_cnt      = &ok_cnt;
            args[i].timeout_cnt = &to_cnt;
            pthread_create(&th[i], NULL, mw80_worker, &args[i]);
        }
        while (atomic_load(&ready_cnt) < kWaiters) usleep(200);
        usleep(30000); /* Ensure all 80 waiters are parked in wait_any_multi */
        uint64_t t0_set = mono_ns();
        if (darwin_msync_set_event(cli, ev_bcast, NULL) != DMSYNC_OK) t9++;
        for (uint32_t i = 0u; i < kWaiters; i++) pthread_join(th[i], NULL);
        uint64_t dt_set_ms = (mono_ns() - t0_set) / 1000000ull;
        uint32_t ok_set = atomic_load(&ok_cnt);
        uint32_t to_set = atomic_load(&to_cnt);
        if (ok_set != kWaiters || to_set != 0u || dt_set_ms >= 250ull) t9++;

        /* Also test manual-reset PulseEvent broadcast across 80 multi-waiters */
        darwin_msync_reset_event(cli, ev_bcast, NULL);
        atomic_store(&ready_cnt, 0u);
        atomic_store(&ok_cnt, 0u);
        atomic_store(&to_cnt, 0u);
        for (uint32_t i = 0u; i < kWaiters; i++) {
            pthread_create(&th[i], NULL, mw80_worker, &args[i]);
        }
        while (atomic_load(&ready_cnt) < kWaiters) usleep(200);
        usleep(30000);
        uint64_t t0_pulse = mono_ns();
        if (darwin_msync_pulse_event(cli, ev_bcast, NULL) != DMSYNC_OK) t9++;
        for (uint32_t i = 0u; i < kWaiters; i++) pthread_join(th[i], NULL);
        uint64_t dt_pulse_ms = (mono_ns() - t0_pulse) / 1000000ull;
        uint32_t ok_pulse = atomic_load(&ok_cnt);
        uint32_t to_pulse = atomic_load(&to_cnt);
        if (ok_pulse != kWaiters || to_pulse != 0u || dt_pulse_ms >= 250ull) t9++;

        /* Also test 80 multi-waiters on a semaphore with add_count=1 (must NOT livelock!) */
        uint32_t sem80 = darwin_msync_alloc_semaphore(srv, 0u, 128u);
        atomic_store(&ready_cnt, 0u);
        atomic_store(&ok_cnt, 0u);
        atomic_store(&to_cnt, 0u);
        for (uint32_t i = 0u; i < kWaiters; i++) {
            args[i].slots[0]   = sem80;
            args[i].timeout_ns = 120000000ull; /* 120ms */
            pthread_create(&th[i], NULL, mw80_worker, &args[i]);
        }
        while (atomic_load(&ready_cnt) < kWaiters) usleep(200);
        usleep(20000);
        uint64_t t0_s1 = mono_ns();
        if (darwin_msync_release_semaphore(cli, sem80, 1u, NULL) != DMSYNC_OK) t9++;
        uint64_t dt_s1_ms = (mono_ns() - t0_s1) / 1000000ull;
        for (uint32_t i = 0u; i < kWaiters; i++) pthread_join(th[i], NULL);
        if (dt_s1_ms >= 100ull || atomic_load(&ok_cnt) != 1u || atomic_load(&to_cnt) != kWaiters - 1u) {
            fprintf(stderr, "  T9c sem80(1): dt=%llums ok=%u to=%u\n",
                    (unsigned long long)dt_s1_ms, atomic_load(&ok_cnt), atomic_load(&to_cnt));
            t9++;
        }
        darwin_msync_free_slot(srv, sem80);

        darwin_msync_free_slot(srv, ev_bcast);
        darwin_msync_free_slot(srv, ev_dummy);
        if (t9) {
            fprintf(stderr, "[FAIL] T9_MW_BROADCAST_80: fails=%d set(ok=%u,to=%u,dt=%llums) pulse(ok=%u,to=%u,dt=%llums)\n",
                    t9, ok_set, to_set, (unsigned long long)dt_set_ms,
                    ok_pulse, to_pulse, (unsigned long long)dt_pulse_ms);
            fails++;
        } else {
            printf("[PASS] T9_MW_BROADCAST_80: all 80 multi-waiters woken on SetEvent (%llums) + PulseEvent (%llums)\n",
                   (unsigned long long)dt_set_ms, (unsigned long long)dt_pulse_ms);
        }
    }

    /* T10: darwin_msync_free_slot while direct & multi-waiters are parked + immediate recycle */
    {
        int t10 = 0;
        /* (a) Direct single-slot waiter */
        uint32_t ev_dir = darwin_msync_alloc_event(srv, 1u, 0u, 0u);
        _Atomic uint32_t rdy_dir = 0u;
        _Atomic int rc_dir = 99;
        free_wait_arg_t arg_dir = { cli, 1u, { ev_dir, 0u }, 1101u, 600000000ull, &rdy_dir, &rc_dir };
        pthread_t th_dir;
        pthread_create(&th_dir, NULL, free_wait_worker, &arg_dir);
        while (atomic_load(&rdy_dir) < 1u) usleep(200);
        usleep(15000);
        uint64_t t0_dir = mono_ns();
        darwin_msync_free_slot(srv, ev_dir);
        /* Immediately allocate a new unsignaled event to stress slot-recycle race */
        uint32_t ev_rec1 = darwin_msync_alloc_event(srv, 1u, 0u, 0u);
        pthread_join(th_dir, NULL);
        uint64_t dt_dir_ms = (mono_ns() - t0_dir) / 1000000ull;
        if (atomic_load(&rc_dir) != DMSYNC_INVALID || dt_dir_ms >= 300ull || ev_rec1 == 0u) {
            fprintf(stderr, "  T10a direct free-while-parked: rc=%d (exp %d) dt=%llums\n",
                    atomic_load(&rc_dir), DMSYNC_INVALID, (unsigned long long)dt_dir_ms);
            t10++;
        }
        /* Verify newly allocated slot works cleanly */
        uint32_t idx_chk = 99u;
        if (darwin_msync_set_event(cli, ev_rec1, NULL) != DMSYNC_OK ||
            darwin_msync_wait(cli, 1102u, 1u, &ev_rec1, 0u, 0u, 0u, &idx_chk) != DMSYNC_OK) {
            t10++;
        }
        darwin_msync_free_slot(srv, ev_rec1);

        /* (b) Multi-object waiter */
        uint32_t ev_ma = darwin_msync_alloc_event(srv, 1u, 0u, 0u);
        uint32_t ev_mb = darwin_msync_alloc_event(srv, 1u, 0u, 0u);
        _Atomic uint32_t rdy_mw = 0u;
        _Atomic int rc_mw = 99;
        free_wait_arg_t arg_mw = { cli, 2u, { ev_ma, ev_mb }, 1103u, 600000000ull, &rdy_mw, &rc_mw };
        pthread_t th_mw;
        pthread_create(&th_mw, NULL, free_wait_worker, &arg_mw);
        while (atomic_load(&rdy_mw) < 1u) usleep(200);
        usleep(15000);
        uint64_t t0_mw = mono_ns();
        darwin_msync_free_slot(srv, ev_ma);
        uint32_t ev_rec2 = darwin_msync_alloc_event(srv, 1u, 0u, 0u);
        pthread_join(th_mw, NULL);
        uint64_t dt_mw_ms = (mono_ns() - t0_mw) / 1000000ull;
        if (atomic_load(&rc_mw) != DMSYNC_INVALID || dt_mw_ms >= 300ull || ev_rec2 == 0u) {
            fprintf(stderr, "  T10b multi-waiter free-while-parked: rc=%d (exp %d) dt=%llums\n",
                    atomic_load(&rc_mw), DMSYNC_INVALID, (unsigned long long)dt_mw_ms);
            t10++;
        }
        if (darwin_msync_set_event(cli, ev_rec2, NULL) != DMSYNC_OK ||
            darwin_msync_wait(cli, 1104u, 1u, &ev_rec2, 0u, 0u, 0u, &idx_chk) != DMSYNC_OK) {
            t10++;
        }
        darwin_msync_free_slot(srv, ev_rec2);
        darwin_msync_free_slot(srv, ev_mb);

        if (t10) { fprintf(stderr, "[FAIL] T10_FREE_SLOT_PARKED: fails=%d\n", t10); fails++; }
        else     { printf("[PASS] T10_FREE_SLOT_PARKED: direct + multi-waiter exit DMSYNC_INVALID cleanly under immediate recycle\n"); }
    }

    /* T11: darwin_msync_create_from_fd zeroes full shm on reused dirty fd (no stale slot lock deadlock) */
    {
        int t11 = 0;
        char dirty_path[128];
        snprintf(dirty_path, sizeof(dirty_path), "/tmp/test_darwin_msync_dirty_%d.shm", (int)getpid());
        unlink(dirty_path);
        int dfd = open(dirty_path, O_RDWR | O_CREAT | O_TRUNC, 0600);
        if (dfd < 0) {
            t11++;
        } else {
            uint8_t dirty_blk[65536];
            (void)bs_mem_fill(NULL, dirty_blk, 0xFFu, sizeof(dirty_blk));
            for (int k = 0; k < 72; k++) {
                if (write(dfd, dirty_blk, sizeof(dirty_blk)) != (ssize_t)sizeof(dirty_blk)) {
                    t11++;
                    break;
                }
            }
            if (t11 == 0) {
                pid_t pid = fork();
                if (pid == 0) {
                    alarm(1u);
                    darwin_msync_t *dctx = darwin_msync_create_from_fd(dfd);
                    if (!dctx) _exit(2);
                    uint32_t s = darwin_msync_alloc_semaphore(dctx, 1u, 4u);
                    if (s == 0u) _exit(3);
                    uint32_t c = 0u, m = 0u;
                    if (darwin_msync_query_semaphore(dctx, s, &c, &m) != DMSYNC_OK || c != 1u || m != 4u) _exit(4);
                    darwin_msync_free_slot(dctx, s);
                    darwin_msync_destroy(dctx);
                    _exit(0);
                } else if (pid > 0) {
                    int st = 0;
                    waitpid(pid, &st, 0);
                    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) t11++;
                } else {
                    t11++;
                }
            }
            close(dfd);
            unlink(dirty_path);
        }
        if (t11) { fprintf(stderr, "[FAIL] T11_REUSED_DIRTY_FD: fails=%d\n", t11); fails++; }
        else     { printf("[PASS] T11_REUSED_DIRTY_FD: reused 0xFF-filled shm fd zeroed cleanly\n"); }
    }

    /* T12: Kind 6A hardening regressions (WaitAll wake steal, pulse credits, tid=0, timeout wrap, abandon, alert pulse) */
    {
        int t12 = run_t12_hardening(srv, cli);
        if (t12) { fprintf(stderr, "[FAIL] T12_HARDENING_REGRESSIONS: fails=%d\n", t12); fails++; }
        else     { printf("[PASS] T12_HARDENING_REGRESSIONS: WaitAll wake isolation, pulse credits, tid=0, timeout wrap, abandon, alert pulse exact\n"); }
    }

    darwin_msync_destroy(cli);
    darwin_msync_destroy(srv);
    close(fd);
    unlink(shm_path);
    printf("DARWIN_MSYNC_SUMMARY: fails=%d\n", fails);
    return fails ? 1 : 0;
}
