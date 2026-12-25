/*
 * Blacksmith/wine/vk_pe/bs_vk_fe_pnext.c
 * Compiler-checked typed pNext filler for vkGetPhysicalDeviceProperties2 / Features2.
 * Uses real <vulkan/vulkan.h> types and field names (zero manual byte offsets).
 * All functions <= 100 lines (Gate A13e), 0 mutable globals (Gate A6a).
 */
#include "bs_vk_fe_pnext.h"
#include "bs_bellows_mem_ops.h"

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define PNEXT_ZERO_KEEP_HDR(ptr)                                              \
    do {                                                                      \
        VkStructureType _st = (ptr)->sType;                                   \
        void *_pn = (ptr)->pNext;                                             \
        (void)bs_mem_zero(NULL, (ptr), sizeof(*(ptr)));                       \
        (ptr)->sType = _st;                                                   \
        (ptr)->pNext = _pn;                                                   \
    } while (0)

static void pnext_copy_str(char *dst, size_t dst_cap, const char *src) {
    if (!dst || dst_cap == 0u) return;
    (void)bs_mem_zero(NULL, dst, dst_cap);
    if (!src) return;
    size_t n = strlen(src);
    if (n >= dst_cap) n = dst_cap - 1u;
    (void)bs_mem_copy(NULL, dst, dst_cap, src, n);
}

static void pnext_fill_hic_layouts(uint32_t *count, VkImageLayout *out_layouts) {
    static constexpr VkImageLayout kLayouts[] = {
        VK_IMAGE_LAYOUT_GENERAL,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
    };
    const uint32_t total = (uint32_t)(sizeof(kLayouts) / sizeof(kLayouts[0]));
    if (!count) return;
    if (!out_layouts) {
        *count = total;
        return;
    }
    uint32_t n = (*count < total) ? *count : total;
    for (uint32_t i = 0u; i < n; i++) out_layouts[i] = kLayouts[i];
    *count = n;
}

static void pnext_fill_device_ids(uint8_t dev_uuid[VK_UUID_SIZE], uint8_t drv_uuid[VK_UUID_SIZE],
                                  uint8_t dev_luid[VK_LUID_SIZE], uint32_t *node_mask, VkBool32 *luid_valid) {
    static constexpr uint8_t kDev[VK_UUID_SIZE] = {
        'B','L','A','C','K','S','M','I','T','H','D','E','V','0','0','1'
    };
    static constexpr uint8_t kDrv[VK_UUID_SIZE] = VK_BS_DRIVER_UUID_INIT;
    static constexpr uint8_t kLuid[VK_LUID_SIZE] = {
        'B','S','M','T','L','4',0x01u,0x00u
    };
    (void)bs_mem_copy(NULL, dev_uuid, VK_UUID_SIZE, kDev, VK_UUID_SIZE);
    (void)bs_mem_copy(NULL, drv_uuid, VK_UUID_SIZE, kDrv, VK_UUID_SIZE);
    (void)bs_mem_copy(NULL, dev_luid, VK_LUID_SIZE, kLuid, VK_LUID_SIZE);
    *node_mask  = 1u;
    *luid_valid = VK_TRUE;
}

static void pnext_fill_opt_tiling_uuid(uint8_t out_uuid[VK_UUID_SIZE]) {
    static constexpr uint8_t kOpt[VK_UUID_SIZE] = {
        'B','L','A','C','K','S','M','I','T','H','O','P','T','0','0','1'
    };
    (void)bs_mem_copy(NULL, out_uuid, VK_UUID_SIZE, kOpt, VK_UUID_SIZE);
}

static void pnext_fill_v11_props(VkPhysicalDeviceVulkan11Properties *p,
                                 const vk_ans_props_pkt_t *caps,
                                 const vk_wire_ext_props_t *ep) {
    PNEXT_ZERO_KEEP_HDR(p);
    pnext_fill_device_ids(p->deviceUUID, p->driverUUID, p->deviceLUID,
                          &p->deviceNodeMask, &p->deviceLUIDValid);
    p->subgroupSize                      = caps->subgroup_size;
    p->subgroupSupportedStages           = ep->subgroup_supported_stages;
    p->subgroupSupportedOperations       = ep->subgroup_supported_ops;
    p->subgroupQuadOperationsInAllStages = ep->subgroup_quad_all_stages ? VK_TRUE : VK_FALSE;
    p->maxMultiviewViewCount             = (caps->feat_v11 & VK_FEAT_V11_MULTIVIEW) ? 6u : 0u;
    p->maxMultiviewInstanceIndex         = 0x0FFFFFFFu;
    p->maxPerSetDescriptors              = ep->max_per_set_descriptors;
    p->maxMemoryAllocationSize           = ep->max_memory_alloc_size;
}

static void pnext_fill_v12_props(VkPhysicalDeviceVulkan12Properties *p,
                                 const vk_ans_props_pkt_t *caps,
                                 const vk_wire_ext_props_t *ep) {
    PNEXT_ZERO_KEEP_HDR(p);
    p->driverID = (VkDriverId)caps->driver_id;
    pnext_copy_str(p->driverName, sizeof(p->driverName), caps->driver_name);
    pnext_copy_str(p->driverInfo, sizeof(p->driverInfo), caps->driver_info);
    p->conformanceVersion.major    = (uint8_t)ep->conform_major;
    p->conformanceVersion.minor    = (uint8_t)ep->conform_minor;
    p->conformanceVersion.subminor = (uint8_t)ep->conform_subminor;
    p->conformanceVersion.patch    = (uint8_t)ep->conform_patch;
    p->denormBehaviorIndependence = (VkShaderFloatControlsIndependence)ep->denorm_independence;
    p->roundingModeIndependence   = (VkShaderFloatControlsIndependence)ep->rounding_independence;
    p->shaderSignedZeroInfNanPreserveFloat16 = (ep->float_ctrl_flags & 1u)  ? VK_TRUE : VK_FALSE;
    p->shaderSignedZeroInfNanPreserveFloat32 = (ep->float_ctrl_flags & 2u)  ? VK_TRUE : VK_FALSE;
    p->shaderDenormPreserveFloat16           = (ep->float_ctrl_flags & 4u)  ? VK_TRUE : VK_FALSE;
    p->shaderDenormPreserveFloat32           = (ep->float_ctrl_flags & 8u)  ? VK_TRUE : VK_FALSE;
    p->shaderRoundingModeRTEFloat16          = (ep->float_ctrl_flags & 16u) ? VK_TRUE : VK_FALSE;
    p->shaderRoundingModeRTEFloat32          = (ep->float_ctrl_flags & 32u) ? VK_TRUE : VK_FALSE;
    p->maxUpdateAfterBindDescriptorsInAllPools               = ep->max_uab_in_all_pools;
    p->robustBufferAccessUpdateAfterBind                     = (caps->feat_core & VK_FEAT_CORE_ROBUST_BUF) ? VK_TRUE : VK_FALSE;
    p->maxPerStageDescriptorUpdateAfterBindSamplers          = ep->max_per_stage_uab_samplers;
    p->maxPerStageDescriptorUpdateAfterBindUniformBuffers    = ep->max_per_stage_uab_ubos;
    p->maxPerStageDescriptorUpdateAfterBindStorageBuffers    = ep->max_per_stage_uab_ssbos;
    p->maxPerStageDescriptorUpdateAfterBindSampledImages     = ep->max_per_stage_uab_sampled_imgs;
    p->maxPerStageDescriptorUpdateAfterBindStorageImages     = ep->max_per_stage_uab_storage_imgs;
    p->maxPerStageDescriptorUpdateAfterBindInputAttachments  = 4u;
    p->maxPerStageUpdateAfterBindResources                   = ep->max_per_stage_uab_resources;
    p->maxDescriptorSetUpdateAfterBindSamplers               = ep->max_ds_uab_samplers;
    p->maxDescriptorSetUpdateAfterBindUniformBuffers         = ep->max_ds_uab_ubos;
    p->maxDescriptorSetUpdateAfterBindUniformBuffersDynamic  = 16u;
    p->maxDescriptorSetUpdateAfterBindStorageBuffers         = ep->max_ds_uab_ssbos;
    p->maxDescriptorSetUpdateAfterBindStorageBuffersDynamic  = 16u;
    p->maxDescriptorSetUpdateAfterBindSampledImages          = ep->max_ds_uab_sampled_imgs;
    p->maxDescriptorSetUpdateAfterBindStorageImages          = ep->max_ds_uab_storage_imgs;
    p->maxDescriptorSetUpdateAfterBindInputAttachments       = 8u;
    p->supportedDepthResolveModes          = ep->depth_resolve_modes;
    p->supportedStencilResolveModes        = ep->stencil_resolve_modes;
    VkBool32 b_mm = (caps->feat_v12 & VK_FEAT_V12_SAMPLER_MINMAX) ? VK_TRUE : VK_FALSE;
    p->filterMinmaxSingleComponentFormats  = b_mm;
    p->filterMinmaxImageComponentMapping   = b_mm;
    p->maxTimelineSemaphoreValueDifference = ep->max_timeline_sem_diff;
    p->framebufferIntegerColorSampleCounts = caps->sample_counts ? caps->sample_counts : 1u;
}

#define PNEXT_SET_DOT_PROD(p, mask)                                                               \
    do {                                                                                          \
        uint32_t _m = (mask);                                                                     \
        (p)->integerDotProduct8BitUnsignedAccelerated                 = (_m & (1u << 0))  ? VK_TRUE : VK_FALSE; \
        (p)->integerDotProduct8BitSignedAccelerated                   = (_m & (1u << 1))  ? VK_TRUE : VK_FALSE; \
        (p)->integerDotProduct8BitMixedSignednessAccelerated          = (_m & (1u << 2))  ? VK_TRUE : VK_FALSE; \
        (p)->integerDotProduct4x8BitPackedUnsignedAccelerated         = (_m & (1u << 3))  ? VK_TRUE : VK_FALSE; \
        (p)->integerDotProduct4x8BitPackedSignedAccelerated           = (_m & (1u << 4))  ? VK_TRUE : VK_FALSE; \
        (p)->integerDotProduct4x8BitPackedMixedSignednessAccelerated  = (_m & (1u << 5))  ? VK_TRUE : VK_FALSE; \
        (p)->integerDotProduct16BitUnsignedAccelerated                = (_m & (1u << 6))  ? VK_TRUE : VK_FALSE; \
        (p)->integerDotProduct16BitSignedAccelerated                  = (_m & (1u << 7))  ? VK_TRUE : VK_FALSE; \
        (p)->integerDotProduct16BitMixedSignednessAccelerated         = (_m & (1u << 8))  ? VK_TRUE : VK_FALSE; \
        (p)->integerDotProduct32BitUnsignedAccelerated                = (_m & (1u << 9))  ? VK_TRUE : VK_FALSE; \
        (p)->integerDotProduct32BitSignedAccelerated                  = (_m & (1u << 10)) ? VK_TRUE : VK_FALSE; \
        (p)->integerDotProduct32BitMixedSignednessAccelerated         = (_m & (1u << 11)) ? VK_TRUE : VK_FALSE; \
    } while (0)

static void pnext_fill_v13_props(VkPhysicalDeviceVulkan13Properties *p,
                                 const vk_ans_props_pkt_t *caps,
                                 const vk_wire_ext_props_t *ep) {
    PNEXT_ZERO_KEEP_HDR(p);
    uint32_t sg = caps->subgroup_size;
    p->minSubgroupSize              = sg;
    p->maxSubgroupSize              = sg;
    p->maxComputeWorkgroupSubgroups = sg;
    p->requiredSubgroupSizeStages   = ep->subgroup_req_stages;
    p->maxInlineUniformBlockSize                                = ep->max_iub_size;
    p->maxPerStageDescriptorInlineUniformBlocks                 = ep->max_per_stage_iubs;
    p->maxPerStageDescriptorUpdateAfterBindInlineUniformBlocks  = ep->max_per_stage_iubs;
    p->maxDescriptorSetInlineUniformBlocks                      = ep->max_ds_iubs;
    p->maxDescriptorSetUpdateAfterBindInlineUniformBlocks       = ep->max_ds_iubs;
    p->maxInlineUniformTotalSize                                = ep->max_iub_size * ep->max_ds_iubs;
    PNEXT_SET_DOT_PROD(p, ep->dot_prod_accel_mask);
    p->storageTexelBufferOffsetAlignmentBytes       = 16ull;
    p->storageTexelBufferOffsetSingleTexelAlignment = VK_TRUE;
    p->uniformTexelBufferOffsetAlignmentBytes       = 16ull;
    p->uniformTexelBufferOffsetSingleTexelAlignment = VK_TRUE;
    p->maxBufferSize                                = ep->max_buffer_size;
}

static void pnext_fill_v14_props(VkPhysicalDeviceVulkan14Properties *p,
                                 const vk_wire_ext_props_t *ep) {
    uint32_t src_cnt = p->copySrcLayoutCount, dst_cnt = p->copyDstLayoutCount;
    VkImageLayout *src_l = p->pCopySrcLayouts, *dst_l = p->pCopyDstLayouts;
    PNEXT_ZERO_KEEP_HDR(p);
    p->copySrcLayoutCount = src_cnt; p->pCopySrcLayouts = src_l;
    p->copyDstLayoutCount = dst_cnt; p->pCopyDstLayouts = dst_l;
    uint32_t bf = ep->v14_bool_flags;
    p->lineSubPixelPrecisionBits   = ep->line_sub_pixel_prec_bits;
    p->maxVertexAttribDivisor      = ep->max_vtx_attrib_divisor;
    p->supportsNonZeroFirstInstance = ep->supports_nonzero_first_inst ? VK_TRUE : VK_FALSE;
    p->maxPushDescriptors          = ep->max_push_descriptors;
    p->dynamicRenderingLocalReadDepthStencilAttachments   = (bf & VK_WIRE_V14_BOOL_LOCAL_READ_DS) ? VK_TRUE : VK_FALSE;
    p->dynamicRenderingLocalReadMultisampledAttachments   = (bf & VK_WIRE_V14_BOOL_LOCAL_READ_MS) ? VK_TRUE : VK_FALSE;
    p->earlyFragmentMultisampleCoverageAfterSampleCounting = (bf & VK_WIRE_V14_BOOL_EARLY_COV)    ? VK_TRUE : VK_FALSE;
    p->earlyFragmentSampleMaskTestBeforeSampleCounting     = (bf & VK_WIRE_V14_BOOL_EARLY_SM)     ? VK_TRUE : VK_FALSE;
    p->depthStencilSwizzleOneSupport                       = (bf & VK_WIRE_V14_BOOL_DS_SWIZ_ONE)  ? VK_TRUE : VK_FALSE;
    p->polygonModePointSize                                = (bf & VK_WIRE_V14_BOOL_POLY_PT_SZ)   ? VK_TRUE : VK_FALSE;
    p->nonStrictSinglePixelWideLinesUseParallelogram       = (bf & VK_WIRE_V14_BOOL_NON_STRICT_1) ? VK_TRUE : VK_FALSE;
    p->nonStrictWideLinesUseParallelogram                  = (bf & VK_WIRE_V14_BOOL_NON_STRICT_W) ? VK_TRUE : VK_FALSE;
    p->blockTexelViewCompatibleMultipleLayers              = (bf & VK_WIRE_V14_BOOL_BLK_TEXEL)    ? VK_TRUE : VK_FALSE;
    p->maxCombinedImageSamplerDescriptorCount              = ep->max_combined_img_smp_desc_cnt;
    p->fragmentShadingRateClampCombinerInputs              = (bf & VK_WIRE_V14_BOOL_FSR_CLAMP)    ? VK_TRUE : VK_FALSE;
    p->defaultRobustnessStorageBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED;
    p->defaultRobustnessUniformBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED;
    p->defaultRobustnessVertexInputs   = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED;
    p->defaultRobustnessImages         = VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_ROBUST_IMAGE_ACCESS;
    pnext_fill_hic_layouts(&p->copySrcLayoutCount, p->pCopySrcLayouts);
    pnext_fill_hic_layouts(&p->copyDstLayoutCount, p->pCopyDstLayouts);
    pnext_fill_opt_tiling_uuid(p->optimalTilingLayoutUUID);
    p->identicalMemoryTypeRequirements = (bf & VK_WIRE_V14_BOOL_IDENT_MEM_REQ) ? VK_TRUE : VK_FALSE;
}

static void pnext_fill_desc_idx_props(VkPhysicalDeviceDescriptorIndexingProperties *p,
                                      const vk_ans_props_pkt_t *caps,
                                      const vk_wire_ext_props_t *ep) {
    PNEXT_ZERO_KEEP_HDR(p);
    p->maxUpdateAfterBindDescriptorsInAllPools               = ep->max_uab_in_all_pools;
    p->robustBufferAccessUpdateAfterBind                     = (caps->feat_core & VK_FEAT_CORE_ROBUST_BUF) ? VK_TRUE : VK_FALSE;
    p->maxPerStageDescriptorUpdateAfterBindSamplers          = ep->max_per_stage_uab_samplers;
    p->maxPerStageDescriptorUpdateAfterBindUniformBuffers    = ep->max_per_stage_uab_ubos;
    p->maxPerStageDescriptorUpdateAfterBindStorageBuffers    = ep->max_per_stage_uab_ssbos;
    p->maxPerStageDescriptorUpdateAfterBindSampledImages     = ep->max_per_stage_uab_sampled_imgs;
    p->maxPerStageDescriptorUpdateAfterBindStorageImages     = ep->max_per_stage_uab_storage_imgs;
    p->maxPerStageDescriptorUpdateAfterBindInputAttachments  = 4u;
    p->maxPerStageUpdateAfterBindResources                   = ep->max_per_stage_uab_resources;
    p->maxDescriptorSetUpdateAfterBindSamplers               = ep->max_ds_uab_samplers;
    p->maxDescriptorSetUpdateAfterBindUniformBuffers         = ep->max_ds_uab_ubos;
    p->maxDescriptorSetUpdateAfterBindUniformBuffersDynamic  = 16u;
    p->maxDescriptorSetUpdateAfterBindStorageBuffers         = ep->max_ds_uab_ssbos;
    p->maxDescriptorSetUpdateAfterBindStorageBuffersDynamic  = 16u;
    p->maxDescriptorSetUpdateAfterBindSampledImages          = ep->max_ds_uab_sampled_imgs;
    p->maxDescriptorSetUpdateAfterBindStorageImages          = ep->max_ds_uab_storage_imgs;
    p->maxDescriptorSetUpdateAfterBindInputAttachments       = 8u;
}

static void pnext_fill_dot_prod_props(VkPhysicalDeviceShaderIntegerDotProductProperties *p,
                                      const vk_wire_ext_props_t *ep) {
    PNEXT_ZERO_KEEP_HDR(p);
    PNEXT_SET_DOT_PROD(p, ep->dot_prod_accel_mask);
}

static void pnext_fill_mesh_props(VkPhysicalDeviceMeshShaderPropertiesEXT *p,
                                  const vk_ans_props_pkt_t *caps) {
    PNEXT_ZERO_KEEP_HDR(p);
    uint32_t wg_inv = (caps && caps->max_compute_wg_invocations) ? caps->max_compute_wg_invocations : 1024u;
    uint32_t sh_mem = (caps && caps->max_compute_shared_mem)     ? caps->max_compute_shared_mem     : 32768u;
    uint32_t layers = (caps && caps->max_array_layers)           ? caps->max_array_layers           : 2048u;
    uint32_t sg     = (caps && caps->subgroup_size)              ? caps->subgroup_size              : 32u;
    p->maxTaskWorkGroupTotalCount            = (1u << 22);
    p->maxTaskWorkGroupCount[0]              = 65535u;
    p->maxTaskWorkGroupCount[1]              = 65535u;
    p->maxTaskWorkGroupCount[2]              = 65535u;
    p->maxTaskWorkGroupInvocations           = wg_inv;
    p->maxTaskWorkGroupSize[0]               = wg_inv;
    p->maxTaskWorkGroupSize[1]               = wg_inv;
    p->maxTaskWorkGroupSize[2]               = 128u;
    p->maxTaskPayloadSize                    = 16384u;
    p->maxTaskSharedMemorySize               = sh_mem;
    p->maxTaskPayloadAndSharedMemorySize     = sh_mem;
    p->maxMeshWorkGroupTotalCount            = (1u << 22);
    p->maxMeshWorkGroupCount[0]              = 65535u;
    p->maxMeshWorkGroupCount[1]              = 65535u;
    p->maxMeshWorkGroupCount[2]              = 65535u;
    p->maxMeshWorkGroupInvocations           = wg_inv;
    p->maxMeshWorkGroupSize[0]               = wg_inv;
    p->maxMeshWorkGroupSize[1]               = wg_inv;
    p->maxMeshWorkGroupSize[2]               = 128u;
    p->maxMeshSharedMemorySize               = sh_mem;
    p->maxMeshPayloadAndSharedMemorySize     = sh_mem;
    p->maxMeshOutputMemorySize               = sh_mem;
    p->maxMeshPayloadAndOutputMemorySize     = sh_mem + 16384u;
    p->maxMeshOutputComponents               = 128u;
    p->maxMeshOutputVertices                 = 256u;
    p->maxMeshOutputPrimitives               = 256u;
    p->maxMeshOutputLayers                   = layers;
    p->maxMeshMultiviewViewCount             = 1u;
    p->meshOutputPerVertexGranularity        = 1u;
    p->meshOutputPerPrimitiveGranularity     = 1u;
    p->maxPreferredTaskWorkGroupInvocations  = sg;
    p->maxPreferredMeshWorkGroupInvocations  = sg;
    p->prefersLocalInvocationVertexOutput    = VK_TRUE;
    p->prefersLocalInvocationPrimitiveOutput = VK_TRUE;
    p->prefersCompactVertexOutput            = VK_TRUE;
    p->prefersCompactPrimitiveOutput         = VK_TRUE;
}

static void pnext_fill_v11_v12_misc_props(VkBaseOutStructure *st,
                                          const vk_ans_props_pkt_t *caps,
                                          const vk_wire_ext_props_t *ep) {
    switch (st->sType) {
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES: {
            VkPhysicalDeviceMaintenance3Properties *p = (VkPhysicalDeviceMaintenance3Properties *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            p->maxPerSetDescriptors    = ep->max_per_set_descriptors;
            p->maxMemoryAllocationSize = ep->max_memory_alloc_size;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_PROPERTIES:
            PNEXT_ZERO_KEEP_HDR((VkPhysicalDeviceProtectedMemoryProperties *)st);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_POINT_CLIPPING_PROPERTIES:
            PNEXT_ZERO_KEEP_HDR((VkPhysicalDevicePointClippingProperties *)st);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_FILTER_MINMAX_PROPERTIES: {
            VkPhysicalDeviceSamplerFilterMinmaxProperties *p = (VkPhysicalDeviceSamplerFilterMinmaxProperties *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            VkBool32 b_mm = (caps->feat_v12 & VK_FEAT_V12_SAMPLER_MINMAX) ? VK_TRUE : VK_FALSE;
            p->filterMinmaxSingleComponentFormats = b_mm;
            p->filterMinmaxImageComponentMapping  = b_mm;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_PROPERTIES: {
            VkPhysicalDeviceTimelineSemaphoreProperties *p = (VkPhysicalDeviceTimelineSemaphoreProperties *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            p->maxTimelineSemaphoreValueDifference = ep->max_timeline_sem_diff;
            break;
        }
        default: break;
    }
}

static void pnext_fill_v14_misc_props(VkBaseOutStructure *st,
                                      const vk_ans_props_pkt_t *caps,
                                      const vk_wire_ext_props_t *ep) {
    switch (st->sType) {
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_PROPERTIES: {
            VkPhysicalDeviceLineRasterizationProperties *p = (VkPhysicalDeviceLineRasterizationProperties *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            p->lineSubPixelPrecisionBits = ep->line_sub_pixel_prec_bits;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_ROBUSTNESS_PROPERTIES: {
            VkPhysicalDevicePipelineRobustnessProperties *p = (VkPhysicalDevicePipelineRobustnessProperties *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            p->defaultRobustnessStorageBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED;
            p->defaultRobustnessUniformBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED;
            p->defaultRobustnessVertexInputs   = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED;
            p->defaultRobustnessImages         = VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_ROBUST_IMAGE_ACCESS;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_PROPERTIES_EXT: {
            VkPhysicalDeviceRobustness2PropertiesEXT *p = (VkPhysicalDeviceRobustness2PropertiesEXT *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            p->robustStorageBufferAccessSizeAlignment = 1ull;
            p->robustUniformBufferAccessSizeAlignment = 1ull;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_PROPERTIES_EXT: {
            VkPhysicalDeviceTransformFeedbackPropertiesEXT *p = (VkPhysicalDeviceTransformFeedbackPropertiesEXT *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            if (caps->feat_v14 & VK_FEAT_V14_TRANSFORM_FEEDBACK) {
                p->maxTransformFeedbackStreams                = VK_XFB_MAX_STREAMS;
                p->maxTransformFeedbackBuffers                = VK_XFB_MAX_BINDINGS;
                p->maxTransformFeedbackBufferSize             = ep->max_buffer_size ? ep->max_buffer_size : (1024ull * 1024ull * 1024ull);
                p->maxTransformFeedbackStreamDataSize         = 2048u;
                p->maxTransformFeedbackBufferDataSize         = 2048u;
                p->maxTransformFeedbackBufferDataStride       = 2048u;
                p->transformFeedbackQueries                   = VK_TRUE;
                p->transformFeedbackStreamsLinesTriangles     = VK_TRUE;
                p->transformFeedbackRasterizationStreamSelect = VK_TRUE;
                p->transformFeedbackDraw                      = VK_TRUE;
            }
            break;
        }
        default:
            pnext_fill_v11_v12_misc_props(st, caps, ep);
            break;
    }
}

static void pnext_fill_rt_as_props(VkPhysicalDeviceAccelerationStructurePropertiesKHR *p) {
    PNEXT_ZERO_KEEP_HDR(p);
    p->maxGeometryCount                                           = 16777215ull;
    p->maxInstanceCount                                           = 16777215ull;
    p->maxPrimitiveCount                                          = 536870911ull;
    p->maxPerStageDescriptorAccelerationStructures                = 16u;
    p->maxPerStageDescriptorUpdateAfterBindAccelerationStructures = 1000000u;
    p->maxDescriptorSetAccelerationStructures                     = 64u;
    p->maxDescriptorSetUpdateAfterBindAccelerationStructures      = 1000000u;
    p->minAccelerationStructureScratchOffsetAlignment             = 256u;
}

static void pnext_fill_rt_pipe_props(VkPhysicalDeviceRayTracingPipelinePropertiesKHR *p) {
    PNEXT_ZERO_KEEP_HDR(p);
    p->shaderGroupHandleSize              = VK_RT_SBT_HANDLE_SIZE;
    p->maxRayRecursionDepth               = 29u;
    p->maxShaderGroupStride               = 4096u;
    p->shaderGroupBaseAlignment           = 64u;
    p->shaderGroupHandleCaptureReplaySize = VK_RT_SBT_HANDLE_SIZE;
    p->maxRayDispatchInvocationCount      = (1u << 30);
    p->shaderGroupHandleAlignment         = 32u;
    p->maxRayHitAttributeSize             = 32u;
}

static void pnext_fill_ext_props_node(VkBaseOutStructure *st,
                                      const vk_ans_props_pkt_t *caps,
                                      const vk_wire_ext_props_t *ep) {
    uint32_t bf = ep->v14_bool_flags;
    switch (st->sType) {
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES: {
            VkPhysicalDevicePushDescriptorProperties *p = (VkPhysicalDevicePushDescriptorProperties *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            p->maxPushDescriptors = ep->max_push_descriptors;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_PROPERTIES: {
            VkPhysicalDeviceMaintenance4Properties *p = (VkPhysicalDeviceMaintenance4Properties *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            p->maxBufferSize = ep->max_buffer_size;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_PROPERTIES: {
            VkPhysicalDeviceMaintenance5Properties *p = (VkPhysicalDeviceMaintenance5Properties *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            p->earlyFragmentMultisampleCoverageAfterSampleCounting = (bf & VK_WIRE_V14_BOOL_EARLY_COV)    ? VK_TRUE : VK_FALSE;
            p->earlyFragmentSampleMaskTestBeforeSampleCounting     = (bf & VK_WIRE_V14_BOOL_EARLY_SM)     ? VK_TRUE : VK_FALSE;
            p->depthStencilSwizzleOneSupport                       = (bf & VK_WIRE_V14_BOOL_DS_SWIZ_ONE)  ? VK_TRUE : VK_FALSE;
            p->polygonModePointSize                                = (bf & VK_WIRE_V14_BOOL_POLY_PT_SZ)   ? VK_TRUE : VK_FALSE;
            p->nonStrictSinglePixelWideLinesUseParallelogram       = (bf & VK_WIRE_V14_BOOL_NON_STRICT_1) ? VK_TRUE : VK_FALSE;
            p->nonStrictWideLinesUseParallelogram                  = (bf & VK_WIRE_V14_BOOL_NON_STRICT_W) ? VK_TRUE : VK_FALSE;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_6_PROPERTIES: {
            VkPhysicalDeviceMaintenance6Properties *p = (VkPhysicalDeviceMaintenance6Properties *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            p->blockTexelViewCompatibleMultipleLayers = (bf & VK_WIRE_V14_BOOL_BLK_TEXEL) ? VK_TRUE : VK_FALSE;
            p->maxCombinedImageSamplerDescriptorCount = ep->max_combined_img_smp_desc_cnt;
            p->fragmentShadingRateClampCombinerInputs = (bf & VK_WIRE_V14_BOOL_FSR_CLAMP) ? VK_TRUE : VK_FALSE;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_PROPERTIES: {
            VkPhysicalDeviceHostImageCopyProperties *p = (VkPhysicalDeviceHostImageCopyProperties *)st;
            pnext_fill_hic_layouts(&p->copySrcLayoutCount, p->pCopySrcLayouts);
            pnext_fill_hic_layouts(&p->copyDstLayoutCount, p->pCopyDstLayouts);
            pnext_fill_opt_tiling_uuid(p->optimalTilingLayoutUUID);
            p->identicalMemoryTypeRequirements = (bf & VK_WIRE_V14_BOOL_IDENT_MEM_REQ) ? VK_TRUE : VK_FALSE;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_INTEGER_DOT_PRODUCT_PROPERTIES:
            pnext_fill_dot_prod_props((VkPhysicalDeviceShaderIntegerDotProductProperties *)st, ep);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_PROPERTIES_EXT: {
            VkPhysicalDeviceVertexAttributeDivisorPropertiesEXT *p = (VkPhysicalDeviceVertexAttributeDivisorPropertiesEXT *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            p->maxVertexAttribDivisor = ep->max_vtx_attrib_divisor;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_PROPERTIES: {
            VkPhysicalDeviceVertexAttributeDivisorProperties *p = (VkPhysicalDeviceVertexAttributeDivisorProperties *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            p->maxVertexAttribDivisor       = ep->max_vtx_attrib_divisor;
            p->supportsNonZeroFirstInstance = ep->supports_nonzero_first_inst ? VK_TRUE : VK_FALSE;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR:
            if (caps->feat_v14 & VK_FEAT_V14_RAY_TRACING) pnext_fill_rt_as_props((VkPhysicalDeviceAccelerationStructurePropertiesKHR *)st);
            else PNEXT_ZERO_KEEP_HDR((VkPhysicalDeviceAccelerationStructurePropertiesKHR *)st);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR:
            if (caps->feat_v14 & VK_FEAT_V14_RAY_TRACING_PIPE) pnext_fill_rt_pipe_props((VkPhysicalDeviceRayTracingPipelinePropertiesKHR *)st);
            else PNEXT_ZERO_KEEP_HDR((VkPhysicalDeviceRayTracingPipelinePropertiesKHR *)st);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLE_LOCATIONS_PROPERTIES_EXT: {
            VkPhysicalDeviceSampleLocationsPropertiesEXT *p = (VkPhysicalDeviceSampleLocationsPropertiesEXT *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            if (caps->feat_v14 & VK_FEAT_V14_SAMPLE_LOCS) {
                uint32_t sc = (caps->sample_counts ? caps->sample_counts : 0x7u) & ~(uint32_t)VK_SAMPLE_COUNT_1_BIT;
                p->sampleLocationSampleCounts = (VkSampleCountFlags)sc;
                p->maxSampleLocationGridSize.width = 1u; p->maxSampleLocationGridSize.height = 1u;
                p->sampleLocationCoordinateRange[0] = 0.0f; p->sampleLocationCoordinateRange[1] = 0.9375f;
                p->sampleLocationSubPixelBits = 4u; p->variableSampleLocations = VK_TRUE;
            }
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT:
            if (caps->feat_v14 & VK_FEAT_V14_MESH_SHADER) pnext_fill_mesh_props((VkPhysicalDeviceMeshShaderPropertiesEXT *)st, caps);
            else PNEXT_ZERO_KEEP_HDR((VkPhysicalDeviceMeshShaderPropertiesEXT *)st);
            break;
        default:
            pnext_fill_v14_misc_props(st, caps, ep);
            break;
    }
}

static void pnext_fill_float_ctrl_props(VkPhysicalDeviceFloatControlsProperties *p,
                                        const vk_wire_ext_props_t *ep) {
    PNEXT_ZERO_KEEP_HDR(p);
    p->denormBehaviorIndependence = (VkShaderFloatControlsIndependence)ep->denorm_independence;
    p->roundingModeIndependence   = (VkShaderFloatControlsIndependence)ep->rounding_independence;
    p->shaderSignedZeroInfNanPreserveFloat16 = (ep->float_ctrl_flags & 1u)  ? VK_TRUE : VK_FALSE;
    p->shaderSignedZeroInfNanPreserveFloat32 = (ep->float_ctrl_flags & 2u)  ? VK_TRUE : VK_FALSE;
    p->shaderDenormPreserveFloat16           = (ep->float_ctrl_flags & 4u)  ? VK_TRUE : VK_FALSE;
    p->shaderDenormPreserveFloat32           = (ep->float_ctrl_flags & 8u)  ? VK_TRUE : VK_FALSE;
    p->shaderRoundingModeRTEFloat16          = (ep->float_ctrl_flags & 16u) ? VK_TRUE : VK_FALSE;
    p->shaderRoundingModeRTEFloat32          = (ep->float_ctrl_flags & 32u) ? VK_TRUE : VK_FALSE;
}

static void pnext_fill_core_props_node(VkBaseOutStructure *st,
                                       const vk_ans_props_pkt_t *caps,
                                       const vk_wire_ext_props_t *ep) {
    uint32_t sg = caps->subgroup_size;
    switch (st->sType) {
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES: {
            VkPhysicalDeviceDriverProperties *p = (VkPhysicalDeviceDriverProperties *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            p->driverID = (VkDriverId)caps->driver_id;
            pnext_copy_str(p->driverName, sizeof(p->driverName), caps->driver_name);
            pnext_copy_str(p->driverInfo, sizeof(p->driverInfo), caps->driver_info);
            p->conformanceVersion.major    = (uint8_t)ep->conform_major;
            p->conformanceVersion.minor    = (uint8_t)ep->conform_minor;
            p->conformanceVersion.subminor = (uint8_t)ep->conform_subminor;
            p->conformanceVersion.patch    = (uint8_t)ep->conform_patch;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES: {
            VkPhysicalDeviceSubgroupProperties *p = (VkPhysicalDeviceSubgroupProperties *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            p->subgroupSize = sg; p->supportedStages = ep->subgroup_supported_stages;
            p->supportedOperations = ep->subgroup_supported_ops;
            p->quadOperationsInAllStages = ep->subgroup_quad_all_stages ? VK_TRUE : VK_FALSE;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES: {
            VkPhysicalDeviceSubgroupSizeControlProperties *p = (VkPhysicalDeviceSubgroupSizeControlProperties *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            p->minSubgroupSize = sg; p->maxSubgroupSize = sg;
            p->maxComputeWorkgroupSubgroups = sg; p->requiredSubgroupSizeStages = ep->subgroup_req_stages;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES: {
            VkPhysicalDeviceIDProperties *p = (VkPhysicalDeviceIDProperties *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            pnext_fill_device_ids(p->deviceUUID, p->driverUUID, p->deviceLUID,
                          &p->deviceNodeMask, &p->deviceLUIDValid);
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_PROPERTIES: {
            VkPhysicalDeviceMultiviewProperties *p = (VkPhysicalDeviceMultiviewProperties *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            p->maxMultiviewViewCount     = (caps->feat_v11 & VK_FEAT_V11_MULTIVIEW) ? 6u : 0u;
            p->maxMultiviewInstanceIndex = 0x0FFFFFFFu;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES:
            pnext_fill_v11_props((VkPhysicalDeviceVulkan11Properties *)st, caps, ep);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES:
            pnext_fill_v12_props((VkPhysicalDeviceVulkan12Properties *)st, caps, ep);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES:
            pnext_fill_v13_props((VkPhysicalDeviceVulkan13Properties *)st, caps, ep);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_PROPERTIES:
            pnext_fill_v14_props((VkPhysicalDeviceVulkan14Properties *)st, ep);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES: {
            VkPhysicalDeviceDepthStencilResolveProperties *p = (VkPhysicalDeviceDepthStencilResolveProperties *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            p->supportedDepthResolveModes   = ep->depth_resolve_modes;
            p->supportedStencilResolveModes = ep->stencil_resolve_modes;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FLOAT_CONTROLS_PROPERTIES:
            pnext_fill_float_ctrl_props((VkPhysicalDeviceFloatControlsProperties *)st, ep);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES:
            pnext_fill_desc_idx_props((VkPhysicalDeviceDescriptorIndexingProperties *)st, caps, ep);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INLINE_UNIFORM_BLOCK_PROPERTIES: {
            VkPhysicalDeviceInlineUniformBlockProperties *p = (VkPhysicalDeviceInlineUniformBlockProperties *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            p->maxInlineUniformBlockSize                                = ep->max_iub_size;
            p->maxPerStageDescriptorInlineUniformBlocks                 = ep->max_per_stage_iubs;
            p->maxPerStageDescriptorUpdateAfterBindInlineUniformBlocks  = ep->max_per_stage_iubs;
            p->maxDescriptorSetInlineUniformBlocks                      = ep->max_ds_iubs;
            p->maxDescriptorSetUpdateAfterBindInlineUniformBlocks       = ep->max_ds_iubs;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXEL_BUFFER_ALIGNMENT_PROPERTIES: {
            VkPhysicalDeviceTexelBufferAlignmentProperties *p = (VkPhysicalDeviceTexelBufferAlignmentProperties *)st;
            PNEXT_ZERO_KEEP_HDR(p);
            p->storageTexelBufferOffsetAlignmentBytes       = 16ull;
            p->storageTexelBufferOffsetSingleTexelAlignment = VK_TRUE;
            p->uniformTexelBufferOffsetAlignmentBytes       = 16ull;
            p->uniformTexelBufferOffsetSingleTexelAlignment = VK_TRUE;
            break;
        }
        default:
            pnext_fill_ext_props_node(st, caps, ep);
            break;
    }
}

void bs_vk_fe_pnext_fill_props(void *pNext,
                               const vk_ans_props_pkt_t *caps,
                               const vk_wire_ext_props_t *ep) {
    if (!pNext || !caps || !ep) return;
    uint32_t hops = 0u;
    for (VkBaseOutStructure *st = (VkBaseOutStructure *)pNext; st && hops < BS_VK_FE_PNEXT_MAX_HOPS; st = st->pNext, hops++) {
        pnext_fill_core_props_node(st, caps, ep);
    }
}

typedef struct pnext_core_feat_map {
    uint32_t offset;
    uint64_t bit;
} pnext_core_feat_map_t;

void bs_vk_fe_pnext_fill_core_feats(void *core_feats, const vk_ans_props_pkt_t *caps) {
    if (!core_feats) return;
    static constexpr pnext_core_feat_map_t kCoreFeatMap[] = {
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, robustBufferAccess),                      VK_FEAT_CORE_ROBUST_BUF           },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, largePoints),                             VK_FEAT_CORE_LARGE_POINTS         },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, wideLines),                               VK_FEAT_CORE_WIDE_LINES           },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, samplerAnisotropy),                       VK_FEAT_CORE_SAMPLER_ANISO        },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, fillModeNonSolid),                        VK_FEAT_CORE_FILL_NON_SOLID       },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, tessellationShader),                      VK_FEAT_CORE_TESSELLATION         },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, geometryShader),                          VK_FEAT_CORE_GEOMETRY_SHADER      },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, shaderTessellationAndGeometryPointSize),  VK_FEAT_CORE_TESS_GEOM_POINT_SIZE },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, fullDrawIndexUint32),                     VK_FEAT_CORE_FULL_DRAW_UINT32     },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, fragmentStoresAndAtomics),                VK_FEAT_CORE_FRAG_STORES_ATOMICS  },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, vertexPipelineStoresAndAtomics),          VK_FEAT_CORE_VERT_STORES_ATOMICS  },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, independentBlend),                        VK_FEAT_CORE_INDEPENDENT_BLEND    },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, dualSrcBlend),                            VK_FEAT_CORE_DUAL_SRC_BLEND       },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, logicOp),                                 VK_FEAT_CORE_LOGIC_OP             },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, drawIndirectFirstInstance),               VK_FEAT_CORE_DRAW_IND_FIRST_INST  },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, multiDrawIndirect),                       VK_FEAT_CORE_MULTI_DRAW_IND       },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, depthClamp),                              VK_FEAT_CORE_DEPTH_CLAMP          },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, depthBiasClamp),                          VK_FEAT_CORE_DEPTH_BIAS_CLAMP     },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, imageCubeArray),                          VK_FEAT_CORE_IMAGE_CUBE_ARRAY     },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, sampleRateShading),                       VK_FEAT_CORE_SAMPLE_RATE_SHADING  },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, textureCompressionBC),                    VK_FEAT_CORE_TEX_COMP_BC          },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, textureCompressionETC2),                  VK_FEAT_CORE_TEX_COMP_ETC2        },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, textureCompressionASTC_LDR),              VK_FEAT_CORE_TEX_COMP_ASTC_LDR    },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, shaderClipDistance),                      VK_FEAT_CORE_SHADER_CLIP_DIST     },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, shaderCullDistance),                      VK_FEAT_CORE_SHADER_CULL_DIST     },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, shaderUniformBufferArrayDynamicIndexing), VK_FEAT_CORE_DYN_IDX_UBO          },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, shaderSampledImageArrayDynamicIndexing),  VK_FEAT_CORE_DYN_IDX_SAMPLED_IMG  },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, shaderStorageBufferArrayDynamicIndexing), VK_FEAT_CORE_DYN_IDX_SSBO         },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, shaderStorageImageArrayDynamicIndexing),  VK_FEAT_CORE_DYN_IDX_STORAGE_IMG  },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, shaderImageGatherExtended),               VK_FEAT_CORE_IMAGE_GATHER_EXT     },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, shaderStorageImageExtendedFormats),       VK_FEAT_CORE_STORAGE_IMG_EXT_FMT  },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, shaderStorageImageReadWithoutFormat),     VK_FEAT_CORE_STORAGE_IMG_RD_NO_FMT},
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, shaderStorageImageWriteWithoutFormat),    VK_FEAT_CORE_STORAGE_IMG_WR_NO_FMT},
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, shaderInt16),                             VK_FEAT_CORE_SHADER_INT16         },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, shaderInt64),                             VK_FEAT_CORE_SHADER_INT64         },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, occlusionQueryPrecise),                   VK_FEAT_CORE_OCCLUSION_PRECISE    },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, pipelineStatisticsQuery),                 VK_FEAT_CORE_PIPELINE_STATISTICS  },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, depthBounds),                             VK_FEAT_CORE_DEPTH_BOUNDS         },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, inheritedQueries),                        VK_FEAT_CORE_INHERITED_QUERIES    },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, alphaToOne),                              VK_FEAT_CORE_ALPHA_TO_ONE         },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, variableMultisampleRate),                 VK_FEAT_CORE_VAR_MULTISAMPLE      },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, shaderResourceMinLod),                    VK_FEAT_CORE_SHADER_MIN_LOD       },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, multiViewport),                           VK_FEAT_CORE_MULTI_VIEWPORT       },
        { (uint32_t)offsetof(VkPhysicalDeviceFeatures, shaderFloat64),                           VK_FEAT_CORE_SHADER_FLOAT64       },
    };
    (void)bs_mem_zero(NULL, core_feats, sizeof(VkPhysicalDeviceFeatures));
    uint64_t fc = caps ? caps->feat_core : 0ull;
    uint8_t *base = (uint8_t *)core_feats;
    for (size_t i = 0u; i < sizeof(kCoreFeatMap) / sizeof(kCoreFeatMap[0]); i++) {
        VkBool32 v = (fc & kCoreFeatMap[i].bit) ? VK_TRUE : VK_FALSE;
        (void)bs_mem_copy(NULL, base + kCoreFeatMap[i].offset, sizeof(v), &v, sizeof(v));
    }
}

static void pnext_fill_v11_feats(VkPhysicalDeviceVulkan11Features *f, uint32_t m11) {
    PNEXT_ZERO_KEEP_HDR(f);
    VkBool32 b_s16 = (m11 & VK_FEAT_V11_STORAGE_16)   ? VK_TRUE : VK_FALSE;
    VkBool32 b_vp  = (m11 & VK_FEAT_V11_VAR_POINTERS) ? VK_TRUE : VK_FALSE;
    f->storageBuffer16BitAccess           = b_s16;
    f->uniformAndStorageBuffer16BitAccess = b_s16;
    f->storagePushConstant16              = b_s16;
    f->storageInputOutput16               = b_s16;
    f->multiview                          = (m11 & VK_FEAT_V11_MULTIVIEW)      ? VK_TRUE : VK_FALSE;
    f->multiviewGeometryShader            = (m11 & VK_FEAT_V11_MULTIVIEW_GS)   ? VK_TRUE : VK_FALSE;
    f->multiviewTessellationShader        = (m11 & VK_FEAT_V11_MULTIVIEW_TESS) ? VK_TRUE : VK_FALSE;
    f->variablePointersStorageBuffer      = b_vp;
    f->variablePointers                   = b_vp;
    f->samplerYcbcrConversion             = (m11 & VK_FEAT_V11_YCBCR)       ? VK_TRUE : VK_FALSE;
    f->shaderDrawParameters               = (m11 & VK_FEAT_V11_DRAW_PARAMS) ? VK_TRUE : VK_FALSE;
}

static void pnext_fill_v12_feats(VkPhysicalDeviceVulkan12Features *f, uint32_t m12) {
    PNEXT_ZERO_KEEP_HDR(f);
    VkBool32 b_di  = (m12 & VK_FEAT_V12_DESC_INDEXING)    ? VK_TRUE : VK_FALSE;
    VkBool32 b_s8  = (m12 & VK_FEAT_V12_STORAGE_8)        ? VK_TRUE : VK_FALSE;
    VkBool32 b_f16 = (m12 & VK_FEAT_V12_FLOAT16_INT8)     ? VK_TRUE : VK_FALSE;
    VkBool32 b_vmm = (m12 & VK_FEAT_V12_VULKAN_MEM_MODEL) ? VK_TRUE : VK_FALSE;
    f->samplerMirrorClampToEdge  = (m12 & VK_FEAT_V12_MIRROR_CLAMP)   ? VK_TRUE : VK_FALSE;
    f->drawIndirectCount         = (m12 & VK_FEAT_V12_DRAW_IND_COUNT) ? VK_TRUE : VK_FALSE;
    f->samplerFilterMinmax       = (m12 & VK_FEAT_V12_SAMPLER_MINMAX) ? VK_TRUE : VK_FALSE;
    f->storageBuffer8BitAccess   = b_s8;
    f->uniformAndStorageBuffer8BitAccess = b_s8;
    f->storagePushConstant8      = b_s8;
    f->shaderFloat16             = b_f16;
    f->shaderInt8                = b_f16;
    f->descriptorIndexing                                   = b_di;
    f->shaderInputAttachmentArrayDynamicIndexing            = b_di;
    f->shaderUniformTexelBufferArrayDynamicIndexing         = b_di;
    f->shaderStorageTexelBufferArrayDynamicIndexing         = b_di;
    f->shaderUniformBufferArrayNonUniformIndexing           = b_di;
    f->shaderSampledImageArrayNonUniformIndexing            = b_di;
    f->shaderStorageBufferArrayNonUniformIndexing           = b_di;
    f->shaderStorageImageArrayNonUniformIndexing            = b_di;
    f->shaderInputAttachmentArrayNonUniformIndexing         = b_di;
    f->shaderUniformTexelBufferArrayNonUniformIndexing      = b_di;
    f->shaderStorageTexelBufferArrayNonUniformIndexing      = b_di;
    f->descriptorBindingUniformBufferUpdateAfterBind        = b_di;
    f->descriptorBindingSampledImageUpdateAfterBind         = b_di;
    f->descriptorBindingStorageImageUpdateAfterBind         = b_di;
    f->descriptorBindingStorageBufferUpdateAfterBind        = b_di;
    f->descriptorBindingUniformTexelBufferUpdateAfterBind   = b_di;
    f->descriptorBindingStorageTexelBufferUpdateAfterBind   = b_di;
    f->descriptorBindingUpdateUnusedWhilePending            = b_di;
    f->descriptorBindingPartiallyBound                      = b_di;
    f->descriptorBindingVariableDescriptorCount             = b_di;
    f->runtimeDescriptorArray                               = b_di;
    f->scalarBlockLayout         = (m12 & VK_FEAT_V12_SCALAR_BLOCK_LAYOUT) ? VK_TRUE : VK_FALSE;
    f->imagelessFramebuffer      = (m12 & VK_FEAT_V12_IMAGELESS_FB)        ? VK_TRUE : VK_FALSE;
    f->uniformBufferStandardLayout = (m12 & VK_FEAT_V12_UBO_STD_LAYOUT)    ? VK_TRUE : VK_FALSE;
    f->shaderSubgroupExtendedTypes = (m12 & VK_FEAT_V12_SUBGROUP_EXT_TYPES) ? VK_TRUE : VK_FALSE;
    f->separateDepthStencilLayouts = (m12 & VK_FEAT_V12_SEP_DS_LAYOUTS)    ? VK_TRUE : VK_FALSE;
    f->hostQueryReset            = (m12 & VK_FEAT_V12_HOST_QUERY_RESET)    ? VK_TRUE : VK_FALSE;
    f->timelineSemaphore         = (m12 & VK_FEAT_V12_TIMELINE_SEMAPHORE)  ? VK_TRUE : VK_FALSE;
    f->bufferDeviceAddress              = (m12 & VK_FEAT_V12_BUFFER_DEVICE_ADDR) ? VK_TRUE : VK_FALSE;
    f->bufferDeviceAddressCaptureReplay = (m12 & VK_FEAT_V12_BDA_CAPTURE_REPLAY) ? VK_TRUE : VK_FALSE;
    f->vulkanMemoryModel                             = b_vmm;
    f->vulkanMemoryModelDeviceScope                  = b_vmm;
    f->vulkanMemoryModelAvailabilityVisibilityChains = b_vmm;
    f->subgroupBroadcastDynamicId = (m12 & VK_FEAT_V12_SUBGROUP_BCAST_DYN) ? VK_TRUE : VK_FALSE;
    VkBool32 b_vpl = (m12 & VK_FEAT_V12_SHADER_OUT_VP_LAYER) ? VK_TRUE : VK_FALSE;
    f->shaderOutputViewportIndex = b_vpl;
    f->shaderOutputLayer         = b_vpl;
}

static void pnext_fill_v13_feats(VkPhysicalDeviceVulkan13Features *f, uint32_t m13) {
    PNEXT_ZERO_KEEP_HDR(f);
    VkBool32 b_iub = (m13 & VK_FEAT_V13_INLINE_UNIFORM_BLOCK) ? VK_TRUE : VK_FALSE;
    VkBool32 b_sgc = (m13 & VK_FEAT_V13_SUBGROUP_SIZE_CTRL)   ? VK_TRUE : VK_FALSE;
    f->robustImageAccess                                   = (m13 & VK_FEAT_V13_ROBUST_IMAGE_ACCESS)  ? VK_TRUE : VK_FALSE;
    f->inlineUniformBlock                                  = b_iub;
    f->descriptorBindingInlineUniformBlockUpdateAfterBind  = b_iub;
    f->pipelineCreationCacheControl                        = (m13 & VK_FEAT_V13_PIPE_CACHE_CONTROL)   ? VK_TRUE : VK_FALSE;
    f->privateData                                         = (m13 & VK_FEAT_V13_PRIVATE_DATA)         ? VK_TRUE : VK_FALSE;
    f->shaderDemoteToHelperInvocation                      = (m13 & VK_FEAT_V13_DEMOTE_HELPER)        ? VK_TRUE : VK_FALSE;
    f->shaderTerminateInvocation                           = (m13 & VK_FEAT_V13_TERMINATE_INVOCATION) ? VK_TRUE : VK_FALSE;
    f->subgroupSizeControl                                 = b_sgc;
    f->computeFullSubgroups                                = b_sgc;
    f->synchronization2                                    = (m13 & VK_FEAT_V13_SYNC2)                ? VK_TRUE : VK_FALSE;
    f->shaderZeroInitializeWorkgroupMemory                 = (m13 & VK_FEAT_V13_ZERO_INIT_WG_MEM)     ? VK_TRUE : VK_FALSE;
    f->dynamicRendering                                    = (m13 & VK_FEAT_V13_DYNAMIC_RENDERING)    ? VK_TRUE : VK_FALSE;
    f->shaderIntegerDotProduct                             = (m13 & VK_FEAT_V13_INT_DOT_PRODUCT)      ? VK_TRUE : VK_FALSE;
    f->maintenance4                                        = (m13 & VK_FEAT_V13_MAINTENANCE4)         ? VK_TRUE : VK_FALSE;
    f->textureCompressionASTC_HDR                          = (m13 & VK_FEAT_V13_TEX_COMP_ASTC_HDR)    ? VK_TRUE : VK_FALSE;
}

static void pnext_fill_v14_feats(VkPhysicalDeviceVulkan14Features *f, uint32_t m14) {
    PNEXT_ZERO_KEEP_HDR(f);
    VkBool32 b_sgr = (m14 & VK_FEAT_V14_SUBGROUP_ROTATE) ? VK_TRUE : VK_FALSE;
    VkBool32 b_lr  = (m14 & VK_FEAT_V14_LINE_RASTER)     ? VK_TRUE : VK_FALSE;
    VkBool32 b_vad = (m14 & VK_FEAT_V14_VTX_ATTR_DIVISOR) ? VK_TRUE : VK_FALSE;
    f->globalPriorityQuery                    = (m14 & VK_FEAT_V14_GLOBAL_PRIO_QUERY)      ? VK_TRUE : VK_FALSE;
    f->shaderSubgroupRotate                   = b_sgr;
    f->shaderSubgroupRotateClustered          = b_sgr;
    f->shaderFloatControls2                   = (m14 & VK_FEAT_V14_FLOAT_CONTROLS2)        ? VK_TRUE : VK_FALSE;
    f->shaderExpectAssume                     = (m14 & VK_FEAT_V14_EXPECT_ASSUME)          ? VK_TRUE : VK_FALSE;
    f->rectangularLines                       = b_lr;
    f->bresenhamLines                         = b_lr;
    f->vertexAttributeInstanceRateDivisor     = b_vad;
    f->vertexAttributeInstanceRateZeroDivisor = b_vad;
    f->indexTypeUint8                         = (m14 & VK_FEAT_V14_INDEX_TYPE_UINT8)       ? VK_TRUE : VK_FALSE;
    f->dynamicRenderingLocalRead              = (m14 & VK_FEAT_V14_DYN_RENDER_LOCAL_READ)  ? VK_TRUE : VK_FALSE;
    f->maintenance5                           = (m14 & VK_FEAT_V14_MAINTENANCE5)           ? VK_TRUE : VK_FALSE;
    f->maintenance6                           = (m14 & VK_FEAT_V14_MAINTENANCE6)           ? VK_TRUE : VK_FALSE;
    f->pipelineRobustness                     = (m14 & VK_FEAT_V14_PIPE_ROBUSTNESS)        ? VK_TRUE : VK_FALSE;
    f->hostImageCopy                          = (m14 & VK_FEAT_V14_HOST_IMAGE_COPY)        ? VK_TRUE : VK_FALSE;
    f->pushDescriptor                         = (m14 & VK_FEAT_V14_PUSH_DESCRIPTOR)        ? VK_TRUE : VK_FALSE;
}

static void pnext_fill_desc_idx_feats(VkPhysicalDeviceDescriptorIndexingFeatures *f, uint32_t m12) {
    PNEXT_ZERO_KEEP_HDR(f);
    VkBool32 b = (m12 & VK_FEAT_V12_DESC_INDEXING) ? VK_TRUE : VK_FALSE;
    f->shaderInputAttachmentArrayDynamicIndexing          = b;
    f->shaderUniformTexelBufferArrayDynamicIndexing       = b;
    f->shaderStorageTexelBufferArrayDynamicIndexing       = b;
    f->shaderUniformBufferArrayNonUniformIndexing         = b;
    f->shaderSampledImageArrayNonUniformIndexing          = b;
    f->shaderStorageBufferArrayNonUniformIndexing         = b;
    f->shaderStorageImageArrayNonUniformIndexing          = b;
    f->shaderInputAttachmentArrayNonUniformIndexing       = b;
    f->shaderUniformTexelBufferArrayNonUniformIndexing    = b;
    f->shaderStorageTexelBufferArrayNonUniformIndexing    = b;
    f->descriptorBindingUniformBufferUpdateAfterBind      = b;
    f->descriptorBindingSampledImageUpdateAfterBind       = b;
    f->descriptorBindingStorageImageUpdateAfterBind       = b;
    f->descriptorBindingStorageBufferUpdateAfterBind      = b;
    f->descriptorBindingUniformTexelBufferUpdateAfterBind = b;
    f->descriptorBindingStorageTexelBufferUpdateAfterBind = b;
    f->descriptorBindingUpdateUnusedWhilePending          = b;
    f->descriptorBindingPartiallyBound                    = b;
    f->descriptorBindingVariableDescriptorCount           = b;
    f->runtimeDescriptorArray                             = b;
}

#define PNEXT_FEAT1(T, fld, mask, bit)                                        \
    do {                                                                      \
        T *_f = (T *)st;                                                      \
        PNEXT_ZERO_KEEP_HDR(_f);                                              \
        _f->fld = ((mask) & (bit)) ? VK_TRUE : VK_FALSE;                      \
    } while (0)

#define PNEXT_FEAT2(T, fld1, fld2, mask, bit)                                 \
    do {                                                                      \
        T *_f = (T *)st;                                                      \
        PNEXT_ZERO_KEEP_HDR(_f);                                              \
        VkBool32 _b = ((mask) & (bit)) ? VK_TRUE : VK_FALSE;                  \
        _f->fld1 = _b;                                                        \
        _f->fld2 = _b;                                                        \
    } while (0)

static int pnext_fill_ext_feats_a(VkBaseOutStructure *st, uint32_t m11, uint32_t m12) {
    switch (st->sType) {
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES: {
            VkPhysicalDevice16BitStorageFeatures *f = (VkPhysicalDevice16BitStorageFeatures *)st;
            PNEXT_ZERO_KEEP_HDR(f);
            VkBool32 b = (m11 & VK_FEAT_V11_STORAGE_16) ? VK_TRUE : VK_FALSE;
            f->storageBuffer16BitAccess = b; f->uniformAndStorageBuffer16BitAccess = b;
            f->storagePushConstant16 = b; f->storageInputOutput16 = b;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES: {
            VkPhysicalDevice8BitStorageFeatures *f = (VkPhysicalDevice8BitStorageFeatures *)st;
            PNEXT_ZERO_KEEP_HDR(f);
            VkBool32 b = (m12 & VK_FEAT_V12_STORAGE_8) ? VK_TRUE : VK_FALSE;
            f->storageBuffer8BitAccess = b; f->uniformAndStorageBuffer8BitAccess = b;
            f->storagePushConstant8 = b;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES:
            PNEXT_ZERO_KEEP_HDR((VkPhysicalDeviceProtectedMemoryFeatures *)st);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES: {
            VkPhysicalDeviceMultiviewFeatures *f = (VkPhysicalDeviceMultiviewFeatures *)st;
            PNEXT_ZERO_KEEP_HDR(f);
            f->multiview                   = (m11 & VK_FEAT_V11_MULTIVIEW)      ? VK_TRUE : VK_FALSE;
            f->multiviewGeometryShader     = (m11 & VK_FEAT_V11_MULTIVIEW_GS)   ? VK_TRUE : VK_FALSE;
            f->multiviewTessellationShader = (m11 & VK_FEAT_V11_MULTIVIEW_TESS) ? VK_TRUE : VK_FALSE;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES:
            PNEXT_FEAT2(VkPhysicalDeviceVariablePointersFeatures, variablePointersStorageBuffer, variablePointers, m11, VK_FEAT_V11_VAR_POINTERS);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceSamplerYcbcrConversionFeatures, samplerYcbcrConversion, m11, VK_FEAT_V11_YCBCR);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceShaderDrawParametersFeatures, shaderDrawParameters, m11, VK_FEAT_V11_DRAW_PARAMS);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES:
            PNEXT_FEAT2(VkPhysicalDeviceShaderFloat16Int8Features, shaderFloat16, shaderInt8, m12, VK_FEAT_V12_FLOAT16_INT8);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceScalarBlockLayoutFeatures, scalarBlockLayout, m12, VK_FEAT_V12_SCALAR_BLOCK_LAYOUT);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGELESS_FRAMEBUFFER_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceImagelessFramebufferFeatures, imagelessFramebuffer, m12, VK_FEAT_V12_IMAGELESS_FB);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFORM_BUFFER_STANDARD_LAYOUT_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceUniformBufferStandardLayoutFeatures, uniformBufferStandardLayout, m12, VK_FEAT_V12_UBO_STD_LAYOUT);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_EXTENDED_TYPES_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceShaderSubgroupExtendedTypesFeatures, shaderSubgroupExtendedTypes, m12, VK_FEAT_V12_SUBGROUP_EXT_TYPES);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SEPARATE_DEPTH_STENCIL_LAYOUTS_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceSeparateDepthStencilLayoutsFeatures, separateDepthStencilLayouts, m12, VK_FEAT_V12_SEP_DS_LAYOUTS);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceHostQueryResetFeatures, hostQueryReset, m12, VK_FEAT_V12_HOST_QUERY_RESET);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceTimelineSemaphoreFeatures, timelineSemaphore, m12, VK_FEAT_V12_TIMELINE_SEMAPHORE);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES: {
            VkPhysicalDeviceBufferDeviceAddressFeatures *f = (VkPhysicalDeviceBufferDeviceAddressFeatures *)st;
            PNEXT_ZERO_KEEP_HDR(f);
            f->bufferDeviceAddress              = (m12 & VK_FEAT_V12_BUFFER_DEVICE_ADDR) ? VK_TRUE : VK_FALSE;
            f->bufferDeviceAddressCaptureReplay = (m12 & VK_FEAT_V12_BDA_CAPTURE_REPLAY) ? VK_TRUE : VK_FALSE;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_EXT: {
            VkPhysicalDeviceBufferDeviceAddressFeaturesEXT *f = (VkPhysicalDeviceBufferDeviceAddressFeaturesEXT *)st;
            PNEXT_ZERO_KEEP_HDR(f);
            f->bufferDeviceAddress              = (m12 & VK_FEAT_V12_BUFFER_DEVICE_ADDR) ? VK_TRUE : VK_FALSE;
            f->bufferDeviceAddressCaptureReplay = (m12 & VK_FEAT_V12_BDA_CAPTURE_REPLAY) ? VK_TRUE : VK_FALSE;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES: {
            VkPhysicalDeviceVulkanMemoryModelFeatures *f = (VkPhysicalDeviceVulkanMemoryModelFeatures *)st;
            PNEXT_ZERO_KEEP_HDR(f);
            VkBool32 b = (m12 & VK_FEAT_V12_VULKAN_MEM_MODEL) ? VK_TRUE : VK_FALSE;
            f->vulkanMemoryModel = b; f->vulkanMemoryModelDeviceScope = b;
            f->vulkanMemoryModelAvailabilityVisibilityChains = b;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_INT64_FEATURES: {
            VkPhysicalDeviceShaderAtomicInt64Features *f = (VkPhysicalDeviceShaderAtomicInt64Features *)st;
            PNEXT_ZERO_KEEP_HDR(f);
            break;
        }
        default: return 0;
    }
    return 1;
}

static int pnext_fill_ext_feats_b(VkBaseOutStructure *st, uint32_t m13) {
    switch (st->sType) {
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INLINE_UNIFORM_BLOCK_FEATURES:
            PNEXT_FEAT2(VkPhysicalDeviceInlineUniformBlockFeatures, inlineUniformBlock, descriptorBindingInlineUniformBlockUpdateAfterBind, m13, VK_FEAT_V13_INLINE_UNIFORM_BLOCK);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES:
            PNEXT_FEAT1(VkPhysicalDevicePipelineCreationCacheControlFeatures, pipelineCreationCacheControl, m13, VK_FEAT_V13_PIPE_CACHE_CONTROL);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIVATE_DATA_FEATURES:
            PNEXT_FEAT1(VkPhysicalDevicePrivateDataFeatures, privateData, m13, VK_FEAT_V13_PRIVATE_DATA);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DEMOTE_TO_HELPER_INVOCATION_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceShaderDemoteToHelperInvocationFeatures, shaderDemoteToHelperInvocation, m13, VK_FEAT_V13_DEMOTE_HELPER);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_TERMINATE_INVOCATION_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceShaderTerminateInvocationFeatures, shaderTerminateInvocation, m13, VK_FEAT_V13_TERMINATE_INVOCATION);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES:
            PNEXT_FEAT2(VkPhysicalDeviceSubgroupSizeControlFeatures, subgroupSizeControl, computeFullSubgroups, m13, VK_FEAT_V13_SUBGROUP_SIZE_CTRL);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceSynchronization2Features, synchronization2, m13, VK_FEAT_V13_SYNC2);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ZERO_INITIALIZE_WORKGROUP_MEMORY_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceZeroInitializeWorkgroupMemoryFeatures, shaderZeroInitializeWorkgroupMemory, m13, VK_FEAT_V13_ZERO_INIT_WG_MEM);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceDynamicRenderingFeatures, dynamicRendering, m13, VK_FEAT_V13_DYNAMIC_RENDERING);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_INTEGER_DOT_PRODUCT_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceShaderIntegerDotProductFeatures, shaderIntegerDotProduct, m13, VK_FEAT_V13_INT_DOT_PRODUCT);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceMaintenance4Features, maintenance4, m13, VK_FEAT_V13_MAINTENANCE4);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXTURE_COMPRESSION_ASTC_HDR_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceTextureCompressionASTCHDRFeatures, textureCompressionASTC_HDR, m13, VK_FEAT_V13_TEX_COMP_ASTC_HDR);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT:
            PNEXT_FEAT1(VkPhysicalDeviceExtendedDynamicStateFeaturesEXT, extendedDynamicState, m13, VK_FEAT_V13_EXT_DYN_STATE);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT:
            PNEXT_FEAT1(VkPhysicalDeviceExtendedDynamicState2FeaturesEXT, extendedDynamicState2, m13, VK_FEAT_V13_EXT_DYN_STATE_2);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXEL_BUFFER_ALIGNMENT_FEATURES_EXT:
            PNEXT_FEAT1(VkPhysicalDeviceTexelBufferAlignmentFeaturesEXT, texelBufferAlignment, m13, VK_FEAT_V13_TEXEL_BUF_ALIGN);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_ROBUSTNESS_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceImageRobustnessFeatures, robustImageAccess, m13, VK_FEAT_V13_ROBUST_IMAGE_ACCESS);
            break;
        default: return 0;
    }
    return 1;
}

static void pnext_fill_atomic_float_feats(VkPhysicalDeviceShaderAtomicFloatFeaturesEXT *f, uint32_t m14) {
    PNEXT_ZERO_KEEP_HDR(f);
    VkBool32 b32 = (m14 & VK_FEAT_V14_ATOMIC_FLOAT_F32) ? VK_TRUE : VK_FALSE;
    f->shaderBufferFloat32Atomics   = b32;
    f->shaderBufferFloat32AtomicAdd = b32;
    f->shaderSharedFloat32Atomics   = b32;
    f->shaderSharedFloat32AtomicAdd = b32;
}

static void pnext_fill_atomic_float2_feats(VkPhysicalDeviceShaderAtomicFloat2FeaturesEXT *f, uint32_t m14) {
    PNEXT_ZERO_KEEP_HDR(f);
    VkBool32 b32 = (m14 & VK_FEAT_V14_ATOMIC_FLOAT2_F32) ? VK_TRUE : VK_FALSE;
    VkBool32 b16 = (m14 & VK_FEAT_V14_ATOMIC_FLOAT2_F16) ? VK_TRUE : VK_FALSE;
    f->shaderBufferFloat16Atomics      = b16;
    f->shaderBufferFloat16AtomicAdd    = b16;
    f->shaderBufferFloat16AtomicMinMax = b16;
    f->shaderBufferFloat32AtomicMinMax = b32;
    f->shaderSharedFloat16Atomics      = b16;
    f->shaderSharedFloat16AtomicAdd    = b16;
    f->shaderSharedFloat16AtomicMinMax = b16;
    f->shaderSharedFloat32AtomicMinMax = b32;
}

static void pnext_fill_ext_feats_c(VkBaseOutStructure *st, uint32_t m14, uint32_t mext) {
    switch (st->sType) {
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GLOBAL_PRIORITY_QUERY_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceGlobalPriorityQueryFeatures, globalPriorityQuery, m14, VK_FEAT_V14_GLOBAL_PRIO_QUERY);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_ROTATE_FEATURES:
            PNEXT_FEAT2(VkPhysicalDeviceShaderSubgroupRotateFeatures, shaderSubgroupRotate, shaderSubgroupRotateClustered, m14, VK_FEAT_V14_SUBGROUP_ROTATE);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT_CONTROLS_2_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceShaderFloatControls2Features, shaderFloatControls2, m14, VK_FEAT_V14_FLOAT_CONTROLS2);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_EXPECT_ASSUME_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceShaderExpectAssumeFeatures, shaderExpectAssume, m14, VK_FEAT_V14_EXPECT_ASSUME);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES:
            PNEXT_FEAT2(VkPhysicalDeviceLineRasterizationFeatures, rectangularLines, bresenhamLines, m14, VK_FEAT_V14_LINE_RASTER);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES:
            PNEXT_FEAT2(VkPhysicalDeviceVertexAttributeDivisorFeatures, vertexAttributeInstanceRateDivisor, vertexAttributeInstanceRateZeroDivisor, m14, VK_FEAT_V14_VTX_ATTR_DIVISOR);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INDEX_TYPE_UINT8_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceIndexTypeUint8Features, indexTypeUint8, m14, VK_FEAT_V14_INDEX_TYPE_UINT8);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceDynamicRenderingLocalReadFeatures, dynamicRenderingLocalRead, m14, VK_FEAT_V14_DYN_RENDER_LOCAL_READ);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceMaintenance5Features, maintenance5, m14, VK_FEAT_V14_MAINTENANCE5);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_6_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceMaintenance6Features, maintenance6, m14, VK_FEAT_V14_MAINTENANCE6);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_ROBUSTNESS_FEATURES:
            PNEXT_FEAT1(VkPhysicalDevicePipelineRobustnessFeatures, pipelineRobustness, m14, VK_FEAT_V14_PIPE_ROBUSTNESS);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_FEATURES:
            PNEXT_FEAT1(VkPhysicalDeviceHostImageCopyFeatures, hostImageCopy, m14, VK_FEAT_V14_HOST_IMAGE_COPY);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR:
            PNEXT_FEAT2(VkPhysicalDeviceAccelerationStructureFeaturesKHR, accelerationStructure, descriptorBindingAccelerationStructureUpdateAfterBind, m14, VK_FEAT_V14_RAY_TRACING);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR:
            PNEXT_FEAT1(VkPhysicalDeviceRayQueryFeaturesKHR, rayQuery, m14, VK_FEAT_V14_RAY_TRACING);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR: {
            VkPhysicalDeviceRayTracingPipelineFeaturesKHR *f = (VkPhysicalDeviceRayTracingPipelineFeaturesKHR *)st;
            PNEXT_ZERO_KEEP_HDR(f);
            VkBool32 ok = (m14 & VK_FEAT_V14_RAY_TRACING_PIPE) ? VK_TRUE : VK_FALSE;
            f->rayTracingPipeline                  = ok;
            f->rayTracingPipelineTraceRaysIndirect = ok;
            f->rayTraversalPrimitiveCulling        = ok;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_MAINTENANCE_1_FEATURES_KHR:
            PNEXT_FEAT2(VkPhysicalDeviceRayTracingMaintenance1FeaturesKHR, rayTracingMaintenance1, rayTracingPipelineTraceRaysIndirect2, m14, VK_FEAT_V14_RAY_TRACING_MAINT1);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_POSITION_FETCH_FEATURES_KHR:
            PNEXT_FEAT1(VkPhysicalDeviceRayTracingPositionFetchFeaturesKHR, rayTracingPositionFetch, m14, VK_FEAT_V14_RAY_TRACING_POS_FETCH);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT:
            PNEXT_FEAT2(VkPhysicalDeviceMeshShaderFeaturesEXT, taskShader, meshShader, m14, VK_FEAT_V14_MESH_SHADER);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_VIEW_MIN_LOD_FEATURES_EXT:
            PNEXT_FEAT1(VkPhysicalDeviceImageViewMinLodFeaturesEXT, minLod, m14, VK_FEAT_V14_IMAGE_VIEW_MIN_LOD);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_FEATURES_EXT:
            PNEXT_FEAT1(VkPhysicalDeviceDynamicRenderingUnusedAttachmentsFeaturesEXT, dynamicRenderingUnusedAttachments, m14, VK_FEAT_V14_DYN_RENDER_UNUSED_ATT);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT:
            pnext_fill_atomic_float_feats((VkPhysicalDeviceShaderAtomicFloatFeaturesEXT *)st, m14);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_2_FEATURES_EXT:
            pnext_fill_atomic_float2_feats((VkPhysicalDeviceShaderAtomicFloat2FeaturesEXT *)st, m14);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT:
            PNEXT_FEAT1(VkPhysicalDeviceDepthClipEnableFeaturesEXT, depthClipEnable, m14, VK_FEAT_V14_DEPTH_CLIP_ENABLE);
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT: {
            VkPhysicalDeviceRobustness2FeaturesEXT *f = (VkPhysicalDeviceRobustness2FeaturesEXT *)st;
            PNEXT_ZERO_KEEP_HDR(f);
            f->robustBufferAccess2 = (m14  & VK_FEAT_V14_ROBUSTNESS2_BUF) ? VK_TRUE : VK_FALSE;
            f->robustImageAccess2  = (mext & VK_FEAT_EXT_ROBUSTNESS2_IMG) ? VK_TRUE : VK_FALSE;
            f->nullDescriptor      = (m14  & VK_FEAT_V14_NULL_DESCRIPTOR) ? VK_TRUE : VK_FALSE;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT: {
            VkPhysicalDeviceTransformFeedbackFeaturesEXT *f = (VkPhysicalDeviceTransformFeedbackFeaturesEXT *)st;
            PNEXT_ZERO_KEEP_HDR(f);
            f->transformFeedback = (m14 & VK_FEAT_V14_TRANSFORM_FEEDBACK) ? VK_TRUE : VK_FALSE;
            f->geometryStreams   = (m14 & VK_FEAT_V14_GEOMETRY_STREAMS) ? VK_TRUE : VK_FALSE;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT:
            PNEXT_FEAT1(VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT, mutableDescriptorType, m14, VK_FEAT_V14_MUTABLE_DESC_TYPE);
            break;
        default: break;
    }
}

void bs_vk_fe_pnext_fill_feats(void *pNext, const vk_ans_props_pkt_t *caps) {
    if (!pNext || !caps) return;
    uint32_t m11 = caps->feat_v11, m12 = caps->feat_v12;
    uint32_t m13 = caps->feat_v13, m14 = caps->feat_v14;
    uint32_t hops = 0u;
    for (VkBaseOutStructure *st = (VkBaseOutStructure *)pNext; st && hops < BS_VK_FE_PNEXT_MAX_HOPS; st = st->pNext, hops++) {
        switch (st->sType) {
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES:
                pnext_fill_v11_feats((VkPhysicalDeviceVulkan11Features *)st, m11);
                break;
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES:
                pnext_fill_v12_feats((VkPhysicalDeviceVulkan12Features *)st, m12);
                break;
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES:
                pnext_fill_v13_feats((VkPhysicalDeviceVulkan13Features *)st, m13);
                break;
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES:
                pnext_fill_v14_feats((VkPhysicalDeviceVulkan14Features *)st, m14);
                break;
            case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES:
                pnext_fill_desc_idx_feats((VkPhysicalDeviceDescriptorIndexingFeatures *)st, m12);
                break;
        default:
            if (!pnext_fill_ext_feats_a(st, m11, m12) && !pnext_fill_ext_feats_b(st, m13)) {
                pnext_fill_ext_feats_c(st, m14, caps->feat_ext);
            }
            break;
        }
    }
}

/* Single owning feature-struct descriptor list: (sType, struct type, LAST VkBool32 member).
 * Each struct's feature count derives from offsetof(LAST) rather than sizeof(), because sizeof()
 * includes trailing alignment padding (odd VkBool32 counts after the 8-byte pNext) that is not a
 * feature field and that applications are never required to zero. */
#define PNEXT_FEAT_LIST(X) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,                         VkPhysicalDeviceVulkan11Features, shaderDrawParameters) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,                         VkPhysicalDeviceVulkan12Features, subgroupBroadcastDynamicId) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,                         VkPhysicalDeviceVulkan13Features, maintenance4) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES,                         VkPhysicalDeviceVulkan14Features, pushDescriptor) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES,                VkPhysicalDeviceDescriptorIndexingFeatures, runtimeDescriptorArray) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES,                      VkPhysicalDevice16BitStorageFeatures, storageInputOutput16) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES,                       VkPhysicalDevice8BitStorageFeatures, storagePushConstant8) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES,                   VkPhysicalDeviceProtectedMemoryFeatures, protectedMemory) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES,                          VkPhysicalDeviceMultiviewFeatures, multiviewTessellationShader) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES,                  VkPhysicalDeviceVariablePointersFeatures, variablePointers) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES,           VkPhysicalDeviceSamplerYcbcrConversionFeatures, samplerYcbcrConversion) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES,             VkPhysicalDeviceShaderDrawParametersFeatures, shaderDrawParameters) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES,                VkPhysicalDeviceShaderFloat16Int8Features, shaderInt8) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES,                VkPhysicalDeviceScalarBlockLayoutFeatures, scalarBlockLayout) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGELESS_FRAMEBUFFER_FEATURES,              VkPhysicalDeviceImagelessFramebufferFeatures, imagelessFramebuffer) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFORM_BUFFER_STANDARD_LAYOUT_FEATURES,     VkPhysicalDeviceUniformBufferStandardLayoutFeatures, uniformBufferStandardLayout) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_EXTENDED_TYPES_FEATURES,     VkPhysicalDeviceShaderSubgroupExtendedTypesFeatures, shaderSubgroupExtendedTypes) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SEPARATE_DEPTH_STENCIL_LAYOUTS_FEATURES,     VkPhysicalDeviceSeparateDepthStencilLayoutsFeatures, separateDepthStencilLayouts) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES,                   VkPhysicalDeviceHostQueryResetFeatures, hostQueryReset) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES,                 VkPhysicalDeviceTimelineSemaphoreFeatures, timelineSemaphore) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES,              VkPhysicalDeviceBufferDeviceAddressFeatures, bufferDeviceAddressMultiDevice) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_EXT,          VkPhysicalDeviceBufferDeviceAddressFeaturesEXT, bufferDeviceAddressMultiDevice) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES,                VkPhysicalDeviceVulkanMemoryModelFeatures, vulkanMemoryModelAvailabilityVisibilityChains) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_INT64_FEATURES,                VkPhysicalDeviceShaderAtomicInt64Features, shaderSharedInt64Atomics) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXTURE_COMPRESSION_ASTC_HDR_FEATURES,       VkPhysicalDeviceTextureCompressionASTCHDRFeatures, textureCompressionASTC_HDR) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INLINE_UNIFORM_BLOCK_FEATURES,               VkPhysicalDeviceInlineUniformBlockFeatures, descriptorBindingInlineUniformBlockUpdateAfterBind) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES,    VkPhysicalDevicePipelineCreationCacheControlFeatures, pipelineCreationCacheControl) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIVATE_DATA_FEATURES,                       VkPhysicalDevicePrivateDataFeatures, privateData) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DEMOTE_TO_HELPER_INVOCATION_FEATURES, VkPhysicalDeviceShaderDemoteToHelperInvocationFeatures, shaderDemoteToHelperInvocation) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_TERMINATE_INVOCATION_FEATURES,        VkPhysicalDeviceShaderTerminateInvocationFeatures, shaderTerminateInvocation) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES,              VkPhysicalDeviceSubgroupSizeControlFeatures, computeFullSubgroups) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES,                  VkPhysicalDeviceSynchronization2Features, synchronization2) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ZERO_INITIALIZE_WORKGROUP_MEMORY_FEATURES,   VkPhysicalDeviceZeroInitializeWorkgroupMemoryFeatures, shaderZeroInitializeWorkgroupMemory) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES,                  VkPhysicalDeviceDynamicRenderingFeatures, dynamicRendering) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_INTEGER_DOT_PRODUCT_FEATURES,         VkPhysicalDeviceShaderIntegerDotProductFeatures, shaderIntegerDotProduct) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_FEATURES,                      VkPhysicalDeviceMaintenance4Features, maintenance4) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT,         VkPhysicalDeviceExtendedDynamicStateFeaturesEXT, extendedDynamicState) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT,       VkPhysicalDeviceExtendedDynamicState2FeaturesEXT, extendedDynamicState2PatchControlPoints) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXEL_BUFFER_ALIGNMENT_FEATURES_EXT,         VkPhysicalDeviceTexelBufferAlignmentFeaturesEXT, texelBufferAlignment) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_ROBUSTNESS_FEATURES,                   VkPhysicalDeviceImageRobustnessFeatures, robustImageAccess) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GLOBAL_PRIORITY_QUERY_FEATURES,              VkPhysicalDeviceGlobalPriorityQueryFeatures, globalPriorityQuery) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_ROTATE_FEATURES,             VkPhysicalDeviceShaderSubgroupRotateFeatures, shaderSubgroupRotateClustered) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT_CONTROLS_2_FEATURES,            VkPhysicalDeviceShaderFloatControls2Features, shaderFloatControls2) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_EXPECT_ASSUME_FEATURES,               VkPhysicalDeviceShaderExpectAssumeFeatures, shaderExpectAssume) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES,                 VkPhysicalDeviceLineRasterizationFeatures, stippledSmoothLines) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES,           VkPhysicalDeviceVertexAttributeDivisorFeatures, vertexAttributeInstanceRateZeroDivisor) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INDEX_TYPE_UINT8_FEATURES,                   VkPhysicalDeviceIndexTypeUint8Features, indexTypeUint8) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES,       VkPhysicalDeviceDynamicRenderingLocalReadFeatures, dynamicRenderingLocalRead) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES,                      VkPhysicalDeviceMaintenance5Features, maintenance5) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_6_FEATURES,                      VkPhysicalDeviceMaintenance6Features, maintenance6) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_ROBUSTNESS_FEATURES,                VkPhysicalDevicePipelineRobustnessFeatures, pipelineRobustness) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_FEATURES,                    VkPhysicalDeviceHostImageCopyFeatures, hostImageCopy) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR,         VkPhysicalDeviceAccelerationStructureFeaturesKHR, descriptorBindingAccelerationStructureUpdateAfterBind) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR,                      VkPhysicalDeviceRayQueryFeaturesKHR, rayQuery) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR,           VkPhysicalDeviceRayTracingPipelineFeaturesKHR, rayTraversalPrimitiveCulling) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_MAINTENANCE_1_FEATURES_KHR,      VkPhysicalDeviceRayTracingMaintenance1FeaturesKHR, rayTracingPipelineTraceRaysIndirect2) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_POSITION_FETCH_FEATURES_KHR,     VkPhysicalDeviceRayTracingPositionFetchFeaturesKHR, rayTracingPositionFetch) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT,                    VkPhysicalDeviceMeshShaderFeaturesEXT, meshShaderQueries) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_VIEW_MIN_LOD_FEATURES_EXT,             VkPhysicalDeviceImageViewMinLodFeaturesEXT, minLod) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_FEATURES_EXT, VkPhysicalDeviceDynamicRenderingUnusedAttachmentsFeaturesEXT, dynamicRenderingUnusedAttachments) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT,            VkPhysicalDeviceShaderAtomicFloatFeaturesEXT, sparseImageFloat32AtomicAdd) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_2_FEATURES_EXT,          VkPhysicalDeviceShaderAtomicFloat2FeaturesEXT, sparseImageFloat32AtomicMinMax) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT,              VkPhysicalDeviceDepthClipEnableFeaturesEXT, depthClipEnable) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT,                   VkPhysicalDeviceRobustness2FeaturesEXT, nullDescriptor) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT,             VkPhysicalDeviceTransformFeedbackFeaturesEXT, geometryStreams) \
    X(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT,        VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT, mutableDescriptorType)

#define PNEXT_FEAT_MAX_BYTES     512u
#define PNEXT_FEAT_FIELDS_END(T, LAST) (offsetof(T, LAST) + sizeof(VkBool32))

/* Compile-time guards: LAST must be the struct's final member (only alignment padding may follow),
 * and every struct must fit the validator's supported-feature scratch buffer. */
#define PNEXT_FEAT_GUARD(STYPE, T, LAST)                                                         \
    static_assert(sizeof(T) == ((PNEXT_FEAT_FIELDS_END(T, LAST) + alignof(T) - 1u) / alignof(T)) \
                                   * alignof(T),                                                 \
                  #T "." #LAST " is not the final member");                                      \
    static_assert(sizeof(T) <= PNEXT_FEAT_MAX_BYTES, #T " exceeds PNEXT_FEAT_MAX_BYTES");
PNEXT_FEAT_LIST(PNEXT_FEAT_GUARD)
#undef PNEXT_FEAT_GUARD

typedef struct pnext_feat_desc {
    VkStructureType sType;
    uint32_t        bool_count;
} pnext_feat_desc_t;

#define PNEXT_FEAT_DESC(STYPE, T, LAST)                                                          \
    { (STYPE), (uint32_t)((PNEXT_FEAT_FIELDS_END(T, LAST) - sizeof(VkBaseInStructure)) / sizeof(VkBool32)) },
static const pnext_feat_desc_t kPnextFeatDescs[] = {
    PNEXT_FEAT_LIST(PNEXT_FEAT_DESC)
};
#undef PNEXT_FEAT_DESC

static const pnext_feat_desc_t *pnext_find_feat_desc(VkStructureType st) {
    uint32_t n = (uint32_t)(sizeof(kPnextFeatDescs) / sizeof(kPnextFeatDescs[0]));
    for (uint32_t i = 0u; i < n; i++) {
        if (kPnextFeatDescs[i].sType == st) return &kPnextFeatDescs[i];
    }
    return NULL;
}

int bs_vk_fe_pnext_validate_feats(const void *pNext, const vk_ans_props_pkt_t *caps,
                                  bs_vk_fe_pnext_feat_fail_t *out_fail) {
    if (out_fail) { out_fail->sType = 0u; out_fail->field_idx = 0u; }
    if (!pNext || !caps) return 1;
    uint32_t hops = 0u;
    for (const VkBaseInStructure *st = (const VkBaseInStructure *)pNext; st && hops < BS_VK_FE_PNEXT_MAX_HOPS; st = st->pNext, hops++) {
        const pnext_feat_desc_t *desc = pnext_find_feat_desc(st->sType);
        if (!desc) continue;
        uint64_t supp_buf[PNEXT_FEAT_MAX_BYTES / sizeof(uint64_t)];
        (void)bs_mem_zero(NULL, supp_buf, sizeof(supp_buf));
        VkBaseOutStructure *sb = (VkBaseOutStructure *)supp_buf;
        sb->sType = st->sType;
        sb->pNext = NULL;
        bs_vk_fe_pnext_fill_feats(sb, caps);
        const VkBool32 *req  = (const VkBool32 *)((const uint8_t *)st + sizeof(VkBaseInStructure));
        const VkBool32 *supp = (const VkBool32 *)((const uint8_t *)sb + sizeof(VkBaseInStructure));
        for (uint32_t i = 0u; i < desc->bool_count; i++) {
            if (req[i] && !supp[i]) {
                if (out_fail) { out_fail->sType = (uint32_t)st->sType; out_fail->field_idx = i; }
                return 0;
            }
        }
    }
    return 1;
}
