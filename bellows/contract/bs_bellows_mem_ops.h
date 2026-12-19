/*
 * Blacksmith/bellows/contract/bs_bellows_mem_ops.h
 * Sealed Pure-C23 Host & PE Memory Operations API (Bellows Single Source of Truth).
 *
 * ZERO Metal, ObjC, AppKit, Vulkan, Win32, or bs_core.h dependencies;
 * ZERO static inline functions; ZERO mutable globals.
 *
 * Included by core/include/bs_mem.h and usable directly by standalone boxes
 * (bellows/, nibbler/, window/, wine/drv/, wine/msync/, and Win32 PE frontends)
 * so 100% of host copy/zero/fill/cmp/find/alloc/free operations flow through Bellows.
 */
#ifndef BS_BELLOWS_MEM_OPS_H
#define BS_BELLOWS_MEM_OPS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef BS_CORE_OK
#define BS_CORE_OK          0
#endif
#ifndef BS_CORE_ERR_INVALID
#define BS_CORE_ERR_INVALID -41
#endif

/* Opaque handle (offset-0 host_counters owned by Bellows) */
typedef struct bs_core_mem bs_mem_t;

typedef struct bs_mem_host_stats {
    uint64_t host_allocs_total;
    uint64_t host_bytes_live;
    uint64_t host_bytes_peak;
    uint64_t copy_bytes_total;
} bs_mem_host_stats_t;

bs_mem_t *bs_mem_host_ctx_create(void);
void      bs_mem_host_ctx_destroy(bs_mem_t *mem);
void      bs_mem_host_get_stats(const bs_mem_t *mem, bs_mem_host_stats_t *out);

void *bs_mem_host_alloc(bs_mem_t *mem, uint64_t bytes, uint32_t align);
void *bs_mem_host_calloc(bs_mem_t *mem, uint64_t count, uint64_t elem_size);
void *bs_mem_host_realloc(bs_mem_t *mem, void *ptr, uint64_t new_bytes, uint32_t align);
void  bs_mem_host_free(bs_mem_t *mem, void *ptr);
void *bs_mem_host_vm_alloc(bs_mem_t *mem, uint64_t bytes, uint64_t *out_aligned_bytes);
void  bs_mem_host_vm_free(bs_mem_t *mem, void *ptr, uint64_t aligned_bytes);

int   bs_mem_copy(bs_mem_t *mem, void *dst, uint64_t dst_cap,
                  const void *src, uint64_t byte_len);
int   bs_mem_zero(bs_mem_t *mem, void *dst, uint64_t byte_len);
int   bs_mem_fill(bs_mem_t *mem, void *dst, uint8_t value, uint64_t byte_len);
[[gnu::pure]] int bs_mem_cmp(const void *a, const void *b, uint64_t byte_len);
[[gnu::pure]] const void *bs_mem_find(const void *haystack, uint64_t haystack_len,
                                      const void *needle, uint64_t needle_len);

#ifdef __cplusplus
}
#endif

#endif /* BS_BELLOWS_MEM_OPS_H */
