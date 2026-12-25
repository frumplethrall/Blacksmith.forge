/*
 * Blacksmith/wine/vk_icd/bs_vk_fe_wsi_darwin.c
 * macOS Khronos ICD VK_EXT_metal_surface adapter (Layer 6, compiled ONLY into
 * blacksmith_vk_icd.bsmith / blacksmith_vk_khronos.bsmith).
 * Calls downward into Layer-2 bs_vk_fe_inst_attach_native_window(), preserving
 * a strict acyclic call graph (Gate A13) with ZERO Objective-C/QuartzCore headers.
 */
#define VK_USE_PLATFORM_METAL_EXT
#include <vulkan/vulkan.h>

#include "bs_vk_fe_core.h"
#include "bs_vk_fe_procaddr.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

VKAPI_ATTR VkResult VKAPI_CALL
vkCreateMetalSurfaceEXT(VkInstance inst, const VkMetalSurfaceCreateInfoEXT *ci,
                        const VkAllocationCallbacks *al, VkSurfaceKHR *pSurf) {
    (void)al;
    if (pSurf) *pSurf = VK_NULL_HANDLE;
    if (!inst || !ci || !pSurf || !ci->pLayer) return VK_ERROR_INITIALIZATION_FAILED;
    bs_vk_fe_inst_attach_native_window(inst, (void *)ci->pLayer);
    *pSurf = (VkSurfaceKHR)(uintptr_t)inst;
    return VK_SUCCESS;
}

bs_vk_pfn_t bs_vk_fe_platform_lookup_inst_proc(const char *name) {
    if (!name) return NULL;
    if (strcmp(name, "vkCreateMetalSurfaceEXT") == 0) {
        return (bs_vk_pfn_t)(void *)vkCreateMetalSurfaceEXT;
    }
    return NULL;
}

bs_vk_pfn_t bs_vk_fe_platform_lookup_phys_dev_proc(const char *name) {
    (void)name;
    return NULL;
}

bs_vk_pfn_t bs_vk_fe_platform_lookup_dev_proc(const char *name, const char **out_req_ext) {
    (void)name;
    if (out_req_ext) *out_req_ext = NULL;
    return NULL;
}
