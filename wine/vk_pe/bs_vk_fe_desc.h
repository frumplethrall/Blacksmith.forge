/*
 * Blacksmith/wine/vk_pe/bs_vk_fe_desc.h
 * Layer-4a narrow RenderPass / PipelineLayout boundary.
 */
#ifndef BS_VK_FE_DESC_H
#define BS_VK_FE_DESC_H

#include <vulkan/vulkan.h>
#include "bs_abi_vk_wire.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bs_vk_fe_rp_desc {
    const vk_wire_rp_att_t *atts;
    uint32_t                att_cnt;
    const vk_wire_rp_sub_t *subs;
    uint32_t                sub_cnt;
    const vk_wire_rp_dep_t *deps;
    uint32_t                dep_cnt;
} bs_vk_fe_rp_desc_t;

uint32_t bs_vk_fe_pipe_layout_id(VkPipelineLayout layout);
uint32_t bs_vk_fe_pipe_layout_retain(VkPipelineLayout layout);
void     bs_vk_fe_pipe_layout_release(VkDevice d, VkPipelineLayout layout);
VkResult bs_vk_fe_rp_send_create(VkDevice dev, uint32_t rp_id, const bs_vk_fe_rp_desc_t *desc);
VkResult bs_vk_fe_rp_create_v2(VkDevice dev, const VkRenderPassCreateInfo2 *ci, VkRenderPass *out_rp);
void     bs_vk_fe_fb_fill_wire_att(vk_wire_fb_att_t *out, VkImageView view);
int      bs_vk_fe_dsl_stage_blob(VkDevice dev, const VkDescriptorSetLayoutCreateInfo *ci,
                                 uint32_t dsl_id, int include_imm,
                                 uint32_t *out_decl_cnt, uint32_t *out_is_uab,
                                 bs_vk_bulk_ref_t *out_ref);
void     bs_vk_fe_ds_pack_write_entry(vk_ds_write_ent_t *e, const VkWriteDescriptorSet *w,
                                      uint32_t ds_id, uint32_t j);

#ifdef __cplusplus
}
#endif

#endif /* BS_VK_FE_DESC_H */
