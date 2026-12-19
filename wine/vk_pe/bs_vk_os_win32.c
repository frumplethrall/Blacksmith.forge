/*
 * Blacksmith/wine/vk_pe/bs_vk_os_win32.c
 * Win32 PE implementation of bs_vk_os.h (SRWLOCK / CRITICAL_SECTION / QPC / Win32 API).
 * ZERO mutable globals.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "bs_vk_os.h"
#include "bs_bellows_mem_ops.h"

#include <string.h>

_Static_assert(sizeof(SRWLOCK) <= sizeof(bs_vk_mutex_t), "bs_vk_mutex_t too small for SRWLOCK");
_Static_assert(_Alignof(SRWLOCK) <= _Alignof(bs_vk_mutex_t), "bs_vk_mutex_t alignment insufficient");
_Static_assert(sizeof(CRITICAL_SECTION) <= sizeof(bs_vk_rmutex_t), "bs_vk_rmutex_t too small for CRITICAL_SECTION");
_Static_assert(_Alignof(CRITICAL_SECTION) <= _Alignof(bs_vk_rmutex_t), "bs_vk_rmutex_t alignment insufficient");
_Static_assert(sizeof(CONDITION_VARIABLE) <= sizeof(bs_vk_cond_t), "bs_vk_cond_t too small for CONDITION_VARIABLE");
_Static_assert(_Alignof(CONDITION_VARIABLE) <= _Alignof(bs_vk_cond_t), "bs_vk_cond_t alignment insufficient");

void bs_vk_mutex_init(bs_vk_mutex_t *m) {
    if (!m) return;
    (void)bs_mem_zero(NULL, m, sizeof(*m));
    InitializeSRWLock((PSRWLOCK)(void *)m);
}

void bs_vk_mutex_destroy(bs_vk_mutex_t *m) {
    (void)m;
}

void bs_vk_mutex_lock(bs_vk_mutex_t *m) {
    if (!m) return;
    AcquireSRWLockExclusive((PSRWLOCK)(void *)m);
}

void bs_vk_mutex_unlock(bs_vk_mutex_t *m) {
    if (!m) return;
    ReleaseSRWLockExclusive((PSRWLOCK)(void *)m);
}

void bs_vk_rmutex_init(bs_vk_rmutex_t *m) {
    if (!m) return;
    (void)bs_mem_zero(NULL, m, sizeof(*m));
    InitializeCriticalSection((LPCRITICAL_SECTION)(void *)m);
}

void bs_vk_rmutex_destroy(bs_vk_rmutex_t *m) {
    if (!m) return;
    DeleteCriticalSection((LPCRITICAL_SECTION)(void *)m);
}

void bs_vk_rmutex_lock(bs_vk_rmutex_t *m) {
    if (!m) return;
    EnterCriticalSection((LPCRITICAL_SECTION)(void *)m);
}

void bs_vk_rmutex_unlock(bs_vk_rmutex_t *m) {
    if (!m) return;
    LeaveCriticalSection((LPCRITICAL_SECTION)(void *)m);
}

void bs_vk_cond_init(bs_vk_cond_t *cv) {
    if (!cv) return;
    (void)bs_mem_zero(NULL, cv, sizeof(*cv));
    InitializeConditionVariable((PCONDITION_VARIABLE)(void *)cv);
}

void bs_vk_cond_destroy(bs_vk_cond_t *cv) {
    (void)cv;
}

void bs_vk_cond_broadcast(bs_vk_cond_t *cv) {
    if (!cv) return;
    WakeAllConditionVariable((PCONDITION_VARIABLE)(void *)cv);
}

int bs_vk_cond_timedwait_ms(bs_vk_cond_t *cv, bs_vk_mutex_t *m, uint32_t timeout_ms) {
    if (!cv || !m) return 0;
    DWORD ms = (timeout_ms == BS_VK_OS_WAIT_INFINITE) ? INFINITE : (DWORD)timeout_ms;
    return SleepConditionVariableSRW((PCONDITION_VARIABLE)(void *)cv,
                                     (PSRWLOCK)(void *)m, ms, 0u) ? 1 : 0;
}

uint64_t bs_vk_os_time_ns(void) {
    LARGE_INTEGER cnt, freq;
    if (!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0) return 0ull;
    if (!QueryPerformanceCounter(&cnt) || cnt.QuadPart < 0) return 0ull;
    uint64_t c = (uint64_t)cnt.QuadPart;
    uint64_t f = (uint64_t)freq.QuadPart;
    uint64_t sec = c / f;
    uint64_t rem = c % f;
    return sec * 1000000000ull + (rem * 1000000000ull) / f;
}

int bs_vk_os_getenv(const char *name, char *buf, size_t cap) {
    if (!name || !buf || cap == 0u) return 0;
    buf[0] = '\0';
    DWORD n = GetEnvironmentVariableA(name, buf, (DWORD)cap);
    return (n > 0u && n < (DWORD)cap && buf[0] != '\0') ? 1 : 0;
}

uint64_t bs_vk_os_tid(void) {
    return (uint64_t)GetCurrentThreadId();
}

void bs_vk_os_prog_name(char *buf, size_t cap) {
    if (!buf || cap == 0u) return;
    buf[0] = '\0';
    char exe[512];
    DWORD n = GetModuleFileNameA(NULL, exe, (DWORD)sizeof(exe));
    if (n == 0u || n >= (DWORD)sizeof(exe)) return;
    const char *base = exe;
    for (const char *p = exe; *p; p++) {
        if (*p == '\\' || *p == '/') base = p + 1;
    }
    size_t blen = strlen(base);
    if (blen >= cap) blen = cap - 1u;
    (void)bs_mem_copy(NULL, buf, cap, base, blen);
    buf[blen] = '\0';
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
#if defined(__i386__) || defined(_M_IX86)
    return 1;
#else
    return 0;
#endif
}
