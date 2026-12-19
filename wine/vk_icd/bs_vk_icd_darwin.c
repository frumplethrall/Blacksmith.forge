/*
 * Blacksmith/wine/vk_icd/bs_vk_icd_darwin.c
 * Khronos Vulkan Loader-ICD Interface v7 entry points for macOS ARM64.
 *
 * Compiled with -fvisibility=hidden and linked with bs_vk_icd_darwin.exp so
 * strictly the 3 Khronos ICD symbols are exported from blacksmith_vk_icd.bsmith.
 * ZERO mutable globals.
 */
#include <vulkan/vk_icd.h>

#include "bs_vk_fe_procaddr.h"

#include <stddef.h>
#include <string.h>

#define BS_ICD_EXPORT __attribute__((visibility("default")))
#define BS_ICD_MAX_IFACE_VERSION 7u

BS_ICD_EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t *pSupportedVersion) {
    if (!pSupportedVersion) return VK_ERROR_INCOMPATIBLE_DRIVER;
    if (*pSupportedVersion > BS_ICD_MAX_IFACE_VERSION) {
        *pSupportedVersion = BS_ICD_MAX_IFACE_VERSION;
    }
    return VK_SUCCESS;
}

BS_ICD_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetPhysicalDeviceProcAddr(VkInstance instance, const char *pName) {
    if (!instance || !pName) return NULL;
    return (PFN_vkVoidFunction)(void *)bs_vk_fe_lookup_phys_dev_proc(pName);
}

BS_ICD_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetInstanceProcAddr(VkInstance instance, const char *pName) {
    if (!pName) return NULL;
    if (!instance) {
        if (strcmp(pName, "vk_icdNegotiateLoaderICDInterfaceVersion") == 0) {
            return (PFN_vkVoidFunction)(void *)vk_icdNegotiateLoaderICDInterfaceVersion;
        }
        if (strcmp(pName, "vk_icdGetInstanceProcAddr") == 0) {
            return (PFN_vkVoidFunction)(void *)vk_icdGetInstanceProcAddr;
        }
        if (strcmp(pName, "vk_icdGetPhysicalDeviceProcAddr") == 0) {
            return (PFN_vkVoidFunction)(void *)vk_icdGetPhysicalDeviceProcAddr;
        }
    } else if (strcmp(pName, "vk_icdGetPhysicalDeviceProcAddr") == 0) {
        return (PFN_vkVoidFunction)(void *)vk_icdGetPhysicalDeviceProcAddr;
    }
    return vkGetInstanceProcAddr(instance, pName);
}
