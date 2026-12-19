/*
 * Blacksmith/wine/vk_pe/bs_vk_os.h
 * Sealed Pure-C11 OS abstraction for the shared Blacksmith Vulkan 1.4 frontend.
 *
 * ZERO <windows.h>, ZERO <pthread.h>, ZERO static inline functions.
 * Sync primitives use aligned opaque inline storage verified by _Static_assert
 * in each platform backend (bs_vk_os_win32.c / bs_vk_os_darwin.c).
 */
#ifndef BS_VK_OS_H
#define BS_VK_OS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_VK_OS_WAIT_INFINITE 0xFFFFFFFFu

typedef struct bs_vk_mutex {
    uint64_t opaque[8];
} bs_vk_mutex_t;

typedef struct bs_vk_rmutex {
    uint64_t opaque[8];
} bs_vk_rmutex_t;

typedef struct bs_vk_cond {
    uint64_t opaque[8];
} bs_vk_cond_t;

/* Non-recursive mutex (pairs with bs_vk_cond_t) */
void     bs_vk_mutex_init(bs_vk_mutex_t *m);
void     bs_vk_mutex_destroy(bs_vk_mutex_t *m);
void     bs_vk_mutex_lock(bs_vk_mutex_t *m);
void     bs_vk_mutex_unlock(bs_vk_mutex_t *m);

/* Recursive mutex */
void     bs_vk_rmutex_init(bs_vk_rmutex_t *m);
void     bs_vk_rmutex_destroy(bs_vk_rmutex_t *m);
void     bs_vk_rmutex_lock(bs_vk_rmutex_t *m);
void     bs_vk_rmutex_unlock(bs_vk_rmutex_t *m);

/* Condition variable */
void     bs_vk_cond_init(bs_vk_cond_t *cv);
void     bs_vk_cond_destroy(bs_vk_cond_t *cv);
void     bs_vk_cond_broadcast(bs_vk_cond_t *cv);
int      bs_vk_cond_timedwait_ms(bs_vk_cond_t *cv, bs_vk_mutex_t *m, uint32_t timeout_ms);

/* Monotonic clock, environment, thread/process identity, atomics */
uint64_t bs_vk_os_time_ns(void);
int      bs_vk_os_getenv(const char *name, char *buf, size_t cap);
uint64_t bs_vk_os_tid(void);
void     bs_vk_os_prog_name(char *buf, size_t cap);
int32_t  bs_vk_os_atomic_xchg_i32(volatile int32_t *ptr, int32_t val);
int32_t  bs_vk_os_atomic_inc_i32(volatile int32_t *ptr);
/* 1 on 32-bit WoW64 PE (guest-VA zero-copy Metal UMA backing required), 0 on 64-bit targets. */
int      bs_vk_os_needs_guest_uma_backing(void);

#ifdef __cplusplus
}
#endif

#endif /* BS_VK_OS_H */
