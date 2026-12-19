/*
 * Blacksmith/wine/vk_pe/bs_vk_fe_pipeline.h
 * Layer-4b narrow Pipeline handle resolver boundary.
 */
#ifndef BS_VK_FE_PIPELINE_H
#define BS_VK_FE_PIPELINE_H

#include <vulkan/vulkan.h>
#include <stdint.h>
#include "bs_abi_vk_wire.h"

#ifdef __cplusplus
extern "C" {
#endif

int                    bs_vk_fe_pipe_resolve(VkPipeline pipe, uint32_t *out_id, uint32_t *out_is_compute);
VkResult               bs_vk_fe_pipe_alloc_rt(VkDevice device, uint32_t *out_vrt_id, VkPipeline *out_pipe);
void                   bs_vk_fe_pipe_free_rt_handle(VkDevice device, VkPipeline pipe);
VkPipelineCreateFlags2 bs_vk_fe_resolve_pipe_flags2(const void *pNext, VkPipelineCreateFlags legacy_flags);
void     bs_vk_fe_pipe_pack_stage_common(VkDevice device, const VkPipelineShaderStageCreateInfo *st,
                                         const void *pipe_pnext, uint32_t *out_mod_id,
                                         VkShaderModule *out_tmp_mod, uint32_t *out_spec_cnt,
                                         vk_wire_spec_const_t out_specs[VK_WIRE_MAX_SPECS],
                                         uint32_t *out_robust, char out_entry[VK_WIRE_MAX_ENTRY_NAME]);

#ifdef __cplusplus
}
#endif

#endif /* BS_VK_FE_PIPELINE_H */
