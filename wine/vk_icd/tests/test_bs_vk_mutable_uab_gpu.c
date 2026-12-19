/*
 * Blacksmith/wine/vk_icd/tests/test_bs_vk_mutable_uab_gpu.c
 * Real-boundary Khronos Vulkan Loader + VK_LAYER_KHRONOS_validation +
 * MTL_DEBUG_LAYER=1 GPU regression suite for:
 *   - 1,000,000 UpdateAfterBind non-UBO descriptors (real GPU access at index 999,999)
 *   - VK_EXT_mutable_descriptor_type (aliased SSBO + texture2D runtime arrays at set 0 binding 0)
 *   - VK_DESCRIPTOR_POOL_CREATE_HOST_ONLY_BIT_EXT -> GPU heap vkCopyDescriptorSets
 *   - Parallel 4 MiB size table (.length() + robustBufferAccess2 OOB = 0)
 *   - Live UpdateAfterBind mutation (SAMPLED_IMAGE -> STORAGE_BUFFER, SSBO -> VK_NULL_HANDLE)
 */
#include <vulkan/vulkan.h>
#include "bs_bellows_mem_ops.h"
#include "shaders/mutable_uab_spv.h"
#include "vk_icd_nibbler_gate.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define K_HEAP_DESCS 1000000u
#define K_IDX_SSBO   999999u
#define K_IDX_OUT    999998u
#define K_IDX_TEX    500000u
#define K_IDX_SMP    777777u

typedef struct val_state {
    int unexpected_errors;
    int unexpected_warnings;
    int fails;
} val_state_t;

typedef struct pc_args {
    uint32_t ssbo_idx;
    uint32_t tex_idx;
    uint32_t smp_idx;
    uint32_t out_idx;
    uint32_t mode;
} pc_args_t;

typedef struct host_buf {
    VkBuffer       buf;
    VkDeviceMemory mem;
    void          *ptr;
} host_buf_t;

typedef struct gpu_img {
    VkImage        img;
    VkDeviceMemory mem;
    VkImageView    view;
} gpu_img_t;

#define CHECK(st, cond, fmt, ...) do {                                        \
    if (!(cond)) {                                                            \
        fprintf(stderr, "[FAIL] " fmt "\n", ##__VA_ARGS__);                   \
        (st)->fails++;                                                        \
    } else {                                                                  \
        printf("[PASS] " fmt "\n", ##__VA_ARGS__);                            \
    }                                                                         \
} while (0)

static VKAPI_ATTR VkBool32 VKAPI_CALL debug_cb(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT msg_type,
    const VkDebugUtilsMessengerCallbackDataEXT *data,
    void *user_data) {
    val_state_t *st = (val_state_t *)user_data;
    const char *id_name = (data && data->pMessageIdName) ? data->pMessageIdName : "(none)";
    const char *msg     = (data && data->pMessage) ? data->pMessage : "(null)";
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        fprintf(stderr, "  [VUID-ERROR] [%s] %s\n", id_name, msg);
        if (st) st->unexpected_errors++;
    } else if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) &&
               (msg_type & (VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                            VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT))) {
        fprintf(stderr, "  [VUID-WARN] [%s] %s\n", id_name, msg);
        if (st) st->unexpected_warnings++;
    }
    return VK_FALSE;
}

static VkResult create_validated_instance(val_state_t *st, VkInstance *out_inst,
                                          VkDebugUtilsMessengerEXT *out_msg) {
    const char *layers[] = { "VK_LAYER_KHRONOS_validation" };
    const char *exts[]   = { VK_EXT_DEBUG_UTILS_EXTENSION_NAME };

    VkDebugUtilsMessengerCreateInfoEXT dci;
    bs_mem_zero(NULL, &dci, sizeof(dci));
    dci.sType           = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    dci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
    dci.messageType     = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    dci.pfnUserCallback = debug_cb;
    dci.pUserData       = st;

    VkApplicationInfo app;
    bs_mem_zero(NULL, &app, sizeof(app));
    app.sType            = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "bs_vk_mutable_uab_gpu";
    app.pEngineName      = "Blacksmith";
    app.apiVersion       = VK_API_VERSION_1_4;

    VkInstanceCreateInfo ici;
    bs_mem_zero(NULL, &ici, sizeof(ici));
    ici.sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pNext                   = &dci;
    ici.pApplicationInfo        = &app;
    ici.enabledLayerCount       = 1u;
    ici.ppEnabledLayerNames     = layers;
    ici.enabledExtensionCount   = 1u;
    ici.ppEnabledExtensionNames = exts;

    VkResult r = vkCreateInstance(&ici, NULL, out_inst);
    if (r != VK_SUCCESS) return r;
    PFN_vkCreateDebugUtilsMessengerEXT p_create =
        (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(*out_inst, "vkCreateDebugUtilsMessengerEXT");
    return p_create ? p_create(*out_inst, &dci, NULL, out_msg) : VK_ERROR_EXTENSION_NOT_PRESENT;
}

static void destroy_validated_instance(VkInstance inst, VkDebugUtilsMessengerEXT msg) {
    if (!inst) return;
    if (msg != VK_NULL_HANDLE) {
        PFN_vkDestroyDebugUtilsMessengerEXT p_destroy =
            (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(inst, "vkDestroyDebugUtilsMessengerEXT");
        if (p_destroy) p_destroy(inst, msg, NULL);
    }
    vkDestroyInstance(inst, NULL);
}

static uint32_t find_mem_type(const VkPhysicalDeviceMemoryProperties *mp,
                              uint32_t bits, VkMemoryPropertyFlags req) {
    for (uint32_t i = 0u; i < mp->memoryTypeCount; i++) {
        if ((bits & (1u << i)) && ((mp->memoryTypes[i].propertyFlags & req) == req)) return i;
    }
    return UINT32_MAX;
}

static int alloc_host_buf(VkDevice dev, const VkPhysicalDeviceMemoryProperties *mp,
                          VkDeviceSize sz, VkBufferUsageFlags usage, host_buf_t *out) {
    bs_mem_zero(NULL, out, sizeof(*out));
    VkBufferCreateInfo bci;
    bs_mem_zero(NULL, &bci, sizeof(bci));
    bci.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size        = sz;
    bci.usage       = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(dev, &bci, NULL, &out->buf) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev, out->buf, &mr);
    uint32_t mt = find_mem_type(mp, mr.memoryTypeBits,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mt == UINT32_MAX) return 0;
    VkMemoryAllocateInfo mai;
    bs_mem_zero(NULL, &mai, sizeof(mai));
    mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize  = mr.size ? mr.size : sz;
    mai.memoryTypeIndex = mt;
    if (vkAllocateMemory(dev, &mai, NULL, &out->mem) != VK_SUCCESS) return 0;
    if (vkBindBufferMemory(dev, out->buf, out->mem, 0u) != VK_SUCCESS) return 0;
    return (vkMapMemory(dev, out->mem, 0u, sz, 0u, &out->ptr) == VK_SUCCESS) ? 1 : 0;
}

static void free_host_buf(VkDevice dev, host_buf_t *b) {
    if (!b) return;
    if (b->ptr && b->mem) vkUnmapMemory(dev, b->mem);
    if (b->buf) vkDestroyBuffer(dev, b->buf, NULL);
    if (b->mem) vkFreeMemory(dev, b->mem, NULL);
    bs_mem_zero(NULL, b, sizeof(*b));
}

static int create_solid_tex2d(VkDevice dev, VkQueue q, VkCommandBuffer cmd, VkFence fence,
                              const VkPhysicalDeviceMemoryProperties *mp,
                              uint8_t r, uint8_t g, uint8_t b, uint8_t a, gpu_img_t *out) {
    bs_mem_zero(NULL, out, sizeof(*out));
    VkImageCreateInfo ici;
    bs_mem_zero(NULL, &ici, sizeof(ici));
    ici.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType     = VK_IMAGE_TYPE_2D;
    ici.format        = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent        = (VkExtent3D){ 2u, 2u, 1u };
    ici.mipLevels     = 1u;
    ici.arrayLayers   = 1u;
    ici.samples       = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ici.usage         = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    ici.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(dev, &ici, NULL, &out->img) != VK_SUCCESS) return 0;

    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(dev, out->img, &mr);
    uint32_t mt = find_mem_type(mp, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mt == UINT32_MAX) mt = find_mem_type(mp, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    VkMemoryAllocateInfo mai;
    bs_mem_zero(NULL, &mai, sizeof(mai));
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = mt;
    if (vkAllocateMemory(dev, &mai, NULL, &out->mem) != VK_SUCCESS) return 0;
    if (vkBindImageMemory(dev, out->img, out->mem, 0u) != VK_SUCCESS) return 0;

    host_buf_t stg;
    if (!alloc_host_buf(dev, mp, 16u, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &stg)) return 0;
    uint8_t *px = (uint8_t *)stg.ptr;
    for (uint32_t i = 0u; i < 4u; i++) {
        px[i * 4u + 0u] = r; px[i * 4u + 1u] = g; px[i * 4u + 2u] = b; px[i * 4u + 3u] = a;
    }

    VkCommandBufferBeginInfo bi;
    bs_mem_zero(NULL, &bi, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkResetCommandBuffer(cmd, 0u);
    vkBeginCommandBuffer(cmd, &bi);

    VkImageMemoryBarrier b0;
    bs_mem_zero(NULL, &b0, sizeof(b0));
    b0.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b0.oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED;
    b0.newLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b0.dstAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
    b0.image               = out->img;
    b0.subresourceRange    = (VkImageSubresourceRange){ VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0u, 0u, NULL, 0u, NULL, 1u, &b0);

    VkBufferImageCopy reg;
    bs_mem_zero(NULL, &reg, sizeof(reg));
    reg.imageSubresource = (VkImageSubresourceLayers){ VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u };
    reg.imageExtent      = (VkExtent3D){ 2u, 2u, 1u };
    vkCmdCopyBufferToImage(cmd, stg.buf, out->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &reg);

    b0.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b0.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b0.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b0.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0u, 0u, NULL, 0u, NULL, 1u, &b0);
    vkEndCommandBuffer(cmd);

    VkSubmitInfo si;
    bs_mem_zero(NULL, &si, sizeof(si));
    si.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1u;
    si.pCommandBuffers    = &cmd;
    vkResetFences(dev, 1u, &fence);
    vkQueueSubmit(q, 1u, &si, fence);
    vkWaitForFences(dev, 1u, &fence, VK_TRUE, UINT64_MAX);
    free_host_buf(dev, &stg);

    VkImageViewCreateInfo ivci;
    bs_mem_zero(NULL, &ivci, sizeof(ivci));
    ivci.sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image            = out->img;
    ivci.viewType         = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format           = VK_FORMAT_R8G8B8A8_UNORM;
    ivci.subresourceRange = (VkImageSubresourceRange){ VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u };
    return (vkCreateImageView(dev, &ivci, NULL, &out->view) == VK_SUCCESS) ? 1 : 0;
}

static void check_physdev_caps(val_state_t *st, VkPhysicalDevice pd) {
    VkPhysicalDeviceVulkan13Properties p13;
    VkPhysicalDeviceVulkan12Properties p12;
    VkPhysicalDeviceProperties2 p2;
    bs_mem_zero(NULL, &p13, sizeof(p13));
    bs_mem_zero(NULL, &p12, sizeof(p12));
    bs_mem_zero(NULL, &p2, sizeof(p2));
    p13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES;
    p12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES;
    p12.pNext = &p13;
    p2.sType  = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext  = &p12;
    vkGetPhysicalDeviceProperties2(pd, &p2);

    int uab_ok = (p12.maxUpdateAfterBindDescriptorsInAllPools >= K_HEAP_DESCS &&
                  p12.maxPerStageDescriptorUpdateAfterBindSamplers >= K_HEAP_DESCS &&
                  p12.maxPerStageDescriptorUpdateAfterBindStorageBuffers >= K_HEAP_DESCS &&
                  p12.maxPerStageDescriptorUpdateAfterBindSampledImages >= K_HEAP_DESCS &&
                  p12.maxPerStageDescriptorUpdateAfterBindStorageImages >= K_HEAP_DESCS &&
                  p12.maxPerStageUpdateAfterBindResources >= K_HEAP_DESCS &&
                  p12.maxDescriptorSetUpdateAfterBindSamplers >= K_HEAP_DESCS &&
                  p12.maxDescriptorSetUpdateAfterBindStorageBuffers >= K_HEAP_DESCS &&
                  p12.maxDescriptorSetUpdateAfterBindSampledImages >= K_HEAP_DESCS &&
                  p12.maxDescriptorSetUpdateAfterBindStorageImages >= K_HEAP_DESCS &&
                  p12.maxDescriptorSetUpdateAfterBindUniformBuffers == 96u &&
                  p12.robustBufferAccessUpdateAfterBind == VK_TRUE &&
                  p13.storageTexelBufferOffsetSingleTexelAlignment == VK_TRUE &&
                  p13.uniformTexelBufferOffsetSingleTexelAlignment == VK_TRUE);
    CHECK(st, uab_ok, "M1 Vulkan 1.2/1.3 UAB >= 1M + singleTexelAlign (all=%u ssbo=%u simg=%u smp=%u ubo=%u rob_uab=%u sta=%u/%u)",
          p12.maxUpdateAfterBindDescriptorsInAllPools,
          p12.maxDescriptorSetUpdateAfterBindStorageBuffers,
          p12.maxDescriptorSetUpdateAfterBindSampledImages,
          p12.maxDescriptorSetUpdateAfterBindSamplers,
          p12.maxDescriptorSetUpdateAfterBindUniformBuffers,
          p12.robustBufferAccessUpdateAfterBind,
          p13.storageTexelBufferOffsetSingleTexelAlignment,
          p13.uniformTexelBufferOffsetSingleTexelAlignment);

    VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT fmut;
    VkPhysicalDeviceRobustness2FeaturesEXT frob;
    VkPhysicalDeviceVulkan12Features f12;
    VkPhysicalDeviceFeatures2 f2;
    bs_mem_zero(NULL, &fmut, sizeof(fmut));
    bs_mem_zero(NULL, &frob, sizeof(frob));
    bs_mem_zero(NULL, &f12, sizeof(f12));
    bs_mem_zero(NULL, &f2, sizeof(f2));
    fmut.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT;
    frob.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT;
    frob.pNext = &fmut;
    f12.sType  = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    f12.pNext  = &frob;
    f2.sType   = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f2.pNext   = &f12;
    vkGetPhysicalDeviceFeatures2(pd, &f2);

    uint32_t ecnt = 0u;
    vkEnumerateDeviceExtensionProperties(pd, NULL, &ecnt, NULL);
    int has_mut_ext = 0;
    if (ecnt > 0u) {
        VkExtensionProperties *exts = (VkExtensionProperties *)bs_mem_host_calloc(NULL, ecnt, sizeof(*exts));
        if (exts && vkEnumerateDeviceExtensionProperties(pd, NULL, &ecnt, exts) == VK_SUCCESS) {
            for (uint32_t i = 0u; i < ecnt; i++) {
                if (strcmp(exts[i].extensionName, VK_EXT_MUTABLE_DESCRIPTOR_TYPE_EXTENSION_NAME) == 0) {
                    has_mut_ext = 1;
                    break;
                }
            }
        }
        bs_mem_host_free(NULL, exts);
    }
    CHECK(st, has_mut_ext && fmut.mutableDescriptorType == VK_TRUE &&
          frob.robustBufferAccess2 == VK_TRUE && frob.robustImageAccess2 == VK_TRUE &&
          frob.nullDescriptor == VK_TRUE &&
          f12.descriptorIndexing == VK_TRUE && f12.runtimeDescriptorArray == VK_TRUE,
          "M2 VK_EXT_mutable_descriptor_type + robustness2 (buf2+img2+null) + descriptorIndexing advertised");
}

static VkDevice create_mutable_device(val_state_t *st, VkPhysicalDevice pd) {
    VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT fmut;
    VkPhysicalDeviceRobustness2FeaturesEXT frob;
    VkPhysicalDeviceVulkan12Features f12;
    VkPhysicalDeviceFeatures2 f2;
    bs_mem_zero(NULL, &fmut, sizeof(fmut));
    bs_mem_zero(NULL, &frob, sizeof(frob));
    bs_mem_zero(NULL, &f12, sizeof(f12));
    bs_mem_zero(NULL, &f2, sizeof(f2));
    fmut.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT;
    fmut.mutableDescriptorType = VK_TRUE;
    frob.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT;
    frob.pNext = &fmut;
    frob.robustBufferAccess2 = VK_TRUE;
    frob.robustImageAccess2  = VK_TRUE;
    frob.nullDescriptor      = VK_TRUE;
    f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    f12.pNext = &frob;
    f12.descriptorIndexing                                 = VK_TRUE;
    f12.shaderUniformTexelBufferArrayDynamicIndexing       = VK_TRUE;
    f12.shaderStorageTexelBufferArrayDynamicIndexing       = VK_TRUE;
    f12.shaderSampledImageArrayNonUniformIndexing          = VK_TRUE;
    f12.shaderStorageBufferArrayNonUniformIndexing         = VK_TRUE;
    f12.shaderUniformTexelBufferArrayNonUniformIndexing    = VK_TRUE;
    f12.shaderStorageTexelBufferArrayNonUniformIndexing    = VK_TRUE;
    f12.descriptorBindingUniformBufferUpdateAfterBind      = VK_TRUE;
    f12.descriptorBindingSampledImageUpdateAfterBind       = VK_TRUE;
    f12.descriptorBindingStorageImageUpdateAfterBind       = VK_TRUE;
    f12.descriptorBindingStorageBufferUpdateAfterBind      = VK_TRUE;
    f12.descriptorBindingUniformTexelBufferUpdateAfterBind = VK_TRUE;
    f12.descriptorBindingStorageTexelBufferUpdateAfterBind = VK_TRUE;
    f12.descriptorBindingUpdateUnusedWhilePending          = VK_TRUE;
    f12.descriptorBindingPartiallyBound                    = VK_TRUE;
    f12.descriptorBindingVariableDescriptorCount           = VK_TRUE;
    f12.runtimeDescriptorArray                             = VK_TRUE;
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f2.pNext = &f12;
    f2.features.robustBufferAccess = VK_TRUE;

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci;
    bs_mem_zero(NULL, &qci, sizeof(qci));
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueCount = 1u;
    qci.pQueuePriorities = &qprio;

    const char *exts[] = {
        VK_EXT_MUTABLE_DESCRIPTOR_TYPE_EXTENSION_NAME,
        VK_EXT_ROBUSTNESS_2_EXTENSION_NAME,
    };
    VkDeviceCreateInfo dci;
    bs_mem_zero(NULL, &dci, sizeof(dci));
    dci.sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext                   = &f2;
    dci.queueCreateInfoCount    = 1u;
    dci.pQueueCreateInfos       = &qci;
    dci.enabledExtensionCount   = 2u;
    dci.ppEnabledExtensionNames = exts;

    VkDevice dev = VK_NULL_HANDLE;
    VkResult r = vkCreateDevice(pd, &dci, NULL, &dev);
    CHECK(st, r == VK_SUCCESS && dev != VK_NULL_HANDLE,
          "M3 vkCreateDevice with VK_EXT_mutable_descriptor_type + VK_EXT_robustness2 rc=%d", (int)r);
    return dev;
}

static void dispatch_and_wait(VkDevice dev, VkQueue q, VkCommandBuffer cmd, VkFence fence,
                              VkPipeline pipe, VkPipelineLayout pl, const VkDescriptorSet sets[2],
                              const pc_args_t *pc) {
    VkCommandBufferBeginInfo bi;
    bs_mem_zero(NULL, &bi, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkResetCommandBuffer(cmd, 0u);
    vkBeginCommandBuffer(cmd, &bi);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0u, 2u, sets, 0u, NULL);
    vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0u, (uint32_t)sizeof(*pc), pc);
    vkCmdDispatch(cmd, 1u, 1u, 1u);
    vkEndCommandBuffer(cmd);

    VkSubmitInfo si;
    bs_mem_zero(NULL, &si, sizeof(si));
    si.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1u;
    si.pCommandBuffers    = &cmd;
    vkResetFences(dev, 1u, &fence);
    vkQueueSubmit(q, 1u, &si, fence);
    vkWaitForFences(dev, 1u, &fence, VK_TRUE, UINT64_MAX);
}

static void run_single_texel_and_rob2_img_check(val_state_t *st, VkDevice dev, VkQueue q,
                                                const VkPhysicalDeviceMemoryProperties *mp,
                                                VkCommandBuffer cmd, VkFence fence,
                                                VkPipeline pipe, VkPipelineLayout pl,
                                                VkDescriptorSet host_res, const VkDescriptorSet gpu_sets[2],
                                                VkImageView img_view, const uint32_t *out_u) {
    enum { K_IDX_UTB = 600000u, K_IDX_STB = 600001u, K_IDX_IMG2 = 600002u };
    host_buf_t b_utb, b_stb;
    alloc_host_buf(dev, mp, 16u, VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT, &b_utb);
    alloc_host_buf(dev, mp, 24u, VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT, &b_stb);
    uint8_t *ub = (uint8_t *)b_utb.ptr;
    for (uint32_t i = 0u; i < 16u; i++) ub[i] = (uint8_t)(0xA0u + i);
    uint32_t *sb = (uint32_t *)b_stb.ptr;
    sb[0] = 0x11111111u; sb[1] = 10u; sb[2] = 20u; sb[3] = 30u; sb[4] = 40u; sb[5] = 0x22222222u;

    VkBufferView bv_utb = VK_NULL_HANDLE, bv_stb = VK_NULL_HANDLE;
    VkBufferViewCreateInfo bvci;
    bs_mem_zero(NULL, &bvci, sizeof(bvci));
    bvci.sType  = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO;
    bvci.buffer = b_utb.buf; bvci.format = VK_FORMAT_R8_UINT; bvci.offset = 3u; bvci.range = 5u;
    vkCreateBufferView(dev, &bvci, NULL, &bv_utb);
    bvci.buffer = b_stb.buf; bvci.format = VK_FORMAT_R32_UINT; bvci.offset = 4u; bvci.range = 16u;
    vkCreateBufferView(dev, &bvci, NULL, &bv_stb);

    VkDescriptorImageInfo ii = { VK_NULL_HANDLE, img_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet ws[3];
    bs_mem_zero(NULL, ws, sizeof(ws));
    ws[0] = (VkWriteDescriptorSet){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, host_res, 0u, K_IDX_UTB,  1u, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, NULL, NULL, &bv_utb };
    ws[1] = (VkWriteDescriptorSet){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, host_res, 0u, K_IDX_STB,  1u, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, NULL, NULL, &bv_stb };
    ws[2] = (VkWriteDescriptorSet){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, host_res, 0u, K_IDX_IMG2, 1u, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,        &ii,  NULL, NULL };
    vkUpdateDescriptorSets(dev, 3u, ws, 0u, NULL);

    VkCopyDescriptorSet cs[3];
    bs_mem_zero(NULL, cs, sizeof(cs));
    cs[0] = (VkCopyDescriptorSet){ VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET, NULL, host_res, 0u, K_IDX_UTB,  gpu_sets[0], 0u, K_IDX_UTB,  1u };
    cs[1] = (VkCopyDescriptorSet){ VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET, NULL, host_res, 0u, K_IDX_STB,  gpu_sets[0], 0u, K_IDX_STB,  1u };
    cs[2] = (VkCopyDescriptorSet){ VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET, NULL, host_res, 0u, K_IDX_IMG2, gpu_sets[0], 0u, K_IDX_IMG2, 1u };
    vkUpdateDescriptorSets(dev, 0u, NULL, 3u, cs);

    pc_args_t pc2 = { K_IDX_UTB, K_IDX_STB, K_IDX_IMG2, K_IDX_OUT, 2u };
    dispatch_and_wait(dev, q, cmd, fence, pipe, pl, gpu_sets, &pc2);

    int ok = (out_u[0] == 5u && out_u[1] == 0xA3A70001u && out_u[2] == 1u &&
              out_u[3] == 4u && out_u[4] == 20u && out_u[5] == 0u &&
              out_u[6] == 0u && out_u[7] == 0u &&
              sb[0] == 0x11111111u && sb[1] == 0x55550001u && sb[2] == 27u &&
              sb[3] == 30u && sb[4] == 40u && sb[5] == 0x22222222u);
    CHECK(st, ok,
          "M10 GPU mode 2 (single-texel off=3 R8U / off=4 R32U RW+atomic + rob2 OOB): "
          "usz=%u t=0x%x neg=0x%x ssz=%u atm=%u/%u oob=%u/%u sb=[0x%x,0x%x,%u,%u,%u,0x%x]",
          out_u[0], out_u[1], out_u[2], out_u[3], out_u[4], out_u[5], out_u[6], out_u[7],
          sb[0], sb[1], sb[2], sb[3], sb[4], sb[5]);

    vkDeviceWaitIdle(dev);
    vkDestroyBufferView(dev, bv_stb, NULL);
    vkDestroyBufferView(dev, bv_utb, NULL);
    free_host_buf(dev, &b_stb);
    free_host_buf(dev, &b_utb);
}

static void run_mutable_uab_gpu_test(val_state_t *st, VkPhysicalDevice pd) {
    check_physdev_caps(st, pd);
    VkDevice dev = create_mutable_device(st, pd);
    if (!dev) return;

    VkQueue q = VK_NULL_HANDLE;
    vkGetDeviceQueue(dev, 0u, 0u, &q);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);

    VkCommandPoolCreateInfo cpci;
    bs_mem_zero(NULL, &cpci, sizeof(cpci));
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandPool cpool = VK_NULL_HANDLE;
    vkCreateCommandPool(dev, &cpci, NULL, &cpool);
    VkCommandBufferAllocateInfo cbai;
    bs_mem_zero(NULL, &cbai, sizeof(cbai));
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = cpool; cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cbai.commandBufferCount = 1u;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(dev, &cbai, &cmd);
    VkFenceCreateInfo fci;
    bs_mem_zero(NULL, &fci, sizeof(fci));
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence = VK_NULL_HANDLE;
    vkCreateFence(dev, &fci, NULL, &fence);

    /* 1. Build 1M GPU + HOST_ONLY mutable resource DSLs and 1M sampler DSLs. */
    const VkDescriptorType kMutTypes[] = {
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
        VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
        VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,
        VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,
    };
    VkMutableDescriptorTypeListEXT mut_list = { 6u, kMutTypes };
    VkMutableDescriptorTypeCreateInfoEXT mut_ci;
    bs_mem_zero(NULL, &mut_ci, sizeof(mut_ci));
    mut_ci.sType = VK_STRUCTURE_TYPE_MUTABLE_DESCRIPTOR_TYPE_CREATE_INFO_EXT;
    mut_ci.mutableDescriptorTypeListCount = 1u;
    mut_ci.pMutableDescriptorTypeLists    = &mut_list;

    VkDescriptorBindingFlags uab_bf =
        VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
        VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT |
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
        VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT;
    VkDescriptorSetLayoutBindingFlagsCreateInfo bf_uab;
    bs_mem_zero(NULL, &bf_uab, sizeof(bf_uab));
    bf_uab.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
    bf_uab.pNext = &mut_ci;
    bf_uab.bindingCount  = 1u;
    bf_uab.pBindingFlags = &uab_bf;

    VkDescriptorSetLayoutBinding b_mut = {
        0u, VK_DESCRIPTOR_TYPE_MUTABLE_EXT, K_HEAP_DESCS, VK_SHADER_STAGE_COMPUTE_BIT, NULL
    };
    VkDescriptorSetLayoutCreateInfo dsl_gpu_mut_ci;
    bs_mem_zero(NULL, &dsl_gpu_mut_ci, sizeof(dsl_gpu_mut_ci));
    dsl_gpu_mut_ci.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dsl_gpu_mut_ci.pNext        = &bf_uab;
    dsl_gpu_mut_ci.flags        = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    dsl_gpu_mut_ci.bindingCount = 1u;
    dsl_gpu_mut_ci.pBindings    = &b_mut;

    VkDescriptorSetVariableDescriptorCountLayoutSupport var_sup;
    VkDescriptorSetLayoutSupport dsl_sup;
    bs_mem_zero(NULL, &var_sup, sizeof(var_sup));
    bs_mem_zero(NULL, &dsl_sup, sizeof(dsl_sup));
    var_sup.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_LAYOUT_SUPPORT;
    dsl_sup.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT;
    dsl_sup.pNext = &var_sup;
    vkGetDescriptorSetLayoutSupport(dev, &dsl_gpu_mut_ci, &dsl_sup);
    CHECK(st, dsl_sup.supported == VK_TRUE && var_sup.maxVariableDescriptorCount == K_HEAP_DESCS,
          "M4 vkGetDescriptorSetLayoutSupport 1M MUTABLE_EXT supported=%u maxVar=%u",
          dsl_sup.supported, var_sup.maxVariableDescriptorCount);

    VkDescriptorSetLayout dsl_gpu_mut = VK_NULL_HANDLE, dsl_host_mut = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsl_gpu_smp = VK_NULL_HANDLE, dsl_host_smp = VK_NULL_HANDLE;
    vkCreateDescriptorSetLayout(dev, &dsl_gpu_mut_ci, NULL, &dsl_gpu_mut);

    VkDescriptorSetLayoutCreateInfo dsl_host_mut_ci;
    bs_mem_zero(NULL, &dsl_host_mut_ci, sizeof(dsl_host_mut_ci));
    dsl_host_mut_ci.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dsl_host_mut_ci.pNext        = &mut_ci;
    dsl_host_mut_ci.flags        = VK_DESCRIPTOR_SET_LAYOUT_CREATE_HOST_ONLY_POOL_BIT_EXT;
    dsl_host_mut_ci.bindingCount = 1u;
    dsl_host_mut_ci.pBindings    = &b_mut;
    vkCreateDescriptorSetLayout(dev, &dsl_host_mut_ci, NULL, &dsl_host_mut);

    VkDescriptorBindingFlags smp_bf =
        VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
        VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT;
    VkDescriptorSetLayoutBindingFlagsCreateInfo bf_smp;
    bs_mem_zero(NULL, &bf_smp, sizeof(bf_smp));
    bf_smp.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
    bf_smp.bindingCount = 1u;
    bf_smp.pBindingFlags = &smp_bf;
    VkDescriptorSetLayoutBinding b_smp = {
        0u, VK_DESCRIPTOR_TYPE_SAMPLER, K_HEAP_DESCS, VK_SHADER_STAGE_COMPUTE_BIT, NULL
    };
    VkDescriptorSetLayoutCreateInfo dsl_gpu_smp_ci;
    bs_mem_zero(NULL, &dsl_gpu_smp_ci, sizeof(dsl_gpu_smp_ci));
    dsl_gpu_smp_ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dsl_gpu_smp_ci.pNext = &bf_smp;
    dsl_gpu_smp_ci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    dsl_gpu_smp_ci.bindingCount = 1u;
    dsl_gpu_smp_ci.pBindings    = &b_smp;
    vkCreateDescriptorSetLayout(dev, &dsl_gpu_smp_ci, NULL, &dsl_gpu_smp);

    VkDescriptorSetLayoutCreateInfo dsl_host_smp_ci;
    bs_mem_zero(NULL, &dsl_host_smp_ci, sizeof(dsl_host_smp_ci));
    dsl_host_smp_ci.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dsl_host_smp_ci.flags        = VK_DESCRIPTOR_SET_LAYOUT_CREATE_HOST_ONLY_POOL_BIT_EXT;
    dsl_host_smp_ci.bindingCount = 1u;
    dsl_host_smp_ci.pBindings    = &b_smp;
    vkCreateDescriptorSetLayout(dev, &dsl_host_smp_ci, NULL, &dsl_host_smp);

    /* 2. Create HOST_ONLY + GPU UPDATE_AFTER_BIND pools and allocate 1M descriptor sets. */
    VkDescriptorPoolSize ps_mut = { VK_DESCRIPTOR_TYPE_MUTABLE_EXT, K_HEAP_DESCS };
    VkDescriptorPoolSize ps_smp = { VK_DESCRIPTOR_TYPE_SAMPLER, K_HEAP_DESCS };
    VkDescriptorPoolSize ps_both[2] = { ps_mut, ps_smp };

    VkDescriptorPool dp_host = VK_NULL_HANDLE, dp_gpu = VK_NULL_HANDLE;
    VkDescriptorPoolCreateInfo dpci;
    bs_mem_zero(NULL, &dpci, sizeof(dpci));
    dpci.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.pNext         = &mut_ci;
    dpci.flags         = VK_DESCRIPTOR_POOL_CREATE_HOST_ONLY_BIT_EXT;
    dpci.maxSets       = 2u;
    dpci.poolSizeCount = 2u;
    dpci.pPoolSizes    = ps_both;
    vkCreateDescriptorPool(dev, &dpci, NULL, &dp_host);

    dpci.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    vkCreateDescriptorPool(dev, &dpci, NULL, &dp_gpu);

    VkDescriptorSet host_res = VK_NULL_HANDLE, host_smp = VK_NULL_HANDLE;
    VkDescriptorSet gpu_res  = VK_NULL_HANDLE, gpu_smp  = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo dsai;
    bs_mem_zero(NULL, &dsai, sizeof(dsai));
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = dp_host;
    dsai.descriptorSetCount = 1u;
    dsai.pSetLayouts = &dsl_host_mut;
    vkAllocateDescriptorSets(dev, &dsai, &host_res);
    dsai.pSetLayouts = &dsl_host_smp;
    vkAllocateDescriptorSets(dev, &dsai, &host_smp);

    uint32_t var_cnt = K_HEAP_DESCS;
    VkDescriptorSetVariableDescriptorCountAllocateInfo vai;
    bs_mem_zero(NULL, &vai, sizeof(vai));
    vai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO;
    vai.descriptorSetCount = 1u;
    vai.pDescriptorCounts  = &var_cnt;
    dsai.pNext = &vai;
    dsai.descriptorPool = dp_gpu;
    dsai.pSetLayouts = &dsl_gpu_mut;
    vkAllocateDescriptorSets(dev, &dsai, &gpu_res);
    dsai.pSetLayouts = &dsl_gpu_smp;
    vkAllocateDescriptorSets(dev, &dsai, &gpu_smp);
    CHECK(st, host_res && host_smp && gpu_res && gpu_smp,
          "M5 allocated 1M HOST_ONLY + 1M GPU UPDATE_AFTER_BIND mutable & sampler sets");

    /* 3. Create buffers, texture, sampler, pipeline. */
    host_buf_t b_in, b_mut2, b_out;
    alloc_host_buf(dev, &mp, 16u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &b_in);
    alloc_host_buf(dev, &mp, 32u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &b_mut2);
    alloc_host_buf(dev, &mp, 64u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &b_out);
    ((uint32_t *)b_in.ptr)[0]   = 0x13579BDFu;
    ((uint32_t *)b_mut2.ptr)[0] = 0xCAFEBABEu;
    for (uint32_t i = 0u; i < 4u; i++) ((uint32_t *)b_out.ptr)[i] = 0xDEADBEEFu;

    gpu_img_t img;
    create_solid_tex2d(dev, q, cmd, fence, &mp, 0x33u, 0x66u, 0xCCu, 0xFFu, &img);

    VkSamplerCreateInfo sci;
    bs_mem_zero(NULL, &sci, sizeof(sci));
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter = VK_FILTER_NEAREST;
    sci.minFilter = VK_FILTER_NEAREST;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkSampler smp = VK_NULL_HANDLE;
    vkCreateSampler(dev, &sci, NULL, &smp);

    VkDescriptorSetLayout pl_dsls[2] = { dsl_gpu_mut, dsl_gpu_smp };
    VkPushConstantRange pcr = { VK_SHADER_STAGE_COMPUTE_BIT, 0u, (uint32_t)sizeof(pc_args_t) };
    VkPipelineLayoutCreateInfo plci;
    bs_mem_zero(NULL, &plci, sizeof(plci));
    plci.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount         = 2u;
    plci.pSetLayouts            = pl_dsls;
    plci.pushConstantRangeCount = 1u;
    plci.pPushConstantRanges    = &pcr;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    vkCreatePipelineLayout(dev, &plci, NULL, &pl);

    VkShaderModuleCreateInfo smci;
    bs_mem_zero(NULL, &smci, sizeof(smci));
    smci.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smci.codeSize = sizeof(k_spv_mutable_uab_comp);
    smci.pCode    = k_spv_mutable_uab_comp;
    VkShaderModule sm = VK_NULL_HANDLE;
    vkCreateShaderModule(dev, &smci, NULL, &sm);

    VkComputePipelineCreateInfo cp_ci;
    bs_mem_zero(NULL, &cp_ci, sizeof(cp_ci));
    cp_ci.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cp_ci.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cp_ci.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
    cp_ci.stage.module = sm;
    cp_ci.stage.pName  = "main";
    cp_ci.layout       = pl;
    VkPipeline pipe = VK_NULL_HANDLE;
    VkResult pr = vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1u, &cp_ci, NULL, &pipe);
    CHECK(st, pr == VK_SUCCESS && pipe != VK_NULL_HANDLE,
          "M6 compiled aliased mutable runtime-array compute pipeline rc=%d", (int)pr);

    /* 4. Write into HOST_ONLY sets, then vkCopyDescriptorSets into 1M GPU sets. */
    VkDescriptorBufferInfo bi_in  = { b_in.buf, 0u, VK_WHOLE_SIZE };
    VkDescriptorBufferInfo bi_out = { b_out.buf, 0u, VK_WHOLE_SIZE };
    VkDescriptorImageInfo  ii_tex = { VK_NULL_HANDLE, img.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkDescriptorImageInfo  ii_smp = { smp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED };
    VkWriteDescriptorSet ws[4];
    bs_mem_zero(NULL, ws, sizeof(ws));
    ws[0] = (VkWriteDescriptorSet){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, host_res, 0u, K_IDX_SSBO, 1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi_in, NULL };
    ws[1] = (VkWriteDescriptorSet){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, host_res, 0u, K_IDX_OUT,  1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi_out, NULL };
    ws[2] = (VkWriteDescriptorSet){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, host_res, 0u, K_IDX_TEX,  1u, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,  &ii_tex, NULL, NULL };
    ws[3] = (VkWriteDescriptorSet){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, host_smp, 0u, K_IDX_SMP,  1u, VK_DESCRIPTOR_TYPE_SAMPLER,        &ii_smp, NULL, NULL };
    vkUpdateDescriptorSets(dev, 4u, ws, 0u, NULL);

    VkCopyDescriptorSet cs[4];
    bs_mem_zero(NULL, cs, sizeof(cs));
    cs[0] = (VkCopyDescriptorSet){ VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET, NULL, host_res, 0u, K_IDX_SSBO, gpu_res, 0u, K_IDX_SSBO, 1u };
    cs[1] = (VkCopyDescriptorSet){ VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET, NULL, host_res, 0u, K_IDX_OUT,  gpu_res, 0u, K_IDX_OUT,  1u };
    cs[2] = (VkCopyDescriptorSet){ VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET, NULL, host_res, 0u, K_IDX_TEX,  gpu_res, 0u, K_IDX_TEX,  1u };
    cs[3] = (VkCopyDescriptorSet){ VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET, NULL, host_smp, 0u, K_IDX_SMP,  gpu_smp, 0u, K_IDX_SMP,  1u };
    vkUpdateDescriptorSets(dev, 0u, NULL, 4u, cs);

    /* 5. Dispatch mode 0: verify SSBO[999999], .length(), tex[500000]+smp[777777], OOB rob2=0. */
    VkDescriptorSet gpu_sets[2] = { gpu_res, gpu_smp };
    pc_args_t pc0 = { K_IDX_SSBO, K_IDX_TEX, K_IDX_SMP, K_IDX_OUT, 0u };
    dispatch_and_wait(dev, q, cmd, fence, pipe, pl, gpu_sets, &pc0);
    const uint32_t *out_u = (const uint32_t *)b_out.ptr;
    CHECK(st, out_u[0] == 0x13579BDFu && out_u[1] == 4u && out_u[2] == 0x003366CCu && out_u[3] == 0u,
          "M7 GPU mode 0 (HOST_ONLY->GPU copy, idx 999999/500000/777777): val=0x%x len=%u rgb=0x%06x oob=%u",
          out_u[0], out_u[1], out_u[2], out_u[3]);

    /* 6. Live UpdateAfterBind mutation: tex[500000] -> SSBO (8 uints), ssbo[999999] -> NULL. */
    VkDescriptorBufferInfo bi_mut2 = { b_mut2.buf, 0u, VK_WHOLE_SIZE };
    VkDescriptorBufferInfo bi_null = { VK_NULL_HANDLE, 0u, VK_WHOLE_SIZE };
    VkWriteDescriptorSet wmut[2];
    bs_mem_zero(NULL, wmut, sizeof(wmut));
    wmut[0] = (VkWriteDescriptorSet){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, gpu_res, 0u, K_IDX_TEX,  1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi_mut2, NULL };
    wmut[1] = (VkWriteDescriptorSet){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, gpu_res, 0u, K_IDX_SSBO, 1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi_null, NULL };
    vkUpdateDescriptorSets(dev, 2u, wmut, 0u, NULL);

    pc_args_t pc1 = { K_IDX_SSBO, K_IDX_TEX, K_IDX_SMP, K_IDX_OUT, 1u };
    dispatch_and_wait(dev, q, cmd, fence, pipe, pl, gpu_sets, &pc1);
    CHECK(st, out_u[0] == 0xCAFEBABEu && out_u[1] == 8u && out_u[2] == 0u && out_u[3] == 0u,
          "M8 GPU mode 1 (live mutation tex->SSBO @500000 + nullDescriptor @999999): val=0x%x len=%u null=0x%x/%u",
          out_u[0], out_u[1], out_u[2], out_u[3]);

    run_single_texel_and_rob2_img_check(st, dev, q, &mp, cmd, fence, pipe, pl, host_res, gpu_sets, img.view, out_u);

    vkDeviceWaitIdle(dev);
    vkDestroyPipeline(dev, pipe, NULL);
    vkDestroyShaderModule(dev, sm, NULL);
    vkDestroyPipelineLayout(dev, pl, NULL);
    vkDestroySampler(dev, smp, NULL);
    vkDestroyImageView(dev, img.view, NULL);
    vkDestroyImage(dev, img.img, NULL);
    vkFreeMemory(dev, img.mem, NULL);
    free_host_buf(dev, &b_in);
    free_host_buf(dev, &b_mut2);
    free_host_buf(dev, &b_out);
    vkDestroyDescriptorPool(dev, dp_gpu, NULL);
    vkDestroyDescriptorPool(dev, dp_host, NULL);
    vkDestroyDescriptorSetLayout(dev, dsl_gpu_mut, NULL);
    vkDestroyDescriptorSetLayout(dev, dsl_host_mut, NULL);
    vkDestroyDescriptorSetLayout(dev, dsl_gpu_smp, NULL);
    vkDestroyDescriptorSetLayout(dev, dsl_host_smp, NULL);
    vkDestroyFence(dev, fence, NULL);
    vkDestroyCommandPool(dev, cpool, NULL);
    vkDestroyDevice(dev, NULL);
}

int main(void) {
    val_state_t st;
    bs_mem_zero(NULL, &st, sizeof(st));
    char nib_dir[128];
    bs_mem_zero(NULL, nib_dir, sizeof(nib_dir));
    int has_nib = vk_icd_nibbler_gate_begin(nib_dir, "mutable_uab_gpu");

    VkInstance inst = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT msg = VK_NULL_HANDLE;
    CHECK(&st, create_validated_instance(&st, &inst, &msg) == VK_SUCCESS && inst != VK_NULL_HANDLE,
          "M0 create validated VkInstance (VK_LAYER_KHRONOS_validation)");
    if (inst != VK_NULL_HANDLE) {
        uint32_t pd_cnt = 1u;
        VkPhysicalDevice pd = VK_NULL_HANDLE;
        VkResult r = vkEnumeratePhysicalDevices(inst, &pd_cnt, &pd);
        CHECK(&st, (r == VK_SUCCESS || r == VK_INCOMPLETE) && pd != VK_NULL_HANDLE,
              "M0 enumerate physical device");
        if (pd != VK_NULL_HANDLE) run_mutable_uab_gpu_test(&st, pd);
        destroy_validated_instance(inst, msg);
    }
    CHECK(&st, st.unexpected_errors == 0 && st.unexpected_warnings == 0,
          "M9 zero unexpected Khronos VUID errors (%d) and warnings (%d)",
          st.unexpected_errors, st.unexpected_warnings);
    if (has_nib && vk_icd_nibbler_gate_verify_and_clean(nib_dir, "BS_VK_MUTABLE_UAB_GPU") != 0) {
        st.fails++;
    }
    printf("BS_VK_MUTABLE_UAB_GPU: fails=%d\n", st.fails);
    return st.fails ? 1 : 0;
}
