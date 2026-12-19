/*
 * Blacksmith/wine/vk_pe/bs_vk_fe_pnext.h
 * Sealed Layer-0 leaf module: compiler-checked typed pNext chain filler for
 * vkGetPhysicalDeviceProperties2 and vkGetPhysicalDeviceFeatures2.
 * Shared across Win64 PE, ARM64EC PE, and Darwin Vulkan ICD using real
 * <vulkan/vulkan.h> struct member names (zero hand-computed byte offsets).
 */
#ifndef BS_VK_FE_PNEXT_H
#define BS_VK_FE_PNEXT_H

#include "bs_abi_vk_wire.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BS_VK_FE_PNEXT_MAX_HOPS 1024u

void bs_vk_fe_pnext_fill_props(void *pNext,
                               const vk_ans_props_pkt_t *caps,
                               const vk_wire_ext_props_t *ep);

void bs_vk_fe_pnext_fill_core_feats(void *core_feats,
                                    const vk_ans_props_pkt_t *caps);

void bs_vk_fe_pnext_fill_feats(void *pNext,
                               const vk_ans_props_pkt_t *caps);

typedef struct bs_vk_fe_pnext_feat_fail {
    uint32_t sType;
    uint32_t field_idx;
} bs_vk_fe_pnext_feat_fail_t;

/* Validate requested pNext feature structs against host caps (returns 1 if valid, 0 + out_fail otherwise). */
int  bs_vk_fe_pnext_validate_feats(const void *pNext,
                                   const vk_ans_props_pkt_t *caps,
                                   bs_vk_fe_pnext_feat_fail_t *out_fail);

#ifdef __cplusplus
}
#endif

#endif /* BS_VK_FE_PNEXT_H */
