/*
 * Blacksmith/bellows/contract/bs_bellows_mem_scratch.h
 * Sealed Pure-C23 Per-Instance Host Scratch Bump Pool API (Bellows).
 *
 * Opaque handle hiding pthread_key_t, locks, and refcounted thread buffers
 * strictly inside bellows/src/bs_bellows_mem_scratch.c. ZERO Metal, ZERO Objective-C,
 * ZERO OS headers in public contract, ZERO mutable globals.
 */
#ifndef BS_BELLOWS_MEM_SCRATCH_H
#define BS_BELLOWS_MEM_SCRATCH_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bs_scratch_pool bs_scratch_pool_t;

bs_scratch_pool_t *bs_scratch_pool_create(void);
void               bs_scratch_pool_destroy(bs_scratch_pool_t *pool);
void              *bs_scratch_pool_alloc(bs_scratch_pool_t *pool,
                                         uint32_t bytes, uint32_t align);

#ifdef __cplusplus
}
#endif

#endif /* BS_BELLOWS_MEM_SCRATCH_H */
