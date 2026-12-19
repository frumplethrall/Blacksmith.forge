/*
 * Blacksmith/wine/tests/test_msync_win32.c
 * Real Win32 PE E2E stress, correctness, and A/B benchmark for macOS darwin_msync:
 *   T1: 16-thread 20,000-job Win32 Semaphore storm (measures wall ms + ops/s)
 *   T2: Win32 Auto-reset + Manual-reset Event & PulseEvent
 *   T3: WaitForMultipleObjects (WaitAny + WaitAll rollback + opposite-order mutex stress)
 *   T4: SignalObjectAndWait 500-round ping-pong
 *   T5: Alertable WaitForSingleObjectEx + QueueUserAPC (WAIT_IO_COMPLETION)
 *   T6: Mutex abandonment on thread exit (WAIT_ABANDONED)
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>

static double qpc_ms(LARGE_INTEGER t0, LARGE_INTEGER t1, LARGE_INTEGER freq) {
    return (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
}

/* ---- T1: 16-thread semaphore job storm ---- */
typedef struct {
    HANDLE work_sem;
    HANDLE done_ev;
    volatile LONG *remaining;
    volatile LONG *processed;
} sem_ctx_t;

static DWORD WINAPI sem_worker(LPVOID p) {
    sem_ctx_t *c = (sem_ctx_t *)p;
    for (;;) {
        DWORD w = WaitForSingleObject(c->work_sem, 10000);
        if (w != WAIT_OBJECT_0) return 1;
        LONG left = InterlockedDecrement(c->remaining);
        if (left < 0) return 0; /* poison pill */
        InterlockedIncrement(c->processed);
        if (left == 0) SetEvent(c->done_ev);
    }
}

/* ---- T2: PulseEvent workers ---- */
typedef struct {
    HANDLE ev;
    volatile LONG *ready;
    volatile LONG *woken;
} ev_ctx_t;

static DWORD WINAPI ev_worker(LPVOID p) {
    ev_ctx_t *c = (ev_ctx_t *)p;
    InterlockedIncrement(c->ready);
    if (WaitForSingleObject(c->ev, 3000) == WAIT_OBJECT_0)
        InterlockedIncrement(c->woken);
    return 0;
}

/* ---- T3: WaitAll deadlock stress ---- */
typedef struct {
    HANDLE h[2];
    int iters;
    volatile LONG *cnt;
} wall_ctx_t;

static DWORD WINAPI wall_worker(LPVOID p) {
    wall_ctx_t *c = (wall_ctx_t *)p;
    for (int i = 0; i < c->iters; i++) {
        DWORD w = WaitForMultipleObjects(2, c->h, TRUE, 5000);
        if (w != WAIT_OBJECT_0) return 1;
        InterlockedIncrement(c->cnt);
        ReleaseMutex(c->h[0]);
        ReleaseMutex(c->h[1]);
    }
    return 0;
}

/* ---- T4: SignalObjectAndWait worker ---- */
typedef struct {
    HANDLE ev_a;
    HANDLE ev_b;
    int rounds;
} saw_ctx_t;

static DWORD WINAPI saw_worker(LPVOID p) {
    saw_ctx_t *c = (saw_ctx_t *)p;
    for (int i = 0; i < c->rounds; i++) {
        if (WaitForSingleObject(c->ev_a, 5000) != WAIT_OBJECT_0) return 1;
        if (i + 1 < c->rounds) {
            if (SignalObjectAndWait(c->ev_b, c->ev_a, 5000, FALSE) != WAIT_OBJECT_0) return 2;
            i++;
        }
        SetEvent(c->ev_b);
    }
    return 0;
}

/* ---- T5: Alertable APC ---- */
static volatile LONG g_apc_ran = 0;
static void CALLBACK my_apc(ULONG_PTR param) {
    InterlockedExchangeAdd(&g_apc_ran, (LONG)param);
}

typedef struct {
    HANDLE ev;
    DWORD  rc;
} apc_ctx_t;

static DWORD WINAPI apc_waiter(LPVOID p) {
    apc_ctx_t *c = (apc_ctx_t *)p;
    c->rc = WaitForSingleObjectEx(c->ev, 5000, TRUE);
    return 0;
}

/* ---- T6: Abandoned mutex ---- */
static DWORD WINAPI abandon_worker(LPVOID p) {
    HANDLE m = (HANDLE)p;
    if (WaitForSingleObject(m, 5000) != WAIT_OBJECT_0) return 1;
    /* Intentionally exit without ReleaseMutex */
    return 0;
}

int main(void) {
    int fails = 0;
    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);

    /* T1: 16-thread 20,000-job semaphore storm */
    {
        const int kW = 16;
        const int kJobs = 20000;
        HANDLE wsem = CreateSemaphoreA(NULL, 0, kJobs + kW, NULL);
        HANDLE dev  = CreateEventA(NULL, TRUE, FALSE, NULL);
        volatile LONG remaining = kJobs;
        volatile LONG processed = 0;
        sem_ctx_t ctx = { wsem, dev, &remaining, &processed };
        HANDLE th[16];
        for (int i = 0; i < kW; i++) th[i] = CreateThread(NULL, 0, sem_worker, &ctx, 0, NULL);
        Sleep(20);
        QueryPerformanceCounter(&t0);
        for (int b = 0; b < kJobs; b += 16) ReleaseSemaphore(wsem, 16, NULL);
        DWORD dw = WaitForSingleObject(dev, 15000);
        QueryPerformanceCounter(&t1);
        ReleaseSemaphore(wsem, kW, NULL);
        WaitForMultipleObjects(kW, th, TRUE, 10000);
        for (int i = 0; i < kW; i++) CloseHandle(th[i]);
        CloseHandle(wsem);
        CloseHandle(dev);
        double ms = qpc_ms(t0, t1, freq);
        if (dw != WAIT_OBJECT_0 || processed != kJobs) {
            printf("[FAIL] T1_SEM_STORM: dw=%lu processed=%ld\n", (unsigned long)dw, (long)processed);
            fails++;
        } else {
            printf("[PASS] T1_SEM_STORM: 16t x %d jobs in %.2f ms (%.0f jobs/s)\n",
                   kJobs, ms, (double)kJobs * 1000.0 / (ms > 0.001 ? ms : 0.001));
        }
    }

    /* T2: Auto-reset single wake + Manual-reset PulseEvent broadcast */
    {
        int t2 = 0;
        HANDLE aev = CreateEventA(NULL, FALSE, FALSE, NULL);
        volatile LONG ready = 0, woken = 0;
        ev_ctx_t ac = { aev, &ready, &woken };
        HANDLE th[4];
        for (int i = 0; i < 4; i++) th[i] = CreateThread(NULL, 0, ev_worker, &ac, 0, NULL);
        while (InterlockedCompareExchange(&ready, 0, 0) < 4) Sleep(1);
        Sleep(20);
        SetEvent(aev);
        Sleep(40);
        if (InterlockedCompareExchange(&woken, 0, 0) != 1) t2++;
        for (int i = 0; i < 3; i++) SetEvent(aev);
        WaitForMultipleObjects(4, th, TRUE, 5000);
        for (int i = 0; i < 4; i++) CloseHandle(th[i]);
        CloseHandle(aev);

        HANDLE mev = CreateEventA(NULL, TRUE, FALSE, NULL);
        ready = 0; woken = 0;
        ev_ctx_t mc = { mev, &ready, &woken };
        for (int i = 0; i < 4; i++) th[i] = CreateThread(NULL, 0, ev_worker, &mc, 0, NULL);
        while (InterlockedCompareExchange(&ready, 0, 0) < 4) Sleep(1);
        Sleep(20);
        PulseEvent(mev);
        WaitForMultipleObjects(4, th, TRUE, 5000);
        if (InterlockedCompareExchange(&woken, 0, 0) != 4) t2++;
        if (WaitForSingleObject(mev, 0) != WAIT_TIMEOUT) t2++;
        for (int i = 0; i < 4; i++) CloseHandle(th[i]);
        CloseHandle(mev);
        if (t2) { printf("[FAIL] T2_EVENTS_PULSE: t2=%d\n", t2); fails++; }
        else    { printf("[PASS] T2_EVENTS_PULSE: auto single-wake + manual PulseEvent exact\n"); }
    }

    /* T3: WaitForMultipleObjects WaitAny + WaitAll rollback + deadlock stress */
    {
        int t3 = 0;
        HANDLE s1 = CreateSemaphoreA(NULL, 1, 5, NULL);
        HANDLE s2 = CreateSemaphoreA(NULL, 0, 5, NULL);
        HANDLE arr[2] = { s1, s2 };
        if (WaitForMultipleObjects(2, arr, TRUE, 10) != WAIT_TIMEOUT) t3++;
        /* s1 must NOT have been consumed by timed-out WaitAll */
        if (WaitForSingleObject(s1, 0) != WAIT_OBJECT_0) t3++;
        if (WaitForSingleObject(s1, 0) != WAIT_TIMEOUT) t3++;
        ReleaseSemaphore(s2, 1, NULL);
        if (WaitForMultipleObjects(2, arr, FALSE, 1000) != WAIT_OBJECT_0 + 1) t3++;
        CloseHandle(s1);
        CloseHandle(s2);

        HANDLE m1 = CreateMutexA(NULL, FALSE, NULL);
        HANDLE m2 = CreateMutexA(NULL, FALSE, NULL);
        volatile LONG cnt = 0;
        wall_ctx_t w1 = { { m1, m2 }, 500, &cnt };
        wall_ctx_t w2 = { { m2, m1 }, 500, &cnt };
        HANDLE tA = CreateThread(NULL, 0, wall_worker, &w1, 0, NULL);
        HANDLE tB = CreateThread(NULL, 0, wall_worker, &w2, 0, NULL);
        WaitForSingleObject(tA, 10000);
        WaitForSingleObject(tB, 10000);
        DWORD eA = 99, eB = 99;
        GetExitCodeThread(tA, &eA);
        GetExitCodeThread(tB, &eB);
        CloseHandle(tA); CloseHandle(tB);
        CloseHandle(m1); CloseHandle(m2);
        if (eA != 0 || eB != 0 || cnt != 1000) t3++;
        if (t3) { printf("[FAIL] T3_WAIT_ANY_ALL: t3=%d cnt=%ld\n", t3, (long)cnt); fails++; }
        else    { printf("[PASS] T3_WAIT_ANY_ALL: WaitAny + WaitAll rollback + 1000 deadlock-stress exact\n"); }
    }

    /* T4: SignalObjectAndWait 500 rounds */
    {
        int t4 = 0;
        HANDLE ea = CreateEventA(NULL, FALSE, FALSE, NULL);
        HANDLE eb = CreateEventA(NULL, FALSE, FALSE, NULL);
        saw_ctx_t sc = { ea, eb, 500 };
        HANDLE th = CreateThread(NULL, 0, saw_worker, &sc, 0, NULL);
        QueryPerformanceCounter(&t0);
        for (int i = 0; i < 500; i++) {
            if (SignalObjectAndWait(ea, eb, 5000, FALSE) != WAIT_OBJECT_0) { t4++; break; }
        }
        QueryPerformanceCounter(&t1);
        WaitForSingleObject(th, 5000);
        DWORD ec = 99;
        GetExitCodeThread(th, &ec);
        CloseHandle(th); CloseHandle(ea); CloseHandle(eb);
        if (t4 || ec != 0) { printf("[FAIL] T4_SIGNAL_AND_WAIT: t4=%d ec=%lu\n", t4, (unsigned long)ec); fails++; }
        else { printf("[PASS] T4_SIGNAL_AND_WAIT: 500 round-trips in %.2f ms\n", qpc_ms(t0, t1, freq)); }
    }

    /* T5: Alertable WaitForSingleObjectEx + QueueUserAPC */
    {
        HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);
        apc_ctx_t ac = { ev, 0 };
        HANDLE th = CreateThread(NULL, 0, apc_waiter, &ac, 0, NULL);
        Sleep(30);
        QueueUserAPC(my_apc, th, 42);
        WaitForSingleObject(th, 5000);
        CloseHandle(th);
        CloseHandle(ev);
        if (ac.rc != WAIT_IO_COMPLETION || g_apc_ran != 42) {
            printf("[FAIL] T5_ALERTABLE_APC: rc=0x%lx apc=%ld\n", (unsigned long)ac.rc, (long)g_apc_ran);
            fails++;
        } else {
            printf("[PASS] T5_ALERTABLE_APC: QueueUserAPC woke WaitForSingleObjectEx (WAIT_IO_COMPLETION, val=42)\n");
        }
    }

    /* T6: Mutex abandonment */
    {
        HANDLE m = CreateMutexA(NULL, FALSE, NULL);
        HANDLE th = CreateThread(NULL, 0, abandon_worker, m, 0, NULL);
        WaitForSingleObject(th, 5000);
        CloseHandle(th);
        DWORD w = WaitForSingleObject(m, 2000);
        if (w == WAIT_ABANDONED) ReleaseMutex(m);
        CloseHandle(m);
        if (w != WAIT_ABANDONED) {
            printf("[FAIL] T6_MUTEX_ABANDON: expected WAIT_ABANDONED got 0x%lx\n", (unsigned long)w);
            fails++;
        } else {
            printf("[PASS] T6_MUTEX_ABANDON: dead-owner mutex returned WAIT_ABANDONED\n");
        }
    }

    printf("TEST_MSYNC_WIN32_SUMMARY: fails=%d\n", fails);
    return fails ? 1 : 0;
}
