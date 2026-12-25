/*
 * Blacksmith/wine/vk_pe/bs_vk_fe_v14.c
 * Standalone Vulkan 1.1 / 1.2 / 1.3 / 1.4 core parity translation unit.
 * Communicates with the core frontend strictly through opaque-handle bs_vk_fe_api.h
 * and public Vulkan entry points (zero direct internal struct or mutex access).
 */
#include "bs_vk_fe_core.h"
#include "bs_vk_fe_resources.h"
#include "bs_vk_fe_desc.h"
#include "bs_vk_fe_cmdbuf.h"
#include "bs_vk_os.h"
#include "bs_vk_wsi.h"

#include <stdint.h>
#include <stdlib.h>
#include "bs_bellows_mem_ops.h"
#include <string.h>

/* ============================================================================
 * Vulkan 1.1 Core Functions (full 28/28 parity)
 * ============================================================================ */
static void vk_write_bind_status(const void *pnext, VkResult r) {
    const VkBindMemoryStatus *st = (const VkBindMemoryStatus *)bs_vk_fe_find_pnext_const(
        pnext, VK_STRUCTURE_TYPE_BIND_MEMORY_STATUS);
    if (st && st->pResult) *st->pResult = r;
}

VKAPI_ATTR VkResult VKAPI_CALL vkBindBufferMemory2(VkDevice device, uint32_t bindInfoCount,
                                                   const VkBindBufferMemoryInfo *pBindInfos) {
    if (bindInfoCount > 0u && !pBindInfos) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult first_err = VK_SUCCESS;
    for (uint32_t i = 0u; i < bindInfoCount; i++) {
        VkResult r = vkBindBufferMemory(device, pBindInfos[i].buffer, pBindInfos[i].memory, pBindInfos[i].memoryOffset);
        vk_write_bind_status(pBindInfos[i].pNext, r);
        if (r != VK_SUCCESS && first_err == VK_SUCCESS) first_err = r;
    }
    return first_err;
}

VKAPI_ATTR VkResult VKAPI_CALL vkBindImageMemory2(VkDevice device, uint32_t bindInfoCount,
                                                  const VkBindImageMemoryInfo *pBindInfos) {
    if (bindInfoCount > 0u && !pBindInfos) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult first_err = VK_SUCCESS;
    for (uint32_t i = 0u; i < bindInfoCount; i++) {
        const VkBindImagePlaneMemoryInfo *pi = (const VkBindImagePlaneMemoryInfo *)bs_vk_fe_find_pnext_const(
            pBindInfos[i].pNext, VK_STRUCTURE_TYPE_BIND_IMAGE_PLANE_MEMORY_INFO);
        uint32_t plane_aspect = pi ? (uint32_t)pi->planeAspect : 0u;
        VkResult r = bs_vk_fe_bind_img_plane(device, pBindInfos[i].image, pBindInfos[i].memory,
                                             pBindInfos[i].memoryOffset, plane_aspect);
        vk_write_bind_status(pBindInfos[i].pNext, r);
        if (r != VK_SUCCESS && first_err == VK_SUCCESS) first_err = r;
    }
    return first_err;
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceGroupPeerMemoryFeatures(VkDevice d, uint32_t heapIndex,
                                                              uint32_t localDeviceIndex, uint32_t remoteDeviceIndex,
                                                              VkPeerMemoryFeatureFlags *pPeerMemoryFeatures) {
    (void)d; (void)heapIndex; (void)localDeviceIndex; (void)remoteDeviceIndex;
    if (pPeerMemoryFeatures) {
        *pPeerMemoryFeatures = VK_PEER_MEMORY_FEATURE_COPY_SRC_BIT | VK_PEER_MEMORY_FEATURE_COPY_DST_BIT |
                               VK_PEER_MEMORY_FEATURE_GENERIC_SRC_BIT | VK_PEER_MEMORY_FEATURE_GENERIC_DST_BIT;
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetDeviceMask(VkCommandBuffer commandBuffer, uint32_t deviceMask) {
    (void)commandBuffer; (void)deviceMask;
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumeratePhysicalDeviceGroups(VkInstance instance,
                                                               uint32_t *pPhysicalDeviceGroupCount,
                                                               VkPhysicalDeviceGroupProperties *pPhysicalDeviceGroupProperties) {
    if (!pPhysicalDeviceGroupCount) return VK_ERROR_INITIALIZATION_FAILED;
    uint32_t n = 0u;
    VkResult vr = bs_vk_fe_enum_prepare(pPhysicalDeviceGroupCount, pPhysicalDeviceGroupProperties, 1u, &n);
    if (n > 0u) {
        pPhysicalDeviceGroupProperties[0].sType               = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES;
        pPhysicalDeviceGroupProperties[0].physicalDeviceCount = 1u;
        pPhysicalDeviceGroupProperties[0].physicalDevices[0]  = bs_vk_fe_inst_phys_dev(instance);
        pPhysicalDeviceGroupProperties[0].subsetAllocation    = VK_FALSE;
    }
    return vr;
}

VKAPI_ATTR void VKAPI_CALL vkGetImageSparseMemoryRequirements2(VkDevice d,
                                                               const VkImageSparseMemoryRequirementsInfo2 *pInfo,
                                                               uint32_t *pCount,
                                                               VkSparseImageMemoryRequirements2 *pReqs) {
    (void)d; (void)pInfo; (void)pReqs;
    if (pCount) *pCount = 0u;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFormatProperties2(VkPhysicalDevice physicalDevice, VkFormat format,
                                                                VkFormatProperties2 *pFormatProperties) {
    if (!pFormatProperties) return;
    uint64_t lin = 0ull, opt = 0ull, buf = 0ull;
    bs_vk_fe_phys_fmt_feats(physicalDevice, format, &lin, &opt, &buf);
    pFormatProperties->formatProperties.linearTilingFeatures  = (VkFormatFeatureFlags)lin;
    pFormatProperties->formatProperties.optimalTilingFeatures = (VkFormatFeatureFlags)opt;
    pFormatProperties->formatProperties.bufferFeatures        = (VkFormatFeatureFlags)buf;
    VkFormatProperties3 *f3 = (VkFormatProperties3 *)bs_vk_fe_find_pnext_mut(
        pFormatProperties->pNext, VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3);
    if (f3) {
        f3->linearTilingFeatures  = (VkFormatFeatureFlags2)lin;
        f3->optimalTilingFeatures = (VkFormatFeatureFlags2)opt;
        f3->bufferFeatures        = (VkFormatFeatureFlags2)buf;
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceImageFormatProperties2(VkPhysicalDevice physicalDevice,
                                                                         const VkPhysicalDeviceImageFormatInfo2 *pInfo,
                                                                         VkImageFormatProperties2 *pProps) {
    if (!pInfo || !pProps) return VK_SUCCESS;
    const VkPhysicalDeviceExternalImageFormatInfo *eifi =
        (const VkPhysicalDeviceExternalImageFormatInfo *)bs_vk_fe_find_pnext_const(
            pInfo->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO);
    VkExternalImageFormatProperties *eifp = (VkExternalImageFormatProperties *)bs_vk_fe_find_pnext_mut(
        pProps->pNext, VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES);
    if (eifp) bs_mem_zero(NULL, &eifp->externalMemoryProperties, sizeof(eifp->externalMemoryProperties));
    uint32_t win32_mask = bs_vk_wsi_extmem_supported()
        ? (uint32_t)(VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT | VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT)
        : 0u;
    uint32_t req_ht = eifi ? (uint32_t)eifi->handleType : 0u;
    if (req_ht != 0u && ((req_ht & win32_mask) == 0u || (req_ht & (req_ht - 1u)) != 0u)) {
        bs_mem_zero(NULL, &pProps->imageFormatProperties, sizeof(pProps->imageFormatProperties));
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    }
    VkResult r = vkGetPhysicalDeviceImageFormatProperties(physicalDevice, pInfo->format, pInfo->type, pInfo->tiling,
                                                          pInfo->usage, pInfo->flags, &pProps->imageFormatProperties);
    if (r == VK_SUCCESS) {
        if (req_ht != 0u && eifp) {
            eifp->externalMemoryProperties.externalMemoryFeatures =
                VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT |
                VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT |
                VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
            eifp->externalMemoryProperties.exportFromImportedHandleTypes = win32_mask;
            eifp->externalMemoryProperties.compatibleHandleTypes         = win32_mask;
        }
        VkSamplerYcbcrConversionImageFormatProperties *yp =
            (VkSamplerYcbcrConversionImageFormatProperties *)bs_vk_fe_find_pnext_mut(
                pProps->pNext, VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_IMAGE_FORMAT_PROPERTIES);
        if (yp) yp->combinedImageSamplerDescriptorCount = 1u;
        VkHostImageCopyDevicePerformanceQuery *hicp =
            (VkHostImageCopyDevicePerformanceQuery *)bs_vk_fe_find_pnext_mut(
                pProps->pNext, VK_STRUCTURE_TYPE_HOST_IMAGE_COPY_DEVICE_PERFORMANCE_QUERY);
        if (hicp) {
            hicp->optimalDeviceAccess   = VK_TRUE;
            hicp->identicalMemoryLayout = VK_TRUE;
        }
    }
    return r;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceQueueFamilyProperties2(VkPhysicalDevice physicalDevice,
                                                                     uint32_t *pQueueFamilyPropertyCount,
                                                                     VkQueueFamilyProperties2 *pQueueFamilyProperties) {
    if (!pQueueFamilyPropertyCount) return;
    if (!pQueueFamilyProperties) {
        vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, pQueueFamilyPropertyCount, NULL);
        return;
    }
    VkQueueFamilyProperties tmp[16];
    uint32_t avail = 16u;
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &avail, tmp);
    uint32_t n = 0u;
    (void)bs_vk_fe_enum_prepare(pQueueFamilyPropertyCount, pQueueFamilyProperties, avail, &n);
    for (uint32_t i = 0u; i < n; i++) {
        pQueueFamilyProperties[i].queueFamilyProperties = tmp[i];
        VkQueueFamilyGlobalPriorityProperties *gp =
            (VkQueueFamilyGlobalPriorityProperties *)bs_vk_fe_find_pnext_mut(
                pQueueFamilyProperties[i].pNext, VK_STRUCTURE_TYPE_QUEUE_FAMILY_GLOBAL_PRIORITY_PROPERTIES);
        if (gp) {
            gp->priorityCount = 1u;
            gp->priorities[0] = VK_QUEUE_GLOBAL_PRIORITY_MEDIUM;
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties2(VkPhysicalDevice physicalDevice,
                                                                VkPhysicalDeviceMemoryProperties2 *pMemProps) {
    if (!pMemProps) return;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT *b_out =
        (VkPhysicalDeviceMemoryBudgetPropertiesEXT *)bs_vk_fe_find_pnext_mut(
            pMemProps->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT);
    uint64_t budget = 0ull, usage = 0ull;
    bs_vk_fe_phys_mem_props_budget(physicalDevice, &pMemProps->memoryProperties,
                                   b_out ? &budget : NULL, b_out ? &usage : NULL);
    if (b_out) {
        bs_mem_zero(NULL, b_out->heapBudget, sizeof(b_out->heapBudget));
        bs_mem_zero(NULL, b_out->heapUsage, sizeof(b_out->heapUsage));
        b_out->heapBudget[0] = budget;
        b_out->heapUsage[0]  = usage;
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceSparseImageFormatProperties2(
    VkPhysicalDevice physicalDevice, const VkPhysicalDeviceSparseImageFormatInfo2 *pFormatInfo,
    uint32_t *pPropertyCount, VkSparseImageFormatProperties2 *pProperties) {
    (void)physicalDevice; (void)pFormatInfo; (void)pProperties;
    if (pPropertyCount) *pPropertyCount = 0u;
}

VKAPI_ATTR void VKAPI_CALL vkTrimCommandPool(VkDevice device, VkCommandPool commandPool, VkCommandPoolTrimFlags flags) {
    (void)device; (void)commandPool; (void)flags;
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceQueue2(VkDevice device, const VkDeviceQueueInfo2 *pQueueInfo, VkQueue *pQueue) {
    if (!pQueueInfo || !pQueue) return;
    vkGetDeviceQueue(device, pQueueInfo->queueFamilyIndex, pQueueInfo->queueIndex, pQueue);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceExternalBufferProperties(
    VkPhysicalDevice physicalDevice, const VkPhysicalDeviceExternalBufferInfo *pExternalBufferInfo,
    VkExternalBufferProperties *pExternalBufferProperties) {
    (void)physicalDevice;
    if (!pExternalBufferProperties) return;
    bs_mem_zero(NULL, &pExternalBufferProperties->externalMemoryProperties, sizeof(VkExternalMemoryProperties));
    if (!pExternalBufferInfo || !bs_vk_wsi_extmem_supported()) return;
    uint32_t win32_mask = (uint32_t)(VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT |
                                     VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT);
    uint32_t ht = (uint32_t)pExternalBufferInfo->handleType;
    if (ht != 0u && (ht & win32_mask) == ht && (ht & (ht - 1u)) == 0u) {
        pExternalBufferProperties->externalMemoryProperties.externalMemoryFeatures =
            VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
        pExternalBufferProperties->externalMemoryProperties.exportFromImportedHandleTypes = win32_mask;
        pExternalBufferProperties->externalMemoryProperties.compatibleHandleTypes         = win32_mask;
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceExternalFenceProperties(
    VkPhysicalDevice physicalDevice, const VkPhysicalDeviceExternalFenceInfo *pExternalFenceInfo,
    VkExternalFenceProperties *pExternalFenceProperties) {
    (void)physicalDevice; (void)pExternalFenceInfo;
    if (pExternalFenceProperties) {
        pExternalFenceProperties->exportFromImportedHandleTypes = 0u;
        pExternalFenceProperties->compatibleHandleTypes         = 0u;
        pExternalFenceProperties->externalFenceFeatures         = 0u;
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceExternalSemaphoreProperties(
    VkPhysicalDevice physicalDevice, const VkPhysicalDeviceExternalSemaphoreInfo *pExternalSemaphoreInfo,
    VkExternalSemaphoreProperties *pExternalSemaphoreProperties) {
    (void)physicalDevice; (void)pExternalSemaphoreInfo;
    if (pExternalSemaphoreProperties) {
        pExternalSemaphoreProperties->exportFromImportedHandleTypes = 0u;
        pExternalSemaphoreProperties->compatibleHandleTypes         = 0u;
        pExternalSemaphoreProperties->externalSemaphoreFeatures     = 0u;
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdDispatchBase(VkCommandBuffer commandBuffer, uint32_t baseGroupX, uint32_t baseGroupY,
                                             uint32_t baseGroupZ, uint32_t groupCountX, uint32_t groupCountY,
                                             uint32_t groupCountZ) {
    if (!commandBuffer || groupCountX == 0u || groupCountY == 0u || groupCountZ == 0u) return;
    vk_cmd_dispatch_t *c = (vk_cmd_dispatch_t *)bs_vk_fe_cmd_alloc_pkt(commandBuffer, VK_CMD_DISPATCH, (uint32_t)sizeof(*c));
    if (!c) return;
    c->gx     = groupCountX; c->gy = groupCountY; c->gz = groupCountZ;
    c->base_x = baseGroupX;  c->base_y = baseGroupY; c->base_z = baseGroupZ;
}

/* Real VkDescriptorUpdateTemplate (used by DXVK, vkd3d, and modern Vulkan engines) */
typedef struct vk_desc_template_obj {
    uint32_t                         entry_count;
    VkDescriptorUpdateTemplateEntry *entries;
    VkPipelineBindPoint              bind_point;
    uint32_t                         set_index;
} vk_desc_template_obj_t;

VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorUpdateTemplate(VkDevice device,
                                                                const VkDescriptorUpdateTemplateCreateInfo *pCreateInfo,
                                                                const VkAllocationCallbacks *pAllocator,
                                                                VkDescriptorUpdateTemplate *pDescriptorUpdateTemplate) {
    (void)device; (void)pAllocator;
    if (!pCreateInfo || !pDescriptorUpdateTemplate) return VK_ERROR_INITIALIZATION_FAILED;
    vk_desc_template_obj_t *t = (vk_desc_template_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(vk_desc_template_obj_t));
    if (!t) return VK_ERROR_OUT_OF_HOST_MEMORY;
    t->entry_count = pCreateInfo->descriptorUpdateEntryCount;
    t->bind_point  = pCreateInfo->pipelineBindPoint;
    t->set_index   = pCreateInfo->set;
    if (t->entry_count > 0u && pCreateInfo->pDescriptorUpdateEntries) {
        t->entries = (VkDescriptorUpdateTemplateEntry *)bs_mem_host_alloc(NULL, t->entry_count * sizeof(VkDescriptorUpdateTemplateEntry), 16u);
        if (!t->entries) { bs_mem_host_free(NULL, t); return VK_ERROR_OUT_OF_HOST_MEMORY; }
        bs_mem_copy(NULL, t->entries, t->entry_count * sizeof(VkDescriptorUpdateTemplateEntry), pCreateInfo->pDescriptorUpdateEntries, t->entry_count * sizeof(VkDescriptorUpdateTemplateEntry));
    }
    *pDescriptorUpdateTemplate = (VkDescriptorUpdateTemplate)(uintptr_t)t;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorUpdateTemplate(VkDevice device,
                                                             VkDescriptorUpdateTemplate descriptorUpdateTemplate,
                                                             const VkAllocationCallbacks *pAllocator) {
    (void)device; (void)pAllocator;
    vk_desc_template_obj_t *t = (vk_desc_template_obj_t *)(uintptr_t)descriptorUpdateTemplate;
    if (!t) return;
    bs_mem_host_free(NULL, t->entries);
    bs_mem_host_free(NULL, t);
}

static void vk_desc_tpl_fill_write(VkWriteDescriptorSet *w,
                                   VkWriteDescriptorSetAccelerationStructureKHR *was,
                                   VkDescriptorSet dstSet,
                                   const VkDescriptorUpdateTemplateEntry *e,
                                   uint32_t j, const uint8_t *ptr) {
    bs_mem_zero(NULL, w, sizeof(*w));
    w->sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w->dstSet          = dstSet;
    w->dstBinding      = e->dstBinding;
    w->dstArrayElement = e->dstArrayElement + j;
    w->descriptorCount = 1u;
    w->descriptorType  = e->descriptorType;
    switch (e->descriptorType) {
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:
            w->pBufferInfo = (const VkDescriptorBufferInfo *)ptr;
            break;
        case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
        case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
            w->pTexelBufferView = (const VkBufferView *)ptr;
            break;
        case VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR:
            bs_mem_zero(NULL, was, sizeof(*was));
            was->sType                      = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
            was->accelerationStructureCount = 1u;
            was->pAccelerationStructures    = (const VkAccelerationStructureKHR *)ptr;
            w->pNext                        = was;
            break;
        default:
            w->pImageInfo = (const VkDescriptorImageInfo *)ptr;
            break;
    }
}

typedef void (*vk_desc_tpl_emit_fn_t)(void *ctx, const VkWriteDescriptorSet *w);

static void vk_desc_tpl_apply(const vk_desc_template_obj_t *t, VkDescriptorSet dstSet,
                              const void *pData, vk_desc_tpl_emit_fn_t emit, void *ctx) {
    if (!t || !pData || !emit) return;
    const uint8_t *base = (const uint8_t *)pData;
    for (uint32_t i = 0u; i < t->entry_count; i++) {
        const VkDescriptorUpdateTemplateEntry *e = &t->entries[i];
        if (e->descriptorCount == 0u) continue;
        if (e->descriptorType == VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK) {
            VkWriteDescriptorSetInlineUniformBlock wiub;
            bs_mem_zero(NULL, &wiub, sizeof(wiub));
            wiub.sType    = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_INLINE_UNIFORM_BLOCK;
            wiub.dataSize = e->descriptorCount;
            wiub.pData    = base + e->offset;
            VkWriteDescriptorSet w;
            bs_mem_zero(NULL, &w, sizeof(w));
            w.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.pNext           = &wiub;
            w.dstSet          = dstSet;
            w.dstBinding      = e->dstBinding;
            w.dstArrayElement = e->dstArrayElement;
            w.descriptorCount = e->descriptorCount;
            w.descriptorType  = e->descriptorType;
            emit(ctx, &w);
            continue;
        }
        for (uint32_t j = 0u; j < e->descriptorCount; j++) {
            VkWriteDescriptorSetAccelerationStructureKHR was;
            VkWriteDescriptorSet w;
            vk_desc_tpl_fill_write(&w, &was, dstSet, e, j, base + e->offset + (size_t)j * e->stride);
            emit(ctx, &w);
        }
    }
}

static void vk_desc_tpl_emit_update(void *ctx, const VkWriteDescriptorSet *w) {
    vkUpdateDescriptorSets((VkDevice)ctx, 1u, w, 0u, NULL);
}

VKAPI_ATTR void VKAPI_CALL vkUpdateDescriptorSetWithTemplate(VkDevice device, VkDescriptorSet descriptorSet,
                                                             VkDescriptorUpdateTemplate descriptorUpdateTemplate,
                                                             const void *pData) {
    vk_desc_template_obj_t *t = (vk_desc_template_obj_t *)(uintptr_t)descriptorUpdateTemplate;
    if (!t || !pData || !descriptorSet) return;
    vk_desc_tpl_apply(t, descriptorSet, pData, vk_desc_tpl_emit_update, device);
}

VKAPI_ATTR void VKAPI_CALL vkGetDescriptorSetLayoutSupport(VkDevice device,
                                                           const VkDescriptorSetLayoutCreateInfo *pCreateInfo,
                                                           VkDescriptorSetLayoutSupport *pSupport) {
    if (!pSupport) return;
    pSupport->supported = VK_FALSE;
    if (!bs_vk_fe_dev_cli(device) || !pCreateInfo) return;
    uint32_t decl_cnt = 0u;
    bs_vk_bulk_ref_t ref;
    if (!bs_vk_fe_dsl_stage_blob(device, pCreateInfo, 0u, 0, &decl_cnt, NULL, &ref)) return;
    vk_ans_cache_pkt_t ans;
    if (bs_vk_fe_ask_query(device, VK_ASK_DSL_SUPPORT, decl_cnt, 0u, 0ull,
                           &ref, &ans, (uint32_t)sizeof(ans))) {
        pSupport->supported = (ans.status == 1u) ? VK_TRUE : VK_FALSE;
        VkDescriptorSetVariableDescriptorCountLayoutSupport *vs =
            (VkDescriptorSetVariableDescriptorCountLayoutSupport *)bs_vk_fe_find_pnext_mut(
                pSupport->pNext, VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_LAYOUT_SUPPORT);
        if (vs) vs->maxVariableDescriptorCount = ans.entry_count;
    }
}

/* vkCreateSamplerYcbcrConversion / vkDestroySamplerYcbcrConversion live in bs_vk_fe_resources.c. */

/* ============================================================================
 * Vulkan 1.2 Core Functions (full 13/13 parity: Timeline Semaphores, RenderPass2, BDA)
 * ============================================================================ */
VKAPI_ATTR void VKAPI_CALL vkResetQueryPool(VkDevice device, VkQueryPool queryPool,
                                            uint32_t firstQuery, uint32_t queryCount) {
    bs_vk_fe_reset_query_pool(device, queryPool, firstQuery, queryCount);
}

VKAPI_ATTR VkDeviceAddress VKAPI_CALL vkGetBufferDeviceAddress(VkDevice device,
                                                               const VkBufferDeviceAddressInfo *pInfo) {
    if (!pInfo) return 0ull;
    uint32_t slot = 0u, gen = 0u;
    if (!bs_vk_fe_buf_resolve(pInfo->buffer, &slot, &gen, NULL) || slot == 0u) return 0ull;
    vk_ans_bda_pkt_t ans;
    if (bs_vk_fe_ask_query(device, VK_ASK_BUF_BDA, slot, gen, 0ull, NULL, &ans, (uint32_t)sizeof(ans))) {
        return (VkDeviceAddress)ans.addr;
    }
    return 0ull;
}

VKAPI_ATTR uint64_t VKAPI_CALL vkGetBufferOpaqueCaptureAddress(VkDevice device,
                                                               const VkBufferDeviceAddressInfo *pInfo) {
    return (uint64_t)vkGetBufferDeviceAddress(device, pInfo);
}

VKAPI_ATTR uint64_t VKAPI_CALL vkGetDeviceMemoryOpaqueCaptureAddress(VkDevice device,
                                                                     const VkDeviceMemoryOpaqueCaptureAddressInfo *pInfo) {
    (void)device;
    return pInfo ? bs_vk_fe_mem_opaque_addr(pInfo->memory) : 0ull;
}

VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndirectCount(VkCommandBuffer commandBuffer, VkBuffer buffer, VkDeviceSize offset,
                                                  VkBuffer countBuffer, VkDeviceSize countBufferOffset,
                                                  uint32_t maxDrawCount, uint32_t stride) {
    bs_vk_fe_cmd_draw_indirect_count(commandBuffer, VK_CMD_DRAW_INDIRECT_COUNT, buffer, offset,
                                     countBuffer, countBufferOffset, maxDrawCount, stride, 16u);
}

VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndexedIndirectCount(VkCommandBuffer commandBuffer, VkBuffer buffer,
                                                         VkDeviceSize offset, VkBuffer countBuffer,
                                                         VkDeviceSize countBufferOffset, uint32_t maxDrawCount,
                                                         uint32_t stride) {
    bs_vk_fe_cmd_draw_indirect_count(commandBuffer, VK_CMD_DRAW_INDEXED_INDIRECT_COUNT, buffer, offset,
                                     countBuffer, countBufferOffset, maxDrawCount, stride, 20u);
}

VKAPI_ATTR void VKAPI_CALL vkCmdDrawMeshTasksEXT(VkCommandBuffer commandBuffer,
                                                 uint32_t groupCountX, uint32_t groupCountY, uint32_t groupCountZ) {
    if (!commandBuffer || groupCountX == 0u || groupCountY == 0u || groupCountZ == 0u) return;
    vk_cmd_draw_mesh_tasks_t *c =
        (vk_cmd_draw_mesh_tasks_t *)bs_vk_fe_cmd_alloc_pkt(commandBuffer, VK_CMD_DRAW_MESH_TASKS, (uint32_t)sizeof(*c));
    if (!c) return;
    c->gx = groupCountX; c->gy = groupCountY; c->gz = groupCountZ;
}

VKAPI_ATTR void VKAPI_CALL vkCmdDrawMeshTasksIndirectEXT(VkCommandBuffer commandBuffer, VkBuffer buffer,
                                                         VkDeviceSize offset, uint32_t drawCount, uint32_t stride) {
    bs_vk_fe_cmd_draw_indirect(commandBuffer, VK_CMD_DRAW_MESH_TASKS_INDIRECT, buffer, offset, drawCount, stride, 12u);
}

VKAPI_ATTR void VKAPI_CALL vkCmdDrawMeshTasksIndirectCountEXT(VkCommandBuffer commandBuffer, VkBuffer buffer,
                                                              VkDeviceSize offset, VkBuffer countBuffer,
                                                              VkDeviceSize countBufferOffset, uint32_t maxDrawCount,
                                                              uint32_t stride) {
    bs_vk_fe_cmd_draw_indirect_count(commandBuffer, VK_CMD_DRAW_MESH_TASKS_INDIRECT_COUNT, buffer, offset,
                                     countBuffer, countBufferOffset, maxDrawCount, stride, 12u);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateRenderPass2(VkDevice device, const VkRenderPassCreateInfo2 *pCreateInfo,
                                                   const VkAllocationCallbacks *pAllocator, VkRenderPass *pRenderPass) {
    (void)pAllocator;
    return bs_vk_fe_rp_create_v2(device, pCreateInfo, pRenderPass);
}

VKAPI_ATTR void VKAPI_CALL vkCmdBeginRenderPass2(VkCommandBuffer commandBuffer,
                                                 const VkRenderPassBeginInfo *pRenderPassBegin,
                                                 const VkSubpassBeginInfo *pSubpassBeginInfo) {
    vkCmdBeginRenderPass(commandBuffer, pRenderPassBegin,
                         pSubpassBeginInfo ? pSubpassBeginInfo->contents : VK_SUBPASS_CONTENTS_INLINE);
}

VKAPI_ATTR void VKAPI_CALL vkCmdNextSubpass2(VkCommandBuffer commandBuffer,
                                             const VkSubpassBeginInfo *pSubpassBeginInfo,
                                             const VkSubpassEndInfo *pSubpassEndInfo) {
    (void)pSubpassEndInfo;
    vkCmdNextSubpass(commandBuffer, pSubpassBeginInfo ? pSubpassBeginInfo->contents : VK_SUBPASS_CONTENTS_INLINE);
}

VKAPI_ATTR void VKAPI_CALL vkCmdEndRenderPass2(VkCommandBuffer commandBuffer,
                                               const VkSubpassEndInfo *pSubpassEndInfo) {
    (void)pSubpassEndInfo;
    vkCmdEndRenderPass(commandBuffer);
}

/* ============================================================================
 * Vulkan 1.3 Core Functions (full 37/37 parity: Dynamic Rendering, Sync2,
 * CopyCommands2, Extended Dynamic State, PrivateData, Maintenance4)
 * ============================================================================ */
VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceToolProperties(VkPhysicalDevice physicalDevice,
                                                                 uint32_t *pToolCount,
                                                                 VkPhysicalDeviceToolProperties *pToolProperties) {
    (void)physicalDevice; (void)pToolProperties;
    if (pToolCount) *pToolCount = 0u;
    return VK_SUCCESS;
}

#define VK_PRIV_INIT_CAP 64u
#define VK_PRIV_EMPTY    0u
#define VK_PRIV_LIVE     1u
#define VK_PRIV_TOMB     2u

typedef struct vk_priv_data_entry {
    uint64_t slot;
    uint64_t obj_handle;
    uint64_t data;
    uint32_t obj_type;
    uint8_t  state;
    uint8_t  pad[3];
} vk_priv_data_entry_t;

typedef struct vk_priv_dev_state {
    bs_vk_mutex_t         lock;
    uint32_t              next_slot;
    uint32_t              cap;
    uint32_t              live;
    uint32_t              used;
    vk_priv_data_entry_t *entries;
} vk_priv_dev_state_t;

static uint64_t vk_priv_hash(uint64_t slot, uint32_t obj_type, uint64_t obj_handle) {
    uint64_t h = (slot * 0x9E3779B97F4A7C15ull) ^ (obj_handle * 0xBF58476D1CE4E5B9ull) ^
                 ((uint64_t)obj_type * 0x94D049BB133111EBull);
    h ^= h >> 30;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 27;
    return h;
}

static int vk_priv_find_slot(const vk_priv_dev_state_t *st, uint64_t slot, uint32_t obj_type,
                             uint64_t obj_handle, uint32_t *out_idx) {
    uint32_t mask = st->cap - 1u;
    uint32_t idx  = (uint32_t)vk_priv_hash(slot, obj_type, obj_handle) & mask;
    uint32_t tomb = UINT32_MAX;
    for (uint32_t n = 0u; n < st->cap; n++) {
        const vk_priv_data_entry_t *e = &st->entries[idx];
        if (e->state == VK_PRIV_EMPTY) {
            if (out_idx) *out_idx = (tomb != UINT32_MAX) ? tomb : idx;
            return 0;
        }
        if (e->state == VK_PRIV_LIVE) {
            if (e->slot == slot && e->obj_type == obj_type && e->obj_handle == obj_handle) {
                if (out_idx) *out_idx = idx;
                return 1;
            }
        } else if (tomb == UINT32_MAX) {
            tomb = idx;
        }
        idx = (idx + 1u) & mask;
    }
    if (out_idx) *out_idx = (tomb != UINT32_MAX) ? tomb : 0u;
    return 0;
}

static int vk_priv_rehash_locked(vk_priv_dev_state_t *st, uint32_t new_cap) {
    vk_priv_data_entry_t *ne = (vk_priv_data_entry_t *)bs_mem_host_calloc(NULL, new_cap, sizeof(*ne));
    if (!ne) return 0;
    uint32_t mask = new_cap - 1u;
    for (uint32_t i = 0u; i < st->cap; i++) {
        const vk_priv_data_entry_t *src = &st->entries[i];
        if (src->state != VK_PRIV_LIVE) continue;
        uint32_t idx = (uint32_t)vk_priv_hash(src->slot, src->obj_type, src->obj_handle) & mask;
        while (ne[idx].state == VK_PRIV_LIVE) idx = (idx + 1u) & mask;
        ne[idx] = *src;
    }
    bs_mem_host_free(NULL, st->entries);
    st->entries = ne;
    st->cap     = new_cap;
    st->used    = st->live;
    return 1;
}

static void *vk_priv_ctor(void) {
    vk_priv_dev_state_t *st = (vk_priv_dev_state_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*st));
    if (st) bs_vk_mutex_init(&st->lock);
    return st;
}
static void vk_priv_dtor(void *p) {
    vk_priv_dev_state_t *st = (vk_priv_dev_state_t *)p;
    if (!st) return;
    bs_mem_host_free(NULL, st->entries);
    bs_vk_mutex_destroy(&st->lock);
    bs_mem_host_free(NULL, st);
}
static vk_priv_dev_state_t *vk_priv_state(VkDevice d) {
    return (vk_priv_dev_state_t *)bs_vk_fe_dev_substate(d, BS_VK_FE_DEV_SUB_PRIV, vk_priv_ctor, vk_priv_dtor);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreatePrivateDataSlot(VkDevice device,
                                                       const VkPrivateDataSlotCreateInfo *pCreateInfo,
                                                       const VkAllocationCallbacks *pAllocator,
                                                       VkPrivateDataSlot *pPrivateDataSlot) {
    (void)pCreateInfo; (void)pAllocator;
    vk_priv_dev_state_t *st = vk_priv_state(device);
    if (!st || !pPrivateDataSlot) return VK_ERROR_INITIALIZATION_FAILED;
    bs_vk_mutex_lock(&st->lock);
    uint32_t s = ++st->next_slot;
    if (s == 0u) s = ++st->next_slot;
    bs_vk_mutex_unlock(&st->lock);
    *pPrivateDataSlot = (VkPrivateDataSlot)(uintptr_t)s;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyPrivateDataSlot(VkDevice device, VkPrivateDataSlot privateDataSlot,
                                                    const VkAllocationCallbacks *pAllocator) {
    (void)pAllocator;
    vk_priv_dev_state_t *st = vk_priv_state(device);
    uint64_t slot = (uint64_t)(uintptr_t)privateDataSlot;
    if (!st || slot == 0ull) return;
    bs_vk_mutex_lock(&st->lock);
    for (uint32_t i = 0u; i < st->cap; i++) {
        if (st->entries[i].state == VK_PRIV_LIVE && st->entries[i].slot == slot) {
            st->entries[i].state = VK_PRIV_TOMB;
            if (st->live > 0u) st->live--;
        }
    }
    bs_vk_mutex_unlock(&st->lock);
}

VKAPI_ATTR VkResult VKAPI_CALL vkSetPrivateData(VkDevice device, VkObjectType objectType, uint64_t objectHandle,
                                                VkPrivateDataSlot privateDataSlot, uint64_t data) {
    vk_priv_dev_state_t *st = vk_priv_state(device);
    if (!st) return VK_SUCCESS;
    uint64_t slot = (uint64_t)(uintptr_t)privateDataSlot;
    bs_vk_mutex_lock(&st->lock);
    uint32_t idx = 0u;
    if (st->entries && st->cap > 0u && vk_priv_find_slot(st, slot, (uint32_t)objectType, objectHandle, &idx)) {
        st->entries[idx].data = data;
        bs_vk_mutex_unlock(&st->lock);
        return VK_SUCCESS;
    }
    if (st->cap == 0u || (uint64_t)(st->used + 1u) * 10ull >= (uint64_t)st->cap * 6ull) {
        uint32_t nc = (st->cap == 0u) ? VK_PRIV_INIT_CAP
                                      : ((st->live * 2u < st->cap) ? st->cap : (st->cap * 2u));
        if (nc < st->cap || !vk_priv_rehash_locked(st, nc)) {
            bs_vk_mutex_unlock(&st->lock);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
    }
    (void)vk_priv_find_slot(st, slot, (uint32_t)objectType, objectHandle, &idx);
    vk_priv_data_entry_t *e = &st->entries[idx];
    if (e->state == VK_PRIV_EMPTY) st->used++;
    e->slot       = slot;
    e->obj_handle = objectHandle;
    e->data       = data;
    e->obj_type   = (uint32_t)objectType;
    e->state      = VK_PRIV_LIVE;
    st->live++;
    bs_vk_mutex_unlock(&st->lock);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkGetPrivateData(VkDevice device, VkObjectType objectType, uint64_t objectHandle,
                                            VkPrivateDataSlot privateDataSlot, uint64_t *pData) {
    if (!pData) return;
    *pData = 0ull;
    vk_priv_dev_state_t *st = vk_priv_state(device);
    if (!st) return;
    uint64_t slot = (uint64_t)(uintptr_t)privateDataSlot;
    bs_vk_mutex_lock(&st->lock);
    uint32_t idx = 0u;
    if (st->entries && st->cap > 0u && vk_priv_find_slot(st, slot, (uint32_t)objectType, objectHandle, &idx)) {
        *pData = st->entries[idx].data;
    }
    bs_vk_mutex_unlock(&st->lock);
}

VKAPI_ATTR void VKAPI_CALL vkCmdPipelineBarrier2(VkCommandBuffer commandBuffer,
                                                 const VkDependencyInfo *pDependencyInfo) {
    bs_vk_fe_cmd_emit_dep_info2(commandBuffer, 0u, 0u, pDependencyInfo);
}

VKAPI_ATTR void VKAPI_CALL vkCmdWriteTimestamp2(VkCommandBuffer commandBuffer, VkPipelineStageFlags2 stage,
                                                VkQueryPool queryPool, uint32_t query) {
    bs_vk_fe_cmd_write_timestamp(commandBuffer, queryPool, query, (uint64_t)stage);
}

static VkResult vk_queue_submit2_one(VkQueue queue, const VkSubmitInfo2 *s2, VkFence fence) {
    VkCommandBuffer      cbs_stack[64];
    VkSemaphore          wait_stack[64];
    uint64_t             wval_stack[64];
    VkPipelineStageFlags wstg_stack[64];
    VkSemaphore          sig_stack[64];
    uint64_t             val_stack[64];
    uint32_t n  = s2->pCommandBufferInfos ? s2->commandBufferInfoCount : 0u;
    uint32_t wc = s2->pWaitSemaphoreInfos   ? s2->waitSemaphoreInfoCount   : 0u;
    uint32_t sc = s2->pSignalSemaphoreInfos ? s2->signalSemaphoreInfoCount : 0u;
    if (n > 1048576u || wc > 1048576u || sc > 1048576u) return VK_ERROR_OUT_OF_HOST_MEMORY;

    VkCommandBuffer      *cbs   = (n  <= 64u) ? cbs_stack  : (VkCommandBuffer *)bs_mem_host_alloc(NULL, (size_t)n * sizeof(*cbs), 16u);
    VkSemaphore          *waits = (wc <= 64u) ? wait_stack : (VkSemaphore *)bs_mem_host_alloc(NULL, (size_t)wc * sizeof(*waits), 16u);
    uint64_t             *wvals = (wc <= 64u) ? wval_stack : (uint64_t *)bs_mem_host_alloc(NULL, (size_t)wc * sizeof(*wvals), 16u);
    VkPipelineStageFlags *wstgs = (wc <= 64u) ? wstg_stack : (VkPipelineStageFlags *)bs_mem_host_alloc(NULL, (size_t)wc * sizeof(*wstgs), 16u);
    VkSemaphore          *sigs  = (sc <= 64u) ? sig_stack  : (VkSemaphore *)bs_mem_host_alloc(NULL, (size_t)sc * sizeof(*sigs), 16u);
    uint64_t             *vals  = (sc <= 64u) ? val_stack  : (uint64_t *)bs_mem_host_alloc(NULL, (size_t)sc * sizeof(*vals), 16u);
    VkResult res = VK_ERROR_OUT_OF_HOST_MEMORY;
    if (cbs && waits && wvals && wstgs && sigs && vals) {
        for (uint32_t j = 0u; j < n;  j++) cbs[j] = s2->pCommandBufferInfos[j].commandBuffer;
        for (uint32_t j = 0u; j < wc; j++) {
            waits[j] = s2->pWaitSemaphoreInfos[j].semaphore;
            wvals[j] = s2->pWaitSemaphoreInfos[j].value;
            wstgs[j] = (VkPipelineStageFlags)(s2->pWaitSemaphoreInfos[j].stageMask & 0xFFFFFFFFull);
        }
        for (uint32_t j = 0u; j < sc; j++) {
            sigs[j] = s2->pSignalSemaphoreInfos[j].semaphore;
            vals[j] = s2->pSignalSemaphoreInfos[j].value;
        }
        VkTimelineSemaphoreSubmitInfo ts = {
            VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, NULL,
            wc, wc ? wvals : NULL, sc, sc ? vals : NULL
        };
        VkSubmitInfo si = {
            VK_STRUCTURE_TYPE_SUBMIT_INFO, (wc || sc) ? &ts : NULL,
            wc, wc ? waits : NULL, wc ? wstgs : NULL,
            n,  n  ? cbs   : NULL,
            sc, sc ? sigs  : NULL
        };
        res = vkQueueSubmit(queue, 1u, &si, fence);
    }
    if (cbs   && cbs   != cbs_stack)  bs_mem_host_free(NULL, cbs);
    if (waits && waits != wait_stack) bs_mem_host_free(NULL, waits);
    if (wvals && wvals != wval_stack) bs_mem_host_free(NULL, wvals);
    if (wstgs && wstgs != wstg_stack) bs_mem_host_free(NULL, wstgs);
    if (sigs  && sigs  != sig_stack)  bs_mem_host_free(NULL, sigs);
    if (vals  && vals  != val_stack)  bs_mem_host_free(NULL, vals);
    return res;
}

VKAPI_ATTR VkResult VKAPI_CALL vkQueueSubmit2(VkQueue queue, uint32_t submitCount,
                                              const VkSubmitInfo2 *pSubmits, VkFence fence) {
    if (submitCount == 0u || !pSubmits) {
        return (fence != VK_NULL_HANDLE) ? vkQueueSubmit(queue, 0u, NULL, fence) : VK_SUCCESS;
    }
    for (uint32_t i = 0u; i < submitCount; i++) {
        VkResult res = vk_queue_submit2_one(queue, &pSubmits[i], (i + 1u == submitCount) ? fence : VK_NULL_HANDLE);
        if (res != VK_SUCCESS) return res;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyBuffer2(VkCommandBuffer commandBuffer, const VkCopyBufferInfo2 *pInfo) {
    if (!pInfo || pInfo->regionCount == 0u || !pInfo->pRegions) return;
    for (uint32_t i = 0u; i < pInfo->regionCount; i++) {
        VkBufferCopy r = { pInfo->pRegions[i].srcOffset, pInfo->pRegions[i].dstOffset, pInfo->pRegions[i].size };
        vkCmdCopyBuffer(commandBuffer, pInfo->srcBuffer, pInfo->dstBuffer, 1u, &r);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyImage2(VkCommandBuffer commandBuffer, const VkCopyImageInfo2 *pInfo) {
    if (!pInfo || pInfo->regionCount == 0u || !pInfo->pRegions) return;
    for (uint32_t i = 0u; i < pInfo->regionCount; i++) {
        VkImageCopy r;
        bs_mem_zero(NULL, &r, sizeof(r));
        r.srcSubresource = pInfo->pRegions[i].srcSubresource;
        r.srcOffset      = pInfo->pRegions[i].srcOffset;
        r.dstSubresource = pInfo->pRegions[i].dstSubresource;
        r.dstOffset      = pInfo->pRegions[i].dstOffset;
        r.extent         = pInfo->pRegions[i].extent;
        vkCmdCopyImage(commandBuffer, pInfo->srcImage, pInfo->srcImageLayout,
                       pInfo->dstImage, pInfo->dstImageLayout, 1u, &r);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyBufferToImage2(VkCommandBuffer commandBuffer,
                                                   const VkCopyBufferToImageInfo2 *pInfo) {
    if (!pInfo || pInfo->regionCount == 0u || !pInfo->pRegions) return;
    for (uint32_t i = 0u; i < pInfo->regionCount; i++) {
        const VkBufferImageCopy2 *s = &pInfo->pRegions[i];
        VkBufferImageCopy r = { s->bufferOffset, s->bufferRowLength, s->bufferImageHeight,
                                s->imageSubresource, s->imageOffset, s->imageExtent };
        vkCmdCopyBufferToImage(commandBuffer, pInfo->srcBuffer, pInfo->dstImage, pInfo->dstImageLayout, 1u, &r);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyImageToBuffer2(VkCommandBuffer commandBuffer,
                                                   const VkCopyImageToBufferInfo2 *pInfo) {
    if (!pInfo || pInfo->regionCount == 0u || !pInfo->pRegions) return;
    for (uint32_t i = 0u; i < pInfo->regionCount; i++) {
        const VkBufferImageCopy2 *s = &pInfo->pRegions[i];
        VkBufferImageCopy r = { s->bufferOffset, s->bufferRowLength, s->bufferImageHeight,
                                s->imageSubresource, s->imageOffset, s->imageExtent };
        vkCmdCopyImageToBuffer(commandBuffer, pInfo->srcImage, pInfo->srcImageLayout, pInfo->dstBuffer, 1u, &r);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdBlitImage2(VkCommandBuffer commandBuffer, const VkBlitImageInfo2 *pInfo) {
    if (!pInfo || pInfo->regionCount == 0u || !pInfo->pRegions) return;
    for (uint32_t i = 0u; i < pInfo->regionCount; i++) {
        const VkImageBlit2 *s = &pInfo->pRegions[i];
        VkImageBlit r;
        r.srcSubresource = s->srcSubresource;
        r.srcOffsets[0]  = s->srcOffsets[0];
        r.srcOffsets[1]  = s->srcOffsets[1];
        r.dstSubresource = s->dstSubresource;
        r.dstOffsets[0]  = s->dstOffsets[0];
        r.dstOffsets[1]  = s->dstOffsets[1];
        vkCmdBlitImage(commandBuffer, pInfo->srcImage, pInfo->srcImageLayout,
                       pInfo->dstImage, pInfo->dstImageLayout, 1u, &r, pInfo->filter);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdResolveImage2(VkCommandBuffer commandBuffer, const VkResolveImageInfo2 *pInfo) {
    if (!pInfo || pInfo->regionCount == 0u || !pInfo->pRegions) return;
    for (uint32_t i = 0u; i < pInfo->regionCount; i++) {
        const VkImageResolve2 *s = &pInfo->pRegions[i];
        VkImageResolve r;
        r.srcSubresource = s->srcSubresource;
        r.srcOffset      = s->srcOffset;
        r.dstSubresource = s->dstSubresource;
        r.dstOffset      = s->dstOffset;
        r.extent         = s->extent;
        vkCmdResolveImage(commandBuffer, pInfo->srcImage, pInfo->srcImageLayout,
                          pInfo->dstImage, pInfo->dstImageLayout, 1u, &r);
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceBufferMemoryRequirements(VkDevice device,
                                                               const VkDeviceBufferMemoryRequirements *pInfo,
                                                               VkMemoryRequirements2 *pReqs) {
    if (!pInfo || !pInfo->pCreateInfo || !pReqs) return;
    vk_ask_mem_req_in_t in;
    bs_mem_zero(NULL, &in, sizeof(in));
    in.kind      = 0u;
    in.byte_size = (uint64_t)pInfo->pCreateInfo->size;
    in.usage     = (uint32_t)pInfo->pCreateInfo->usage;
    in.flags     = (uint32_t)pInfo->pCreateInfo->flags;
    bs_vk_fe_query_mem_req(device, &in, &pReqs->memoryRequirements);
    bs_vk_fe_fill_mem_req2_pnext(pReqs);
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceImageMemoryRequirements(VkDevice device,
                                                              const VkDeviceImageMemoryRequirements *pInfo,
                                                              VkMemoryRequirements2 *pReqs) {
    if (!pInfo || !pInfo->pCreateInfo || !pReqs) return;
    const VkImageCreateInfo *ci = pInfo->pCreateInfo;
    vk_ask_mem_req_in_t in;
    bs_mem_zero(NULL, &in, sizeof(in));
    in.kind         = 1u;
    in.format       = (uint32_t)ci->format;
    in.image_type   = (uint32_t)ci->imageType;
    in.tiling       = (uint32_t)ci->tiling;
    in.width        = ci->extent.width  ? ci->extent.width  : 1u;
    in.height       = ci->extent.height ? ci->extent.height : 1u;
    in.depth        = ci->extent.depth  ? ci->extent.depth  : 1u;
    in.mip_levels   = ci->mipLevels     ? ci->mipLevels     : 1u;
    in.array_layers = ci->arrayLayers   ? ci->arrayLayers   : 1u;
    in.sample_count = ci->samples       ? (uint32_t)ci->samples : 1u;
    in.usage        = (uint32_t)ci->usage;
    in.flags        = (uint32_t)ci->flags;
    in.plane_aspect = (uint32_t)pInfo->planeAspect;
    bs_vk_fe_query_mem_req(device, &in, &pReqs->memoryRequirements);
    bs_vk_fe_fill_mem_req2_pnext(pReqs);
    const VkExternalMemoryImageCreateInfo *emci = (const VkExternalMemoryImageCreateInfo *)
        bs_vk_fe_find_pnext_const(ci->pNext, VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO);
    if (emci && emci->handleTypes != 0u) {
        VkMemoryDedicatedRequirements *ded = (VkMemoryDedicatedRequirements *)bs_vk_fe_find_pnext_mut(
            pReqs->pNext, VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS);
        if (ded) { ded->prefersDedicatedAllocation = VK_TRUE; ded->requiresDedicatedAllocation = VK_TRUE; }
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceImageSparseMemoryRequirements(
    VkDevice device, const VkDeviceImageMemoryRequirements *pInfo, uint32_t *pCount,
    VkSparseImageMemoryRequirements2 *pReqs) {
    (void)device; (void)pInfo; (void)pReqs;
    if (pCount) *pCount = 0u;
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetEvent2(VkCommandBuffer c, VkEvent e, const VkDependencyInfo *d) {
    uint64_t stg = 0ull;
    if (d) {
        for (uint32_t i = 0u; i < d->memoryBarrierCount && d->pMemoryBarriers; i++) stg |= (uint64_t)d->pMemoryBarriers[i].srcStageMask;
        for (uint32_t i = 0u; i < d->bufferMemoryBarrierCount && d->pBufferMemoryBarriers; i++) stg |= (uint64_t)d->pBufferMemoryBarriers[i].srcStageMask;
        for (uint32_t i = 0u; i < d->imageMemoryBarrierCount && d->pImageMemoryBarriers; i++) stg |= (uint64_t)d->pImageMemoryBarriers[i].srcStageMask;
    }
    bs_vk_fe_cmd_emit_event_op(c, e, 1u, stg);
}
VKAPI_ATTR void VKAPI_CALL vkCmdResetEvent2(VkCommandBuffer c, VkEvent e, VkPipelineStageFlags2 s) {
    bs_vk_fe_cmd_emit_event_op(c, e, 0u, (uint64_t)s);
}
VKAPI_ATTR void VKAPI_CALL vkCmdWaitEvents2(VkCommandBuffer c, uint32_t n, const VkEvent *e,
                                            const VkDependencyInfo *d) {
    if (!c) return;
    uint32_t valid_ev = 0u;
    if (e) {
        for (uint32_t i = 0u; i < n; i++) {
            if (e[i] != VK_NULL_HANDLE) valid_ev++;
        }
    }
    if (n > 0u && d) {
        for (uint32_t i = 0u; i < n; i++) {
            bs_vk_fe_cmd_emit_dep_info2(c, VK_WIRE_BARRIER_WAIT_EVENT_BIT, 1u, &d[i]);
        }
    } else {
        bs_vk_fe_barrier_desc_t bd;
        bs_mem_zero(NULL, &bd, sizeof(bd));
        bd.wire_flags = VK_WIRE_BARRIER_SYNC2_BIT | VK_WIRE_BARRIER_WAIT_EVENT_BIT;
        bd.event_cnt  = valid_ev ? valid_ev : n;
        bs_vk_fe_cmd_emit_barrier(c, &bd);
    }
}

/* Real Vulkan 1.3 Dynamic Rendering (VK_KHR_dynamic_rendering) */
static void vk_fill_wire_dyn_att(vk_wire_dyn_att_t *out, const VkRenderingAttachmentInfo *ai) {
    bs_mem_zero(NULL, out, sizeof(*out));
    if (!ai || ai->imageView == VK_NULL_HANDLE) return;
    uint32_t iv_id = (uint32_t)(uintptr_t)ai->imageView;
    if (iv_id == 0u) return;
    out->tex_slot = iv_id;
    out->tex_gen  = 1u;
    out->resolve_mode = (uint32_t)ai->resolveMode;
    if (ai->resolveMode != VK_RESOLVE_MODE_NONE && ai->resolveImageView != VK_NULL_HANDLE) {
        uint32_t ivr_id = (uint32_t)(uintptr_t)ai->resolveImageView;
        if (ivr_id != 0u) {
            out->resolve_slot = ivr_id;
            out->resolve_gen  = 1u;
        }
    }
    out->load_op  = (uint32_t)ai->loadOp;
    out->store_op = (uint32_t)ai->storeOp;
    bs_mem_copy(NULL, out->clear_u, 16u, &ai->clearValue, 16u);
}

VKAPI_ATTR void VKAPI_CALL vkCmdBeginRendering(VkCommandBuffer commandBuffer, const VkRenderingInfo *pRenderingInfo) {
    if (!commandBuffer || !pRenderingInfo) return;
    uint32_t cc = (pRenderingInfo->pColorAttachments) ? pRenderingInfo->colorAttachmentCount : 0u;
    if (cc > VK_WIRE_MAX_COLOR_ATTS) cc = VK_WIRE_MAX_COLOR_ATTS;
    uint32_t has_d = (pRenderingInfo->pDepthAttachment && pRenderingInfo->pDepthAttachment->imageView != VK_NULL_HANDLE) ? 1u : 0u;
    uint32_t has_s = (pRenderingInfo->pStencilAttachment && pRenderingInfo->pStencilAttachment->imageView != VK_NULL_HANDLE) ? 1u : 0u;
    uint32_t tot_atts = cc + has_d + has_s;
    uint32_t pkt_sz = ((uint32_t)sizeof(vk_cmd_begin_rendering_host_t) +
                       tot_atts * (uint32_t)sizeof(vk_wire_dyn_att_t) + 7u) & ~7u;
    vk_cmd_begin_rendering_host_t *c =
        (vk_cmd_begin_rendering_host_t *)bs_vk_fe_cmd_alloc_pkt(commandBuffer, VK_CMD_BEGIN_RENDERING_HOST, pkt_sz);
    if (!c) return;
    c->area_x      = (pRenderingInfo->renderArea.offset.x > 0) ? (uint32_t)pRenderingInfo->renderArea.offset.x : 0u;
    c->area_y      = (pRenderingInfo->renderArea.offset.y > 0) ? (uint32_t)pRenderingInfo->renderArea.offset.y : 0u;
    c->area_w      = pRenderingInfo->renderArea.extent.width;
    c->area_h      = pRenderingInfo->renderArea.extent.height;
    c->layer_count = pRenderingInfo->layerCount;
    c->view_mask   = pRenderingInfo->viewMask;
    c->color_count = (uint8_t)cc;
    c->has_depth   = (uint8_t)has_d;
    c->has_stencil = (uint8_t)has_s;
    c->reserved    = (uint8_t)(pRenderingInfo->flags & 0xFFu);
    vk_wire_dyn_att_t *atts = (vk_wire_dyn_att_t *)(c + 1);
    uint32_t idx = 0u;
    for (uint32_t ci = 0u; ci < cc; ci++) vk_fill_wire_dyn_att(&atts[idx++], &pRenderingInfo->pColorAttachments[ci]);
    if (has_d) vk_fill_wire_dyn_att(&atts[idx++], pRenderingInfo->pDepthAttachment);
    if (has_s) vk_fill_wire_dyn_att(&atts[idx++], pRenderingInfo->pStencilAttachment);
}

VKAPI_ATTR void VKAPI_CALL vkCmdEndRendering(VkCommandBuffer commandBuffer) {
    bs_vk_fe_cmd_emit_hdr_only(commandBuffer, VK_CMD_END_PASS);
}

/* Real Vulkan 1.3 Extended Dynamic State */
VKAPI_ATTR void VKAPI_CALL vkCmdSetCullMode(VkCommandBuffer commandBuffer, VkCullModeFlags cullMode) {
    vk_cmd_set_dyn_state_t d;
    bs_mem_zero(NULL, &d, sizeof(d));
    d.mask = VK_DYN_CULL_BIT; d.cull_mode = (uint32_t)cullMode;
    bs_vk_fe_cmd_emit_dyn_state(commandBuffer, &d);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetFrontFace(VkCommandBuffer commandBuffer, VkFrontFace frontFace) {
    vk_cmd_set_dyn_state_t d;
    bs_mem_zero(NULL, &d, sizeof(d));
    d.mask = VK_DYN_FRONT_FACE_BIT; d.front_face = (uint32_t)frontFace;
    bs_vk_fe_cmd_emit_dyn_state(commandBuffer, &d);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetPrimitiveTopology(VkCommandBuffer commandBuffer,
                                                     VkPrimitiveTopology primitiveTopology) {
    vk_cmd_set_dyn_state_t d;
    bs_mem_zero(NULL, &d, sizeof(d));
    d.mask = VK_DYN_PRIM_TYPE_BIT; d.prim_type = (uint32_t)primitiveTopology;
    bs_vk_fe_cmd_emit_dyn_state(commandBuffer, &d);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetViewportWithCount(VkCommandBuffer commandBuffer, uint32_t viewportCount,
                                                     const VkViewport *pViewports) {
    vkCmdSetViewport(commandBuffer, VK_WIRE_VP_EXACT_COUNT_BIT, viewportCount, pViewports);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetScissorWithCount(VkCommandBuffer commandBuffer, uint32_t scissorCount,
                                                    const VkRect2D *pScissors) {
    vkCmdSetScissor(commandBuffer, VK_WIRE_VP_EXACT_COUNT_BIT, scissorCount, pScissors);
}

VKAPI_ATTR void VKAPI_CALL vkCmdBindVertexBuffers2(VkCommandBuffer commandBuffer, uint32_t firstBinding,
                                                   uint32_t bindingCount, const VkBuffer *pBuffers,
                                                   const VkDeviceSize *pOffsets, const VkDeviceSize *pSizes,
                                                   const VkDeviceSize *pStrides) {
    bs_vk_fe_bind_vbs_desc_t vd = { firstBinding, bindingCount, pBuffers, pOffsets, pSizes };
    bs_vk_fe_cmd_bind_vbs(commandBuffer, &vd);
    if (pStrides && bindingCount > 0u) {
        vk_cmd_set_dyn_state_t d;
        bs_mem_zero(NULL, &d, sizeof(d));
        d.mask = VK_DYN_VB_STRIDE_BIT;
        for (uint32_t i = 0u; i < bindingCount; i++) {
            uint32_t bi = firstBinding + i;
            if (bi < 16u) {
                d.vb_stride_mask |= (1u << bi);
                d.vb_strides[bi]  = (uint32_t)pStrides[i];
            }
        }
        if (d.vb_stride_mask != 0u) bs_vk_fe_cmd_emit_dyn_state(commandBuffer, &d);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthTestEnable(VkCommandBuffer commandBuffer, VkBool32 depthTestEnable) {
    vk_cmd_set_dyn_state_t d;
    bs_mem_zero(NULL, &d, sizeof(d));
    d.mask = VK_DYN_DEPTH_TEST_BIT; d.depth_test = depthTestEnable ? 1u : 0u;
    bs_vk_fe_cmd_emit_dyn_state(commandBuffer, &d);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthWriteEnable(VkCommandBuffer commandBuffer, VkBool32 depthWriteEnable) {
    vk_cmd_set_dyn_state_t d;
    bs_mem_zero(NULL, &d, sizeof(d));
    d.mask = VK_DYN_DEPTH_WRITE_BIT; d.depth_write = depthWriteEnable ? 1u : 0u;
    bs_vk_fe_cmd_emit_dyn_state(commandBuffer, &d);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthCompareOp(VkCommandBuffer commandBuffer, VkCompareOp depthCompareOp) {
    vk_cmd_set_dyn_state_t d;
    bs_mem_zero(NULL, &d, sizeof(d));
    d.mask = VK_DYN_DEPTH_OP_BIT; d.depth_op = (uint32_t)depthCompareOp & 7u;
    bs_vk_fe_cmd_emit_dyn_state(commandBuffer, &d);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthBoundsTestEnable(VkCommandBuffer c, VkBool32 e) {
    vk_cmd_set_dyn_state_t d;
    bs_mem_zero(NULL, &d, sizeof(d));
    d.mask = VK_DYN_DEPTH_BOUNDS_EN_BIT; d.depth_bounds_enable = e ? 1u : 0u;
    bs_vk_fe_cmd_emit_dyn_state(c, &d);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilTestEnable(VkCommandBuffer commandBuffer, VkBool32 stencilTestEnable) {
    vk_cmd_set_dyn_state_t d;
    bs_mem_zero(NULL, &d, sizeof(d));
    d.mask = VK_DYN_STENCIL_ENABLE_BIT; d.stencil_enable = stencilTestEnable ? 1u : 0u;
    bs_vk_fe_cmd_emit_dyn_state(commandBuffer, &d);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilOp(VkCommandBuffer commandBuffer, VkStencilFaceFlags faceMask,
                                             VkStencilOp failOp, VkStencilOp passOp,
                                             VkStencilOp depthFailOp, VkCompareOp compareOp) {
    vk_cmd_set_dyn_state_t d;
    bs_mem_zero(NULL, &d, sizeof(d));
    d.mask            = VK_DYN_STENCIL_OP_BIT;
    d.stencil_op_pack = ((uint32_t)faceMask & 3u) |
                        (((uint32_t)failOp & 7u) << 2) |
                        (((uint32_t)passOp & 7u) << 5) |
                        (((uint32_t)depthFailOp & 7u) << 8) |
                        (((uint32_t)compareOp & 7u) << 11);
    bs_vk_fe_cmd_emit_dyn_state(commandBuffer, &d);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetRasterizerDiscardEnable(VkCommandBuffer c, VkBool32 e) {
    vk_cmd_set_dyn_state_t d;
    bs_mem_zero(NULL, &d, sizeof(d));
    d.mask = VK_DYN_RASTER_DISCARD_BIT; d.raster_discard = e ? 1u : 0u;
    bs_vk_fe_cmd_emit_dyn_state(c, &d);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthBiasEnable(VkCommandBuffer commandBuffer, VkBool32 depthBiasEnable) {
    vk_cmd_set_raster_state_t r;
    bs_mem_zero(NULL, &r, sizeof(r));
    r.mask = (1u << 4); r.depth_bias_enable = depthBiasEnable ? 1u : 0u;
    bs_vk_fe_cmd_emit_raster_state(commandBuffer, &r);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetPrimitiveRestartEnable(VkCommandBuffer c, VkBool32 e) {
    vk_cmd_set_dyn_state_t d;
    bs_mem_zero(NULL, &d, sizeof(d));
    d.mask = VK_DYN_PRIM_RESTART_BIT; d.prim_restart_enable = e ? 1u : 0u;
    bs_vk_fe_cmd_emit_dyn_state(c, &d);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetLogicOpEXT(VkCommandBuffer commandBuffer, VkLogicOp logicOp) {
    bs_vk_fe_nibbler_emit_dev(bs_vk_fe_cmdbuf_dev(commandBuffer), VK_FE_NIB_STUB_CALLED,
                              VK_FE_OP_CMD_SET_LOGIC_OP, (uint32_t)logicOp, 0u, (uint32_t)logicOp);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetPatchControlPointsEXT(VkCommandBuffer commandBuffer, uint32_t patchControlPoints) {
    bs_vk_fe_nibbler_emit_dev(bs_vk_fe_cmdbuf_dev(commandBuffer), VK_FE_NIB_STUB_CALLED,
                              VK_FE_OP_CMD_SET_PATCH_CP, patchControlPoints, 0u, patchControlPoints);
}

/* ============================================================================
 * Vulkan 1.4 Core Functions (full 19/19 parity: Push Descriptors, Maintenance5/6,
 * MapMemory2, HostImageCopy, Dynamic Rendering Local Read)
 * ============================================================================ */
VKAPI_ATTR VkResult VKAPI_CALL vkMapMemory2(VkDevice device, const VkMemoryMapInfo *pMemoryMapInfo, void **ppData) {
    if (!pMemoryMapInfo) return VK_ERROR_MEMORY_MAP_FAILED;
    return vkMapMemory(device, pMemoryMapInfo->memory, pMemoryMapInfo->offset,
                       pMemoryMapInfo->size, pMemoryMapInfo->flags, ppData);
}

VKAPI_ATTR VkResult VKAPI_CALL vkUnmapMemory2(VkDevice device, const VkMemoryUnmapInfo *pMemoryUnmapInfo) {
    if (!pMemoryUnmapInfo) return VK_SUCCESS;
    vkUnmapMemory(device, pMemoryUnmapInfo->memory);
    return VK_SUCCESS;
}

static void vk_fill_subres_layout_pnext(VkSubresourceLayout2 *pLayout) {
    if (!pLayout) return;
    VkSubresourceHostMemcpySize *hmc =
        (VkSubresourceHostMemcpySize *)bs_vk_fe_find_pnext_mut(
            pLayout->pNext, VK_STRUCTURE_TYPE_SUBRESOURCE_HOST_MEMCPY_SIZE);
    if (hmc) hmc->size = pLayout->subresourceLayout.size;
}

VKAPI_ATTR void VKAPI_CALL vkGetImageSubresourceLayout2(VkDevice device, VkImage image,
                                                        const VkImageSubresource2 *pSubresource,
                                                        VkSubresourceLayout2 *pLayout) {
    if (!pSubresource || !pLayout) return;
    vkGetImageSubresourceLayout(device, image, &pSubresource->imageSubresource, &pLayout->subresourceLayout);
    vk_fill_subres_layout_pnext(pLayout);
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceImageSubresourceLayout(VkDevice device,
                                                             const VkDeviceImageSubresourceInfo *pInfo,
                                                             VkSubresourceLayout2 *pLayout) {
    if (!pInfo || !pInfo->pCreateInfo || !pLayout) return;
    const VkImageCreateInfo *ci = pInfo->pCreateInfo;
    vk_ask_subres_layout_in_t in;
    bs_mem_zero(NULL, &in, sizeof(in));
    in.format       = (uint32_t)ci->format;
    in.image_type   = (uint32_t)ci->imageType;
    in.width        = ci->extent.width  ? ci->extent.width  : 1u;
    in.height       = ci->extent.height ? ci->extent.height : 1u;
    in.depth        = ci->extent.depth  ? ci->extent.depth  : 1u;
    in.mip_levels   = ci->mipLevels     ? ci->mipLevels     : 1u;
    in.array_layers = ci->arrayLayers   ? ci->arrayLayers   : 1u;
    in.img_flags    = (uint32_t)ci->flags;
    if (pInfo->pSubresource) {
        in.aspect_mask = (uint32_t)pInfo->pSubresource->imageSubresource.aspectMask;
        in.mip_level   = pInfo->pSubresource->imageSubresource.mipLevel;
        in.array_layer = pInfo->pSubresource->imageSubresource.arrayLayer;
    }
    bs_vk_fe_query_subres_layout(device, &in, &pLayout->subresourceLayout);
    vk_fill_subres_layout_pnext(pLayout);
}

typedef struct vk_hic_scatter {
    uint64_t tight_row;
    uint64_t tight_slice;
    uint64_t host_row;
    uint64_t host_slice;
    uint32_t rows_per_slice;
    uint32_t slice_count;
} vk_hic_scatter_t;

typedef struct vk_hic_region_geom {
    uint32_t                 mem_row_len;
    uint32_t                 mem_img_h;
    VkImageSubresourceLayers subres;
    VkOffset3D               off;
    VkExtent3D               ext;
} vk_hic_region_geom_t;

static void vk_hic_copy_rows(void *dst, const void *src, const vk_hic_scatter_t *sc,
                             uint32_t byte_size, int to_host) {
    if (!sc) {
        bs_mem_copy(NULL, dst, byte_size, src, byte_size);
        return;
    }
    uint64_t s_row   = to_host ? sc->tight_row   : sc->host_row;
    uint64_t s_slice = to_host ? sc->tight_slice : sc->host_slice;
    uint64_t d_row   = to_host ? sc->host_row    : sc->tight_row;
    uint64_t d_slice = to_host ? sc->host_slice  : sc->tight_slice;
    const uint8_t *sbase = (const uint8_t *)src;
    uint8_t       *dbase = (uint8_t *)dst;
    for (uint32_t s = 0u; s < sc->slice_count; s++) {
        const uint8_t *sp = sbase + (size_t)s * (size_t)s_slice;
        uint8_t       *dp = dbase + (size_t)s * (size_t)d_slice;
        for (uint32_t row = 0u; row < sc->rows_per_slice; row++) {
            bs_mem_copy(NULL, dp + (size_t)row * (size_t)d_row, (size_t)sc->tight_row,
                        sp + (size_t)row * (size_t)s_row, (size_t)sc->tight_row);
        }
    }
}

static int vk_hic_prepare_layout(VkDevice device, uint32_t img_id, const vk_hic_region_geom_t *g,
                                 int is_memcpy, VkSubresourceLayout *out_tight,
                                 VkSubresourceLayout *out_host, vk_hic_scatter_t *out_sc) {
    vk_ask_subres_layout_in_t lin;
    bs_mem_zero(NULL, &lin, sizeof(lin));
    lin.aspect_mask = (uint32_t)g->subres.aspectMask;
    lin.mip_level   = g->subres.mipLevel;
    lin.array_layer = g->subres.baseArrayLayer;
    lin.reg_w       = g->ext.width;
    lin.reg_h       = g->ext.height;
    lin.reg_d       = g->ext.depth ? g->ext.depth : 1u;
    lin.layer_count = g->subres.layerCount;
    bs_mem_zero(NULL, out_tight, sizeof(*out_tight));
    bs_vk_fe_query_subres_layout_id(device, img_id, &lin, out_tight);
    *out_host = *out_tight;
    bs_mem_zero(NULL, out_sc, sizeof(*out_sc));
    if (out_tight->size == 0ull || is_memcpy) return 0;
    if ((g->mem_row_len <= g->ext.width) && (g->mem_img_h <= g->ext.height)) return 0;
    lin.mem_row_len = g->mem_row_len;
    lin.mem_img_h   = g->mem_img_h;
    bs_vk_fe_query_subres_layout_id(device, img_id, &lin, out_host);
    if (out_tight->rowPitch == 0ull || out_tight->depthPitch == 0ull) return 0;
    out_sc->tight_row      = out_tight->rowPitch;
    out_sc->tight_slice    = out_tight->depthPitch;
    out_sc->host_row       = out_host->rowPitch;
    out_sc->host_slice     = out_host->depthPitch;
    out_sc->rows_per_slice = (uint32_t)(out_tight->depthPitch / out_tight->rowPitch);
    out_sc->slice_count    = (uint32_t)(out_tight->size / out_tight->depthPitch);
    return 1;
}

static VkResult vk_hic_write_chunk(VkDevice device, bs_vk_client_t *cli, uint32_t dst_id,
                                   const vk_hic_region_geom_t *g, const void *src_host,
                                   const vk_hic_scatter_t *sc, uint32_t byte_size) {
    bs_vk_bulk_ref_t ref;
    uint64_t pin = 0ull;
    void *stg = bs_vk_fe_alloc_staging_pinned_retry(device, byte_size, 16u, 2ull, &ref, &pin);
    if (!stg) return VK_ERROR_OUT_OF_HOST_MEMORY;
    vk_hic_copy_rows(stg, src_host, sc, byte_size, 0);
    vk_upload_img_pkt_t up;
    bs_mem_zero(NULL, &up, sizeof(up));
    up.slot        = dst_id;
    up.gen         = 1u;
    up.dst_x       = g->off.x;
    up.dst_y       = g->off.y;
    up.dst_z       = g->off.z;
    up.width       = g->ext.width;
    up.height      = g->ext.height;
    up.depth       = g->ext.depth ? g->ext.depth : 1u;
    up.mip_level   = g->subres.mipLevel;
    up.base_layer  = g->subres.baseArrayLayer;
    up.layer_count = g->subres.layerCount;
    up.aspect_mask = (uint32_t)g->subres.aspectMask;
    up.data_ref    = ref;
    int rc = bs_vk_client_send_pkt(cli, VK_KIND_UPLOAD_IMAGE, &up, (uint32_t)sizeof(up));
    bs_vk_client_unpin_staging_at(cli, pin, bs_vk_fe_dev_live_retire_epoch(device, 2ull));
    return (rc == BS_VK_CLI_OK) ? VK_SUCCESS : VK_ERROR_DEVICE_LOST;
}

typedef struct vk_hic_strip_plan {
    uint32_t     slices;
    uint32_t     use_layers;
    VkDeviceSize tight_pitch;
    VkDeviceSize host_pitch;
    uint32_t     total_rows;
    uint32_t     strip_rows;
    uint32_t     blk_h;
} vk_hic_strip_plan_t;

static int vk_hic_calc_strips(uint32_t layer_count, uint32_t ext_h, uint32_t ext_d,
                              const VkSubresourceLayout *tight_lay, const VkSubresourceLayout *host_lay,
                              VkDeviceSize max_chunk, vk_hic_strip_plan_t *out) {
    uint32_t lc = (layer_count > 1u && tight_lay->arrayPitch > 0ull)
        ? (uint32_t)(tight_lay->size / tight_lay->arrayPitch) : 1u;
    uint32_t slices = (lc > 1u) ? lc : ext_d;
    VkDeviceSize tp = (lc > 1u) ? tight_lay->arrayPitch : tight_lay->depthPitch;
    VkDeviceSize hp = (lc > 1u) ? host_lay->arrayPitch  : host_lay->depthPitch;
    if (slices == 0u || tp == 0ull || tight_lay->rowPitch == 0ull) return 0;
    uint32_t total_rows = (uint32_t)(tp / tight_lay->rowPitch);
    uint32_t strip_rows = (uint32_t)(max_chunk / tight_lay->rowPitch);
    if (total_rows == 0u || strip_rows == 0u) return 0;
    uint32_t bh = 1u;
    if (ext_h > total_rows) {
        uint32_t est = (ext_h + total_rows / 2u) / total_rows;
        if (est >= 1u && (ext_h + est - 1u) / est == total_rows) {
            bh = est;
        } else {
            static constexpr uint8_t kBhs[6] = { 4u, 5u, 6u, 8u, 10u, 12u };
            for (uint32_t i = 0u; i < 6u; i++) {
                if ((ext_h + kBhs[i] - 1u) / kBhs[i] == total_rows) { bh = kBhs[i]; break; }
            }
        }
    }
    out->slices      = slices;
    out->use_layers  = (lc > 1u) ? 1u : 0u;
    out->tight_pitch = tp;
    out->host_pitch  = hp;
    out->total_rows  = total_rows;
    out->strip_rows  = strip_rows;
    out->blk_h       = bh;
    return 1;
}

static VkResult vk_hic_write_region(VkDevice device, bs_vk_client_t *cli, uint32_t dst_id,
                                    const VkMemoryToImageCopy *r, int is_memcpy) {
    const VkDeviceSize kMaxChunk = 8ull * 1024ull * 1024ull;
    vk_hic_region_geom_t g = {
        r->memoryRowLength, r->memoryImageHeight, r->imageSubresource, r->imageOffset, r->imageExtent
    };
    VkSubresourceLayout tight_lay, host_lay;
    vk_hic_scatter_t sc;
    const vk_hic_scatter_t *scp = vk_hic_prepare_layout(device, dst_id, &g, is_memcpy,
                                                        &tight_lay, &host_lay, &sc) ? &sc : NULL;
    if (tight_lay.size == 0ull) return VK_SUCCESS;
    uint32_t ext_d = g.ext.depth ? g.ext.depth : 1u;
    if (tight_lay.size <= kMaxChunk) {
        VkResult vr = vk_hic_write_chunk(device, cli, dst_id, &g, r->pHostPointer, scp, (uint32_t)tight_lay.size);
        if (vr == VK_SUCCESS) return vr;
    }
    vk_hic_strip_plan_t sp;
    if (!vk_hic_calc_strips(g.subres.layerCount, g.ext.height, ext_d, &tight_lay, &host_lay, kMaxChunk, &sp)) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    const uint8_t *src = (const uint8_t *)r->pHostPointer;
    for (uint32_t s = 0u; s < sp.slices; s++) {
        for (uint32_t row = 0u; row < sp.total_rows; ) {
            uint32_t cur_rows = (sp.total_rows - row < sp.strip_rows) ? (sp.total_rows - row) : sp.strip_rows;
            uint32_t y_px     = row * sp.blk_h;
            uint32_t rem_h    = (g.ext.height > y_px) ? (g.ext.height - y_px) : 0u;
            uint32_t cur_h    = cur_rows * sp.blk_h;
            if (cur_h > rem_h) cur_h = rem_h;
            uint32_t cbytes   = (uint32_t)((uint64_t)cur_rows * (uint64_t)tight_lay.rowPitch);
            vk_hic_region_geom_t sub = g;
            if (sp.use_layers) { sub.subres.baseArrayLayer = g.subres.baseArrayLayer + s; sub.subres.layerCount = 1u; }
            else               { sub.off.z = g.off.z + (int32_t)s; sub.ext.depth = 1u; }
            sub.off.y      = g.off.y + (int32_t)y_px;
            sub.ext.height = cur_h;
            vk_hic_scatter_t sub_sc = sc;
            sub_sc.slice_count    = 1u;
            sub_sc.rows_per_slice = cur_rows;
            sub_sc.tight_slice    = cbytes;
            size_t hoff = (size_t)s * (size_t)sp.host_pitch + (size_t)row * (size_t)host_lay.rowPitch;
            VkResult vr = vk_hic_write_chunk(device, cli, dst_id, &sub, src + hoff, scp ? &sub_sc : NULL, cbytes);
            if (vr != VK_SUCCESS) return vr;
            row += cur_rows;
        }
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCopyMemoryToImage(VkDevice device, const VkCopyMemoryToImageInfo *pInfo) {
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (!cli || !pInfo || !pInfo->pRegions) return VK_SUCCESS;
    uint32_t dst_id = (uint32_t)(uintptr_t)pInfo->dstImage;
    if (dst_id == 0u) return VK_SUCCESS;
    int is_memcpy = ((pInfo->flags & VK_HOST_IMAGE_COPY_MEMCPY_BIT) != 0u) ? 1 : 0;
    for (uint32_t i = 0u; i < pInfo->regionCount; i++) {
        const VkMemoryToImageCopy *r = &pInfo->pRegions[i];
        if (!r->pHostPointer) continue;
        VkResult vr = vk_hic_write_region(device, cli, dst_id, r, is_memcpy);
        if (vr != VK_SUCCESS) return vr;
    }
    return VK_SUCCESS;
}

static VkResult vk_hic_read_chunk(VkDevice device, const vk_ask_host_img_read_in_t *in,
                                  void *dst_host, const vk_hic_scatter_t *sc) {
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    uint32_t hdr_sz = (uint32_t)((sizeof(*in) + 15u) & ~15u);
    bs_vk_bulk_ref_t ref;
    uint64_t pin = 0ull;
    uint8_t *uma = (uint8_t *)bs_vk_fe_alloc_staging_pinned_retry(device, hdr_sz + in->byte_size, 16u, 0ull, &ref, &pin);
    if (!uma) return VK_ERROR_OUT_OF_HOST_MEMORY;
    bs_mem_copy(NULL, uma, sizeof(*in), in, sizeof(*in));
    int ok = bs_vk_fe_ask_cache_ok(device, VK_ASK_HOST_IMG_READ, 0u, hdr_sz, 0ull, &ref, NULL);
    if (ok) vk_hic_copy_rows(dst_host, uma + hdr_sz, sc, in->byte_size, 1);
    bs_vk_client_unpin_staging(cli, pin);
    return ok ? VK_SUCCESS : VK_ERROR_DEVICE_LOST;
}

static VkResult vk_hic_read_region(VkDevice device, uint32_t src_id, const VkImageToMemoryCopy *r, int is_memcpy) {
    const VkDeviceSize kMaxChunk = 8ull * 1024ull * 1024ull;
    vk_hic_region_geom_t g = {
        r->memoryRowLength, r->memoryImageHeight, r->imageSubresource, r->imageOffset, r->imageExtent
    };
    VkSubresourceLayout tight_lay, dst_lay;
    vk_hic_scatter_t sc;
    const vk_hic_scatter_t *scp = vk_hic_prepare_layout(device, src_id, &g, is_memcpy,
                                                        &tight_lay, &dst_lay, &sc) ? &sc : NULL;
    if (tight_lay.size == 0ull) return VK_SUCCESS;

    vk_ask_host_img_read_in_t in;
    bs_mem_zero(NULL, &in, sizeof(in));
    in.src_slot    = src_id;
    in.src_gen     = 1u;
    in.aspect_mask = (uint32_t)r->imageSubresource.aspectMask;
    in.mip_level   = r->imageSubresource.mipLevel;
    in.base_layer  = r->imageSubresource.baseArrayLayer;
    in.layer_count = r->imageSubresource.layerCount;
    in.off_x       = r->imageOffset.x;
    in.off_y       = r->imageOffset.y;
    in.off_z       = r->imageOffset.z;
    in.ext_w       = r->imageExtent.width;
    in.ext_h       = r->imageExtent.height;
    in.ext_d       = r->imageExtent.depth ? r->imageExtent.depth : 1u;
    if (tight_lay.size <= kMaxChunk) {
        in.byte_size = (uint32_t)tight_lay.size;
        VkResult vr = vk_hic_read_chunk(device, &in, r->pHostPointer, scp);
        if (vr == VK_SUCCESS) return vr;
    }
    vk_hic_strip_plan_t sp;
    if (!vk_hic_calc_strips(in.layer_count, in.ext_h, in.ext_d, &tight_lay, &dst_lay, kMaxChunk, &sp)) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    uint8_t *dst = (uint8_t *)r->pHostPointer;
    for (uint32_t s = 0u; s < sp.slices; s++) {
        for (uint32_t row = 0u; row < sp.total_rows; ) {
            uint32_t cur_rows = (sp.total_rows - row < sp.strip_rows) ? (sp.total_rows - row) : sp.strip_rows;
            uint32_t y_px     = row * sp.blk_h;
            uint32_t rem_h    = (in.ext_h > y_px) ? (in.ext_h - y_px) : 0u;
            uint32_t cur_h    = cur_rows * sp.blk_h;
            if (cur_h > rem_h) cur_h = rem_h;
            uint32_t cbytes   = (uint32_t)((uint64_t)cur_rows * (uint64_t)tight_lay.rowPitch);
            vk_ask_host_img_read_in_t sub = in;
            sub.byte_size = cbytes;
            if (sp.use_layers) { sub.base_layer = in.base_layer + s; sub.layer_count = 1u; }
            else               { sub.off_z = in.off_z + (int32_t)s;  sub.ext_d = 1u; }
            sub.off_y = in.off_y + (int32_t)y_px;
            sub.ext_h = cur_h;
            vk_hic_scatter_t sub_sc = sc;
            sub_sc.slice_count    = 1u;
            sub_sc.rows_per_slice = cur_rows;
            sub_sc.tight_slice    = cbytes;
            size_t hoff = (size_t)s * (size_t)sp.host_pitch + (size_t)row * (size_t)dst_lay.rowPitch;
            VkResult vr = vk_hic_read_chunk(device, &sub, dst + hoff, scp ? &sub_sc : NULL);
            if (vr != VK_SUCCESS) return vr;
            row += cur_rows;
        }
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCopyImageToMemory(VkDevice device, const VkCopyImageToMemoryInfo *pInfo) {
    if (!bs_vk_fe_dev_cli(device) || !pInfo || !pInfo->pRegions || pInfo->regionCount == 0u) return VK_SUCCESS;
    uint32_t src_id = (uint32_t)(uintptr_t)pInfo->srcImage;
    if (src_id == 0u) return VK_SUCCESS;
    int is_memcpy = ((pInfo->flags & VK_HOST_IMAGE_COPY_MEMCPY_BIT) != 0u) ? 1 : 0;
    for (uint32_t i = 0u; i < pInfo->regionCount; i++) {
        const VkImageToMemoryCopy *r = &pInfo->pRegions[i];
        if (!r->pHostPointer) continue;
        VkResult vr = vk_hic_read_region(device, src_id, r, is_memcpy);
        if (vr != VK_SUCCESS) return vr;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCopyImageToImage(VkDevice device, const VkCopyImageToImageInfo *pInfo) {
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (!cli || !pInfo || !pInfo->pRegions || pInfo->regionCount == 0u) return VK_SUCCESS;
    uint32_t si = (uint32_t)(uintptr_t)pInfo->srcImage;
    uint32_t di = (uint32_t)(uintptr_t)pInfo->dstImage;
    if (si == 0u || di == 0u) return VK_SUCCESS;
    for (uint32_t i = 0u; i < pInfo->regionCount; i++) {
        const VkImageCopy2 *r = &pInfo->pRegions[i];
        vk_cmd_copy_img_t c;
        bs_vk_fe_pack_img_copy_region(&c, VK_CMD_COPY_IMG, si, di,
                                      &r->srcSubresource, &r->srcOffset,
                                      &r->dstSubresource, &r->dstOffset, &r->extent);
        if (bs_vk_client_send_pkt(cli, VK_KIND_HOST_IMG_COPY, &c, (uint32_t)sizeof(c)) != BS_VK_CLI_OK) {
            return VK_ERROR_DEVICE_LOST;
        }
    }
    bs_vk_fe_sync_drain(device);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkTransitionImageLayout(VkDevice device, uint32_t transitionCount,
                                                       const VkHostImageLayoutTransitionInfo *pTransitions) {
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (!cli || !pTransitions) return VK_SUCCESS;
    for (uint32_t i = 0u; i < transitionCount; i++) {
        uint32_t im_id = (uint32_t)(uintptr_t)pTransitions[i].image;
        vk_host_img_transition_pkt_t pkt;
        bs_mem_zero(NULL, &pkt, sizeof(pkt));
        if (im_id) { pkt.tex_slot = im_id; pkt.tex_gen = 1u; }
        pkt.old_layout  = (uint32_t)pTransitions[i].oldLayout;
        pkt.new_layout  = (uint32_t)pTransitions[i].newLayout;
        pkt.aspect_mask = (uint32_t)pTransitions[i].subresourceRange.aspectMask;
        pkt.base_mip    = pTransitions[i].subresourceRange.baseMipLevel;
        pkt.mip_count   = pTransitions[i].subresourceRange.levelCount;
        pkt.base_layer  = pTransitions[i].subresourceRange.baseArrayLayer;
        pkt.layer_count = pTransitions[i].subresourceRange.layerCount;
        if (bs_vk_client_send_pkt(cli, VK_KIND_HOST_IMG_TRANSITION, &pkt, (uint32_t)sizeof(pkt)) != BS_VK_CLI_OK) {
            return VK_ERROR_DEVICE_LOST;
        }
    }
    return VK_SUCCESS;
}

/* Real Vulkan 1.4 Push Descriptors (VK_KHR_push_descriptor) */
static void vk_push_desc_emit_batch(VkCommandBuffer cb, uint32_t bp_or_stage,
                                    VkPipelineLayout layout, uint32_t set,
                                    const VkWriteDescriptorSet *writes, uint32_t wc,
                                    uint32_t elem_off, uint32_t total_writes, uint32_t total_iub) {
    uint32_t pkt_sz = ((uint32_t)sizeof(vk_cmd_push_desc_host_t) +
                       total_writes * (uint32_t)sizeof(vk_ds_write_ent_t) +
                       total_iub + 7u) & ~7u;
    vk_cmd_push_desc_host_t *pc =
        (vk_cmd_push_desc_host_t *)bs_vk_fe_cmd_alloc_pkt(cb, VK_CMD_PUSH_DESC_HOST, pkt_sz);
    if (!pc) return;
    pc->pl_id       = bs_vk_fe_cmd_retain_pipe_layout(cb, layout);
    pc->set_idx     = (uint16_t)set;
    pc->write_count = (uint16_t)total_writes;
    pc->iub_bytes   = total_iub;
    pc->bind_point  = bp_or_stage;
    vk_ds_write_ent_t *ents = (vk_ds_write_ent_t *)(pc + 1);
    uint8_t *iub_dst        = (uint8_t *)(ents + total_writes);
    uint32_t wi = 0u, iub_cur = 0u;
    for (uint32_t i = 0u; i < wc; i++) {
        const VkWriteDescriptorSet *w = &writes[i];
        if (w->descriptorType == VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK) {
            const VkWriteDescriptorSetInlineUniformBlock *wiub =
                (const VkWriteDescriptorSetInlineUniformBlock *)bs_vk_fe_find_pnext_const(
                    w->pNext, VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_INLINE_UNIFORM_BLOCK);
            if (wiub && wiub->pData && wiub->dataSize > 0u && wi < total_writes) {
                uint32_t sz = wiub->dataSize;
                vk_ds_write_ent_t *e = &ents[wi++];
                bs_mem_zero(NULL, e, sizeof(*e));
                e->binding    = w->dstBinding;
                e->array_elem = w->dstArrayElement;
                e->desc_type  = (uint32_t)w->descriptorType;
                e->slot       = sz;
                e->gen        = iub_cur;
                bs_mem_copy(NULL, iub_dst + iub_cur, sz, wiub->pData, sz);
                iub_cur += (sz + 7u) & ~7u;
            }
            continue;
        }
        uint32_t j0 = (wc == 1u) ? elem_off : 0u;
        for (uint32_t j = j0; j < w->descriptorCount && wi < total_writes; j++) {
            bs_vk_fe_ds_pack_write_entry(&ents[wi++], w, 0u, j);
        }
    }
}

static void vk_cmd_push_desc_raw(VkCommandBuffer cb, uint32_t bp_or_stage,
                                 VkPipelineLayout layout, uint32_t set,
                                 uint32_t descriptorWriteCount,
                                 const VkWriteDescriptorSet *pDescriptorWrites) {
    if (!cb || !pDescriptorWrites || descriptorWriteCount == 0u) return;
    const uint64_t kMaxPkt = 65500ull;
    const uint32_t kMaxElems = (uint32_t)((kMaxPkt - sizeof(vk_cmd_push_desc_host_t)) / sizeof(vk_ds_write_ent_t));
    uint32_t start = 0u, bw = 0u, biub = 0u;
    for (uint32_t i = 0u; i < descriptorWriteCount; i++) {
        const VkWriteDescriptorSet *w = &pDescriptorWrites[i];
        uint32_t aw = 0u, aiub = 0u;
        if (w->descriptorType == VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK) {
            const VkWriteDescriptorSetInlineUniformBlock *wiub =
                (const VkWriteDescriptorSetInlineUniformBlock *)bs_vk_fe_find_pnext_const(
                    w->pNext, VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_INLINE_UNIFORM_BLOCK);
            if (!wiub || !wiub->pData || wiub->dataSize == 0u || wiub->dataSize > 65000u) continue;
            aw = 1u; aiub = (wiub->dataSize + 7u) & ~7u;
        } else {
            aw = w->descriptorCount;
            if (aw == 0u) continue;
        }
        if (aw > kMaxElems) {
            if (bw > 0u) { vk_push_desc_emit_batch(cb, bp_or_stage, layout, set, &pDescriptorWrites[start], i - start, 0u, bw, biub); bw = 0u; biub = 0u; }
            for (uint32_t eo = 0u; eo < aw; eo += kMaxElems) {
                uint32_t ec = (aw - eo < kMaxElems) ? (aw - eo) : kMaxElems;
                vk_push_desc_emit_batch(cb, bp_or_stage, layout, set, w, 1u, eo, ec, 0u);
            }
            start = i + 1u;
            continue;
        }
        uint64_t need = (uint64_t)sizeof(vk_cmd_push_desc_host_t) +
                        ((uint64_t)bw + (uint64_t)aw) * sizeof(vk_ds_write_ent_t) + (uint64_t)biub + (uint64_t)aiub;
        if (need + 7ull > kMaxPkt && bw > 0u) {
            vk_push_desc_emit_batch(cb, bp_or_stage, layout, set, &pDescriptorWrites[start], i - start, 0u, bw, biub);
            start = i; bw = 0u; biub = 0u;
        }
        bw += aw; biub += aiub;
    }
    if (bw > 0u) vk_push_desc_emit_batch(cb, bp_or_stage, layout, set, &pDescriptorWrites[start], descriptorWriteCount - start, 0u, bw, biub);
}

VKAPI_ATTR void VKAPI_CALL vkCmdPushDescriptorSet(VkCommandBuffer commandBuffer, VkPipelineBindPoint pipelineBindPoint,
                                                  VkPipelineLayout layout, uint32_t set,
                                                  uint32_t descriptorWriteCount,
                                                  const VkWriteDescriptorSet *pDescriptorWrites) {
    uint32_t wbp = (pipelineBindPoint == VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR) ? VK_WIRE_BP_RT
                 : ((pipelineBindPoint == VK_PIPELINE_BIND_POINT_COMPUTE) ? VK_WIRE_BP_COMP : VK_WIRE_BP_GFX);
    vk_cmd_push_desc_raw(commandBuffer, wbp,
                         layout, set, descriptorWriteCount, pDescriptorWrites);
}

typedef struct vk_desc_tpl_push_ctx {
    VkCommandBuffer     cb;
    VkPipelineBindPoint bind_point;
    VkPipelineLayout    layout;
    uint32_t            set;
} vk_desc_tpl_push_ctx_t;

static void vk_desc_tpl_emit_push(void *ctx, const VkWriteDescriptorSet *w) {
    const vk_desc_tpl_push_ctx_t *p = (const vk_desc_tpl_push_ctx_t *)ctx;
    vkCmdPushDescriptorSet(p->cb, p->bind_point, p->layout, p->set, 1u, w);
}

VKAPI_ATTR void VKAPI_CALL vkCmdPushDescriptorSetWithTemplate(VkCommandBuffer commandBuffer,
                                                              VkDescriptorUpdateTemplate descriptorUpdateTemplate,
                                                              VkPipelineLayout layout, uint32_t set,
                                                              const void *pData) {
    vk_desc_template_obj_t *t = (vk_desc_template_obj_t *)(uintptr_t)descriptorUpdateTemplate;
    if (!t || !pData) return;
    vk_desc_tpl_push_ctx_t pctx = { commandBuffer, t->bind_point, layout, set };
    vk_desc_tpl_apply(t, VK_NULL_HANDLE, pData, vk_desc_tpl_emit_push, &pctx);
}

VKAPI_ATTR void VKAPI_CALL vkCmdBindDescriptorSets2(VkCommandBuffer commandBuffer,
                                                    const VkBindDescriptorSetsInfo *pInfo) {
    if (!pInfo) return;
    bs_vk_fe_bind_ds_desc_t dsd = {
        pInfo->stageFlags, pInfo->layout, pInfo->firstSet, pInfo->descriptorSetCount,
        pInfo->pDescriptorSets, pInfo->dynamicOffsetCount, pInfo->pDynamicOffsets
    };
    bs_vk_fe_cmd_bind_ds_stages(commandBuffer, &dsd);
}

VKAPI_ATTR void VKAPI_CALL vkCmdPushConstants2(VkCommandBuffer commandBuffer, const VkPushConstantsInfo *pInfo) {
    if (!pInfo) return;
    vkCmdPushConstants(commandBuffer, pInfo->layout, pInfo->stageFlags, pInfo->offset, pInfo->size, pInfo->pValues);
}

VKAPI_ATTR void VKAPI_CALL vkCmdPushDescriptorSet2(VkCommandBuffer commandBuffer,
                                                   const VkPushDescriptorSetInfo *pInfo) {
    if (!pInfo) return;
    static const uint32_t kStageMasks[3] = { 0x000000DFu, 0x00000020u, 0x00003F00u };
    uint32_t sf = (uint32_t)pInfo->stageFlags;
    int emitted = 0;
    for (uint32_t bp = 0u; bp < 3u; bp++) {
        if ((sf & kStageMasks[bp]) != 0u) {
            vk_cmd_push_desc_raw(commandBuffer, bp, pInfo->layout, pInfo->set,
                                 pInfo->descriptorWriteCount, pInfo->pDescriptorWrites);
            emitted = 1;
        }
    }
    if (!emitted) {
        vk_cmd_push_desc_raw(commandBuffer, VK_WIRE_BP_GFX, pInfo->layout, pInfo->set,
                             pInfo->descriptorWriteCount, pInfo->pDescriptorWrites);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdPushDescriptorSetWithTemplate2(VkCommandBuffer commandBuffer,
                                                               const VkPushDescriptorSetWithTemplateInfo *pInfo) {
    if (!pInfo) return;
    vkCmdPushDescriptorSetWithTemplate(commandBuffer, pInfo->descriptorUpdateTemplate,
                                       pInfo->layout, pInfo->set, pInfo->pData);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetLineStipple(VkCommandBuffer commandBuffer, uint32_t lineStippleFactor,
                                               uint16_t lineStipplePattern) {
    vk_cmd_set_dyn_state_t d;
    bs_mem_zero(NULL, &d, sizeof(d));
    d.mask                 = VK_DYN_LINE_STIPPLE_BIT;
    d.line_stipple_factor  = lineStippleFactor;
    d.line_stipple_pattern = (uint32_t)lineStipplePattern;
    bs_vk_fe_cmd_emit_dyn_state(commandBuffer, &d);
}

VKAPI_ATTR void VKAPI_CALL vkCmdBindIndexBuffer2(VkCommandBuffer commandBuffer, VkBuffer buffer, VkDeviceSize offset,
                                                 VkDeviceSize size, VkIndexType indexType) {
    bs_vk_fe_cmd_bind_ib_raw(commandBuffer, buffer, offset, size, indexType);
}

VKAPI_ATTR void VKAPI_CALL vkGetRenderingAreaGranularity(VkDevice device, const VkRenderingAreaInfo *pRenderingAreaInfo,
                                                         VkExtent2D *pGranularity) {
    (void)pRenderingAreaInfo;
    bs_vk_fe_dev_render_area_granularity(device, pGranularity);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetRenderingAttachmentLocations(VkCommandBuffer commandBuffer,
                                                                const VkRenderingAttachmentLocationInfo *pLocationInfo) {
    if (!commandBuffer || !pLocationInfo) return;
    vk_cmd_set_rendering_locs_t *c =
        (vk_cmd_set_rendering_locs_t *)bs_vk_fe_cmd_alloc_pkt(commandBuffer, VK_CMD_SET_RENDERING_LOCS, (uint32_t)sizeof(*c));
    if (!c) return;
    c->is_input_indices = 0u;
    uint32_t n = pLocationInfo->colorAttachmentCount;
    if (n > VK_WIRE_MAX_COLOR_ATTS) n = VK_WIRE_MAX_COLOR_ATTS;
    c->count = n;
    for (uint32_t i = 0u; i < n; i++) {
        c->locs[i] = pLocationInfo->pColorAttachmentLocations ? pLocationInfo->pColorAttachmentLocations[i] : i;
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetRenderingInputAttachmentIndices(
    VkCommandBuffer commandBuffer, const VkRenderingInputAttachmentIndexInfo *pInputAttachmentIndexInfo) {
    if (!commandBuffer || !pInputAttachmentIndexInfo) return;
    vk_cmd_set_rendering_locs_t *c =
        (vk_cmd_set_rendering_locs_t *)bs_vk_fe_cmd_alloc_pkt(commandBuffer, VK_CMD_SET_RENDERING_LOCS, (uint32_t)sizeof(*c));
    if (!c) return;
    c->is_input_indices = 1u;
    uint32_t n = pInputAttachmentIndexInfo->colorAttachmentCount;
    if (n > VK_WIRE_MAX_COLOR_ATTS) n = VK_WIRE_MAX_COLOR_ATTS;
    c->count = n;
    for (uint32_t i = 0u; i < n; i++) {
        c->locs[i] = pInputAttachmentIndexInfo->pColorAttachmentInputIndices ? pInputAttachmentIndexInfo->pColorAttachmentInputIndices[i] : 0xFFFFFFFFu;
    }
    c->depth_idx   = pInputAttachmentIndexInfo->pDepthInputAttachmentIndex   ? *pInputAttachmentIndexInfo->pDepthInputAttachmentIndex   : 0xFFFFFFFFu;
    c->stencil_idx = pInputAttachmentIndexInfo->pStencilInputAttachmentIndex ? *pInputAttachmentIndexInfo->pStencilInputAttachmentIndex : 0xFFFFFFFFu;
}

/* ============================================================================
 * VK_EXT_transform_feedback Commands
 * ============================================================================ */
static void vk_cmd_emit_xfb_state(VkCommandBuffer cmd, uint16_t op, uint32_t first_cnt,
                                  uint32_t cnt_count, const VkBuffer *cnt_bufs,
                                  const VkDeviceSize *cnt_offs) {
    if (!cmd) return;
    vk_cmd_xfb_state_t *c = (vk_cmd_xfb_state_t *)bs_vk_fe_cmd_alloc_pkt(cmd, op, (uint32_t)sizeof(*c));
    if (!c) return;
    uint32_t n = (cnt_count <= VK_XFB_MAX_BINDINGS) ? cnt_count : VK_XFB_MAX_BINDINGS;
    c->first_counter = first_cnt;
    c->counter_count = n;
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t slot = 0u, gen = 0u;
        if (cnt_bufs && cnt_bufs[i] != VK_NULL_HANDLE &&
            bs_vk_fe_buf_resolve(cnt_bufs[i], &slot, &gen, NULL)) {
            c->cnt_slot[i]   = slot;
            c->cnt_gen[i]    = gen;
            c->cnt_offset[i] = cnt_offs ? (uint64_t)cnt_offs[i] : 0ull;
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdBindTransformFeedbackBuffersEXT(
    VkCommandBuffer commandBuffer, uint32_t firstBinding, uint32_t bindingCount,
    const VkBuffer *pBuffers, const VkDeviceSize *pOffsets, const VkDeviceSize *pSizes) {
    if (!commandBuffer || bindingCount == 0u || !pBuffers || !pOffsets) return;
    vk_cmd_bind_xfb_bufs_t *c = (vk_cmd_bind_xfb_bufs_t *)bs_vk_fe_cmd_alloc_pkt(
        commandBuffer, VK_CMD_BIND_XFB_BUFS, (uint32_t)sizeof(*c));
    if (!c) return;
    uint32_t n = (bindingCount <= VK_XFB_MAX_BINDINGS) ? bindingCount : VK_XFB_MAX_BINDINGS;
    c->first_binding = firstBinding;
    c->binding_count = n;
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t slot = 0u, gen = 0u, bsz = 0u;
        if (pBuffers[i] != VK_NULL_HANDLE && bs_vk_fe_buf_resolve(pBuffers[i], &slot, &gen, &bsz)) {
            c->buf_slot[i] = slot;
            c->buf_gen[i]  = gen;
            c->offset[i]   = (uint64_t)pOffsets[i];
            c->size[i]     = pSizes ? (uint64_t)pSizes[i] : 0xFFFFFFFFFFFFFFFFull;
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdBeginTransformFeedbackEXT(
    VkCommandBuffer commandBuffer, uint32_t firstCounterBuffer, uint32_t counterBufferCount,
    const VkBuffer *pCounterBuffers, const VkDeviceSize *pCounterBufferOffsets) {
    vk_cmd_emit_xfb_state(commandBuffer, VK_CMD_BEGIN_XFB, firstCounterBuffer,
                          counterBufferCount, pCounterBuffers, pCounterBufferOffsets);
}

VKAPI_ATTR void VKAPI_CALL vkCmdEndTransformFeedbackEXT(
    VkCommandBuffer commandBuffer, uint32_t firstCounterBuffer, uint32_t counterBufferCount,
    const VkBuffer *pCounterBuffers, const VkDeviceSize *pCounterBufferOffsets) {
    vk_cmd_emit_xfb_state(commandBuffer, VK_CMD_END_XFB, firstCounterBuffer,
                          counterBufferCount, pCounterBuffers, pCounterBufferOffsets);
}

VKAPI_ATTR void VKAPI_CALL vkCmdBeginQueryIndexedEXT(
    VkCommandBuffer commandBuffer, VkQueryPool queryPool, uint32_t query,
    VkQueryControlFlags flags, uint32_t index) {
    bs_vk_fe_cmd_emit_query_indexed(commandBuffer, queryPool, VK_QOP_BEGIN, query, (uint32_t)flags, index);
}

VKAPI_ATTR void VKAPI_CALL vkCmdEndQueryIndexedEXT(
    VkCommandBuffer commandBuffer, VkQueryPool queryPool, uint32_t query, uint32_t index) {
    bs_vk_fe_cmd_emit_query_indexed(commandBuffer, queryPool, VK_QOP_END, query, 0u, index);
}

VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndirectByteCountEXT(
    VkCommandBuffer commandBuffer, uint32_t instanceCount, uint32_t firstInstance,
    VkBuffer counterBuffer, VkDeviceSize counterBufferOffset,
    uint32_t counterOffset, uint32_t vertexStride) {
    uint32_t slot = 0u, gen = 0u;
    if (!commandBuffer || !bs_vk_fe_buf_resolve(counterBuffer, &slot, &gen, NULL)) return;
    vk_cmd_draw_ind_byte_cnt_t *c = (vk_cmd_draw_ind_byte_cnt_t *)bs_vk_fe_cmd_alloc_pkt(
        commandBuffer, VK_CMD_DRAW_INDIRECT_BYTE_COUNT, (uint32_t)sizeof(*c));
    if (!c) return;
    c->instance_count = instanceCount;
    c->first_instance = firstInstance;
    c->cnt_slot       = slot;
    c->cnt_gen        = gen;
    c->counter_offset = counterOffset;
    c->vertex_stride  = vertexStride;
    c->cnt_buf_offset = (uint64_t)counterBufferOffset;
}
