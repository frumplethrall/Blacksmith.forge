/*
 * Blacksmith/wine/vk_pe/bs_vk_fe_procaddr.c
 * Vulkan 1.4 / Khronos ICD scoped function-pointer dispatch table.
 * Pure leaf module at the top of the frontend DAG: zero internal struct access,
 * zero mutable globals.
 */
#include <vulkan/vulkan.h>

#include "bs_vk_wsi.h"
#include "bs_vk_fe_core.h"
#include "bs_vk_fe_procaddr.h"

#include <stddef.h>
#include <string.h>

#define VK_TRACE(...) bs_vk_wsi_tracef(__VA_ARGS__)

/* ============================================================================
 * Dynamic Function Lookup (Vulkan 1.4 / Khronos ICD scoped dispatch)
 * ============================================================================ */
static PFN_vkVoidFunction lookup_global_proc(const char *name);
static PFN_vkVoidFunction lookup_inst_only_proc(VkInstance inst, const char *name);
static PFN_vkVoidFunction lookup_dev_proc(VkDevice dev, const char *name);

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance inst, const char *pName) {
    bs_vk_wsi_trace_init_once();
    PFN_vkVoidFunction fn = NULL;
    if (pName) {
        if (!inst) {
            fn = lookup_global_proc(pName);
        } else if (strcmp(pName, "vkGetInstanceProcAddr") == 0) {
            fn = (PFN_vkVoidFunction)(void *)vkGetInstanceProcAddr;
        } else {
            fn = lookup_inst_only_proc(inst, pName);
            if (!fn) fn = (PFN_vkVoidFunction)(void *)bs_vk_fe_lookup_phys_dev_proc(pName);
            if (!fn) fn = lookup_dev_proc(VK_NULL_HANDLE, pName);
        }
    }
    VK_TRACE("vkGetInstanceProcAddr(%p, %s) -> %s", (void *)inst, pName ? pName : "null", fn ? "OK" : "NULL");
    return fn;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice dev, const char *pName) {
    PFN_vkVoidFunction fn = (dev && pName) ? lookup_dev_proc(dev, pName) : NULL;
    VK_TRACE("vkGetDeviceProcAddr(%p, %s) -> %s", (void *)dev, pName ? pName : "null", fn ? "OK" : "NULL");
    return fn;
}

#define VK_PROC(fn)                  { #fn, (PFN_vkVoidFunction)(void *)(fn), NULL, NULL }
#define VK_PROC_ALIAS(nm, fn, ext)   { nm,  (PFN_vkVoidFunction)(void *)(fn), ext,  NULL }

typedef struct bs_vk_proc_entry {
    const char         *name;
    PFN_vkVoidFunction  fn;
    const char         *ext1;
    const char         *ext2;
} bs_vk_proc_entry_t;

static PFN_vkVoidFunction lookup_proc_table(const bs_vk_proc_entry_t *tbl, size_t n, const char *name) {
    if (!name) return NULL;
    for (size_t i = 0u; i < n; i++) {
        if (strcmp(name, tbl[i].name) == 0) return tbl[i].fn;
    }
    return NULL;
}

static PFN_vkVoidFunction lookup_proc_table_inst(const bs_vk_proc_entry_t *tbl, size_t n,
                                                 VkInstance inst, const char *name) {
    if (!name) return NULL;
    for (size_t i = 0u; i < n; i++) {
        if (strcmp(name, tbl[i].name) == 0) {
            if (!tbl[i].ext1 || !inst || bs_vk_fe_inst_has_ext(inst, tbl[i].ext1) ||
                (tbl[i].ext2 && bs_vk_fe_inst_has_ext(inst, tbl[i].ext2))) {
                return tbl[i].fn;
            }
            return NULL;
        }
    }
    return NULL;
}

static PFN_vkVoidFunction lookup_proc_table_dev(const bs_vk_proc_entry_t *tbl, size_t n,
                                                VkDevice dev, const char *name) {
    if (!name) return NULL;
    for (size_t i = 0u; i < n; i++) {
        if (strcmp(name, tbl[i].name) == 0) {
            if (!tbl[i].ext1 || !dev || bs_vk_fe_dev_has_ext(dev, tbl[i].ext1) ||
                (tbl[i].ext2 && bs_vk_fe_dev_has_ext(dev, tbl[i].ext2))) {
                return tbl[i].fn;
            }
            return NULL;
        }
    }
    return NULL;
}

static const bs_vk_proc_entry_t k_global_procs[] = {
    VK_PROC(vkGetInstanceProcAddr),
    VK_PROC(vkEnumerateInstanceVersion),
    VK_PROC(vkEnumerateInstanceLayerProperties),
    VK_PROC(vkEnumerateInstanceExtensionProperties),
    VK_PROC(vkCreateInstance),
};

static const bs_vk_proc_entry_t k_inst_only_procs[] = {
    VK_PROC(vkDestroyInstance),
    VK_PROC(vkEnumeratePhysicalDevices),
    VK_PROC(vkEnumeratePhysicalDeviceGroups),
    VK_PROC_ALIAS("vkEnumeratePhysicalDeviceGroupsKHR", vkEnumeratePhysicalDeviceGroups, "VK_KHR_device_group_creation"),
    VK_PROC_ALIAS("vkDestroySurfaceKHR", vkDestroySurfaceKHR, "VK_KHR_surface"),
    VK_PROC_ALIAS("vkCreateDebugReportCallbackEXT", vkCreateDebugReportCallbackEXT, "VK_EXT_debug_report"),
    VK_PROC_ALIAS("vkDestroyDebugReportCallbackEXT", vkDestroyDebugReportCallbackEXT, "VK_EXT_debug_report"),
    VK_PROC_ALIAS("vkDebugReportMessageEXT", vkDebugReportMessageEXT, "VK_EXT_debug_report"),
    /* VK_EXT_debug_utils (instance-scoped) */
    VK_PROC_ALIAS("vkCreateDebugUtilsMessengerEXT", vkCreateDebugUtilsMessengerEXT, "VK_EXT_debug_utils"),
    VK_PROC_ALIAS("vkDestroyDebugUtilsMessengerEXT", vkDestroyDebugUtilsMessengerEXT, "VK_EXT_debug_utils"),
    VK_PROC_ALIAS("vkSubmitDebugUtilsMessageEXT", vkSubmitDebugUtilsMessageEXT, "VK_EXT_debug_utils"),
};

static const bs_vk_proc_entry_t k_phys_dev_procs[] = {
    VK_PROC(vkEnumerateDeviceExtensionProperties),
    VK_PROC(vkEnumerateDeviceLayerProperties),
    VK_PROC(vkCreateDevice),
    VK_PROC(vkGetPhysicalDeviceProperties),
    VK_PROC(vkGetPhysicalDeviceProperties2),
    VK_PROC_ALIAS("vkGetPhysicalDeviceProperties2KHR", vkGetPhysicalDeviceProperties2, NULL),
    VK_PROC(vkGetPhysicalDeviceFeatures),
    VK_PROC(vkGetPhysicalDeviceFeatures2),
    VK_PROC_ALIAS("vkGetPhysicalDeviceFeatures2KHR", vkGetPhysicalDeviceFeatures2, NULL),
    VK_PROC(vkGetPhysicalDeviceMemoryProperties),
    VK_PROC(vkGetPhysicalDeviceMemoryProperties2),
    VK_PROC_ALIAS("vkGetPhysicalDeviceMemoryProperties2KHR", vkGetPhysicalDeviceMemoryProperties2, NULL),
    VK_PROC(vkGetPhysicalDeviceQueueFamilyProperties),
    VK_PROC(vkGetPhysicalDeviceQueueFamilyProperties2),
    VK_PROC_ALIAS("vkGetPhysicalDeviceQueueFamilyProperties2KHR", vkGetPhysicalDeviceQueueFamilyProperties2, NULL),
    VK_PROC(vkGetPhysicalDeviceFormatProperties),
    VK_PROC(vkGetPhysicalDeviceFormatProperties2),
    VK_PROC_ALIAS("vkGetPhysicalDeviceFormatProperties2KHR", vkGetPhysicalDeviceFormatProperties2, NULL),
    VK_PROC(vkGetPhysicalDeviceImageFormatProperties),
    VK_PROC(vkGetPhysicalDeviceImageFormatProperties2),
    VK_PROC_ALIAS("vkGetPhysicalDeviceImageFormatProperties2KHR", vkGetPhysicalDeviceImageFormatProperties2, NULL),
    VK_PROC(vkGetPhysicalDeviceSparseImageFormatProperties),
    VK_PROC(vkGetPhysicalDeviceSparseImageFormatProperties2),
    VK_PROC_ALIAS("vkGetPhysicalDeviceSparseImageFormatProperties2KHR", vkGetPhysicalDeviceSparseImageFormatProperties2, NULL),
    VK_PROC(vkGetPhysicalDeviceExternalBufferProperties),
    VK_PROC_ALIAS("vkGetPhysicalDeviceExternalBufferPropertiesKHR", vkGetPhysicalDeviceExternalBufferProperties, NULL),
    VK_PROC(vkGetPhysicalDeviceExternalFenceProperties),
    VK_PROC_ALIAS("vkGetPhysicalDeviceExternalFencePropertiesKHR", vkGetPhysicalDeviceExternalFenceProperties, NULL),
    VK_PROC(vkGetPhysicalDeviceExternalSemaphoreProperties),
    VK_PROC_ALIAS("vkGetPhysicalDeviceExternalSemaphorePropertiesKHR", vkGetPhysicalDeviceExternalSemaphoreProperties, NULL),
    VK_PROC(vkGetPhysicalDeviceToolProperties),
    VK_PROC_ALIAS("vkGetPhysicalDeviceToolPropertiesEXT", vkGetPhysicalDeviceToolProperties, NULL),
    VK_PROC(vkGetPhysicalDeviceMultisamplePropertiesEXT),
    VK_PROC(vkGetPhysicalDeviceSurfaceSupportKHR),
    VK_PROC(vkGetPhysicalDeviceSurfaceCapabilitiesKHR),
    VK_PROC(vkGetPhysicalDeviceSurfaceCapabilities2KHR),
    VK_PROC(vkGetPhysicalDeviceSurfaceFormatsKHR),
    VK_PROC(vkGetPhysicalDeviceSurfaceFormats2KHR),
    VK_PROC(vkGetPhysicalDeviceSurfacePresentModesKHR),
    VK_PROC(vkGetPhysicalDevicePresentRectanglesKHR),
};

static const bs_vk_proc_entry_t k_dev_procs[] = {
    VK_PROC(vkGetDeviceProcAddr),
    VK_PROC(vkDestroyDevice),
    VK_PROC(vkGetDeviceQueue),
    VK_PROC(vkGetBufferMemoryRequirements2), VK_PROC(vkGetImageMemoryRequirements2),
    VK_PROC_ALIAS("vkGetBufferMemoryRequirements2KHR", vkGetBufferMemoryRequirements2, "VK_KHR_get_memory_requirements2"),
    VK_PROC_ALIAS("vkGetImageMemoryRequirements2KHR", vkGetImageMemoryRequirements2, "VK_KHR_get_memory_requirements2"),
    VK_PROC(vkQueueBindSparse), VK_PROC(vkGetDeviceMemoryCommitment), VK_PROC(vkGetImageSparseMemoryRequirements),
    VK_PROC(vkCreateEvent), VK_PROC(vkDestroyEvent), VK_PROC(vkGetEventStatus), VK_PROC(vkSetEvent), VK_PROC(vkResetEvent),
    VK_PROC(vkGetPipelineCacheData), VK_PROC(vkMergePipelineCaches), VK_PROC(vkResetDescriptorPool), VK_PROC(vkGetRenderAreaGranularity),
    VK_PROC(vkCmdSetLineWidth), VK_PROC(vkCmdSetBlendConstants), VK_PROC(vkCmdSetDepthBounds),
    VK_PROC(vkCmdSetStencilCompareMask), VK_PROC(vkCmdSetStencilWriteMask), VK_PROC(vkCmdSetStencilReference),
    VK_PROC(vkCmdSetEvent), VK_PROC(vkCmdResetEvent), VK_PROC(vkCmdWaitEvents),
    VK_PROC(vkCmdBeginQuery), VK_PROC(vkCmdEndQuery), VK_PROC(vkCmdCopyQueryPoolResults),
    VK_PROC(vkCmdUpdateBuffer), VK_PROC(vkCmdFillBuffer), VK_PROC(vkCmdCopyImage),
    VK_PROC(vkCmdClearDepthStencilImage), VK_PROC(vkCmdClearAttachments), VK_PROC(vkCmdResolveImage),
    VK_PROC(vkCmdDrawIndirect), VK_PROC(vkCmdDispatchIndirect),
    VK_PROC_ALIAS("vkCreateSwapchainKHR", vkCreateSwapchainKHR, "VK_KHR_swapchain"),
    VK_PROC_ALIAS("vkDestroySwapchainKHR", vkDestroySwapchainKHR, "VK_KHR_swapchain"),
    VK_PROC_ALIAS("vkGetSwapchainImagesKHR", vkGetSwapchainImagesKHR, "VK_KHR_swapchain"),
    VK_PROC_ALIAS("vkAcquireNextImageKHR", vkAcquireNextImageKHR, "VK_KHR_swapchain"),
    { "vkAcquireNextImage2KHR", (PFN_vkVoidFunction)(void *)vkAcquireNextImage2KHR, "VK_KHR_swapchain", "VK_KHR_device_group" },
    { "vkGetDeviceGroupPresentCapabilitiesKHR", (PFN_vkVoidFunction)(void *)vkGetDeviceGroupPresentCapabilitiesKHR, "VK_KHR_swapchain", "VK_KHR_device_group" },
    { "vkGetDeviceGroupSurfacePresentModesKHR", (PFN_vkVoidFunction)(void *)vkGetDeviceGroupSurfacePresentModesKHR, "VK_KHR_swapchain", "VK_KHR_device_group" },
    VK_PROC_ALIAS("vkQueuePresentKHR", vkQueuePresentKHR, "VK_KHR_swapchain"),
    VK_PROC(vkCreateBuffer), VK_PROC(vkDestroyBuffer), VK_PROC(vkGetBufferMemoryRequirements),
    VK_PROC(vkCreateBufferView), VK_PROC(vkDestroyBufferView),
    VK_PROC(vkAllocateMemory), VK_PROC(vkFreeMemory), VK_PROC(vkBindBufferMemory),
    VK_PROC(vkMapMemory), VK_PROC(vkUnmapMemory),
    VK_PROC(vkFlushMappedMemoryRanges), VK_PROC(vkInvalidateMappedMemoryRanges),
    VK_PROC(vkCreateImage), VK_PROC(vkDestroyImage), VK_PROC(vkGetImageMemoryRequirements),
    VK_PROC(vkBindImageMemory), VK_PROC(vkGetImageSubresourceLayout),
    VK_PROC(vkCreateImageView), VK_PROC(vkDestroyImageView),
    VK_PROC(vkCreateSampler), VK_PROC(vkDestroySampler),
    VK_PROC(vkCreateShaderModule), VK_PROC(vkDestroyShaderModule),
    VK_PROC(vkCreateRenderPass), VK_PROC(vkDestroyRenderPass),
    VK_PROC(vkCreateFramebuffer), VK_PROC(vkDestroyFramebuffer),
    VK_PROC(vkCreateDescriptorSetLayout), VK_PROC(vkDestroyDescriptorSetLayout),
    VK_PROC(vkCreateDescriptorPool), VK_PROC(vkDestroyDescriptorPool),
    VK_PROC(vkAllocateDescriptorSets), VK_PROC(vkFreeDescriptorSets), VK_PROC(vkUpdateDescriptorSets),
    VK_PROC(vkCreatePipelineLayout), VK_PROC(vkDestroyPipelineLayout),
    VK_PROC(vkCreatePipelineCache), VK_PROC(vkDestroyPipelineCache),
    VK_PROC(vkCreateGraphicsPipelines), VK_PROC(vkCreateComputePipelines), VK_PROC(vkDestroyPipeline),
    VK_PROC(vkCreateQueryPool), VK_PROC(vkDestroyQueryPool), VK_PROC(vkGetQueryPoolResults),
    VK_PROC(vkCreateCommandPool), VK_PROC(vkDestroyCommandPool), VK_PROC(vkResetCommandPool),
    VK_PROC(vkAllocateCommandBuffers), VK_PROC(vkFreeCommandBuffers),
    VK_PROC(vkResetCommandBuffer), VK_PROC(vkBeginCommandBuffer), VK_PROC(vkEndCommandBuffer),
    VK_PROC(vkCmdBeginRenderPass), VK_PROC(vkCmdNextSubpass), VK_PROC(vkCmdEndRenderPass),
    VK_PROC(vkCmdExecuteCommands),
    VK_PROC(vkCmdBindPipeline),
    VK_PROC(vkCmdSetViewport), VK_PROC(vkCmdSetScissor), VK_PROC(vkCmdSetDepthBias),
    VK_PROC(vkCmdBindVertexBuffers), VK_PROC(vkCmdBindIndexBuffer),
    VK_PROC(vkCmdBindDescriptorSets), VK_PROC(vkCmdPushConstants),
    VK_PROC(vkCmdPipelineBarrier), VK_PROC(vkCmdCopyBuffer), VK_PROC(vkCmdCopyBufferToImage),
    VK_PROC(vkCmdCopyImageToBuffer), VK_PROC(vkCmdBlitImage), VK_PROC(vkCmdClearColorImage),
    VK_PROC(vkCmdDraw), VK_PROC(vkCmdDrawIndexed), VK_PROC(vkCmdDrawIndexedIndirect),
    VK_PROC(vkCmdDispatch), VK_PROC(vkCmdResetQueryPool), VK_PROC(vkCmdWriteTimestamp),
    VK_PROC(vkQueueSubmit), VK_PROC(vkQueueWaitIdle), VK_PROC(vkDeviceWaitIdle),
    VK_PROC(vkCreateSemaphore), VK_PROC(vkDestroySemaphore),
    VK_PROC(vkCreateFence), VK_PROC(vkDestroyFence),
    VK_PROC(vkWaitForFences), VK_PROC(vkResetFences), VK_PROC(vkGetFenceStatus),
    /* Vulkan 1.1 core + KHR aliases */
    VK_PROC(vkBindBufferMemory2), VK_PROC_ALIAS("vkBindBufferMemory2KHR", vkBindBufferMemory2, "VK_KHR_bind_memory2"),
    VK_PROC(vkBindImageMemory2),  VK_PROC_ALIAS("vkBindImageMemory2KHR", vkBindImageMemory2, "VK_KHR_bind_memory2"),
    VK_PROC(vkGetDeviceGroupPeerMemoryFeatures), VK_PROC_ALIAS("vkGetDeviceGroupPeerMemoryFeaturesKHR", vkGetDeviceGroupPeerMemoryFeatures, "VK_KHR_device_group"),
    VK_PROC(vkCmdSetDeviceMask), VK_PROC_ALIAS("vkCmdSetDeviceMaskKHR", vkCmdSetDeviceMask, "VK_KHR_device_group"),
    VK_PROC(vkGetImageSparseMemoryRequirements2), VK_PROC_ALIAS("vkGetImageSparseMemoryRequirements2KHR", vkGetImageSparseMemoryRequirements2, "VK_KHR_get_memory_requirements2"),
    VK_PROC(vkTrimCommandPool), VK_PROC_ALIAS("vkTrimCommandPoolKHR", vkTrimCommandPool, "VK_KHR_maintenance1"),
    VK_PROC(vkGetDeviceQueue2),
    VK_PROC(vkCmdDispatchBase), VK_PROC_ALIAS("vkCmdDispatchBaseKHR", vkCmdDispatchBase, "VK_KHR_device_group"),
    VK_PROC(vkCreateDescriptorUpdateTemplate), VK_PROC_ALIAS("vkCreateDescriptorUpdateTemplateKHR", vkCreateDescriptorUpdateTemplate, "VK_KHR_descriptor_update_template"),
    VK_PROC(vkDestroyDescriptorUpdateTemplate), VK_PROC_ALIAS("vkDestroyDescriptorUpdateTemplateKHR", vkDestroyDescriptorUpdateTemplate, "VK_KHR_descriptor_update_template"),
    VK_PROC(vkUpdateDescriptorSetWithTemplate), VK_PROC_ALIAS("vkUpdateDescriptorSetWithTemplateKHR", vkUpdateDescriptorSetWithTemplate, "VK_KHR_descriptor_update_template"),
    VK_PROC(vkGetDescriptorSetLayoutSupport), VK_PROC_ALIAS("vkGetDescriptorSetLayoutSupportKHR", vkGetDescriptorSetLayoutSupport, "VK_KHR_maintenance3"),
    VK_PROC(vkCreateSamplerYcbcrConversion), VK_PROC_ALIAS("vkCreateSamplerYcbcrConversionKHR", vkCreateSamplerYcbcrConversion, "VK_KHR_sampler_ycbcr_conversion"),
    VK_PROC(vkDestroySamplerYcbcrConversion), VK_PROC_ALIAS("vkDestroySamplerYcbcrConversionKHR", vkDestroySamplerYcbcrConversion, "VK_KHR_sampler_ycbcr_conversion"),
    /* Vulkan 1.2 core + KHR/EXT aliases */
    VK_PROC(vkResetQueryPool), VK_PROC_ALIAS("vkResetQueryPoolEXT", vkResetQueryPool, "VK_EXT_host_query_reset"),
    VK_PROC(vkGetSemaphoreCounterValue), VK_PROC_ALIAS("vkGetSemaphoreCounterValueKHR", vkGetSemaphoreCounterValue, "VK_KHR_timeline_semaphore"),
    VK_PROC(vkWaitSemaphores), VK_PROC_ALIAS("vkWaitSemaphoresKHR", vkWaitSemaphores, "VK_KHR_timeline_semaphore"),
    VK_PROC(vkSignalSemaphore), VK_PROC_ALIAS("vkSignalSemaphoreKHR", vkSignalSemaphore, "VK_KHR_timeline_semaphore"),
    VK_PROC(vkGetBufferDeviceAddress), VK_PROC_ALIAS("vkGetBufferDeviceAddressKHR", vkGetBufferDeviceAddress, "VK_KHR_buffer_device_address"), VK_PROC_ALIAS("vkGetBufferDeviceAddressEXT", vkGetBufferDeviceAddress, "VK_EXT_buffer_device_address"),
    VK_PROC(vkGetBufferOpaqueCaptureAddress), VK_PROC_ALIAS("vkGetBufferOpaqueCaptureAddressKHR", vkGetBufferOpaqueCaptureAddress, "VK_KHR_buffer_device_address"),
    VK_PROC(vkGetDeviceMemoryOpaqueCaptureAddress), VK_PROC_ALIAS("vkGetDeviceMemoryOpaqueCaptureAddressKHR", vkGetDeviceMemoryOpaqueCaptureAddress, "VK_KHR_buffer_device_address"),
    VK_PROC(vkCmdDrawIndirectCount), VK_PROC_ALIAS("vkCmdDrawIndirectCountKHR", vkCmdDrawIndirectCount, "VK_KHR_draw_indirect_count"),
    VK_PROC(vkCmdDrawIndexedIndirectCount), VK_PROC_ALIAS("vkCmdDrawIndexedIndirectCountKHR", vkCmdDrawIndexedIndirectCount, "VK_KHR_draw_indirect_count"),
    VK_PROC(vkCreateRenderPass2), VK_PROC_ALIAS("vkCreateRenderPass2KHR", vkCreateRenderPass2, "VK_KHR_create_renderpass2"),
    VK_PROC(vkCmdBeginRenderPass2), VK_PROC_ALIAS("vkCmdBeginRenderPass2KHR", vkCmdBeginRenderPass2, "VK_KHR_create_renderpass2"),
    VK_PROC(vkCmdNextSubpass2), VK_PROC_ALIAS("vkCmdNextSubpass2KHR", vkCmdNextSubpass2, "VK_KHR_create_renderpass2"),
    VK_PROC(vkCmdEndRenderPass2), VK_PROC_ALIAS("vkCmdEndRenderPass2KHR", vkCmdEndRenderPass2, "VK_KHR_create_renderpass2"),
    /* Vulkan 1.3 core + KHR/EXT aliases */
    VK_PROC(vkCreatePrivateDataSlot), VK_PROC_ALIAS("vkCreatePrivateDataSlotEXT", vkCreatePrivateDataSlot, "VK_EXT_private_data"),
    VK_PROC(vkDestroyPrivateDataSlot), VK_PROC_ALIAS("vkDestroyPrivateDataSlotEXT", vkDestroyPrivateDataSlot, "VK_EXT_private_data"),
    VK_PROC(vkSetPrivateData), VK_PROC_ALIAS("vkSetPrivateDataEXT", vkSetPrivateData, "VK_EXT_private_data"),
    VK_PROC(vkGetPrivateData), VK_PROC_ALIAS("vkGetPrivateDataEXT", vkGetPrivateData, "VK_EXT_private_data"),
    VK_PROC(vkCmdPipelineBarrier2), VK_PROC_ALIAS("vkCmdPipelineBarrier2KHR", vkCmdPipelineBarrier2, "VK_KHR_synchronization2"),
    VK_PROC(vkCmdWriteTimestamp2), VK_PROC_ALIAS("vkCmdWriteTimestamp2KHR", vkCmdWriteTimestamp2, "VK_KHR_synchronization2"),
    VK_PROC(vkQueueSubmit2), VK_PROC_ALIAS("vkQueueSubmit2KHR", vkQueueSubmit2, "VK_KHR_synchronization2"),
    VK_PROC(vkCmdCopyBuffer2), VK_PROC_ALIAS("vkCmdCopyBuffer2KHR", vkCmdCopyBuffer2, "VK_KHR_copy_commands2"),
    VK_PROC(vkCmdCopyImage2), VK_PROC_ALIAS("vkCmdCopyImage2KHR", vkCmdCopyImage2, "VK_KHR_copy_commands2"),
    VK_PROC(vkCmdCopyBufferToImage2), VK_PROC_ALIAS("vkCmdCopyBufferToImage2KHR", vkCmdCopyBufferToImage2, "VK_KHR_copy_commands2"),
    VK_PROC(vkCmdCopyImageToBuffer2), VK_PROC_ALIAS("vkCmdCopyImageToBuffer2KHR", vkCmdCopyImageToBuffer2, "VK_KHR_copy_commands2"),
    VK_PROC(vkGetDeviceBufferMemoryRequirements), VK_PROC_ALIAS("vkGetDeviceBufferMemoryRequirementsKHR", vkGetDeviceBufferMemoryRequirements, "VK_KHR_maintenance4"),
    VK_PROC(vkGetDeviceImageMemoryRequirements), VK_PROC_ALIAS("vkGetDeviceImageMemoryRequirementsKHR", vkGetDeviceImageMemoryRequirements, "VK_KHR_maintenance4"),
    VK_PROC(vkGetDeviceImageSparseMemoryRequirements), VK_PROC_ALIAS("vkGetDeviceImageSparseMemoryRequirementsKHR", vkGetDeviceImageSparseMemoryRequirements, "VK_KHR_maintenance4"),
    VK_PROC(vkCmdSetEvent2), VK_PROC_ALIAS("vkCmdSetEvent2KHR", vkCmdSetEvent2, "VK_KHR_synchronization2"),
    VK_PROC(vkCmdResetEvent2), VK_PROC_ALIAS("vkCmdResetEvent2KHR", vkCmdResetEvent2, "VK_KHR_synchronization2"),
    VK_PROC(vkCmdWaitEvents2), VK_PROC_ALIAS("vkCmdWaitEvents2KHR", vkCmdWaitEvents2, "VK_KHR_synchronization2"),
    VK_PROC(vkCmdBlitImage2), VK_PROC_ALIAS("vkCmdBlitImage2KHR", vkCmdBlitImage2, "VK_KHR_copy_commands2"),
    VK_PROC(vkCmdResolveImage2), VK_PROC_ALIAS("vkCmdResolveImage2KHR", vkCmdResolveImage2, "VK_KHR_copy_commands2"),
    VK_PROC(vkCmdBeginRendering), VK_PROC_ALIAS("vkCmdBeginRenderingKHR", vkCmdBeginRendering, "VK_KHR_dynamic_rendering"),
    VK_PROC(vkCmdEndRendering), VK_PROC_ALIAS("vkCmdEndRenderingKHR", vkCmdEndRendering, "VK_KHR_dynamic_rendering"),
    VK_PROC(vkCmdSetCullMode), VK_PROC_ALIAS("vkCmdSetCullModeEXT", vkCmdSetCullMode, "VK_EXT_extended_dynamic_state"),
    VK_PROC(vkCmdSetFrontFace), VK_PROC_ALIAS("vkCmdSetFrontFaceEXT", vkCmdSetFrontFace, "VK_EXT_extended_dynamic_state"),
    VK_PROC(vkCmdSetPrimitiveTopology), VK_PROC_ALIAS("vkCmdSetPrimitiveTopologyEXT", vkCmdSetPrimitiveTopology, "VK_EXT_extended_dynamic_state"),
    VK_PROC(vkCmdSetViewportWithCount), VK_PROC_ALIAS("vkCmdSetViewportWithCountEXT", vkCmdSetViewportWithCount, "VK_EXT_extended_dynamic_state"),
    VK_PROC(vkCmdSetScissorWithCount), VK_PROC_ALIAS("vkCmdSetScissorWithCountEXT", vkCmdSetScissorWithCount, "VK_EXT_extended_dynamic_state"),
    VK_PROC(vkCmdBindVertexBuffers2), VK_PROC_ALIAS("vkCmdBindVertexBuffers2EXT", vkCmdBindVertexBuffers2, "VK_EXT_extended_dynamic_state"),
    VK_PROC(vkCmdSetDepthTestEnable), VK_PROC_ALIAS("vkCmdSetDepthTestEnableEXT", vkCmdSetDepthTestEnable, "VK_EXT_extended_dynamic_state"),
    VK_PROC(vkCmdSetDepthWriteEnable), VK_PROC_ALIAS("vkCmdSetDepthWriteEnableEXT", vkCmdSetDepthWriteEnable, "VK_EXT_extended_dynamic_state"),
    VK_PROC(vkCmdSetDepthCompareOp), VK_PROC_ALIAS("vkCmdSetDepthCompareOpEXT", vkCmdSetDepthCompareOp, "VK_EXT_extended_dynamic_state"),
    VK_PROC(vkCmdSetDepthBoundsTestEnable), VK_PROC_ALIAS("vkCmdSetDepthBoundsTestEnableEXT", vkCmdSetDepthBoundsTestEnable, "VK_EXT_extended_dynamic_state"),
    VK_PROC(vkCmdSetStencilTestEnable), VK_PROC_ALIAS("vkCmdSetStencilTestEnableEXT", vkCmdSetStencilTestEnable, "VK_EXT_extended_dynamic_state"),
    VK_PROC(vkCmdSetStencilOp), VK_PROC_ALIAS("vkCmdSetStencilOpEXT", vkCmdSetStencilOp, "VK_EXT_extended_dynamic_state"),
    VK_PROC(vkCmdSetRasterizerDiscardEnable), VK_PROC_ALIAS("vkCmdSetRasterizerDiscardEnableEXT", vkCmdSetRasterizerDiscardEnable, "VK_EXT_extended_dynamic_state2"),
    VK_PROC(vkCmdSetDepthBiasEnable), VK_PROC_ALIAS("vkCmdSetDepthBiasEnableEXT", vkCmdSetDepthBiasEnable, "VK_EXT_extended_dynamic_state2"),
    VK_PROC(vkCmdSetPrimitiveRestartEnable), VK_PROC_ALIAS("vkCmdSetPrimitiveRestartEnableEXT", vkCmdSetPrimitiveRestartEnable, "VK_EXT_extended_dynamic_state2"),
    VK_PROC_ALIAS("vkCmdSetLogicOpEXT", vkCmdSetLogicOpEXT, "VK_EXT_extended_dynamic_state2"),
    VK_PROC_ALIAS("vkCmdSetPatchControlPointsEXT", vkCmdSetPatchControlPointsEXT, "VK_EXT_extended_dynamic_state2"),
    /* Vulkan 1.4 core + KHR/EXT aliases */
    VK_PROC(vkMapMemory2), VK_PROC_ALIAS("vkMapMemory2KHR", vkMapMemory2, "VK_KHR_map_memory2"),
    VK_PROC(vkUnmapMemory2), VK_PROC_ALIAS("vkUnmapMemory2KHR", vkUnmapMemory2, "VK_KHR_map_memory2"),
    VK_PROC(vkGetDeviceImageSubresourceLayout), VK_PROC_ALIAS("vkGetDeviceImageSubresourceLayoutKHR", vkGetDeviceImageSubresourceLayout, "VK_KHR_maintenance5"),
    VK_PROC(vkGetImageSubresourceLayout2), VK_PROC_ALIAS("vkGetImageSubresourceLayout2KHR", vkGetImageSubresourceLayout2, "VK_KHR_maintenance5"), VK_PROC_ALIAS("vkGetImageSubresourceLayout2EXT", vkGetImageSubresourceLayout2, "VK_EXT_host_image_copy"),
    VK_PROC(vkCopyMemoryToImage), VK_PROC_ALIAS("vkCopyMemoryToImageEXT", vkCopyMemoryToImage, "VK_EXT_host_image_copy"),
    VK_PROC(vkCopyImageToMemory), VK_PROC_ALIAS("vkCopyImageToMemoryEXT", vkCopyImageToMemory, "VK_EXT_host_image_copy"),
    VK_PROC(vkCopyImageToImage), VK_PROC_ALIAS("vkCopyImageToImageEXT", vkCopyImageToImage, "VK_EXT_host_image_copy"),
    VK_PROC(vkTransitionImageLayout), VK_PROC_ALIAS("vkTransitionImageLayoutEXT", vkTransitionImageLayout, "VK_EXT_host_image_copy"),
    VK_PROC(vkCmdPushDescriptorSet), VK_PROC_ALIAS("vkCmdPushDescriptorSetKHR", vkCmdPushDescriptorSet, "VK_KHR_push_descriptor"),
    VK_PROC(vkCmdPushDescriptorSetWithTemplate), VK_PROC_ALIAS("vkCmdPushDescriptorSetWithTemplateKHR", vkCmdPushDescriptorSetWithTemplate, "VK_KHR_push_descriptor"),
    VK_PROC(vkCmdBindDescriptorSets2), VK_PROC_ALIAS("vkCmdBindDescriptorSets2KHR", vkCmdBindDescriptorSets2, "VK_KHR_maintenance6"),
    VK_PROC(vkCmdPushConstants2), VK_PROC_ALIAS("vkCmdPushConstants2KHR", vkCmdPushConstants2, "VK_KHR_maintenance6"),
    VK_PROC(vkCmdPushDescriptorSet2), VK_PROC_ALIAS("vkCmdPushDescriptorSet2KHR", vkCmdPushDescriptorSet2, "VK_KHR_maintenance6"),
    VK_PROC(vkCmdPushDescriptorSetWithTemplate2), VK_PROC_ALIAS("vkCmdPushDescriptorSetWithTemplate2KHR", vkCmdPushDescriptorSetWithTemplate2, "VK_KHR_maintenance6"),
    VK_PROC(vkCmdSetLineStipple), VK_PROC_ALIAS("vkCmdSetLineStippleKHR", vkCmdSetLineStipple, "VK_KHR_line_rasterization"), VK_PROC_ALIAS("vkCmdSetLineStippleEXT", vkCmdSetLineStipple, "VK_EXT_line_rasterization"),
    VK_PROC(vkCmdBindIndexBuffer2), VK_PROC_ALIAS("vkCmdBindIndexBuffer2KHR", vkCmdBindIndexBuffer2, "VK_KHR_maintenance5"),
    VK_PROC(vkGetRenderingAreaGranularity), VK_PROC_ALIAS("vkGetRenderingAreaGranularityKHR", vkGetRenderingAreaGranularity, "VK_KHR_maintenance5"),
    VK_PROC(vkCmdSetRenderingAttachmentLocations), VK_PROC_ALIAS("vkCmdSetRenderingAttachmentLocationsKHR", vkCmdSetRenderingAttachmentLocations, "VK_KHR_dynamic_rendering_local_read"),
    VK_PROC(vkCmdSetRenderingInputAttachmentIndices), VK_PROC_ALIAS("vkCmdSetRenderingInputAttachmentIndicesKHR", vkCmdSetRenderingInputAttachmentIndices, "VK_KHR_dynamic_rendering_local_read"),
    /* VK_EXT_mesh_shader */
    VK_PROC_ALIAS("vkCmdDrawMeshTasksEXT", vkCmdDrawMeshTasksEXT, "VK_EXT_mesh_shader"),
    VK_PROC_ALIAS("vkCmdDrawMeshTasksIndirectEXT", vkCmdDrawMeshTasksIndirectEXT, "VK_EXT_mesh_shader"),
    VK_PROC_ALIAS("vkCmdDrawMeshTasksIndirectCountEXT", vkCmdDrawMeshTasksIndirectCountEXT, "VK_EXT_mesh_shader"),
    /* VK_KHR_acceleration_structure, VK_KHR_deferred_host_operations, VK_KHR_ray_query & VK_EXT_sample_locations */
    VK_PROC_ALIAS("vkGetAccelerationStructureBuildSizesKHR", vkGetAccelerationStructureBuildSizesKHR, "VK_KHR_acceleration_structure"),
    VK_PROC_ALIAS("vkCreateAccelerationStructureKHR", vkCreateAccelerationStructureKHR, "VK_KHR_acceleration_structure"),
    VK_PROC_ALIAS("vkDestroyAccelerationStructureKHR", vkDestroyAccelerationStructureKHR, "VK_KHR_acceleration_structure"),
    VK_PROC_ALIAS("vkGetAccelerationStructureDeviceAddressKHR", vkGetAccelerationStructureDeviceAddressKHR, "VK_KHR_acceleration_structure"),
    VK_PROC_ALIAS("vkCmdBuildAccelerationStructuresKHR", vkCmdBuildAccelerationStructuresKHR, "VK_KHR_acceleration_structure"),
    VK_PROC_ALIAS("vkCmdBuildAccelerationStructuresIndirectKHR", vkCmdBuildAccelerationStructuresIndirectKHR, "VK_KHR_acceleration_structure"),
    VK_PROC_ALIAS("vkBuildAccelerationStructuresKHR", vkBuildAccelerationStructuresKHR, "VK_KHR_acceleration_structure"),
    VK_PROC_ALIAS("vkCopyAccelerationStructureKHR", vkCopyAccelerationStructureKHR, "VK_KHR_acceleration_structure"),
    VK_PROC_ALIAS("vkCopyAccelerationStructureToMemoryKHR", vkCopyAccelerationStructureToMemoryKHR, "VK_KHR_acceleration_structure"),
    VK_PROC_ALIAS("vkCopyMemoryToAccelerationStructureKHR", vkCopyMemoryToAccelerationStructureKHR, "VK_KHR_acceleration_structure"),
    VK_PROC_ALIAS("vkWriteAccelerationStructuresPropertiesKHR", vkWriteAccelerationStructuresPropertiesKHR, "VK_KHR_acceleration_structure"),
    VK_PROC_ALIAS("vkCmdCopyAccelerationStructureKHR", vkCmdCopyAccelerationStructureKHR, "VK_KHR_acceleration_structure"),
    VK_PROC_ALIAS("vkCmdCopyAccelerationStructureToMemoryKHR", vkCmdCopyAccelerationStructureToMemoryKHR, "VK_KHR_acceleration_structure"),
    VK_PROC_ALIAS("vkCmdCopyMemoryToAccelerationStructureKHR", vkCmdCopyMemoryToAccelerationStructureKHR, "VK_KHR_acceleration_structure"),
    VK_PROC_ALIAS("vkCmdWriteAccelerationStructuresPropertiesKHR", vkCmdWriteAccelerationStructuresPropertiesKHR, "VK_KHR_acceleration_structure"),
    VK_PROC_ALIAS("vkGetDeviceAccelerationStructureCompatibilityKHR", vkGetDeviceAccelerationStructureCompatibilityKHR, "VK_KHR_acceleration_structure"),
    /* VK_KHR_ray_tracing_pipeline */
    VK_PROC_ALIAS("vkCreateRayTracingPipelinesKHR", vkCreateRayTracingPipelinesKHR, "VK_KHR_ray_tracing_pipeline"),
    VK_PROC_ALIAS("vkGetRayTracingShaderGroupHandlesKHR", vkGetRayTracingShaderGroupHandlesKHR, "VK_KHR_ray_tracing_pipeline"),
    VK_PROC_ALIAS("vkGetRayTracingCaptureReplayShaderGroupHandlesKHR", vkGetRayTracingCaptureReplayShaderGroupHandlesKHR, "VK_KHR_ray_tracing_pipeline"),
    VK_PROC_ALIAS("vkCmdTraceRaysKHR", vkCmdTraceRaysKHR, "VK_KHR_ray_tracing_pipeline"),
    VK_PROC_ALIAS("vkCmdTraceRaysIndirectKHR", vkCmdTraceRaysIndirectKHR, "VK_KHR_ray_tracing_pipeline"),
    VK_PROC_ALIAS("vkCmdTraceRaysIndirect2KHR", vkCmdTraceRaysIndirect2KHR, "VK_KHR_ray_tracing_maintenance1"),
    VK_PROC_ALIAS("vkGetRayTracingShaderGroupStackSizeKHR", vkGetRayTracingShaderGroupStackSizeKHR, "VK_KHR_ray_tracing_pipeline"),
    VK_PROC_ALIAS("vkCmdSetRayTracingPipelineStackSizeKHR", vkCmdSetRayTracingPipelineStackSizeKHR, "VK_KHR_ray_tracing_pipeline"),
    VK_PROC_ALIAS("vkCreateDeferredOperationKHR", vkCreateDeferredOperationKHR, "VK_KHR_deferred_host_operations"),
    VK_PROC_ALIAS("vkDestroyDeferredOperationKHR", vkDestroyDeferredOperationKHR, "VK_KHR_deferred_host_operations"),
    VK_PROC_ALIAS("vkGetDeferredOperationMaxConcurrencyKHR", vkGetDeferredOperationMaxConcurrencyKHR, "VK_KHR_deferred_host_operations"),
    VK_PROC_ALIAS("vkGetDeferredOperationResultKHR", vkGetDeferredOperationResultKHR, "VK_KHR_deferred_host_operations"),
    VK_PROC_ALIAS("vkDeferredOperationJoinKHR", vkDeferredOperationJoinKHR, "VK_KHR_deferred_host_operations"),
    VK_PROC_ALIAS("vkCmdSetSampleLocationsEXT", vkCmdSetSampleLocationsEXT, "VK_EXT_sample_locations"),
    /* Opt-in VK_NVX_binary_import & VK_NVX_image_view_handle */
    VK_PROC_ALIAS("vkCreateCuModuleNVX", vkCreateCuModuleNVX, "VK_NVX_binary_import"),
    VK_PROC_ALIAS("vkCreateCuFunctionNVX", vkCreateCuFunctionNVX, "VK_NVX_binary_import"),
    VK_PROC_ALIAS("vkDestroyCuModuleNVX", vkDestroyCuModuleNVX, "VK_NVX_binary_import"),
    VK_PROC_ALIAS("vkDestroyCuFunctionNVX", vkDestroyCuFunctionNVX, "VK_NVX_binary_import"),
    VK_PROC_ALIAS("vkCmdCuLaunchKernelNVX", vkCmdCuLaunchKernelNVX, "VK_NVX_binary_import"),
    VK_PROC_ALIAS("vkGetImageViewHandleNVX", vkGetImageViewHandleNVX, "VK_NVX_image_view_handle"),
    VK_PROC_ALIAS("vkGetImageViewHandle64NVX", vkGetImageViewHandle64NVX, "VK_NVX_image_view_handle"),
    VK_PROC_ALIAS("vkGetDeviceCombinedImageSamplerIndexNVX", vkGetDeviceCombinedImageSamplerIndexNVX, "VK_NVX_image_view_handle"),
    VK_PROC_ALIAS("vkGetImageViewAddressNVX", vkGetImageViewAddressNVX, "VK_NVX_image_view_handle"),
    /* VK_EXT_transform_feedback */
    VK_PROC_ALIAS("vkCmdBindTransformFeedbackBuffersEXT", vkCmdBindTransformFeedbackBuffersEXT, "VK_EXT_transform_feedback"),
    VK_PROC_ALIAS("vkCmdBeginTransformFeedbackEXT", vkCmdBeginTransformFeedbackEXT, "VK_EXT_transform_feedback"),
    VK_PROC_ALIAS("vkCmdEndTransformFeedbackEXT", vkCmdEndTransformFeedbackEXT, "VK_EXT_transform_feedback"),
    VK_PROC_ALIAS("vkCmdBeginQueryIndexedEXT", vkCmdBeginQueryIndexedEXT, "VK_EXT_transform_feedback"),
    VK_PROC_ALIAS("vkCmdEndQueryIndexedEXT", vkCmdEndQueryIndexedEXT, "VK_EXT_transform_feedback"),
    VK_PROC_ALIAS("vkCmdDrawIndirectByteCountEXT", vkCmdDrawIndirectByteCountEXT, "VK_EXT_transform_feedback"),
    /* VK_EXT_debug_utils (device/queue/cmdbuf-scoped) */
    VK_PROC_ALIAS("vkSetDebugUtilsObjectNameEXT", vkSetDebugUtilsObjectNameEXT, "VK_EXT_debug_utils"),
    VK_PROC_ALIAS("vkSetDebugUtilsObjectTagEXT", vkSetDebugUtilsObjectTagEXT, "VK_EXT_debug_utils"),
    VK_PROC_ALIAS("vkQueueBeginDebugUtilsLabelEXT", vkQueueBeginDebugUtilsLabelEXT, "VK_EXT_debug_utils"),
    VK_PROC_ALIAS("vkQueueEndDebugUtilsLabelEXT", vkQueueEndDebugUtilsLabelEXT, "VK_EXT_debug_utils"),
    VK_PROC_ALIAS("vkQueueInsertDebugUtilsLabelEXT", vkQueueInsertDebugUtilsLabelEXT, "VK_EXT_debug_utils"),
    VK_PROC_ALIAS("vkCmdBeginDebugUtilsLabelEXT", vkCmdBeginDebugUtilsLabelEXT, "VK_EXT_debug_utils"),
    VK_PROC_ALIAS("vkCmdEndDebugUtilsLabelEXT", vkCmdEndDebugUtilsLabelEXT, "VK_EXT_debug_utils"),
    VK_PROC_ALIAS("vkCmdInsertDebugUtilsLabelEXT", vkCmdInsertDebugUtilsLabelEXT, "VK_EXT_debug_utils"),
};

#undef VK_PROC
#undef VK_PROC_ALIAS

static PFN_vkVoidFunction lookup_global_proc(const char *name) {
    return lookup_proc_table(k_global_procs, sizeof(k_global_procs) / sizeof(k_global_procs[0]), name);
}

static PFN_vkVoidFunction lookup_inst_only_proc(VkInstance inst, const char *name) {
    PFN_vkVoidFunction fn = lookup_proc_table_inst(k_inst_only_procs, sizeof(k_inst_only_procs) / sizeof(k_inst_only_procs[0]), inst, name);
    return fn ? fn : (PFN_vkVoidFunction)(void *)bs_vk_fe_platform_lookup_inst_proc(name);
}

bs_vk_pfn_t bs_vk_fe_lookup_phys_dev_proc(const char *name) {
    PFN_vkVoidFunction fn = lookup_proc_table(k_phys_dev_procs, sizeof(k_phys_dev_procs) / sizeof(k_phys_dev_procs[0]), name);
    return fn ? (bs_vk_pfn_t)(void *)fn : bs_vk_fe_platform_lookup_phys_dev_proc(name);
}

static PFN_vkVoidFunction lookup_dev_proc(VkDevice dev, const char *name) {
    PFN_vkVoidFunction fn = lookup_proc_table_dev(k_dev_procs, sizeof(k_dev_procs) / sizeof(k_dev_procs[0]), dev, name);
    if (fn) return fn;
    const char *req_ext = NULL;
    bs_vk_pfn_t pfn = bs_vk_fe_platform_lookup_dev_proc(name, &req_ext);
    if (!pfn) return NULL;
    if (req_ext && dev && !bs_vk_fe_dev_has_ext(dev, req_ext)) return NULL;
    return (PFN_vkVoidFunction)(void *)pfn;
}
