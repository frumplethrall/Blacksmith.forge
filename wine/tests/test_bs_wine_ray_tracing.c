/*
 * Blacksmith/wine/tests/test_bs_wine_ray_tracing.c
 * Shot 103 TDD E2E Test: Standard Khronos Vulkan Hardware Ray Tracing
 * (VK_KHR_acceleration_structure + VK_KHR_ray_query + VK_EXT_sample_locations)
 * running as a Windows x86_64 PE binary under Wine -> Blacksmith vulkan-1.dll -> Metal 4 RT.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <vulkan/vulkan.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "bs_bellows_mem_ops.h"
#include <string.h>

/* Real Vulkan 1.2 GL_EXT_ray_query SPIR-V compute shader (408 words):
 * set=0,binding=0 accelerationStructureEXT tlas; set=0,binding=1 buffer OutBuf { vec4 hits[]; };
 * tid=0 casts ray (0.5,0.5,-1)->+Z (hits triangle at t=1.0, uv=(0.25,0.25));
 * tid=1 casts ray (5.0,5.0,-1)->+Z (misses -> 0). */
static const uint32_t kRtQuerySpv[408] = {
    0x07230203u, 0x00010500u, 0x000d000bu, 0x0000005cu, 0x00000000u, 0x00020011u, 0x00000001u, 0x00020011u,
    0x00001178u, 0x0006000au, 0x5f565053u, 0x5f52484bu, 0x5f796172u, 0x72657571u, 0x00000079u, 0x0006000bu,
    0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
    0x0009000fu, 0x00000005u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x0000000bu, 0x00000025u, 0x00000028u,
    0x0000004au, 0x00060010u, 0x00000004u, 0x00000011u, 0x00000002u, 0x00000001u, 0x00000001u, 0x00040047u,
    0x0000000bu, 0x0000000bu, 0x0000001cu, 0x00040047u, 0x00000028u, 0x00000021u, 0x00000000u, 0x00040047u,
    0x00000028u, 0x00000022u, 0x00000000u, 0x00040047u, 0x00000047u, 0x00000006u, 0x00000010u, 0x00030047u,
    0x00000048u, 0x00000002u, 0x00050048u, 0x00000048u, 0x00000000u, 0x00000023u, 0x00000000u, 0x00040047u,
    0x0000004au, 0x00000021u, 0x00000001u, 0x00040047u, 0x0000004au, 0x00000022u, 0x00000000u, 0x00040047u,
    0x00000059u, 0x0000000bu, 0x00000019u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u,
    0x00040015u, 0x00000006u, 0x00000020u, 0x00000000u, 0x00040017u, 0x00000009u, 0x00000006u, 0x00000003u,
    0x00040020u, 0x0000000au, 0x00000001u, 0x00000009u, 0x0004003bu, 0x0000000au, 0x0000000bu, 0x00000001u,
    0x0004002bu, 0x00000006u, 0x0000000cu, 0x00000000u, 0x00040020u, 0x0000000du, 0x00000001u, 0x00000006u,
    0x0004002bu, 0x00000006u, 0x00000011u, 0x00000002u, 0x00020014u, 0x00000012u, 0x00030016u, 0x00000017u,
    0x00000020u, 0x00040017u, 0x00000018u, 0x00000017u, 0x00000003u, 0x0004002bu, 0x00000017u, 0x0000001du,
    0x3f000000u, 0x0004002bu, 0x00000017u, 0x0000001eu, 0xbf800000u, 0x0006002cu, 0x00000018u, 0x0000001fu,
    0x0000001du, 0x0000001du, 0x0000001eu, 0x0004002bu, 0x00000017u, 0x00000020u, 0x40a00000u, 0x0006002cu,
    0x00000018u, 0x00000021u, 0x00000020u, 0x00000020u, 0x0000001eu, 0x00021178u, 0x00000023u, 0x00040020u,
    0x00000024u, 0x00000006u, 0x00000023u, 0x0004003bu, 0x00000024u, 0x00000025u, 0x00000006u, 0x000214ddu,
    0x00000026u, 0x00040020u, 0x00000027u, 0x00000000u, 0x00000026u, 0x0004003bu, 0x00000027u, 0x00000028u,
    0x00000000u, 0x0004002bu, 0x00000006u, 0x0000002au, 0x00000001u, 0x0004002bu, 0x00000006u, 0x0000002bu,
    0x000000ffu, 0x0004002bu, 0x00000017u, 0x0000002du, 0x3a83126fu, 0x0004002bu, 0x00000017u, 0x0000002eu,
    0x00000000u, 0x0004002bu, 0x00000017u, 0x0000002fu, 0x3f800000u, 0x0006002cu, 0x00000018u, 0x00000030u,
    0x0000002eu, 0x0000002eu, 0x0000002fu, 0x0004002bu, 0x00000017u, 0x00000031u, 0x42c80000u, 0x00040015u,
    0x00000039u, 0x00000020u, 0x00000001u, 0x0004002bu, 0x00000039u, 0x0000003au, 0x00000001u, 0x00040017u,
    0x0000003fu, 0x00000017u, 0x00000002u, 0x00040017u, 0x00000046u, 0x00000017u, 0x00000004u, 0x0003001du,
    0x00000047u, 0x00000046u, 0x0003001eu, 0x00000048u, 0x00000047u, 0x00040020u, 0x00000049u, 0x0000000cu,
    0x00000048u, 0x0004003bu, 0x00000049u, 0x0000004au, 0x0000000cu, 0x0004002bu, 0x00000039u, 0x0000004bu,
    0x00000000u, 0x00040020u, 0x00000053u, 0x0000000cu, 0x00000046u, 0x0007002cu, 0x00000046u, 0x00000057u,
    0x0000002eu, 0x0000002eu, 0x0000002eu, 0x0000002eu, 0x0006002cu, 0x00000009u, 0x00000059u, 0x00000011u,
    0x0000002au, 0x0000002au, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u,
    0x00000005u, 0x000300f7u, 0x0000005au, 0x00000000u, 0x000300fbu, 0x0000000cu, 0x0000005bu, 0x000200f8u,
    0x0000005bu, 0x00050041u, 0x0000000du, 0x0000000eu, 0x0000000bu, 0x0000000cu, 0x0004003du, 0x00000006u,
    0x0000000fu, 0x0000000eu, 0x000500aeu, 0x00000012u, 0x00000013u, 0x0000000fu, 0x00000011u, 0x000300f7u,
    0x00000015u, 0x00000000u, 0x000400fau, 0x00000013u, 0x00000014u, 0x00000015u, 0x000200f8u, 0x00000014u,
    0x000200f9u, 0x0000005au, 0x000200f8u, 0x00000015u, 0x000500aau, 0x00000012u, 0x0000001cu, 0x0000000fu,
    0x0000000cu, 0x000600a9u, 0x00000018u, 0x00000022u, 0x0000001cu, 0x0000001fu, 0x00000021u, 0x0004003du,
    0x00000026u, 0x00000029u, 0x00000028u, 0x00091179u, 0x00000025u, 0x00000029u, 0x0000002au, 0x0000002bu,
    0x00000022u, 0x0000002du, 0x00000030u, 0x00000031u, 0x000200f9u, 0x00000032u, 0x000200f8u, 0x00000032u,
    0x0004117du, 0x00000012u, 0x00000037u, 0x00000025u, 0x000400f6u, 0x00000034u, 0x00000033u, 0x00000000u,
    0x000400fau, 0x00000037u, 0x00000033u, 0x00000034u, 0x000200f8u, 0x00000033u, 0x000200f9u, 0x00000032u,
    0x000200f8u, 0x00000034u, 0x0005117fu, 0x00000006u, 0x0000003bu, 0x00000025u, 0x0000003au, 0x000500aau,
    0x00000012u, 0x0000003cu, 0x0000003bu, 0x0000002au, 0x000300f7u, 0x0000003eu, 0x00000000u, 0x000400fau,
    0x0000003cu, 0x0000003du, 0x00000055u, 0x000200f8u, 0x0000003du, 0x00051788u, 0x0000003fu, 0x00000042u,
    0x00000025u, 0x0000003au, 0x00051782u, 0x00000017u, 0x00000045u, 0x00000025u, 0x0000003au, 0x00050051u,
    0x00000017u, 0x0000004fu, 0x00000042u, 0x00000000u, 0x00050051u, 0x00000017u, 0x00000051u, 0x00000042u,
    0x00000001u, 0x00070050u, 0x00000046u, 0x00000052u, 0x0000002fu, 0x00000045u, 0x0000004fu, 0x00000051u,
    0x00060041u, 0x00000053u, 0x00000054u, 0x0000004au, 0x0000004bu, 0x0000000fu, 0x0003003eu, 0x00000054u,
    0x00000052u, 0x000200f9u, 0x0000003eu, 0x000200f8u, 0x00000055u, 0x00060041u, 0x00000053u, 0x00000058u,
    0x0000004au, 0x0000004bu, 0x0000000fu, 0x0003003eu, 0x00000058u, 0x00000057u, 0x000200f9u, 0x0000003eu,
    0x000200f8u, 0x0000003eu, 0x000200f9u, 0x0000005au, 0x000200f8u, 0x0000005au, 0x000100fdu, 0x00010038u
};

#define LOAD_FN(mod, name) PFN_##name p_##name = (PFN_##name)(void *)GetProcAddress((mod), #name)

int main(void) {
    HMODULE vk = LoadLibraryA("vulkan-1.dll");
    if (!vk) { fprintf(stderr, "[FAIL] LoadLibraryA(vulkan-1.dll)\n"); return 1; }

    LOAD_FN(vk, vkCreateInstance);
    LOAD_FN(vk, vkDestroyInstance);
    LOAD_FN(vk, vkGetInstanceProcAddr);
    LOAD_FN(vk, vkEnumeratePhysicalDevices);
    LOAD_FN(vk, vkEnumerateDeviceExtensionProperties);
    LOAD_FN(vk, vkGetPhysicalDeviceFeatures2);
    LOAD_FN(vk, vkGetPhysicalDeviceProperties2);
    LOAD_FN(vk, vkCreateDevice);
    LOAD_FN(vk, vkDestroyDevice);
    LOAD_FN(vk, vkGetDeviceProcAddr);
    LOAD_FN(vk, vkGetDeviceQueue);
    LOAD_FN(vk, vkCreateBuffer);
    LOAD_FN(vk, vkAllocateMemory);
    LOAD_FN(vk, vkBindBufferMemory);
    LOAD_FN(vk, vkMapMemory);
    LOAD_FN(vk, vkGetBufferDeviceAddress);
    LOAD_FN(vk, vkCreateShaderModule);
    LOAD_FN(vk, vkCreateDescriptorSetLayout);
    LOAD_FN(vk, vkCreatePipelineLayout);
    LOAD_FN(vk, vkCreateComputePipelines);
    LOAD_FN(vk, vkCreateDescriptorPool);
    LOAD_FN(vk, vkAllocateDescriptorSets);
    LOAD_FN(vk, vkUpdateDescriptorSets);
    LOAD_FN(vk, vkCreateCommandPool);
    LOAD_FN(vk, vkAllocateCommandBuffers);
    LOAD_FN(vk, vkBeginCommandBuffer);
    LOAD_FN(vk, vkEndCommandBuffer);
    LOAD_FN(vk, vkCmdBindPipeline);
    LOAD_FN(vk, vkCmdBindDescriptorSets);
    LOAD_FN(vk, vkCmdDispatch);
    LOAD_FN(vk, vkQueueSubmit);
    LOAD_FN(vk, vkQueueWaitIdle);

    VkApplicationInfo ai;
    bs_mem_zero(NULL, &ai, sizeof(ai));
    ai.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    ai.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici;
    bs_mem_zero(NULL, &ici, sizeof(ici));
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &ai;
    VkInstance inst = VK_NULL_HANDLE;
    if (p_vkCreateInstance(&ici, NULL, &inst) != VK_SUCCESS) {
        fprintf(stderr, "[FAIL] vkCreateInstance\n"); return 1;
    }

    uint32_t pcnt = 1u;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    p_vkEnumeratePhysicalDevices(inst, &pcnt, &phys);

    uint32_t ecnt = 0u;
    p_vkEnumerateDeviceExtensionProperties(phys, NULL, &ecnt, NULL);
    VkExtensionProperties *exts = (VkExtensionProperties *)bs_mem_host_calloc(NULL, ecnt ? ecnt : 1u, sizeof(*exts));
    p_vkEnumerateDeviceExtensionProperties(phys, NULL, &ecnt, exts);
    int has_as = 0, has_rq = 0, has_dho = 0, has_sl = 0;
    for (uint32_t i = 0u; i < ecnt; i++) {
        if (strcmp(exts[i].extensionName, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) == 0) has_as = 1;
        if (strcmp(exts[i].extensionName, VK_KHR_RAY_QUERY_EXTENSION_NAME) == 0)              has_rq = 1;
        if (strcmp(exts[i].extensionName, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME) == 0) has_dho = 1;
        if (strcmp(exts[i].extensionName, VK_EXT_SAMPLE_LOCATIONS_EXTENSION_NAME) == 0)       has_sl = 1;
    }
    bs_mem_host_free(NULL, exts);
    if (!has_as || !has_rq || !has_dho || !has_sl) {
        fprintf(stderr, "[FAIL] Missing extensions: as=%d rq=%d dho=%d sl=%d\n", has_as, has_rq, has_dho, has_sl);
        return 1;
    }

    VkPhysicalDeviceRayQueryFeaturesKHR rq_feat;
    bs_mem_zero(NULL, &rq_feat, sizeof(rq_feat));
    rq_feat.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    VkPhysicalDeviceAccelerationStructureFeaturesKHR as_feat;
    bs_mem_zero(NULL, &as_feat, sizeof(as_feat));
    as_feat.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    as_feat.pNext = &rq_feat;
    VkPhysicalDeviceFeatures2 f2;
    bs_mem_zero(NULL, &f2, sizeof(f2));
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f2.pNext = &as_feat;
    p_vkGetPhysicalDeviceFeatures2(phys, &f2);
    if (!as_feat.accelerationStructure || !rq_feat.rayQuery) {
        fprintf(stderr, "[FAIL] Features2: as=%u rq=%u\n", as_feat.accelerationStructure, rq_feat.rayQuery);
        return 1;
    }

    VkPhysicalDeviceSampleLocationsPropertiesEXT sl_props;
    bs_mem_zero(NULL, &sl_props, sizeof(sl_props));
    sl_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLE_LOCATIONS_PROPERTIES_EXT;
    VkPhysicalDeviceAccelerationStructurePropertiesKHR as_props;
    bs_mem_zero(NULL, &as_props, sizeof(as_props));
    as_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
    as_props.pNext = &sl_props;
    VkPhysicalDeviceProperties2 p2;
    bs_mem_zero(NULL, &p2, sizeof(p2));
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &as_props;
    p_vkGetPhysicalDeviceProperties2(phys, &p2);
    if (as_props.maxGeometryCount < 16777215ull || sl_props.sampleLocationSampleCounts == 0u) {
        fprintf(stderr, "[FAIL] Props2: maxGeom=%llu (need >=16777215) slMask=0x%x\n",
                (unsigned long long)as_props.maxGeometryCount, sl_props.sampleLocationSampleCounts);
        return 1;
    }

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci;
    bs_mem_zero(NULL, &qci, sizeof(qci));
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueCount = 1u; qci.pQueuePriorities = &qprio;
    static const char *const kDevExts[] = {
        VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
        VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
        VK_KHR_RAY_QUERY_EXTENSION_NAME,
        VK_EXT_SAMPLE_LOCATIONS_EXTENSION_NAME
    };
    VkDeviceCreateInfo dci;
    bs_mem_zero(NULL, &dci, sizeof(dci));
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1u; dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = (uint32_t)(sizeof(kDevExts) / sizeof(kDevExts[0]));
    dci.ppEnabledExtensionNames = kDevExts;
    VkDevice dev = VK_NULL_HANDLE;
    if (p_vkCreateDevice(phys, &dci, NULL, &dev) != VK_SUCCESS) {
        fprintf(stderr, "[FAIL] vkCreateDevice\n"); return 1;
    }

    PFN_vkGetAccelerationStructureBuildSizesKHR p_GetASSizes =
        (PFN_vkGetAccelerationStructureBuildSizesKHR)p_vkGetDeviceProcAddr(dev, "vkGetAccelerationStructureBuildSizesKHR");
    PFN_vkCreateAccelerationStructureKHR p_CreateAS =
        (PFN_vkCreateAccelerationStructureKHR)p_vkGetDeviceProcAddr(dev, "vkCreateAccelerationStructureKHR");
    PFN_vkDestroyAccelerationStructureKHR p_DestroyAS =
        (PFN_vkDestroyAccelerationStructureKHR)p_vkGetDeviceProcAddr(dev, "vkDestroyAccelerationStructureKHR");
    PFN_vkGetAccelerationStructureDeviceAddressKHR p_GetASAddr =
        (PFN_vkGetAccelerationStructureDeviceAddressKHR)p_vkGetDeviceProcAddr(dev, "vkGetAccelerationStructureDeviceAddressKHR");
    PFN_vkCmdBuildAccelerationStructuresKHR p_CmdBuildAS =
        (PFN_vkCmdBuildAccelerationStructuresKHR)p_vkGetDeviceProcAddr(dev, "vkCmdBuildAccelerationStructuresKHR");
    PFN_vkCmdSetSampleLocationsEXT p_CmdSetSL =
        (PFN_vkCmdSetSampleLocationsEXT)p_vkGetDeviceProcAddr(dev, "vkCmdSetSampleLocationsEXT");
    void *p_pe_emit_fx = (void *)GetProcAddress(vk, "bs_vk_pe_record_fx_encode");
    if (!p_GetASSizes || !p_CreateAS || !p_DestroyAS || !p_GetASAddr || !p_CmdBuildAS || !p_CmdSetSL || !p_pe_emit_fx) {
        fprintf(stderr, "[FAIL] Missing device/interop proc addrs\n"); return 1;
    }
    /* Strict Khronos spec completeness (required by Enshrouded & DOOM Eternal device loaders!) */
    static const char *kReqDevProcs[] = {
        "vkCmdBuildAccelerationStructuresIndirectKHR",
        "vkBuildAccelerationStructuresKHR",
        "vkCopyAccelerationStructureKHR",
        "vkCopyAccelerationStructureToMemoryKHR",
        "vkCopyMemoryToAccelerationStructureKHR",
        "vkWriteAccelerationStructuresPropertiesKHR",
        "vkCmdCopyAccelerationStructureToMemoryKHR",
        "vkCmdCopyMemoryToAccelerationStructureKHR",
        "vkGetDeviceAccelerationStructureCompatibilityKHR",
        "vkCreateDeferredOperationKHR",
        "vkDestroyDeferredOperationKHR",
        "vkGetDeferredOperationMaxConcurrencyKHR",
        "vkGetDeferredOperationResultKHR",
        "vkDeferredOperationJoinKHR"
    };
    for (size_t pi = 0u; pi < sizeof(kReqDevProcs) / sizeof(kReqDevProcs[0]); pi++) {
        if (!p_vkGetDeviceProcAddr(dev, kReqDevProcs[pi])) {
            fprintf(stderr, "[FAIL] Missing required KHR device proc: %s\n", kReqDevProcs[pi]);
            return 1;
        }
    }
    if (!p_vkGetInstanceProcAddr(inst, "vkGetPhysicalDeviceMultisamplePropertiesEXT")) {
        fprintf(stderr, "[FAIL] Missing required EXT instance proc: vkGetPhysicalDeviceMultisamplePropertiesEXT\n");
        return 1;
    }

    /* Allocate shared host-visible UMA memory for VB, scratch, instances, output, BLAS/TLAS */
    VkMemoryAllocateInfo mai;
    bs_mem_zero(NULL, &mai, sizeof(mai));
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = 1024u * 1024u;
    mai.memoryTypeIndex = 0u;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    p_vkAllocateMemory(dev, &mai, NULL, &mem);
    uint8_t *mapped = NULL;
    p_vkMapMemory(dev, mem, 0, mai.allocationSize, 0, (void **)&mapped);

    const VkDeviceSize bsz[6] = { 256, 262144, 4096, 256, 65536, 65536 };
    const VkDeviceSize boff[6] = { 0, 4096, 270336, 278528, 286720, 352256 };
    VkBuffer bufs[6];
    VkDeviceAddress bda[6];
    for (int i = 0; i < 6; i++) {
        VkBufferCreateInfo bci;
        bs_mem_zero(NULL, &bci, sizeof(bci));
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = bsz[i];
        bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                    VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                    VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
        p_vkCreateBuffer(dev, &bci, NULL, &bufs[i]);
        p_vkBindBufferMemory(dev, bufs[i], mem, boff[i]);
        VkBufferDeviceAddressInfo bdai = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, bufs[i] };
        bda[i] = p_vkGetBufferDeviceAddress(dev, &bdai);
    }

    /* Triangle vertices in buffer 0 */
    const float tri[9] = { 0.0f, 0.0f, 0.0f,  2.0f, 0.0f, 0.0f,  0.0f, 2.0f, 0.0f };
    bs_mem_copy(NULL, mapped + boff[0], sizeof(tri), tri, sizeof(tri));

    /* BLAS geometry & sizes */
    VkAccelerationStructureGeometryKHR blas_geom;
    bs_mem_zero(NULL, &blas_geom, sizeof(blas_geom));
    blas_geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    blas_geom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    blas_geom.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    blas_geom.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    blas_geom.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    blas_geom.geometry.triangles.vertexData.deviceAddress = bda[0];
    blas_geom.geometry.triangles.vertexStride = 12u;
    blas_geom.geometry.triangles.maxVertex = 3u;
    blas_geom.geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;

    VkAccelerationStructureBuildGeometryInfoKHR blas_bi;
    bs_mem_zero(NULL, &blas_bi, sizeof(blas_bi));
    blas_bi.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    blas_bi.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    blas_bi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    blas_bi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    blas_bi.geometryCount = 1u;
    blas_bi.pGeometries = &blas_geom;
    uint32_t prim_cnt = 1u;
    VkAccelerationStructureBuildSizesInfoKHR blas_sz;
    bs_mem_zero(NULL, &blas_sz, sizeof(blas_sz));
    blas_sz.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    p_GetASSizes(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &blas_bi, &prim_cnt, &blas_sz);
    if (blas_sz.accelerationStructureSize == 0u) {
        fprintf(stderr, "[FAIL] BLAS size == 0\n"); return 1;
    }

    VkAccelerationStructureCreateInfoKHR asci;
    bs_mem_zero(NULL, &asci, sizeof(asci));
    asci.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    asci.buffer = bufs[4]; asci.offset = 0u; asci.size = blas_sz.accelerationStructureSize;
    asci.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    VkAccelerationStructureKHR blas = VK_NULL_HANDLE;
    p_CreateAS(dev, &asci, NULL, &blas);
    VkAccelerationStructureDeviceAddressInfoKHR asdai = {
        VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, NULL, blas
    };
    VkDeviceAddress blas_addr = p_GetASAddr(dev, &asdai);

    /* Write standard Khronos VkAccelerationStructureInstanceKHR (row-major 3x4) into buffer 2 */
    VkAccelerationStructureInstanceKHR inst_vk;
    bs_mem_zero(NULL, &inst_vk, sizeof(inst_vk));
    inst_vk.transform.matrix[0][0] = 1.0f;
    inst_vk.transform.matrix[1][1] = 1.0f;
    inst_vk.transform.matrix[2][2] = 1.0f;
    inst_vk.mask = 0xFFu;
    inst_vk.accelerationStructureReference = blas_addr;
    bs_mem_copy(NULL, mapped + boff[2], sizeof(inst_vk), &inst_vk, sizeof(inst_vk));

    VkAccelerationStructureGeometryKHR tlas_geom;
    bs_mem_zero(NULL, &tlas_geom, sizeof(tlas_geom));
    tlas_geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    tlas_geom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    tlas_geom.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    tlas_geom.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    tlas_geom.geometry.instances.data.deviceAddress = bda[2];

    VkAccelerationStructureBuildGeometryInfoKHR tlas_bi;
    bs_mem_zero(NULL, &tlas_bi, sizeof(tlas_bi));
    tlas_bi.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    tlas_bi.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    tlas_bi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    tlas_bi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    tlas_bi.geometryCount = 1u;
    tlas_bi.pGeometries = &tlas_geom;
    VkAccelerationStructureBuildSizesInfoKHR tlas_sz;
    bs_mem_zero(NULL, &tlas_sz, sizeof(tlas_sz));
    tlas_sz.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    p_GetASSizes(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &tlas_bi, &prim_cnt, &tlas_sz);

    asci.buffer = bufs[5]; asci.size = tlas_sz.accelerationStructureSize;
    asci.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
    p_CreateAS(dev, &asci, NULL, &tlas);

    /* Compute pipeline + descriptor set with VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR */
    VkShaderModuleCreateInfo smci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(kRtQuerySpv), kRtQuerySpv };
    VkShaderModule sm = VK_NULL_HANDLE;
    p_vkCreateShaderModule(dev, &smci, NULL, &sm);

    VkDescriptorSetLayoutBinding dslb[2];
    bs_mem_zero(NULL, dslb, sizeof(dslb));
    dslb[0].binding = 0u; dslb[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    dslb[0].descriptorCount = 1u; dslb[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    dslb[1].binding = 1u; dslb[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    dslb[1].descriptorCount = 1u; dslb[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo dslci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 2u, dslb };
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    p_vkCreateDescriptorSetLayout(dev, &dslci, NULL, &dsl);

    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1u, &dsl, 0, NULL };
    VkPipelineLayout pl = VK_NULL_HANDLE;
    p_vkCreatePipelineLayout(dev, &plci, NULL, &pl);

    VkComputePipelineCreateInfo cpci;
    bs_mem_zero(NULL, &cpci, sizeof(cpci));
    cpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = sm;
    cpci.stage.pName = "main";
    cpci.layout = pl;
    VkPipeline pipe = VK_NULL_HANDLE;
    p_vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1u, &cpci, NULL, &pipe);

    VkDescriptorPoolSize dps[2] = {
        { VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1u },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u }
    };
    VkDescriptorPoolCreateInfo dpci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1u, 2u, dps };
    VkDescriptorPool dp = VK_NULL_HANDLE;
    p_vkCreateDescriptorPool(dev, &dpci, NULL, &dp);
    VkDescriptorSetAllocateInfo dsai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dp, 1u, &dsl };
    VkDescriptorSet ds = VK_NULL_HANDLE;
    p_vkAllocateDescriptorSets(dev, &dsai, &ds);

    VkWriteDescriptorSetAccelerationStructureKHR was = {
        VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR, NULL, 1u, &tlas
    };
    VkDescriptorBufferInfo dbi = { bufs[3], 0u, 256u };
    VkWriteDescriptorSet wds[2];
    bs_mem_zero(NULL, wds, sizeof(wds));
    wds[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; wds[0].pNext = &was;
    wds[0].dstSet = ds; wds[0].dstBinding = 0u; wds[0].descriptorCount = 1u;
    wds[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    wds[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    wds[1].dstSet = ds; wds[1].dstBinding = 1u; wds[1].descriptorCount = 1u;
    wds[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; wds[1].pBufferInfo = &dbi;
    p_vkUpdateDescriptorSets(dev, 2u, wds, 0u, NULL);

    /* Record BLAS build -> TLAS build -> Ray Query Dispatch in ONE VkCommandBuffer */
    VkCommandPoolCreateInfo cmdpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cmdp = VK_NULL_HANDLE;
    p_vkCreateCommandPool(dev, &cmdpci, NULL, &cmdp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cmdp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1u };
    VkCommandBuffer cb = VK_NULL_HANDLE;
    p_vkAllocateCommandBuffers(dev, &cbai, &cb);
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    p_vkBeginCommandBuffer(cb, &cbbi);

    blas_bi.dstAccelerationStructure = blas;
    blas_bi.scratchData.deviceAddress = bda[1];
    VkAccelerationStructureBuildRangeInfoKHR range = { 1u, 0u, 0u, 0u };
    const VkAccelerationStructureBuildRangeInfoKHR *p_range = &range;
    p_CmdBuildAS(cb, 1u, &blas_bi, &p_range);

    tlas_bi.dstAccelerationStructure = tlas;
    tlas_bi.scratchData.deviceAddress = bda[1];
    p_CmdBuildAS(cb, 1u, &tlas_bi, &p_range);

    p_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    p_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0u, 1u, &ds, 0u, NULL);
    p_vkCmdDispatch(cb, 1u, 1u, 1u);
    p_vkEndCommandBuffer(cb);

    VkQueue q = VK_NULL_HANDLE;
    p_vkGetDeviceQueue(dev, 0u, 0u, &q);
    VkSubmitInfo si;
    bs_mem_zero(NULL, &si, sizeof(si));
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1u; si.pCommandBuffers = &cb;
    p_vkQueueSubmit(q, 1u, &si, VK_NULL_HANDLE);
    p_vkQueueWaitIdle(q);

    const float *hits_ptr = (const float *)(mapped + boff[3]);
    float hits[5] = { hits_ptr[0], hits_ptr[1], hits_ptr[2], hits_ptr[3], hits_ptr[4] };
    int ok = (hits[0] > 0.5f && fabsf(hits[1] - 1.0f) < 1e-3f &&
              fabsf(hits[2] - 0.25f) < 1e-3f && fabsf(hits[3] - 0.25f) < 1e-3f &&
              hits[4] < 0.5f);
    p_DestroyAS(dev, tlas, NULL);
    p_DestroyAS(dev, blas, NULL);
    p_vkDestroyDevice(dev, NULL);
    p_vkDestroyInstance(inst, NULL);

    if (!ok) {
        fprintf(stderr, "[FAIL] WINE_RT: hits=(%.3f,%.3f,%.3f,%.3f | %.3f)\n",
                hits[0], hits[1], hits[2], hits[3], hits[4]);
        return 1;
    }
    printf("WINE_RAY_TRACING_PASS: VK_KHR_acceleration_structure + VK_KHR_ray_query + VK_EXT_sample_locations hit t=%.2f uv=(%.2f,%.2f) miss=0\n",
           hits[1], hits[2], hits[3]);
    return 0;
}
