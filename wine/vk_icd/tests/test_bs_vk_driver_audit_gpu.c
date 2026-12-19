/*
 * Blacksmith/wine/vk_icd/tests/test_bs_vk_driver_audit_gpu.c
 * Real Runtime Behavioral Vulkan 1.4 Driver Audit (METAL 4 GPU, BLACKSMITH_VK_STRICT=1).
 *
 * Replaces symbol-only smoke checks with real behavioral execution:
 *   1. Audits every advertised instance & device extension (forbids deleted fake exts).
 *   2. Proves negative validation rejects bad layers, bad extensions, bad queue family,
 *      and every unimplemented core / Vulkan 1.1-1.4 feature bit.
 *   3. Verifies physical device limits, conformanceVersion (0.0), and pNext layout preservation.
 *   4. Audits format properties across core formats and mandatory feature bits.
 *   5. Calls real Vulkan 1.0-1.4 APIs (memory, BDA, fences, timeline semaphores, events,
 *      descriptor layouts/sets/templates, samplers, pipeline cache, query pools, and a real
 *      Direct-AIR Metal 4 compute shader dispatch) verifying real non-stub return values!
 */
#include "bs_bellows_mem_ops.h"
#include "vk_icd_nibbler_gate.h"

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#define AUDIT_CHECK(cond, tag, ...)                                             \
    do {                                                                        \
        if (!(cond)) {                                                          \
            fprintf(stderr, "[FAIL] DRIVER_AUDIT %s: ", (tag));                 \
            fprintf(stderr, __VA_ARGS__);                                       \
            fprintf(stderr, "\n");                                              \
            return 1;                                                           \
        }                                                                       \
    } while (0)

typedef PFN_vkVoidFunction (*pfn_icd_gipa_t)(VkInstance, const char *);

/* Valid SPIR-V 1.3 compute shader: writes 0xB1AC5F17u into SSBO set=0, binding=0, idx=0. */
static const uint32_t kAuditWriteCsSpv[] = {
    0x07230203u, 0x00010300u, 0x000d000bu, 0x00000014u, 0x00000000u,
    0x00020011u, 0x00000001u, 0x0003000eu, 0x00000000u, 0x00000001u,
    0x0005000fu, 0x00000005u, 0x00000004u, 0x6e69616du, 0x00000000u,
    0x00060010u, 0x00000004u, 0x00000011u, 0x00000001u, 0x00000001u, 0x00000001u,
    0x00040047u, 0x00000008u, 0x00000006u, 0x00000004u,
    0x00050048u, 0x00000009u, 0x00000000u, 0x00000023u, 0x00000000u,
    0x00030047u, 0x00000009u, 0x00000002u,
    0x00040047u, 0x0000000bu, 0x00000022u, 0x00000000u,
    0x00040047u, 0x0000000bu, 0x00000021u, 0x00000000u,
    0x00020013u, 0x00000002u,
    0x00030021u, 0x00000003u, 0x00000002u,
    0x00040015u, 0x00000006u, 0x00000020u, 0x00000000u,
    0x00040015u, 0x00000007u, 0x00000020u, 0x00000001u,
    0x0003001du, 0x00000008u, 0x00000006u,
    0x0003001eu, 0x00000009u, 0x00000008u,
    0x00040020u, 0x0000000au, 0x0000000cu, 0x00000009u,
    0x0004003bu, 0x0000000au, 0x0000000bu, 0x0000000cu,
    0x0004002bu, 0x00000007u, 0x0000000cu, 0x00000000u,
    0x0004002bu, 0x00000006u, 0x0000000du, 0xb1ac5f17u,
    0x00040020u, 0x0000000eu, 0x0000000cu, 0x00000006u,
    0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u,
    0x000200f8u, 0x00000005u,
    0x00060041u, 0x0000000eu, 0x0000000fu, 0x0000000bu, 0x0000000cu, 0x0000000cu,
    0x0003003eu, 0x0000000fu, 0x0000000du,
    0x000100fdu,
    0x00010038u
};

/* Valid SPIR-V 1.3 compute shader: OpCapability StorageImageExtendedFormats,
 * writes vec4(1.5, -2.25, 0, 1) to rg16f storage image (set=0,b=0) and reads it back into SSBO (set=0,b=1). */
static const uint32_t kAuditExtStorageImgCsSpv[] = {
    0x07230203u, 0x00010300u, 0x00070000u, 0x00000021u, 0x00000000u, 0x00020011u,
    0x00000001u, 0x00020011u, 0x00000031u, 0x0003000eu, 0x00000000u, 0x00000001u,
    0x0005000fu, 0x00000005u, 0x00000001u, 0x6e69616du, 0x00000000u, 0x00060010u,
    0x00000001u, 0x00000011u, 0x00000001u, 0x00000001u, 0x00000001u, 0x00040047u,
    0x00000002u, 0x00000022u, 0x00000000u, 0x00040047u, 0x00000002u, 0x00000021u,
    0x00000000u, 0x00040047u, 0x00000003u, 0x00000006u, 0x00000004u, 0x00050048u,
    0x00000004u, 0x00000000u, 0x00000023u, 0x00000000u, 0x00030047u, 0x00000004u,
    0x00000002u, 0x00040047u, 0x00000005u, 0x00000022u, 0x00000000u, 0x00040047u,
    0x00000005u, 0x00000021u, 0x00000001u, 0x00020013u, 0x00000006u, 0x00030021u,
    0x00000007u, 0x00000006u, 0x00030016u, 0x00000008u, 0x00000020u, 0x00040015u,
    0x00000009u, 0x00000020u, 0x00000001u, 0x00040015u, 0x0000000au, 0x00000020u,
    0x00000000u, 0x00040017u, 0x0000000bu, 0x00000009u, 0x00000002u, 0x00040017u,
    0x0000000cu, 0x00000008u, 0x00000004u, 0x00090019u, 0x0000000du, 0x00000008u,
    0x00000001u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000002u, 0x00000007u,
    0x00040020u, 0x0000000eu, 0x00000000u, 0x0000000du, 0x0004003bu, 0x0000000eu,
    0x00000002u, 0x00000000u, 0x0003001du, 0x00000003u, 0x00000008u, 0x0003001eu,
    0x00000004u, 0x00000003u, 0x00040020u, 0x0000000fu, 0x0000000cu, 0x00000004u,
    0x0004003bu, 0x0000000fu, 0x00000005u, 0x0000000cu, 0x00040020u, 0x00000010u,
    0x0000000cu, 0x00000008u, 0x0004002bu, 0x00000009u, 0x00000011u, 0x00000000u,
    0x0004002bu, 0x00000009u, 0x00000012u, 0x00000001u, 0x0005002cu, 0x0000000bu,
    0x00000013u, 0x00000011u, 0x00000011u, 0x0004002bu, 0x00000008u, 0x00000014u,
    0x3fc00000u, 0x0004002bu, 0x00000008u, 0x00000015u, 0xc0100000u, 0x0004002bu,
    0x00000008u, 0x00000016u, 0x00000000u, 0x0004002bu, 0x00000008u, 0x00000017u,
    0x3f800000u, 0x0007002cu, 0x0000000cu, 0x00000018u, 0x00000014u, 0x00000015u,
    0x00000016u, 0x00000017u, 0x00050036u, 0x00000006u, 0x00000001u, 0x00000000u,
    0x00000007u, 0x000200f8u, 0x00000019u, 0x0004003du, 0x0000000du, 0x0000001au,
    0x00000002u, 0x00040063u, 0x0000001au, 0x00000013u, 0x00000018u, 0x0004003du,
    0x0000000du, 0x0000001bu, 0x00000002u, 0x00050062u, 0x0000000cu, 0x0000001cu,
    0x0000001bu, 0x00000013u, 0x00050051u, 0x00000008u, 0x0000001du, 0x0000001cu,
    0x00000000u, 0x00050051u, 0x00000008u, 0x0000001eu, 0x0000001cu, 0x00000001u,
    0x00060041u, 0x00000010u, 0x0000001fu, 0x00000005u, 0x00000011u, 0x00000011u,
    0x00060041u, 0x00000010u, 0x00000020u, 0x00000005u, 0x00000011u, 0x00000012u,
    0x0003003eu, 0x0000001fu, 0x0000001du, 0x0003003eu, 0x00000020u, 0x0000001eu,
    0x000100fdu, 0x00010038u
};

/* Valid SPIR-V 1.3 compute shader: StorageImageArrayNonUniformIndexing + RuntimeDescriptorArray.
 * 4 divergent lanes in one SIMD group index storage_imgs[lane & 1] (NonUniform), write/read, store to SSBO. */
static const uint32_t kAuditNonUnifStorageImgCsSpv[] = {
    0x07230203u, 0x00010300u, 0x00070000u, 0x0000002cu, 0x00000000u, 0x00020011u,
    0x00000001u, 0x00020011u, 0x000014b6u, 0x00020011u, 0x000014b5u, 0x00020011u,
    0x000014bdu, 0x0008000au, 0x5f565053u, 0x5f545845u, 0x63736564u, 0x74706972u,
    0x695f726fu, 0x7865646eu, 0x00676e69u, 0x0003000eu, 0x00000000u, 0x00000001u,
    0x0006000fu, 0x00000005u, 0x00000001u, 0x6e69616du, 0x00000000u, 0x00000002u,
    0x00060010u, 0x00000001u, 0x00000011u, 0x00000004u, 0x00000001u, 0x00000001u,
    0x00040047u, 0x00000002u, 0x0000000bu, 0x0000001cu, 0x00040047u, 0x00000003u,
    0x00000022u, 0x00000000u, 0x00040047u, 0x00000003u, 0x00000021u, 0x00000000u,
    0x00040047u, 0x00000004u, 0x00000006u, 0x00000004u, 0x00050048u, 0x00000005u,
    0x00000000u, 0x00000023u, 0x00000000u, 0x00030047u, 0x00000005u, 0x00000002u,
    0x00040047u, 0x00000006u, 0x00000022u, 0x00000000u, 0x00040047u, 0x00000006u,
    0x00000021u, 0x00000001u, 0x00030047u, 0x00000007u, 0x000014b4u, 0x00030047u,
    0x00000008u, 0x000014b4u, 0x00030047u, 0x00000009u, 0x000014b4u, 0x00020013u,
    0x0000000au, 0x00030021u, 0x0000000bu, 0x0000000au, 0x00030016u, 0x0000000cu,
    0x00000020u, 0x00040015u, 0x0000000du, 0x00000020u, 0x00000001u, 0x00040015u,
    0x0000000eu, 0x00000020u, 0x00000000u, 0x00040017u, 0x0000000fu, 0x0000000eu,
    0x00000003u, 0x00040017u, 0x00000010u, 0x0000000du, 0x00000002u, 0x00040017u,
    0x00000011u, 0x0000000cu, 0x00000004u, 0x00040020u, 0x00000012u, 0x00000001u,
    0x0000000fu, 0x0004003bu, 0x00000012u, 0x00000002u, 0x00000001u, 0x00090019u,
    0x00000013u, 0x0000000cu, 0x00000001u, 0x00000000u, 0x00000000u, 0x00000000u,
    0x00000002u, 0x00000001u, 0x0003001du, 0x00000014u, 0x00000013u, 0x00040020u,
    0x00000015u, 0x00000000u, 0x00000014u, 0x00040020u, 0x00000016u, 0x00000000u,
    0x00000013u, 0x0004003bu, 0x00000015u, 0x00000003u, 0x00000000u, 0x0003001du,
    0x00000004u, 0x0000000eu, 0x0003001eu, 0x00000005u, 0x00000004u, 0x00040020u,
    0x00000017u, 0x0000000cu, 0x00000005u, 0x0004003bu, 0x00000017u, 0x00000006u,
    0x0000000cu, 0x00040020u, 0x00000018u, 0x0000000cu, 0x0000000eu, 0x0004002bu,
    0x0000000du, 0x00000019u, 0x00000000u, 0x0004002bu, 0x0000000eu, 0x0000001au,
    0x00000001u, 0x0004002bu, 0x0000000eu, 0x0000001bu, 0x0000000au, 0x0004002bu,
    0x0000000eu, 0x0000001cu, 0x00000064u, 0x0004002bu, 0x0000000cu, 0x0000001du,
    0x00000000u, 0x00050036u, 0x0000000au, 0x00000001u, 0x00000000u, 0x0000000bu,
    0x000200f8u, 0x0000001eu, 0x0004003du, 0x0000000fu, 0x0000001fu, 0x00000002u,
    0x00050051u, 0x0000000eu, 0x00000020u, 0x0000001fu, 0x00000000u, 0x000500c7u,
    0x0000000eu, 0x00000007u, 0x00000020u, 0x0000001au, 0x0004007cu, 0x0000000du,
    0x00000021u, 0x00000020u, 0x00050050u, 0x00000010u, 0x00000022u, 0x00000021u,
    0x00000019u, 0x00050041u, 0x00000016u, 0x00000008u, 0x00000003u, 0x00000007u,
    0x0004003du, 0x00000013u, 0x00000009u, 0x00000008u, 0x00050080u, 0x0000000eu,
    0x00000023u, 0x00000020u, 0x0000001bu, 0x00050084u, 0x0000000eu, 0x00000024u,
    0x00000007u, 0x0000001cu, 0x00050080u, 0x0000000eu, 0x00000025u, 0x00000023u,
    0x00000024u, 0x00040070u, 0x0000000cu, 0x00000026u, 0x00000025u, 0x00070050u,
    0x00000011u, 0x00000027u, 0x00000026u, 0x0000001du, 0x0000001du, 0x0000001du,
    0x00040063u, 0x00000009u, 0x00000022u, 0x00000027u, 0x00050062u, 0x00000011u,
    0x00000028u, 0x00000009u, 0x00000022u, 0x00050051u, 0x0000000cu, 0x00000029u,
    0x00000028u, 0x00000000u, 0x0004006du, 0x0000000eu, 0x0000002au, 0x00000029u,
    0x00060041u, 0x00000018u, 0x0000002bu, 0x00000006u, 0x00000019u, 0x00000021u,
    0x0003003eu, 0x0000002bu, 0x0000002au, 0x000100fdu, 0x00010038u
};

static int audit_instance_validation(pfn_icd_gipa_t gipa) {
    PFN_vkCreateInstance fn_ci = (PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance");
    PFN_vkEnumerateInstanceExtensionProperties fn_eie =
        (PFN_vkEnumerateInstanceExtensionProperties)gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties");
    AUDIT_CHECK(fn_ci && fn_eie, "INST_PROCS", "missing vkCreateInstance / vkEnumerateInstanceExtensionProperties");

    uint32_t ie_cnt = 0u;
    AUDIT_CHECK(fn_eie(NULL, &ie_cnt, NULL) == VK_SUCCESS && ie_cnt > 0u,
                "ENUM_INST_EXT_CNT", "expected >0 instance extensions, got %u", ie_cnt);
    VkExtensionProperties *iexts = (VkExtensionProperties *)bs_mem_host_calloc(NULL, ie_cnt, sizeof(*iexts));
    AUDIT_CHECK(iexts != NULL, "OOM_IEXTS", "calloc failed");
    AUDIT_CHECK(fn_eie(NULL, &ie_cnt, iexts) == VK_SUCCESS, "ENUM_INST_EXT", "enum failed");
    int has_debug_utils = 0;
    int has_debug_report = 0;
    for (uint32_t i = 0u; i < ie_cnt; i++) {
        AUDIT_CHECK(iexts[i].extensionName[0] != '\0' && iexts[i].specVersion > 0u,
                    "INST_EXT_VALID", "malformed instance extension at %u", i);
        if (strcmp(iexts[i].extensionName, "VK_EXT_debug_utils") == 0 && iexts[i].specVersion >= 2u) {
            has_debug_utils = 1;
        }
        if (strcmp(iexts[i].extensionName, "VK_EXT_debug_report") == 0 && iexts[i].specVersion >= 10u) {
            has_debug_report = 1;
        }
    }
    bs_mem_host_free(NULL, iexts);
    AUDIT_CHECK(has_debug_utils == 1, "HAS_DEBUG_UTILS", "VK_EXT_debug_utils missing from instance extensions");
    AUDIT_CHECK(has_debug_report == 1, "HAS_DEBUG_REPORT", "VK_EXT_debug_report missing from instance extensions");

    VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "test_bs_vk_driver_audit_gpu",
        .apiVersion = VK_API_VERSION_1_4
    };
    const char *bad_layer = "VK_LAYER_NONEXISTENT_AUDIT";
    VkInstanceCreateInfo bad_l = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app,
        .enabledLayerCount = 1u,
        .ppEnabledLayerNames = &bad_layer
    };
    VkInstance inst = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_ci(&bad_l, NULL, &inst) == VK_ERROR_LAYER_NOT_PRESENT && inst == VK_NULL_HANDLE,
                "REJECT_BAD_LAYER", "vkCreateInstance accepted unknown layer");

    const char *bad_ext = "VK_EXT_nonexistent_audit_ext";
    VkInstanceCreateInfo bad_e = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app,
        .enabledExtensionCount = 1u,
        .ppEnabledExtensionNames = &bad_ext
    };
    AUDIT_CHECK(fn_ci(&bad_e, NULL, &inst) == VK_ERROR_EXTENSION_NOT_PRESENT && inst == VK_NULL_HANDLE,
                "REJECT_BAD_INST_EXT", "vkCreateInstance accepted unsupported VK_EXT_nonexistent_audit_ext");
    printf("[PASS] A1 instance extension list (%u valid) + negative validation\n", ie_cnt);
    return 0;
}

static int audit_device_caps_and_negative_validation(pfn_icd_gipa_t gipa, VkInstance inst, VkPhysicalDevice pd) {
    PFN_vkEnumerateDeviceExtensionProperties fn_ede =
        (PFN_vkEnumerateDeviceExtensionProperties)gipa(inst, "vkEnumerateDeviceExtensionProperties");
    PFN_vkGetPhysicalDeviceProperties2 fn_gp2 =
        (PFN_vkGetPhysicalDeviceProperties2)gipa(inst, "vkGetPhysicalDeviceProperties2");
    PFN_vkGetPhysicalDeviceFormatProperties2 fn_gfp2 =
        (PFN_vkGetPhysicalDeviceFormatProperties2)gipa(inst, "vkGetPhysicalDeviceFormatProperties2");
    PFN_vkCreateDevice fn_cd = (PFN_vkCreateDevice)gipa(inst, "vkCreateDevice");
    AUDIT_CHECK(fn_ede && fn_gp2 && fn_gfp2 && fn_cd, "PD_PROCS", "missing physical device query procs");

    static const char *const kBannedFakeExts[] = {
        "VK_EXT_extended_dynamic_state2", "VK_EXT_debug_report",
        "VK_KHR_cooperative_matrix", "VK_NVX_binary_import",
    };
    static const char *const kReqPromotedExts[] = {
        "VK_KHR_device_group", "VK_KHR_line_rasterization", "VK_EXT_line_rasterization",
        "VK_KHR_vertex_attribute_divisor", "VK_KHR_index_type_uint8",
        "VK_KHR_shader_subgroup_rotate", "VK_KHR_shader_expect_assume",
        "VK_KHR_variable_pointers", "VK_KHR_relaxed_block_layout",
        "VK_EXT_separate_stencil_usage", "VK_EXT_tooling_info",
    };
    uint32_t de_cnt = 0u, req_found_mask = 0u;
    int has_rt_ext = 0;
    AUDIT_CHECK(fn_ede(pd, NULL, &de_cnt, NULL) == VK_SUCCESS && de_cnt >= 95u,
                "ENUM_DEV_EXT_CNT", "expected >=95 device exts, got %u", de_cnt);
    VkExtensionProperties *dexts = (VkExtensionProperties *)bs_mem_host_calloc(NULL, de_cnt, sizeof(*dexts));
    AUDIT_CHECK(dexts != NULL && fn_ede(pd, NULL, &de_cnt, dexts) == VK_SUCCESS, "ENUM_DEV_EXT", "device ext enum failed");
    for (uint32_t i = 0u; i < de_cnt; i++) {
        AUDIT_CHECK(dexts[i].extensionName[0] != '\0' && dexts[i].specVersion > 0u, "DEV_EXT_VALID", "malformed dev ext at %u", i);
        for (size_t b = 0u; b < 4u; b++)
            AUDIT_CHECK(strcmp(dexts[i].extensionName, kBannedFakeExts[b]) != 0, "NO_FAKE_DEV_EXT", "bad ext %s", kBannedFakeExts[b]);
        for (size_t r = 0u; r < 11u; r++)
            if (strcmp(dexts[i].extensionName, kReqPromotedExts[r]) == 0) req_found_mask |= (1u << r);
        if (strcmp(dexts[i].extensionName, "VK_KHR_ray_tracing_pipeline") == 0) has_rt_ext = 1;
    }
    bs_mem_host_free(NULL, dexts);
    AUDIT_CHECK(req_found_mask == ((1u << 11u) - 1u), "REQ_PROMOTED_DEV_EXTS", "missing promoted exts mask=0x%x", req_found_mask);
    float qp = 1.0f;
    VkDeviceQueueCreateInfo q2_qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0u, 0u, 1u, &qp };
    const char *q2_exts[] = { "VK_KHR_swapchain", "VK_KHR_device_group", "VK_KHR_line_rasterization",
        "VK_KHR_deferred_host_operations", "VK_KHR_acceleration_structure", "VK_KHR_ray_tracing_pipeline",
        "VK_KHR_ray_query", "VK_KHR_pipeline_library" };
    VkDeviceCreateInfo q2_dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0u, 1u, &q2_qci, 0u, NULL, has_rt_ext ? 8u : 3u, q2_exts, NULL };
    VkDevice q2_dev = VK_NULL_HANDLE;
    PFN_vkDestroyDevice fn_dd = (PFN_vkDestroyDevice)gipa(inst, "vkDestroyDevice");
    AUDIT_CHECK(fn_dd && fn_cd(pd, &q2_dci, NULL, &q2_dev) == VK_SUCCESS && q2_dev != VK_NULL_HANDLE, "Q2RTX_DEV_CREATE", "q2rtx dev create failed");
    fn_dd(q2_dev, NULL);

    VkImageLayout src_layouts[16];
    VkImageLayout dst_layouts[16];
    bs_mem_zero(NULL, src_layouts, sizeof(src_layouts));
    bs_mem_zero(NULL, dst_layouts, sizeof(dst_layouts));
    VkPhysicalDeviceSampleLocationsPropertiesEXT slp = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLE_LOCATIONS_PROPERTIES_EXT
    };
    VkPhysicalDeviceVulkan14Properties p14 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_PROPERTIES,
        .pNext = &slp,
        .copySrcLayoutCount = 16u,
        .pCopySrcLayouts = src_layouts,
        .copyDstLayoutCount = 16u,
        .pCopyDstLayouts = dst_layouts
    };
    VkPhysicalDeviceVulkan13Properties p13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES, .pNext = &p14
    };
    VkPhysicalDeviceVulkan12Properties p12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES, .pNext = &p13
    };
    VkPhysicalDeviceVulkan11Properties p11 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES, .pNext = &p12
    };
    VkPhysicalDeviceProperties2 p2 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p11
    };
    fn_gp2(pd, &p2);
    AUDIT_CHECK(p2.properties.apiVersion >= VK_API_VERSION_1_4, "API_1_4", "apiVersion < 1.4");
    AUDIT_CHECK(p12.conformanceVersion.major == 0u && p12.conformanceVersion.minor == 0u,
                "CONFORM_ZERO", "fake conformanceVersion %u.%u",
                p12.conformanceVersion.major, p12.conformanceVersion.minor);
    AUDIT_CHECK(p12.shaderSignedZeroInfNanPreserveFloat32 == VK_TRUE &&
                p12.shaderSignedZeroInfNanPreserveFloat16 == VK_TRUE &&
                p12.shaderRoundingModeRTEFloat32 == VK_TRUE &&
                p12.shaderRoundingModeRTEFloat16 == VK_TRUE &&
                p12.shaderDenormPreserveFloat32 == VK_FALSE &&
                p12.shaderDenormPreserveFloat16 == VK_FALSE,
                "HONEST_FLOAT_CTRLS", "sz=(%u,%u) rte=(%u,%u) denorm=(%u,%u)",
                p12.shaderSignedZeroInfNanPreserveFloat16, p12.shaderSignedZeroInfNanPreserveFloat32,
                p12.shaderRoundingModeRTEFloat16, p12.shaderRoundingModeRTEFloat32,
                p12.shaderDenormPreserveFloat16, p12.shaderDenormPreserveFloat32);
    AUDIT_CHECK(p11.maxPerSetDescriptors >= 1024u, "MAX_PER_SET", "got %u", p11.maxPerSetDescriptors);
    AUDIT_CHECK(p11.maxMemoryAllocationSize >= (4ull << 30) && p11.maxMemoryAllocationSize >= p13.maxBufferSize,
                "MAX_ALLOC_GE_BUF", "alloc=%llu buf=%llu",
                (unsigned long long)p11.maxMemoryAllocationSize, (unsigned long long)p13.maxBufferSize);
    AUDIT_CHECK(slp.sampleLocationSampleCounts ==
                    (p2.properties.limits.framebufferColorSampleCounts & ~(VkSampleCountFlags)VK_SAMPLE_COUNT_1_BIT) &&
                (slp.sampleLocationSampleCounts & ~0x6u) == 0u,
                "SAMPLE_LOC_COUNTS", "got 0x%x vs color_msaa=0x%x",
                slp.sampleLocationSampleCounts,
                p2.properties.limits.framebufferColorSampleCounts & ~(VkSampleCountFlags)VK_SAMPLE_COUNT_1_BIT);
    AUDIT_CHECK(p14.pCopySrcLayouts == src_layouts && p14.pCopyDstLayouts == dst_layouts &&
                p14.copySrcLayoutCount > 0u && p14.copyDstLayoutCount > 0u,
                "V14_COPY_LAYOUTS", "pCopy*Layouts clobbered or empty");
    AUDIT_CHECK(p2.properties.limits.maxSamplerLodBias >= 2.0f &&
                p2.properties.limits.maxClipDistances == 8u &&
                p2.properties.limits.maxCullDistances == 8u &&
                p2.properties.limits.maxCombinedClipAndCullDistances == 8u,
                "TRUTHFUL_LIMITS", "lodBias=%f clip=%u cull=%u combined=%u",
                p2.properties.limits.maxSamplerLodBias,
                p2.properties.limits.maxClipDistances,
                p2.properties.limits.maxCullDistances,
                p2.properties.limits.maxCombinedClipAndCullDistances);

    /* Mandatory format properties check across core Vulkan formats + all 23 extended storage formats. */
    static const VkFormat kMandatoryColor[] = {
        VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT,
        VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32_UINT, VK_FORMAT_R32_SFLOAT
    };
    for (size_t i = 0u; i < sizeof(kMandatoryColor) / sizeof(kMandatoryColor[0]); i++) {
        VkFormatProperties2 fp2 = { .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2 };
        fn_gfp2(pd, kMandatoryColor[i], &fp2);
        VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                    VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
                                    VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
                                    VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        AUDIT_CHECK((fp2.formatProperties.optimalTilingFeatures & need) == need,
                    "MANDATORY_FMT", "format %d missing mandatory flags: 0x%x",
                    (int)kMandatoryColor[i], fp2.formatProperties.optimalTilingFeatures);
    }
    static const VkFormat kExtStorageFmts[23] = {
        VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_B10G11R11_UFLOAT_PACK32, VK_FORMAT_R16_SFLOAT,
        VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_R16G16_UNORM,
        VK_FORMAT_R8G8_UNORM, VK_FORMAT_R16_UNORM, VK_FORMAT_R8_UNORM,
        VK_FORMAT_R16G16B16A16_SNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R8G8_SNORM,
        VK_FORMAT_R16_SNORM, VK_FORMAT_R8_SNORM, VK_FORMAT_R16G16_SINT, VK_FORMAT_R8G8_SINT,
        VK_FORMAT_R16_SINT, VK_FORMAT_R8_SINT, VK_FORMAT_A2B10G10R10_UINT_PACK32,
        VK_FORMAT_R16G16_UINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R16_UINT, VK_FORMAT_R8_UINT
    };
    for (size_t i = 0u; i < 23u; i++) {
        VkFormatProperties2 fp2 = { .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2 };
        fn_gfp2(pd, kExtStorageFmts[i], &fp2);
        AUDIT_CHECK((fp2.formatProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0u,
                    "EXT_STORAGE_FMT", "format %d missing STORAGE_IMAGE_BIT: 0x%x",
                    (int)kExtStorageFmts[i], fp2.formatProperties.optimalTilingFeatures);
    }
    PFN_vkGetPhysicalDeviceFeatures fn_gf = (PFN_vkGetPhysicalDeviceFeatures)gipa(inst, "vkGetPhysicalDeviceFeatures");
    VkPhysicalDeviceFeatures feats = {0};
    AUDIT_CHECK(fn_gf != NULL, "GF_PROC", "missing vkGetPhysicalDeviceFeatures");
    fn_gf(pd, &feats);
    AUDIT_CHECK(feats.shaderStorageImageExtendedFormats == VK_TRUE &&
                feats.shaderCullDistance == VK_TRUE,
                "EXT_STORAGE_CULL_FEAT", "expected shaderStorageImageExtendedFormats & shaderCullDistance == VK_TRUE");

    /* Negative vkCreateDevice validation across bad queue, bad ext, and disabled features. */
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0u,
        .queueCount = 1u, .pQueuePriorities = &prio
    };
    VkDevice bad_dev = VK_NULL_HANDLE;
    VkDeviceQueueCreateInfo bad_q = qci;
    bad_q.queueFamilyIndex = 99u;
    VkDeviceCreateInfo dci_bad_q = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1u, .pQueueCreateInfos = &bad_q
    };
    AUDIT_CHECK(fn_cd(pd, &dci_bad_q, NULL, &bad_dev) != VK_SUCCESS && bad_dev == VK_NULL_HANDLE,
                "REJECT_BAD_QFAM", "accepted queueFamilyIndex=99");

    VkPhysicalDeviceFeatures cf = {0};
    cf.sparseResidency16Samples = VK_TRUE;
    VkDeviceCreateInfo dci_cf = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1u,
        .pQueueCreateInfos = &qci, .pEnabledFeatures = &cf
    };
    AUDIT_CHECK(fn_cd(pd, &dci_cf, NULL, &bad_dev) == VK_ERROR_FEATURE_NOT_PRESENT,
                "REJECT_SPARSE_16S", "accepted sparseResidency16Samples=VK_TRUE");

    VkPhysicalDeviceVulkan11Features f11 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .protectedMemory = VK_TRUE
    };
    VkDeviceCreateInfo dci_p = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &f11,
        .queueCreateInfoCount = 1u, .pQueueCreateInfos = &qci
    };
    AUDIT_CHECK(fn_cd(pd, &dci_p, NULL, &bad_dev) == VK_ERROR_FEATURE_NOT_PRESENT,
                "REJECT_PROTECTED_MEM", "accepted protectedMemory=VK_TRUE");

    VkPhysicalDeviceVulkan12Features f12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .bufferDeviceAddressMultiDevice = VK_TRUE
    };
    dci_p.pNext = &f12;
    AUDIT_CHECK(fn_cd(pd, &dci_p, NULL, &bad_dev) == VK_ERROR_FEATURE_NOT_PRESENT,
                "REJECT_BDA_MULTI_DEV", "accepted bufferDeviceAddressMultiDevice=VK_TRUE");

    VkPhysicalDeviceVulkan14Features f14 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES,
        .smoothLines = VK_TRUE
    };
    dci_p.pNext = &f14;
    AUDIT_CHECK(fn_cd(pd, &dci_p, NULL, &bad_dev) == VK_ERROR_FEATURE_NOT_PRESENT,
                "REJECT_SMOOTH_LINES", "accepted smoothLines=VK_TRUE");

    printf("[PASS] A2 device caps (%u exts, truthful limits, formats) + negative feature validation\n", de_cnt);
    return 0;
}

static uint32_t find_host_mem_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits) {
    for (uint32_t i = 0u; i < mp->memoryTypeCount; i++) {
        VkMemoryPropertyFlags f = mp->memoryTypes[i].propertyFlags;
        if ((bits & (1u << i)) && (f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) return i;
    }
    return 0u;
}

static int audit_sync_and_objects(PFN_vkGetDeviceProcAddr gdpa, VkDevice dev,
                                  const VkPhysicalDeviceMemoryProperties *mp) {
    AUDIT_CHECK(gdpa(dev, "vkNonExistentCommandAudit") == NULL,
                "GDPA_NULL_UNKNOWN", "gdpa returned non-NULL for unknown command");

    PFN_vkCreateFence fn_cf = (PFN_vkCreateFence)gdpa(dev, "vkCreateFence");
    PFN_vkGetFenceStatus fn_gfs = (PFN_vkGetFenceStatus)gdpa(dev, "vkGetFenceStatus");
    PFN_vkResetFences fn_rf = (PFN_vkResetFences)gdpa(dev, "vkResetFences");
    PFN_vkDestroyFence fn_df = (PFN_vkDestroyFence)gdpa(dev, "vkDestroyFence");
    PFN_vkCreateSemaphore fn_cs = (PFN_vkCreateSemaphore)gdpa(dev, "vkCreateSemaphore");
    PFN_vkGetSemaphoreCounterValue fn_gsc = (PFN_vkGetSemaphoreCounterValue)gdpa(dev, "vkGetSemaphoreCounterValue");
    PFN_vkSignalSemaphore fn_ss = (PFN_vkSignalSemaphore)gdpa(dev, "vkSignalSemaphore");
    PFN_vkWaitSemaphores fn_ws = (PFN_vkWaitSemaphores)gdpa(dev, "vkWaitSemaphores");
    PFN_vkDestroySemaphore fn_ds = (PFN_vkDestroySemaphore)gdpa(dev, "vkDestroySemaphore");
    PFN_vkCreateEvent fn_ce = (PFN_vkCreateEvent)gdpa(dev, "vkCreateEvent");
    PFN_vkGetEventStatus fn_ges = (PFN_vkGetEventStatus)gdpa(dev, "vkGetEventStatus");
    PFN_vkSetEvent fn_se = (PFN_vkSetEvent)gdpa(dev, "vkSetEvent");
    PFN_vkResetEvent fn_re = (PFN_vkResetEvent)gdpa(dev, "vkResetEvent");
    PFN_vkDestroyEvent fn_de = (PFN_vkDestroyEvent)gdpa(dev, "vkDestroyEvent");
    PFN_vkGetDeviceBufferMemoryRequirements fn_gdbmr =
        (PFN_vkGetDeviceBufferMemoryRequirements)gdpa(dev, "vkGetDeviceBufferMemoryRequirements");
    PFN_vkGetDescriptorSetLayoutSupport fn_gdsls =
        (PFN_vkGetDescriptorSetLayoutSupport)gdpa(dev, "vkGetDescriptorSetLayoutSupport");
    PFN_vkCreateQueryPool fn_cqp = (PFN_vkCreateQueryPool)gdpa(dev, "vkCreateQueryPool");
    PFN_vkResetQueryPool fn_rqp = (PFN_vkResetQueryPool)gdpa(dev, "vkResetQueryPool");
    PFN_vkGetQueryPoolResults fn_gqpr = (PFN_vkGetQueryPoolResults)gdpa(dev, "vkGetQueryPoolResults");
    PFN_vkDestroyQueryPool fn_dqp = (PFN_vkDestroyQueryPool)gdpa(dev, "vkDestroyQueryPool");
    AUDIT_CHECK(fn_cf && fn_gfs && fn_rf && fn_df && fn_cs && fn_gsc && fn_ss && fn_ws && fn_ds &&
                fn_ce && fn_ges && fn_se && fn_re && fn_de && fn_gdbmr && fn_gdsls &&
                fn_cqp && fn_rqp && fn_gqpr && fn_dqp,
                "SYNC_PROCS", "missing sync/object device procs");

    /* Fence signaled vs unsignaled state machine. */
    VkFenceCreateInfo fci_u = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFenceCreateInfo fci_s = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT };
    VkFence fu = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cf(dev, &fci_u, NULL, &fu) == VK_SUCCESS && fn_gfs(dev, fu) == VK_NOT_READY,
                "FENCE_UNSIG", "unsignaled fence did not return VK_NOT_READY");
    AUDIT_CHECK(fn_cf(dev, &fci_s, NULL, &fs) == VK_SUCCESS && fn_gfs(dev, fs) == VK_SUCCESS,
                "FENCE_SIG", "signaled fence did not return VK_SUCCESS");
    AUDIT_CHECK(fn_rf(dev, 1u, &fs) == VK_SUCCESS && fn_gfs(dev, fs) == VK_NOT_READY,
                "FENCE_RESET", "reset fence did not return VK_NOT_READY");
    fn_df(dev, fu, NULL);
    fn_df(dev, fs, NULL);

    /* Timeline semaphore host signal + wait + counter value. */
    VkSemaphoreTypeCreateInfo stci = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
        .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE, .initialValue = 7ull
    };
    VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &stci };
    VkSemaphore tsem = VK_NULL_HANDLE;
    uint64_t val = 0ull;
    AUDIT_CHECK(fn_cs(dev, &sci, NULL, &tsem) == VK_SUCCESS &&
                fn_gsc(dev, tsem, &val) == VK_SUCCESS && val == 7ull,
                "TSEM_INIT", "expected initialValue=7, got %llu", (unsigned long long)val);
    VkSemaphoreSignalInfo ssi = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, .semaphore = tsem, .value = 42ull
    };
    AUDIT_CHECK(fn_ss(dev, &ssi) == VK_SUCCESS &&
                fn_gsc(dev, tsem, &val) == VK_SUCCESS && val == 42ull,
                "TSEM_SIGNAL", "expected value=42, got %llu", (unsigned long long)val);
    uint64_t wait_v = 42ull;
    VkSemaphoreWaitInfo swi = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1u,
        .pSemaphores = &tsem, .pValues = &wait_v
    };
    AUDIT_CHECK(fn_ws(dev, &swi, 1000000ull) == VK_SUCCESS, "TSEM_WAIT", "timeline wait failed");
    fn_ds(dev, tsem, NULL);

    /* Event reset -> set -> reset state machine. */
    VkEventCreateInfo eci = { .sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO };
    VkEvent ev = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_ce(dev, &eci, NULL, &ev) == VK_SUCCESS && fn_ges(dev, ev) == VK_EVENT_RESET,
                "EVENT_INIT", "new event not VK_EVENT_RESET");
    AUDIT_CHECK(fn_se(dev, ev) == VK_SUCCESS && fn_ges(dev, ev) == VK_EVENT_SET,
                "EVENT_SET", "set event not VK_EVENT_SET");
    AUDIT_CHECK(fn_re(dev, ev) == VK_SUCCESS && fn_ges(dev, ev) == VK_EVENT_RESET,
                "EVENT_RESET", "reset event not VK_EVENT_RESET");
    fn_de(dev, ev, NULL);

    /* Vulkan 1.3 device buffer memory requirements + descriptor layout support + query pool reset. */
    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 4096ull,
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
    };
    VkDeviceBufferMemoryRequirements dbmr = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_BUFFER_MEMORY_REQUIREMENTS, .pCreateInfo = &bci
    };
    VkMemoryRequirements2 mr2 = { .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
    fn_gdbmr(dev, &dbmr, &mr2);
    AUDIT_CHECK(mr2.memoryRequirements.size >= 4096ull && mr2.memoryRequirements.memoryTypeBits != 0u,
                "DEV_BUF_MEM_REQ", "invalid reqs size=%llu bits=0x%x",
                (unsigned long long)mr2.memoryRequirements.size, mr2.memoryRequirements.memoryTypeBits);
    (void)mp;

    VkDescriptorSetLayoutBinding bnd = {
        .binding = 0u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .descriptorCount = 1u, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT
    };
    VkDescriptorSetLayoutCreateInfo dslci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1u, .pBindings = &bnd
    };
    VkDescriptorSetLayoutSupport sup = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT };
    fn_gdsls(dev, &dslci, &sup);
    AUDIT_CHECK(sup.supported == VK_TRUE, "DSL_SUPPORT", "SSBO layout reported unsupported");

    VkQueryPoolCreateInfo qpci = {
        .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = VK_QUERY_TYPE_OCCLUSION, .queryCount = 2u
    };
    VkQueryPool qp = VK_NULL_HANDLE;
    uint64_t qres[2] = { 0xCAFEu, 0xBABEu };
    AUDIT_CHECK(fn_cqp(dev, &qpci, NULL, &qp) == VK_SUCCESS, "CREATE_QPOOL", "failed");
    fn_rqp(dev, qp, 0u, 2u);
    AUDIT_CHECK(fn_gqpr(dev, qp, 0u, 1u, sizeof(qres), qres, sizeof(qres), VK_QUERY_RESULT_64_BIT) == VK_NOT_READY,
                "QPOOL_NOT_READY", "freshly reset query did not return VK_NOT_READY");
    fn_dqp(dev, qp, NULL);

    printf("[PASS] A3 sync/event/mem-req/layout-support/query-pool behavioral contracts verified\n");
    return 0;
}

static int audit_gpu_compute_and_bda(PFN_vkGetDeviceProcAddr gdpa, VkDevice dev,
                                     const VkPhysicalDeviceMemoryProperties *mp) {
    PFN_vkGetDeviceQueue fn_gdq = (PFN_vkGetDeviceQueue)gdpa(dev, "vkGetDeviceQueue");
    PFN_vkCreateBuffer fn_cb = (PFN_vkCreateBuffer)gdpa(dev, "vkCreateBuffer");
    PFN_vkGetBufferMemoryRequirements fn_gbmr = (PFN_vkGetBufferMemoryRequirements)gdpa(dev, "vkGetBufferMemoryRequirements");
    PFN_vkAllocateMemory fn_am = (PFN_vkAllocateMemory)gdpa(dev, "vkAllocateMemory");
    PFN_vkBindBufferMemory fn_bbm = (PFN_vkBindBufferMemory)gdpa(dev, "vkBindBufferMemory");
    PFN_vkGetBufferDeviceAddress fn_gbda = (PFN_vkGetBufferDeviceAddress)gdpa(dev, "vkGetBufferDeviceAddress");
    PFN_vkMapMemory fn_mm = (PFN_vkMapMemory)gdpa(dev, "vkMapMemory");
    PFN_vkUnmapMemory fn_um = (PFN_vkUnmapMemory)gdpa(dev, "vkUnmapMemory");
    PFN_vkCreateShaderModule fn_csm = (PFN_vkCreateShaderModule)gdpa(dev, "vkCreateShaderModule");
    PFN_vkCreateDescriptorSetLayout fn_cdsl = (PFN_vkCreateDescriptorSetLayout)gdpa(dev, "vkCreateDescriptorSetLayout");
    PFN_vkCreatePipelineLayout fn_cpl = (PFN_vkCreatePipelineLayout)gdpa(dev, "vkCreatePipelineLayout");
    PFN_vkCreateComputePipelines fn_ccp = (PFN_vkCreateComputePipelines)gdpa(dev, "vkCreateComputePipelines");
    PFN_vkCreateDescriptorPool fn_cdp = (PFN_vkCreateDescriptorPool)gdpa(dev, "vkCreateDescriptorPool");
    PFN_vkAllocateDescriptorSets fn_ads = (PFN_vkAllocateDescriptorSets)gdpa(dev, "vkAllocateDescriptorSets");
    PFN_vkUpdateDescriptorSets fn_uds = (PFN_vkUpdateDescriptorSets)gdpa(dev, "vkUpdateDescriptorSets");
    PFN_vkCreateCommandPool fn_ccpool = (PFN_vkCreateCommandPool)gdpa(dev, "vkCreateCommandPool");
    PFN_vkAllocateCommandBuffers fn_acb = (PFN_vkAllocateCommandBuffers)gdpa(dev, "vkAllocateCommandBuffers");
    PFN_vkBeginCommandBuffer fn_bcb = (PFN_vkBeginCommandBuffer)gdpa(dev, "vkBeginCommandBuffer");
    PFN_vkCmdBindPipeline fn_cbp = (PFN_vkCmdBindPipeline)gdpa(dev, "vkCmdBindPipeline");
    PFN_vkCmdBindDescriptorSets fn_cbds = (PFN_vkCmdBindDescriptorSets)gdpa(dev, "vkCmdBindDescriptorSets");
    PFN_vkCmdDispatch fn_disp = (PFN_vkCmdDispatch)gdpa(dev, "vkCmdDispatch");
    PFN_vkEndCommandBuffer fn_ecb = (PFN_vkEndCommandBuffer)gdpa(dev, "vkEndCommandBuffer");
    PFN_vkQueueSubmit fn_qs = (PFN_vkQueueSubmit)gdpa(dev, "vkQueueSubmit");
    PFN_vkCreateFence fn_cf = (PFN_vkCreateFence)gdpa(dev, "vkCreateFence");
    PFN_vkWaitForFences fn_wff = (PFN_vkWaitForFences)gdpa(dev, "vkWaitForFences");
    PFN_vkGetFenceStatus fn_gfs = (PFN_vkGetFenceStatus)gdpa(dev, "vkGetFenceStatus");
    PFN_vkDestroyFence fn_df = (PFN_vkDestroyFence)gdpa(dev, "vkDestroyFence");
    PFN_vkDestroyCommandPool fn_dcp = (PFN_vkDestroyCommandPool)gdpa(dev, "vkDestroyCommandPool");
    PFN_vkDestroyDescriptorPool fn_ddp = (PFN_vkDestroyDescriptorPool)gdpa(dev, "vkDestroyDescriptorPool");
    PFN_vkDestroyPipeline fn_dp = (PFN_vkDestroyPipeline)gdpa(dev, "vkDestroyPipeline");
    PFN_vkDestroyPipelineLayout fn_dpl = (PFN_vkDestroyPipelineLayout)gdpa(dev, "vkDestroyPipelineLayout");
    PFN_vkDestroyDescriptorSetLayout fn_ddsl = (PFN_vkDestroyDescriptorSetLayout)gdpa(dev, "vkDestroyDescriptorSetLayout");
    PFN_vkDestroyShaderModule fn_dsm = (PFN_vkDestroyShaderModule)gdpa(dev, "vkDestroyShaderModule");
    PFN_vkDestroyBuffer fn_db = (PFN_vkDestroyBuffer)gdpa(dev, "vkDestroyBuffer");
    PFN_vkFreeMemory fn_fm = (PFN_vkFreeMemory)gdpa(dev, "vkFreeMemory");

    VkQueue q = VK_NULL_HANDLE;
    fn_gdq(dev, 0u, 0u, &q);
    AUDIT_CHECK(q != VK_NULL_HANDLE, "QUEUE", "vkGetDeviceQueue returned NULL");

    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 256ull,
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
    };
    VkBuffer buf = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cb(dev, &bci, NULL, &buf) == VK_SUCCESS, "CREATE_BUF", "failed");
    VkMemoryRequirements mr = {0};
    fn_gbmr(dev, buf, &mr);
    VkMemoryAllocateFlagsInfo mafi = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
        .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT
    };
    VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &mafi,
        .allocationSize = mr.size, .memoryTypeIndex = find_host_mem_type(mp, mr.memoryTypeBits)
    };
    VkDeviceMemory mem = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_am(dev, &mai, NULL, &mem) == VK_SUCCESS && fn_bbm(dev, buf, mem, 0ull) == VK_SUCCESS,
                "ALLOC_BIND", "failed");
    VkBufferDeviceAddressInfo bdai = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = buf };
    VkDeviceAddress bda = fn_gbda(dev, &bdai);
    AUDIT_CHECK(bda != 0ull, "BDA_NONZERO", "vkGetBufferDeviceAddress returned 0");

    uint32_t *mapped = NULL;
    AUDIT_CHECK(fn_mm(dev, mem, 0ull, 256ull, 0u, (void **)&mapped) == VK_SUCCESS && mapped != NULL,
                "MAP_MEM", "failed");
    mapped[0] = 0x11111111u;

    VkShaderModuleCreateInfo smci = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = sizeof(kAuditWriteCsSpv), .pCode = kAuditWriteCsSpv
    };
    VkShaderModule sm = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_csm(dev, &smci, NULL, &sm) == VK_SUCCESS, "CREATE_SM", "failed");

    VkDescriptorSetLayoutBinding bnd = {
        .binding = 0u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .descriptorCount = 1u, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT
    };
    VkDescriptorSetLayoutCreateInfo dslci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1u, .pBindings = &bnd
    };
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cdsl(dev, &dslci, NULL, &dsl) == VK_SUCCESS, "CREATE_DSL", "failed");
    VkPipelineLayoutCreateInfo plci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1u, .pSetLayouts = &dsl
    };
    AUDIT_CHECK(fn_cpl(dev, &plci, NULL, &pl) == VK_SUCCESS, "CREATE_PL", "failed");
    VkComputePipelineCreateInfo cpci = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm, .pName = "main"
        },
        .layout = pl
    };
    AUDIT_CHECK(fn_ccp(dev, VK_NULL_HANDLE, 1u, &cpci, NULL, &pipe) == VK_SUCCESS, "CREATE_CPIPE", "failed");

    VkDescriptorPoolSize dps = { .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1u };
    VkDescriptorPoolCreateInfo dpci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1u, .poolSizeCount = 1u, .pPoolSizes = &dps
    };
    VkDescriptorPool dp = VK_NULL_HANDLE;
    VkDescriptorSet ds = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cdp(dev, &dpci, NULL, &dp) == VK_SUCCESS, "CREATE_DP", "failed");
    VkDescriptorSetAllocateInfo dsai = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = dp, .descriptorSetCount = 1u, .pSetLayouts = &dsl
    };
    AUDIT_CHECK(fn_ads(dev, &dsai, &ds) == VK_SUCCESS, "ALLOC_DS", "failed");
    VkDescriptorBufferInfo dbi = { .buffer = buf, .offset = 0ull, .range = 256ull };
    VkWriteDescriptorSet wds = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0u,
        .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &dbi
    };
    fn_uds(dev, 1u, &wds, 0u, NULL);

    VkCommandPoolCreateInfo cmdpci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    VkCommandPool cp = VK_NULL_HANDLE;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_ccpool(dev, &cmdpci, NULL, &cp) == VK_SUCCESS, "CREATE_CP", "failed");
    VkCommandBufferAllocateInfo cbai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1u
    };
    AUDIT_CHECK(fn_acb(dev, &cbai, &cb) == VK_SUCCESS, "ALLOC_CB", "failed");
    VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    AUDIT_CHECK(fn_bcb(cb, &cbbi) == VK_SUCCESS, "BEGIN_CB", "failed");
    fn_cbp(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    fn_cbds(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0u, 1u, &ds, 0u, NULL);
    fn_disp(cb, 1u, 1u, 1u);
    AUDIT_CHECK(fn_ecb(cb) == VK_SUCCESS, "END_CB", "failed");

    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cf(dev, &fci, NULL, &fence) == VK_SUCCESS, "CREATE_FENCE", "failed");
    VkSubmitInfo si = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1u, .pCommandBuffers = &cb
    };
    AUDIT_CHECK(fn_qs(q, 1u, &si, fence) == VK_SUCCESS &&
                fn_wff(dev, 1u, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS &&
                fn_gfs(dev, fence) == VK_SUCCESS,
                "SUBMIT_WAIT", "GPU compute submit/fence wait failed");
    AUDIT_CHECK(mapped[0] == 0xb1ac5f17u,
                "GPU_READBACK", "expected 0xB1AC5F17, got 0x%08x", mapped[0]);
    fn_um(dev, mem);

    fn_df(dev, fence, NULL);
    fn_dcp(dev, cp, NULL);
    fn_ddp(dev, dp, NULL);
    fn_dp(dev, pipe, NULL);
    fn_dpl(dev, pl, NULL);
    fn_ddsl(dev, dsl, NULL);
    fn_dsm(dev, sm, NULL);
    fn_db(dev, buf, NULL);
    fn_fm(dev, mem, NULL);
    printf("[PASS] A4 real Metal 4 GPU compute + BDA (0x%llx) + SSBO readback (0x%08x)\n",
           (unsigned long long)bda, 0xb1ac5f17u);
    return 0;
}

typedef struct dbg_cb_probe {
    uint32_t                               hits;
    VkDebugUtilsMessageSeverityFlagBitsEXT last_sev;
    VkDebugUtilsMessageTypeFlagsEXT        last_types;
    char                                   last_id[64];
    char                                   last_msg[128];
} dbg_cb_probe_t;

static VKAPI_ATTR VkBool32 VKAPI_CALL audit_dbg_cb(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT types,
    const VkDebugUtilsMessengerCallbackDataEXT *data,
    void *user_data) {
    dbg_cb_probe_t *p = (dbg_cb_probe_t *)user_data;
    if (!p || !data) return VK_FALSE;
    p->hits++;
    p->last_sev   = severity;
    p->last_types = types;
    snprintf(p->last_id, sizeof(p->last_id), "%s", data->pMessageIdName ? data->pMessageIdName : "");
    snprintf(p->last_msg, sizeof(p->last_msg), "%s", data->pMessage ? data->pMessage : "");
    return VK_FALSE;
}

typedef struct dbg_rep_probe {
    uint32_t              hits;
    VkDebugReportFlagsEXT last_flags;
    char                  last_pfx[64];
    char                  last_msg[128];
} dbg_rep_probe_t;

static VKAPI_ATTR VkBool32 VKAPI_CALL audit_dbg_rep_cb(
    VkDebugReportFlagsEXT flags, VkDebugReportObjectTypeEXT objType, uint64_t obj,
    size_t loc, int32_t code, const char *pfx, const char *msg, void *user_data) {
    (void)objType; (void)obj; (void)loc; (void)code;
    dbg_rep_probe_t *p = (dbg_rep_probe_t *)user_data;
    if (!p) return VK_FALSE;
    p->hits++;
    p->last_flags = flags;
    snprintf(p->last_pfx, sizeof(p->last_pfx), "%s", pfx ? pfx : "");
    snprintf(p->last_msg, sizeof(p->last_msg), "%s", msg ? msg : "");
    return VK_FALSE;
}

static int audit_ext_storage_image_gpu(PFN_vkGetDeviceProcAddr gdpa, VkDevice dev,
                                       const VkPhysicalDeviceMemoryProperties *mp) {
    PFN_vkGetDeviceQueue fn_gdq = (PFN_vkGetDeviceQueue)gdpa(dev, "vkGetDeviceQueue");
    PFN_vkCreateImage fn_ci = (PFN_vkCreateImage)gdpa(dev, "vkCreateImage");
    PFN_vkGetImageMemoryRequirements fn_gimr = (PFN_vkGetImageMemoryRequirements)gdpa(dev, "vkGetImageMemoryRequirements");
    PFN_vkAllocateMemory fn_am = (PFN_vkAllocateMemory)gdpa(dev, "vkAllocateMemory");
    PFN_vkBindImageMemory fn_bim = (PFN_vkBindImageMemory)gdpa(dev, "vkBindImageMemory");
    PFN_vkCreateImageView fn_civ = (PFN_vkCreateImageView)gdpa(dev, "vkCreateImageView");
    PFN_vkCreateBuffer fn_cb = (PFN_vkCreateBuffer)gdpa(dev, "vkCreateBuffer");
    PFN_vkGetBufferMemoryRequirements fn_gbmr = (PFN_vkGetBufferMemoryRequirements)gdpa(dev, "vkGetBufferMemoryRequirements");
    PFN_vkBindBufferMemory fn_bbm = (PFN_vkBindBufferMemory)gdpa(dev, "vkBindBufferMemory");
    PFN_vkMapMemory fn_mm = (PFN_vkMapMemory)gdpa(dev, "vkMapMemory");
    PFN_vkUnmapMemory fn_um = (PFN_vkUnmapMemory)gdpa(dev, "vkUnmapMemory");
    PFN_vkCreateShaderModule fn_csm = (PFN_vkCreateShaderModule)gdpa(dev, "vkCreateShaderModule");
    PFN_vkCreateDescriptorSetLayout fn_cdsl = (PFN_vkCreateDescriptorSetLayout)gdpa(dev, "vkCreateDescriptorSetLayout");
    PFN_vkCreatePipelineLayout fn_cpl = (PFN_vkCreatePipelineLayout)gdpa(dev, "vkCreatePipelineLayout");
    PFN_vkCreateComputePipelines fn_ccp = (PFN_vkCreateComputePipelines)gdpa(dev, "vkCreateComputePipelines");
    PFN_vkCreateDescriptorPool fn_cdp = (PFN_vkCreateDescriptorPool)gdpa(dev, "vkCreateDescriptorPool");
    PFN_vkAllocateDescriptorSets fn_ads = (PFN_vkAllocateDescriptorSets)gdpa(dev, "vkAllocateDescriptorSets");
    PFN_vkUpdateDescriptorSets fn_uds = (PFN_vkUpdateDescriptorSets)gdpa(dev, "vkUpdateDescriptorSets");
    PFN_vkCreateCommandPool fn_ccpool = (PFN_vkCreateCommandPool)gdpa(dev, "vkCreateCommandPool");
    PFN_vkAllocateCommandBuffers fn_acb = (PFN_vkAllocateCommandBuffers)gdpa(dev, "vkAllocateCommandBuffers");
    PFN_vkBeginCommandBuffer fn_bcb = (PFN_vkBeginCommandBuffer)gdpa(dev, "vkBeginCommandBuffer");
    PFN_vkCmdBindPipeline fn_cbp = (PFN_vkCmdBindPipeline)gdpa(dev, "vkCmdBindPipeline");
    PFN_vkCmdBindDescriptorSets fn_cbds = (PFN_vkCmdBindDescriptorSets)gdpa(dev, "vkCmdBindDescriptorSets");
    PFN_vkCmdDispatch fn_disp = (PFN_vkCmdDispatch)gdpa(dev, "vkCmdDispatch");
    PFN_vkEndCommandBuffer fn_ecb = (PFN_vkEndCommandBuffer)gdpa(dev, "vkEndCommandBuffer");
    PFN_vkQueueSubmit fn_qs = (PFN_vkQueueSubmit)gdpa(dev, "vkQueueSubmit");
    PFN_vkCreateFence fn_cf = (PFN_vkCreateFence)gdpa(dev, "vkCreateFence");
    PFN_vkWaitForFences fn_wff = (PFN_vkWaitForFences)gdpa(dev, "vkWaitForFences");
    PFN_vkDestroyFence fn_df = (PFN_vkDestroyFence)gdpa(dev, "vkDestroyFence");
    PFN_vkDestroyCommandPool fn_dcp = (PFN_vkDestroyCommandPool)gdpa(dev, "vkDestroyCommandPool");
    PFN_vkDestroyDescriptorPool fn_ddp = (PFN_vkDestroyDescriptorPool)gdpa(dev, "vkDestroyDescriptorPool");
    PFN_vkDestroyPipeline fn_dp = (PFN_vkDestroyPipeline)gdpa(dev, "vkDestroyPipeline");
    PFN_vkDestroyPipelineLayout fn_dpl = (PFN_vkDestroyPipelineLayout)gdpa(dev, "vkDestroyPipelineLayout");
    PFN_vkDestroyDescriptorSetLayout fn_ddsl = (PFN_vkDestroyDescriptorSetLayout)gdpa(dev, "vkDestroyDescriptorSetLayout");
    PFN_vkDestroyShaderModule fn_dsm = (PFN_vkDestroyShaderModule)gdpa(dev, "vkDestroyShaderModule");
    PFN_vkDestroyImageView fn_div = (PFN_vkDestroyImageView)gdpa(dev, "vkDestroyImageView");
    PFN_vkDestroyImage fn_di = (PFN_vkDestroyImage)gdpa(dev, "vkDestroyImage");
    PFN_vkDestroyBuffer fn_db = (PFN_vkDestroyBuffer)gdpa(dev, "vkDestroyBuffer");
    PFN_vkFreeMemory fn_fm = (PFN_vkFreeMemory)gdpa(dev, "vkFreeMemory");

    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R16G16_SFLOAT, .extent = { 4u, 4u, 1u }, .mipLevels = 1u,
        .arrayLayers = 1u, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_STORAGE_BIT, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED
    };
    VkImage img = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_ci(dev, &ici, NULL, &img) == VK_SUCCESS, "EXT_IMG_CREATE", "rg16f create failed");
    VkMemoryRequirements imr = {0};
    fn_gimr(dev, img, &imr);
    VkMemoryAllocateInfo imai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = imr.size, .memoryTypeIndex = find_host_mem_type(mp, imr.memoryTypeBits)
    };
    VkDeviceMemory imem = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_am(dev, &imai, NULL, &imem) == VK_SUCCESS && fn_bim(dev, img, imem, 0ull) == VK_SUCCESS,
                "EXT_IMG_BIND", "rg16f bind failed");
    VkImageViewCreateInfo ivci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R16G16_SFLOAT,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u }
    };
    VkImageView iv = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_civ(dev, &ivci, NULL, &iv) == VK_SUCCESS, "EXT_IMG_VIEW", "rg16f view failed");

    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 64ull, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
    };
    VkBuffer buf = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cb(dev, &bci, NULL, &buf) == VK_SUCCESS, "EXT_BUF", "ssbo failed");
    VkMemoryRequirements bmr = {0};
    fn_gbmr(dev, buf, &bmr);
    VkMemoryAllocateInfo bmai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = bmr.size, .memoryTypeIndex = find_host_mem_type(mp, bmr.memoryTypeBits)
    };
    VkDeviceMemory bmem = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_am(dev, &bmai, NULL, &bmem) == VK_SUCCESS && fn_bbm(dev, buf, bmem, 0ull) == VK_SUCCESS,
                "EXT_BUF_BIND", "ssbo bind failed");
    uint32_t *mapped = NULL;
    AUDIT_CHECK(fn_mm(dev, bmem, 0ull, 64ull, 0u, (void **)&mapped) == VK_SUCCESS && mapped != NULL,
                "EXT_BUF_MAP", "map failed");
    mapped[0] = 0u; mapped[1] = 0u;

    VkShaderModuleCreateInfo smci = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = sizeof(kAuditExtStorageImgCsSpv), .pCode = kAuditExtStorageImgCsSpv
    };
    VkShaderModule sm = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_csm(dev, &smci, NULL, &sm) == VK_SUCCESS, "EXT_SM", "rg16f shader failed");
    VkDescriptorSetLayoutBinding bnds[2] = {
        { .binding = 0u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 1u, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1u, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT }
    };
    VkDescriptorSetLayoutCreateInfo dslci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2u, .pBindings = bnds
    };
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cdsl(dev, &dslci, NULL, &dsl) == VK_SUCCESS, "EXT_DSL", "dsl failed");
    VkPipelineLayoutCreateInfo plci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1u, .pSetLayouts = &dsl
    };
    AUDIT_CHECK(fn_cpl(dev, &plci, NULL, &pl) == VK_SUCCESS, "EXT_PL", "pl failed");
    VkComputePipelineCreateInfo cpci = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm, .pName = "main" },
        .layout = pl
    };
    AUDIT_CHECK(fn_ccp(dev, VK_NULL_HANDLE, 1u, &cpci, NULL, &pipe) == VK_SUCCESS, "EXT_PIPE", "pipe failed");

    VkDescriptorPoolSize psizes[2] = {
        { .type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 1u },
        { .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1u }
    };
    VkDescriptorPoolCreateInfo dpci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1u, .poolSizeCount = 2u, .pPoolSizes = psizes
    };
    VkDescriptorPool dp = VK_NULL_HANDLE;
    VkDescriptorSet ds = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cdp(dev, &dpci, NULL, &dp) == VK_SUCCESS, "EXT_DP", "dp failed");
    VkDescriptorSetAllocateInfo dsai = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp,
        .descriptorSetCount = 1u, .pSetLayouts = &dsl
    };
    AUDIT_CHECK(fn_ads(dev, &dsai, &ds) == VK_SUCCESS, "EXT_DS", "ds failed");
    VkDescriptorImageInfo dii = { .imageView = iv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorBufferInfo dbi = { .buffer = buf, .offset = 0ull, .range = 64ull };
    VkWriteDescriptorSet wds[2] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &dii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 1u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &dbi }
    };
    fn_uds(dev, 2u, wds, 0u, NULL);

    VkCommandPoolCreateInfo cmdpci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    VkCommandPool cp = VK_NULL_HANDLE;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_ccpool(dev, &cmdpci, NULL, &cp) == VK_SUCCESS, "EXT_CP", "cp failed");
    VkCommandBufferAllocateInfo cbai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1u
    };
    AUDIT_CHECK(fn_acb(dev, &cbai, &cb) == VK_SUCCESS, "EXT_CB", "cb failed");
    VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    AUDIT_CHECK(fn_bcb(cb, &cbbi) == VK_SUCCESS, "EXT_BCB", "bcb failed");
    fn_cbp(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    fn_cbds(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0u, 1u, &ds, 0u, NULL);
    fn_disp(cb, 1u, 1u, 1u);
    AUDIT_CHECK(fn_ecb(cb) == VK_SUCCESS, "EXT_ECB", "ecb failed");

    VkQueue q = VK_NULL_HANDLE;
    fn_gdq(dev, 0u, 0u, &q);
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cf(dev, &fci, NULL, &fence) == VK_SUCCESS, "EXT_FENCE", "fence failed");
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1u, .pCommandBuffers = &cb };
    AUDIT_CHECK(fn_qs(q, 1u, &si, fence) == VK_SUCCESS &&
                fn_wff(dev, 1u, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS,
                "EXT_SUBMIT", "rg16f GPU submit failed");
    AUDIT_CHECK(mapped[0] == 0x3fc00000u && mapped[1] == 0xc0100000u,
                "EXT_RG16F_READBACK", "expected (0x3fc00000,0xc0100000), got (0x%08x,0x%08x)",
                mapped[0], mapped[1]);
    fn_um(dev, bmem);

    fn_df(dev, fence, NULL);
    fn_dcp(dev, cp, NULL);
    fn_ddp(dev, dp, NULL);
    fn_dp(dev, pipe, NULL);
    fn_dpl(dev, pl, NULL);
    fn_ddsl(dev, dsl, NULL);
    fn_dsm(dev, sm, NULL);
    fn_div(dev, iv, NULL);
    fn_di(dev, img, NULL);
    fn_db(dev, buf, NULL);
    fn_fm(dev, imem, NULL);
    fn_fm(dev, bmem, NULL);
    printf("[PASS] A6 real Metal 4 GPU StorageImageExtendedFormats (Rg16f write+read=(1.5,-2.25) + 23/23 formats)\n");
    return 0;
}

static int audit_nonuniform_storage_image_array_gpu(PFN_vkGetDeviceProcAddr gdpa, VkDevice dev,
                                                    const VkPhysicalDeviceMemoryProperties *mp) {
    PFN_vkGetDeviceQueue fn_gdq = (PFN_vkGetDeviceQueue)gdpa(dev, "vkGetDeviceQueue");
    PFN_vkCreateImage fn_ci = (PFN_vkCreateImage)gdpa(dev, "vkCreateImage");
    PFN_vkGetImageMemoryRequirements fn_gimr = (PFN_vkGetImageMemoryRequirements)gdpa(dev, "vkGetImageMemoryRequirements");
    PFN_vkAllocateMemory fn_am = (PFN_vkAllocateMemory)gdpa(dev, "vkAllocateMemory");
    PFN_vkBindImageMemory fn_bim = (PFN_vkBindImageMemory)gdpa(dev, "vkBindImageMemory");
    PFN_vkCreateImageView fn_civ = (PFN_vkCreateImageView)gdpa(dev, "vkCreateImageView");
    PFN_vkCreateBuffer fn_cb = (PFN_vkCreateBuffer)gdpa(dev, "vkCreateBuffer");
    PFN_vkGetBufferMemoryRequirements fn_gbmr = (PFN_vkGetBufferMemoryRequirements)gdpa(dev, "vkGetBufferMemoryRequirements");
    PFN_vkBindBufferMemory fn_bbm = (PFN_vkBindBufferMemory)gdpa(dev, "vkBindBufferMemory");
    PFN_vkMapMemory fn_mm = (PFN_vkMapMemory)gdpa(dev, "vkMapMemory");
    PFN_vkUnmapMemory fn_um = (PFN_vkUnmapMemory)gdpa(dev, "vkUnmapMemory");
    PFN_vkCreateShaderModule fn_csm = (PFN_vkCreateShaderModule)gdpa(dev, "vkCreateShaderModule");
    PFN_vkCreateDescriptorSetLayout fn_cdsl = (PFN_vkCreateDescriptorSetLayout)gdpa(dev, "vkCreateDescriptorSetLayout");
    PFN_vkCreatePipelineLayout fn_cpl = (PFN_vkCreatePipelineLayout)gdpa(dev, "vkCreatePipelineLayout");
    PFN_vkCreateComputePipelines fn_ccp = (PFN_vkCreateComputePipelines)gdpa(dev, "vkCreateComputePipelines");
    PFN_vkCreateDescriptorPool fn_cdp = (PFN_vkCreateDescriptorPool)gdpa(dev, "vkCreateDescriptorPool");
    PFN_vkAllocateDescriptorSets fn_ads = (PFN_vkAllocateDescriptorSets)gdpa(dev, "vkAllocateDescriptorSets");
    PFN_vkUpdateDescriptorSets fn_uds = (PFN_vkUpdateDescriptorSets)gdpa(dev, "vkUpdateDescriptorSets");
    PFN_vkCreateCommandPool fn_ccpool = (PFN_vkCreateCommandPool)gdpa(dev, "vkCreateCommandPool");
    PFN_vkAllocateCommandBuffers fn_acb = (PFN_vkAllocateCommandBuffers)gdpa(dev, "vkAllocateCommandBuffers");
    PFN_vkBeginCommandBuffer fn_bcb = (PFN_vkBeginCommandBuffer)gdpa(dev, "vkBeginCommandBuffer");
    PFN_vkCmdBindPipeline fn_cbp = (PFN_vkCmdBindPipeline)gdpa(dev, "vkCmdBindPipeline");
    PFN_vkCmdBindDescriptorSets fn_cbds = (PFN_vkCmdBindDescriptorSets)gdpa(dev, "vkCmdBindDescriptorSets");
    PFN_vkCmdDispatch fn_disp = (PFN_vkCmdDispatch)gdpa(dev, "vkCmdDispatch");
    PFN_vkEndCommandBuffer fn_ecb = (PFN_vkEndCommandBuffer)gdpa(dev, "vkEndCommandBuffer");
    PFN_vkQueueSubmit fn_qs = (PFN_vkQueueSubmit)gdpa(dev, "vkQueueSubmit");
    PFN_vkCreateFence fn_cf = (PFN_vkCreateFence)gdpa(dev, "vkCreateFence");
    PFN_vkWaitForFences fn_wff = (PFN_vkWaitForFences)gdpa(dev, "vkWaitForFences");
    PFN_vkDestroyFence fn_df = (PFN_vkDestroyFence)gdpa(dev, "vkDestroyFence");
    PFN_vkDestroyCommandPool fn_dcp = (PFN_vkDestroyCommandPool)gdpa(dev, "vkDestroyCommandPool");
    PFN_vkDestroyDescriptorPool fn_ddp = (PFN_vkDestroyDescriptorPool)gdpa(dev, "vkDestroyDescriptorPool");
    PFN_vkDestroyPipeline fn_dp = (PFN_vkDestroyPipeline)gdpa(dev, "vkDestroyPipeline");
    PFN_vkDestroyPipelineLayout fn_dpl = (PFN_vkDestroyPipelineLayout)gdpa(dev, "vkDestroyPipelineLayout");
    PFN_vkDestroyDescriptorSetLayout fn_ddsl = (PFN_vkDestroyDescriptorSetLayout)gdpa(dev, "vkDestroyDescriptorSetLayout");
    PFN_vkDestroyShaderModule fn_dsm = (PFN_vkDestroyShaderModule)gdpa(dev, "vkDestroyShaderModule");
    PFN_vkDestroyImageView fn_div = (PFN_vkDestroyImageView)gdpa(dev, "vkDestroyImageView");
    PFN_vkDestroyImage fn_di = (PFN_vkDestroyImage)gdpa(dev, "vkDestroyImage");
    PFN_vkDestroyBuffer fn_db = (PFN_vkDestroyBuffer)gdpa(dev, "vkDestroyBuffer");
    PFN_vkFreeMemory fn_fm = (PFN_vkFreeMemory)gdpa(dev, "vkFreeMemory");

    VkImage imgs[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
    VkDeviceMemory imems[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
    VkImageView ivs[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
    for (uint32_t k = 0u; k < 2u; k++) {
        VkImageCreateInfo ici = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
            .format = VK_FORMAT_R32G32B32A32_SFLOAT, .extent = { 4u, 1u, 1u }, .mipLevels = 1u,
            .arrayLayers = 1u, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_STORAGE_BIT, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED
        };
        AUDIT_CHECK(fn_ci(dev, &ici, NULL, &imgs[k]) == VK_SUCCESS, "NU_IMG", "img %u failed", k);
        VkMemoryRequirements mr = {0};
        fn_gimr(dev, imgs[k], &mr);
        VkMemoryAllocateInfo mai = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = mr.size, .memoryTypeIndex = find_host_mem_type(mp, mr.memoryTypeBits)
        };
        AUDIT_CHECK(fn_am(dev, &mai, NULL, &imems[k]) == VK_SUCCESS && fn_bim(dev, imgs[k], imems[k], 0ull) == VK_SUCCESS,
                    "NU_IMG_BIND", "img bind %u failed", k);
        VkImageViewCreateInfo ivci = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = imgs[k],
            .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R32G32B32A32_SFLOAT,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u }
        };
        AUDIT_CHECK(fn_civ(dev, &ivci, NULL, &ivs[k]) == VK_SUCCESS, "NU_IV", "iv %u failed", k);
    }

    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 64ull, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
    };
    VkBuffer buf = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cb(dev, &bci, NULL, &buf) == VK_SUCCESS, "NU_BUF", "ssbo failed");
    VkMemoryRequirements bmr = {0};
    fn_gbmr(dev, buf, &bmr);
    VkMemoryAllocateInfo bmai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = bmr.size, .memoryTypeIndex = find_host_mem_type(mp, bmr.memoryTypeBits)
    };
    VkDeviceMemory bmem = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_am(dev, &bmai, NULL, &bmem) == VK_SUCCESS && fn_bbm(dev, buf, bmem, 0ull) == VK_SUCCESS,
                "NU_BUF_BIND", "ssbo bind failed");
    uint32_t *mapped = NULL;
    AUDIT_CHECK(fn_mm(dev, bmem, 0ull, 64ull, 0u, (void **)&mapped) == VK_SUCCESS && mapped != NULL,
                "NU_MAP", "map failed");
    bs_mem_zero(NULL, mapped, 16u);

    VkShaderModuleCreateInfo smci = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = sizeof(kAuditNonUnifStorageImgCsSpv), .pCode = kAuditNonUnifStorageImgCsSpv
    };
    VkShaderModule sm = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_csm(dev, &smci, NULL, &sm) == VK_SUCCESS, "NU_SM", "shader failed");
    VkDescriptorBindingFlags bflags[2] = { VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT, 0u };
    VkDescriptorSetLayoutBindingFlagsCreateInfo bfci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
        .bindingCount = 2u, .pBindingFlags = bflags
    };
    VkDescriptorSetLayoutBinding bnds[2] = {
        { .binding = 0u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 8u, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1u, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT }
    };
    VkDescriptorSetLayoutCreateInfo dslci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .pNext = &bfci,
        .bindingCount = 2u, .pBindings = bnds
    };
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cdsl(dev, &dslci, NULL, &dsl) == VK_SUCCESS, "NU_DSL", "dsl failed");
    VkPipelineLayoutCreateInfo plci = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1u, .pSetLayouts = &dsl
    };
    AUDIT_CHECK(fn_cpl(dev, &plci, NULL, &pl) == VK_SUCCESS, "NU_PL", "pl failed");
    VkComputePipelineCreateInfo cpci = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm, .pName = "main" },
        .layout = pl
    };
    AUDIT_CHECK(fn_ccp(dev, VK_NULL_HANDLE, 1u, &cpci, NULL, &pipe) == VK_SUCCESS, "NU_PIPE", "pipe failed");

    VkDescriptorPoolSize psizes[2] = {
        { .type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 8u },
        { .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1u }
    };
    VkDescriptorPoolCreateInfo dpci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1u, .poolSizeCount = 2u, .pPoolSizes = psizes
    };
    VkDescriptorPool dp = VK_NULL_HANDLE;
    VkDescriptorSet ds = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cdp(dev, &dpci, NULL, &dp) == VK_SUCCESS, "NU_DP", "dp failed");
    VkDescriptorSetAllocateInfo dsai = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp,
        .descriptorSetCount = 1u, .pSetLayouts = &dsl
    };
    AUDIT_CHECK(fn_ads(dev, &dsai, &ds) == VK_SUCCESS, "NU_DS", "ds failed");
    VkDescriptorImageInfo diis[2] = {
        { .imageView = ivs[0], .imageLayout = VK_IMAGE_LAYOUT_GENERAL },
        { .imageView = ivs[1], .imageLayout = VK_IMAGE_LAYOUT_GENERAL }
    };
    VkDescriptorBufferInfo dbi = { .buffer = buf, .offset = 0ull, .range = 64ull };
    VkWriteDescriptorSet wds[2] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0u,
          .descriptorCount = 2u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = diis },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 1u,
          .descriptorCount = 1u, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &dbi }
    };
    fn_uds(dev, 2u, wds, 0u, NULL);

    VkCommandPoolCreateInfo cmdpci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    VkCommandPool cp = VK_NULL_HANDLE;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_ccpool(dev, &cmdpci, NULL, &cp) == VK_SUCCESS, "NU_CP", "cp failed");
    VkCommandBufferAllocateInfo cbai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1u
    };
    AUDIT_CHECK(fn_acb(dev, &cbai, &cb) == VK_SUCCESS, "NU_CB", "cb failed");
    VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    AUDIT_CHECK(fn_bcb(cb, &cbbi) == VK_SUCCESS, "NU_BCB", "bcb failed");
    fn_cbp(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    fn_cbds(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0u, 1u, &ds, 0u, NULL);
    fn_disp(cb, 1u, 1u, 1u);
    AUDIT_CHECK(fn_ecb(cb) == VK_SUCCESS, "NU_ECB", "ecb failed");

    VkQueue q = VK_NULL_HANDLE;
    fn_gdq(dev, 0u, 0u, &q);
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cf(dev, &fci, NULL, &fence) == VK_SUCCESS, "NU_FENCE", "fence failed");
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1u, .pCommandBuffers = &cb };
    AUDIT_CHECK(fn_qs(q, 1u, &si, fence) == VK_SUCCESS &&
                fn_wff(dev, 1u, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS,
                "NU_SUBMIT", "nonuniform storage image array submit failed");
    AUDIT_CHECK(mapped[0] == 10u && mapped[1] == 111u && mapped[2] == 12u && mapped[3] == 113u,
                "NU_READBACK", "expected (10,111,12,113), got (%u,%u,%u,%u)",
                mapped[0], mapped[1], mapped[2], mapped[3]);
    fn_um(dev, bmem);

    fn_df(dev, fence, NULL);
    fn_dcp(dev, cp, NULL);
    fn_ddp(dev, dp, NULL);
    fn_dp(dev, pipe, NULL);
    fn_dpl(dev, pl, NULL);
    fn_ddsl(dev, dsl, NULL);
    fn_dsm(dev, sm, NULL);
    for (uint32_t k = 0u; k < 2u; k++) {
        fn_div(dev, ivs[k], NULL);
        fn_di(dev, imgs[k], NULL);
        fn_fm(dev, imems[k], NULL);
    }
    fn_db(dev, buf, NULL);
    fn_fm(dev, bmem, NULL);
    printf("[PASS] A7 real Metal 4 GPU StorageImageArrayNonUniformIndexing (4 divergent lanes = 10,111,12,113)\n");
    return 0;
}

static int audit_debug_utils(pfn_icd_gipa_t gipa, VkInstance inst,
                             PFN_vkGetDeviceProcAddr gdpa, VkDevice dev) {
    PFN_vkCreateDebugUtilsMessengerEXT fn_cm =
        (PFN_vkCreateDebugUtilsMessengerEXT)gipa(inst, "vkCreateDebugUtilsMessengerEXT");
    PFN_vkDestroyDebugUtilsMessengerEXT fn_dm =
        (PFN_vkDestroyDebugUtilsMessengerEXT)gipa(inst, "vkDestroyDebugUtilsMessengerEXT");
    PFN_vkSubmitDebugUtilsMessageEXT fn_sm =
        (PFN_vkSubmitDebugUtilsMessageEXT)gipa(inst, "vkSubmitDebugUtilsMessageEXT");
    PFN_vkSetDebugUtilsObjectNameEXT fn_sn =
        (PFN_vkSetDebugUtilsObjectNameEXT)gdpa(dev, "vkSetDebugUtilsObjectNameEXT");
    PFN_vkSetDebugUtilsObjectTagEXT fn_st =
        (PFN_vkSetDebugUtilsObjectTagEXT)gdpa(dev, "vkSetDebugUtilsObjectTagEXT");
    PFN_vkQueueBeginDebugUtilsLabelEXT fn_qb =
        (PFN_vkQueueBeginDebugUtilsLabelEXT)gdpa(dev, "vkQueueBeginDebugUtilsLabelEXT");
    PFN_vkQueueEndDebugUtilsLabelEXT fn_qe =
        (PFN_vkQueueEndDebugUtilsLabelEXT)gdpa(dev, "vkQueueEndDebugUtilsLabelEXT");
    PFN_vkQueueInsertDebugUtilsLabelEXT fn_qi =
        (PFN_vkQueueInsertDebugUtilsLabelEXT)gdpa(dev, "vkQueueInsertDebugUtilsLabelEXT");
    PFN_vkCmdBeginDebugUtilsLabelEXT fn_cb =
        (PFN_vkCmdBeginDebugUtilsLabelEXT)gdpa(dev, "vkCmdBeginDebugUtilsLabelEXT");
    PFN_vkCmdEndDebugUtilsLabelEXT fn_ce =
        (PFN_vkCmdEndDebugUtilsLabelEXT)gdpa(dev, "vkCmdEndDebugUtilsLabelEXT");
    PFN_vkCmdInsertDebugUtilsLabelEXT fn_ci =
        (PFN_vkCmdInsertDebugUtilsLabelEXT)gdpa(dev, "vkCmdInsertDebugUtilsLabelEXT");
    AUDIT_CHECK(fn_cm && fn_dm && fn_sm && fn_sn && fn_st &&
                fn_qb && fn_qe && fn_qi && fn_cb && fn_ce && fn_ci,
                "DBG_UTILS_PROCS", "missing one or more VK_EXT_debug_utils entry points");

    dbg_cb_probe_t probe;
    bs_mem_zero(NULL, &probe, sizeof(probe));
    VkDebugUtilsMessengerCreateInfoEXT mci = {
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT,
        .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT,
        .pfnUserCallback = audit_dbg_cb,
        .pUserData = &probe
    };
    VkDebugUtilsMessengerEXT msg = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cm(inst, &mci, NULL, &msg) == VK_SUCCESS && msg != VK_NULL_HANDLE,
                "DBG_CREATE_MSG", "vkCreateDebugUtilsMessengerEXT failed");

    VkDebugUtilsMessengerCallbackDataEXT cbd = {
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT,
        .pMessageIdName = "BS_AUDIT_MSG",
        .messageIdNumber = 77,
        .pMessage = "hello_debug_utils"
    };
    fn_sm(inst, VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT,
          VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, &cbd);
    AUDIT_CHECK(probe.hits == 0u, "DBG_FILTER_SEV", "verbose msg fired info-only messenger");

    fn_sm(inst, VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT,
          VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, &cbd);
    AUDIT_CHECK(probe.hits == 1u &&
                probe.last_sev == VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT &&
                strcmp(probe.last_id, "BS_AUDIT_MSG") == 0 &&
                strcmp(probe.last_msg, "hello_debug_utils") == 0,
                "DBG_SUBMIT_HIT", "hits=%u id=%s msg=%s", probe.hits, probe.last_id, probe.last_msg);

    fn_dm(inst, msg, NULL);
    fn_sm(inst, VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT,
          VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, &cbd);
    AUDIT_CHECK(probe.hits == 1u, "DBG_AFTER_DESTROY", "destroyed messenger still fired");

    PFN_vkCreateBuffer fn_cbuf = (PFN_vkCreateBuffer)gdpa(dev, "vkCreateBuffer");
    PFN_vkDestroyBuffer fn_dbuf = (PFN_vkDestroyBuffer)gdpa(dev, "vkDestroyBuffer");
    PFN_vkGetDeviceQueue fn_gdq = (PFN_vkGetDeviceQueue)gdpa(dev, "vkGetDeviceQueue");
    PFN_vkCreateCommandPool fn_ccp = (PFN_vkCreateCommandPool)gdpa(dev, "vkCreateCommandPool");
    PFN_vkDestroyCommandPool fn_dcp = (PFN_vkDestroyCommandPool)gdpa(dev, "vkDestroyCommandPool");
    PFN_vkAllocateCommandBuffers fn_acb = (PFN_vkAllocateCommandBuffers)gdpa(dev, "vkAllocateCommandBuffers");
    PFN_vkBeginCommandBuffer fn_bcb = (PFN_vkBeginCommandBuffer)gdpa(dev, "vkBeginCommandBuffer");
    PFN_vkEndCommandBuffer fn_ecb = (PFN_vkEndCommandBuffer)gdpa(dev, "vkEndCommandBuffer");

    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 64ull,
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
    };
    VkBuffer buf = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cbuf(dev, &bci, NULL, &buf) == VK_SUCCESS, "DBG_BUF", "buffer create failed");

    VkDebugUtilsObjectNameInfoEXT oni = {
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
        .objectType = VK_OBJECT_TYPE_BUFFER,
        .objectHandle = (uint64_t)(uintptr_t)buf,
        .pObjectName = "audit_ssbo"
    };
    AUDIT_CHECK(fn_sn(dev, &oni) == VK_SUCCESS, "DBG_OBJ_NAME", "set object name failed");
    VkDebugUtilsObjectNameInfoEXT bad_oni = oni;
    bad_oni.objectType = VK_OBJECT_TYPE_UNKNOWN;
    AUDIT_CHECK(fn_sn(dev, &bad_oni) != VK_SUCCESS, "DBG_OBJ_NAME_BAD", "accepted VK_OBJECT_TYPE_UNKNOWN");

    const uint32_t tag_bytes = 0x51A2B3C4u;
    VkDebugUtilsObjectTagInfoEXT oti = {
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_TAG_INFO_EXT,
        .objectType = VK_OBJECT_TYPE_BUFFER,
        .objectHandle = (uint64_t)(uintptr_t)buf,
        .tagName = 0xBEEFull,
        .tagSize = sizeof(tag_bytes),
        .pTag = &tag_bytes
    };
    AUDIT_CHECK(fn_st(dev, &oti) == VK_SUCCESS, "DBG_OBJ_TAG", "set object tag failed");
    VkDebugUtilsObjectTagInfoEXT bad_oti = oti;
    bad_oti.pTag = NULL;
    AUDIT_CHECK(fn_st(dev, &bad_oti) != VK_SUCCESS, "DBG_OBJ_TAG_BAD", "accepted NULL pTag with nonzero size");

    VkQueue q = VK_NULL_HANDLE;
    fn_gdq(dev, 0u, 0u, &q);
    VkDebugUtilsLabelEXT lbl = {
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT,
        .pLabelName = "audit_pass",
        .color = { 0.25f, 0.5f, 0.75f, 1.0f }
    };
    fn_qb(q, &lbl);
    fn_qi(q, &lbl);
    fn_qe(q);

    VkCommandPoolCreateInfo cpci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    VkCommandPool cp = VK_NULL_HANDLE;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_ccp(dev, &cpci, NULL, &cp) == VK_SUCCESS, "DBG_CP", "cp create failed");
    VkCommandBufferAllocateInfo cbai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1u
    };
    AUDIT_CHECK(fn_acb(dev, &cbai, &cb) == VK_SUCCESS, "DBG_CB", "cb alloc failed");
    VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    AUDIT_CHECK(fn_bcb(cb, &cbbi) == VK_SUCCESS, "DBG_BCB", "cb begin failed");
    fn_cb(cb, &lbl);
    fn_ci(cb, &lbl);
    fn_ce(cb);
    AUDIT_CHECK(fn_ecb(cb) == VK_SUCCESS, "DBG_ECB", "cb end failed");

    fn_dcp(dev, cp, NULL);
    fn_dbuf(dev, buf, NULL);

    PFN_vkCreateDebugReportCallbackEXT fn_cdr =
        (PFN_vkCreateDebugReportCallbackEXT)gipa(inst, "vkCreateDebugReportCallbackEXT");
    PFN_vkDestroyDebugReportCallbackEXT fn_ddr =
        (PFN_vkDestroyDebugReportCallbackEXT)gipa(inst, "vkDestroyDebugReportCallbackEXT");
    PFN_vkDebugReportMessageEXT fn_drm =
        (PFN_vkDebugReportMessageEXT)gipa(inst, "vkDebugReportMessageEXT");
    AUDIT_CHECK(fn_cdr && fn_ddr && fn_drm, "DBG_REP_PROCS", "missing VK_EXT_debug_report procs");
    dbg_rep_probe_t rprobe;
    bs_mem_zero(NULL, &rprobe, sizeof(rprobe));
    VkDebugReportCallbackCreateInfoEXT drci = {
        .sType = VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT,
        .flags = VK_DEBUG_REPORT_INFORMATION_BIT_EXT,
        .pfnCallback = audit_dbg_rep_cb,
        .pUserData = &rprobe
    };
    VkDebugReportCallbackEXT rcb = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cdr(inst, &drci, NULL, &rcb) == VK_SUCCESS && rcb != VK_NULL_HANDLE,
                "DBG_REP_CREATE", "vkCreateDebugReportCallbackEXT failed");
    fn_drm(inst, VK_DEBUG_REPORT_DEBUG_BIT_EXT, VK_DEBUG_REPORT_OBJECT_TYPE_INSTANCE_EXT,
           0ull, 0u, 1, "BS_AUDIT", "filtered");
    AUDIT_CHECK(rprobe.hits == 0u, "DBG_REP_FILTER", "non-matching flag fired callback");
    fn_drm(inst, VK_DEBUG_REPORT_INFORMATION_BIT_EXT, VK_DEBUG_REPORT_OBJECT_TYPE_INSTANCE_EXT,
           0ull, 0u, 2, "BS_AUDIT", "hello_debug_report");
    AUDIT_CHECK(rprobe.hits == 1u &&
                rprobe.last_flags == VK_DEBUG_REPORT_INFORMATION_BIT_EXT &&
                strcmp(rprobe.last_pfx, "BS_AUDIT") == 0 &&
                strcmp(rprobe.last_msg, "hello_debug_report") == 0,
                "DBG_REP_HIT", "hits=%u pfx=%s msg=%s", rprobe.hits, rprobe.last_pfx, rprobe.last_msg);
    fn_ddr(inst, rcb, NULL);
    fn_drm(inst, VK_DEBUG_REPORT_INFORMATION_BIT_EXT, VK_DEBUG_REPORT_OBJECT_TYPE_INSTANCE_EXT,
           0ull, 0u, 3, "BS_AUDIT", "after_destroy");
    AUDIT_CHECK(rprobe.hits == 1u, "DBG_REP_AFTER_DESTROY", "destroyed report callback still fired");

    printf("[PASS] A5 VK_EXT_debug_utils (11 cmds) + VK_EXT_debug_report (3 cmds) behavioral contracts verified\n");
    return 0;
}

static const uint32_t kAuditCullVsSpv[322] = {
    0x07230203u, 0x00010600u, 0x0008000bu, 0x0000003bu, 0x00000000u, 0x00020011u, 0x00000001u, 0x00020011u,
    0x00000020u, 0x00020011u, 0x00000021u, 0x0006000bu, 0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu,
    0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x0007000fu, 0x00000000u, 0x00000004u, 0x6e69616du,
    0x00000000u, 0x00000023u, 0x00000027u, 0x00030047u, 0x00000021u, 0x00000002u, 0x00050048u, 0x00000021u,
    0x00000000u, 0x0000000bu, 0x00000000u, 0x00050048u, 0x00000021u, 0x00000001u, 0x0000000bu, 0x00000003u,
    0x00050048u, 0x00000021u, 0x00000002u, 0x0000000bu, 0x00000004u, 0x00040047u, 0x00000027u, 0x0000000bu,
    0x0000002au, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u,
    0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u, 0x00000002u, 0x00040015u, 0x00000008u, 0x00000020u,
    0x00000000u, 0x0004002bu, 0x00000008u, 0x00000009u, 0x00000006u, 0x0004001cu, 0x0000000au, 0x00000007u,
    0x00000009u, 0x00040020u, 0x0000000bu, 0x00000007u, 0x0000000au, 0x0004002bu, 0x00000006u, 0x0000000du,
    0xbf800000u, 0x0005002cu, 0x00000007u, 0x0000000eu, 0x0000000du, 0x0000000du, 0x0004002bu, 0x00000006u,
    0x0000000fu, 0x00000000u, 0x0005002cu, 0x00000007u, 0x00000010u, 0x0000000fu, 0x0000000du, 0x0004002bu,
    0x00000006u, 0x00000011u, 0x3f800000u, 0x0005002cu, 0x00000007u, 0x00000012u, 0x0000000du, 0x00000011u,
    0x0005002cu, 0x00000007u, 0x00000013u, 0x00000011u, 0x0000000du, 0x0005002cu, 0x00000007u, 0x00000014u,
    0x0000000fu, 0x00000011u, 0x0009002cu, 0x0000000au, 0x00000015u, 0x0000000eu, 0x00000010u, 0x00000012u,
    0x00000010u, 0x00000013u, 0x00000014u, 0x0004001cu, 0x00000016u, 0x00000006u, 0x00000009u, 0x00040020u,
    0x00000017u, 0x00000007u, 0x00000016u, 0x0004002bu, 0x00000006u, 0x00000019u, 0xbf000000u, 0x0004002bu,
    0x00000006u, 0x0000001au, 0xc0000000u, 0x0009002cu, 0x00000016u, 0x0000001bu, 0x0000000du, 0x00000019u,
    0x0000001au, 0x0000000du, 0x00000011u, 0x00000011u, 0x00040017u, 0x0000001cu, 0x00000006u, 0x00000004u,
    0x0004002bu, 0x00000008u, 0x0000001du, 0x00000001u, 0x0004001cu, 0x0000001eu, 0x00000006u, 0x0000001du,
    0x0004002bu, 0x00000008u, 0x0000001fu, 0x00000002u, 0x0004001cu, 0x00000020u, 0x00000006u, 0x0000001fu,
    0x0005001eu, 0x00000021u, 0x0000001cu, 0x0000001eu, 0x00000020u, 0x00040020u, 0x00000022u, 0x00000003u,
    0x00000021u, 0x0004003bu, 0x00000022u, 0x00000023u, 0x00000003u, 0x00040015u, 0x00000024u, 0x00000020u,
    0x00000001u, 0x0004002bu, 0x00000024u, 0x00000025u, 0x00000000u, 0x00040020u, 0x00000026u, 0x00000001u,
    0x00000024u, 0x0004003bu, 0x00000026u, 0x00000027u, 0x00000001u, 0x00040020u, 0x00000029u, 0x00000007u,
    0x00000007u, 0x00040020u, 0x0000002fu, 0x00000003u, 0x0000001cu, 0x0004002bu, 0x00000024u, 0x00000031u,
    0x00000001u, 0x00040020u, 0x00000032u, 0x00000003u, 0x00000006u, 0x0004002bu, 0x00000024u, 0x00000034u,
    0x00000002u, 0x00040020u, 0x00000036u, 0x00000007u, 0x00000006u, 0x00050036u, 0x00000002u, 0x00000004u,
    0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x0004003bu, 0x0000000bu, 0x0000000cu, 0x00000007u,
    0x0004003bu, 0x00000017u, 0x00000018u, 0x00000007u, 0x0003003eu, 0x0000000cu, 0x00000015u, 0x0003003eu,
    0x00000018u, 0x0000001bu, 0x0004003du, 0x00000024u, 0x00000028u, 0x00000027u, 0x00050041u, 0x00000029u,
    0x0000002au, 0x0000000cu, 0x00000028u, 0x0004003du, 0x00000007u, 0x0000002bu, 0x0000002au, 0x00050051u,
    0x00000006u, 0x0000002cu, 0x0000002bu, 0x00000000u, 0x00050051u, 0x00000006u, 0x0000002du, 0x0000002bu,
    0x00000001u, 0x00070050u, 0x0000001cu, 0x0000002eu, 0x0000002cu, 0x0000002du, 0x0000000fu, 0x00000011u,
    0x00050041u, 0x0000002fu, 0x00000030u, 0x00000023u, 0x00000025u, 0x0003003eu, 0x00000030u, 0x0000002eu,
    0x00060041u, 0x00000032u, 0x00000033u, 0x00000023u, 0x00000031u, 0x00000025u, 0x0003003eu, 0x00000033u,
    0x00000011u, 0x0004003du, 0x00000024u, 0x00000035u, 0x00000027u, 0x00050041u, 0x00000036u, 0x00000037u,
    0x00000018u, 0x00000035u, 0x0004003du, 0x00000006u, 0x00000038u, 0x00000037u, 0x00060041u, 0x00000032u,
    0x00000039u, 0x00000023u, 0x00000034u, 0x00000025u, 0x0003003eu, 0x00000039u, 0x00000038u, 0x00060041u,
    0x00000032u, 0x0000003au, 0x00000023u, 0x00000034u, 0x00000031u, 0x0003003eu, 0x0000003au, 0x00000011u,
    0x000100fdu, 0x00010038u
};

static const uint32_t kAuditCullFsSpv[165] = {
    0x07230203u, 0x00010600u, 0x0008000bu, 0x00000020u, 0x00000000u, 0x00020011u, 0x00000001u, 0x00020011u,
    0x00000021u, 0x0006000bu, 0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu,
    0x00000000u, 0x00000001u, 0x0007000fu, 0x00000004u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x0000000du,
    0x0000001au, 0x00030010u, 0x00000004u, 0x00000007u, 0x00040047u, 0x0000000du, 0x0000000bu, 0x00000004u,
    0x00040047u, 0x0000001au, 0x0000001eu, 0x00000000u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u,
    0x00000002u, 0x00030016u, 0x00000006u, 0x00000020u, 0x00040020u, 0x00000007u, 0x00000007u, 0x00000006u,
    0x00040015u, 0x00000009u, 0x00000020u, 0x00000000u, 0x0004002bu, 0x00000009u, 0x0000000au, 0x00000002u,
    0x0004001cu, 0x0000000bu, 0x00000006u, 0x0000000au, 0x00040020u, 0x0000000cu, 0x00000001u, 0x0000000bu,
    0x0004003bu, 0x0000000cu, 0x0000000du, 0x00000001u, 0x00040015u, 0x0000000eu, 0x00000020u, 0x00000001u,
    0x0004002bu, 0x0000000eu, 0x0000000fu, 0x00000000u, 0x00040020u, 0x00000010u, 0x00000001u, 0x00000006u,
    0x0004002bu, 0x00000006u, 0x00000013u, 0x00000000u, 0x00020014u, 0x00000014u, 0x0004002bu, 0x00000006u,
    0x00000016u, 0x3f800000u, 0x00040017u, 0x00000018u, 0x00000006u, 0x00000004u, 0x00040020u, 0x00000019u,
    0x00000003u, 0x00000018u, 0x0004003bu, 0x00000019u, 0x0000001au, 0x00000003u, 0x0004002bu, 0x0000000eu,
    0x0000001cu, 0x00000001u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u,
    0x00000005u, 0x0004003bu, 0x00000007u, 0x00000008u, 0x00000007u, 0x00050041u, 0x00000010u, 0x00000011u,
    0x0000000du, 0x0000000fu, 0x0004003du, 0x00000006u, 0x00000012u, 0x00000011u, 0x000500b8u, 0x00000014u,
    0x00000015u, 0x00000012u, 0x00000013u, 0x000600a9u, 0x00000006u, 0x00000017u, 0x00000015u, 0x00000016u,
    0x00000013u, 0x0003003eu, 0x00000008u, 0x00000017u, 0x0004003du, 0x00000006u, 0x0000001bu, 0x00000008u,
    0x00050041u, 0x00000010u, 0x0000001du, 0x0000000du, 0x0000001cu, 0x0004003du, 0x00000006u, 0x0000001eu,
    0x0000001du, 0x00070050u, 0x00000018u, 0x0000001fu, 0x00000016u, 0x0000001bu, 0x0000001eu, 0x00000016u,
    0x0003003eu, 0x0000001au, 0x0000001fu, 0x000100fdu, 0x00010038u
};

static int audit_cull_distance_gpu(PFN_vkGetDeviceProcAddr gdpa, VkDevice dev,
                                   const VkPhysicalDeviceMemoryProperties *mp) {
    PFN_vkGetDeviceQueue fn_gdq = (PFN_vkGetDeviceQueue)gdpa(dev, "vkGetDeviceQueue");
    PFN_vkCreateImage fn_ci = (PFN_vkCreateImage)gdpa(dev, "vkCreateImage");
    PFN_vkGetImageMemoryRequirements fn_gimr = (PFN_vkGetImageMemoryRequirements)gdpa(dev, "vkGetImageMemoryRequirements");
    PFN_vkAllocateMemory fn_am = (PFN_vkAllocateMemory)gdpa(dev, "vkAllocateMemory");
    PFN_vkBindImageMemory fn_bim = (PFN_vkBindImageMemory)gdpa(dev, "vkBindImageMemory");
    PFN_vkCreateImageView fn_civ = (PFN_vkCreateImageView)gdpa(dev, "vkCreateImageView");
    PFN_vkCreateRenderPass fn_crp = (PFN_vkCreateRenderPass)gdpa(dev, "vkCreateRenderPass");
    PFN_vkCreateFramebuffer fn_cfb = (PFN_vkCreateFramebuffer)gdpa(dev, "vkCreateFramebuffer");
    PFN_vkCreateShaderModule fn_csm = (PFN_vkCreateShaderModule)gdpa(dev, "vkCreateShaderModule");
    PFN_vkCreatePipelineLayout fn_cpl = (PFN_vkCreatePipelineLayout)gdpa(dev, "vkCreatePipelineLayout");
    PFN_vkCreateGraphicsPipelines fn_cgp = (PFN_vkCreateGraphicsPipelines)gdpa(dev, "vkCreateGraphicsPipelines");
    PFN_vkCreateBuffer fn_cb = (PFN_vkCreateBuffer)gdpa(dev, "vkCreateBuffer");
    PFN_vkGetBufferMemoryRequirements fn_gbmr = (PFN_vkGetBufferMemoryRequirements)gdpa(dev, "vkGetBufferMemoryRequirements");
    PFN_vkBindBufferMemory fn_bbm = (PFN_vkBindBufferMemory)gdpa(dev, "vkBindBufferMemory");
    PFN_vkMapMemory fn_mm = (PFN_vkMapMemory)gdpa(dev, "vkMapMemory");
    PFN_vkUnmapMemory fn_um = (PFN_vkUnmapMemory)gdpa(dev, "vkUnmapMemory");
    PFN_vkCreateCommandPool fn_ccpool = (PFN_vkCreateCommandPool)gdpa(dev, "vkCreateCommandPool");
    PFN_vkAllocateCommandBuffers fn_acb = (PFN_vkAllocateCommandBuffers)gdpa(dev, "vkAllocateCommandBuffers");
    PFN_vkBeginCommandBuffer fn_bcb = (PFN_vkBeginCommandBuffer)gdpa(dev, "vkBeginCommandBuffer");
    PFN_vkCmdBeginRenderPass fn_brp = (PFN_vkCmdBeginRenderPass)gdpa(dev, "vkCmdBeginRenderPass");
    PFN_vkCmdBindPipeline fn_cbp = (PFN_vkCmdBindPipeline)gdpa(dev, "vkCmdBindPipeline");
    PFN_vkCmdDraw fn_draw = (PFN_vkCmdDraw)gdpa(dev, "vkCmdDraw");
    PFN_vkCmdEndRenderPass fn_erp = (PFN_vkCmdEndRenderPass)gdpa(dev, "vkCmdEndRenderPass");
    PFN_vkCmdCopyImageToBuffer fn_citb = (PFN_vkCmdCopyImageToBuffer)gdpa(dev, "vkCmdCopyImageToBuffer");
    PFN_vkEndCommandBuffer fn_ecb = (PFN_vkEndCommandBuffer)gdpa(dev, "vkEndCommandBuffer");
    PFN_vkQueueSubmit fn_qs = (PFN_vkQueueSubmit)gdpa(dev, "vkQueueSubmit");
    PFN_vkCreateFence fn_cf = (PFN_vkCreateFence)gdpa(dev, "vkCreateFence");
    PFN_vkWaitForFences fn_wff = (PFN_vkWaitForFences)gdpa(dev, "vkWaitForFences");
    PFN_vkDestroyFence fn_df = (PFN_vkDestroyFence)gdpa(dev, "vkDestroyFence");
    PFN_vkDestroyCommandPool fn_dcp = (PFN_vkDestroyCommandPool)gdpa(dev, "vkDestroyCommandPool");
    PFN_vkDestroyPipeline fn_dp = (PFN_vkDestroyPipeline)gdpa(dev, "vkDestroyPipeline");
    PFN_vkDestroyPipelineLayout fn_dpl = (PFN_vkDestroyPipelineLayout)gdpa(dev, "vkDestroyPipelineLayout");
    PFN_vkDestroyShaderModule fn_dsm = (PFN_vkDestroyShaderModule)gdpa(dev, "vkDestroyShaderModule");
    PFN_vkDestroyFramebuffer fn_dfb = (PFN_vkDestroyFramebuffer)gdpa(dev, "vkDestroyFramebuffer");
    PFN_vkDestroyRenderPass fn_drp = (PFN_vkDestroyRenderPass)gdpa(dev, "vkDestroyRenderPass");
    PFN_vkDestroyImageView fn_div = (PFN_vkDestroyImageView)gdpa(dev, "vkDestroyImageView");
    PFN_vkDestroyImage fn_di = (PFN_vkDestroyImage)gdpa(dev, "vkDestroyImage");
    PFN_vkDestroyBuffer fn_db = (PFN_vkDestroyBuffer)gdpa(dev, "vkDestroyBuffer");
    PFN_vkFreeMemory fn_fm = (PFN_vkFreeMemory)gdpa(dev, "vkFreeMemory");

    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = { 16u, 16u, 1u }, .mipLevels = 1u,
        .arrayLayers = 1u, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED
    };
    VkImage img = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_ci(dev, &ici, NULL, &img) == VK_SUCCESS, "CULL_IMG", "create image failed");
    VkMemoryRequirements imr = {0};
    fn_gimr(dev, img, &imr);
    VkMemoryAllocateInfo imai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = imr.size, .memoryTypeIndex = find_host_mem_type(mp, imr.memoryTypeBits)
    };
    VkDeviceMemory imem = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_am(dev, &imai, NULL, &imem) == VK_SUCCESS && fn_bim(dev, img, imem, 0ull) == VK_SUCCESS,
                "CULL_IMG_MEM", "bind image failed");
    VkImageViewCreateInfo ivci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u }
    };
    VkImageView iv = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_civ(dev, &ivci, NULL, &iv) == VK_SUCCESS, "CULL_IV", "create view failed");

    VkAttachmentDescription att = {
        .format = VK_FORMAT_R8G8B8A8_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
    };
    VkAttachmentReference cref = { .attachment = 0u, .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription subp = {
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1u, .pColorAttachments = &cref
    };
    VkRenderPassCreateInfo rpci = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1u, .pAttachments = &att,
        .subpassCount = 1u, .pSubpasses = &subp
    };
    VkRenderPass rp = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_crp(dev, &rpci, NULL, &rp) == VK_SUCCESS, "CULL_RP", "create rp failed");
    VkFramebufferCreateInfo fbci = {
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = rp,
        .attachmentCount = 1u, .pAttachments = &iv, .width = 16u, .height = 16u, .layers = 1u
    };
    VkFramebuffer fb = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cfb(dev, &fbci, NULL, &fb) == VK_SUCCESS, "CULL_FB", "create fb failed");

    VkShaderModuleCreateInfo vsmci = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = sizeof(kAuditCullVsSpv), .pCode = kAuditCullVsSpv
    };
    VkShaderModuleCreateInfo fsmci = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = sizeof(kAuditCullFsSpv), .pCode = kAuditCullFsSpv
    };
    VkShaderModule vsm = VK_NULL_HANDLE, fsm = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_csm(dev, &vsmci, NULL, &vsm) == VK_SUCCESS &&
                fn_csm(dev, &fsmci, NULL, &fsm) == VK_SUCCESS, "CULL_SM", "create shader modules failed");
    VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    VkPipelineLayout pl = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cpl(dev, &plci, NULL, &pl) == VK_SUCCESS, "CULL_PL", "create pl failed");

    VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vsm, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fsm, .pName = "main" }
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
        .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1.0f
    };
    VkPipelineMultisampleStateCreateInfo ms = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT
    };
    VkPipelineColorBlendAttachmentState cba = { .colorWriteMask = 0xFu };
    VkPipelineColorBlendStateCreateInfo cb_st = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1u, .pAttachments = &cba
    };
    VkGraphicsPipelineCreateInfo gpci = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 2u, .pStages = stages, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vps, .pRasterizationState = &rs, .pMultisampleState = &ms,
        .pColorBlendState = &cb_st, .layout = pl, .renderPass = rp, .subpass = 0u
    };
    VkPipeline pipe = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cgp(dev, VK_NULL_HANDLE, 1u, &gpci, NULL, &pipe) == VK_SUCCESS, "CULL_PIPE", "create gfx pipe failed");

    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 16ull * 16ull * 4ull,
        .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT
    };
    VkBuffer rbuf = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cb(dev, &bci, NULL, &rbuf) == VK_SUCCESS, "CULL_BUF", "create readback buf failed");
    VkMemoryRequirements bmr = {0};
    fn_gbmr(dev, rbuf, &bmr);
    VkMemoryAllocateInfo bmai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = bmr.size, .memoryTypeIndex = find_host_mem_type(mp, bmr.memoryTypeBits)
    };
    VkDeviceMemory bmem = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_am(dev, &bmai, NULL, &bmem) == VK_SUCCESS && fn_bbm(dev, rbuf, bmem, 0ull) == VK_SUCCESS,
                "CULL_BUF_MEM", "bind readback buf failed");
    uint8_t *px = NULL;
    AUDIT_CHECK(fn_mm(dev, bmem, 0ull, 16ull * 16ull * 4ull, 0u, (void **)&px) == VK_SUCCESS && px != NULL,
                "CULL_MAP", "map readback buf failed");
    bs_mem_fill(NULL, px, 0xAAu, 16u * 16u * 4u);

    VkCommandPoolCreateInfo cpci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    VkCommandPool cp = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_ccpool(dev, &cpci, NULL, &cp) == VK_SUCCESS, "CULL_CP", "create cp failed");
    VkCommandBufferAllocateInfo cbai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1u
    };
    VkCommandBuffer cb = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_acb(dev, &cbai, &cb) == VK_SUCCESS, "CULL_CB", "alloc cb failed");
    VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    AUDIT_CHECK(fn_bcb(cb, &cbbi) == VK_SUCCESS, "CULL_BCB", "begin cb failed");
    VkClearValue clr = { .color = { .float32 = { 0.0f, 0.0f, 0.0f, 0.0f } } };
    VkRenderPassBeginInfo rpbi = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp, .framebuffer = fb,
        .renderArea = { { 0, 0 }, { 16u, 16u } }, .clearValueCount = 1u, .pClearValues = &clr
    };
    fn_brp(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    fn_cbp(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    fn_draw(cb, 6u, 1u, 0u, 0u);
    fn_erp(cb);
    VkBufferImageCopy reg = {
        .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u },
        .imageExtent = { 16u, 16u, 1u }
    };
    fn_citb(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rbuf, 1u, &reg);
    AUDIT_CHECK(fn_ecb(cb) == VK_SUCCESS, "CULL_ECB", "end cb failed");

    VkQueue q = VK_NULL_HANDLE;
    fn_gdq(dev, 0u, 0u, &q);
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cf(dev, &fci, NULL, &fence) == VK_SUCCESS, "CULL_FENCE", "create fence failed");
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1u, .pCommandBuffers = &cb };
    AUDIT_CHECK(fn_qs(q, 1u, &si, fence) == VK_SUCCESS &&
                fn_wff(dev, 1u, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS,
                "CULL_SUBMIT", "cull distance GPU submit failed");

    const uint8_t *p_culled = &px[(2u * 16u + 1u) * 4u];
    const uint8_t *p_neg    = &px[(1u * 16u + 9u) * 4u];
    const uint8_t *p_pos    = &px[(2u * 16u + 13u) * 4u];
    AUDIT_CHECK(p_culled[0] == 0u && p_culled[1] == 0u && p_culled[2] == 0u && p_culled[3] == 0u,
                "CULL_ALL_NEG", "expected all-neg tri culled=(0,0,0,0), got (%u,%u,%u,%u)",
                p_culled[0], p_culled[1], p_culled[2], p_culled[3]);
    AUDIT_CHECK(p_neg[0] >= 250u && p_neg[1] >= 250u && p_neg[2] >= 250u && p_neg[3] >= 250u,
                "CULL_PARTIAL_NEG_UNCLIPPED", "expected partial-neg pixel(9,1)=(255,255,255,255), got (%u,%u,%u,%u)",
                p_neg[0], p_neg[1], p_neg[2], p_neg[3]);
    AUDIT_CHECK(p_pos[0] >= 250u && p_pos[1] <= 5u && p_pos[2] >= 250u && p_pos[3] >= 250u,
                "CULL_PARTIAL_POS", "expected partial-pos pixel(13,2)=(255,0,255,255), got (%u,%u,%u,%u)",
                p_pos[0], p_pos[1], p_pos[2], p_pos[3]);
    fn_um(dev, bmem);

    fn_df(dev, fence, NULL);
    fn_dcp(dev, cp, NULL);
    fn_dp(dev, pipe, NULL);
    fn_dpl(dev, pl, NULL);
    fn_dsm(dev, vsm, NULL);
    fn_dsm(dev, fsm, NULL);
    fn_dfb(dev, fb, NULL);
    fn_drp(dev, rp, NULL);
    fn_div(dev, iv, NULL);
    fn_di(dev, img, NULL);
    fn_db(dev, rbuf, NULL);
    fn_fm(dev, imem, NULL);
    fn_fm(dev, bmem, NULL);
    printf("[PASS] A7b real Metal 4 GPU shaderCullDistance via live Vulkan ICD (all-neg culled, partial-neg unclipped + FS readback)\n");
    return 0;
}

/* spirv-val --target-env vulkan1.3 validated fixtures for T20b (structured Sample) & T20d (mesh secondary CB). */
static const uint32_t kT20SampleVsSpv[296] = {
    0x07230203u, 0x00010600u, 0x0008000bu, 0x00000033u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu, 0x00000001u, 0x4c534c47u,
    0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x0008000fu, 0x00000000u, 0x00000004u, 0x6e69616du,
    0x00000000u, 0x0000000bu, 0x0000001eu, 0x00000029u, 0x00040047u, 0x0000000bu, 0x0000000bu, 0x0000002au, 0x00030047u, 0x0000001cu,
    0x00000002u, 0x00050048u, 0x0000001cu, 0x00000000u, 0x0000000bu, 0x00000000u, 0x00050048u, 0x0000001cu, 0x00000001u, 0x0000000bu,
    0x00000001u, 0x00050048u, 0x0000001cu, 0x00000002u, 0x0000000bu, 0x00000003u, 0x00050048u, 0x0000001cu, 0x00000003u, 0x0000000bu,
    0x00000004u, 0x00030047u, 0x00000027u, 0x00000002u, 0x00040047u, 0x00000029u, 0x0000001eu, 0x00000000u, 0x00020013u, 0x00000002u,
    0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u, 0x00000020u, 0x00040020u, 0x00000007u, 0x00000007u, 0x00000006u,
    0x00040015u, 0x00000009u, 0x00000020u, 0x00000001u, 0x00040020u, 0x0000000au, 0x00000001u, 0x00000009u, 0x0004003bu, 0x0000000au,
    0x0000000bu, 0x00000001u, 0x0004002bu, 0x00000009u, 0x0000000du, 0x00000001u, 0x00020014u, 0x0000000eu, 0x0004002bu, 0x00000006u,
    0x00000010u, 0x40400000u, 0x0004002bu, 0x00000006u, 0x00000011u, 0xbf800000u, 0x0004002bu, 0x00000009u, 0x00000015u, 0x00000002u,
    0x00040017u, 0x00000018u, 0x00000006u, 0x00000004u, 0x00040015u, 0x00000019u, 0x00000020u, 0x00000000u, 0x0004002bu, 0x00000019u,
    0x0000001au, 0x00000001u, 0x0004001cu, 0x0000001bu, 0x00000006u, 0x0000001au, 0x0006001eu, 0x0000001cu, 0x00000018u, 0x00000006u,
    0x0000001bu, 0x0000001bu, 0x00040020u, 0x0000001du, 0x00000003u, 0x0000001cu, 0x0004003bu, 0x0000001du, 0x0000001eu, 0x00000003u,
    0x0004002bu, 0x00000009u, 0x0000001fu, 0x00000000u, 0x0004002bu, 0x00000006u, 0x00000022u, 0x00000000u, 0x0004002bu, 0x00000006u,
    0x00000023u, 0x3f800000u, 0x00040020u, 0x00000025u, 0x00000003u, 0x00000018u, 0x0007001eu, 0x00000027u, 0x00000006u, 0x00000006u,
    0x00000006u, 0x00000006u, 0x00000018u, 0x00040020u, 0x00000028u, 0x00000003u, 0x00000027u, 0x0004003bu, 0x00000028u, 0x00000029u,
    0x00000003u, 0x00040020u, 0x0000002au, 0x00000003u, 0x00000006u, 0x0004002bu, 0x00000009u, 0x0000002eu, 0x00000003u, 0x0004002bu,
    0x00000009u, 0x00000030u, 0x00000004u, 0x0007002cu, 0x00000018u, 0x00000031u, 0x00000022u, 0x00000022u, 0x00000023u, 0x00000023u,
    0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x0004003bu, 0x00000007u, 0x00000008u,
    0x00000007u, 0x0004003bu, 0x00000007u, 0x00000013u, 0x00000007u, 0x0004003du, 0x00000009u, 0x0000000cu, 0x0000000bu, 0x000500aau,
    0x0000000eu, 0x0000000fu, 0x0000000cu, 0x0000000du, 0x000600a9u, 0x00000006u, 0x00000012u, 0x0000000fu, 0x00000010u, 0x00000011u,
    0x0003003eu, 0x00000008u, 0x00000012u, 0x0004003du, 0x00000009u, 0x00000014u, 0x0000000bu, 0x000500aau, 0x0000000eu, 0x00000016u,
    0x00000014u, 0x00000015u, 0x000600a9u, 0x00000006u, 0x00000017u, 0x00000016u, 0x00000010u, 0x00000011u, 0x0003003eu, 0x00000013u,
    0x00000017u, 0x0004003du, 0x00000006u, 0x00000020u, 0x00000008u, 0x0004003du, 0x00000006u, 0x00000021u, 0x00000013u, 0x00070050u,
    0x00000018u, 0x00000024u, 0x00000020u, 0x00000021u, 0x00000022u, 0x00000023u, 0x00050041u, 0x00000025u, 0x00000026u, 0x0000001eu,
    0x0000001fu, 0x0003003eu, 0x00000026u, 0x00000024u, 0x00050041u, 0x0000002au, 0x0000002bu, 0x00000029u, 0x0000001fu, 0x0003003eu,
    0x0000002bu, 0x00000022u, 0x00050041u, 0x0000002au, 0x0000002cu, 0x00000029u, 0x0000000du, 0x0003003eu, 0x0000002cu, 0x00000022u,
    0x00050041u, 0x0000002au, 0x0000002du, 0x00000029u, 0x00000015u, 0x0003003eu, 0x0000002du, 0x00000022u, 0x00050041u, 0x0000002au,
    0x0000002fu, 0x00000029u, 0x0000002eu, 0x0003003eu, 0x0000002fu, 0x00000022u, 0x00050041u, 0x00000025u, 0x00000032u, 0x00000029u,
    0x00000030u, 0x0003003eu, 0x00000032u, 0x00000031u, 0x000100fdu, 0x00010038u,
};
static const uint32_t kT20SampleFsSpv[111] = {
    0x07230203u, 0x00010600u, 0x0008000bu, 0x00000012u, 0x00000000u, 0x00020011u, 0x00000001u, 0x00020011u, 0x00000023u, 0x0006000bu,
    0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x0007000fu, 0x00000004u,
    0x00000004u, 0x6e69616du, 0x00000000u, 0x00000009u, 0x0000000cu, 0x00030010u, 0x00000004u, 0x00000007u, 0x00040047u, 0x00000009u,
    0x0000001eu, 0x00000000u, 0x00030047u, 0x0000000au, 0x00000002u, 0x00040048u, 0x0000000au, 0x00000004u, 0x00000011u, 0x00040047u,
    0x0000000cu, 0x0000001eu, 0x00000000u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u,
    0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u, 0x00000004u, 0x00040020u, 0x00000008u, 0x00000003u, 0x00000007u, 0x0004003bu,
    0x00000008u, 0x00000009u, 0x00000003u, 0x0007001eu, 0x0000000au, 0x00000006u, 0x00000006u, 0x00000006u, 0x00000006u, 0x00000007u,
    0x00040020u, 0x0000000bu, 0x00000001u, 0x0000000au, 0x0004003bu, 0x0000000bu, 0x0000000cu, 0x00000001u, 0x00040015u, 0x0000000du,
    0x00000020u, 0x00000001u, 0x0004002bu, 0x0000000du, 0x0000000eu, 0x00000004u, 0x00040020u, 0x0000000fu, 0x00000001u, 0x00000007u,
    0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x00050041u, 0x0000000fu, 0x00000010u,
    0x0000000cu, 0x0000000eu, 0x0004003du, 0x00000007u, 0x00000011u, 0x00000010u, 0x0003003eu, 0x00000009u, 0x00000011u, 0x000100fdu,
    0x00010038u,
};
static const uint32_t kT20TaskSpv[68] = {
    0x07230203u, 0x00010600u, 0x0008000bu, 0x0000000bu, 0x00000000u, 0x00020011u, 0x000014a3u, 0x0006000au, 0x5f565053u, 0x5f545845u,
    0x6873656du, 0x6168735fu, 0x00726564u, 0x0006000bu, 0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu,
    0x00000000u, 0x00000001u, 0x0005000fu, 0x000014f4u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x0006014bu, 0x00000004u, 0x00000026u,
    0x00000007u, 0x00000007u, 0x00000007u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00040015u, 0x00000006u,
    0x00000020u, 0x00000000u, 0x0004002bu, 0x00000006u, 0x00000007u, 0x00000001u, 0x00040017u, 0x00000009u, 0x00000006u, 0x00000003u,
    0x0006002cu, 0x00000009u, 0x0000000au, 0x00000007u, 0x00000007u, 0x00000007u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u,
    0x00000003u, 0x000200f8u, 0x00000005u, 0x000414aeu, 0x00000007u, 0x00000007u, 0x00000007u, 0x00010038u,
};
static const uint32_t kT20MeshSpv[311] = {
    0x07230203u, 0x00010600u, 0x0008000bu, 0x00000030u, 0x00000000u, 0x00020011u, 0x000014a3u, 0x0006000au, 0x5f565053u, 0x5f545845u,
    0x6873656du, 0x6168735fu, 0x00726564u, 0x0006000bu, 0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu,
    0x00000000u, 0x00000001u, 0x0008000fu, 0x000014f5u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x0000000fu, 0x0000001au, 0x00000029u,
    0x0006014bu, 0x00000004u, 0x00000026u, 0x00000007u, 0x00000007u, 0x00000007u, 0x00040010u, 0x00000004u, 0x0000001au, 0x00000003u,
    0x00040010u, 0x00000004u, 0x00001496u, 0x00000001u, 0x00030010u, 0x00000004u, 0x000014b2u, 0x00030047u, 0x0000000cu, 0x00000002u,
    0x00050048u, 0x0000000cu, 0x00000000u, 0x0000000bu, 0x00000000u, 0x00050048u, 0x0000000cu, 0x00000001u, 0x0000000bu, 0x00000001u,
    0x00050048u, 0x0000000cu, 0x00000002u, 0x0000000bu, 0x00000003u, 0x00050048u, 0x0000000cu, 0x00000003u, 0x0000000bu, 0x00000004u,
    0x00040047u, 0x0000001au, 0x0000001eu, 0x00000000u, 0x00040047u, 0x00000029u, 0x0000000bu, 0x000014b0u, 0x00020013u, 0x00000002u,
    0x00030021u, 0x00000003u, 0x00000002u, 0x00040015u, 0x00000006u, 0x00000020u, 0x00000000u, 0x0004002bu, 0x00000006u, 0x00000007u,
    0x00000001u, 0x0004002bu, 0x00000006u, 0x00000008u, 0x00000003u, 0x00030016u, 0x00000009u, 0x00000020u, 0x00040017u, 0x0000000au,
    0x00000009u, 0x00000004u, 0x0004001cu, 0x0000000bu, 0x00000009u, 0x00000007u, 0x0006001eu, 0x0000000cu, 0x0000000au, 0x00000009u,
    0x0000000bu, 0x0000000bu, 0x0004001cu, 0x0000000du, 0x0000000cu, 0x00000008u, 0x00040020u, 0x0000000eu, 0x00000003u, 0x0000000du,
    0x0004003bu, 0x0000000eu, 0x0000000fu, 0x00000003u, 0x00040015u, 0x00000010u, 0x00000020u, 0x00000001u, 0x0004002bu, 0x00000010u,
    0x00000011u, 0x00000000u, 0x0004002bu, 0x00000009u, 0x00000012u, 0xbf800000u, 0x0004002bu, 0x00000009u, 0x00000013u, 0x00000000u,
    0x0004002bu, 0x00000009u, 0x00000014u, 0x3f800000u, 0x0007002cu, 0x0000000au, 0x00000015u, 0x00000012u, 0x00000012u, 0x00000013u,
    0x00000014u, 0x00040020u, 0x00000016u, 0x00000003u, 0x0000000au, 0x0004001cu, 0x00000018u, 0x0000000au, 0x00000008u, 0x00040020u,
    0x00000019u, 0x00000003u, 0x00000018u, 0x0004003bu, 0x00000019u, 0x0000001au, 0x00000003u, 0x0007002cu, 0x0000000au, 0x0000001bu,
    0x00000014u, 0x00000013u, 0x00000013u, 0x00000014u, 0x0004002bu, 0x00000010u, 0x0000001du, 0x00000001u, 0x0004002bu, 0x00000009u,
    0x0000001eu, 0x40400000u, 0x0007002cu, 0x0000000au, 0x0000001fu, 0x0000001eu, 0x00000012u, 0x00000013u, 0x00000014u, 0x0004002bu,
    0x00000010u, 0x00000022u, 0x00000002u, 0x0007002cu, 0x0000000au, 0x00000023u, 0x00000012u, 0x0000001eu, 0x00000013u, 0x00000014u,
    0x00040017u, 0x00000026u, 0x00000006u, 0x00000003u, 0x0004001cu, 0x00000027u, 0x00000026u, 0x00000007u, 0x00040020u, 0x00000028u,
    0x00000003u, 0x00000027u, 0x0004003bu, 0x00000028u, 0x00000029u, 0x00000003u, 0x0004002bu, 0x00000006u, 0x0000002au, 0x00000000u,
    0x0004002bu, 0x00000006u, 0x0000002bu, 0x00000002u, 0x0006002cu, 0x00000026u, 0x0000002cu, 0x0000002au, 0x00000007u, 0x0000002bu,
    0x00040020u, 0x0000002du, 0x00000003u, 0x00000026u, 0x0006002cu, 0x00000026u, 0x0000002fu, 0x00000007u, 0x00000007u, 0x00000007u,
    0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x000314afu, 0x00000008u, 0x00000007u,
    0x00060041u, 0x00000016u, 0x00000017u, 0x0000000fu, 0x00000011u, 0x00000011u, 0x0003003eu, 0x00000017u, 0x00000015u, 0x00050041u,
    0x00000016u, 0x0000001cu, 0x0000001au, 0x00000011u, 0x0003003eu, 0x0000001cu, 0x0000001bu, 0x00060041u, 0x00000016u, 0x00000020u,
    0x0000000fu, 0x0000001du, 0x00000011u, 0x0003003eu, 0x00000020u, 0x0000001fu, 0x00050041u, 0x00000016u, 0x00000021u, 0x0000001au,
    0x0000001du, 0x0003003eu, 0x00000021u, 0x0000001bu, 0x00060041u, 0x00000016u, 0x00000024u, 0x0000000fu, 0x00000022u, 0x00000011u,
    0x0003003eu, 0x00000024u, 0x00000023u, 0x00050041u, 0x00000016u, 0x00000025u, 0x0000001au, 0x00000022u, 0x0003003eu, 0x00000025u,
    0x0000001bu, 0x00050041u, 0x0000002du, 0x0000002eu, 0x00000029u, 0x00000011u, 0x0003003eu, 0x0000002eu, 0x0000002cu, 0x000100fdu,
    0x00010038u,
};
static const uint32_t kT20MeshFsSpv[78] = {
    0x07230203u, 0x00010600u, 0x0008000bu, 0x0000000du, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu, 0x00000001u, 0x4c534c47u,
    0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x0007000fu, 0x00000004u, 0x00000004u, 0x6e69616du,
    0x00000000u, 0x00000009u, 0x0000000bu, 0x00030010u, 0x00000004u, 0x00000007u, 0x00040047u, 0x00000009u, 0x0000001eu, 0x00000000u,
    0x00040047u, 0x0000000bu, 0x0000001eu, 0x00000000u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u,
    0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u, 0x00000004u, 0x00040020u, 0x00000008u, 0x00000003u, 0x00000007u,
    0x0004003bu, 0x00000008u, 0x00000009u, 0x00000003u, 0x00040020u, 0x0000000au, 0x00000001u, 0x00000007u, 0x0004003bu, 0x0000000au,
    0x0000000bu, 0x00000001u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x0004003du,
    0x00000007u, 0x0000000cu, 0x0000000bu, 0x0003003eu, 0x00000009u, 0x0000000cu, 0x000100fdu, 0x00010038u,
};

static int audit_p6a_hic_3d_strided_gpu(PFN_vkGetDeviceProcAddr gdpa, VkDevice dev,
                                        const VkPhysicalDeviceMemoryProperties *mp) {
    PFN_vkCreateImage fn_ci = (PFN_vkCreateImage)gdpa(dev, "vkCreateImage");
    PFN_vkGetImageMemoryRequirements fn_gimr = (PFN_vkGetImageMemoryRequirements)gdpa(dev, "vkGetImageMemoryRequirements");
    PFN_vkAllocateMemory fn_am = (PFN_vkAllocateMemory)gdpa(dev, "vkAllocateMemory");
    PFN_vkBindImageMemory fn_bim = (PFN_vkBindImageMemory)gdpa(dev, "vkBindImageMemory");
    PFN_vkTransitionImageLayout fn_til = (PFN_vkTransitionImageLayout)gdpa(dev, "vkTransitionImageLayout");
    PFN_vkCopyMemoryToImage fn_m2i = (PFN_vkCopyMemoryToImage)gdpa(dev, "vkCopyMemoryToImage");
    PFN_vkCopyImageToMemory fn_i2m = (PFN_vkCopyImageToMemory)gdpa(dev, "vkCopyImageToMemory");
    PFN_vkCreateBuffer fn_cb = (PFN_vkCreateBuffer)gdpa(dev, "vkCreateBuffer");
    PFN_vkGetBufferMemoryRequirements fn_gbmr = (PFN_vkGetBufferMemoryRequirements)gdpa(dev, "vkGetBufferMemoryRequirements");
    PFN_vkBindBufferMemory fn_bbm = (PFN_vkBindBufferMemory)gdpa(dev, "vkBindBufferMemory");
    PFN_vkMapMemory fn_mm = (PFN_vkMapMemory)gdpa(dev, "vkMapMemory");
    PFN_vkUnmapMemory fn_um = (PFN_vkUnmapMemory)gdpa(dev, "vkUnmapMemory");
    PFN_vkGetDeviceQueue fn_gdq = (PFN_vkGetDeviceQueue)gdpa(dev, "vkGetDeviceQueue");
    PFN_vkCreateCommandPool fn_ccp = (PFN_vkCreateCommandPool)gdpa(dev, "vkCreateCommandPool");
    PFN_vkAllocateCommandBuffers fn_acb = (PFN_vkAllocateCommandBuffers)gdpa(dev, "vkAllocateCommandBuffers");
    PFN_vkBeginCommandBuffer fn_bcb = (PFN_vkBeginCommandBuffer)gdpa(dev, "vkBeginCommandBuffer");
    PFN_vkCmdCopyImageToBuffer fn_ci2b = (PFN_vkCmdCopyImageToBuffer)gdpa(dev, "vkCmdCopyImageToBuffer");
    PFN_vkEndCommandBuffer fn_ecb = (PFN_vkEndCommandBuffer)gdpa(dev, "vkEndCommandBuffer");
    PFN_vkQueueSubmit fn_qs = (PFN_vkQueueSubmit)gdpa(dev, "vkQueueSubmit");
    PFN_vkQueueWaitIdle fn_qwi = (PFN_vkQueueWaitIdle)gdpa(dev, "vkQueueWaitIdle");
    PFN_vkDestroyCommandPool fn_dcp = (PFN_vkDestroyCommandPool)gdpa(dev, "vkDestroyCommandPool");
    PFN_vkDestroyImage fn_di = (PFN_vkDestroyImage)gdpa(dev, "vkDestroyImage");
    PFN_vkDestroyBuffer fn_db = (PFN_vkDestroyBuffer)gdpa(dev, "vkDestroyBuffer");
    PFN_vkFreeMemory fn_fm = (PFN_vkFreeMemory)gdpa(dev, "vkFreeMemory");

    const uint32_t W = 32u, H = 32u, D = 8u, BPP = 4u, TOT = W * H * D * BPP;
    uint8_t *src = (uint8_t *)bs_mem_host_alloc(NULL, TOT, 16u);
    uint8_t *dst_hic = (uint8_t *)bs_mem_host_calloc(NULL, 1u, TOT);
    AUDIT_CHECK(src && dst_hic, "T20C_ALLOC", "host alloc failed");
    for (uint32_t i = 0u; i < TOT; i++) src[i] = (uint8_t)((i * 37u + 13u) & 0xFFu);

    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_3D,
        .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = { W, H, D }, .mipLevels = 1u, .arrayLayers = 1u,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_LINEAR,
        .usage = VK_IMAGE_USAGE_HOST_TRANSFER_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED
    };
    VkImage img = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_ci(dev, &ici, NULL, &img) == VK_SUCCESS, "T20C_IMG", "create 3D linear image failed");
    VkMemoryRequirements imr = {0}; fn_gimr(dev, img, &imr);
    VkMemoryAllocateInfo imai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = imr.size,
                                  .memoryTypeIndex = find_host_mem_type(mp, imr.memoryTypeBits) };
    VkDeviceMemory imem = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_am(dev, &imai, NULL, &imem) == VK_SUCCESS && fn_bim(dev, img, imem, 0ull) == VK_SUCCESS,
                "T20C_IMEM", "bind 3D image failed");

    VkHostImageLayoutTransitionInfo tr = {
        .sType = VK_STRUCTURE_TYPE_HOST_IMAGE_LAYOUT_TRANSITION_INFO, .image = img,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u }
    };
    AUDIT_CHECK(fn_til(dev, 1u, &tr) == VK_SUCCESS, "T20C_TRANS", "transition failed");

    VkMemoryToImageCopy wrs[8];
    VkImageToMemoryCopy rds[8];
    for (uint32_t idx = 0u; idx < 8u; idx++) {
        uint32_t ox = (idx & 1u) ? 16u : 0u, oy = (idx & 2u) ? 16u : 0u, oz = (idx & 4u) ? 4u : 0u;
        size_t boff = (size_t)(oz * W * H + oy * W + ox) * BPP;
        wrs[idx] = (VkMemoryToImageCopy){
            .sType = VK_STRUCTURE_TYPE_MEMORY_TO_IMAGE_COPY, .pHostPointer = src + boff,
            .memoryRowLength = W, .memoryImageHeight = H,
            .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u },
            .imageOffset = { (int32_t)ox, (int32_t)oy, (int32_t)oz }, .imageExtent = { 16u, 16u, 4u }
        };
        rds[idx] = (VkImageToMemoryCopy){
            .sType = VK_STRUCTURE_TYPE_IMAGE_TO_MEMORY_COPY, .pHostPointer = dst_hic + boff,
            .memoryRowLength = W, .memoryImageHeight = H,
            .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u },
            .imageOffset = { (int32_t)ox, (int32_t)oy, (int32_t)oz }, .imageExtent = { 16u, 16u, 4u }
        };
    }
    VkCopyMemoryToImageInfo winfo = { .sType = VK_STRUCTURE_TYPE_COPY_MEMORY_TO_IMAGE_INFO, .dstImage = img,
                                      .dstImageLayout = VK_IMAGE_LAYOUT_GENERAL, .regionCount = 8u, .pRegions = wrs };
    AUDIT_CHECK(fn_m2i(dev, &winfo) == VK_SUCCESS, "T20C_M2I", "vkCopyMemoryToImage failed");
    VkCopyImageToMemoryInfo rinfo = { .sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO, .srcImage = img,
                                      .srcImageLayout = VK_IMAGE_LAYOUT_GENERAL, .regionCount = 8u, .pRegions = rds };
    AUDIT_CHECK(fn_i2m(dev, &rinfo) == VK_SUCCESS, "T20C_I2M", "vkCopyImageToMemory failed");
    AUDIT_CHECK(bs_mem_cmp(src, dst_hic, TOT) == 0, "T20C_HIC_CMP", "strided 3D HIC roundtrip mismatch");

    VkBuffer rbuf = VK_NULL_HANDLE;
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = TOT,
                               .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    AUDIT_CHECK(fn_cb(dev, &bci, NULL, &rbuf) == VK_SUCCESS, "T20C_RB", "create rb failed");
    VkMemoryRequirements bmr = {0}; fn_gbmr(dev, rbuf, &bmr);
    VkMemoryAllocateInfo bmai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = bmr.size,
                                  .memoryTypeIndex = find_host_mem_type(mp, bmr.memoryTypeBits) };
    VkDeviceMemory bmem = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_am(dev, &bmai, NULL, &bmem) == VK_SUCCESS && fn_bbm(dev, rbuf, bmem, 0ull) == VK_SUCCESS,
                "T20C_BMEM", "bind rb failed");
    VkQueue q = VK_NULL_HANDLE; fn_gdq(dev, 0u, 0u, &q);
    VkCommandPool cp = VK_NULL_HANDLE;
    VkCommandPoolCreateInfo cpci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    AUDIT_CHECK(fn_ccp(dev, &cpci, NULL, &cp) == VK_SUCCESS, "T20C_CP", "cp failed");
    VkCommandBuffer cb = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo cbai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                         .commandPool = cp, .commandBufferCount = 1u };
    AUDIT_CHECK(fn_acb(dev, &cbai, &cb) == VK_SUCCESS, "T20C_CB", "cb failed");
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    fn_bcb(cb, &bi);
    VkBufferImageCopy bic = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, .imageExtent = { W, H, D } };
    fn_ci2b(cb, img, VK_IMAGE_LAYOUT_GENERAL, rbuf, 1u, &bic);
    fn_ecb(cb);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1u, .pCommandBuffers = &cb };
    AUDIT_CHECK(fn_qs(q, 1u, &si, VK_NULL_HANDLE) == VK_SUCCESS && fn_qwi(q) == VK_SUCCESS, "T20C_SUB", "submit failed");
    void *gpu_px = NULL;
    AUDIT_CHECK(fn_mm(dev, bmem, 0ull, TOT, 0u, &gpu_px) == VK_SUCCESS && gpu_px != NULL, "T20C_MAP", "map failed");
    AUDIT_CHECK(bs_mem_cmp(src, gpu_px, TOT) == 0, "T20C_GPU_CMP", "3D linear slab GPU copy mismatch");
    fn_um(dev, bmem);

    fn_dcp(dev, cp, NULL); fn_db(dev, rbuf, NULL); fn_di(dev, img, NULL);
    fn_fm(dev, bmem, NULL); fn_fm(dev, imem, NULL);
    bs_mem_host_free(NULL, src); bs_mem_host_free(NULL, dst_hic);
    printf("[PASS] T20c 3D strided HostImageCopy + linear slab sync verified (32x32x8 zero-OOB roundtrip)\n");
    return 0;
}

static int audit_p6a_pipe_sample_mesh_gpu(PFN_vkGetDeviceProcAddr gdpa, VkDevice dev,
                                          const VkPhysicalDeviceMemoryProperties *mp) {
    PFN_vkCreateImage fn_ci = (PFN_vkCreateImage)gdpa(dev, "vkCreateImage");
    PFN_vkGetImageMemoryRequirements fn_gimr = (PFN_vkGetImageMemoryRequirements)gdpa(dev, "vkGetImageMemoryRequirements");
    PFN_vkAllocateMemory fn_am = (PFN_vkAllocateMemory)gdpa(dev, "vkAllocateMemory");
    PFN_vkBindImageMemory fn_bim = (PFN_vkBindImageMemory)gdpa(dev, "vkBindImageMemory");
    PFN_vkCreateImageView fn_civ = (PFN_vkCreateImageView)gdpa(dev, "vkCreateImageView");
    PFN_vkCreateRenderPass fn_crp = (PFN_vkCreateRenderPass)gdpa(dev, "vkCreateRenderPass");
    PFN_vkCreateFramebuffer fn_cfb = (PFN_vkCreateFramebuffer)gdpa(dev, "vkCreateFramebuffer");
    PFN_vkCreateShaderModule fn_csm = (PFN_vkCreateShaderModule)gdpa(dev, "vkCreateShaderModule");
    PFN_vkCreatePipelineLayout fn_cpl = (PFN_vkCreatePipelineLayout)gdpa(dev, "vkCreatePipelineLayout");
    PFN_vkCreateGraphicsPipelines fn_cgp = (PFN_vkCreateGraphicsPipelines)gdpa(dev, "vkCreateGraphicsPipelines");
    PFN_vkCreateBuffer fn_cb = (PFN_vkCreateBuffer)gdpa(dev, "vkCreateBuffer");
    PFN_vkGetBufferMemoryRequirements fn_gbmr = (PFN_vkGetBufferMemoryRequirements)gdpa(dev, "vkGetBufferMemoryRequirements");
    PFN_vkBindBufferMemory fn_bbm = (PFN_vkBindBufferMemory)gdpa(dev, "vkBindBufferMemory");
    PFN_vkMapMemory fn_mm = (PFN_vkMapMemory)gdpa(dev, "vkMapMemory");
    PFN_vkUnmapMemory fn_um = (PFN_vkUnmapMemory)gdpa(dev, "vkUnmapMemory");
    PFN_vkGetDeviceQueue fn_gdq = (PFN_vkGetDeviceQueue)gdpa(dev, "vkGetDeviceQueue");
    PFN_vkCreateCommandPool fn_ccp = (PFN_vkCreateCommandPool)gdpa(dev, "vkCreateCommandPool");
    PFN_vkAllocateCommandBuffers fn_acb = (PFN_vkAllocateCommandBuffers)gdpa(dev, "vkAllocateCommandBuffers");
    PFN_vkBeginCommandBuffer fn_bcb = (PFN_vkBeginCommandBuffer)gdpa(dev, "vkBeginCommandBuffer");
    PFN_vkCmdBeginRenderPass fn_brp = (PFN_vkCmdBeginRenderPass)gdpa(dev, "vkCmdBeginRenderPass");
    PFN_vkCmdBindPipeline fn_bp = (PFN_vkCmdBindPipeline)gdpa(dev, "vkCmdBindPipeline");
    PFN_vkCmdDraw fn_draw = (PFN_vkCmdDraw)gdpa(dev, "vkCmdDraw");
    PFN_vkCmdDrawMeshTasksIndirectCountEXT fn_dmic =
        (PFN_vkCmdDrawMeshTasksIndirectCountEXT)gdpa(dev, "vkCmdDrawMeshTasksIndirectCountEXT");
    PFN_vkCmdExecuteCommands fn_exec = (PFN_vkCmdExecuteCommands)gdpa(dev, "vkCmdExecuteCommands");
    PFN_vkCmdEndRenderPass fn_erp = (PFN_vkCmdEndRenderPass)gdpa(dev, "vkCmdEndRenderPass");
    PFN_vkCmdCopyImageToBuffer fn_ci2b = (PFN_vkCmdCopyImageToBuffer)gdpa(dev, "vkCmdCopyImageToBuffer");
    PFN_vkEndCommandBuffer fn_ecb = (PFN_vkEndCommandBuffer)gdpa(dev, "vkEndCommandBuffer");
    PFN_vkQueueSubmit fn_qs = (PFN_vkQueueSubmit)gdpa(dev, "vkQueueSubmit");
    PFN_vkQueueWaitIdle fn_qwi = (PFN_vkQueueWaitIdle)gdpa(dev, "vkQueueWaitIdle");
    PFN_vkDestroyCommandPool fn_dcp = (PFN_vkDestroyCommandPool)gdpa(dev, "vkDestroyCommandPool");
    PFN_vkDestroyPipeline fn_dp = (PFN_vkDestroyPipeline)gdpa(dev, "vkDestroyPipeline");
    PFN_vkDestroyPipelineLayout fn_dpl = (PFN_vkDestroyPipelineLayout)gdpa(dev, "vkDestroyPipelineLayout");
    PFN_vkDestroyShaderModule fn_dsm = (PFN_vkDestroyShaderModule)gdpa(dev, "vkDestroyShaderModule");
    PFN_vkDestroyFramebuffer fn_dfb = (PFN_vkDestroyFramebuffer)gdpa(dev, "vkDestroyFramebuffer");
    PFN_vkDestroyRenderPass fn_drp = (PFN_vkDestroyRenderPass)gdpa(dev, "vkDestroyRenderPass");
    PFN_vkDestroyImageView fn_div = (PFN_vkDestroyImageView)gdpa(dev, "vkDestroyImageView");
    PFN_vkDestroyImage fn_di = (PFN_vkDestroyImage)gdpa(dev, "vkDestroyImage");
    PFN_vkDestroyBuffer fn_db = (PFN_vkDestroyBuffer)gdpa(dev, "vkDestroyBuffer");
    PFN_vkFreeMemory fn_fm = (PFN_vkFreeMemory)gdpa(dev, "vkFreeMemory");
    AUDIT_CHECK(fn_dmic != NULL, "T20D_PFN", "missing vkCmdDrawMeshTasksIndirectCountEXT");

    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = { 8u, 8u, 1u }, .mipLevels = 1u, .arrayLayers = 1u,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
    };
    VkImage img = VK_NULL_HANDLE; VkDeviceMemory imem = VK_NULL_HANDLE; VkImageView iv = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_ci(dev, &ici, NULL, &img) == VK_SUCCESS, "T20_IMG", "img failed");
    VkMemoryRequirements imr = {0}; fn_gimr(dev, img, &imr);
    VkMemoryAllocateInfo imai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = imr.size,
                                  .memoryTypeIndex = find_host_mem_type(mp, imr.memoryTypeBits) };
    AUDIT_CHECK(fn_am(dev, &imai, NULL, &imem) == VK_SUCCESS && fn_bim(dev, img, imem, 0ull) == VK_SUCCESS, "T20_IM", "bind failed");
    VkImageViewCreateInfo ivci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img,
                                   .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                                   .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u } };
    AUDIT_CHECK(fn_civ(dev, &ivci, NULL, &iv) == VK_SUCCESS, "T20_IV", "iv failed");
    VkAttachmentDescription att = { .format = VK_FORMAT_R8G8B8A8_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                    .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL };
    VkAttachmentReference cref = { 0u, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription subp = { .colorAttachmentCount = 1u, .pColorAttachments = &cref };
    VkRenderPassCreateInfo rpci = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1u,
                                    .pAttachments = &att, .subpassCount = 1u, .pSubpasses = &subp };
    VkRenderPass rp = VK_NULL_HANDLE; VkFramebuffer fb = VK_NULL_HANDLE; VkPipelineLayout pl = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_crp(dev, &rpci, NULL, &rp) == VK_SUCCESS, "T20_RP", "rp failed");
    VkFramebufferCreateInfo fbci = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = rp,
                                     .attachmentCount = 1u, .pAttachments = &iv, .width = 8u, .height = 8u, .layers = 1u };
    AUDIT_CHECK(fn_cfb(dev, &fbci, NULL, &fb) == VK_SUCCESS, "T20_FB", "fb failed");
    VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    AUDIT_CHECK(fn_cpl(dev, &plci, NULL, &pl) == VK_SUCCESS, "T20_PL", "pl failed");

    VkShaderModule vsm = VK_NULL_HANDLE, fsm = VK_NULL_HANDLE, tsm = VK_NULL_HANDLE, msm = VK_NULL_HANDLE, mfsm = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo sm0 = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(kT20SampleVsSpv), .pCode = kT20SampleVsSpv };
    VkShaderModuleCreateInfo sm1 = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(kT20SampleFsSpv), .pCode = kT20SampleFsSpv };
    VkShaderModuleCreateInfo sm2 = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(kT20TaskSpv), .pCode = kT20TaskSpv };
    VkShaderModuleCreateInfo sm3 = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(kT20MeshSpv), .pCode = kT20MeshSpv };
    VkShaderModuleCreateInfo sm4 = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(kT20MeshFsSpv), .pCode = kT20MeshFsSpv };
    AUDIT_CHECK(fn_csm(dev, &sm0, NULL, &vsm) == VK_SUCCESS && fn_csm(dev, &sm1, NULL, &fsm) == VK_SUCCESS &&
                fn_csm(dev, &sm2, NULL, &tsm) == VK_SUCCESS && fn_csm(dev, &sm3, NULL, &msm) == VK_SUCCESS &&
                fn_csm(dev, &sm4, NULL, &mfsm) == VK_SUCCESS, "T20_SM", "shader modules failed");

    /* T20a: Vulkan 10.2 poisoned pointers in ignored sub-structs when rasterizerDiscardEnable == VK_TRUE. */
    const void *poison = (const void *)(uintptr_t)~(uintptr_t)0;
    VkPipelineShaderStageCreateInfo st_vs_only = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                   .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vsm, .pName = "main" };
    VkPipelineVertexInputStateCreateInfo vi_poison = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .pVertexAttributeDescriptions = (const VkVertexInputAttributeDescription *)poison
    };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                  .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkPipelineRasterizationStateCreateInfo rs_disc = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                       .rasterizerDiscardEnable = VK_TRUE, .lineWidth = 1.0f };
    VkGraphicsPipelineCreateInfo gp_poison = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 1u, .pStages = &st_vs_only,
        .pVertexInputState = &vi_poison, .pInputAssemblyState = &ia,
        .pTessellationState = (const VkPipelineTessellationStateCreateInfo *)poison,
        .pViewportState = (const VkPipelineViewportStateCreateInfo *)poison,
        .pRasterizationState = &rs_disc,
        .pMultisampleState = (const VkPipelineMultisampleStateCreateInfo *)poison,
        .pDepthStencilState = (const VkPipelineDepthStencilStateCreateInfo *)poison,
        .pColorBlendState = (const VkPipelineColorBlendStateCreateInfo *)poison,
        .layout = pl, .renderPass = rp
    };
    VkPipeline pipe_poison = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cgp(dev, VK_NULL_HANDLE, 1u, &gp_poison, NULL, &pipe_poison) == VK_SUCCESS && pipe_poison != VK_NULL_HANDLE,
                "T20A_POISON", "poisoned ignored pipeline pointers failed");
    printf("[PASS] T20a Vulkan 10.2 poisoned ignored graphics-pipeline pointers succeeded without dereference\n");

    /* T20b: Structured 5-member FS Sample decoration draw -> blue (0,0,255,255). */
    VkViewport vp = { 0.0f, 0.0f, 8.0f, 8.0f, 0.0f, 1.0f };
    VkRect2D sc = { { 0, 0 }, { 8u, 8u } };
    VkPipelineViewportStateCreateInfo vps = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                              .viewportCount = 1u, .pViewports = &vp, .scissorCount = 1u, .pScissors = &sc };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1.0f };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState cba = { .colorWriteMask = 0xFu };
    VkPipelineColorBlendStateCreateInfo cbs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                                .attachmentCount = 1u, .pAttachments = &cba };
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineShaderStageCreateInfo st_smp[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vsm, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fsm, .pName = "main" }
    };
    VkGraphicsPipelineCreateInfo gp_smp = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2u, .pStages = st_smp,
        .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vps, .pRasterizationState = &rs,
        .pMultisampleState = &ms, .pColorBlendState = &cbs, .layout = pl, .renderPass = rp
    };
    VkPipeline pipe_smp = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cgp(dev, VK_NULL_HANDLE, 1u, &gp_smp, NULL, &pipe_smp) == VK_SUCCESS, "T20B_PIPE", "sample pipe failed");

    /* T20d: Task+Mesh pipeline for secondary CB vkCmdDrawMeshTasksIndirectCountEXT with count==0 & 0xFFFFFFFF poison. */
    VkPipelineShaderStageCreateInfo st_mesh[3] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_TASK_BIT_EXT, .module = tsm, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_MESH_BIT_EXT, .module = msm, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = mfsm, .pName = "main" }
    };
    VkGraphicsPipelineCreateInfo gp_mesh = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 3u, .pStages = st_mesh,
        .pViewportState = &vps, .pRasterizationState = &rs, .pMultisampleState = &ms,
        .pColorBlendState = &cbs, .layout = pl, .renderPass = rp
    };
    VkPipeline pipe_mesh = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cgp(dev, VK_NULL_HANDLE, 1u, &gp_mesh, NULL, &pipe_mesh) == VK_SUCCESS, "T20D_PIPE", "mesh pipe failed");

    /* Shared host-visible buffer: [0..255]=readback, [256..511]=0xFF-poisoned indirect, [512..515]=count(0). */
    VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory bmem = VK_NULL_HANDLE;
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 1024u,
                               .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT };
    AUDIT_CHECK(fn_cb(dev, &bci, NULL, &buf) == VK_SUCCESS, "T20_BUF", "buf failed");
    VkMemoryRequirements bmr = {0}; fn_gbmr(dev, buf, &bmr);
    VkMemoryAllocateInfo bmai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = bmr.size,
                                  .memoryTypeIndex = find_host_mem_type(mp, bmr.memoryTypeBits) };
    AUDIT_CHECK(fn_am(dev, &bmai, NULL, &bmem) == VK_SUCCESS && fn_bbm(dev, buf, bmem, 0ull) == VK_SUCCESS, "T20_BM", "bmem failed");
    uint8_t *bm = NULL;
    AUDIT_CHECK(fn_mm(dev, bmem, 0ull, 1024u, 0u, (void **)&bm) == VK_SUCCESS && bm != NULL, "T20_MAP", "map failed");
    bs_mem_zero(NULL, bm, 1024u);
    bs_mem_fill(NULL, bm + 256u, 0xFFu, 256u); /* {0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF} poisoned mesh task counts */
    fn_um(dev, bmem);

    VkQueue q = VK_NULL_HANDLE; fn_gdq(dev, 0u, 0u, &q);
    VkCommandPool cp = VK_NULL_HANDLE;
    VkCommandPoolCreateInfo cpci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
    AUDIT_CHECK(fn_ccp(dev, &cpci, NULL, &cp) == VK_SUCCESS, "T20_CP", "cp failed");
    VkCommandBuffer pri = VK_NULL_HANDLE, sec = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo pai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp, .commandBufferCount = 1u };
    VkCommandBufferAllocateInfo sai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp,
                                        .level = VK_COMMAND_BUFFER_LEVEL_SECONDARY, .commandBufferCount = 1u };
    AUDIT_CHECK(fn_acb(dev, &pai, &pri) == VK_SUCCESS && fn_acb(dev, &sai, &sec) == VK_SUCCESS, "T20_CB", "cbs failed");

    /* Run T20b: draw structured Sample FS -> expect blue (0,0,255,255). */
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VkClearValue clr_blk = { .color = { .float32 = { 0.0f, 0.0f, 0.0f, 1.0f } } };
    VkRenderPassBeginInfo rpbi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp, .framebuffer = fb,
                                   .renderArea = { { 0, 0 }, { 8u, 8u } }, .clearValueCount = 1u, .pClearValues = &clr_blk };
    VkBufferImageCopy bic = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, .imageExtent = { 8u, 8u, 1u } };
    fn_bcb(pri, &bi);
    fn_brp(pri, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    fn_bp(pri, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_smp);
    fn_draw(pri, 3u, 1u, 0u, 0u);
    fn_erp(pri);
    fn_ci2b(pri, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1u, &bic);
    fn_ecb(pri);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1u, .pCommandBuffers = &pri };
    AUDIT_CHECK(fn_qs(q, 1u, &si, VK_NULL_HANDLE) == VK_SUCCESS && fn_qwi(q) == VK_SUCCESS, "T20B_SUB", "T20b submit failed");
    AUDIT_CHECK(fn_mm(dev, bmem, 0ull, 256u, 0u, (void **)&bm) == VK_SUCCESS, "T20B_MAP", "map failed");
    AUDIT_CHECK(bm[0] <= 5u && bm[1] <= 5u && bm[2] >= 250u && bm[3] >= 250u,
                "T20B_PX", "expected blue (0,0,255,255), got (%u,%u,%u,%u)", bm[0], bm[1], bm[2], bm[3]);
    fn_um(dev, bmem);
    printf("[PASS] T20b structured FS Sample-decorated member interpolation verified (pixel=(0,0,255,255))\n");

    /* Run T20d: secondary CB vkCmdDrawMeshTasksIndirectCountEXT with count==0 & 0xFFFFFFFF indirect -> must preserve green (0,255,0,255). */
    VkCommandBufferInheritanceInfo inh = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO, .renderPass = rp, .framebuffer = fb };
    VkCommandBufferBeginInfo sbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                     .flags = VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT, .pInheritanceInfo = &inh };
    fn_bcb(sec, &sbi);
    fn_bp(sec, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_mesh);
    fn_dmic(sec, buf, 256ull, buf, 512ull, 2u, 28u);
    fn_ecb(sec);
    VkClearValue clr_grn = { .color = { .float32 = { 0.0f, 1.0f, 0.0f, 1.0f } } };
    rpbi.pClearValues = &clr_grn;
    fn_bcb(pri, &bi);
    fn_brp(pri, &rpbi, VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
    fn_exec(pri, 1u, &sec);
    fn_erp(pri);
    fn_ci2b(pri, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1u, &bic);
    fn_ecb(pri);
    AUDIT_CHECK(fn_qs(q, 1u, &si, VK_NULL_HANDLE) == VK_SUCCESS && fn_qwi(q) == VK_SUCCESS, "T20D_SUB", "T20d submit failed");
    AUDIT_CHECK(fn_mm(dev, bmem, 0ull, 256u, 0u, (void **)&bm) == VK_SUCCESS, "T20D_MAP", "map failed");
    AUDIT_CHECK(bm[0] <= 5u && bm[1] >= 250u && bm[2] <= 5u && bm[3] >= 250u,
                "T20D_PX", "expected unclamped-suppressed green (0,255,0,255), got (%u,%u,%u,%u)", bm[0], bm[1], bm[2], bm[3]);
    fn_um(dev, bmem);
    printf("[PASS] T20d secondary-CB mesh drawIndirectCount(count=0, 0xFFFFFFFF poison) completed without hang (pixel=(0,255,0,255))\n");

    fn_dcp(dev, cp, NULL); fn_dp(dev, pipe_poison, NULL); fn_dp(dev, pipe_smp, NULL); fn_dp(dev, pipe_mesh, NULL);
    fn_dpl(dev, pl, NULL); fn_dsm(dev, vsm, NULL); fn_dsm(dev, fsm, NULL); fn_dsm(dev, tsm, NULL);
    fn_dsm(dev, msm, NULL); fn_dsm(dev, mfsm, NULL); fn_dfb(dev, fb, NULL); fn_drp(dev, rp, NULL);
    fn_div(dev, iv, NULL); fn_di(dev, img, NULL); fn_db(dev, buf, NULL); fn_fm(dev, imem, NULL); fn_fm(dev, bmem, NULL);
    return 0;
}

int main(int argc, char **argv) {
    const char *icd_path = (argc > 1 && argv[1] && argv[1][0])
                               ? argv[1]
                               : "./build/blacksmith_vk_icd.bsmith";
    setenv("MTLF_VK_HEADLESS", "1", 1);
    setenv("BS_CORE_STRICT", "1", 1);
    setenv("BLACKSMITH_VK_STRICT", "1", 1);

    char nib_dir[128];
    (void)vk_icd_nibbler_gate_begin(nib_dir, "driver_audit");
    void *lib = dlopen(icd_path, RTLD_NOW | RTLD_LOCAL);
    AUDIT_CHECK(lib != NULL, "DLOPEN", "dlopen failed: %s", dlerror());
    pfn_icd_gipa_t gipa = (pfn_icd_gipa_t)dlsym(lib, "vk_icdGetInstanceProcAddr");
    AUDIT_CHECK(gipa != NULL, "GIPA", "missing vk_icdGetInstanceProcAddr");

    if (audit_instance_validation(gipa) != 0) return 1;

    PFN_vkCreateInstance fn_ci = (PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance");
    VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "test_bs_vk_driver_audit_gpu",
        .apiVersion = VK_API_VERSION_1_4
    };
    const char *inst_exts[] = {
        "VK_EXT_debug_utils", "VK_EXT_debug_report", "VK_KHR_device_group_creation"
    };
    VkInstanceCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app,
        .enabledExtensionCount = 3u,
        .ppEnabledExtensionNames = inst_exts
    };
    VkInstance inst = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_ci(&ici, NULL, &inst) == VK_SUCCESS && inst != VK_NULL_HANDLE, "CREATE_INST", "failed");

    PFN_vkEnumeratePhysicalDevices fn_epd = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceMemoryProperties fn_gpmp =
        (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(inst, "vkGetPhysicalDeviceMemoryProperties");
    PFN_vkCreateDevice fn_cd = (PFN_vkCreateDevice)gipa(inst, "vkCreateDevice");
    PFN_vkGetDeviceProcAddr fn_gdpa = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");
    PFN_vkDestroyDevice fn_dd = (PFN_vkDestroyDevice)gipa(inst, "vkDestroyDevice");
    PFN_vkDestroyInstance fn_di = (PFN_vkDestroyInstance)gipa(inst, "vkDestroyInstance");

    uint32_t pd_cnt = 1u;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_epd(inst, &pd_cnt, &pd) == VK_SUCCESS && pd != VK_NULL_HANDLE, "ENUM_PD", "failed");

    if (audit_device_caps_and_negative_validation(gipa, inst, pd) != 0) return 1;

    VkPhysicalDeviceMemoryProperties mp = {0};
    fn_gpmp(pd, &mp);
    AUDIT_CHECK(mp.memoryTypeCount > 0u && mp.memoryHeapCount > 0u, "MEM_PROPS", "empty memory properties");

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0u,
        .queueCount = 1u, .pQueuePriorities = &prio
    };
    VkPhysicalDeviceMeshShaderFeaturesEXT fmesh = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT,
        .taskShader = VK_TRUE,
        .meshShader = VK_TRUE
    };
    VkPhysicalDeviceVulkan14Features f14 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES,
        .pNext = &fmesh,
        .hostImageCopy = VK_TRUE
    };
    VkPhysicalDeviceVulkan12Features f12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext = &f14,
        .drawIndirectCount = VK_TRUE,
        .descriptorIndexing = VK_TRUE,
        .shaderStorageImageArrayNonUniformIndexing = VK_TRUE,
        .descriptorBindingPartiallyBound = VK_TRUE,
        .runtimeDescriptorArray = VK_TRUE,
        .timelineSemaphore = VK_TRUE,
        .bufferDeviceAddress = VK_TRUE
    };
    VkPhysicalDeviceFeatures en_feats = {
        .sampleRateShading = VK_TRUE,
        .shaderClipDistance = VK_TRUE,
        .shaderCullDistance = VK_TRUE
    };
    const char *dev_exts[] = { "VK_EXT_mesh_shader" };
    VkDeviceCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &f12,
        .queueCreateInfoCount = 1u, .pQueueCreateInfos = &qci,
        .enabledExtensionCount = 1u, .ppEnabledExtensionNames = dev_exts,
        .pEnabledFeatures = &en_feats
    };
    VkDevice dev = VK_NULL_HANDLE;
    AUDIT_CHECK(fn_cd(pd, &dci, NULL, &dev) == VK_SUCCESS && dev != VK_NULL_HANDLE, "CREATE_DEV", "failed");

    if (audit_sync_and_objects(fn_gdpa, dev, &mp) != 0) return 1;
    if (audit_gpu_compute_and_bda(fn_gdpa, dev, &mp) != 0) return 1;
    if (audit_debug_utils(gipa, inst, fn_gdpa, dev) != 0) return 1;
    if (audit_ext_storage_image_gpu(fn_gdpa, dev, &mp) != 0) return 1;
    if (audit_nonuniform_storage_image_array_gpu(fn_gdpa, dev, &mp) != 0) return 1;
    if (audit_cull_distance_gpu(fn_gdpa, dev, &mp) != 0) return 1;
    if (audit_p6a_hic_3d_strided_gpu(fn_gdpa, dev, &mp) != 0) return 1;
    if (audit_p6a_pipe_sample_mesh_gpu(fn_gdpa, dev, &mp) != 0) return 1;

    fn_dd(dev, NULL);
    fn_di(inst, NULL);
    dlclose(lib);
    {
        char *log_buf = vk_icd_nibbler_gate_read_log(nib_dir);
        int saw_unsupp_feat = 0, saw_vk_err = 0;
        for (char *p = log_buf; p && *p; ) {
            char *nl = strchr(p, '\n');
            if (nl) *nl = '\0';
            if (strstr(p, "[wine.vk_fe]") && strstr(p, "vkCreateDevice") && strstr(p, "unsupported_feat")) saw_unsupp_feat++;
            if (strstr(p, "[wine.vk_fe]") && strstr(p, "vkCreateDevice") && strstr(p, "vk_error_return")) saw_vk_err++;
            p = nl ? (nl + 1) : NULL;
        }
        if (log_buf) bs_mem_host_free(NULL, log_buf);
        AUDIT_CHECK(saw_unsupp_feat > 0 && saw_vk_err > 0, "NIB_VK_FE_CREATE_DEV",
                    "expected wine.vk_fe vkCreateDevice Nibbler events (unsupp=%d err=%d)", saw_unsupp_feat, saw_vk_err);
        printf("[PASS] A8 BS_NIBBLER wine.vk_fe captured vkCreateDevice rejections (unsupported_feat=%d vk_error_return=%d)\n",
               saw_unsupp_feat, saw_vk_err);
    }
    if (vk_icd_nibbler_gate_verify_and_clean(nib_dir, "DRIVER_AUDIT_GPU") != 0) return 1;
    printf("[PASS] test_bs_vk_driver_audit_gpu: ALL runtime behavioral driver audit contracts PASSED\n");
    return 0;
}
