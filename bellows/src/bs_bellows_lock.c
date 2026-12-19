/*
 * Blacksmith/bellows/src/bs_bellows_lock.c
 * Bellows pure-C23 owned lock implementation backed by Apple's os_unfair_lock
 * (4-byte uncontended fast path + XNU kernel turnstile priority donation).
 *
 * ZERO Metal/ObjC/Core/Nibbler calls, ZERO mutable globals (Gate A6),
 * ZERO raw libc memory/heap calls (Gate A21).
 */
#include "bs_bellows_lock.h"
#include "bs_bellows_mem_ops.h"

#include <os/lock.h>
#include <pthread.h>

static_assert(sizeof(os_unfair_lock) == sizeof(bs_lock_t),
              "bs_lock_t must match os_unfair_lock size (4 bytes)");
static_assert(alignof(os_unfair_lock) <= alignof(bs_lock_t),
              "bs_lock_t alignment must satisfy os_unfair_lock");

struct bs_rwlock {
    bs_mem_t        *mem;
    pthread_rwlock_t rw;
};

void bs_lock_lock(bs_lock_t *lock) {
    if (!lock) return;
    os_unfair_lock_lock((os_unfair_lock_t)(void *)lock);
}

int bs_lock_trylock(bs_lock_t *lock) {
    if (!lock) return 0;
    return os_unfair_lock_trylock((os_unfair_lock_t)(void *)lock) ? 1 : 0;
}

void bs_lock_unlock(bs_lock_t *lock) {
    if (!lock) return;
    os_unfair_lock_unlock((os_unfair_lock_t)(void *)lock);
}

bs_rwlock_t *bs_rwlock_create(bs_mem_t *mem) {
    bs_rwlock_t *rw = (bs_rwlock_t *)bs_mem_host_calloc(mem, 1u, sizeof(*rw));
    if (!rw) return NULL;
    if (pthread_rwlock_init(&rw->rw, NULL) != 0) {
        bs_mem_host_free(mem, rw);
        return NULL;
    }
    rw->mem = mem;
    return rw;
}

void bs_rwlock_destroy(bs_rwlock_t *rw) {
    if (!rw) return;
    bs_mem_t *mem = rw->mem;
    (void)pthread_rwlock_destroy(&rw->rw);
    bs_mem_host_free(mem, rw);
}

void bs_rwlock_rdlock(bs_rwlock_t *rw) {
    if (!rw) return;
    (void)pthread_rwlock_rdlock(&rw->rw);
}

void bs_rwlock_wrlock(bs_rwlock_t *rw) {
    if (!rw) return;
    (void)pthread_rwlock_wrlock(&rw->rw);
}

void bs_rwlock_unlock(bs_rwlock_t *rw) {
    if (!rw) return;
    (void)pthread_rwlock_unlock(&rw->rw);
}
