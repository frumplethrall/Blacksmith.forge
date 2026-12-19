/*
 * Blacksmith/wine/vk_pe/bs_vk_id_pool.h
 * Sealed Pure-C11 opaque thread-safe 16-bit and generational virtual ID pools.
 *
 * ZERO exposed struct bodies, ZERO mutexes in header, ZERO Vulkan dependency,
 * ZERO static inline functions. Independently unit-testable in isolation.
 */
#ifndef BS_VK_ID_POOL_H
#define BS_VK_ID_POOL_H

#include "bs_vk_ingress_client.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bs_vk_pool16   bs_vk_pool16_t;
typedef struct bs_vk_gen_pool bs_vk_gen_pool_t;

bs_vk_pool16_t   *bs_vk_pool16_create(uint32_t cap);
void              bs_vk_pool16_destroy(bs_vk_pool16_t *p);
uint32_t          bs_vk_pool16_alloc(bs_vk_pool16_t *p);
void              bs_vk_pool16_free(bs_vk_pool16_t *p, uint32_t id);

bs_vk_gen_pool_t *bs_vk_gen_pool_create(uint32_t cap, uint32_t skip_lo,
                                        uint32_t skip_hi, uint32_t init_free_cap);
void              bs_vk_gen_pool_destroy(bs_vk_gen_pool_t *p);
bs_vk_handle_t    bs_vk_gen_pool_alloc(bs_vk_gen_pool_t *p);
bs_vk_handle_t    bs_vk_gen_pool_alloc_top(bs_vk_gen_pool_t *p);
bs_vk_handle_t    bs_vk_gen_pool_claim(bs_vk_gen_pool_t *p, uint32_t wanted_id);
void              bs_vk_gen_pool_free(bs_vk_gen_pool_t *p, uint32_t id);

#ifdef __cplusplus
}
#endif

#endif /* BS_VK_ID_POOL_H */
