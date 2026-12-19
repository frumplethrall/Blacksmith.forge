/*
 * Blacksmith/wine/vk_icd/tests/test_bs_vk_spec_contracts.c
 * Runtime Vulkan 1.4 spec & real-engine startup contract regression suite.
 * Exercises blacksmith_vk_icd.bsmith against real <vulkan/vulkan.h> structs
 * (catching field-offset drift, dropped capability bits, and missing advertised
 * extension entry points before any game launch).
 */
#include <dlfcn.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include "bs_bellows_mem_ops.h"
#include "shaders/k1c_shaders_spv.h"
#include "shaders/p5b_shaders_spv.h"
#include "shaders/f2a_shaders_spv.h"
#include "shaders/f4_shaders_spv.h"
#include "shaders/f5_shaders_spv.h"

#define CHECK(cond, tag, ...)                                                   \
    do {                                                                        \
        if (!(cond)) {                                                          \
            fprintf(stderr, "[FAIL] %s: ", (tag));                              \
            fprintf(stderr, __VA_ARGS__);                                       \
            fprintf(stderr, "\n");                                              \
            return 1;                                                           \
        }                                                                       \
    } while (0)

typedef PFN_vkVoidFunction (*pfn_icd_gipa_t)(VkInstance, const char *);

/* Independent oracle: where each struct's real VkBool32 fields end (before trailing padding). */
typedef struct padded_feat_case {
    const char      *name;
    VkStructureType  sType;
    size_t           size;
    size_t           fields_end;
} padded_feat_case_t;

#define PADDED_FEAT_CASE(T, STYPE, LAST) \
    { #T, (STYPE), sizeof(T), offsetof(T, LAST) + sizeof(VkBool32) }

/* Odd VkBool32 counts carry 4 bytes of trailing padding; Vulkan11 (12 fields) is the even control. */
static const padded_feat_case_t k_padded_feat_cases[] = {
    PADDED_FEAT_CASE(VkPhysicalDeviceTimelineSemaphoreFeatures,
                     VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES, timelineSemaphore),
    PADDED_FEAT_CASE(VkPhysicalDevice8BitStorageFeatures,
                     VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES, storagePushConstant8),
    PADDED_FEAT_CASE(VkPhysicalDeviceVulkan12Features,
                     VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, subgroupBroadcastDynamicId),
    PADDED_FEAT_CASE(VkPhysicalDeviceVulkan13Features,
                     VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, maintenance4),
    PADDED_FEAT_CASE(VkPhysicalDeviceVulkan14Features,
                     VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES, pushDescriptor),
    PADDED_FEAT_CASE(VkPhysicalDeviceVulkan11Features,
                     VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, shaderDrawParameters),
    PADDED_FEAT_CASE(VkPhysicalDeviceDynamicRenderingUnusedAttachmentsFeaturesEXT,
                     VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_FEATURES_EXT,
                     dynamicRenderingUnusedAttachments),
    PADDED_FEAT_CASE(VkPhysicalDeviceShaderAtomicFloatFeaturesEXT,
                     VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT,
                     sparseImageFloat32AtomicAdd),
    PADDED_FEAT_CASE(VkPhysicalDeviceShaderAtomicFloat2FeaturesEXT,
                     VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_2_FEATURES_EXT,
                     sparseImageFloat32AtomicMinMax),
};

static int create_and_destroy_dev(VkPhysicalDevice pd, const VkDeviceCreateInfo *base_dci, const void *chain,
                                  PFN_vkCreateDevice fn_create_dev, PFN_vkDestroyDevice fn_destroy_dev,
                                  const char *name) {
    VkDeviceCreateInfo dci = *base_dci;
    dci.pNext = chain;
    VkDevice dev = VK_NULL_HANDLE;
    VkResult r = fn_create_dev(pd, &dci, NULL, &dev);
    CHECK(r == VK_SUCCESS && dev != VK_NULL_HANDLE, "PADDED_FEAT_STRUCT",
          "%s: vkCreateDevice=%d with 0xFF struct padding (padding is not a feature field)", name, (int)r);
    fn_destroy_dev(dev, NULL);
    return 0;
}

/* Vulkan never requires applications to zero struct padding (BG3 leaves it dirty):
 * padding bytes must never be read as requested features by vkCreateDevice. */
static int check_padded_feature_structs(VkPhysicalDevice pd, const VkDeviceCreateInfo *base_dci,
                                        PFN_vkCreateDevice fn_create_dev, PFN_vkDestroyDevice fn_destroy_dev) {
    for (size_t i = 0u; i < sizeof(k_padded_feat_cases) / sizeof(k_padded_feat_cases[0]); i++) {
        const padded_feat_case_t *c = &k_padded_feat_cases[i];
        _Alignas(16) uint8_t buf[512];
        CHECK(c->size <= sizeof(buf), "PADDED_FEAT_BUF", "%s: sizeof=%zu", c->name, c->size);
        bs_mem_fill(NULL, buf, 0xFFu, sizeof(buf));
        VkBaseOutStructure *hdr = (VkBaseOutStructure *)buf;
        hdr->sType = c->sType;
        hdr->pNext = NULL;
        bs_mem_zero(NULL, buf + sizeof(VkBaseOutStructure), c->fields_end - sizeof(VkBaseOutStructure));
        if (create_and_destroy_dev(pd, base_dci, buf, fn_create_dev, fn_destroy_dev, c->name) != 0) return 1;
    }
    /* Exact BG3 request: supported timelineSemaphore = VK_TRUE with dirty trailing padding. */
    union { VkPhysicalDeviceTimelineSemaphoreFeatures f; uint8_t raw[sizeof(VkPhysicalDeviceTimelineSemaphoreFeatures)]; } ts;
    bs_mem_fill(NULL, &ts, 0xFFu, sizeof(ts));
    ts.f.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES;
    ts.f.pNext = NULL;
    ts.f.timelineSemaphore = VK_TRUE;
    return create_and_destroy_dev(pd, base_dci, &ts, fn_create_dev, fn_destroy_dev,
                                  "BG3 VkPhysicalDeviceTimelineSemaphoreFeatures{timelineSemaphore=VK_TRUE}");
}

static int has_dev_ext(const VkExtensionProperties *exts, uint32_t cnt, const char *name) {
    for (uint32_t i = 0u; i < cnt; i++) {
        if (strcmp(exts[i].extensionName, name) == 0) return 1;
    }
    return 0;
}

static int check_dynamic_hw_advertising(VkInstance inst, VkPhysicalDevice pd, pfn_icd_gipa_t gipa,
                                        const VkPhysicalDeviceProperties *props,
                                        const VkPhysicalDeviceFeatures *core_f,
                                        const VkPhysicalDeviceVulkan11Properties *v11_p,
                                        const VkPhysicalDeviceVulkan11Features *v11_f,
                                        const VkPhysicalDeviceVulkan13Properties *v13_p) {
    PFN_vkEnumerateDeviceExtensionProperties fn_enum_ext =
        (PFN_vkEnumerateDeviceExtensionProperties)gipa(inst, "vkEnumerateDeviceExtensionProperties");
    PFN_vkGetPhysicalDeviceFeatures2 fn_feats2 =
        (PFN_vkGetPhysicalDeviceFeatures2)gipa(inst, "vkGetPhysicalDeviceFeatures2");
    PFN_vkGetPhysicalDeviceProperties2 fn_props2 =
        (PFN_vkGetPhysicalDeviceProperties2)gipa(inst, "vkGetPhysicalDeviceProperties2");
    PFN_vkGetPhysicalDeviceFormatProperties fn_fmt =
        (PFN_vkGetPhysicalDeviceFormatProperties)gipa(inst, "vkGetPhysicalDeviceFormatProperties");
    PFN_vkGetPhysicalDeviceImageFormatProperties fn_ifmt =
        (PFN_vkGetPhysicalDeviceImageFormatProperties)gipa(inst, "vkGetPhysicalDeviceImageFormatProperties");
    CHECK(fn_enum_ext && fn_feats2 && fn_props2 && fn_fmt && fn_ifmt,
          "DYN_ADV_PROCS", "missing query entrypoints");

    const VkPhysicalDeviceLimits *lm = &props->limits;
    CHECK(lm->maxImageDimension2D >= 8192u && lm->maxColorAttachments >= 4u &&
          lm->maxComputeSharedMemorySize >= 32768u && lm->maxComputeWorkGroupInvocations >= 512u &&
          lm->maxComputeWorkGroupSize[2] >= 64u && lm->maxComputeWorkGroupSize[2] <= lm->maxComputeWorkGroupInvocations &&
          v13_p->maxBufferSize == v11_p->maxMemoryAllocationSize,
          "DYN_HW_LIMITS", "d2=%u att=%u shm=%u inv=%u wgz=%u buf=%llu alloc=%llu",
          lm->maxImageDimension2D, lm->maxColorAttachments, lm->maxComputeSharedMemorySize,
          lm->maxComputeWorkGroupInvocations, lm->maxComputeWorkGroupSize[2],
          (unsigned long long)v13_p->maxBufferSize, (unsigned long long)v11_p->maxMemoryAllocationSize);
    CHECK((core_f->multiViewport == VK_TRUE) == (lm->maxViewports >= 16u),
          "DYN_MULTI_VP_PARITY", "multiViewport=%u maxViewports=%u", core_f->multiViewport, lm->maxViewports);
    CHECK((v11_f->multiview == VK_TRUE) == (v11_p->maxMultiviewViewCount > 0u),
          "DYN_MULTIVIEW_PARITY", "multiview=%u maxViews=%u", v11_f->multiview, v11_p->maxMultiviewViewCount);

    uint32_t ext_cnt = 0u;
    CHECK(fn_enum_ext(pd, NULL, &ext_cnt, NULL) == VK_SUCCESS && ext_cnt > 0u,
          "DYN_EXT_CNT", "ext_cnt=%u", ext_cnt);
    VkExtensionProperties *exts = (VkExtensionProperties *)bs_mem_host_calloc(NULL, ext_cnt, sizeof(*exts));
    CHECK(exts != NULL && fn_enum_ext(pd, NULL, &ext_cnt, exts) == VK_SUCCESS, "DYN_EXT_LIST", "enum failed");

    VkPhysicalDeviceMeshShaderFeaturesEXT mesh_f = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT };
    VkPhysicalDeviceRayQueryFeaturesKHR rq_f = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR, .pNext = &mesh_f };
    VkPhysicalDeviceAccelerationStructureFeaturesKHR as_f = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, .pNext = &rq_f };
    VkPhysicalDeviceFeatures2 ef2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &as_f };
    fn_feats2(pd, &ef2);

    int adv_mesh = has_dev_ext(exts, ext_cnt, "VK_EXT_mesh_shader");
    int adv_rq   = has_dev_ext(exts, ext_cnt, "VK_KHR_ray_query");
    int adv_as   = has_dev_ext(exts, ext_cnt, "VK_KHR_acceleration_structure");
    int adv_mv   = has_dev_ext(exts, ext_cnt, "VK_KHR_multiview");
    bs_mem_host_free(NULL, exts);
    CHECK(adv_mv == (v11_f->multiview == VK_TRUE), "DYN_MV_EXT_PARITY", "ext=%d feat=%u", adv_mv, v11_f->multiview);
    CHECK(adv_mesh == (mesh_f.meshShader == VK_TRUE) && adv_mesh == (mesh_f.taskShader == VK_TRUE),
          "DYN_MESH_PARITY", "ext=%d mesh=%u task=%u", adv_mesh, mesh_f.meshShader, mesh_f.taskShader);
    CHECK(adv_rq == (rq_f.rayQuery == VK_TRUE) && adv_as == (as_f.accelerationStructure == VK_TRUE),
          "DYN_RT_PARITY", "rq_ext=%d rq=%u as_ext=%d as=%u", adv_rq, rq_f.rayQuery, adv_as, as_f.accelerationStructure);
    if (adv_mesh) {
        VkPhysicalDeviceMeshShaderPropertiesEXT mp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT };
        VkPhysicalDeviceProperties2 mp2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &mp };
        fn_props2(pd, &mp2);
        CHECK(mp.maxMeshWorkGroupInvocations == lm->maxComputeWorkGroupInvocations &&
              mp.maxMeshSharedMemorySize == lm->maxComputeSharedMemorySize &&
              mp.maxMeshOutputLayers == lm->maxImageArrayLayers,
              "DYN_MESH_PROPS_PARITY", "inv=%u/%u shm=%u/%u lay=%u/%u",
              mp.maxMeshWorkGroupInvocations, lm->maxComputeWorkGroupInvocations,
              mp.maxMeshSharedMemorySize, lm->maxComputeSharedMemorySize,
              mp.maxMeshOutputLayers, lm->maxImageArrayLayers);
    }

    VkFormatProperties bc7_fp, f32_fp;
    fn_fmt(pd, VK_FORMAT_BC7_UNORM_BLOCK, &bc7_fp);
    CHECK((core_f->textureCompressionBC == VK_TRUE) == ((bc7_fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0u),
          "DYN_BC_FMT_PARITY", "bc_feat=%u bc7_opt=0x%x", core_f->textureCompressionBC, bc7_fp.optimalTilingFeatures);
    fn_fmt(pd, VK_FORMAT_R32G32B32A32_SFLOAT, &f32_fp);
    CHECK((f32_fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0u,
          "DYN_F32_FMT", "f32_opt=0x%x", f32_fp.optimalTilingFeatures);
    VkImageFormatProperties f32_ifp;
    CHECK(fn_ifmt(pd, VK_FORMAT_R32G32B32A32_SFLOAT, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, 0u, &f32_ifp) == VK_SUCCESS &&
          f32_ifp.maxExtent.width == lm->maxImageDimension2D &&
          f32_ifp.maxArrayLayers == lm->maxImageArrayLayers,
          "DYN_IMG_FMT_LIMITS", "w=%u/%u lay=%u/%u sc=0x%x",
          f32_ifp.maxExtent.width, lm->maxImageDimension2D,
          f32_ifp.maxArrayLayers, lm->maxImageArrayLayers, f32_ifp.sampleCounts);
    return 0;
}

static int check_external_memory_darwin_contract(VkInstance inst, VkPhysicalDevice pd, VkDevice dev,
                                                 const VkDeviceCreateInfo *base_dci,
                                                 PFN_vkGetInstanceProcAddr gipa, PFN_vkCreateDevice fn_cdev,
                                                 PFN_vkGetDeviceProcAddr fn_gdpa) {
    PFN_vkEnumerateDeviceExtensionProperties fn_ede =
        (PFN_vkEnumerateDeviceExtensionProperties)gipa(inst, "vkEnumerateDeviceExtensionProperties");
    PFN_vkGetPhysicalDeviceImageFormatProperties2 fn_ifp2 =
        (PFN_vkGetPhysicalDeviceImageFormatProperties2)gipa(inst, "vkGetPhysicalDeviceImageFormatProperties2");
    PFN_vkGetPhysicalDeviceExternalBufferProperties fn_ebp =
        (PFN_vkGetPhysicalDeviceExternalBufferProperties)gipa(inst, "vkGetPhysicalDeviceExternalBufferProperties");
    uint32_t cnt = 0u;
    int has_extmem = 0, has_win32 = 0;
    CHECK(fn_ede && fn_ede(pd, NULL, &cnt, NULL) == VK_SUCCESS && cnt > 0u, "EXTMEM_ENUM", "enum count failed");
    VkExtensionProperties *exts = (VkExtensionProperties *)bs_mem_host_calloc(NULL, cnt, sizeof(*exts));
    CHECK(exts && fn_ede(pd, NULL, &cnt, exts) == VK_SUCCESS, "EXTMEM_ENUM_LIST", "enum list failed");
    for (uint32_t i = 0u; i < cnt; i++) {
        if (strcmp(exts[i].extensionName, "VK_KHR_external_memory") == 0) has_extmem = 1;
        if (strcmp(exts[i].extensionName, "VK_KHR_external_memory_win32") == 0) has_win32 = 1;
    }
    bs_mem_host_free(NULL, exts);
    CHECK(has_extmem && !has_win32, "EXTMEM_DARWIN_EXTS", "extmem=%d win32=%d", has_extmem, has_win32);

    const char *w32_ext = "VK_KHR_external_memory_win32";
    VkDeviceCreateInfo wdci = *base_dci;
    wdci.enabledExtensionCount = 1u; wdci.ppEnabledExtensionNames = &w32_ext;
    VkDevice bad_dev = VK_NULL_HANDLE;
    CHECK(fn_cdev(pd, &wdci, NULL, &bad_dev) == VK_ERROR_EXTENSION_NOT_PRESENT && bad_dev == VK_NULL_HANDLE,
          "EXTMEM_DARWIN_REJECT", "Darwin vkCreateDevice must reject VK_KHR_external_memory_win32");
    CHECK(!gipa(inst, "vkGetMemoryWin32HandleKHR") && !gipa(inst, "vkGetMemoryWin32HandlePropertiesKHR") &&
          !fn_gdpa(dev, "vkGetMemoryWin32HandleKHR") && !fn_gdpa(dev, "vkGetMemoryWin32HandlePropertiesKHR"),
          "EXTMEM_DARWIN_PROCS", "Darwin GIPA/GDPA must return NULL for Win32 handle procs");

    VkPhysicalDeviceExternalImageFormatInfo eifi = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO, NULL,
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT
    };
    VkPhysicalDeviceImageFormatInfo2 ifi2 = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, &eifi, VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, 0u
    };
    VkExternalImageFormatProperties eifp = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES };
    VkImageFormatProperties2 ifp2 = { .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, .pNext = &eifp };
    VkResult irc = fn_ifp2 ? fn_ifp2(pd, &ifi2, &ifp2) : VK_SUCCESS;
    VkPhysicalDeviceExternalBufferInfo ebi = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO, NULL, 0u,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT
    };
    VkExternalBufferProperties ebp = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES };
    if (fn_ebp) fn_ebp(pd, &ebi, &ebp);
    CHECK(irc == VK_ERROR_FORMAT_NOT_SUPPORTED && eifp.externalMemoryProperties.externalMemoryFeatures == 0u &&
          ebp.externalMemoryProperties.externalMemoryFeatures == 0u,
          "EXTMEM_DARWIN_CAPS", "irc=%d img_f=0x%x buf_f=0x%x", (int)irc,
          eifp.externalMemoryProperties.externalMemoryFeatures, ebp.externalMemoryProperties.externalMemoryFeatures);
    return 0;
}

static int check_bind_memory_status(VkDevice dev, PFN_vkGetDeviceProcAddr gdpa) {
    PFN_vkCreateBuffer fn_cb = (PFN_vkCreateBuffer)gdpa(dev, "vkCreateBuffer");
    PFN_vkDestroyBuffer fn_db = (PFN_vkDestroyBuffer)gdpa(dev, "vkDestroyBuffer");
    PFN_vkCreateImage fn_ci = (PFN_vkCreateImage)gdpa(dev, "vkCreateImage");
    PFN_vkDestroyImage fn_di = (PFN_vkDestroyImage)gdpa(dev, "vkDestroyImage");
    PFN_vkAllocateMemory fn_am = (PFN_vkAllocateMemory)gdpa(dev, "vkAllocateMemory");
    PFN_vkFreeMemory fn_fm = (PFN_vkFreeMemory)gdpa(dev, "vkFreeMemory");
    PFN_vkBindBufferMemory2 fn_bb2 = (PFN_vkBindBufferMemory2)gdpa(dev, "vkBindBufferMemory2");
    PFN_vkBindImageMemory2 fn_bi2 = (PFN_vkBindImageMemory2)gdpa(dev, "vkBindImageMemory2");
    CHECK(fn_cb && fn_db && fn_ci && fn_di && fn_am && fn_fm && fn_bb2 && fn_bi2,
          "M6_BIND_PROCS", "missing bind memory2 procs");

    VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = 65536u,
        .memoryTypeIndex = 1u
    };
    VkDeviceMemory mem = VK_NULL_HANDLE;
    CHECK(fn_am(dev, &mai, NULL, &mem) == VK_SUCCESS, "M6_BIND_ALLOC", "vkAllocateMemory failed");

    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = 256u,
        .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT
    };
    VkBuffer bufs[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
    for (uint32_t i = 0u; i < 2u; i++) {
        CHECK(fn_cb(dev, &bci, NULL, &bufs[i]) == VK_SUCCESS, "M6_BIND_BUF", "create buf %u failed", i);
    }
    VkResult br[2] = { VK_ERROR_UNKNOWN, VK_ERROR_UNKNOWN };
    VkBindMemoryStatus bs[2] = {
        { .sType = VK_STRUCTURE_TYPE_BIND_MEMORY_STATUS, .pResult = &br[0] },
        { .sType = VK_STRUCTURE_TYPE_BIND_MEMORY_STATUS, .pResult = &br[1] }
    };
    VkBindBufferMemoryInfo bbi[2] = {
        { .sType = VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO, .pNext = &bs[0], .buffer = bufs[0], .memory = mem, .memoryOffset = 0u },
        { .sType = VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO, .pNext = &bs[1], .buffer = bufs[1], .memory = mem, .memoryOffset = 4096u }
    };
    CHECK(fn_bb2(dev, 2u, bbi) == VK_SUCCESS && br[0] == VK_SUCCESS && br[1] == VK_SUCCESS,
          "M6_BIND_BUF_STATUS", "br0=%d br1=%d", (int)br[0], (int)br[1]);

    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .extent = { 16u, 16u, 1u },
        .mipLevels = 1u, .arrayLayers = 1u,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT
    };
    VkImage imgs[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
    for (uint32_t i = 0u; i < 2u; i++) {
        CHECK(fn_ci(dev, &ici, NULL, &imgs[i]) == VK_SUCCESS, "M6_BIND_IMG", "create img %u failed", i);
    }
    VkResult ir[2] = { VK_ERROR_UNKNOWN, VK_ERROR_UNKNOWN };
    VkBindMemoryStatus is[2] = {
        { .sType = VK_STRUCTURE_TYPE_BIND_MEMORY_STATUS, .pResult = &ir[0] },
        { .sType = VK_STRUCTURE_TYPE_BIND_MEMORY_STATUS, .pResult = &ir[1] }
    };
    VkBindImageMemoryInfo bii[2] = {
        { .sType = VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO, .pNext = &is[0], .image = imgs[0], .memory = mem, .memoryOffset = 8192u },
        { .sType = VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO, .pNext = &is[1], .image = imgs[1], .memory = mem, .memoryOffset = 24576u }
    };
    CHECK(fn_bi2(dev, 2u, bii) == VK_SUCCESS && ir[0] == VK_SUCCESS && ir[1] == VK_SUCCESS,
          "M6_BIND_IMG_STATUS", "ir0=%d ir1=%d", (int)ir[0], (int)ir[1]);

    for (uint32_t i = 0u; i < 2u; i++) { fn_di(dev, imgs[i], NULL); fn_db(dev, bufs[i], NULL); }
    fn_fm(dev, mem, NULL);
    return 0;
}

static int check_implicit_unmap_churn(VkDevice dev, PFN_vkGetDeviceProcAddr gdpa) {
    PFN_vkCreateImage fn_ci = (PFN_vkCreateImage)gdpa(dev, "vkCreateImage");
    PFN_vkDestroyImage fn_di = (PFN_vkDestroyImage)gdpa(dev, "vkDestroyImage");
    PFN_vkAllocateMemory fn_am = (PFN_vkAllocateMemory)gdpa(dev, "vkAllocateMemory");
    PFN_vkFreeMemory fn_fm = (PFN_vkFreeMemory)gdpa(dev, "vkFreeMemory");
    PFN_vkMapMemory fn_mm = (PFN_vkMapMemory)gdpa(dev, "vkMapMemory");
    CHECK(fn_ci && fn_di && fn_am && fn_fm && fn_mm, "IMPLICIT_UNMAP_PROCS", "missing mem procs");

    /* Destroy a linear image first to ensure vkDestroyImage does not open an uncommitted encoder. */
    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .extent = { 64u, 64u, 1u },
        .mipLevels = 1u, .arrayLayers = 1u,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_LINEAR,
        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT
    };
    VkImage img = VK_NULL_HANDLE;
    CHECK(fn_ci(dev, &ici, NULL, &img) == VK_SUCCESS, "IMPLICIT_UNMAP_IMG", "create linear img failed");
    fn_di(dev, img, NULL);

    /* 80 x 256 MiB = 20 GiB cumulative > 17.76 GiB budget; must immediately reclaim unbound slabs. */
    VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = 256ull * 1024ull * 1024ull,
        .memoryTypeIndex = 1u
    };
    for (uint32_t i = 0u; i < 80u; i++) {
        VkDeviceMemory mem = VK_NULL_HANDLE;
        VkResult r = fn_am(dev, &mai, NULL, &mem);
        CHECK(r == VK_SUCCESS && mem != VK_NULL_HANDLE,
              "IMPLICIT_UNMAP_CHURN", "iter=%u failed VkResult=%d", i, (int)r);
        void *p = NULL;
        CHECK(fn_mm(dev, mem, 0u, VK_WHOLE_SIZE, 0u, &p) == VK_SUCCESS && p != NULL,
              "IMPLICIT_UNMAP_MAP", "iter=%u map failed", i);
        ((volatile uint8_t *)p)[0] = (uint8_t)i;
        fn_fm(dev, mem, NULL);
    }
    return 0;
}

static int check_max_concurrent_image_views(VkDevice dev, PFN_vkGetDeviceProcAddr gdpa) {
    PFN_vkCreateImage fn_ci = (PFN_vkCreateImage)gdpa(dev, "vkCreateImage");
    PFN_vkDestroyImage fn_di = (PFN_vkDestroyImage)gdpa(dev, "vkDestroyImage");
    PFN_vkAllocateMemory fn_am = (PFN_vkAllocateMemory)gdpa(dev, "vkAllocateMemory");
    PFN_vkFreeMemory fn_fm = (PFN_vkFreeMemory)gdpa(dev, "vkFreeMemory");
    PFN_vkBindImageMemory fn_bi = (PFN_vkBindImageMemory)gdpa(dev, "vkBindImageMemory");
    PFN_vkCreateImageView fn_civ = (PFN_vkCreateImageView)gdpa(dev, "vkCreateImageView");
    PFN_vkDestroyImageView fn_div = (PFN_vkDestroyImageView)gdpa(dev, "vkDestroyImageView");
    CHECK(fn_ci && fn_di && fn_am && fn_fm && fn_bi && fn_civ && fn_div, "MAX_IV_PROCS", "missing iv procs");

    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .extent = { 16u, 16u, 1u },
        .mipLevels = 1u, .arrayLayers = 1u,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT
    };
    VkImage img = VK_NULL_HANDLE;
    CHECK(fn_ci(dev, &ici, NULL, &img) == VK_SUCCESS, "MAX_IV_IMG", "create img failed");
    VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = 65536u,
        .memoryTypeIndex = 1u
    };
    VkDeviceMemory mem = VK_NULL_HANDLE;
    CHECK(fn_am(dev, &mai, NULL, &mem) == VK_SUCCESS, "MAX_IV_ALLOC", "alloc failed");
    CHECK(fn_bi(dev, img, mem, 0u) == VK_SUCCESS, "MAX_IV_BIND", "bind failed");

    /* Bind a linear image so an uncommitted encoder is active (retire_f = host_frame_n + 1 > submitted),
     * then create & destroy 5 x 16,384 = 81,920 views (> 65,239 physical slots) without committing. */
    VkImageCreateInfo lci = ici;
    lci.tiling = VK_IMAGE_TILING_LINEAR;
    lci.usage  = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImage limg = VK_NULL_HANDLE;
    CHECK(fn_ci(dev, &lci, NULL, &limg) == VK_SUCCESS, "MAX_IV_LIMG", "create linear img failed");
    CHECK(fn_bi(dev, limg, mem, 0u) == VK_SUCCESS, "MAX_IV_LBIND", "bind linear img failed");

    const uint32_t kViews = 16384u;
    VkImageView *views = (VkImageView *)bs_mem_host_calloc(NULL, kViews, sizeof(VkImageView));
    CHECK(views != NULL, "MAX_IV_HOST", "calloc failed");
    VkImageViewCreateInfo vci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = img,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u }
    };
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (uint32_t wave = 0u; wave < 5u; wave++) {
        for (uint32_t i = 0u; i < kViews; i++) {
            VkResult r = fn_civ(dev, &vci, NULL, &views[i]);
            if (r != VK_SUCCESS || views[i] == VK_NULL_HANDLE) {
                for (uint32_t j = 0u; j < i; j++) fn_div(dev, views[j], NULL);
                bs_mem_host_free(NULL, views);
                fn_di(dev, limg, NULL);
                fn_di(dev, img, NULL);
                fn_fm(dev, mem, NULL);
                CHECK(0, "MAX_IV_CREATE", "wave=%u view=%u failed r=%d", wave, i, (int)r);
            }
        }
        for (uint32_t i = 0u; i < kViews; i++) fn_div(dev, views[i], NULL);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ms = (double)(t1.tv_sec - t0.tv_sec) * 1000.0 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6;
    bs_mem_host_free(NULL, views);
    fn_di(dev, limg, NULL);
    fn_di(dev, img, NULL);
    fn_fm(dev, mem, NULL);
    CHECK(ms < 15000.0, "MAX_IV_LATENCY", "5x16384 concurrent image views took %.1f ms (expected < 15000 ms)", ms);
    return 0;
}

typedef struct icd_xfer_procs {
    PFN_vkGetDeviceQueue      get_queue;
    PFN_vkCreateCommandPool   create_pool;
    PFN_vkDestroyCommandPool  destroy_pool;
    PFN_vkAllocateCommandBuffers alloc_cb;
    PFN_vkBeginCommandBuffer  begin_cb;
    PFN_vkEndCommandBuffer    end_cb;
    PFN_vkQueueSubmit         submit;
    PFN_vkQueueWaitIdle       wait_idle;
    PFN_vkCreateBuffer        create_buf;
    PFN_vkDestroyBuffer       destroy_buf;
    PFN_vkBindBufferMemory    bind_buf;
    PFN_vkCreateImage         create_img;
    PFN_vkDestroyImage        destroy_img;
    PFN_vkBindImageMemory     bind_img;
    PFN_vkAllocateMemory      alloc_mem;
    PFN_vkFreeMemory          free_mem;
    PFN_vkMapMemory           map_mem;
    PFN_vkUnmapMemory         unmap_mem;
    PFN_vkCmdCopyBufferToImage b2i;
    PFN_vkCmdCopyImageToBuffer i2b;
    PFN_vkCmdCopyImage        copy_img;
    PFN_vkCmdBlitImage        blit_img;
} icd_xfer_procs_t;

static int icd_load_xfer_procs(VkDevice dev, PFN_vkGetDeviceProcAddr gdpa, icd_xfer_procs_t *p) {
    p->get_queue    = (PFN_vkGetDeviceQueue)gdpa(dev, "vkGetDeviceQueue");
    p->create_pool  = (PFN_vkCreateCommandPool)gdpa(dev, "vkCreateCommandPool");
    p->destroy_pool = (PFN_vkDestroyCommandPool)gdpa(dev, "vkDestroyCommandPool");
    p->alloc_cb     = (PFN_vkAllocateCommandBuffers)gdpa(dev, "vkAllocateCommandBuffers");
    p->begin_cb     = (PFN_vkBeginCommandBuffer)gdpa(dev, "vkBeginCommandBuffer");
    p->end_cb       = (PFN_vkEndCommandBuffer)gdpa(dev, "vkEndCommandBuffer");
    p->submit       = (PFN_vkQueueSubmit)gdpa(dev, "vkQueueSubmit");
    p->wait_idle    = (PFN_vkQueueWaitIdle)gdpa(dev, "vkQueueWaitIdle");
    p->create_buf   = (PFN_vkCreateBuffer)gdpa(dev, "vkCreateBuffer");
    p->destroy_buf  = (PFN_vkDestroyBuffer)gdpa(dev, "vkDestroyBuffer");
    p->bind_buf     = (PFN_vkBindBufferMemory)gdpa(dev, "vkBindBufferMemory");
    p->create_img   = (PFN_vkCreateImage)gdpa(dev, "vkCreateImage");
    p->destroy_img  = (PFN_vkDestroyImage)gdpa(dev, "vkDestroyImage");
    p->bind_img     = (PFN_vkBindImageMemory)gdpa(dev, "vkBindImageMemory");
    p->alloc_mem    = (PFN_vkAllocateMemory)gdpa(dev, "vkAllocateMemory");
    p->free_mem     = (PFN_vkFreeMemory)gdpa(dev, "vkFreeMemory");
    p->map_mem      = (PFN_vkMapMemory)gdpa(dev, "vkMapMemory");
    p->unmap_mem    = (PFN_vkUnmapMemory)gdpa(dev, "vkUnmapMemory");
    p->b2i          = (PFN_vkCmdCopyBufferToImage)gdpa(dev, "vkCmdCopyBufferToImage");
    p->i2b          = (PFN_vkCmdCopyImageToBuffer)gdpa(dev, "vkCmdCopyImageToBuffer");
    p->copy_img     = (PFN_vkCmdCopyImage)gdpa(dev, "vkCmdCopyImage");
    p->blit_img     = (PFN_vkCmdBlitImage)gdpa(dev, "vkCmdBlitImage");
    return (p->get_queue && p->create_pool && p->destroy_pool && p->alloc_cb && p->begin_cb &&
            p->end_cb && p->submit && p->wait_idle && p->create_buf && p->destroy_buf &&
            p->bind_buf && p->create_img && p->destroy_img && p->bind_img && p->alloc_mem &&
            p->free_mem && p->map_mem && p->unmap_mem && p->b2i && p->i2b && p->copy_img &&
            p->blit_img) ? 0 : 1;
}

static int icd_make_bound_img(VkDevice dev, const icd_xfer_procs_t *p, VkFormat fmt,
                              uint32_t w, uint32_t h, VkImage *out_img, VkDeviceMemory *out_mem) {
    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = fmt, .extent = { w, h, 1u }, .mipLevels = 1u, .arrayLayers = 1u,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT
    };
    VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = 65536u, .memoryTypeIndex = 0u
    };
    if (p->create_img(dev, &ici, NULL, out_img) != VK_SUCCESS) return 1;
    if (p->alloc_mem(dev, &mai, NULL, out_mem) != VK_SUCCESS) return 1;
    return (p->bind_img(dev, *out_img, *out_mem, 0u) == VK_SUCCESS) ? 0 : 1;
}

static int icd_make_host_buf(VkDevice dev, const icd_xfer_procs_t *p, uint32_t bytes,
                             VkBuffer *out_buf, VkDeviceMemory *out_mem, void **out_ptr) {
    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = bytes,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT
    };
    VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = bytes, .memoryTypeIndex = 1u
    };
    if (p->create_buf(dev, &bci, NULL, out_buf) != VK_SUCCESS) return 1;
    if (p->alloc_mem(dev, &mai, NULL, out_mem) != VK_SUCCESS) return 1;
    if (p->bind_buf(dev, *out_buf, *out_mem, 0u) != VK_SUCCESS) return 1;
    return (p->map_mem(dev, *out_mem, 0u, bytes, 0u, out_ptr) == VK_SUCCESS && *out_ptr) ? 0 : 1;
}

static int check_e5b9g9r9_copy_exact(VkDevice dev, const icd_xfer_procs_t *p,
                                     VkQueue q, VkCommandBuffer cb) {
    const uint32_t kW = 64u, kH = 64u, kPx = kW * kH, kBytes = kPx * 4u;
    VkImage img_e5 = VK_NULL_HANDLE, img_rgba = VK_NULL_HANDLE;
    VkDeviceMemory m_e5 = VK_NULL_HANDLE, m_rgba = VK_NULL_HANDLE;
    VkBuffer sb = VK_NULL_HANDLE, db = VK_NULL_HANDLE;
    VkDeviceMemory sm = VK_NULL_HANDLE, dm = VK_NULL_HANDLE;
    void *sp = NULL, *dp = NULL;
    CHECK(icd_make_bound_img(dev, p, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, kW, kH, &img_e5, &m_e5) == 0 &&
          icd_make_bound_img(dev, p, VK_FORMAT_R8G8B8A8_UNORM, kW, kH, &img_rgba, &m_rgba) == 0 &&
          icd_make_host_buf(dev, p, kBytes, &sb, &sm, &sp) == 0 &&
          icd_make_host_buf(dev, p, kBytes, &db, &dm, &dp) == 0,
          "E5B9_SETUP", "failed to create E5B9G9R9 copy resources");

    const uint32_t kPat[4] = { 0x88040404u, 0xaa444444u, 0x00000001u, 0xf8000001u };
    uint32_t *su = (uint32_t *)sp;
    uint32_t *du = (uint32_t *)dp;
    for (uint32_t i = 0u; i < kPx; i++) { su[i] = kPat[i & 3u]; du[i] = 0xDDDDDDDDu; }

    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VkBufferImageCopy bic = {
        .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, .imageExtent = { kW, kH, 1u }
    };
    VkImageCopy ic = {
        .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u },
        .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, .extent = { kW, kH, 1u }
    };
    CHECK(p->begin_cb(cb, &bi) == VK_SUCCESS, "E5B9_BEGIN", "begin_cb failed");
    p->b2i(cb, sb, img_e5, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &bic);
    p->copy_img(cb, img_e5, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                img_rgba, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &ic);
    p->i2b(cb, img_rgba, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, db, 1u, &bic);
    CHECK(p->end_cb(cb) == VK_SUCCESS, "E5B9_END", "end_cb failed");
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1u, .pCommandBuffers = &cb };
    CHECK(p->submit(q, 1u, &si, VK_NULL_HANDLE) == VK_SUCCESS && p->wait_idle(q) == VK_SUCCESS,
          "E5B9_SUBMIT", "submit/wait failed");

    uint32_t diffs = 0u, f_exp = 0u, f_got = 0u;
    for (uint32_t i = 0u; i < kPx; i++) {
        if (du[i] != su[i]) { if (!diffs) { f_exp = su[i]; f_got = du[i]; } diffs++; }
    }
    p->unmap_mem(dev, sm); p->unmap_mem(dev, dm);
    p->destroy_buf(dev, sb, NULL); p->destroy_buf(dev, db, NULL);
    p->free_mem(dev, sm, NULL); p->free_mem(dev, dm, NULL);
    p->destroy_img(dev, img_e5, NULL); p->destroy_img(dev, img_rgba, NULL);
    p->free_mem(dev, m_e5, NULL); p->free_mem(dev, m_rgba, NULL);
    CHECK(diffs == 0u, "E5B9_BIT_EXACT", "diffs=%u first exp=0x%08x got=0x%08x", diffs, f_exp, f_got);
    return 0;
}

static int check_bgra4_to_rgba4_blit(VkDevice dev, const icd_xfer_procs_t *p,
                                     VkQueue q, VkCommandBuffer cb) {
    const uint32_t kW = 16u, kH = 16u, kPx = kW * kH, kBytes = kPx * 2u;
    VkImage img_bgra = VK_NULL_HANDLE, img_rgba = VK_NULL_HANDLE;
    VkDeviceMemory m_bgra = VK_NULL_HANDLE, m_rgba = VK_NULL_HANDLE;
    VkBuffer sb = VK_NULL_HANDLE, db = VK_NULL_HANDLE;
    VkDeviceMemory sm = VK_NULL_HANDLE, dm = VK_NULL_HANDLE;
    void *sp = NULL, *dp = NULL;
    CHECK(icd_make_bound_img(dev, p, VK_FORMAT_B4G4R4A4_UNORM_PACK16, kW, kH, &img_bgra, &m_bgra) == 0 &&
          icd_make_bound_img(dev, p, VK_FORMAT_R4G4B4A4_UNORM_PACK16, kW, kH, &img_rgba, &m_rgba) == 0 &&
          icd_make_host_buf(dev, p, kBytes, &sb, &sm, &sp) == 0 &&
          icd_make_host_buf(dev, p, kBytes, &db, &dm, &dp) == 0,
          "BGRA4_SETUP", "failed to create B4G4R4A4->R4G4B4A4 blit resources");

    /* B4G4R4A4: B=1, G=4, R=15, A=15 -> 0x14FF; R4G4B4A4 expected: R=15, G=4, B=1, A=15 -> 0xF41F. */
    const uint16_t kSrcPx = 0x14FFu, kExpPx = 0xF41Fu;
    uint16_t *su = (uint16_t *)sp;
    uint16_t *du = (uint16_t *)dp;
    for (uint32_t i = 0u; i < kPx; i++) su[i] = kSrcPx;

    VkBufferImageCopy bic = {
        .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, .imageExtent = { kW, kH, 1u }
    };
    VkImageBlit bl = {
        .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u },
        .srcOffsets = { { 0, 0, 0 }, { (int32_t)kW, (int32_t)kH, 1 } },
        .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u },
        .dstOffsets = { { 0, 0, 0 }, { (int32_t)kW, (int32_t)kH, 1 } }
    };
    uint32_t bad = 0u, bad_filter = 0u;
    uint16_t first_got = 0u;
    for (uint32_t f = 0u; f < 2u; f++) {
        for (uint32_t i = 0u; i < kPx; i++) du[i] = 0u;
        VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        CHECK(p->begin_cb(cb, &bi) == VK_SUCCESS, "BGRA4_BEGIN", "begin_cb failed");
        p->b2i(cb, sb, img_bgra, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &bic);
        p->blit_img(cb, img_bgra, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    img_rgba, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &bl,
                    f ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
        p->i2b(cb, img_rgba, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, db, 1u, &bic);
        CHECK(p->end_cb(cb) == VK_SUCCESS, "BGRA4_END", "end_cb failed");
        VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1u, .pCommandBuffers = &cb };
        CHECK(p->submit(q, 1u, &si, VK_NULL_HANDLE) == VK_SUCCESS && p->wait_idle(q) == VK_SUCCESS,
              "BGRA4_SUBMIT", "submit/wait failed");
        for (uint32_t i = 0u; i < kPx; i++) {
            if (du[i] != kExpPx) {
                if (!bad) { first_got = du[i]; bad_filter = f; }
                bad++;
            }
        }
    }
    p->unmap_mem(dev, sm); p->unmap_mem(dev, dm);
    p->destroy_buf(dev, sb, NULL); p->destroy_buf(dev, db, NULL);
    p->free_mem(dev, sm, NULL); p->free_mem(dev, dm, NULL);
    p->destroy_img(dev, img_bgra, NULL); p->destroy_img(dev, img_rgba, NULL);
    p->free_mem(dev, m_bgra, NULL); p->free_mem(dev, m_rgba, NULL);
    CHECK(bad == 0u, "BGRA4_BLIT_SWIZZLE", "bad=%u filter=%u exp=0x%04x got=0x%04x",
          bad, bad_filter, (unsigned)kExpPx, (unsigned)first_got);
    return 0;
}

static int check_copy_and_blit_contracts(VkDevice dev, PFN_vkGetDeviceProcAddr gdpa) {
    icd_xfer_procs_t p;
    CHECK(icd_load_xfer_procs(dev, gdpa, &p) == 0, "XFER_PROCS", "missing transfer procs");
    VkQueue q = VK_NULL_HANDLE;
    p.get_queue(dev, 0u, 0u, &q);
    VkCommandPoolCreateInfo cpci = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT
    };
    VkCommandPool pool = VK_NULL_HANDLE;
    CHECK(p.create_pool(dev, &cpci, NULL, &pool) == VK_SUCCESS, "XFER_POOL", "create pool failed");
    VkCommandBufferAllocateInfo cbai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1u
    };
    VkCommandBuffer cb = VK_NULL_HANDLE;
    CHECK(p.alloc_cb(dev, &cbai, &cb) == VK_SUCCESS, "XFER_CB", "alloc cb failed");
    int rc = check_e5b9g9r9_copy_exact(dev, &p, q, cb);
    if (rc == 0) rc = check_bgra4_to_rgba4_blit(dev, &p, q, cb);
    p.destroy_pool(dev, pool, NULL);
    return rc;
}

static int check_p6f4_image_contracts(VkInstance inst, VkPhysicalDevice pd, VkDevice dev,
                                      pfn_icd_gipa_t gipa, PFN_vkGetDeviceProcAddr gdpa) {
    /* F4-4: Linear HOST_IMAGE_TRANSFER bit + VkHostImageCopyDevicePerformanceQuery pNext. */
    PFN_vkGetPhysicalDeviceFormatProperties2 fn_fp2 =
        (PFN_vkGetPhysicalDeviceFormatProperties2)gipa(inst, "vkGetPhysicalDeviceFormatProperties2");
    PFN_vkGetPhysicalDeviceImageFormatProperties2 fn_ifp2 =
        (PFN_vkGetPhysicalDeviceImageFormatProperties2)gipa(inst, "vkGetPhysicalDeviceImageFormatProperties2");
    CHECK(fn_fp2 && fn_ifp2, "P6F4_4_PROCS", "missing format query procs");
    VkFormatProperties3 fp3 = { .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3 };
    VkFormatProperties2 fp2 = { .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, .pNext = &fp3 };
    fn_fp2(pd, VK_FORMAT_R8G8B8A8_UNORM, &fp2);
    CHECK((fp3.linearTilingFeatures & VK_FORMAT_FEATURE_2_HOST_IMAGE_TRANSFER_BIT) != 0ull,
          "P6F4_4_LINEAR_HIC_BIT", "linearTilingFeatures=0x%llx",
          (unsigned long long)fp3.linearTilingFeatures);
    VkPhysicalDeviceImageFormatInfo2 ifi = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
        .format = VK_FORMAT_BC1_RGB_UNORM_BLOCK, .type = VK_IMAGE_TYPE_2D,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_HOST_TRANSFER_BIT
    };
    VkHostImageCopyDevicePerformanceQuery perf = {
        .sType = VK_STRUCTURE_TYPE_HOST_IMAGE_COPY_DEVICE_PERFORMANCE_QUERY
    };
    VkImageFormatProperties2 ifp = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, .pNext = &perf
    };
    CHECK(fn_ifp2(pd, &ifi, &ifp) == VK_SUCCESS &&
          perf.optimalDeviceAccess == VK_TRUE && perf.identicalMemoryLayout == VK_TRUE,
          "P6F4_4_HIC_PERF_QUERY", "opt=%u ident=%u",
          (unsigned)perf.optimalDeviceAccess, (unsigned)perf.identicalMemoryLayout);

    icd_xfer_procs_t p;
    CHECK(icd_load_xfer_procs(dev, gdpa, &p) == 0, "P6F4_XFER_PROCS", "missing xfer procs");
    VkQueue q = VK_NULL_HANDLE;
    p.get_queue(dev, 0u, 0u, &q);
    VkCommandPoolCreateInfo cpci = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT
    };
    VkCommandPool pool = VK_NULL_HANDLE;
    CHECK(p.create_pool(dev, &cpci, NULL, &pool) == VK_SUCCESS, "P6F4_POOL", "create pool failed");
    VkCommandBufferAllocateInfo cbai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1u
    };
    VkCommandBuffer cb = VK_NULL_HANDLE;
    CHECK(p.alloc_cb(dev, &cbai, &cb) == VK_SUCCESS, "P6F4_CB", "alloc cb failed");

    /* F4-2: 0-attachment VkRenderPass with clearValueCount >= 1 must ignore clears cleanly. */
    PFN_vkCreateRenderPass fn_crp = (PFN_vkCreateRenderPass)gdpa(dev, "vkCreateRenderPass");
    PFN_vkDestroyRenderPass fn_drp = (PFN_vkDestroyRenderPass)gdpa(dev, "vkDestroyRenderPass");
    PFN_vkCreateFramebuffer fn_cfb = (PFN_vkCreateFramebuffer)gdpa(dev, "vkCreateFramebuffer");
    PFN_vkDestroyFramebuffer fn_dfb = (PFN_vkDestroyFramebuffer)gdpa(dev, "vkDestroyFramebuffer");
    PFN_vkCmdBeginRenderPass fn_brp = (PFN_vkCmdBeginRenderPass)gdpa(dev, "vkCmdBeginRenderPass");
    PFN_vkCmdEndRenderPass fn_erp = (PFN_vkCmdEndRenderPass)gdpa(dev, "vkCmdEndRenderPass");
    CHECK(fn_crp && fn_drp && fn_cfb && fn_dfb && fn_brp && fn_erp, "P6F4_2_PROCS", "missing RP procs");
    VkSubpassDescription sp0 = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS };
    VkRenderPassCreateInfo rpci = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .subpassCount = 1u, .pSubpasses = &sp0
    };
    VkRenderPass rp0 = VK_NULL_HANDLE;
    VkFramebuffer fb0 = VK_NULL_HANDLE;
    CHECK(fn_crp(dev, &rpci, NULL, &rp0) == VK_SUCCESS, "P6F4_2_CREATE_RP", "create 0-att RP failed");
    VkFramebufferCreateInfo fbci = {
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = rp0,
        .width = 16u, .height = 16u, .layers = 1u
    };
    CHECK(fn_cfb(dev, &fbci, NULL, &fb0) == VK_SUCCESS, "P6F4_2_CREATE_FB", "create 0-att FB failed");
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VkClearValue cv = { .color = { .float32 = { 1.0f, 0.0f, 0.0f, 1.0f } } };
    VkRenderPassBeginInfo rpbi = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp0, .framebuffer = fb0,
        .renderArea = { { 0, 0 }, { 16u, 16u } }, .clearValueCount = 1u, .pClearValues = &cv
    };
    CHECK(p.begin_cb(cb, &bi) == VK_SUCCESS, "P6F4_2_BEGIN", "begin_cb failed");
    fn_brp(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    fn_erp(cb);
    CHECK(p.end_cb(cb) == VK_SUCCESS, "P6F4_2_END", "end_cb failed");
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1u, .pCommandBuffers = &cb };
    CHECK(p.submit(q, 1u, &si, VK_NULL_HANDLE) == VK_SUCCESS && p.wait_idle(q) == VK_SUCCESS,
          "P6F4_2_SUBMIT", "0-att RP with clears submit failed");
    fn_dfb(dev, fb0, NULL); fn_drp(dev, rp0, NULL);

    /* F4-3: Tight last-row span (3*128 + 16*4 = 448B) with bufferRowLength=32 must not clip/OOB. */
    const uint32_t kTightBytes = 3u * 128u + 16u * 4u; /* 448B < 4*128=512B */
    VkImage img_t = VK_NULL_HANDLE; VkDeviceMemory mem_t = VK_NULL_HANDLE;
    VkBuffer sb = VK_NULL_HANDLE, db = VK_NULL_HANDLE;
    VkDeviceMemory sm = VK_NULL_HANDLE, dm = VK_NULL_HANDLE;
    void *sp_ptr = NULL, *dp_ptr = NULL;
    CHECK(icd_make_bound_img(dev, &p, VK_FORMAT_R8G8B8A8_UNORM, 16u, 4u, &img_t, &mem_t) == 0 &&
          icd_make_host_buf(dev, &p, kTightBytes, &sb, &sm, &sp_ptr) == 0 &&
          icd_make_host_buf(dev, &p, kTightBytes, &db, &dm, &dp_ptr) == 0,
          "P6F4_3_SETUP", "failed tight-copy setup");
    uint32_t *su = (uint32_t *)sp_ptr, *du = (uint32_t *)dp_ptr;
    bs_mem_zero(NULL, sp_ptr, kTightBytes); bs_mem_zero(NULL, dp_ptr, kTightBytes);
    for (uint32_t y = 0u; y < 4u; y++) {
        for (uint32_t x = 0u; x < 16u; x++) su[y * 32u + x] = 0xFF000000u | (y << 16) | (x << 8) | 0x5Au;
    }
    VkBufferImageCopy bic = {
        .bufferRowLength = 32u, .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u },
        .imageExtent = { 16u, 4u, 1u }
    };
    CHECK(p.begin_cb(cb, &bi) == VK_SUCCESS, "P6F4_3_BEGIN", "begin_cb failed");
    p.b2i(cb, sb, img_t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &bic);
    p.i2b(cb, img_t, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, db, 1u, &bic);
    CHECK(p.end_cb(cb) == VK_SUCCESS && p.submit(q, 1u, &si, VK_NULL_HANDLE) == VK_SUCCESS &&
          p.wait_idle(q) == VK_SUCCESS, "P6F4_3_SUBMIT", "tight-copy submit failed");
    uint32_t t_diffs = 0u;
    for (uint32_t y = 0u; y < 4u; y++) {
        for (uint32_t x = 0u; x < 16u; x++) if (du[y * 32u + x] != su[y * 32u + x]) t_diffs++;
    }
    p.unmap_mem(dev, sm); p.unmap_mem(dev, dm);
    p.destroy_buf(dev, sb, NULL); p.destroy_buf(dev, db, NULL);
    p.free_mem(dev, sm, NULL); p.free_mem(dev, dm, NULL);
    p.destroy_img(dev, img_t, NULL); p.free_mem(dev, mem_t, NULL);
    p.destroy_pool(dev, pool, NULL);
    CHECK(t_diffs == 0u, "P6F4_3_TIGHT_LAST_ROW", "diffs=%u across 4x16 tight copy", t_diffs);

    /* F4-5: Large 2048x2048 (16 MiB > 8 MiB chunk) host image copy Y-strip round-trip. */
    PFN_vkTransitionImageLayout fn_til = (PFN_vkTransitionImageLayout)gdpa(dev, "vkTransitionImageLayout");
    PFN_vkCopyMemoryToImage fn_m2i = (PFN_vkCopyMemoryToImage)gdpa(dev, "vkCopyMemoryToImage");
    PFN_vkCopyImageToMemory fn_i2m = (PFN_vkCopyImageToMemory)gdpa(dev, "vkCopyImageToMemory");
    PFN_vkGetImageMemoryRequirements fn_imr = (PFN_vkGetImageMemoryRequirements)gdpa(dev, "vkGetImageMemoryRequirements");
    CHECK(fn_til && fn_m2i && fn_i2m && fn_imr, "P6F4_5_PROCS", "missing HIC procs");
    const uint32_t kLW = 2048u, kLH = 2048u, kLBytes = kLW * kLH * 4u;
    VkImageCreateInfo lici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = { kLW, kLH, 1u }, .mipLevels = 1u,
        .arrayLayers = 1u, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_HOST_TRANSFER_BIT
    };
    VkImage img_l = VK_NULL_HANDLE; VkDeviceMemory mem_l = VK_NULL_HANDLE;
    CHECK(p.create_img(dev, &lici, NULL, &img_l) == VK_SUCCESS, "P6F4_5_IMG", "create 2048x2048 failed");
    VkMemoryRequirements lmr = {0}; fn_imr(dev, img_l, &lmr);
    VkMemoryAllocateInfo lmai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = lmr.size, .memoryTypeIndex = 0u
    };
    CHECK(p.alloc_mem(dev, &lmai, NULL, &mem_l) == VK_SUCCESS &&
          p.bind_img(dev, img_l, mem_l, 0u) == VK_SUCCESS, "P6F4_5_MEM", "bind 2048x2048 failed");
    VkHostImageLayoutTransitionInfo til = {
        .sType = VK_STRUCTURE_TYPE_HOST_IMAGE_LAYOUT_TRANSITION_INFO, .image = img_l,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u }
    };
    CHECK(fn_til(dev, 1u, &til) == VK_SUCCESS, "P6F4_5_TRANS", "vkTransitionImageLayout failed");
    uint32_t *hsrc = (uint32_t *)bs_mem_host_alloc(NULL, kLBytes, 16u);
    uint32_t *hdst = (uint32_t *)bs_mem_host_alloc(NULL, kLBytes, 16u);
    CHECK(hsrc && hdst, "P6F4_5_HOST_ALLOC", "16 MiB host alloc failed");
    bs_mem_zero(NULL, hsrc, kLBytes); bs_mem_zero(NULL, hdst, kLBytes);
    const uint32_t kRows[3] = { 0u, 1024u, 2047u };
    for (uint32_t r = 0u; r < 3u; r++) {
        hsrc[kRows[r] * kLW + r * 37u] = 0xAA001100u + r * 0x00110022u;
    }
    VkMemoryToImageCopy m2i_r = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_TO_IMAGE_COPY, .pHostPointer = hsrc,
        .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, .imageExtent = { kLW, kLH, 1u }
    };
    VkCopyMemoryToImageInfo m2i = {
        .sType = VK_STRUCTURE_TYPE_COPY_MEMORY_TO_IMAGE_INFO, .dstImage = img_l,
        .dstImageLayout = VK_IMAGE_LAYOUT_GENERAL, .regionCount = 1u, .pRegions = &m2i_r
    };
    VkImageToMemoryCopy i2m_r = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_TO_MEMORY_COPY, .pHostPointer = hdst,
        .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, .imageExtent = { kLW, kLH, 1u }
    };
    VkCopyImageToMemoryInfo i2m = {
        .sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO, .srcImage = img_l,
        .srcImageLayout = VK_IMAGE_LAYOUT_GENERAL, .regionCount = 1u, .pRegions = &i2m_r
    };
    CHECK(fn_m2i(dev, &m2i) == VK_SUCCESS && fn_i2m(dev, &i2m) == VK_SUCCESS,
          "P6F4_5_HIC_COPY", "16 MiB HIC round-trip failed");
    uint32_t l_diffs = 0u;
    for (uint32_t r = 0u; r < 3u; r++) {
        uint32_t idx = kRows[r] * kLW + r * 37u;
        if (hdst[idx] != hsrc[idx]) l_diffs++;
    }
    bs_mem_host_free(NULL, hsrc); bs_mem_host_free(NULL, hdst);
    p.destroy_img(dev, img_l, NULL); p.free_mem(dev, mem_l, NULL);
    CHECK(l_diffs == 0u, "P6F4_5_LARGE_HIC_EXACT", "16 MiB strip sentinel diffs=%u", l_diffs);
    return 0;
}

typedef struct f1_att_img {
    VkImage        img;
    VkDeviceMemory mem;
    VkImageView    view;
} f1_att_img_t;

typedef struct f1_procs {
    icd_xfer_procs_t               x;
    PFN_vkCreateImageView          create_view;
    PFN_vkDestroyImageView         destroy_view;
    PFN_vkCreateShaderModule       create_sm;
    PFN_vkDestroyShaderModule      destroy_sm;
    PFN_vkCreatePipelineLayout     create_pl;
    PFN_vkDestroyPipelineLayout    destroy_pl;
    PFN_vkCreateGraphicsPipelines  create_gp;
    PFN_vkDestroyPipeline          destroy_pipe;
    PFN_vkCmdBeginRendering        begin_ren;
    PFN_vkCmdEndRendering          end_ren;
    PFN_vkCmdBindPipeline          bind_pipe;
    PFN_vkCmdSetDepthTestEnable    set_depth_en;
    PFN_vkCmdDraw                  draw;
} f1_procs_t;

static int f1_load_procs(VkDevice dev, PFN_vkGetDeviceProcAddr gdpa, f1_procs_t *fp) {
    if (icd_load_xfer_procs(dev, gdpa, &fp->x) != 0) return 1;
    fp->create_view  = (PFN_vkCreateImageView)gdpa(dev, "vkCreateImageView");
    fp->destroy_view = (PFN_vkDestroyImageView)gdpa(dev, "vkDestroyImageView");
    fp->create_sm    = (PFN_vkCreateShaderModule)gdpa(dev, "vkCreateShaderModule");
    fp->destroy_sm   = (PFN_vkDestroyShaderModule)gdpa(dev, "vkDestroyShaderModule");
    fp->create_pl    = (PFN_vkCreatePipelineLayout)gdpa(dev, "vkCreatePipelineLayout");
    fp->destroy_pl   = (PFN_vkDestroyPipelineLayout)gdpa(dev, "vkDestroyPipelineLayout");
    fp->create_gp    = (PFN_vkCreateGraphicsPipelines)gdpa(dev, "vkCreateGraphicsPipelines");
    fp->destroy_pipe = (PFN_vkDestroyPipeline)gdpa(dev, "vkDestroyPipeline");
    fp->begin_ren    = (PFN_vkCmdBeginRendering)gdpa(dev, "vkCmdBeginRendering");
    fp->end_ren      = (PFN_vkCmdEndRendering)gdpa(dev, "vkCmdEndRendering");
    fp->bind_pipe    = (PFN_vkCmdBindPipeline)gdpa(dev, "vkCmdBindPipeline");
    fp->set_depth_en = (PFN_vkCmdSetDepthTestEnable)gdpa(dev, "vkCmdSetDepthTestEnable");
    fp->draw         = (PFN_vkCmdDraw)gdpa(dev, "vkCmdDraw");
    return (fp->create_view && fp->destroy_view && fp->create_sm && fp->destroy_sm &&
            fp->create_pl && fp->destroy_pl && fp->create_gp && fp->destroy_pipe &&
            fp->begin_ren && fp->end_ren && fp->bind_pipe && fp->set_depth_en && fp->draw) ? 0 : 1;
}

static int f1_make_att(VkDevice dev, const f1_procs_t *fp, VkFormat fmt, int is_depth, f1_att_img_t *out) {
    bs_mem_zero(NULL, out, sizeof(*out));
    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = fmt, .extent = { 16u, 16u, 1u }, .mipLevels = 1u, .arrayLayers = 1u,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = (is_depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) |
                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT
    };
    VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = 65536u, .memoryTypeIndex = 0u
    };
    if (fp->x.create_img(dev, &ici, NULL, &out->img) != VK_SUCCESS ||
        fp->x.alloc_mem(dev, &mai, NULL, &out->mem) != VK_SUCCESS ||
        fp->x.bind_img(dev, out->img, out->mem, 0u) != VK_SUCCESS) return 1;
    VkImageViewCreateInfo vci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = out->img,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = fmt,
        .subresourceRange = { is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u }
    };
    return (fp->create_view(dev, &vci, NULL, &out->view) == VK_SUCCESS) ? 0 : 1;
}

static void f1_destroy_att(VkDevice dev, const f1_procs_t *fp, f1_att_img_t *a) {
    if (a->view) fp->destroy_view(dev, a->view, NULL);
    if (a->img)  fp->x.destroy_img(dev, a->img, NULL);
    if (a->mem)  fp->x.free_mem(dev, a->mem, NULL);
}

static VkPipeline f1_make_pipe(VkDevice dev, const f1_procs_t *fp, VkPipelineLayout pl,
                               VkShaderModule vs, VkShaderModule fs, uint32_t c_cnt,
                               const VkFormat *c_fmts, VkFormat d_fmt, int dyn_depth_en) {
    VkPipelineShaderStageCreateInfo stg[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", NULL },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", NULL }
    };
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
    };
    VkViewport vp = { 0.0f, 0.0f, 16.0f, 16.0f, 0.0f, 1.0f };
    VkRect2D sc = { { 0, 0 }, { 16u, 16u } };
    VkPipelineViewportStateCreateInfo vps = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1u, .pViewports = &vp, .scissorCount = 1u, .pScissors = &sc
    };
    VkPipelineRasterizationStateCreateInfo rs = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
        .frontFace = VK_FRONT_FACE_CLOCKWISE, .lineWidth = 1.0f
    };
    VkPipelineMultisampleStateCreateInfo ms = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT
    };
    VkPipelineDepthStencilStateCreateInfo ds = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = dyn_depth_en ? VK_TRUE : VK_FALSE,
        .depthWriteEnable = dyn_depth_en ? VK_TRUE : VK_FALSE,
        .depthCompareOp = VK_COMPARE_OP_ALWAYS
    };
    VkPipelineColorBlendAttachmentState cba[2] = {
        { .colorWriteMask = 0xFu }, { .colorWriteMask = 0xFu }
    };
    VkPipelineColorBlendStateCreateInfo cbs = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = c_cnt, .pAttachments = cba
    };
    VkDynamicState dstates[1] = { VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE };
    VkPipelineDynamicStateCreateInfo dsci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = dyn_depth_en ? 1u : 0u, .pDynamicStates = dstates
    };
    VkPipelineRenderingCreateInfo prci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = c_cnt, .pColorAttachmentFormats = c_fmts,
        .depthAttachmentFormat = d_fmt, .stencilAttachmentFormat = VK_FORMAT_UNDEFINED
    };
    VkGraphicsPipelineCreateInfo gpci = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &prci,
        .stageCount = 2u, .pStages = stg, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vps, .pRasterizationState = &rs, .pMultisampleState = &ms,
        .pDepthStencilState = (d_fmt != VK_FORMAT_UNDEFINED) ? &ds : NULL,
        .pColorBlendState = &cbs, .pDynamicState = dyn_depth_en ? &dsci : NULL, .layout = pl
    };
    VkPipeline pipe = VK_NULL_HANDLE;
    return (fp->create_gp(dev, VK_NULL_HANDLE, 1u, &gpci, NULL, &pipe) == VK_SUCCESS) ? pipe : VK_NULL_HANDLE;
}

static int check_dyn_rendering_unused_attachments(VkInstance inst, VkPhysicalDevice pd, pfn_icd_gipa_t gipa,
                                                  PFN_vkCreateDevice fn_create_dev,
                                                  PFN_vkDestroyDevice fn_destroy_dev,
                                                  PFN_vkGetDeviceProcAddr fn_gdpa) {
    (void)k_spv_add_comp; (void)k_spv_tri_frag; (void)k_spv_discard_half_frag; (void)k_spv_fragdepth_frag;
    PFN_vkEnumerateDeviceExtensionProperties fn_enum_ext =
        (PFN_vkEnumerateDeviceExtensionProperties)gipa(inst, "vkEnumerateDeviceExtensionProperties");
    PFN_vkGetPhysicalDeviceFeatures2 fn_feats2 =
        (PFN_vkGetPhysicalDeviceFeatures2)gipa(inst, "vkGetPhysicalDeviceFeatures2");
    CHECK(fn_enum_ext && fn_feats2, "F1_PROCS", "missing ext/features2 procs");

    uint32_t ext_cnt = 0u;
    CHECK(fn_enum_ext(pd, NULL, &ext_cnt, NULL) == VK_SUCCESS && ext_cnt > 0u, "F1_EXT_CNT", "ext_cnt=%u", ext_cnt);
    VkExtensionProperties *exts = (VkExtensionProperties *)bs_mem_host_calloc(NULL, ext_cnt, sizeof(*exts));
    CHECK(exts != NULL && fn_enum_ext(pd, NULL, &ext_cnt, exts) == VK_SUCCESS, "F1_EXT_LIST", "enum exts failed");
    int found_ext = 0;
    for (uint32_t i = 0u; i < ext_cnt; i++) {
        if (strcmp(exts[i].extensionName, "VK_EXT_dynamic_rendering_unused_attachments") == 0 &&
            exts[i].specVersion >= 1u) {
            found_ext = 1;
            break;
        }
    }
    bs_mem_host_free(NULL, exts);
    CHECK(found_ext, "F1_EXT_ADVERTISED", "VK_EXT_dynamic_rendering_unused_attachments not advertised");

    VkPhysicalDeviceDynamicRenderingUnusedAttachmentsFeaturesEXT ua_f = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_FEATURES_EXT
    };
    VkPhysicalDeviceFeatures2 f2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &ua_f };
    fn_feats2(pd, &f2);
    CHECK(ua_f.dynamicRenderingUnusedAttachments == VK_TRUE, "F1_FEAT_TRUE",
          "dynamicRenderingUnusedAttachments=%u", ua_f.dynamicRenderingUnusedAttachments);

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1u, .pQueuePriorities = &qprio
    };
    VkPhysicalDeviceVulkan13Features f13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .pNext = &ua_f, .dynamicRendering = VK_TRUE
    };
    const char *req_ext = "VK_EXT_dynamic_rendering_unused_attachments";
    VkDeviceCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &f13,
        .queueCreateInfoCount = 1u, .pQueueCreateInfos = &qci,
        .enabledExtensionCount = 1u, .ppEnabledExtensionNames = &req_ext
    };
    VkDevice dev = VK_NULL_HANDLE;
    CHECK(fn_create_dev(pd, &dci, NULL, &dev) == VK_SUCCESS && dev != VK_NULL_HANDLE,
          "F1_CREATE_DEV", "vkCreateDevice with unused_attachments failed");

    f1_procs_t fp;
    CHECK(f1_load_procs(dev, fn_gdpa, &fp) == 0, "F1_DEV_PROCS", "missing device procs");
    VkQueue q = VK_NULL_HANDLE; fp.x.get_queue(dev, 0u, 0u, &q);
    VkCommandPool pool = VK_NULL_HANDLE; VkCommandBuffer cb = VK_NULL_HANDLE;
    VkCommandPoolCreateInfo cpci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    CHECK(fp.x.create_pool(dev, &cpci, NULL, &pool) == VK_SUCCESS, "F1_POOL", "create pool failed");
    VkCommandBufferAllocateInfo cbai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1u
    };
    CHECK(fp.x.alloc_cb(dev, &cbai, &cb) == VK_SUCCESS, "F1_CB", "alloc cb failed");

    f1_att_img_t c0, c1, c2, d0;
    VkBuffer rb0 = VK_NULL_HANDLE, rb1 = VK_NULL_HANDLE, rb2 = VK_NULL_HANDLE, rbd = VK_NULL_HANDLE;
    VkDeviceMemory rm0 = VK_NULL_HANDLE, rm1 = VK_NULL_HANDLE, rm2 = VK_NULL_HANDLE, rmd = VK_NULL_HANDLE;
    void *p0 = NULL, *p1 = NULL, *p2 = NULL, *pd_ptr = NULL;
    CHECK(f1_make_att(dev, &fp, VK_FORMAT_R8G8B8A8_UNORM, 0, &c0) == 0 &&
          f1_make_att(dev, &fp, VK_FORMAT_R8G8B8A8_UNORM, 0, &c1) == 0 &&
          f1_make_att(dev, &fp, VK_FORMAT_R8G8B8A8_UNORM, 0, &c2) == 0 &&
          f1_make_att(dev, &fp, VK_FORMAT_D32_SFLOAT, 1, &d0) == 0 &&
          icd_make_host_buf(dev, &fp.x, 16u * 16u * 4u, &rb0, &rm0, &p0) == 0 &&
          icd_make_host_buf(dev, &fp.x, 16u * 16u * 4u, &rb1, &rm1, &p1) == 0 &&
          icd_make_host_buf(dev, &fp.x, 16u * 16u * 4u, &rb2, &rm2, &p2) == 0 &&
          icd_make_host_buf(dev, &fp.x, 16u * 16u * 4u, &rbd, &rmd, &pd_ptr) == 0,
          "F1_RES", "failed creating F1 images/buffers");

    VkPipelineLayout pl = VK_NULL_HANDLE;
    VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo vci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(k_spv_tri_vert), .pCode = k_spv_tri_vert };
    VkShaderModuleCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(k_spv_mrt2_frag), .pCode = k_spv_mrt2_frag };
    CHECK(fp.create_pl(dev, &plci, NULL, &pl) == VK_SUCCESS &&
          fp.create_sm(dev, &vci, NULL, &vs) == VK_SUCCESS &&
          fp.create_sm(dev, &fci, NULL, &fs) == VK_SUCCESS, "F1_SHADERS", "shader/layout create failed");

    const VkFormat fmts_undef1[2] = { VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_UNDEFINED };
    const VkFormat fmts_both[2]   = { VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM };
    const VkFormat fmt_c0[1]      = { VK_FORMAT_R8G8B8A8_UNORM };
    VkPipeline p_undef1 = f1_make_pipe(dev, &fp, pl, vs, fs, 2u, fmts_undef1, VK_FORMAT_UNDEFINED, 0);
    VkPipeline p_both   = f1_make_pipe(dev, &fp, pl, vs, fs, 2u, fmts_both, VK_FORMAT_UNDEFINED, 0);
    VkPipeline p_dynd   = f1_make_pipe(dev, &fp, pl, vs, fs, 1u, fmt_c0, VK_FORMAT_D32_SFLOAT, 1);
    CHECK(p_undef1 && p_both && p_dynd, "F1_PIPES", "pipeline creation failed");

    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CHECK(fp.x.begin_cb(cb, &bi) == VK_SUCCESS, "F1_BEGIN_CB", "begin cb failed");

    /* Case A: slot 1 is VK_FORMAT_UNDEFINED in pipeline -> writes to c1 must be discarded (stays green). */
    VkRenderingAttachmentInfo ca_a[2] = {
        { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = c0.view,
          .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
          .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue = { .color = { .float32 = { 0.0f, 1.0f, 0.0f, 1.0f } } } },
        { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = c1.view,
          .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
          .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue = { .color = { .float32 = { 0.0f, 1.0f, 0.0f, 1.0f } } } }
    };
    VkRenderingInfo ri_a = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { 16u, 16u } },
        .layerCount = 1u, .colorAttachmentCount = 2u, .pColorAttachments = ca_a
    };
    fp.begin_ren(cb, &ri_a);
    fp.bind_pipe(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_undef1);
    fp.draw(cb, 3u, 1u, 0u, 0u);
    fp.end_ren(cb);

    /* Case B: slot 0 is VK_NULL_HANDLE with stale CLEAR op -> ignored; slot 1 receives BLUE. */
    VkRenderingAttachmentInfo ca_b[2] = {
        { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = VK_NULL_HANDLE,
          .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
          .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue = { .color = { .float32 = { 1.0f, 1.0f, 0.0f, 1.0f } } } },
        { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = c2.view,
          .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
          .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue = { .color = { .float32 = { 0.0f, 1.0f, 0.0f, 1.0f } } } }
    };
    VkRenderingInfo ri_b = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { 16u, 16u } },
        .layerCount = 1u, .colorAttachmentCount = 2u, .pColorAttachments = ca_b
    };
    fp.begin_ren(cb, &ri_b);
    fp.bind_pipe(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_both);
    fp.draw(cb, 3u, 1u, 0u, 0u);
    fp.end_ren(cb);

    /* Case C: color used then unused across passes with dynamic depth test enable (pipeline stays bound). */
    VkRenderingInfo ri_c1 = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { 16u, 16u } },
        .layerCount = 1u, .colorAttachmentCount = 1u, .pColorAttachments = &ca_a[0]
    };
    VkRenderingAttachmentInfo da_c2 = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = d0.view,
        .imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue = { .depthStencil = { 1.0f, 0u } }
    };
    VkRenderingInfo ri_c2 = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { 16u, 16u } },
        .layerCount = 1u, .colorAttachmentCount = 0u, .pDepthAttachment = &da_c2
    };
    fp.begin_ren(cb, &ri_c1);
    fp.bind_pipe(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_dynd);
    fp.set_depth_en(cb, VK_FALSE);
    fp.draw(cb, 3u, 1u, 0u, 0u);
    fp.end_ren(cb);
    fp.begin_ren(cb, &ri_c2);
    fp.set_depth_en(cb, VK_TRUE);
    fp.draw(cb, 3u, 1u, 0u, 0u);
    fp.end_ren(cb);

    VkBufferImageCopy bic_c = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, .imageExtent = { 16u, 16u, 1u } };
    VkBufferImageCopy bic_d = { .imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0u, 0u, 1u }, .imageExtent = { 16u, 16u, 1u } };
    fp.x.i2b(cb, c0.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb0, 1u, &bic_c);
    fp.x.i2b(cb, c1.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb1, 1u, &bic_c);
    fp.x.i2b(cb, c2.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb2, 1u, &bic_c);
    fp.x.i2b(cb, d0.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rbd, 1u, &bic_d);
    CHECK(fp.x.end_cb(cb) == VK_SUCCESS, "F1_END_CB", "end cb failed");
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1u, .pCommandBuffers = &cb };
    CHECK(fp.x.submit(q, 1u, &si, VK_NULL_HANDLE) == VK_SUCCESS && fp.x.wait_idle(q) == VK_SUCCESS,
          "F1_SUBMIT", "submit/wait_idle failed");

    uint32_t px0 = ((const uint32_t *)p0)[0], px1 = ((const uint32_t *)p1)[0], px2 = ((const uint32_t *)p2)[0];
    float dp0 = ((const float *)pd_ptr)[0];
    fp.x.unmap_mem(dev, rm0); fp.x.unmap_mem(dev, rm1); fp.x.unmap_mem(dev, rm2); fp.x.unmap_mem(dev, rmd);
    fp.x.destroy_buf(dev, rb0, NULL); fp.x.destroy_buf(dev, rb1, NULL); fp.x.destroy_buf(dev, rb2, NULL); fp.x.destroy_buf(dev, rbd, NULL);
    fp.x.free_mem(dev, rm0, NULL); fp.x.free_mem(dev, rm1, NULL); fp.x.free_mem(dev, rm2, NULL); fp.x.free_mem(dev, rmd, NULL);
    fp.destroy_pipe(dev, p_undef1, NULL); fp.destroy_pipe(dev, p_both, NULL); fp.destroy_pipe(dev, p_dynd, NULL);
    fp.destroy_sm(dev, vs, NULL); fp.destroy_sm(dev, fs, NULL); fp.destroy_pl(dev, pl, NULL);
    f1_destroy_att(dev, &fp, &c0); f1_destroy_att(dev, &fp, &c1); f1_destroy_att(dev, &fp, &c2); f1_destroy_att(dev, &fp, &d0);
    fp.x.destroy_pool(dev, pool, NULL);
    fn_destroy_dev(dev, NULL);

    CHECK(px0 == 0xFF0000FFu, "F1_CASE_A_C0_RED",   "expected 0xFF0000FF (red), got 0x%08x", px0);
    CHECK(px1 == 0xFF00FF00u, "F1_CASE_A_C1_GREEN", "expected 0xFF00FF00 (green preserved on UNDEFINED slot), got 0x%08x", px1);
    CHECK(px2 == 0xFFFF0000u, "F1_CASE_B_C2_BLUE",  "expected 0xFFFF0000 (blue with slot 0 VK_NULL_HANDLE), got 0x%08x", px2);
    CHECK(dp0 == 0.0f,        "F1_CASE_C_DEPTH_0",  "expected depth 0.0f from cross-pass dynamic depth enable, got %f", dp0);
    return 0;
}

/* Shared single-SSBO compute dispatch helper for feature contract GPU tests (F2A). */
static int icd_run_compute_ssbo(VkDevice dev, PFN_vkGetDeviceProcAddr fn_gdpa,
                                const uint32_t *spv, size_t spv_bytes,
                                void *io_buf, size_t io_bytes, uint32_t gx, const char *tag) {
    PFN_vkGetDeviceQueue fn_gq = (PFN_vkGetDeviceQueue)fn_gdpa(dev, "vkGetDeviceQueue");
    PFN_vkCreateBuffer fn_cb = (PFN_vkCreateBuffer)fn_gdpa(dev, "vkCreateBuffer");
    PFN_vkDestroyBuffer fn_db = (PFN_vkDestroyBuffer)fn_gdpa(dev, "vkDestroyBuffer");
    PFN_vkGetBufferMemoryRequirements fn_bmr = (PFN_vkGetBufferMemoryRequirements)fn_gdpa(dev, "vkGetBufferMemoryRequirements");
    PFN_vkAllocateMemory fn_am = (PFN_vkAllocateMemory)fn_gdpa(dev, "vkAllocateMemory");
    PFN_vkFreeMemory fn_fm = (PFN_vkFreeMemory)fn_gdpa(dev, "vkFreeMemory");
    PFN_vkBindBufferMemory fn_bbm = (PFN_vkBindBufferMemory)fn_gdpa(dev, "vkBindBufferMemory");
    PFN_vkMapMemory fn_mm = (PFN_vkMapMemory)fn_gdpa(dev, "vkMapMemory");
    PFN_vkUnmapMemory fn_um = (PFN_vkUnmapMemory)fn_gdpa(dev, "vkUnmapMemory");
    PFN_vkCreateShaderModule fn_csm = (PFN_vkCreateShaderModule)fn_gdpa(dev, "vkCreateShaderModule");
    PFN_vkDestroyShaderModule fn_dsm = (PFN_vkDestroyShaderModule)fn_gdpa(dev, "vkDestroyShaderModule");
    PFN_vkCreateDescriptorSetLayout fn_cdsl = (PFN_vkCreateDescriptorSetLayout)fn_gdpa(dev, "vkCreateDescriptorSetLayout");
    PFN_vkDestroyDescriptorSetLayout fn_ddsl = (PFN_vkDestroyDescriptorSetLayout)fn_gdpa(dev, "vkDestroyDescriptorSetLayout");
    PFN_vkCreatePipelineLayout fn_cpl = (PFN_vkCreatePipelineLayout)fn_gdpa(dev, "vkCreatePipelineLayout");
    PFN_vkDestroyPipelineLayout fn_dpl = (PFN_vkDestroyPipelineLayout)fn_gdpa(dev, "vkDestroyPipelineLayout");
    PFN_vkCreateComputePipelines fn_ccp = (PFN_vkCreateComputePipelines)fn_gdpa(dev, "vkCreateComputePipelines");
    PFN_vkDestroyPipeline fn_dp = (PFN_vkDestroyPipeline)fn_gdpa(dev, "vkDestroyPipeline");
    PFN_vkCreateDescriptorPool fn_cdp = (PFN_vkCreateDescriptorPool)fn_gdpa(dev, "vkCreateDescriptorPool");
    PFN_vkDestroyDescriptorPool fn_ddp = (PFN_vkDestroyDescriptorPool)fn_gdpa(dev, "vkDestroyDescriptorPool");
    PFN_vkAllocateDescriptorSets fn_ads = (PFN_vkAllocateDescriptorSets)fn_gdpa(dev, "vkAllocateDescriptorSets");
    PFN_vkUpdateDescriptorSets fn_uds = (PFN_vkUpdateDescriptorSets)fn_gdpa(dev, "vkUpdateDescriptorSets");
    PFN_vkCreateCommandPool fn_ccpool = (PFN_vkCreateCommandPool)fn_gdpa(dev, "vkCreateCommandPool");
    PFN_vkDestroyCommandPool fn_dcpool = (PFN_vkDestroyCommandPool)fn_gdpa(dev, "vkDestroyCommandPool");
    PFN_vkAllocateCommandBuffers fn_acb = (PFN_vkAllocateCommandBuffers)fn_gdpa(dev, "vkAllocateCommandBuffers");
    PFN_vkBeginCommandBuffer fn_bcb = (PFN_vkBeginCommandBuffer)fn_gdpa(dev, "vkBeginCommandBuffer");
    PFN_vkEndCommandBuffer fn_ecb = (PFN_vkEndCommandBuffer)fn_gdpa(dev, "vkEndCommandBuffer");
    PFN_vkCmdBindPipeline fn_bp = (PFN_vkCmdBindPipeline)fn_gdpa(dev, "vkCmdBindPipeline");
    PFN_vkCmdBindDescriptorSets fn_bds = (PFN_vkCmdBindDescriptorSets)fn_gdpa(dev, "vkCmdBindDescriptorSets");
    PFN_vkCmdDispatch fn_disp = (PFN_vkCmdDispatch)fn_gdpa(dev, "vkCmdDispatch");
    PFN_vkQueueSubmit fn_sub = (PFN_vkQueueSubmit)fn_gdpa(dev, "vkQueueSubmit");
    PFN_vkQueueWaitIdle fn_qwi = (PFN_vkQueueWaitIdle)fn_gdpa(dev, "vkQueueWaitIdle");

    VkQueue q = VK_NULL_HANDLE; fn_gq(dev, 0u, 0u, &q);
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = io_bytes, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT };
    VkBuffer buf = VK_NULL_HANDLE;
    CHECK(fn_cb(dev, &bci, NULL, &buf) == VK_SUCCESS, tag, "create buffer failed");
    VkMemoryRequirements mr = {0}; fn_bmr(dev, buf, &mr);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = 1u };
    VkDeviceMemory mem = VK_NULL_HANDLE;
    CHECK(fn_am(dev, &mai, NULL, &mem) == VK_SUCCESS && fn_bbm(dev, buf, mem, 0u) == VK_SUCCESS, tag, "alloc/bind failed");
    void *mapped = NULL;
    CHECK(fn_mm(dev, mem, 0u, VK_WHOLE_SIZE, 0u, &mapped) == VK_SUCCESS && mapped != NULL, tag, "map failed");
    bs_mem_copy(NULL, mapped, io_bytes, io_buf, io_bytes);

    VkShaderModuleCreateInfo smci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = spv_bytes, .pCode = spv };
    VkShaderModule sm = VK_NULL_HANDLE;
    CHECK(fn_csm(dev, &smci, NULL, &sm) == VK_SUCCESS, tag, "create shader module failed");
    VkDescriptorSetLayoutBinding dslb = { .binding = 0u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1u, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT };
    VkDescriptorSetLayoutCreateInfo dslci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1u, .pBindings = &dslb };
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    CHECK(fn_cdsl(dev, &dslci, NULL, &dsl) == VK_SUCCESS, tag, "create dsl failed");
    VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1u, .pSetLayouts = &dsl };
    VkPipelineLayout pl = VK_NULL_HANDLE;
    CHECK(fn_cpl(dev, &plci, NULL, &pl) == VK_SUCCESS, tag, "create pl failed");
    VkComputePipelineCreateInfo cpci = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm, .pName = "main" },
        .layout = pl
    };
    VkPipeline pipe = VK_NULL_HANDLE;
    CHECK(fn_ccp(dev, VK_NULL_HANDLE, 1u, &cpci, NULL, &pipe) == VK_SUCCESS, tag, "create cpso failed");
    VkDescriptorPoolSize dps = { .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1u };
    VkDescriptorPoolCreateInfo dpci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1u, .poolSizeCount = 1u, .pPoolSizes = &dps };
    VkDescriptorPool dpool = VK_NULL_HANDLE;
    CHECK(fn_cdp(dev, &dpci, NULL, &dpool) == VK_SUCCESS, tag, "create dpool failed");
    VkDescriptorSetAllocateInfo dsai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dpool, .descriptorSetCount = 1u, .pSetLayouts = &dsl };
    VkDescriptorSet dset = VK_NULL_HANDLE;
    CHECK(fn_ads(dev, &dsai, &dset) == VK_SUCCESS, tag, "alloc dset failed");
    VkDescriptorBufferInfo dbi = { .buffer = buf, .offset = 0u, .range = VK_WHOLE_SIZE };
    VkWriteDescriptorSet wds = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = dset, .dstBinding = 0u, .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &dbi };
    fn_uds(dev, 1u, &wds, 0u, NULL);
    VkCommandPoolCreateInfo cp_ci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    VkCommandPool cpool = VK_NULL_HANDLE;
    CHECK(fn_ccpool(dev, &cp_ci, NULL, &cpool) == VK_SUCCESS, tag, "create cpool failed");
    VkCommandBufferAllocateInfo cbai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cpool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1u };
    VkCommandBuffer cb = VK_NULL_HANDLE;
    CHECK(fn_acb(dev, &cbai, &cb) == VK_SUCCESS, tag, "alloc cb failed");
    VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CHECK(fn_bcb(cb, &cbbi) == VK_SUCCESS, tag, "begin cb failed");
    fn_bp(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    fn_bds(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0u, 1u, &dset, 0u, NULL);
    fn_disp(cb, gx, 1u, 1u);
    CHECK(fn_ecb(cb) == VK_SUCCESS, tag, "end cb failed");
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1u, .pCommandBuffers = &cb };
    CHECK(fn_sub(q, 1u, &si, VK_NULL_HANDLE) == VK_SUCCESS && fn_qwi(q) == VK_SUCCESS, tag, "submit failed");
    bs_mem_copy(NULL, io_buf, io_bytes, mapped, io_bytes);
    fn_um(dev, mem);
    fn_dcpool(dev, cpool, NULL); fn_ddp(dev, dpool, NULL); fn_dp(dev, pipe, NULL);
    fn_dpl(dev, pl, NULL); fn_ddsl(dev, dsl, NULL); fn_dsm(dev, sm, NULL);
    fn_db(dev, buf, NULL); fn_fm(dev, mem, NULL);
    return 0;
}

typedef struct f2a_atomic_out {
    float    dev_f32_add;
    float    dev_f32_min;
    float    dev_f32_max;
    uint32_t dev_f32_min_negz_bits;
    uint32_t dev_f32_max_posz_bits;
    uint32_t dev_f32_min_nan_bits;
    float    sh_f32_add_out;
    float    sh_f32_min_out;
    float    sh_f32_max_out;
    uint32_t pad0;
    uint16_t dev_f16_add[2];
    uint16_t dev_f16_min[2];
    uint16_t dev_f16_max[2];
    uint16_t sh_f16_out[4];
} f2a_atomic_out_t;

static int check_shader_atomic_float(VkInstance inst, VkPhysicalDevice pd, pfn_icd_gipa_t gipa,
                                     PFN_vkCreateDevice fn_create_dev, PFN_vkDestroyDevice fn_destroy_dev,
                                     PFN_vkGetDeviceProcAddr fn_gdpa) {
    PFN_vkEnumerateDeviceExtensionProperties fn_enum_ext =
        (PFN_vkEnumerateDeviceExtensionProperties)gipa(inst, "vkEnumerateDeviceExtensionProperties");
    PFN_vkGetPhysicalDeviceFeatures2 fn_feats2 =
        (PFN_vkGetPhysicalDeviceFeatures2)gipa(inst, "vkGetPhysicalDeviceFeatures2");
    CHECK(fn_enum_ext && fn_feats2, "F2A_PROCS", "missing ext/feats2 procs");

    uint32_t ec = 0u;
    CHECK(fn_enum_ext(pd, NULL, &ec, NULL) == VK_SUCCESS && ec > 0u, "F2A_EXT_ENUM", "ec=%u", ec);
    VkExtensionProperties *exts = (VkExtensionProperties *)bs_mem_host_calloc(NULL, ec, sizeof(*exts));
    CHECK(exts != NULL && fn_enum_ext(pd, NULL, &ec, exts) == VK_SUCCESS && ec > 0u, "F2A_EXT_ENUM", "ec=%u", ec);
    int has_af1 = has_dev_ext(exts, ec, VK_EXT_SHADER_ATOMIC_FLOAT_EXTENSION_NAME);
    int has_af2 = has_dev_ext(exts, ec, VK_EXT_SHADER_ATOMIC_FLOAT_2_EXTENSION_NAME);
    bs_mem_host_free(NULL, exts);
    CHECK(has_af1 && has_af2, "F2A_EXT_ADV", "af1=%d af2=%d", has_af1, has_af2);

    VkPhysicalDeviceShaderAtomicFloat2FeaturesEXT af2 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_2_FEATURES_EXT
    };
    VkPhysicalDeviceShaderAtomicFloatFeaturesEXT af1 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT,
        .pNext = &af2
    };
    VkPhysicalDeviceFeatures2 f2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &af1 };
    fn_feats2(pd, &f2);
    CHECK(af1.shaderBufferFloat32Atomics == VK_TRUE && af1.shaderBufferFloat32AtomicAdd == VK_TRUE &&
          af1.shaderSharedFloat32Atomics == VK_TRUE && af1.shaderSharedFloat32AtomicAdd == VK_TRUE &&
          af1.shaderBufferFloat64Atomics == VK_FALSE && af1.shaderImageFloat32Atomics == VK_FALSE &&
          af2.shaderBufferFloat32AtomicMinMax == VK_TRUE && af2.shaderSharedFloat32AtomicMinMax == VK_TRUE &&
          af2.shaderBufferFloat16Atomics == VK_TRUE && af2.shaderBufferFloat16AtomicAdd == VK_TRUE &&
          af2.shaderBufferFloat16AtomicMinMax == VK_TRUE && af2.shaderSharedFloat16Atomics == VK_TRUE &&
          af2.shaderSharedFloat16AtomicAdd == VK_TRUE && af2.shaderSharedFloat16AtomicMinMax == VK_TRUE &&
          af2.shaderBufferFloat64AtomicMinMax == VK_FALSE && af2.shaderImageFloat32AtomicMinMax == VK_FALSE,
          "F2A_FEAT_BITS", "unexpected atomic_float/2 feature bits");

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1u, .pQueuePriorities = &qprio
    };
    const char *en_exts[2] = {
        VK_EXT_SHADER_ATOMIC_FLOAT_EXTENSION_NAME, VK_EXT_SHADER_ATOMIC_FLOAT_2_EXTENSION_NAME
    };
    VkPhysicalDeviceShaderAtomicFloatFeaturesEXT bad1 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT,
        .shaderBufferFloat64Atomics = VK_TRUE
    };
    VkDeviceCreateInfo bad_dci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &bad1,
        .queueCreateInfoCount = 1u, .pQueueCreateInfos = &qci,
        .enabledExtensionCount = 2u, .ppEnabledExtensionNames = en_exts
    };
    VkDevice bad_dev = VK_NULL_HANDLE;
    CHECK(fn_create_dev(pd, &bad_dci, NULL, &bad_dev) == VK_ERROR_FEATURE_NOT_PRESENT && bad_dev == VK_NULL_HANDLE,
          "F2A_REJECT_F64", "failed to reject shaderBufferFloat64Atomics=VK_TRUE");

    VkPhysicalDeviceShaderAtomicFloat2FeaturesEXT bad2 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_2_FEATURES_EXT,
        .shaderImageFloat32AtomicMinMax = VK_TRUE
    };
    bad_dci.pNext = &bad2;
    CHECK(fn_create_dev(pd, &bad_dci, NULL, &bad_dev) == VK_ERROR_FEATURE_NOT_PRESENT && bad_dev == VK_NULL_HANDLE,
          "F2A_REJECT_IMG", "failed to reject shaderImageFloat32AtomicMinMax=VK_TRUE");

    VkPhysicalDeviceVulkan12Features f12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &af1,
        .shaderFloat16 = VK_TRUE
    };
    VkPhysicalDeviceVulkan11Features f11 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &f12,
        .storageBuffer16BitAccess = VK_TRUE
    };
    VkDeviceCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &f11,
        .queueCreateInfoCount = 1u, .pQueueCreateInfos = &qci,
        .enabledExtensionCount = 2u, .ppEnabledExtensionNames = en_exts
    };
    VkDevice dev = VK_NULL_HANDLE;
    CHECK(fn_create_dev(pd, &dci, NULL, &dev) == VK_SUCCESS && dev != VK_NULL_HANDLE,
          "F2A_CREATE_DEV", "create device failed");

    f2a_atomic_out_t out;
    bs_mem_zero(NULL, &out, sizeof(out));
    out.dev_f32_min = 100.0f;
    out.dev_f32_max = -100.0f;
    out.dev_f32_min_negz_bits = 0x00000000u;
    out.dev_f32_max_posz_bits = 0x80000000u;
    out.dev_f32_min_nan_bits  = 0x7FC00000u;
    out.dev_f16_min[0] = 0x5240u; out.dev_f16_min[1] = 0x5240u;
    out.dev_f16_max[0] = 0xD240u; out.dev_f16_max[1] = 0xD240u;
    if (icd_run_compute_ssbo(dev, fn_gdpa, k_spv_atomic_float_comp, sizeof(k_spv_atomic_float_comp),
                             &out, sizeof(out), 1u, "F2A_RUN") != 0) {
        fn_destroy_dev(dev, NULL);
        return 1;
    }

    float min_nan_f = 0.0f;
    bs_mem_copy(NULL, &min_nan_f, sizeof(min_nan_f), &out.dev_f32_min_nan_bits, sizeof(min_nan_f));
    CHECK(out.dev_f32_add == 528.0f && out.dev_f32_min == -9.0f && out.dev_f32_max == 32.0f &&
          out.dev_f32_min_negz_bits == 0x80000000u && out.dev_f32_max_posz_bits == 0x00000000u &&
          min_nan_f == 3.5f,
          "F2A_GPU_DEV_F32", "add=%f min=%f max=%f negz=0x%08x posz=0x%08x nan=%f",
          out.dev_f32_add, out.dev_f32_min, out.dev_f32_max,
          out.dev_f32_min_negz_bits, out.dev_f32_max_posz_bits, min_nan_f);
    CHECK(out.sh_f32_add_out == 16.0f && out.sh_f32_min_out == -15.0f && out.sh_f32_max_out == 64.0f,
          "F2A_GPU_SHARED_F32", "sh_add=%f sh_min=%f sh_max=%f",
          out.sh_f32_add_out, out.sh_f32_min_out, out.sh_f32_max_out);
    CHECK(out.dev_f16_add[0] == 0x4C00u && out.dev_f16_add[1] == 0x5000u &&
          out.dev_f16_min[0] == 0xC500u && out.dev_f16_min[1] == 0xC400u &&
          out.dev_f16_max[0] == 0x4F80u && out.dev_f16_max[1] == 0x4FC0u &&
          out.sh_f16_out[0] == 0x4C00u && out.sh_f16_out[1] == 0x5000u &&
          out.sh_f16_out[2] == 0xC200u && out.sh_f16_out[3] == 0x5000u,
          "F2A_GPU_F16", "dev_add=[0x%x,0x%x] dev_min=[0x%x,0x%x] dev_max=[0x%x,0x%x] sh=[0x%x,0x%x,0x%x,0x%x]",
          out.dev_f16_add[0], out.dev_f16_add[1], out.dev_f16_min[0], out.dev_f16_min[1],
          out.dev_f16_max[0], out.dev_f16_max[1], out.sh_f16_out[0], out.sh_f16_out[1],
          out.sh_f16_out[2], out.sh_f16_out[3]);

    fn_destroy_dev(dev, NULL);
    return 0;
}

typedef struct f4_buf {
    VkBuffer        buf;
    VkDeviceMemory  mem;
    void           *cpu;
    VkDeviceAddress bda;
} f4_buf_t;

static int f4_alloc_buf(VkDevice dev, PFN_vkGetDeviceProcAddr gdpa, VkDeviceSize sz,
                        VkBufferUsageFlags usage, f4_buf_t *o) {
    PFN_vkCreateBuffer fn_cb = (PFN_vkCreateBuffer)gdpa(dev, "vkCreateBuffer");
    PFN_vkGetBufferMemoryRequirements fn_mr = (PFN_vkGetBufferMemoryRequirements)gdpa(dev, "vkGetBufferMemoryRequirements");
    PFN_vkAllocateMemory fn_am = (PFN_vkAllocateMemory)gdpa(dev, "vkAllocateMemory");
    PFN_vkBindBufferMemory fn_bm = (PFN_vkBindBufferMemory)gdpa(dev, "vkBindBufferMemory");
    PFN_vkMapMemory fn_mm = (PFN_vkMapMemory)gdpa(dev, "vkMapMemory");
    PFN_vkGetBufferDeviceAddress fn_bda = (PFN_vkGetBufferDeviceAddress)gdpa(dev, "vkGetBufferDeviceAddress");
    bs_mem_zero(NULL, o, sizeof(*o));
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = sz, .usage = usage };
    if (fn_cb(dev, &bci, NULL, &o->buf) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr; fn_mr(dev, o->buf, &mr);
    VkMemoryAllocateFlagsInfo af = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
        .flags = (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) ? VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT : 0u
    };
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &af, .allocationSize = mr.size, .memoryTypeIndex = 0u };
    if (fn_am(dev, &ai, NULL, &o->mem) != VK_SUCCESS || fn_bm(dev, o->buf, o->mem, 0u) != VK_SUCCESS) return 0;
    if (fn_mm(dev, o->mem, 0u, sz, 0u, &o->cpu) != VK_SUCCESS) return 0;
    bs_mem_zero(NULL, o->cpu, (size_t)sz);
    if (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) {
        VkBufferDeviceAddressInfo di = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = o->buf };
        o->bda = fn_bda(dev, &di);
    }
    return 1;
}

static void f4_free_buf(VkDevice dev, PFN_vkGetDeviceProcAddr gdpa, f4_buf_t *b) {
    if (!b || b->buf == VK_NULL_HANDLE) return;
    ((PFN_vkUnmapMemory)gdpa(dev, "vkUnmapMemory"))(dev, b->mem);
    ((PFN_vkDestroyBuffer)gdpa(dev, "vkDestroyBuffer"))(dev, b->buf, NULL);
    ((PFN_vkFreeMemory)gdpa(dev, "vkFreeMemory"))(dev, b->mem, NULL);
    bs_mem_zero(NULL, b, sizeof(*b));
}

typedef struct rt_procs {
    PFN_vkGetDeviceQueue gq; PFN_vkGetAccelerationStructureBuildSizesKHR bsz;
    PFN_vkCreateAccelerationStructureKHR cas; PFN_vkDestroyAccelerationStructureKHR das;
    PFN_vkGetAccelerationStructureDeviceAddressKHR asda; PFN_vkCmdBuildAccelerationStructuresKHR bas;
    PFN_vkCmdCopyAccelerationStructureKHR copyas; PFN_vkCmdWriteAccelerationStructuresPropertiesKHR wasp;
    PFN_vkCreateRayTracingPipelinesKHR crtp; PFN_vkGetRayTracingShaderGroupHandlesKHR sgh;
    PFN_vkCmdTraceRaysKHR tr; PFN_vkCmdTraceRaysIndirect2KHR ind2;
    PFN_vkCreateShaderModule csm; PFN_vkDestroyShaderModule dsm;
    PFN_vkCreateDescriptorSetLayout cdsl; PFN_vkDestroyDescriptorSetLayout ddsl;
    PFN_vkCreatePipelineLayout cpl; PFN_vkDestroyPipelineLayout dpl;
    PFN_vkCreateComputePipelines ccp; PFN_vkDestroyPipeline dp;
    PFN_vkCreateDescriptorPool cdp; PFN_vkDestroyDescriptorPool ddp;
    PFN_vkAllocateDescriptorSets ads; PFN_vkUpdateDescriptorSets uds;
    PFN_vkCreateQueryPool cqp; PFN_vkDestroyQueryPool dqp; PFN_vkGetQueryPoolResults qpr;
    PFN_vkCreateCommandPool ccpool; PFN_vkDestroyCommandPool dcpool; PFN_vkAllocateCommandBuffers acb;
    PFN_vkBeginCommandBuffer bcb; PFN_vkEndCommandBuffer ecb; PFN_vkCmdBindPipeline bp;
    PFN_vkCmdBindDescriptorSets bds; PFN_vkCmdDispatch disp; PFN_vkCmdPipelineBarrier2 bar2;
    PFN_vkCmdResetQueryPool rqp; PFN_vkQueueSubmit qsub; PFN_vkQueueWaitIdle qwi;
} rt_procs_t;

static void rt_load_procs(VkDevice d, PFN_vkGetDeviceProcAddr g, rt_procs_t *p) {
#define RT_L(F, N) p->F = (PFN_##N)g(d, #N)
    RT_L(gq, vkGetDeviceQueue); RT_L(bsz, vkGetAccelerationStructureBuildSizesKHR);
    RT_L(cas, vkCreateAccelerationStructureKHR); RT_L(das, vkDestroyAccelerationStructureKHR);
    RT_L(asda, vkGetAccelerationStructureDeviceAddressKHR); RT_L(bas, vkCmdBuildAccelerationStructuresKHR);
    RT_L(copyas, vkCmdCopyAccelerationStructureKHR); RT_L(wasp, vkCmdWriteAccelerationStructuresPropertiesKHR);
    RT_L(crtp, vkCreateRayTracingPipelinesKHR); RT_L(sgh, vkGetRayTracingShaderGroupHandlesKHR);
    RT_L(tr, vkCmdTraceRaysKHR); RT_L(ind2, vkCmdTraceRaysIndirect2KHR);
    RT_L(csm, vkCreateShaderModule); RT_L(dsm, vkDestroyShaderModule);
    RT_L(cdsl, vkCreateDescriptorSetLayout); RT_L(ddsl, vkDestroyDescriptorSetLayout);
    RT_L(cpl, vkCreatePipelineLayout); RT_L(dpl, vkDestroyPipelineLayout);
    RT_L(ccp, vkCreateComputePipelines); RT_L(dp, vkDestroyPipeline);
    RT_L(cdp, vkCreateDescriptorPool); RT_L(ddp, vkDestroyDescriptorPool);
    RT_L(ads, vkAllocateDescriptorSets); RT_L(uds, vkUpdateDescriptorSets);
    RT_L(cqp, vkCreateQueryPool); RT_L(dqp, vkDestroyQueryPool); RT_L(qpr, vkGetQueryPoolResults);
    RT_L(ccpool, vkCreateCommandPool); RT_L(dcpool, vkDestroyCommandPool); RT_L(acb, vkAllocateCommandBuffers);
    RT_L(bcb, vkBeginCommandBuffer); RT_L(ecb, vkEndCommandBuffer); RT_L(bp, vkCmdBindPipeline);
    RT_L(bds, vkCmdBindDescriptorSets); RT_L(disp, vkCmdDispatch); RT_L(bar2, vkCmdPipelineBarrier2);
    RT_L(rqp, vkCmdResetQueryPool); RT_L(qsub, vkQueueSubmit); RT_L(qwi, vkQueueWaitIdle);
#undef RT_L
}

static int rt_has_ext(VkInstance inst, VkPhysicalDevice pd, pfn_icd_gipa_t gipa, const char *name) {
    PFN_vkEnumerateDeviceExtensionProperties fn_e = (PFN_vkEnumerateDeviceExtensionProperties)gipa(inst, "vkEnumerateDeviceExtensionProperties");
    uint32_t cnt = 0u;
    if (!fn_e || fn_e(pd, NULL, &cnt, NULL) != VK_SUCCESS || cnt == 0u) return 0;
    VkExtensionProperties *exts = (VkExtensionProperties *)bs_mem_host_calloc(NULL, cnt, sizeof(*exts));
    if (!exts) return 0;
    int found = 0;
    if (fn_e(pd, NULL, &cnt, exts) == VK_SUCCESS) {
        for (uint32_t i = 0u; i < cnt; i++) if (strcmp(exts[i].extensionName, name) == 0) { found = 1; break; }
    }
    bs_mem_host_free(NULL, exts);
    return found;
}

static int check_ray_tracing_maintenance1(VkInstance inst, VkPhysicalDevice pd, pfn_icd_gipa_t gipa,
                                          PFN_vkCreateDevice fn_create_dev, PFN_vkDestroyDevice fn_destroy_dev,
                                          PFN_vkGetDeviceProcAddr fn_gdpa) {
    PFN_vkGetPhysicalDeviceFeatures2 fn_feats2 = (PFN_vkGetPhysicalDeviceFeatures2)gipa(inst, "vkGetPhysicalDeviceFeatures2");
    CHECK(rt_has_ext(inst, pd, gipa, VK_KHR_RAY_TRACING_MAINTENANCE_1_EXTENSION_NAME), "F4_EXT_ADVERTISED", "missing ext");
    VkPhysicalDeviceRayTracingMaintenance1FeaturesKHR fm1 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_MAINTENANCE_1_FEATURES_KHR };
    VkPhysicalDeviceFeatures2 f2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &fm1 };
    fn_feats2(pd, &f2);
    CHECK(fm1.rayTracingMaintenance1 == VK_TRUE && fm1.rayTracingPipelineTraceRaysIndirect2 == VK_TRUE,
          "F4_FEATS", "m1=%u ind2=%u", fm1.rayTracingMaintenance1, fm1.rayTracingPipelineTraceRaysIndirect2);

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1u, .pQueuePriorities = &qprio };
    const char *en_exts[] = { VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
                              VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME, VK_KHR_RAY_TRACING_MAINTENANCE_1_EXTENSION_NAME };
    VkPhysicalDeviceVulkan12Features v12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &fm1, .bufferDeviceAddress = VK_TRUE };
    VkPhysicalDeviceVulkan13Features v13 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .pNext = &v12, .synchronization2 = VK_TRUE };
    VkPhysicalDeviceAccelerationStructureFeaturesKHR fas = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, .pNext = &v13, .accelerationStructure = VK_TRUE };
    VkPhysicalDeviceRayTracingPipelineFeaturesKHR frt = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR, .pNext = &fas, .rayTracingPipeline = VK_TRUE, .rayTracingPipelineTraceRaysIndirect = VK_TRUE };
    VkPhysicalDeviceFeatures core_f = { .shaderInt64 = VK_TRUE };
    VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &frt, .queueCreateInfoCount = 1u, .pQueueCreateInfos = &qci, .enabledExtensionCount = 4u, .ppEnabledExtensionNames = en_exts, .pEnabledFeatures = &core_f };
    VkDevice dev = VK_NULL_HANDLE;
    CHECK(fn_create_dev(pd, &dci, NULL, &dev) == VK_SUCCESS && dev != VK_NULL_HANDLE, "F4_CREATE_DEV", "create failed");
    rt_procs_t p; rt_load_procs(dev, fn_gdpa, &p);
    CHECK(p.ind2 != NULL, "F4_PROCADDR_IND2", "vkCmdTraceRaysIndirect2KHR NULL");
    VkQueue q = VK_NULL_HANDLE; p.gq(dev, 0u, 0u, &q);
    f4_buf_t b_vtx, b_blas, b_tlas, b_inst, b_scr, b_sbt, b_srcp, b_ind2, b_ind2_z, b_out;
    const VkBufferUsageFlags u_bda = VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    const VkBufferUsageFlags u_as  = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | u_bda;
    const VkBufferUsageFlags u_in  = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | u_bda;
    const VkBufferUsageFlags u_st  = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | u_bda;
    CHECK(f4_alloc_buf(dev, fn_gdpa, 256u, u_in, &b_vtx) && f4_alloc_buf(dev, fn_gdpa, 256u, u_in, &b_inst) &&
          f4_alloc_buf(dev, fn_gdpa, 256u * 1024u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | u_bda, &b_scr) &&
          f4_alloc_buf(dev, fn_gdpa, 4096u, VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR | u_bda, &b_sbt) &&
          f4_alloc_buf(dev, fn_gdpa, 256u, u_st, &b_srcp) && f4_alloc_buf(dev, fn_gdpa, 256u, u_st, &b_ind2) &&
          f4_alloc_buf(dev, fn_gdpa, 256u, u_st, &b_ind2_z) && f4_alloc_buf(dev, fn_gdpa, 256u, u_st, &b_out), "F4_ALLOC_BUFS", "fail");
    const float tri[9] = { 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f };
    bs_mem_copy(NULL, b_vtx.cpu, sizeof(tri), tri, sizeof(tri));
    VkAccelerationStructureGeometryKHR bl_g = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR, .geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR, .flags = VK_GEOMETRY_OPAQUE_BIT_KHR,
        .geometry.triangles = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR, .vertexFormat = VK_FORMAT_R32G32B32_SFLOAT, .vertexData.deviceAddress = b_vtx.bda, .vertexStride = 12u, .maxVertex = 2u, .indexType = VK_INDEX_TYPE_NONE_KHR } };
    VkAccelerationStructureBuildGeometryInfoKHR bl_bi = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR, .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR, .geometryCount = 1u, .pGeometries = &bl_g };
    uint32_t prim1 = 1u;
    VkAccelerationStructureBuildSizesInfoKHR bl_sz = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
    p.bsz(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bl_bi, &prim1, &bl_sz);
    CHECK(f4_alloc_buf(dev, fn_gdpa, bl_sz.accelerationStructureSize, u_as, &b_blas), "F4_BLAS_BUF", "fail");
    VkAccelerationStructureKHR blas = VK_NULL_HANDLE, tlas = VK_NULL_HANDLE;
    VkAccelerationStructureCreateInfoKHR asci = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR, .buffer = b_blas.buf, .size = bl_sz.accelerationStructureSize, .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR };
    CHECK(p.cas(dev, &asci, NULL, &blas) == VK_SUCCESS, "F4_BLAS_CREATE", "fail");
    VkAccelerationStructureDeviceAddressInfoKHR asdi = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, .accelerationStructure = blas };
    VkAccelerationStructureInstanceKHR inst_rec; bs_mem_zero(NULL, &inst_rec, sizeof(inst_rec));
    inst_rec.transform.matrix[0][0] = 1.0f; inst_rec.transform.matrix[1][1] = 1.0f; inst_rec.transform.matrix[2][2] = 1.0f;
    inst_rec.mask = 0x5Au; inst_rec.accelerationStructureReference = p.asda(dev, &asdi);
    bs_mem_copy(NULL, b_inst.cpu, sizeof(inst_rec), &inst_rec, sizeof(inst_rec));
    VkAccelerationStructureGeometryKHR tl_g = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR, .geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR, .geometry.instances = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR, .data.deviceAddress = b_inst.bda } };
    VkAccelerationStructureBuildGeometryInfoKHR tl_bi = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR, .type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR, .geometryCount = 1u, .pGeometries = &tl_g };
    VkAccelerationStructureBuildSizesInfoKHR tl_sz = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
    p.bsz(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &tl_bi, &prim1, &tl_sz);
    CHECK(f4_alloc_buf(dev, fn_gdpa, tl_sz.accelerationStructureSize, u_as, &b_tlas), "F4_TLAS_BUF", "fail");
    asci.buffer = b_tlas.buf; asci.size = tl_sz.accelerationStructureSize; asci.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    CHECK(p.cas(dev, &asci, NULL, &tlas) == VK_SUCCESS, "F4_TLAS_CREATE", "fail");
    VkShaderModule sm_rg, sm_ch, sm_ms, sm_cp;
    VkShaderModuleCreateInfo smci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    smci.codeSize = sizeof(k_spv_rt_maint1_rgen);  smci.pCode = k_spv_rt_maint1_rgen;  CHECK(p.csm(dev, &smci, NULL, &sm_rg) == VK_SUCCESS, "F4_SM_RG", "fail");
    smci.codeSize = sizeof(k_spv_rt_maint1_rchit); smci.pCode = k_spv_rt_maint1_rchit; CHECK(p.csm(dev, &smci, NULL, &sm_ch) == VK_SUCCESS, "F4_SM_CH", "fail");
    smci.codeSize = sizeof(k_spv_rt_maint1_rmiss); smci.pCode = k_spv_rt_maint1_rmiss; CHECK(p.csm(dev, &smci, NULL, &sm_ms) == VK_SUCCESS, "F4_SM_MS", "fail");
    smci.codeSize = sizeof(k_spv_rt_maint1_prep_comp); smci.pCode = k_spv_rt_maint1_prep_comp; CHECK(p.csm(dev, &smci, NULL, &sm_cp) == VK_SUCCESS, "F4_SM_CP", "fail");
    VkDescriptorSetLayoutBinding rt_b[2] = { { 0u, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1u, VK_SHADER_STAGE_RAYGEN_BIT_KHR, NULL }, { 1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u, VK_SHADER_STAGE_RAYGEN_BIT_KHR, NULL } };
    VkDescriptorSetLayoutBinding cp_b[2] = { { 0u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL }, { 1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL } };
    VkDescriptorSetLayout dsl_rt, dsl_cp; VkPipelineLayout pl_rt, pl_cp;
    VkDescriptorSetLayoutCreateInfo dci_l = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2u, .pBindings = rt_b };
    CHECK(p.cdsl(dev, &dci_l, NULL, &dsl_rt) == VK_SUCCESS, "F4_DSL_RT", "fail");
    dci_l.pBindings = cp_b; CHECK(p.cdsl(dev, &dci_l, NULL, &dsl_cp) == VK_SUCCESS, "F4_DSL_CP", "fail");
    VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1u, .pSetLayouts = &dsl_rt };
    CHECK(p.cpl(dev, &plci, NULL, &pl_rt) == VK_SUCCESS, "F4_PL_RT", "fail");
    plci.pSetLayouts = &dsl_cp; CHECK(p.cpl(dev, &plci, NULL, &pl_cp) == VK_SUCCESS, "F4_PL_CP", "fail");
    VkPipelineShaderStageCreateInfo stgs[3] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_RAYGEN_BIT_KHR, .module = sm_rg, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_MISS_BIT_KHR, .module = sm_ms, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR, .module = sm_ch, .pName = "main" } };
    VkRayTracingShaderGroupCreateInfoKHR grps[3] = {
        { .sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR, .type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR, .generalShader = 0u, .closestHitShader = VK_SHADER_UNUSED_KHR, .anyHitShader = VK_SHADER_UNUSED_KHR, .intersectionShader = VK_SHADER_UNUSED_KHR },
        { .sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR, .type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR, .generalShader = 1u, .closestHitShader = VK_SHADER_UNUSED_KHR, .anyHitShader = VK_SHADER_UNUSED_KHR, .intersectionShader = VK_SHADER_UNUSED_KHR },
        { .sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR, .type = VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR, .generalShader = VK_SHADER_UNUSED_KHR, .closestHitShader = 2u, .anyHitShader = VK_SHADER_UNUSED_KHR, .intersectionShader = VK_SHADER_UNUSED_KHR } };
    VkRayTracingPipelineCreateInfoKHR rtpci = { .sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR, .stageCount = 3u, .pStages = stgs, .groupCount = 3u, .pGroups = grps, .maxPipelineRayRecursionDepth = 1u, .layout = pl_rt };
    VkPipeline pipe_rt = VK_NULL_HANDLE, pipe_cp = VK_NULL_HANDLE;
    CHECK(p.crtp(dev, VK_NULL_HANDLE, VK_NULL_HANDLE, 1u, &rtpci, NULL, &pipe_rt) == VK_SUCCESS, "F4_PIPE_RT", "fail");
    VkComputePipelineCreateInfo cpci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm_cp, .pName = "main" }, .layout = pl_cp };
    CHECK(p.ccp(dev, VK_NULL_HANDLE, 1u, &cpci, NULL, &pipe_cp) == VK_SUCCESS, "F4_PIPE_CP", "fail");
    uint8_t handles[96]; CHECK(p.sgh(dev, pipe_rt, 0u, 3u, 96u, handles) == VK_SUCCESS, "F4_SBT_HANDLES", "fail");
    bs_mem_copy(NULL, (uint8_t *)b_sbt.cpu + 0u, 32u, handles + 0u, 32u);
    bs_mem_copy(NULL, (uint8_t *)b_sbt.cpu + 64u, 32u, handles + 32u, 32u);
    bs_mem_copy(NULL, (uint8_t *)b_sbt.cpu + 128u, 32u, handles + 64u, 32u);
    VkTraceRaysIndirectCommand2KHR cmd2 = { .raygenShaderRecordAddress = b_sbt.bda, .raygenShaderRecordSize = 32u,
        .missShaderBindingTableAddress = b_sbt.bda + 64u, .missShaderBindingTableSize = 32u, .missShaderBindingTableStride = 32u,
        .hitShaderBindingTableAddress = b_sbt.bda + 128u, .hitShaderBindingTableSize = 32u, .hitShaderBindingTableStride = 32u, .width = 4u, .height = 2u, .depth = 1u };
    bs_mem_copy(NULL, b_srcp.cpu, sizeof(cmd2), &cmd2, sizeof(cmd2));
    VkTraceRaysIndirectCommand2KHR cmd2_z = cmd2; cmd2_z.raygenShaderRecordSize = 0u;
    bs_mem_copy(NULL, b_ind2_z.cpu, sizeof(cmd2_z), &cmd2_z, sizeof(cmd2_z));
    VkDescriptorPoolSize dps[2] = { { VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1u }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4u } };
    VkDescriptorPool dp = VK_NULL_HANDLE; VkDescriptorSet dsets[2];
    VkDescriptorPoolCreateInfo dpci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 2u, .poolSizeCount = 2u, .pPoolSizes = dps };
    CHECK(p.cdp(dev, &dpci, NULL, &dp) == VK_SUCCESS, "F4_DP", "fail");
    VkDescriptorSetLayout dsls[2] = { dsl_rt, dsl_cp };
    VkDescriptorSetAllocateInfo dsai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp, .descriptorSetCount = 2u, .pSetLayouts = dsls };
    CHECK(p.ads(dev, &dsai, dsets) == VK_SUCCESS, "F4_ADS", "fail");
    VkWriteDescriptorSetAccelerationStructureKHR was = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR, .accelerationStructureCount = 1u, .pAccelerationStructures = &tlas };
    VkDescriptorBufferInfo bi_out = { b_out.buf, 0u, 256u }, bi_src = { b_srcp.buf, 0u, 256u }, bi_dst = { b_ind2.buf, 0u, 256u };
    VkWriteDescriptorSet wds[4] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .pNext = &was, .dstSet = dsets[0], .dstBinding = 0u, .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = dsets[0], .dstBinding = 1u, .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi_out },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = dsets[1], .dstBinding = 0u, .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi_src },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = dsets[1], .dstBinding = 1u, .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi_dst } };
    p.uds(dev, 4u, wds, 0u, NULL);
    VkQueryPool qp = VK_NULL_HANDLE; VkCommandPool cp = VK_NULL_HANDLE; VkCommandBuffer cbs[2];
    VkQueryPoolCreateInfo qpci = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SIZE_KHR, .queryCount = 2u };
    CHECK(p.cqp(dev, &qpci, NULL, &qp) == VK_SUCCESS, "F4_QP", "fail");
    VkCommandPoolCreateInfo cp_ci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    CHECK(p.ccpool(dev, &cp_ci, NULL, &cp) == VK_SUCCESS, "F4_CPOOL", "fail");
    VkCommandBufferAllocateInfo cbai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp, .commandBufferCount = 2u };
    CHECK(p.acb(dev, &cbai, cbs) == VK_SUCCESS, "F4_ACB", "fail");
    VkCommandBufferBeginInfo bbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CHECK(p.bcb(cbs[0], &bbi) == VK_SUCCESS, "F4_BCB1", "fail");
    p.rqp(cbs[0], qp, 0u, 2u);
    bl_bi.dstAccelerationStructure = blas; bl_bi.scratchData.deviceAddress = b_scr.bda;
    VkAccelerationStructureBuildRangeInfoKHR rng1 = { .primitiveCount = 1u }; const VkAccelerationStructureBuildRangeInfoKHR *prng1 = &rng1;
    p.bas(cbs[0], 1u, &bl_bi, &prng1);
    VkMemoryBarrier2 mb_as = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, .srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR, .dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, .dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR };
    VkDependencyInfo dep = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1u, .pMemoryBarriers = &mb_as };
    p.bar2(cbs[0], &dep);
    tl_bi.dstAccelerationStructure = tlas; tl_bi.scratchData.deviceAddress = b_scr.bda + 128u * 1024u;
    p.bas(cbs[0], 1u, &tl_bi, &prng1);
    p.wasp(cbs[0], 1u, &blas, VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SIZE_KHR, qp, 0u);
    p.wasp(cbs[0], 1u, &tlas, VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SIZE_KHR, qp, 1u);
    p.bp(cbs[0], VK_PIPELINE_BIND_POINT_COMPUTE, pipe_cp);
    p.bds(cbs[0], VK_PIPELINE_BIND_POINT_COMPUTE, pl_cp, 0u, 1u, &dsets[1], 0u, NULL);
    p.disp(cbs[0], 1u, 1u, 1u);
    VkMemoryBarrier2 mb_rt = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR, .dstStageMask = VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR | VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, .dstAccessMask = VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_SHADER_BINDING_TABLE_READ_BIT_KHR | VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR };
    dep.pMemoryBarriers = &mb_rt; p.bar2(cbs[0], &dep);
    p.bp(cbs[0], VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, pipe_rt);
    p.bds(cbs[0], VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, pl_rt, 0u, 1u, &dsets[0], 0u, NULL);
    p.ind2(cbs[0], b_ind2.bda);
    CHECK(p.ecb(cbs[0]) == VK_SUCCESS, "F4_ECB1", "fail");
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1u, .pCommandBuffers = &cbs[0] };
    CHECK(p.qsub(q, 1u, &si, VK_NULL_HANDLE) == VK_SUCCESS && p.qwi(q) == VK_SUCCESS, "F4_SUB1", "fail");
    uint64_t qsz[2] = { 0ull, 0ull };
    CHECK(p.qpr(dev, qp, 0u, 2u, sizeof(qsz), qsz, 8u, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS && qsz[0] > 0ull && qsz[1] > 0ull, "F4_AS_SIZE_QUERY", "blas=%llu tlas=%llu", (unsigned long long)qsz[0], (unsigned long long)qsz[1]);
    const uint32_t *ov = (const uint32_t *)b_out.cpu;
    CHECK(ov[0] == 0x105Au && ov[1] == 0x105Au && ov[2] == 0x205Au && ov[3] == 0x205Au && ov[4] == 0x20A5u && ov[5] == 0x20A5u && ov[6] == 0x20A5u && ov[7] == 0x20A5u, "F4_GPU_IND2_CULL_MASK", "got=(%x,%x,%x,%x,%x,%x,%x,%x)", ov[0], ov[1], ov[2], ov[3], ov[4], ov[5], ov[6], ov[7]);
    uint32_t *mw = (uint32_t *)b_out.cpu; for (uint32_t i = 0u; i < 8u; i++) mw[i] = 0xDEADBEEFu;
    CHECK(p.bcb(cbs[1], &bbi) == VK_SUCCESS, "F4_BCB2", "fail");
    p.bp(cbs[1], VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, pipe_rt);
    p.bds(cbs[1], VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, pl_rt, 0u, 1u, &dsets[0], 0u, NULL);
    p.ind2(cbs[1], b_ind2_z.bda);
    CHECK(p.ecb(cbs[1]) == VK_SUCCESS, "F4_ECB2", "fail");
    si.pCommandBuffers = &cbs[1];
    CHECK(p.qsub(q, 1u, &si, VK_NULL_HANDLE) == VK_SUCCESS && p.qwi(q) == VK_SUCCESS, "F4_SUB2", "fail");
    for (uint32_t i = 0u; i < 8u; i++) CHECK(ov[i] == 0xDEADBEEFu, "F4_ZERO_SBT_NOOP", "lane %u=0x%08x", i, ov[i]);
    p.dcpool(dev, cp, NULL); p.dqp(dev, qp, NULL); p.ddp(dev, dp, NULL);
    p.dp(dev, pipe_rt, NULL); p.dp(dev, pipe_cp, NULL); p.dpl(dev, pl_rt, NULL); p.dpl(dev, pl_cp, NULL);
    p.ddsl(dev, dsl_rt, NULL); p.ddsl(dev, dsl_cp, NULL);
    p.dsm(dev, sm_rg, NULL); p.dsm(dev, sm_ch, NULL); p.dsm(dev, sm_ms, NULL); p.dsm(dev, sm_cp, NULL);
    p.das(dev, tlas, NULL); p.das(dev, blas, NULL);
    f4_free_buf(dev, fn_gdpa, &b_out); f4_free_buf(dev, fn_gdpa, &b_ind2_z); f4_free_buf(dev, fn_gdpa, &b_ind2);
    f4_free_buf(dev, fn_gdpa, &b_srcp); f4_free_buf(dev, fn_gdpa, &b_sbt); f4_free_buf(dev, fn_gdpa, &b_scr);
    f4_free_buf(dev, fn_gdpa, &b_tlas); f4_free_buf(dev, fn_gdpa, &b_blas); f4_free_buf(dev, fn_gdpa, &b_inst);
    f4_free_buf(dev, fn_gdpa, &b_vtx);
    fn_destroy_dev(dev, NULL);
    return 0;
}

static int f5_check_pos6(const float *p, float ez, const char *tag) {
    const float ex[6][4] = {
        { 10.0f, 20.0f, ez, 1.0f }, { 12.0f, 20.0f, ez, 1.0f }, { 10.0f, 22.0f, ez, 1.0f },
        { 10.0f, 20.0f, ez, 2.0f }, { 12.0f, 20.0f, ez, 2.0f }, { 10.0f, 22.0f, ez, 2.0f },
    };
    for (int i = 0; i < 6; i++) {
        for (int c = 0; c < 4; c++) {
            float d = p[i * 4 + c] - ex[i][c];
            CHECK(d >= -1e-3f && d <= 1e-3f, tag, "v[%d][%d]=%.3f want=%.3f", i, c, p[i * 4 + c], ex[i][c]);
        }
    }
    return 0;
}

static int check_ray_tracing_position_fetch(VkInstance inst, VkPhysicalDevice pd, pfn_icd_gipa_t gipa,
                                            PFN_vkCreateDevice fn_create_dev, PFN_vkDestroyDevice fn_destroy_dev,
                                            PFN_vkGetDeviceProcAddr fn_gdpa) {
    PFN_vkGetPhysicalDeviceFeatures2 fn_feats2 = (PFN_vkGetPhysicalDeviceFeatures2)gipa(inst, "vkGetPhysicalDeviceFeatures2");
    CHECK(rt_has_ext(inst, pd, gipa, VK_KHR_RAY_TRACING_POSITION_FETCH_EXTENSION_NAME), "F5_EXT_ADV", "missing ext");
    VkPhysicalDeviceRayTracingPositionFetchFeaturesKHR fpf = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_POSITION_FETCH_FEATURES_KHR };
    VkPhysicalDeviceFeatures2 f2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &fpf };
    fn_feats2(pd, &f2);
    CHECK(fpf.rayTracingPositionFetch == VK_TRUE, "F5_FEAT", "pf=%u", fpf.rayTracingPositionFetch);

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1u, .pQueuePriorities = &qprio };
    const char *en[] = { VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
                         VK_KHR_RAY_QUERY_EXTENSION_NAME, VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME, VK_KHR_RAY_TRACING_POSITION_FETCH_EXTENSION_NAME };
    VkPhysicalDeviceVulkan12Features v12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &fpf, .bufferDeviceAddress = VK_TRUE };
    VkPhysicalDeviceAccelerationStructureFeaturesKHR fas = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, .pNext = &v12, .accelerationStructure = VK_TRUE };
    VkPhysicalDeviceRayQueryFeaturesKHR frq = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR, .pNext = &fas, .rayQuery = VK_TRUE };
    VkPhysicalDeviceRayTracingPipelineFeaturesKHR frt = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR, .pNext = &frq, .rayTracingPipeline = VK_TRUE };
    VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &frt, .queueCreateInfoCount = 1u, .pQueueCreateInfos = &qci, .enabledExtensionCount = 5u, .ppEnabledExtensionNames = en };
    VkDevice dev = VK_NULL_HANDLE;
    CHECK(fn_create_dev(pd, &dci, NULL, &dev) == VK_SUCCESS && dev != VK_NULL_HANDLE, "F5_DEV", "fail");
    rt_procs_t p; rt_load_procs(dev, fn_gdpa, &p);
    VkQueue q = VK_NULL_HANDLE; p.gq(dev, 0u, 0u, &q);

    f4_buf_t b_vtx, b_idx, b_xf, b_inst, b_scr, b_sbt, b_blas, b_blasc, b_tlas, b_out_rq, b_out_rt;
    const VkBufferUsageFlags u_bda = VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    const VkBufferUsageFlags u_as  = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | u_bda;
    const VkBufferUsageFlags u_in  = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | u_bda;
    const VkBufferUsageFlags u_st  = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | u_bda;
    CHECK(f4_alloc_buf(dev, fn_gdpa, 256u, u_in, &b_vtx) && f4_alloc_buf(dev, fn_gdpa, 256u, u_in, &b_idx) &&
          f4_alloc_buf(dev, fn_gdpa, 256u, u_in, &b_xf) && f4_alloc_buf(dev, fn_gdpa, 256u, u_in, &b_inst) &&
          f4_alloc_buf(dev, fn_gdpa, 256u * 1024u, u_st, &b_scr) &&
          f4_alloc_buf(dev, fn_gdpa, 4096u, VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR | u_bda, &b_sbt) &&
          f4_alloc_buf(dev, fn_gdpa, 256u, u_st, &b_out_rq) && f4_alloc_buf(dev, fn_gdpa, 256u, u_st, &b_out_rt), "F5_BUFS", "fail");
    const float v1[9] = { 1,0,0, 0,1,0, 0,0,0 }; const uint16_t idx[3] = { 2u, 0u, 1u };
    const float xf[12] = { 2,0,0,10, 0,2,0,20, 0,0,2,30 };
    bs_mem_copy(NULL, b_vtx.cpu, sizeof(v1), v1, sizeof(v1)); bs_mem_copy(NULL, b_idx.cpu, sizeof(idx), idx, sizeof(idx)); bs_mem_copy(NULL, b_xf.cpu, sizeof(xf), xf, sizeof(xf));

    VkAccelerationStructureGeometryKHR bl_g = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR, .geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR,
        .geometry.triangles = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR, .vertexFormat = VK_FORMAT_R32G32B32_SFLOAT, .vertexData.deviceAddress = b_vtx.bda, .vertexStride = 12u, .maxVertex = 2u, .indexType = VK_INDEX_TYPE_UINT16, .indexData.deviceAddress = b_idx.bda, .transformData.deviceAddress = b_xf.bda } };
    VkAccelerationStructureBuildGeometryInfoKHR bl_bi = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR, .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
        .flags = VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_DATA_ACCESS_BIT_KHR | VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR | VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR,
        .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR, .geometryCount = 1u, .pGeometries = &bl_g };
    uint32_t prim1 = 1u;
    VkAccelerationStructureBuildSizesInfoKHR bl_sz = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
    p.bsz(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bl_bi, &prim1, &bl_sz);
    CHECK(f4_alloc_buf(dev, fn_gdpa, bl_sz.accelerationStructureSize, u_as, &b_blas), "F5_BLAS_BUF", "fail");
    VkAccelerationStructureKHR blas = VK_NULL_HANDLE, blas_c = VK_NULL_HANDLE, tlas = VK_NULL_HANDLE;
    VkAccelerationStructureCreateInfoKHR asci = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR, .buffer = b_blas.buf, .size = bl_sz.accelerationStructureSize, .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR };
    CHECK(p.cas(dev, &asci, NULL, &blas) == VK_SUCCESS, "F5_BLAS", "fail");
    VkAccelerationStructureDeviceAddressInfoKHR asdi = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, .accelerationStructure = blas };
    VkAccelerationStructureInstanceKHR irec; bs_mem_zero(NULL, &irec, sizeof(irec));
    irec.transform.matrix[0][0] = 1.0f; irec.transform.matrix[1][1] = 1.0f; irec.transform.matrix[2][2] = 1.0f;
    irec.mask = 0xFFu; irec.accelerationStructureReference = p.asda(dev, &asdi);
    bs_mem_copy(NULL, b_inst.cpu, sizeof(irec), &irec, sizeof(irec));
    VkAccelerationStructureGeometryKHR tl_g = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR, .geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR, .geometry.instances = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR, .data.deviceAddress = b_inst.bda } };
    VkAccelerationStructureBuildGeometryInfoKHR tl_bi = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR, .type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR, .geometryCount = 1u, .pGeometries = &tl_g };
    VkAccelerationStructureBuildSizesInfoKHR tl_sz = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
    p.bsz(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &tl_bi, &prim1, &tl_sz);
    CHECK(f4_alloc_buf(dev, fn_gdpa, tl_sz.accelerationStructureSize, u_as, &b_tlas), "F5_TLAS_BUF", "fail");
    asci.buffer = b_tlas.buf; asci.size = tl_sz.accelerationStructureSize; asci.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    CHECK(p.cas(dev, &asci, NULL, &tlas) == VK_SUCCESS, "F5_TLAS", "fail");

    VkShaderModule sm_cp, sm_rg, sm_ah, sm_ch;
    VkShaderModuleCreateInfo smci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    smci.codeSize = sizeof(k_spv_rt_pos_fetch_comp);  smci.pCode = k_spv_rt_pos_fetch_comp;  CHECK(p.csm(dev, &smci, NULL, &sm_cp) == VK_SUCCESS, "F5_SM_CP", "fail");
    smci.codeSize = sizeof(k_spv_rt_pos_fetch_rgen);  smci.pCode = k_spv_rt_pos_fetch_rgen;  CHECK(p.csm(dev, &smci, NULL, &sm_rg) == VK_SUCCESS, "F5_SM_RG", "fail");
    smci.codeSize = sizeof(k_spv_rt_pos_fetch_rahit); smci.pCode = k_spv_rt_pos_fetch_rahit; CHECK(p.csm(dev, &smci, NULL, &sm_ah) == VK_SUCCESS, "F5_SM_AH", "fail");
    smci.codeSize = sizeof(k_spv_rt_pos_fetch_rchit); smci.pCode = k_spv_rt_pos_fetch_rchit; CHECK(p.csm(dev, &smci, NULL, &sm_ch) == VK_SUCCESS, "F5_SM_CH", "fail");
    VkDescriptorSetLayoutBinding bs[2] = { { 0u, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1u, VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_RAYGEN_BIT_KHR, NULL }, { 1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_RAYGEN_BIT_KHR, NULL } };
    VkDescriptorSetLayout dsl; VkPipelineLayout pl;
    VkDescriptorSetLayoutCreateInfo dci_l = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2u, .pBindings = bs };
    CHECK(p.cdsl(dev, &dci_l, NULL, &dsl) == VK_SUCCESS, "F5_DSL", "fail");
    VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1u, .pSetLayouts = &dsl };
    CHECK(p.cpl(dev, &plci, NULL, &pl) == VK_SUCCESS, "F5_PL", "fail");
    VkPipeline pipe_cp = VK_NULL_HANDLE, pipe_rt = VK_NULL_HANDLE;
    VkComputePipelineCreateInfo cpci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm_cp, .pName = "main" }, .layout = pl };
    CHECK(p.ccp(dev, VK_NULL_HANDLE, 1u, &cpci, NULL, &pipe_cp) == VK_SUCCESS, "F5_PIPE_CP", "fail");
    VkPipelineShaderStageCreateInfo stgs[3] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_RAYGEN_BIT_KHR, .module = sm_rg, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_ANY_HIT_BIT_KHR, .module = sm_ah, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR, .module = sm_ch, .pName = "main" } };
    VkRayTracingShaderGroupCreateInfoKHR grps[2] = {
        { .sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR, .type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR, .generalShader = 0u, .closestHitShader = VK_SHADER_UNUSED_KHR, .anyHitShader = VK_SHADER_UNUSED_KHR, .intersectionShader = VK_SHADER_UNUSED_KHR },
        { .sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR, .type = VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR, .generalShader = VK_SHADER_UNUSED_KHR, .closestHitShader = 2u, .anyHitShader = 1u, .intersectionShader = VK_SHADER_UNUSED_KHR } };
    VkRayTracingPipelineCreateInfoKHR rtpci = { .sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR, .stageCount = 3u, .pStages = stgs, .groupCount = 2u, .pGroups = grps, .maxPipelineRayRecursionDepth = 1u, .layout = pl };
    CHECK(p.crtp(dev, VK_NULL_HANDLE, VK_NULL_HANDLE, 1u, &rtpci, NULL, &pipe_rt) == VK_SUCCESS, "F5_PIPE_RT", "fail");
    uint8_t sh[64]; CHECK(p.sgh(dev, pipe_rt, 0u, 2u, 64u, sh) == VK_SUCCESS, "F5_SGH", "fail");
    bs_mem_copy(NULL, b_sbt.cpu, 32u, sh, 32u); bs_mem_copy(NULL, (uint8_t *)b_sbt.cpu + 64u, 32u, sh + 32u, 32u);
    VkDescriptorPoolSize dps[2] = { { VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 2u }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2u } };
    VkDescriptorPool dp = VK_NULL_HANDLE; VkDescriptorSet dsets[2];
    VkDescriptorPoolCreateInfo dpci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 2u, .poolSizeCount = 2u, .pPoolSizes = dps };
    CHECK(p.cdp(dev, &dpci, NULL, &dp) == VK_SUCCESS, "F5_DP", "fail");
    VkDescriptorSetLayout dsls[2] = { dsl, dsl };
    VkDescriptorSetAllocateInfo dsai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp, .descriptorSetCount = 2u, .pSetLayouts = dsls };
    CHECK(p.ads(dev, &dsai, dsets) == VK_SUCCESS, "F5_ADS", "fail");
    VkWriteDescriptorSetAccelerationStructureKHR was = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR, .accelerationStructureCount = 1u, .pAccelerationStructures = &tlas };
    VkDescriptorBufferInfo bi_rq = { b_out_rq.buf, 0u, 256u }, bi_rt = { b_out_rt.buf, 0u, 256u };
    VkWriteDescriptorSet wds[4] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .pNext = &was, .dstSet = dsets[0], .dstBinding = 0u, .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = dsets[0], .dstBinding = 1u, .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi_rq },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .pNext = &was, .dstSet = dsets[1], .dstBinding = 0u, .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = dsets[1], .dstBinding = 1u, .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi_rt } };
    p.uds(dev, 4u, wds, 0u, NULL);
    VkQueryPool qp = VK_NULL_HANDLE; VkCommandPool cp = VK_NULL_HANDLE; VkCommandBuffer cbs[4];
    VkQueryPoolCreateInfo qpci = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR, .queryCount = 1u };
    CHECK(p.cqp(dev, &qpci, NULL, &qp) == VK_SUCCESS, "F5_QP", "fail");
    VkCommandPoolCreateInfo cp_ci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    CHECK(p.ccpool(dev, &cp_ci, NULL, &cp) == VK_SUCCESS, "F5_CP", "fail");
    VkCommandBufferAllocateInfo cbai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp, .commandBufferCount = 4u };
    CHECK(p.acb(dev, &cbai, cbs) == VK_SUCCESS, "F5_ACB", "fail");
    VkCommandBufferBeginInfo bbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VkAccelerationStructureBuildRangeInfoKHR rng1 = { .primitiveCount = 1u }; const VkAccelerationStructureBuildRangeInfoKHR *prng1 = &rng1;
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1u };

    CHECK(p.bcb(cbs[0], &bbi) == VK_SUCCESS, "F5_B0", "fail");
    p.rqp(cbs[0], qp, 0u, 1u);
    bl_bi.dstAccelerationStructure = blas; bl_bi.scratchData.deviceAddress = b_scr.bda; p.bas(cbs[0], 1u, &bl_bi, &prng1);
    p.wasp(cbs[0], 1u, &blas, VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR, qp, 0u);
    tl_bi.dstAccelerationStructure = tlas; tl_bi.scratchData.deviceAddress = b_scr.bda + 128u * 1024u; p.bas(cbs[0], 1u, &tl_bi, &prng1);
    CHECK(p.ecb(cbs[0]) == VK_SUCCESS, "F5_E0", "fail");
    si.pCommandBuffers = &cbs[0]; CHECK(p.qsub(q, 1u, &si, VK_NULL_HANDLE) == VK_SUCCESS && p.qwi(q) == VK_SUCCESS, "F5_S0", "fail");

    const float poison[12] = { 999,999,999,999, 999,999,999,999, 999,999,999,999 };
    bs_mem_copy(NULL, b_vtx.cpu, sizeof(v1), poison, sizeof(v1)); bs_mem_copy(NULL, b_xf.cpu, sizeof(xf), poison, sizeof(xf));

    CHECK(p.bcb(cbs[1], &bbi) == VK_SUCCESS, "F5_B1", "fail");
    p.bp(cbs[1], VK_PIPELINE_BIND_POINT_COMPUTE, pipe_cp); p.bds(cbs[1], VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0u, 1u, &dsets[0], 0u, NULL); p.disp(cbs[1], 1u, 1u, 1u);
    VkStridedDeviceAddressRegionKHR rg_r = { b_sbt.bda, 32u, 32u }, ms_r = { 0u, 0u, 0u }, ht_r = { b_sbt.bda + 64u, 32u, 32u }, cl_r = { 0u, 0u, 0u };
    p.bp(cbs[1], VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, pipe_rt); p.bds(cbs[1], VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, pl, 0u, 1u, &dsets[1], 0u, NULL); p.tr(cbs[1], &rg_r, &ms_r, &ht_r, &cl_r, 1u, 1u, 1u);
    CHECK(p.ecb(cbs[1]) == VK_SUCCESS, "F5_E1", "fail");
    si.pCommandBuffers = &cbs[1]; CHECK(p.qsub(q, 1u, &si, VK_NULL_HANDLE) == VK_SUCCESS && p.qwi(q) == VK_SUCCESS, "F5_S1", "fail");
    if (f5_check_pos6((const float *)b_out_rq.cpu, 30.0f, "F5_RQ_BUILD") != 0) return 1;
    if (f5_check_pos6((const float *)b_out_rt.cpu, 30.0f, "F5_RT_BUILD") != 0) return 1;

    uint64_t csz = 0ull;
    CHECK(p.qpr(dev, qp, 0u, 1u, 8u, &csz, 8u, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS && csz > 0ull, "F5_CSZ", "csz=%llu", (unsigned long long)csz);
    CHECK(f4_alloc_buf(dev, fn_gdpa, (csz + 255ull) & ~255ull, u_as, &b_blasc), "F5_BLASC_BUF", "fail");
    asci.buffer = b_blasc.buf; asci.size = csz; asci.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    CHECK(p.cas(dev, &asci, NULL, &blas_c) == VK_SUCCESS, "F5_BLASC", "fail");
    asdi.accelerationStructure = blas_c; irec.accelerationStructureReference = p.asda(dev, &asdi);
    bs_mem_copy(NULL, b_inst.cpu, sizeof(irec), &irec, sizeof(irec)); bs_mem_zero(NULL, b_out_rq.cpu, 256u);
    CHECK(p.bcb(cbs[2], &bbi) == VK_SUCCESS, "F5_B2", "fail");
    VkCopyAccelerationStructureInfoKHR cp_as = { .sType = VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR, .src = blas, .dst = blas_c, .mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR };
    p.copyas(cbs[2], &cp_as); p.bas(cbs[2], 1u, &tl_bi, &prng1);
    p.bp(cbs[2], VK_PIPELINE_BIND_POINT_COMPUTE, pipe_cp); p.bds(cbs[2], VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0u, 1u, &dsets[0], 0u, NULL); p.disp(cbs[2], 1u, 1u, 1u);
    CHECK(p.ecb(cbs[2]) == VK_SUCCESS, "F5_E2", "fail");
    si.pCommandBuffers = &cbs[2]; CHECK(p.qsub(q, 1u, &si, VK_NULL_HANDLE) == VK_SUCCESS && p.qwi(q) == VK_SUCCESS, "F5_S2", "fail");
    if (f5_check_pos6((const float *)b_out_rq.cpu, 30.0f, "F5_RQ_COMPACT") != 0) return 1;

    const float v2[9] = { 1,0,1, 0,1,1, 0,0,1 };
    bs_mem_copy(NULL, b_vtx.cpu, sizeof(v2), v2, sizeof(v2)); bs_mem_copy(NULL, b_xf.cpu, sizeof(xf), xf, sizeof(xf));
    asdi.accelerationStructure = blas; irec.accelerationStructureReference = p.asda(dev, &asdi);
    bs_mem_copy(NULL, b_inst.cpu, sizeof(irec), &irec, sizeof(irec)); bs_mem_zero(NULL, b_out_rq.cpu, 256u);
    bl_bi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR; bl_bi.srcAccelerationStructure = blas;
    CHECK(p.bcb(cbs[3], &bbi) == VK_SUCCESS, "F5_B3", "fail");
    p.bas(cbs[3], 1u, &bl_bi, &prng1); p.bas(cbs[3], 1u, &tl_bi, &prng1);
    p.bp(cbs[3], VK_PIPELINE_BIND_POINT_COMPUTE, pipe_cp); p.bds(cbs[3], VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0u, 1u, &dsets[0], 0u, NULL); p.disp(cbs[3], 1u, 1u, 1u);
    CHECK(p.ecb(cbs[3]) == VK_SUCCESS, "F5_E3", "fail");
    si.pCommandBuffers = &cbs[3]; CHECK(p.qsub(q, 1u, &si, VK_NULL_HANDLE) == VK_SUCCESS && p.qwi(q) == VK_SUCCESS, "F5_S3", "fail");
    if (f5_check_pos6((const float *)b_out_rq.cpu, 32.0f, "F5_RQ_REFIT") != 0) return 1;

    p.dcpool(dev, cp, NULL); p.dqp(dev, qp, NULL); p.ddp(dev, dp, NULL);
    p.dp(dev, pipe_rt, NULL); p.dp(dev, pipe_cp, NULL); p.dpl(dev, pl, NULL); p.ddsl(dev, dsl, NULL);
    p.dsm(dev, sm_cp, NULL); p.dsm(dev, sm_rg, NULL); p.dsm(dev, sm_ah, NULL); p.dsm(dev, sm_ch, NULL);
    p.das(dev, tlas, NULL); p.das(dev, blas_c, NULL); p.das(dev, blas, NULL);
    f4_free_buf(dev, fn_gdpa, &b_out_rt); f4_free_buf(dev, fn_gdpa, &b_out_rq); f4_free_buf(dev, fn_gdpa, &b_tlas);
    f4_free_buf(dev, fn_gdpa, &b_blasc); f4_free_buf(dev, fn_gdpa, &b_blas); f4_free_buf(dev, fn_gdpa, &b_sbt);
    f4_free_buf(dev, fn_gdpa, &b_scr); f4_free_buf(dev, fn_gdpa, &b_inst); f4_free_buf(dev, fn_gdpa, &b_xf);
    f4_free_buf(dev, fn_gdpa, &b_idx); f4_free_buf(dev, fn_gdpa, &b_vtx);
    fn_destroy_dev(dev, NULL);
    return 0;
}

int main(int argc, char **argv) {
    const char *icd_path = (argc > 1 && argv[1] && argv[1][0])
                               ? argv[1]
                               : "./build/blacksmith_vk_icd.bsmith";
    setenv("MTLF_VK_HEADLESS", "1", 1);

    void *lib = dlopen(icd_path, RTLD_NOW | RTLD_LOCAL);
    CHECK(lib != NULL, "DLOPEN", "dlopen failed: %s", dlerror());

    pfn_icd_gipa_t gipa = (pfn_icd_gipa_t)dlsym(lib, "vk_icdGetInstanceProcAddr");
    CHECK(gipa != NULL, "GIPA_SYM", "missing vk_icdGetInstanceProcAddr");

    PFN_vkEnumerateInstanceVersion fn_ver =
        (PFN_vkEnumerateInstanceVersion)gipa(VK_NULL_HANDLE, "vkEnumerateInstanceVersion");
    PFN_vkCreateInstance fn_create_inst =
        (PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance");
    CHECK(fn_ver && fn_create_inst, "GLOBAL_PROCS", "missing global instance procs");

    uint32_t api_ver = 0u;
    CHECK(fn_ver(&api_ver) == VK_SUCCESS && api_ver >= VK_API_VERSION_1_4,
          "API_VER_1_4", "expected >= 1.4, got 0x%x", api_ver);

    VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "test_bs_vk_spec_contracts",
        .apiVersion = VK_API_VERSION_1_4
    };
    VkInstanceCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app
    };
    VkInstance inst = VK_NULL_HANDLE;
    CHECK(fn_create_inst(&ici, NULL, &inst) == VK_SUCCESS && inst != VK_NULL_HANDLE,
          "CREATE_INST", "vkCreateInstance failed");

    PFN_vkDestroyInstance fn_destroy_inst =
        (PFN_vkDestroyInstance)gipa(inst, "vkDestroyInstance");
    PFN_vkEnumeratePhysicalDevices fn_enum_pd =
        (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties2 fn_props2 =
        (PFN_vkGetPhysicalDeviceProperties2)gipa(inst, "vkGetPhysicalDeviceProperties2");
    PFN_vkGetPhysicalDeviceFeatures2 fn_feats2 =
        (PFN_vkGetPhysicalDeviceFeatures2)gipa(inst, "vkGetPhysicalDeviceFeatures2");
    PFN_vkCreateDevice fn_create_dev =
        (PFN_vkCreateDevice)gipa(inst, "vkCreateDevice");
    PFN_vkDestroyDevice fn_destroy_dev =
        (PFN_vkDestroyDevice)gipa(inst, "vkDestroyDevice");
    PFN_vkGetDeviceProcAddr fn_gdpa =
        (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");
    CHECK(fn_destroy_inst && fn_enum_pd && fn_props2 && fn_feats2 &&
          fn_create_dev && fn_destroy_dev && fn_gdpa,
          "INST_PROCS", "missing core instance functions");

    uint32_t pd_count = 0u;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    CHECK(fn_enum_pd(inst, &pd_count, NULL) == VK_SUCCESS && pd_count >= 1u,
          "ENUM_PD_CNT", "pd_count=%u", pd_count);
    pd_count = 1u;
    CHECK(fn_enum_pd(inst, &pd_count, &pd) == VK_SUCCESS && pd != VK_NULL_HANDLE,
          "ENUM_PD", "failed to get physical device");

    /* ---- 1. Real <vulkan/vulkan.h> Properties2 chain contract (idTech 7 / Vulkan 1.1-1.4) ---- */
    VkPhysicalDeviceSubgroupProperties sub_props = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES
    };
    VkPhysicalDeviceSubgroupSizeControlProperties ssc_props = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES,
        .pNext = &sub_props
    };
    VkPhysicalDeviceVulkan11Properties v11_props = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES,
        .pNext = &ssc_props
    };
    VkPhysicalDeviceVulkan12Properties v12_props = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES,
        .pNext = &v11_props
    };
    VkPhysicalDeviceVulkan13Properties v13_props = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES,
        .pNext = &v12_props
    };
    VkPhysicalDeviceVulkan14Properties v14_props = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_PROPERTIES,
        .pNext = &v13_props
    };
    VkPhysicalDeviceDriverProperties drv_props = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES,
        .pNext = &v14_props
    };
    VkPhysicalDeviceProperties2 props2 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
        .pNext = &drv_props
    };
    fn_props2(pd, &props2);

    const VkShaderStageFlags kReqSubgroupStages =
        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    CHECK(sub_props.subgroupSize == 32u,
          "SUBGROUP_SIZE", "expected 32, got %u", sub_props.subgroupSize);
    CHECK((sub_props.supportedStages & kReqSubgroupStages) == kReqSubgroupStages,
          "IDTECH7_SUBGROUP_STAGES",
          "supportedStages=0x%x missing required VS|FS|CS (0x%x)",
          sub_props.supportedStages, kReqSubgroupStages);
    CHECK((v11_props.subgroupSupportedStages & kReqSubgroupStages) == kReqSubgroupStages,
          "V11_SUBGROUP_STAGES",
          "v11 subgroupSupportedStages=0x%x missing VS|FS|CS",
          v11_props.subgroupSupportedStages);
    CHECK((sub_props.supportedOperations & VK_SUBGROUP_FEATURE_BASIC_BIT) &&
          (sub_props.supportedOperations & VK_SUBGROUP_FEATURE_VOTE_BIT) &&
          (sub_props.supportedOperations & VK_SUBGROUP_FEATURE_ARITHMETIC_BIT) &&
          (sub_props.supportedOperations & VK_SUBGROUP_FEATURE_BALLOT_BIT) &&
          (sub_props.supportedOperations & VK_SUBGROUP_FEATURE_SHUFFLE_BIT) &&
          (sub_props.supportedOperations & VK_SUBGROUP_FEATURE_QUAD_BIT),
          "SUBGROUP_OPS", "supportedOperations=0x%x", sub_props.supportedOperations);
    CHECK(ssc_props.minSubgroupSize == 32u && ssc_props.maxSubgroupSize == 32u,
          "SUBGROUP_SIZE_CTRL", "min=%u max=%u", ssc_props.minSubgroupSize, ssc_props.maxSubgroupSize);
    CHECK(v11_props.maxPerSetDescriptors >= 1024u && v11_props.maxMemoryAllocationSize >= (4ull << 30),
          "V11_LIMITS", "maxPerSet=%u maxAlloc=%llu",
          v11_props.maxPerSetDescriptors, (unsigned long long)v11_props.maxMemoryAllocationSize);
    CHECK(drv_props.driverID != 0 && drv_props.driverName[0] != '\0' &&
          drv_props.conformanceVersion.major == 0u && drv_props.conformanceVersion.minor == 0u,
          "DRIVER_PROPS", "driverID=%u name='%s' conform=%u.%u",
          (unsigned)drv_props.driverID, drv_props.driverName,
          drv_props.conformanceVersion.major, drv_props.conformanceVersion.minor);
    CHECK(v12_props.driverID == drv_props.driverID &&
          v12_props.maxTimelineSemaphoreValueDifference == UINT64_MAX,
          "V12_PROPS", "driverID=%u maxTimeline=%llu",
          (unsigned)v12_props.driverID, (unsigned long long)v12_props.maxTimelineSemaphoreValueDifference);
    CHECK(v13_props.minSubgroupSize == 32u && v13_props.maxInlineUniformBlockSize >= 256u &&
          v13_props.maxBufferSize >= (1ull << 30),
          "V13_PROPS", "minSg=%u maxIub=%u maxBuf=%llu",
          v13_props.minSubgroupSize, v13_props.maxInlineUniformBlockSize,
          (unsigned long long)v13_props.maxBufferSize);
    CHECK(v14_props.lineSubPixelPrecisionBits >= 4u && v14_props.maxPushDescriptors >= 32u &&
          v14_props.identicalMemoryTypeRequirements == VK_TRUE &&
          v14_props.earlyFragmentMultisampleCoverageAfterSampleCounting == VK_TRUE &&
          v14_props.earlyFragmentSampleMaskTestBeforeSampleCounting == VK_FALSE &&
          v14_props.copySrcLayoutCount >= 4u && v14_props.copyDstLayoutCount >= 4u,
          "V14_PROPS", "linePrec=%u pushDesc=%u identMem=%u earlyCov=%u earlySm=%u srcLay=%u dstLay=%u",
          v14_props.lineSubPixelPrecisionBits, v14_props.maxPushDescriptors,
          v14_props.identicalMemoryTypeRequirements,
          v14_props.earlyFragmentMultisampleCoverageAfterSampleCounting,
          v14_props.earlyFragmentSampleMaskTestBeforeSampleCounting,
          v14_props.copySrcLayoutCount, v14_props.copyDstLayoutCount);

    /* ---- 2. Real <vulkan/vulkan.h> Features2 chain contract ---- */
    VkPhysicalDeviceVulkan11Features v11_f = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES };
    VkPhysicalDeviceVulkan12Features v12_f = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &v11_f };
    VkPhysicalDeviceVulkan13Features v13_f = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .pNext = &v12_f };
    VkPhysicalDeviceVulkan14Features v14_f = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES, .pNext = &v13_f };
    VkPhysicalDeviceFeatures2 feats2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &v14_f };
    fn_feats2(pd, &feats2);
    CHECK(v11_f.multiview == VK_TRUE && v11_f.samplerYcbcrConversion == VK_TRUE,
          "V11_FEATS", "mv=%u ycbcr=%u", v11_f.multiview, v11_f.samplerYcbcrConversion);
    CHECK(v12_f.timelineSemaphore == VK_TRUE && v12_f.bufferDeviceAddress == VK_TRUE &&
          v12_f.descriptorIndexing == VK_TRUE && v12_f.scalarBlockLayout == VK_TRUE &&
          v12_f.vulkanMemoryModel == VK_TRUE && v12_f.vulkanMemoryModelDeviceScope == VK_TRUE,
          "V12_FEATS", "ts=%u bda=%u di=%u sbl=%u vmm=%u vmmd=%u",
          v12_f.timelineSemaphore, v12_f.bufferDeviceAddress,
          v12_f.descriptorIndexing, v12_f.scalarBlockLayout,
          v12_f.vulkanMemoryModel, v12_f.vulkanMemoryModelDeviceScope);
    CHECK(v13_f.synchronization2 == VK_TRUE && v13_f.dynamicRendering == VK_TRUE &&
          v13_f.maintenance4 == VK_TRUE && v13_f.shaderZeroInitializeWorkgroupMemory == VK_TRUE,
          "V13_FEATS", "s2=%u dr=%u m4=%u ziwm=%u",
          v13_f.synchronization2, v13_f.dynamicRendering, v13_f.maintenance4,
          v13_f.shaderZeroInitializeWorkgroupMemory);
    CHECK(v14_f.maintenance5 == VK_TRUE && v14_f.maintenance6 == VK_TRUE &&
          v14_f.pushDescriptor == VK_TRUE && v14_f.hostImageCopy == VK_TRUE &&
          v14_f.dynamicRenderingLocalRead == VK_TRUE && v14_f.globalPriorityQuery == VK_TRUE &&
          v14_f.bresenhamLines == VK_TRUE && v14_f.pipelineRobustness == VK_TRUE &&
          v14_f.shaderFloatControls2 == VK_TRUE,
          "V14_FEATS", "m5=%u m6=%u pd=%u hic=%u drlr=%u gpq=%u bres=%u pr=%u fc2=%u",
          v14_f.maintenance5, v14_f.maintenance6, v14_f.pushDescriptor, v14_f.hostImageCopy,
          v14_f.dynamicRenderingLocalRead, v14_f.globalPriorityQuery, v14_f.bresenhamLines,
          v14_f.pipelineRobustness, v14_f.shaderFloatControls2);

    if (check_dynamic_hw_advertising(inst, pd, gipa, &props2.properties, &feats2.features,
                                     &v11_props, &v11_f, &v13_props) != 0) return 1;

    /* ---- 3. BG3 (Larian FW4) & VK_KHR_swapchain v70 / EXT required entry points ---- */
    PFN_vkGetPhysicalDevicePresentRectanglesKHR fn_present_rects =
        (PFN_vkGetPhysicalDevicePresentRectanglesKHR)gipa(inst, "vkGetPhysicalDevicePresentRectanglesKHR");
    CHECK(fn_present_rects != NULL, "BG3_PRESENT_RECTS",
          "missing vkGetPhysicalDevicePresentRectanglesKHR (required by VK_KHR_swapchain v70 + Vulkan 1.1)");

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = 0u,
        .queueCount = 1u,
        .pQueuePriorities = &qprio
    };
    const char *swap_ext = "VK_KHR_swapchain";
    VkDeviceCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1u,
        .pQueueCreateInfos = &qci,
        .enabledExtensionCount = 1u,
        .ppEnabledExtensionNames = &swap_ext
    };
    VkDevice dev = VK_NULL_HANDLE;
    CHECK(fn_create_dev(pd, &dci, NULL, &dev) == VK_SUCCESS && dev != VK_NULL_HANDLE,
          "CREATE_DEV", "vkCreateDevice failed");
    CHECK(fn_gdpa(dev, "vkTrimCommandPoolKHR") == NULL && fn_gdpa(dev, "vkTrimCommandPool") != NULL,
          "GDPA_DISABLED_EXT_FILTER", "disabled VK_KHR_maintenance1 proc must return NULL");

    PFN_vkGetDeviceGroupPresentCapabilitiesKHR fn_dg_caps =
        (PFN_vkGetDeviceGroupPresentCapabilitiesKHR)fn_gdpa(dev, "vkGetDeviceGroupPresentCapabilitiesKHR");
    PFN_vkGetDeviceGroupSurfacePresentModesKHR fn_dg_modes =
        (PFN_vkGetDeviceGroupSurfacePresentModesKHR)fn_gdpa(dev, "vkGetDeviceGroupSurfacePresentModesKHR");
    PFN_vkAcquireNextImage2KHR fn_acq2 =
        (PFN_vkAcquireNextImage2KHR)fn_gdpa(dev, "vkAcquireNextImage2KHR");
    CHECK(fn_dg_caps != NULL && fn_dg_modes != NULL && fn_acq2 != NULL,
          "BG3_SWAPCHAIN_V70_PROCS", "dg_caps=%p dg_modes=%p acq2=%p",
          (void *)fn_dg_caps, (void *)fn_dg_modes, (void *)fn_acq2);

    VkDeviceGroupPresentCapabilitiesKHR dg_caps = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_GROUP_PRESENT_CAPABILITIES_KHR
    };
    CHECK(fn_dg_caps(dev, &dg_caps) == VK_SUCCESS &&
          dg_caps.presentMask[0] == 1u &&
          (dg_caps.modes & VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR) != 0u,
          "DG_PRESENT_CAPS", "mask0=0x%x modes=0x%x", dg_caps.presentMask[0], dg_caps.modes);

    /* Dedicated-allocation pNext contract: VkMemoryDedicatedRequirements MUST be populated with valid booleans. */
    PFN_vkGetDeviceBufferMemoryRequirements fn_dev_buf_mr =
        (PFN_vkGetDeviceBufferMemoryRequirements)fn_gdpa(dev, "vkGetDeviceBufferMemoryRequirements");
    CHECK(fn_dev_buf_mr != NULL, "DEV_BUF_MEM_REQ_PROC", "missing vkGetDeviceBufferMemoryRequirements");
    VkBufferCreateInfo bci_mr = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = 256u,
        .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
    };
    VkDeviceBufferMemoryRequirements dbmr_in = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_BUFFER_MEMORY_REQUIREMENTS,
        .pCreateInfo = &bci_mr
    };
    VkMemoryDedicatedRequirements ded_req = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS,
        .prefersDedicatedAllocation = (VkBool32)0xDEADBEEFu,
        .requiresDedicatedAllocation = (VkBool32)0xCAFEBABEu
    };
    VkMemoryRequirements2 mr2 = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,
        .pNext = &ded_req
    };
    fn_dev_buf_mr(dev, &dbmr_in, &mr2);
    CHECK(mr2.memoryRequirements.size >= 256u &&
          (ded_req.prefersDedicatedAllocation == VK_FALSE || ded_req.prefersDedicatedAllocation == VK_TRUE) &&
          (ded_req.requiresDedicatedAllocation == VK_FALSE || ded_req.requiresDedicatedAllocation == VK_TRUE),
          "MEM_REQ2_DEDICATED_PNEXT", "size=%llu pref=0x%x req=0x%x",
          (unsigned long long)mr2.memoryRequirements.size,
          (unsigned)ded_req.prefersDedicatedAllocation, (unsigned)ded_req.requiresDedicatedAllocation);

    /* Negative validation checks: unsupported extensions & unsupported features MUST be rejected! */
    const char *bad_ext = "VK_NONEXISTENT_FAKE_EXTENSION";
    VkDeviceCreateInfo bad_ext_dci = dci;
    bad_ext_dci.enabledExtensionCount = 1u;
    bad_ext_dci.ppEnabledExtensionNames = &bad_ext;
    VkDevice bad_dev = VK_NULL_HANDLE;
    CHECK(fn_create_dev(pd, &bad_ext_dci, NULL, &bad_dev) == VK_ERROR_EXTENSION_NOT_PRESENT &&
          bad_dev == VK_NULL_HANDLE,
          "REJECT_BAD_DEV_EXT", "vkCreateDevice failed to reject unsupported extension");

    VkPhysicalDeviceFeatures bad_feats = {0};
    bad_feats.sparseResidency16Samples = VK_TRUE;
    VkDeviceCreateInfo bad_feat_dci = dci;
    bad_feat_dci.pEnabledFeatures = &bad_feats;
    CHECK(fn_create_dev(pd, &bad_feat_dci, NULL, &bad_dev) == VK_ERROR_FEATURE_NOT_PRESENT &&
          bad_dev == VK_NULL_HANDLE,
          "REJECT_BAD_CORE_FEAT", "vkCreateDevice failed to reject unsupported sparseResidency16Samples=VK_TRUE");

    VkPhysicalDeviceVulkan14Features bad_f14 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES,
        .smoothLines = VK_TRUE
    };
    VkDeviceCreateInfo bad_f14_dci = dci;
    bad_f14_dci.pNext = &bad_f14;
    CHECK(fn_create_dev(pd, &bad_f14_dci, NULL, &bad_dev) == VK_ERROR_FEATURE_NOT_PRESENT &&
          bad_dev == VK_NULL_HANDLE,
          "REJECT_BAD_V14_FEAT", "vkCreateDevice failed to reject unsupported smoothLines=VK_TRUE");

    if (check_padded_feature_structs(pd, &dci, fn_create_dev, fn_destroy_dev) != 0) return 1;
    if (check_bind_memory_status(dev, fn_gdpa) != 0) return 1;
    if (check_implicit_unmap_churn(dev, fn_gdpa) != 0) return 1;
    if (check_max_concurrent_image_views(dev, fn_gdpa) != 0) return 1;
    if (check_copy_and_blit_contracts(dev, fn_gdpa) != 0) return 1;
    if (check_p6f4_image_contracts(inst, pd, dev, gipa, fn_gdpa) != 0) return 1;
    if (check_dyn_rendering_unused_attachments(inst, pd, gipa, fn_create_dev, fn_destroy_dev, fn_gdpa) != 0) return 1;
    if (check_shader_atomic_float(inst, pd, gipa, fn_create_dev, fn_destroy_dev, fn_gdpa) != 0) return 1;
    if (check_ray_tracing_maintenance1(inst, pd, gipa, fn_create_dev, fn_destroy_dev, fn_gdpa) != 0) return 1;
    if (check_ray_tracing_position_fetch(inst, pd, gipa, fn_create_dev, fn_destroy_dev, fn_gdpa) != 0) return 1;
    if (check_external_memory_darwin_contract(inst, pd, dev, &dci, gipa, fn_create_dev, fn_gdpa) != 0) return 1;

    fn_destroy_dev(dev, NULL);
    fn_destroy_inst(inst, NULL);
    dlclose(lib);
    printf("[PASS] test_bs_vk_spec_contracts: ALL Vulkan 1.4 & engine startup contracts verified\n");
    return 0;
}
