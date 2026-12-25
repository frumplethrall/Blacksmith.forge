/*
 * Blacksmith/wine/vk_pe/bs_vk_fe_wsi_win32.c
 * Win32 PE VK_KHR_win32_surface adapter (Layer 6, compiled ONLY into vulkan-1.dll).
 * Calls downward into Layer-2 bs_vk_fe_inst_attach_native_window(), breaking the
 * Win32 Layer-0 <-> Layer-2 mutual call cycle completely.
 */
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <vulkan/vulkan.h>

#include "bs_vk_fe_core.h"
#include "bs_vk_fe_resources.h"
#include "bs_vk_fe_procaddr.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

VKAPI_ATTR VkBool32 VKAPI_CALL vkGetPhysicalDeviceWin32PresentationSupportKHR(VkPhysicalDevice p, uint32_t qfi) {
    (void)p; (void)qfi;
    return VK_TRUE;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateWin32SurfaceKHR(VkInstance inst, const VkWin32SurfaceCreateInfoKHR *ci,
                                                       const VkAllocationCallbacks *al, VkSurfaceKHR *pSurf) {
    (void)al;
    if (pSurf) *pSurf = VK_NULL_HANDLE;
    if (!inst || !ci || !pSurf) return VK_ERROR_INITIALIZATION_FAILED;
    if (ci->hwnd) bs_vk_fe_inst_attach_native_window(inst, (void *)ci->hwnd);
    *pSurf = (VkSurfaceKHR)(uintptr_t)inst;
    return VK_SUCCESS;
}

bs_vk_pfn_t bs_vk_fe_platform_lookup_inst_proc(const char *name) {
    if (!name) return NULL;
    if (strcmp(name, "vkCreateWin32SurfaceKHR") == 0) {
        return (bs_vk_pfn_t)(void *)vkCreateWin32SurfaceKHR;
    }
    return NULL;
}

bs_vk_pfn_t bs_vk_fe_platform_lookup_phys_dev_proc(const char *name) {
    if (!name) return NULL;
    if (strcmp(name, "vkGetPhysicalDeviceWin32PresentationSupportKHR") == 0) {
        return (bs_vk_pfn_t)(void *)vkGetPhysicalDeviceWin32PresentationSupportKHR;
    }
    return NULL;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetMemoryWin32HandleKHR(
    VkDevice device, const VkMemoryGetWin32HandleInfoKHR *pGetWin32HandleInfo, HANDLE *pHandle) {
    if (!pGetWin32HandleInfo || !pHandle) return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    uint64_t h = 0ull;
    VkResult rc = bs_vk_fe_mem_get_win32_handle(device, pGetWin32HandleInfo->memory,
                                                (uint32_t)pGetWin32HandleInfo->handleType, &h);
    *pHandle = (rc == VK_SUCCESS) ? (HANDLE)(uintptr_t)h : NULL;
    return rc;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetMemoryWin32HandlePropertiesKHR(
    VkDevice device, VkExternalMemoryHandleTypeFlagBits handleType, HANDLE handle,
    VkMemoryWin32HandlePropertiesKHR *pMemoryWin32HandleProperties) {
    if (!pMemoryWin32HandleProperties) return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    uint32_t bits = 0u;
    VkResult rc = bs_vk_fe_mem_query_win32_handle(device, (uint32_t)handleType,
                                                  (uint64_t)(uintptr_t)handle, &bits);
    pMemoryWin32HandleProperties->memoryTypeBits = (rc == VK_SUCCESS) ? bits : 0u;
    return rc;
}

bs_vk_pfn_t bs_vk_fe_platform_lookup_dev_proc(const char *name, const char **out_req_ext) {
    if (out_req_ext) *out_req_ext = NULL;
    if (!name) return NULL;
    if (strcmp(name, "vkGetMemoryWin32HandleKHR") == 0) {
        if (out_req_ext) *out_req_ext = "VK_KHR_external_memory_win32";
        return (bs_vk_pfn_t)(void *)vkGetMemoryWin32HandleKHR;
    }
    if (strcmp(name, "vkGetMemoryWin32HandlePropertiesKHR") == 0) {
        if (out_req_ext) *out_req_ext = "VK_KHR_external_memory_win32";
        return (bs_vk_pfn_t)(void *)vkGetMemoryWin32HandlePropertiesKHR;
    }
    return NULL;
}
