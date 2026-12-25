/*
 * Blacksmith/wine/vk_icd/bs_vk_os_darwin.c
 * macOS ARM64 implementation of bs_vk_os.h (pthread / CLOCK_MONOTONIC / POSIX).
 * ZERO mutable globals. ZERO polling sleeps.
 */
#define _DARWIN_C_SOURCE

#include "bs_vk_os.h"
#include "bs_bellows_mem_ops.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

_Static_assert(sizeof(pthread_mutex_t) <= sizeof(bs_vk_mutex_t),
               "bs_vk_mutex_t too small for pthread_mutex_t");
_Static_assert(_Alignof(pthread_mutex_t) <= _Alignof(bs_vk_mutex_t),
               "bs_vk_mutex_t alignment insufficient for pthread_mutex_t");
_Static_assert(sizeof(pthread_mutex_t) <= sizeof(bs_vk_rmutex_t),
               "bs_vk_rmutex_t too small for pthread_mutex_t");
_Static_assert(_Alignof(pthread_mutex_t) <= _Alignof(bs_vk_rmutex_t),
               "bs_vk_rmutex_t alignment insufficient for pthread_mutex_t");
_Static_assert(sizeof(pthread_cond_t) <= sizeof(bs_vk_cond_t),
               "bs_vk_cond_t too small for pthread_cond_t");
_Static_assert(_Alignof(pthread_cond_t) <= _Alignof(bs_vk_cond_t),
               "bs_vk_cond_t alignment insufficient for pthread_cond_t");

void bs_vk_mutex_init(bs_vk_mutex_t *m) {
    if (!m) return;
    (void)bs_mem_zero(NULL, m, sizeof(*m));
    (void)pthread_mutex_init((pthread_mutex_t *)(void *)m, NULL);
}

void bs_vk_mutex_destroy(bs_vk_mutex_t *m) {
    if (!m) return;
    (void)pthread_mutex_destroy((pthread_mutex_t *)(void *)m);
}

void bs_vk_mutex_lock(bs_vk_mutex_t *m) {
    if (!m) return;
    (void)pthread_mutex_lock((pthread_mutex_t *)(void *)m);
}

void bs_vk_mutex_unlock(bs_vk_mutex_t *m) {
    if (!m) return;
    (void)pthread_mutex_unlock((pthread_mutex_t *)(void *)m);
}

void bs_vk_rmutex_init(bs_vk_rmutex_t *m) {
    if (!m) return;
    (void)bs_mem_zero(NULL, m, sizeof(*m));
    pthread_mutexattr_t attr;
    if (pthread_mutexattr_init(&attr) == 0) {
        (void)pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
        if (pthread_mutex_init((pthread_mutex_t *)(void *)m, &attr) != 0) {
            (void)pthread_mutex_init((pthread_mutex_t *)(void *)m, NULL);
        }
        (void)pthread_mutexattr_destroy(&attr);
    } else {
        (void)pthread_mutex_init((pthread_mutex_t *)(void *)m, NULL);
    }
}

void bs_vk_rmutex_destroy(bs_vk_rmutex_t *m) {
    if (!m) return;
    (void)pthread_mutex_destroy((pthread_mutex_t *)(void *)m);
}

void bs_vk_rmutex_lock(bs_vk_rmutex_t *m) {
    if (!m) return;
    (void)pthread_mutex_lock((pthread_mutex_t *)(void *)m);
}

void bs_vk_rmutex_unlock(bs_vk_rmutex_t *m) {
    if (!m) return;
    (void)pthread_mutex_unlock((pthread_mutex_t *)(void *)m);
}

void bs_vk_cond_init(bs_vk_cond_t *cv) {
    if (!cv) return;
    (void)bs_mem_zero(NULL, cv, sizeof(*cv));
    (void)pthread_cond_init((pthread_cond_t *)(void *)cv, NULL);
}

void bs_vk_cond_destroy(bs_vk_cond_t *cv) {
    if (!cv) return;
    (void)pthread_cond_destroy((pthread_cond_t *)(void *)cv);
}

void bs_vk_cond_broadcast(bs_vk_cond_t *cv) {
    if (!cv) return;
    (void)pthread_cond_broadcast((pthread_cond_t *)(void *)cv);
}

int bs_vk_cond_timedwait_ms(bs_vk_cond_t *cv, bs_vk_mutex_t *m, uint32_t timeout_ms) {
    if (!cv || !m) return 0;
    pthread_cond_t  *c   = (pthread_cond_t *)(void *)cv;
    pthread_mutex_t *mtx = (pthread_mutex_t *)(void *)m;
    if (timeout_ms == BS_VK_OS_WAIT_INFINITE) {
        return (pthread_cond_wait(c, mtx) == 0) ? 1 : 0;
    }
    struct timespec rel;
    rel.tv_sec  = (time_t)(timeout_ms / 1000u);
    rel.tv_nsec = (long)((timeout_ms % 1000u) * 1000000u);
    return (pthread_cond_timedwait_relative_np(c, mtx, &rel) == 0) ? 1 : 0;
}

uint64_t bs_vk_os_time_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0ull;
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

int bs_vk_os_getenv(const char *name, char *buf, size_t cap) {
    if (!name || !buf || cap == 0u) return 0;
    buf[0] = '\0';
    const char *v = getenv(name);
    if (!v || !v[0]) return 0;
    size_t len = strlen(v);
    if (len >= cap) return 0;
    (void)bs_mem_copy(NULL, buf, cap, v, len + 1u);
    return 1;
}

uint64_t bs_vk_os_tid(void) {
    uint64_t tid = 0ull;
    (void)pthread_threadid_np(NULL, &tid);
    return tid;
}

void bs_vk_os_prog_name(char *buf, size_t cap) {
    if (!buf || cap == 0u) return;
    buf[0] = '\0';
    const char *p = getprogname();
    if (!p || !p[0]) return;
    size_t len = strlen(p);
    if (len >= cap) len = cap - 1u;
    (void)bs_mem_copy(NULL, buf, cap, p, len);
    buf[len] = '\0';
}

int32_t bs_vk_os_atomic_xchg_i32(volatile int32_t *ptr, int32_t val) {
    if (!ptr) return 0;
    return __atomic_exchange_n(ptr, val, __ATOMIC_SEQ_CST);
}

int32_t bs_vk_os_atomic_inc_i32(volatile int32_t *ptr) {
    if (!ptr) return 0;
    return __atomic_add_fetch(ptr, 1, __ATOMIC_SEQ_CST);
}

int bs_vk_os_needs_guest_uma_backing(void) {
    return 0;
}
