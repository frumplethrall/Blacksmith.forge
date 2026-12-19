/*
 * Blacksmith/bellows/src/bs_bellows_mem_host.c
 * Single-Source-of-Truth Pure-C23 Host & PE Memory Primitive Owner (Bellows).
 *
 * Owns 100% of host/PE aligned allocations, bounds-checked byte copies,
 * zero/fill operations, and byte comparisons across all Blacksmith C4 boxes
 * (bellows, nibbler, core, window, forge, wine native, and Win32 PE frontends).
 *
 * Zero Metal, ObjC, AppKit, Win32, or Vulkan headers; zero mutable globals.
 */
#include "bs_bellows_mem_ops.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
/* Direct kernel32 page-VM imports (zero <windows.h> header leak into Bellows). */
__declspec(dllimport) void *__stdcall VirtualAlloc(void *addr, size_t size,
                                                   unsigned long alloc_type,
                                                   unsigned long protect);
__declspec(dllimport) int __stdcall VirtualFree(void *addr, size_t size,
                                                unsigned long free_type);
#define BS_MEM_WIN32_COMMIT_RESERVE 0x3000ul
#define BS_MEM_WIN32_PAGE_READWRITE 0x04ul
#define BS_MEM_WIN32_MEM_RELEASE    0x8000ul
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

#define BS_MEM_HOST_MAGIC           0x42534D48u /* 'BSMH' */
#define BS_MEM_HOST_VM_PAGE_DEFAULT 16384ull

static uint64_t bs_mem_host_vm_page_sz(void) {
#ifdef _WIN32
    return BS_MEM_HOST_VM_PAGE_DEFAULT;
#else
    long ps = sysconf(_SC_PAGESIZE);
    if (ps > 0 && ((uint64_t)ps & ((uint64_t)ps - 1ull)) == 0ull) {
        return (uint64_t)ps;
    }
    return BS_MEM_HOST_VM_PAGE_DEFAULT;
#endif
}

/* Offset-0 counter block owned by Bellows bs_mem_t. */
typedef bs_mem_host_stats_t bs_mem_host_counters_t;

typedef struct bs_mem_host_hdr {
    uint64_t bytes;
    uint32_t raw_off;
    uint32_t magic;
} bs_mem_host_hdr_t;

bs_mem_t *bs_mem_host_ctx_create(void) {
    return (bs_mem_t *)bs_mem_host_calloc(nullptr, 1ull, sizeof(bs_mem_host_counters_t));
}

void bs_mem_host_ctx_destroy(bs_mem_t *mem) {
    if (!mem) return;
    bs_mem_host_free(nullptr, mem);
}

void bs_mem_host_get_stats(const bs_mem_t *mem, bs_mem_host_stats_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!mem) return;
    const bs_mem_host_counters_t *c = (const bs_mem_host_counters_t *)mem;
    out->host_allocs_total = __atomic_load_n(&c->host_allocs_total, __ATOMIC_RELAXED);
    out->host_bytes_live   = __atomic_load_n(&c->host_bytes_live, __ATOMIC_RELAXED);
    out->host_bytes_peak   = __atomic_load_n(&c->host_bytes_peak, __ATOMIC_RELAXED);
    out->copy_bytes_total  = __atomic_load_n(&c->copy_bytes_total, __ATOMIC_RELAXED);
}

static void bs_mem_host_note_alloc(bs_mem_t *mem, uint64_t bytes) {
    if (!mem) return;
    bs_mem_host_counters_t *c = (bs_mem_host_counters_t *)mem;
    __atomic_fetch_add(&c->host_allocs_total, 1ull, __ATOMIC_RELAXED);
    uint64_t live = __atomic_add_fetch(&c->host_bytes_live, bytes, __ATOMIC_RELAXED);
    uint64_t peak = __atomic_load_n(&c->host_bytes_peak, __ATOMIC_RELAXED);
    while (live > peak &&
           !__atomic_compare_exchange_n(&c->host_bytes_peak, &peak, live,
                                        true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
    }
}

static void bs_mem_host_note_free(bs_mem_t *mem, uint64_t bytes) {
    if (!mem) return;
    bs_mem_host_counters_t *c = (bs_mem_host_counters_t *)mem;
    uint64_t cur = __atomic_load_n(&c->host_bytes_live, __ATOMIC_RELAXED);
    for (;;) {
        uint64_t next = (cur > bytes) ? (cur - bytes) : 0ull;
        if (__atomic_compare_exchange_n(&c->host_bytes_live, &cur, next,
                                        true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            break;
        }
    }
}

void *bs_mem_host_alloc(bs_mem_t *mem, uint64_t bytes, uint32_t align) {
    if (bytes == 0ull) return nullptr;
    uint32_t al = (align >= 16u) ? align : 16u;
    if ((al & (al - 1u)) != 0u) return nullptr;
    uint64_t overhead = (uint64_t)sizeof(bs_mem_host_hdr_t) + (uint64_t)al;
    if (bytes > UINT64_MAX - overhead) return nullptr;
    void *raw = malloc((size_t)(bytes + overhead));
    if (!raw) return nullptr;

    uintptr_t base    = (uintptr_t)raw + sizeof(bs_mem_host_hdr_t);
    uintptr_t aligned = (base + (uintptr_t)(al - 1u)) & ~(uintptr_t)(al - 1u);
    bs_mem_host_hdr_t *hdr = (bs_mem_host_hdr_t *)(aligned - sizeof(bs_mem_host_hdr_t));
    hdr->bytes   = bytes;
    hdr->raw_off = (uint32_t)(aligned - (uintptr_t)raw);
    hdr->magic   = BS_MEM_HOST_MAGIC;

    bs_mem_host_note_alloc(mem, bytes);
    return (void *)aligned;
}

void *bs_mem_host_calloc(bs_mem_t *mem, uint64_t count, uint64_t elem_size) {
    if (count == 0ull || elem_size == 0ull) return nullptr;
    if (count > UINT64_MAX / elem_size) return nullptr;
    uint64_t total = count * elem_size;
    void *p = bs_mem_host_alloc(mem, total, 16u);
    if (p) memset(p, 0, (size_t)total);
    return p;
}

void *bs_mem_host_realloc(bs_mem_t *mem, void *ptr, uint64_t new_bytes, uint32_t align) {
    if (!ptr) return bs_mem_host_alloc(mem, new_bytes, align);
    if (new_bytes == 0ull) {
        bs_mem_host_free(mem, ptr);
        return nullptr;
    }
    bs_mem_host_hdr_t *hdr = (bs_mem_host_hdr_t *)((uintptr_t)ptr - sizeof(bs_mem_host_hdr_t));
    if (hdr->magic != BS_MEM_HOST_MAGIC) return nullptr;
    uint64_t old_bytes = hdr->bytes;
    void *np = bs_mem_host_alloc(mem, new_bytes, align);
    if (!np) return nullptr;
    uint64_t cp = (old_bytes < new_bytes) ? old_bytes : new_bytes;
    if (cp > 0ull) {
        memmove(np, ptr, (size_t)cp);
        if (mem) {
            bs_mem_host_counters_t *c = (bs_mem_host_counters_t *)mem;
            __atomic_fetch_add(&c->copy_bytes_total, cp, __ATOMIC_RELAXED);
        }
    }
    bs_mem_host_free(mem, ptr);
    return np;
}

void bs_mem_host_free(bs_mem_t *mem, void *ptr) {
    if (!ptr) return;
    bs_mem_host_hdr_t *hdr = (bs_mem_host_hdr_t *)((uintptr_t)ptr - sizeof(bs_mem_host_hdr_t));
    if (hdr->magic != BS_MEM_HOST_MAGIC) return;
    uint64_t bytes = hdr->bytes;
    uint32_t off   = hdr->raw_off;
    hdr->magic     = 0u;
    bs_mem_host_note_free(mem, bytes);
    free((uint8_t *)ptr - off);
}

void *bs_mem_host_vm_alloc(bs_mem_t *mem, uint64_t bytes, uint64_t *out_aligned_bytes) {
    if (out_aligned_bytes) *out_aligned_bytes = 0ull;
    uint64_t page_sz = bs_mem_host_vm_page_sz();
    if (bytes == 0ull || bytes > UINT64_MAX - (page_sz - 1ull)) return nullptr;
    uint64_t aligned = (bytes + (page_sz - 1ull)) & ~(page_sz - 1ull);
    if (aligned > (uint64_t)SIZE_MAX) return nullptr;

#ifdef _WIN32
    void *p = VirtualAlloc(nullptr, (size_t)aligned,
                           BS_MEM_WIN32_COMMIT_RESERVE, BS_MEM_WIN32_PAGE_READWRITE);
#else
    void *p = mmap(nullptr, (size_t)aligned, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) p = nullptr;
#endif
    if (!p) return nullptr;
    bs_mem_host_note_alloc(mem, aligned);
    if (out_aligned_bytes) *out_aligned_bytes = aligned;
    return p;
}

void bs_mem_host_vm_free(bs_mem_t *mem, void *ptr, uint64_t aligned_bytes) {
    if (!ptr || aligned_bytes == 0ull) return;
    bs_mem_host_note_free(mem, aligned_bytes);
#ifdef _WIN32
    (void)VirtualFree(ptr, 0u, BS_MEM_WIN32_MEM_RELEASE);
#else
    (void)munmap(ptr, (size_t)aligned_bytes);
#endif
}

int bs_mem_copy(bs_mem_t *mem, void *dst, uint64_t dst_cap,
                const void *src, uint64_t byte_len) {
    if (byte_len == 0ull) return BS_CORE_OK;
    if (!dst || !src || byte_len > dst_cap) return BS_CORE_ERR_INVALID;
    memmove(dst, src, (size_t)byte_len);
    if (mem) {
        bs_mem_host_counters_t *c = (bs_mem_host_counters_t *)mem;
        __atomic_fetch_add(&c->copy_bytes_total, byte_len, __ATOMIC_RELAXED);
    }
    return BS_CORE_OK;
}

int bs_mem_zero(bs_mem_t *mem, void *dst, uint64_t byte_len) {
    (void)mem;
    if (byte_len == 0ull) return BS_CORE_OK;
    if (!dst) return BS_CORE_ERR_INVALID;
    memset(dst, 0, (size_t)byte_len);
    return BS_CORE_OK;
}

int bs_mem_fill(bs_mem_t *mem, void *dst, uint8_t value, uint64_t byte_len) {
    (void)mem;
    if (byte_len == 0ull) return BS_CORE_OK;
    if (!dst) return BS_CORE_ERR_INVALID;
    memset(dst, (int)value, (size_t)byte_len);
    return BS_CORE_OK;
}

int bs_mem_cmp(const void *a, const void *b, uint64_t byte_len) {
    if (byte_len == 0ull) return 0;
    if (!a || !b) return (a == b) ? 0 : (a ? 1 : -1);
    return memcmp(a, b, (size_t)byte_len);
}

const void *bs_mem_find(const void *haystack, uint64_t haystack_len,
                        const void *needle, uint64_t needle_len) {
    if (!haystack || !needle || needle_len == 0ull || needle_len > haystack_len) return nullptr;
    const uint8_t *h = (const uint8_t *)haystack;
    const uint8_t *n = (const uint8_t *)needle;
    uint64_t limit = haystack_len - needle_len;
    uint8_t first = n[0];
    for (uint64_t i = 0ull; i <= limit; ) {
        const uint8_t *hit = (const uint8_t *)memchr(h + i, (int)first, (size_t)(limit - i + 1ull));
        if (!hit) return nullptr;
        uint64_t off = (uint64_t)(hit - h);
        if (needle_len == 1ull || memcmp(hit, n, (size_t)needle_len) == 0) return hit;
        i = off + 1ull;
    }
    return nullptr;
}
