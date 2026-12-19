/*
 * Blacksmith/wine/vk_pe/bs_vk_pe_interop.h
 * Sealed Pure-C11 internal interop ABI exported by Blacksmith vulkan-1.dll
 * for vendor upscaler / frame-gen PE shims (libxess.dll, amd_fidelityfx_vk.dll, _nvngx.dll).
 *
 * ZERO Metal/ObjC headers. ZERO static inline functions.
 */
#ifndef BS_VK_PE_INTEROP_H
#define BS_VK_PE_INTEROP_H

#include "bs_abi_gpu_wire.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Resolve a Blacksmith VkImage or VkImageView handle to its virtual subsys_vk texture (slot, gen). */
int   bs_vk_pe_resolve_image(uint64_t vk_image_or_view, uint32_t *out_slot, uint32_t *out_gen);

/* Splice a MetalFX encode command directly into a recording VkCommandBuffer at the exact call point. */
int   bs_vk_pe_record_fx_encode(void *vk_cmdbuf, const bs_core_fx_encode_t *params);

/* Query Blacksmith VK_FEAT_V14_* capability bits (RT, SampleLocs, MetalFX, M5 FrameInterp). */
int   bs_vk_pe_get_device_caps(void *vk_dev, uint32_t *out_feat_v14);

#ifdef __cplusplus
}
#endif

#endif /* BS_VK_PE_INTEROP_H */
