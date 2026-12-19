/*
 * Blacksmith/bellows/src/bs_bellows_futex.c
 * Bellows pure-C23 EventCount futex implementation backed by Apple's public
 * os_sync_wait_on_address (XNU process-local UL_COMPARE_AND_WAIT fast path).
 *
 * ZERO Metal/ObjC/Core/Nibbler calls, ZERO mutable globals (Gate A6),
 * ZERO mutexes, ZERO polling/spinning (pure immediate block).
 */
#include "bs_bellows_futex.h"

#include <errno.h>
#include <os/clock.h>
#include <os/os_sync_wait_on_address.h>
#include <stdatomic.h>
#include <time.h>

typedef struct bs_waitword_impl {
    _Atomic uint32_t epoch;
    /* Packed state: bits [31:16] = total waiters inside bs_waitword_wait,
     *               bits [15:0]  = wakes already issued (in-flight) for those waiters.
     * Coalesces redundant wake syscalls during tight producer bursts while preserving
     * strict Dekker seq_cst ordering (zero lost wakeups). */
    _Atomic uint32_t state;
} bs_waitword_impl_t;

static_assert(sizeof(bs_waitword_impl_t) == sizeof(bs_waitword_t),
              "bs_waitword_t must be exactly 8 bytes");
static_assert(alignof(bs_waitword_impl_t) <= alignof(bs_waitword_t),
              "bs_waitword_t alignment must satisfy _Atomic uint32_t");

static constexpr uint32_t kWaiterShift = 16u;
static constexpr uint32_t kWaiterOne   = (1u << kWaiterShift);
static constexpr uint32_t kWokenMask   = 0xFFFFu;

static void futex_consume_woken_before_repark(bs_waitword_impl_t *w) {
    uint32_t cur = atomic_load_explicit(&w->state, memory_order_relaxed);
    for (;;) {
        uint32_t woken = cur & kWokenMask;
        if (woken == 0u) {
            atomic_thread_fence(memory_order_seq_cst);
            return;
        }
        uint32_t next = (cur & ~kWokenMask) | (woken - 1u);
        if (atomic_compare_exchange_weak_explicit(&w->state, &cur, next,
                                                  memory_order_seq_cst, memory_order_relaxed)) {
            return;
        }
    }
}

static void futex_unregister_waiter(bs_waitword_impl_t *w) {
    uint32_t cur = atomic_load_explicit(&w->state, memory_order_relaxed);
    for (;;) {
        uint32_t total = cur >> kWaiterShift;
        uint32_t woken = cur & kWokenMask;
        uint32_t new_total = (total > 0u) ? (total - 1u) : 0u;
        uint32_t new_woken = (woken > 0u) ? (woken - 1u) : 0u;
        if (new_woken > new_total) new_woken = new_total;
        uint32_t next = (new_total << kWaiterShift) | new_woken;
        if (atomic_compare_exchange_weak_explicit(&w->state, &cur, next,
                                                  memory_order_relaxed, memory_order_relaxed)) {
            return;
        }
    }
}

static uint64_t futex_now_ns(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

static uint64_t futex_deadline_ns(uint32_t timeout_ms) {
    uint64_t now = futex_now_ns();
    uint64_t add = (uint64_t)timeout_ms * 1000000ull;
    return (UINT64_MAX - now < add) ? UINT64_MAX : (now + add);
}

/* Park once inside XNU until epoch changes, woken, or deadline expires.
 * Returns 0 to re-check predicate, BS_FUTEX_TIMEOUT on expiry, or BS_FUTEX_INVALID on error. */
static int futex_park_once(bs_waitword_impl_t *w, uint32_t expected_ep,
                           int infinite, uint64_t deadline_ns) {
    int wrc;
    if (infinite) {
        wrc = os_sync_wait_on_address((void *)&w->epoch, (uint64_t)expected_ep,
                                      sizeof(uint32_t), OS_SYNC_WAIT_ON_ADDRESS_NONE);
    } else {
        uint64_t now = futex_now_ns();
        if (now >= deadline_ns) return BS_FUTEX_TIMEOUT;
        uint64_t rem_ns = deadline_ns - now; /* strictly >= 1: os_sync forbids timeout_ns == 0 */
        wrc = os_sync_wait_on_address_with_timeout((void *)&w->epoch, (uint64_t)expected_ep,
                                                   sizeof(uint32_t), OS_SYNC_WAIT_ON_ADDRESS_NONE,
                                                   OS_CLOCK_MACH_ABSOLUTE_TIME, rem_ns);
    }
    if (wrc >= 0) return 0;
    int err = errno;
    if (err == ETIMEDOUT) return BS_FUTEX_TIMEOUT;
    if (err == EINTR || err == EFAULT || err == EAGAIN) return 0;
    return BS_FUTEX_INVALID;
}

int bs_waitword_wait(bs_waitword_t *ww, bs_wait_pred_fn pred, void *ctx, uint32_t timeout_ms) {
    if (!ww || !pred) return BS_FUTEX_INVALID;
    if (pred(ctx)) return BS_FUTEX_OK;
    if (timeout_ms == 0u) return BS_FUTEX_TIMEOUT;

    bs_waitword_impl_t *w = (bs_waitword_impl_t *)(void *)ww;
    int infinite = (timeout_ms == BS_FUTEX_INFINITE) ? 1 : 0;
    uint64_t deadline_ns = infinite ? 0ull : futex_deadline_ns(timeout_ms);

    /* Dekker seq_cst registration: guarantees any concurrent waker either observes
     * woken < total (and bumps epoch + wakes) or its state store is visible below. */
    atomic_fetch_add_explicit(&w->state, kWaiterOne, memory_order_seq_cst);
    int rc = BS_FUTEX_TIMEOUT;
    int parked_once = 0;
    for (;;) {
        uint32_t ep = atomic_load_explicit(&w->epoch, memory_order_acquire);
        if (parked_once) {
            /* Release our in-flight wake ticket before re-checking pred so a new waker
             * can wake us again if we end up parking on ep. */
            futex_consume_woken_before_repark(w);
        }
        if (pred(ctx)) {
            rc = BS_FUTEX_OK;
            break;
        }
        int prc = futex_park_once(w, ep, infinite, deadline_ns);
        parked_once = 1;
        if (prc == BS_FUTEX_TIMEOUT) {
            rc = pred(ctx) ? BS_FUTEX_OK : BS_FUTEX_TIMEOUT;
            break;
        }
        if (prc == BS_FUTEX_INVALID) {
            rc = BS_FUTEX_INVALID;
            break;
        }
    }
    futex_unregister_waiter(w);
    return rc;
}

void bs_waitword_wake_one(bs_waitword_t *ww) {
    if (!ww) return;
    bs_waitword_impl_t *w = (bs_waitword_impl_t *)(void *)ww;
    atomic_thread_fence(memory_order_seq_cst);
    uint32_t cur = atomic_load_explicit(&w->state, memory_order_relaxed);
    for (;;) {
        uint32_t total = cur >> kWaiterShift;
        uint32_t woken = cur & kWokenMask;
        if (__builtin_expect(woken >= total, 1)) return;
        uint32_t next = (cur & ~kWokenMask) | (woken + 1u);
        if (atomic_compare_exchange_weak_explicit(&w->state, &cur, next,
                                                  memory_order_acq_rel, memory_order_relaxed)) {
            break;
        }
    }
    atomic_fetch_add_explicit(&w->epoch, 1u, memory_order_release);
    (void)os_sync_wake_by_address_any((void *)&w->epoch, sizeof(uint32_t),
                                      OS_SYNC_WAKE_BY_ADDRESS_NONE);
}

void bs_waitword_wake_all(bs_waitword_t *ww) {
    if (!ww) return;
    bs_waitword_impl_t *w = (bs_waitword_impl_t *)(void *)ww;
    atomic_thread_fence(memory_order_seq_cst);
    uint32_t cur = atomic_load_explicit(&w->state, memory_order_relaxed);
    for (;;) {
        uint32_t total = cur >> kWaiterShift;
        uint32_t woken = cur & kWokenMask;
        if (__builtin_expect(woken >= total, 1)) return;
        uint32_t next = (total << kWaiterShift) | total;
        if (atomic_compare_exchange_weak_explicit(&w->state, &cur, next,
                                                  memory_order_acq_rel, memory_order_relaxed)) {
            break;
        }
    }
    atomic_fetch_add_explicit(&w->epoch, 1u, memory_order_release);
    (void)os_sync_wake_by_address_all((void *)&w->epoch, sizeof(uint32_t),
                                      OS_SYNC_WAKE_BY_ADDRESS_NONE);
}
