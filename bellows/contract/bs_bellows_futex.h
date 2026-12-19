/*
 * Blacksmith/bellows/contract/bs_bellows_futex.h
 * Sealed pure-C23 single-source-of-truth EventCount futex primitive for
 * in-process native macOS thread waits (backed by public os_sync_wait_on_address).
 *
 * Pure C23 public API: ZERO Objective-C, ZERO pthread types, ZERO static inline,
 * ZERO init/destroy boilerplate (zero-initializable via BS_WAITWORD_INIT or calloc).
 *
 * NOTE: Never use bs_waitword_t to build an owned mutex — Apple's os_sync_wait_on_address
 * does not provide kernel turnstile priority donation. Use bs_lock_t (bs_bellows_lock.h)
 * for owned mutual exclusion.
 */
#ifndef BS_BELLOWS_FUTEX_H
#define BS_BELLOWS_FUTEX_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bs_waitword {
    uint64_t _opaque_storage;
} bs_waitword_t;

#define BS_WAITWORD_INIT   { 0ull }
#define BS_FUTEX_INFINITE  UINT32_MAX

enum {
    BS_FUTEX_OK      =  0,
    BS_FUTEX_TIMEOUT =  1,
    BS_FUTEX_INVALID = -1,
};

typedef int (*bs_wait_pred_fn)(void *ctx);

/* Tell-Don't-Ask Mesa-style blocking wait:
 * Evaluates pred(ctx) on a lock-free fast path; if false, blocks in XNU via
 * os_sync_wait_on_address (pure immediate block, zero spinning) until woken and
 * pred(ctx) returns non-zero, or until timeout_ms expires.
 * Returns BS_FUTEX_OK, BS_FUTEX_TIMEOUT, or BS_FUTEX_INVALID. */
int  bs_waitword_wait(bs_waitword_t *ww, bs_wait_pred_fn pred, void *ctx, uint32_t timeout_ms);

/* Distinct named wake operations (zero flag booleans):
 * - wake_one: wakes a single waiter (safe ONLY when all waiters share the exact same predicate).
 * - wake_all: wakes all waiters (required whenever waiters check distinct predicates on ww).
 * Both short-circuit in ~0.7 ns with zero kernel syscalls when no threads are waiting. */
void bs_waitword_wake_one(bs_waitword_t *ww);
void bs_waitword_wake_all(bs_waitword_t *ww);

#ifdef __cplusplus
}
#endif

#endif /* BS_BELLOWS_FUTEX_H */
