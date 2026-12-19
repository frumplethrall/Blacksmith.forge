/*
 * Blacksmith/core/src/bs_core_sync_pool.h
 * Core Lane 1 (rank 0): Pure-C23 dynamically growable geometric-slab handle pool.
 *
 * Shared Core-private primitive for all Option A handle tables across Core Lanes 1-5
 * (events, buffers, textures, samplers, heaps, RT AS, IO files, tensors, view pools,
 * rate maps, libs, PSOs, CPSOs, DS states, binary functions, VFTs, tile PSOs, IFTs,
 * ML PSOs, MetalFX scalers).
 *
 * Properties:
 *   - Pointer stability: allocated slabs are NEVER moved or freed until destroy, so
 *     concurrent striped-lock readers resolving core_slot_pool_at() never race realloc.
 *   - Lazy zero-overhead init: 0 bytes allocated until the first core_slot_pool_alloc().
 *   - Dynamic 32-bit handle scope up to CORE_SLOT_POOL_MAX_SLOTS (268,435,456 handles)
 *     bounded only by host RAM, with O(1) clz slab lookup and lock-free atomic bounds.
 *   - Pure C23: zero Objective-C, zero Metal, zero static inline (Gate A7).
 */
#ifndef BS_CORE_SYNC_POOL_H
#define BS_CORE_SYNC_POOL_H

#include "bs_bellows_lock.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CORE_SLOT_POOL_MAX_SLABS 24u
#define CORE_SLOT_POOL_MAX_SLOTS (1u << 28) /* 268,435,456 handles (fits 32-bit slot ID) */

/* Cache-line-isolated mutex stripe for Apple Silicon (128-byte L1/L2 lines). */
typedef struct core_padded_lock {
    bs_lock_t lock;
    uint8_t   _pad[128u - sizeof(bs_lock_t)];
} core_padded_lock_t;
_Static_assert(sizeof(core_padded_lock_t) == 128u, "core_padded_lock_t must span 128 bytes");

typedef struct core_slot_pool {
    /* Read-mostly hot lookup half (cap + base_shift + elem_size + slabs[0..13] share line 0). */
    uint32_t  cap;                             /* Atomic committed slot count (power of two or 0) */
    uint32_t  base_shift;                      /* Slab 0 = 1<<base_shift; slab k>=1 = 1<<(base_shift+k-1) */
    uint32_t  elem_size;
    uint32_t  slot_kind;
    void     *slabs[CORE_SLOT_POOL_MAX_SLABS]; /* Published before cap; immutable until destroy */
    /* Explicit 128-byte separator prevents false sharing regardless of parent struct alignment. */
    uint8_t   _rw_pad[128u];
    /* Write-mostly alloc/free half. */
    bs_lock_t alloc_lock;
    uint32_t  free_cap;
    uint32_t  free_top;
    uint32_t  next_fresh;                      /* Atomic exclusive upper bound of ever-allocated slots (>= 1) */
    uint32_t *free_stack;                      /* Dynamic LIFO freelist grown under alloc_lock */
} core_slot_pool_t;

void     core_slot_pool_init(core_slot_pool_t *p, uint32_t elem_size,
                             uint32_t base_shift, uint32_t slot_kind);
void     core_slot_pool_destroy(core_slot_pool_t *p);
uint32_t core_slot_pool_alloc(core_slot_pool_t *p);
void     core_slot_pool_free(core_slot_pool_t *p, uint32_t slot);
void    *core_slot_pool_at(const core_slot_pool_t *p, uint32_t slot);
uint32_t core_slot_pool_high_water(const core_slot_pool_t *p);

#ifdef __cplusplus
}
#endif

#endif /* BS_CORE_SYNC_POOL_H */
