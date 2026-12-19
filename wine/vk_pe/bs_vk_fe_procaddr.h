/*
 * Blacksmith/wine/vk_pe/bs_vk_fe_procaddr.h
 * Narrow Pure-C11 proc-address lookup boundary between ProcAddr (Layer 7),
 * Platform WSI Vulkan adapters (Layer 6), and Darwin ICD entry (Layer 8).
 */
#ifndef BS_VK_FE_PROCADDR_H
#define BS_VK_FE_PROCADDR_H

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*bs_vk_pfn_t)(void);

bs_vk_pfn_t bs_vk_fe_lookup_phys_dev_proc(const char *name);
bs_vk_pfn_t bs_vk_fe_platform_lookup_inst_proc(const char *name);
bs_vk_pfn_t bs_vk_fe_platform_lookup_phys_dev_proc(const char *name);
bs_vk_pfn_t bs_vk_fe_platform_lookup_dev_proc(const char *name, const char **out_req_ext);

#ifdef __cplusplus
}
#endif

#endif /* BS_VK_FE_PROCADDR_H */
