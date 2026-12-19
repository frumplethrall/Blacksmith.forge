/*
 * Blacksmith/wine/vk_pe/bs_vk_fe_cmdbuf.h
 * Layer-5a narrow CommandBuffer encoding & batch submission boundary.
 * Replaces long parameter lists and control-coupling flags with cohesive POD descriptors.
 */
#ifndef BS_VK_FE_CMDBUF_H
#define BS_VK_FE_CMDBUF_H

#include <vulkan/vulkan.h>
#include "bs_abi_vk_wire.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bs_vk_fe_barrier_desc {
    uint32_t        wire_flags;
    uint64_t        src_stage;
    uint64_t        dst_stage;
    uint64_t        src_access;
    uint64_t        dst_access;
    uint32_t        dep_flags;
    uint32_t        mem_cnt;
    uint32_t        buf_cnt;
    uint32_t        img_cnt;
    uint32_t        event_cnt;
    const uint32_t *img_slots;
    uint32_t        inline_imgs;
} bs_vk_fe_barrier_desc_t;

typedef struct bs_vk_fe_bind_vbs_desc {
    uint32_t            first_binding;
    uint32_t            binding_count;
    const VkBuffer     *buffers;
    const VkDeviceSize *offsets;
    const VkDeviceSize *sizes;
} bs_vk_fe_bind_vbs_desc_t;

typedef struct bs_vk_fe_bind_ds_desc {
    VkShaderStageFlags     stage_flags;
    VkPipelineLayout       layout;
    uint32_t               first_set;
    uint32_t               set_count;
    const VkDescriptorSet *sets;
    uint32_t               dyn_count;
    const uint32_t        *dyn_offsets;
} bs_vk_fe_bind_ds_desc_t;

VkDevice        bs_vk_fe_cmdbuf_dev(VkCommandBuffer cb);
uint32_t        bs_vk_fe_cmd_retain_pipe_layout(VkCommandBuffer cb, VkPipelineLayout layout);
void           *bs_vk_fe_cmd_alloc_pkt(VkCommandBuffer cb, uint16_t op, uint32_t bytes);
void            bs_vk_fe_cmd_emit_hdr_only(VkCommandBuffer cb, uint16_t op);
void            bs_vk_fe_cmd_emit_dyn_state(VkCommandBuffer cb, const vk_cmd_set_dyn_state_t *src);
void            bs_vk_fe_cmd_emit_raster_state(VkCommandBuffer cb, const vk_cmd_set_raster_state_t *src);
void            bs_vk_fe_cmd_emit_barrier(VkCommandBuffer cb, const bs_vk_fe_barrier_desc_t *desc);
void            bs_vk_fe_cmd_emit_dep_info2(VkCommandBuffer cb, uint32_t wire_flags,
                                            uint32_t event_cnt, const VkDependencyInfo *pDependencyInfo);
void            bs_vk_fe_cmd_emit_event_op(VkCommandBuffer cb, VkEvent ev,
                                           uint32_t set_val, uint64_t stage_mask);
void            bs_vk_fe_cmd_write_timestamp(VkCommandBuffer cb, VkQueryPool qp,
                                             uint32_t query, uint64_t stage_mask);
void            bs_vk_fe_cmd_emit_query_indexed(VkCommandBuffer cb, VkQueryPool qp, uint32_t op,
                                                uint32_t query, uint32_t flags, uint32_t stream_index);
void            bs_vk_fe_cmd_bind_vbs(VkCommandBuffer cb, const bs_vk_fe_bind_vbs_desc_t *desc);
void            bs_vk_fe_cmd_bind_ib_raw(VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off,
                                         VkDeviceSize sz, VkIndexType it);
void            bs_vk_fe_cmd_bind_ds_stages(VkCommandBuffer cb, const bs_vk_fe_bind_ds_desc_t *desc);
void            bs_vk_fe_cmd_draw_indirect(VkCommandBuffer cb, uint16_t op, VkBuffer buf,
                                           VkDeviceSize off, uint32_t draw_count,
                                           uint32_t stride, uint32_t default_stride);
void            bs_vk_fe_cmd_draw_indirect_count(VkCommandBuffer cb, uint16_t op, VkBuffer buf,
                                                 VkDeviceSize off, VkBuffer count_buf,
                                                 VkDeviceSize count_off, uint32_t max_draw_count,
                                                 uint32_t stride, uint32_t default_stride);
void            bs_vk_fe_pack_img_copy_region(vk_cmd_copy_img_t *c, uint16_t op,
                                              uint32_t src_slot, uint32_t dst_slot,
                                              const VkImageSubresourceLayers *src_sub,
                                              const VkOffset3D *src_off,
                                              const VkImageSubresourceLayers *dst_sub,
                                              const VkOffset3D *dst_off,
                                              const VkExtent3D *ext);
VkResult        bs_vk_fe_cmdbuf_submit_batch(VkDevice dev, uint64_t submit_seq,
                                             uint32_t count, const VkCommandBuffer *cbs);

#ifdef __cplusplus
}
#endif

#endif /* BS_VK_FE_CMDBUF_H */
