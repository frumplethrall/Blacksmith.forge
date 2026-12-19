/*
 * Blacksmith/wine/vk_pe/bs_vk_fe_resources.h
 * Layer-3 narrow resource handle resolver boundary (Buffers, Samplers,
 * QueryPools, Events, Heap0 memory usage).
 */
#ifndef BS_VK_FE_RESOURCES_H
#define BS_VK_FE_RESOURCES_H

#include <vulkan/vulkan.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int      bs_vk_fe_buf_resolve(VkBuffer buf, uint32_t *out_slot, uint32_t *out_gen,
                              uint32_t *out_byte_size);
uint64_t bs_vk_fe_mem_opaque_addr(VkDeviceMemory mem);
int      bs_vk_fe_sampler_resolve(VkSampler smp, uint32_t *out_slot, uint32_t *out_gen);
uint32_t bs_vk_fe_query_pool_id(VkQueryPool qp);
uint32_t bs_vk_fe_query_pool_val_count(VkQueryPool qp);
uint32_t bs_vk_fe_event_id(VkEvent ev);
void     bs_vk_fe_reset_query_pool(VkDevice dev, VkQueryPool qp, uint32_t first, uint32_t count);
VkResult bs_vk_fe_bind_img_plane(VkDevice d, VkImage i, VkDeviceMemory m, VkDeviceSize o,
                                 uint32_t plane_aspect);
VkResult bs_vk_fe_mem_get_win32_handle(VkDevice dev, VkDeviceMemory mem,
                                       uint32_t handle_type, uint64_t *out_handle);
VkResult bs_vk_fe_mem_query_win32_handle(VkDevice dev, uint32_t handle_type,
                                         uint64_t handle, uint32_t *out_mem_type_bits);

#ifdef __cplusplus
}
#endif

#endif /* BS_VK_FE_RESOURCES_H */
