/*
 * Blacksmith/bellows/contract/bs_bellows_lock.h
 * Sealed pure-C23 single-source-of-truth lightweight owned mutual-exclusion lock
 * for in-process native macOS critical sections (backed by XNU os_unfair_lock
 * with kernel turnstile priority donation).
 *
 * Pure C23 public API: ZERO Objective-C, ZERO pthread/os headers, ZERO static inline,
 * ZERO init/destroy boilerplate (4-byte zero-initializable via BS_LOCK_INIT or calloc).
 *
 * NOTE: bs_lock_t is strictly non-recursive. Never re-acquire the same bs_lock_t
 * on a thread that already holds it, and pair blocking waits with bs_waitword_t
 * (bs_bellows_futex.h) released outside the lock.
 */
#ifndef BS_BELLOWS_LOCK_H
#define BS_BELLOWS_LOCK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bs_lock {
    uint32_t _opaque_storage;
} bs_lock_t;

#define BS_LOCK_INIT { 0u }

/* Acquire / try-acquire / release the owned non-recursive lock.
 * NULL lock pointers are safely ignored (trylock returns 0). */
void bs_lock_lock(bs_lock_t *lock);
int  bs_lock_trylock(bs_lock_t *lock);
void bs_lock_unlock(bs_lock_t *lock);

/* Opaque reader-writer lock backed by Bellows host memory + Darwin rwlock.
 * NULL rwlock pointers are safely ignored. */
struct bs_core_mem;
typedef struct bs_rwlock bs_rwlock_t;

bs_rwlock_t *bs_rwlock_create(struct bs_core_mem *mem);
void         bs_rwlock_destroy(bs_rwlock_t *rw);
void         bs_rwlock_rdlock(bs_rwlock_t *rw);
void         bs_rwlock_wrlock(bs_rwlock_t *rw);
void         bs_rwlock_unlock(bs_rwlock_t *rw);

#ifdef __cplusplus
}
#endif

#endif /* BS_BELLOWS_LOCK_H */
