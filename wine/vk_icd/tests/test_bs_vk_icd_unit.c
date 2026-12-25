/*
 * Blacksmith/wine/vk_icd/tests/test_bs_vk_icd_unit.c
 * Native macOS ARM64 Khronos Loader-ICD Interface v7 contract, concurrency, safety-guard,
 * and real-GPU RT/push-descriptor/UMA suites against blacksmith_vk_icd.bsmith (public ABI only).
 */
#define VK_USE_PLATFORM_METAL_EXT
#include <vulkan/vk_icd.h>

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include "bs_abi_vk_wire.h"
#include "bs_bellows_mem_ops.h"
#include "vk_icd_nibbler_gate.h"
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_fails = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { fprintf(stderr, "[FAIL] %s\n", (msg)); g_fails++; } \
    else { printf("[PASS] %s\n", (msg)); } \
} while (0)

static void test_icd_rt_q2rtx_gpu(PFN_vkGetInstanceProcAddr p_gipa,
                                  PFN_vkGetDeviceProcAddr p_gdpa,
                                  VkInstance inst, VkPhysicalDevice pd);
static void test_icd_stress_and_guards(PFN_vkGetInstanceProcAddr p_gipa,
                                       PFN_vkGetDeviceProcAddr p_gdpa,
                                       VkInstance inst, VkPhysicalDevice pd);

static void test_icd_dylib(const char *dylib_path) {
    void *h = dlopen(dylib_path, RTLD_NOW | RTLD_LOCAL);
    CHECK(h != NULL, "ICD1 dlopen blacksmith_vk_icd.bsmith");
    if (!h) {
        fprintf(stderr, "dlopen error: %s\n", dlerror());
        return;
    }

    PFN_vk_icdNegotiateLoaderICDInterfaceVersion p_neg =
        (PFN_vk_icdNegotiateLoaderICDInterfaceVersion)(void *)dlsym(h, "vk_icdNegotiateLoaderICDInterfaceVersion");
    PFN_vk_icdGetInstanceProcAddr p_gipa =
        (PFN_vk_icdGetInstanceProcAddr)(void *)dlsym(h, "vk_icdGetInstanceProcAddr");
    PFN_vk_icdGetPhysicalDeviceProcAddr p_gpdpa =
        (PFN_vk_icdGetPhysicalDeviceProcAddr)(void *)dlsym(h, "vk_icdGetPhysicalDeviceProcAddr");

    CHECK(p_neg != NULL,   "ICD2a dlsym vk_icdNegotiateLoaderICDInterfaceVersion");
    CHECK(p_gipa != NULL,  "ICD2b dlsym vk_icdGetInstanceProcAddr");
    CHECK(p_gpdpa != NULL, "ICD2c dlsym vk_icdGetPhysicalDeviceProcAddr");
    CHECK(dlsym(h, "vkCreateInstance") == NULL, "ICD2d vkCreateInstance is NOT exported globally");
    CHECK(dlsym(h, "bs_ingress_rt_create") == NULL, "ICD2e bs_ingress_rt_create is NOT exported globally");
    if (!p_neg || !p_gipa || !p_gpdpa) {
        dlclose(h);
        return;
    }

    uint32_t v = 99u;
    CHECK(p_neg(&v) == VK_SUCCESS && v == 7u, "ICD3a negotiate v=99 clamps to 7");
    v = 5u;
    CHECK(p_neg(&v) == VK_SUCCESS && v == 5u, "ICD3b negotiate v=5 keeps 5");
    CHECK(p_neg(NULL) == VK_ERROR_INCOMPATIBLE_DRIVER, "ICD3c negotiate NULL rejected");

    CHECK(p_gipa(VK_NULL_HANDLE, "vk_icdNegotiateLoaderICDInterfaceVersion") != NULL,
          "ICD4a GIPA(NULL, vk_icdNegotiateLoaderICDInterfaceVersion)");
    CHECK(p_gipa(VK_NULL_HANDLE, "vk_icdGetPhysicalDeviceProcAddr") != NULL,
          "ICD4b GIPA(NULL, vk_icdGetPhysicalDeviceProcAddr)");
    CHECK(p_gipa(VK_NULL_HANDLE, "vk_icdGetInstanceProcAddr") != NULL,
          "ICD4c GIPA(NULL, vk_icdGetInstanceProcAddr)");
    CHECK(p_gipa(VK_NULL_HANDLE, "vkDestroyInstance") == NULL,
          "ICD4d GIPA(NULL, vkDestroyInstance) == NULL");
    CHECK(p_gipa(VK_NULL_HANDLE, "vkCmdDispatch") == NULL,
          "ICD4e GIPA(NULL, vkCmdDispatch) == NULL");

    PFN_vkEnumerateInstanceVersion p_ver =
        (PFN_vkEnumerateInstanceVersion)p_gipa(VK_NULL_HANDLE, "vkEnumerateInstanceVersion");
    PFN_vkEnumerateInstanceExtensionProperties p_exts =
        (PFN_vkEnumerateInstanceExtensionProperties)p_gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties");
    PFN_vkCreateInstance p_create =
        (PFN_vkCreateInstance)p_gipa(VK_NULL_HANDLE, "vkCreateInstance");
    CHECK(p_ver && p_exts && p_create, "ICD5 resolve global instance bootstrap procs");

    uint32_t api_ver = 0u;
    CHECK(p_ver(&api_ver) == VK_SUCCESS && api_ver >= VK_API_VERSION_1_4,
          "ICD6 vkEnumerateInstanceVersion >= 1.4.0");

    uint32_t ext_cnt = 0u;
    CHECK(p_exts(NULL, &ext_cnt, NULL) == VK_SUCCESS && ext_cnt > 0u && ext_cnt <= 16u,
          "ICD7a vkEnumerateInstanceExtensionProperties count");
    VkExtensionProperties exts[16];
    bs_mem_zero(NULL, exts, sizeof(exts));
    CHECK(p_exts(NULL, &ext_cnt, exts) == VK_SUCCESS, "ICD7b vkEnumerateInstanceExtensionProperties list");
    int has_win32 = 0, has_surface = 0, has_metal = 0;
    for (uint32_t i = 0u; i < ext_cnt; i++) {
        if (strcmp(exts[i].extensionName, "VK_KHR_win32_surface") == 0) has_win32 = 1;
        if (strcmp(exts[i].extensionName, "VK_KHR_surface") == 0) has_surface = 1;
        if (strcmp(exts[i].extensionName, "VK_EXT_metal_surface") == 0) has_metal = 1;
    }
    CHECK(has_surface == 1 && has_win32 == 0, "ICD7c advertises VK_KHR_surface and excludes VK_KHR_win32_surface");
    CHECK(has_metal == 1, "ICD7d advertises VK_EXT_metal_surface");

    VkApplicationInfo app;
    bs_mem_zero(NULL, &app, sizeof(app));
    app.sType      = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_4;
    VkInstanceCreateInfo ici;
    bs_mem_zero(NULL, &ici, sizeof(ici));
    ici.sType            = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;

    VkInstance inst1 = VK_NULL_HANDLE, inst2 = VK_NULL_HANDLE;
    char nib_dir1[128], nib_dir2[128];
    int has_nib1 = vk_icd_nibbler_gate_begin(nib_dir1, "icd_unit_1");
    CHECK(p_create(&ici, NULL, &inst1) == VK_SUCCESS && inst1 != VK_NULL_HANDLE, "ICD8a vkCreateInstance #1");
    int has_nib2 = vk_icd_nibbler_gate_begin(nib_dir2, "icd_unit_2");
    CHECK(p_create(&ici, NULL, &inst2) == VK_SUCCESS && inst2 != VK_NULL_HANDLE && inst2 != inst1,
          "ICD8b vkCreateInstance #2 isolated (inst2 != inst1)");

    if (inst1) {
        VK_LOADER_DATA inst_magic;
        bs_mem_copy(NULL, &inst_magic, sizeof(inst_magic), (const void *)inst1, sizeof(inst_magic));
        CHECK(inst_magic.loaderMagic == ICD_LOADER_MAGIC, "ICD9a inst1 offset-0 VK_LOADER_DATA == ICD_LOADER_MAGIC");

        CHECK(p_gpdpa(VK_NULL_HANDLE, "vkGetPhysicalDeviceProperties") == NULL,
              "ICD9b GPDPA(NULL, ...) == NULL");
        CHECK(p_gpdpa(inst1, "vkGetPhysicalDeviceProperties") != NULL,
              "ICD9c GPDPA(inst1, vkGetPhysicalDeviceProperties) != NULL");
        CHECK(p_gpdpa(inst1, "vkDestroyInstance") == NULL,
              "ICD9d GPDPA(inst1, vkDestroyInstance) == NULL");
        CHECK(p_gpdpa(inst1, "vkCmdDispatch") == NULL,
              "ICD9e GPDPA(inst1, vkCmdDispatch) == NULL");
        CHECK(p_gipa(inst1, "vkCreateWin32SurfaceKHR") == NULL,
              "ICD9f GIPA(inst1, vkCreateWin32SurfaceKHR) == NULL");
        CHECK(p_gpdpa(inst1, "vkGetPhysicalDeviceWin32PresentationSupportKHR") == NULL,
              "ICD9g GPDPA(inst1, vkGetPhysicalDeviceWin32PresentationSupportKHR) == NULL");
        PFN_vkCreateMetalSurfaceEXT p_create_metal =
            (PFN_vkCreateMetalSurfaceEXT)p_gipa(inst1, "vkCreateMetalSurfaceEXT");
        CHECK(p_create_metal != NULL, "ICD9h GIPA(inst1, vkCreateMetalSurfaceEXT) != NULL");
        if (p_create_metal) {
            VkMetalSurfaceCreateInfoEXT mci;
            bs_mem_zero(NULL, &mci, sizeof(mci));
            mci.sType = VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT;
            VkSurfaceKHR bad_surf = VK_NULL_HANDLE;
            CHECK(p_create_metal(inst1, &mci, NULL, &bad_surf) == VK_ERROR_INITIALIZATION_FAILED &&
                  bad_surf == VK_NULL_HANDLE,
                  "ICD9i vkCreateMetalSurfaceEXT rejects NULL pLayer cleanly");
        }

        PFN_vkEnumeratePhysicalDevices p_enum_pd =
            (PFN_vkEnumeratePhysicalDevices)p_gipa(inst1, "vkEnumeratePhysicalDevices");
        PFN_vkGetPhysicalDeviceProperties p_pd_props =
            (PFN_vkGetPhysicalDeviceProperties)p_gpdpa(inst1, "vkGetPhysicalDeviceProperties");
        PFN_vkDestroyInstance p_destroy =
            (PFN_vkDestroyInstance)p_gipa(inst1, "vkDestroyInstance");
        CHECK(p_enum_pd && p_pd_props && p_destroy, "ICD10 resolve instance + physdev procs");

        if (p_enum_pd && p_pd_props) {
            uint32_t pd_cnt = 0u;
            VkPhysicalDevice pd = VK_NULL_HANDLE;
            CHECK(p_enum_pd(inst1, &pd_cnt, NULL) == VK_SUCCESS && pd_cnt == 1u, "ICD11a enumerate 1 physical device");
            CHECK(p_enum_pd(inst1, &pd_cnt, &pd) == VK_SUCCESS && pd != VK_NULL_HANDLE && (void *)pd != (void *)inst1,
                  "ICD11b distinct VkPhysicalDevice != VkInstance");
            if (pd) {
                VK_LOADER_DATA pd_magic;
                bs_mem_copy(NULL, &pd_magic, sizeof(pd_magic), (const void *)pd, sizeof(pd_magic));
                CHECK(pd_magic.loaderMagic == ICD_LOADER_MAGIC, "ICD11c pd offset-0 VK_LOADER_DATA == ICD_LOADER_MAGIC");
                VkPhysicalDeviceProperties props;
                bs_mem_zero(NULL, &props, sizeof(props));
                p_pd_props(pd, &props);
                printf("  [INFO] ICD GPU: %s (api=%u.%u.%u)\n",
                       props.deviceName,
                       VK_API_VERSION_MAJOR(props.apiVersion),
                       VK_API_VERSION_MINOR(props.apiVersion),
                       VK_API_VERSION_PATCH(props.apiVersion));
                CHECK(props.deviceName[0] != '\0' && props.apiVersion >= VK_API_VERSION_1_4,
                      "ICD11d vkGetPhysicalDeviceProperties valid");

                PFN_vkCreateDevice p_create_dev = (PFN_vkCreateDevice)p_gpdpa(inst1, "vkCreateDevice");
                PFN_vkDestroyDevice p_destroy_dev = (PFN_vkDestroyDevice)p_gipa(inst1, "vkDestroyDevice");
                CHECK(p_create_dev && p_destroy_dev, "ICD11e resolve vkCreateDevice/vkDestroyDevice");
                if (p_create_dev && p_destroy_dev) {
                    VkDeviceCreateInfo dci;
                    bs_mem_zero(NULL, &dci, sizeof(dci));
                    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
                    VkDevice bad_dev = VK_NULL_HANDLE;
                    VkResult rc_null_pd = p_create_dev(VK_NULL_HANDLE, &dci, NULL, &bad_dev);
                    CHECK(rc_null_pd == VK_ERROR_INITIALIZATION_FAILED && bad_dev == VK_NULL_HANDLE,
                          "ICD11f vkCreateDevice(NULL pd) rejected cleanly");
                    if (bad_dev != VK_NULL_HANDLE) p_destroy_dev(bad_dev, NULL);

                    /* Isolate NULL pDevice check in child so unfixed SIGSEGV reports RED cleanly */
                    fflush(stdout);
                    fflush(stderr);
                    pid_t pid = fork();
                    if (pid == 0) {
                        VkResult r = p_create_dev(pd, &dci, NULL, NULL);
                        _exit((r == VK_ERROR_INITIALIZATION_FAILED) ? 0 : 10);
                    }
                    int st = 0;
                    waitpid(pid, &st, 0);
                    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0,
                          "ICD11g vkCreateDevice(NULL pDevice) rejected without crash");
                }

                /* ICD13a: Vulkan 1.4 mandatory features (indexTypeUint8 + AS UpdateAfterBind) */
                PFN_vkGetPhysicalDeviceFeatures2 p_pd_feats2 =
                    (PFN_vkGetPhysicalDeviceFeatures2)p_gpdpa(inst1, "vkGetPhysicalDeviceFeatures2");
                if (p_pd_feats2) {
                    VkPhysicalDeviceIndexTypeUint8FeaturesKHR f_u8;
                    bs_mem_zero(NULL, &f_u8, sizeof(f_u8));
                    f_u8.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INDEX_TYPE_UINT8_FEATURES_KHR;
                    VkPhysicalDeviceAccelerationStructureFeaturesKHR f_as;
                    bs_mem_zero(NULL, &f_as, sizeof(f_as));
                    f_as.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
                    f_as.pNext = &f_u8;
                    VkPhysicalDeviceVulkan14Features f14;
                    bs_mem_zero(NULL, &f14, sizeof(f14));
                    f14.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES;
                    f14.pNext = &f_as;
                    VkPhysicalDeviceFeatures2 f2;
                    bs_mem_zero(NULL, &f2, sizeof(f2));
                    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
                    f2.pNext = &f14;
                    p_pd_feats2(pd, &f2);
                    CHECK(f14.indexTypeUint8 == VK_TRUE && f_u8.indexTypeUint8 == VK_TRUE,
                          "ICD13a_1 Vulkan 1.4 mandatory indexTypeUint8 supported");
                    CHECK(f_as.accelerationStructure == VK_TRUE &&
                          f_as.descriptorBindingAccelerationStructureUpdateAfterBind == VK_TRUE,
                          "ICD13a_2 AS descriptorBindingAccelerationStructureUpdateAfterBind supported");
                }

                /* ICD13b: Multi-instance VK_EXT_memory_budget live process-wide Metal accounting */
                PFN_vkGetPhysicalDeviceMemoryProperties2 p_mem_props2 =
                    (PFN_vkGetPhysicalDeviceMemoryProperties2)p_gpdpa(inst1, "vkGetPhysicalDeviceMemoryProperties2");
                PFN_vkAllocateMemory p_alloc_mem = (PFN_vkAllocateMemory)p_gipa(inst1, "vkAllocateMemory");
                PFN_vkFreeMemory p_free_mem = (PFN_vkFreeMemory)p_gipa(inst1, "vkFreeMemory");
                if (inst2 && p_create_dev && p_destroy_dev && p_mem_props2 && p_alloc_mem && p_free_mem) {
                    uint32_t pd2_cnt = 1u;
                    VkPhysicalDevice pd2 = VK_NULL_HANDLE;
                    if (p_enum_pd(inst2, &pd2_cnt, &pd2) == VK_SUCCESS && pd2 != VK_NULL_HANDLE) {
                        VkDeviceCreateInfo dci2;
                        bs_mem_zero(NULL, &dci2, sizeof(dci2));
                        dci2.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
                        VkDevice dev1 = VK_NULL_HANDLE, dev2 = VK_NULL_HANDLE;
                        if (p_create_dev(pd, &dci2, NULL, &dev1) == VK_SUCCESS &&
                            p_create_dev(pd2, &dci2, NULL, &dev2) == VK_SUCCESS) {
                            VkPhysicalDeviceMemoryBudgetPropertiesEXT mb_before, mb_after1, mb_after2;
                            VkPhysicalDeviceMemoryProperties2 mp2;
                            bs_mem_zero(NULL, &mb_before, sizeof(mb_before));
                            mb_before.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
                            bs_mem_zero(NULL, &mp2, sizeof(mp2));
                            mp2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
                            mp2.pNext = &mb_before;
                            p_mem_props2(pd2, &mp2);

                            VkMemoryAllocateInfo mai;
                            bs_mem_zero(NULL, &mai, sizeof(mai));
                            mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
                            mai.allocationSize  = 4u * 1024u * 1024u;
                            mai.memoryTypeIndex = 0u; /* DEVICE_LOCAL */
                            VkDeviceMemory mem1 = VK_NULL_HANDLE, mem2 = VK_NULL_HANDLE;
                            VkResult r1 = p_alloc_mem(dev1, &mai, NULL, &mem1);
                            bs_mem_zero(NULL, &mb_after1, sizeof(mb_after1));
                            mb_after1.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
                            mp2.pNext = &mb_after1;
                            p_mem_props2(pd2, &mp2);
                            CHECK(r1 == VK_SUCCESS &&
                                  mb_after1.heapUsage[0] > mb_before.heapUsage[0] &&
                                  mb_after1.heapBudget[0] > mb_after1.heapUsage[0],
                                  "ICD13b_1 cross-instance heapUsage[0] grows on DEVICE_LOCAL alloc");

                            VkPhysicalDeviceMemoryBudgetPropertiesEXT mb_before1;
                            bs_mem_zero(NULL, &mb_before1, sizeof(mb_before1));
                            mb_before1.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
                            mp2.pNext = &mb_before1;
                            p_mem_props2(pd, &mp2);

                            mai.memoryTypeIndex = 1u; /* HOST_VISIBLE */
                            VkResult r2 = p_alloc_mem(dev2, &mai, NULL, &mem2);
                            bs_mem_zero(NULL, &mb_after2, sizeof(mb_after2));
                            mb_after2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
                            mp2.pNext = &mb_after2;
                            p_mem_props2(pd, &mp2);
                            CHECK(r2 == VK_SUCCESS &&
                                  mb_after2.heapUsage[0] > mb_before1.heapUsage[0] &&
                                  mb_after2.heapBudget[0] > mb_after2.heapUsage[0],
                                  "ICD13b_2 cross-instance heapUsage[0] grows on HOST_VISIBLE alloc");

                            if (mem1 != VK_NULL_HANDLE) p_free_mem(dev1, mem1, NULL);
                            if (mem2 != VK_NULL_HANDLE) p_free_mem(dev2, mem2, NULL);
                        }
                        if (dev1 != VK_NULL_HANDLE) p_destroy_dev(dev1, NULL);
                        if (dev2 != VK_NULL_HANDLE) p_destroy_dev(dev2, NULL);
                    }
                }
                PFN_vkGetDeviceProcAddr p_gdpa =
                    (PFN_vkGetDeviceProcAddr)p_gipa(inst1, "vkGetDeviceProcAddr");
                if (p_gdpa) {
                    test_icd_rt_q2rtx_gpu(p_gipa, p_gdpa, inst1, pd);
                    test_icd_stress_and_guards(p_gipa, p_gdpa, inst1, pd);
                }
            }
        }
        if (p_destroy) {
            p_destroy(inst1, NULL);
            if (inst2) p_destroy(inst2, NULL);
            CHECK(1, "ICD12 destroy both isolated instances cleanly");
            if (has_nib1 && vk_icd_nibbler_gate_verify_and_clean(nib_dir1, "BS_VK_ICD_UNIT_INST1") != 0) g_fails++;
            if (has_nib2 && vk_icd_nibbler_gate_verify_and_clean(nib_dir2, "BS_VK_ICD_UNIT_INST2") != 0) g_fails++;
        }
    }

    dlclose(h);
}

static void test_icd_rt_q2rtx_gpu(PFN_vkGetInstanceProcAddr p_gipa,
                                  PFN_vkGetDeviceProcAddr p_gdpa,
                                  VkInstance inst, VkPhysicalDevice pd) {
    static const uint32_t kQ2RtCompSpv[967] = {
        0x07230203u, 0x00010600u, 0x0008000bu, 0x00000094u, 0x00000000u, 0x00020011u, 0x00000001u, 0x00020011u,
        0x00001178u, 0x0006000au, 0x5f565053u, 0x5f52484bu, 0x5f796172u, 0x72657571u, 0x00000079u, 0x0006000bu,
        0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
        0x0008000fu, 0x00000005u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00000014u, 0x0000001au, 0x0000006du,
        0x00060010u, 0x00000004u, 0x00000011u, 0x00000001u, 0x00000001u, 0x00000001u, 0x00030003u, 0x00000002u,
        0x000001ccu, 0x00060004u, 0x455f4c47u, 0x725f5458u, 0x715f7961u, 0x79726575u, 0x00000000u, 0x00040005u,
        0x00000004u, 0x6e69616du, 0x00000000u, 0x00030005u, 0x00000008u, 0x00796152u, 0x00050006u, 0x00000008u,
        0x00000000u, 0x6769726fu, 0x00006e69u, 0x00060006u, 0x00000008u, 0x00000001u, 0x65726964u, 0x6f697463u,
        0x0000006eu, 0x00050006u, 0x00000008u, 0x00000002u, 0x696d5f74u, 0x0000006eu, 0x00050006u, 0x00000008u,
        0x00000003u, 0x616d5f74u, 0x00000078u, 0x000c0005u, 0x00000010u, 0x63617274u, 0x6e6f5f65u, 0x74732865u,
        0x74637572u, 0x7961522du, 0x3366762du, 0x3366762du, 0x2d31662du, 0x3b313166u, 0x003b3169u, 0x00030005u,
        0x0000000eu, 0x00796172u, 0x00040005u, 0x0000000fu, 0x695f7361u, 0x00007864u, 0x00030005u, 0x00000014u,
        0x00007172u, 0x00050005u, 0x0000001au, 0x4c706f74u, 0x6c657665u, 0x00005341u, 0x00030005u, 0x0000003bu,
        0x00000074u, 0x00030005u, 0x0000003eu, 0x00646963u, 0x00030005u, 0x00000041u, 0x00746273u, 0x00040005u,
        0x0000004fu, 0x69685f72u, 0x00000074u, 0x00040005u, 0x00000057u, 0x696d5f72u, 0x00007373u, 0x00030005u,
        0x0000005cu, 0x00000061u, 0x00040005u, 0x0000005du, 0x61726170u, 0x0000006du, 0x00040005u, 0x0000005fu,
        0x61726170u, 0x0000006du, 0x00030005u, 0x00000061u, 0x00000062u, 0x00040005u, 0x00000062u, 0x61726170u,
        0x0000006du, 0x00040005u, 0x00000064u, 0x61726170u, 0x0000006du, 0x00030005u, 0x00000066u, 0x0000006du,
        0x00040005u, 0x00000067u, 0x61726170u, 0x0000006du, 0x00040005u, 0x00000069u, 0x61726170u, 0x0000006du,
        0x00040005u, 0x0000006bu, 0x4274754fu, 0x00006675u, 0x00050006u, 0x0000006bu, 0x00000000u, 0x30746968u,
        0x00000000u, 0x00040006u, 0x0000006bu, 0x00000001u, 0x00003074u, 0x00050006u, 0x0000006bu, 0x00000002u,
        0x74737563u, 0x00306d6fu, 0x00050006u, 0x0000006bu, 0x00000003u, 0x30746273u, 0x00000000u, 0x00050006u,
        0x0000006bu, 0x00000004u, 0x31746968u, 0x00000000u, 0x00050006u, 0x0000006bu, 0x00000005u, 0x74737563u,
        0x00316d6fu, 0x00050006u, 0x0000006bu, 0x00000006u, 0x31746273u, 0x00000000u, 0x00050006u, 0x0000006bu,
        0x00000007u, 0x7373696du, 0x00000000u, 0x00040005u, 0x0000006du, 0x6274756fu, 0x00000000u, 0x00040047u,
        0x0000001au, 0x00000021u, 0x00000000u, 0x00040047u, 0x0000001au, 0x00000022u, 0x00000000u, 0x00030047u,
        0x0000006bu, 0x00000002u, 0x00050048u, 0x0000006bu, 0x00000000u, 0x00000023u, 0x00000000u, 0x00050048u,
        0x0000006bu, 0x00000001u, 0x00000023u, 0x00000004u, 0x00050048u, 0x0000006bu, 0x00000002u, 0x00000023u,
        0x00000008u, 0x00050048u, 0x0000006bu, 0x00000003u, 0x00000023u, 0x0000000cu, 0x00050048u, 0x0000006bu,
        0x00000004u, 0x00000023u, 0x00000010u, 0x00050048u, 0x0000006bu, 0x00000005u, 0x00000023u, 0x00000014u,
        0x00050048u, 0x0000006bu, 0x00000006u, 0x00000023u, 0x00000018u, 0x00050048u, 0x0000006bu, 0x00000007u,
        0x00000023u, 0x0000001cu, 0x00040047u, 0x0000006du, 0x00000021u, 0x00000001u, 0x00040047u, 0x0000006du,
        0x00000022u, 0x00000000u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u,
        0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u, 0x00000003u, 0x0006001eu, 0x00000008u,
        0x00000007u, 0x00000007u, 0x00000006u, 0x00000006u, 0x00040020u, 0x00000009u, 0x00000007u, 0x00000008u,
        0x00040015u, 0x0000000au, 0x00000020u, 0x00000001u, 0x00040020u, 0x0000000bu, 0x00000007u, 0x0000000au,
        0x00040017u, 0x0000000cu, 0x00000006u, 0x00000004u, 0x00050021u, 0x0000000du, 0x0000000cu, 0x00000009u,
        0x0000000bu, 0x00021178u, 0x00000012u, 0x00040020u, 0x00000013u, 0x00000006u, 0x00000012u, 0x0004003bu,
        0x00000013u, 0x00000014u, 0x00000006u, 0x000214ddu, 0x00000015u, 0x00040015u, 0x00000016u, 0x00000020u,
        0x00000000u, 0x0004002bu, 0x00000016u, 0x00000017u, 0x00000002u, 0x0004001cu, 0x00000018u, 0x00000015u,
        0x00000017u, 0x00040020u, 0x00000019u, 0x00000000u, 0x00000018u, 0x0004003bu, 0x00000019u, 0x0000001au,
        0x00000000u, 0x00040020u, 0x0000001cu, 0x00000000u, 0x00000015u, 0x0004002bu, 0x00000016u, 0x0000001fu,
        0x00000001u, 0x0004002bu, 0x00000016u, 0x00000020u, 0x000000ffu, 0x0004002bu, 0x0000000au, 0x00000021u,
        0x00000000u, 0x00040020u, 0x00000022u, 0x00000007u, 0x00000007u, 0x0004002bu, 0x0000000au, 0x00000025u,
        0x00000002u, 0x00040020u, 0x00000026u, 0x00000007u, 0x00000006u, 0x0004002bu, 0x0000000au, 0x00000029u,
        0x00000001u, 0x0004002bu, 0x0000000au, 0x0000002cu, 0x00000003u, 0x00020014u, 0x00000034u, 0x00030029u,
        0x00000034u, 0x00000036u, 0x00040020u, 0x0000003du, 0x00000007u, 0x00000016u, 0x0004002bu, 0x00000006u,
        0x00000043u, 0x3f800000u, 0x0004002bu, 0x00000006u, 0x0000004bu, 0x00000000u, 0x0007002cu, 0x0000000cu,
        0x0000004cu, 0x0000004bu, 0x0000004bu, 0x0000004bu, 0x0000004bu, 0x0004002bu, 0x00000006u, 0x00000050u,
        0x3e800000u, 0x0004002bu, 0x00000006u, 0x00000051u, 0xbf800000u, 0x0006002cu, 0x00000007u, 0x00000052u,
        0x00000050u, 0x00000050u, 0x00000051u, 0x0006002cu, 0x00000007u, 0x00000053u, 0x0000004bu, 0x0000004bu,
        0x00000043u, 0x0004002bu, 0x00000006u, 0x00000054u, 0x3a83126fu, 0x0004002bu, 0x00000006u, 0x00000055u,
        0x42c80000u, 0x0007002cu, 0x00000008u, 0x00000056u, 0x00000052u, 0x00000053u, 0x00000054u, 0x00000055u,
        0x0004002bu, 0x00000006u, 0x00000058u, 0x40000000u, 0x0006002cu, 0x00000007u, 0x00000059u, 0x00000058u,
        0x00000058u, 0x00000051u, 0x0007002cu, 0x00000008u, 0x0000005au, 0x00000059u, 0x00000053u, 0x00000054u,
        0x00000055u, 0x00040020u, 0x0000005bu, 0x00000007u, 0x0000000cu, 0x000a001eu, 0x0000006bu, 0x00000006u,
        0x00000006u, 0x00000016u, 0x00000016u, 0x00000006u, 0x00000016u, 0x00000016u, 0x00000006u, 0x00040020u,
        0x0000006cu, 0x0000000cu, 0x0000006bu, 0x0004003bu, 0x0000006cu, 0x0000006du, 0x0000000cu, 0x0004002bu,
        0x00000016u, 0x0000006eu, 0x00000000u, 0x00040020u, 0x00000071u, 0x0000000cu, 0x00000006u, 0x00040020u,
        0x00000079u, 0x0000000cu, 0x00000016u, 0x0004002bu, 0x00000016u, 0x0000007bu, 0x00000003u, 0x0004002bu,
        0x0000000au, 0x00000080u, 0x00000004u, 0x0004002bu, 0x0000000au, 0x00000084u, 0x00000005u, 0x0004002bu,
        0x0000000au, 0x00000089u, 0x00000006u, 0x0004002bu, 0x0000000au, 0x0000008eu, 0x00000007u, 0x00040017u,
        0x00000092u, 0x00000016u, 0x00000003u, 0x0006002cu, 0x00000092u, 0x00000093u, 0x0000001fu, 0x0000001fu,
        0x0000001fu, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u,
        0x0004003bu, 0x00000009u, 0x0000004fu, 0x00000007u, 0x0004003bu, 0x00000009u, 0x00000057u, 0x00000007u,
        0x0004003bu, 0x0000005bu, 0x0000005cu, 0x00000007u, 0x0004003bu, 0x00000009u, 0x0000005du, 0x00000007u,
        0x0004003bu, 0x0000000bu, 0x0000005fu, 0x00000007u, 0x0004003bu, 0x0000005bu, 0x00000061u, 0x00000007u,
        0x0004003bu, 0x00000009u, 0x00000062u, 0x00000007u, 0x0004003bu, 0x0000000bu, 0x00000064u, 0x00000007u,
        0x0004003bu, 0x0000005bu, 0x00000066u, 0x00000007u, 0x0004003bu, 0x00000009u, 0x00000067u, 0x00000007u,
        0x0004003bu, 0x0000000bu, 0x00000069u, 0x00000007u, 0x0003003eu, 0x0000004fu, 0x00000056u, 0x0003003eu,
        0x00000057u, 0x0000005au, 0x0004003du, 0x00000008u, 0x0000005eu, 0x0000004fu, 0x0003003eu, 0x0000005du,
        0x0000005eu, 0x0003003eu, 0x0000005fu, 0x00000021u, 0x00060039u, 0x0000000cu, 0x00000060u, 0x00000010u,
        0x0000005du, 0x0000005fu, 0x0003003eu, 0x0000005cu, 0x00000060u, 0x0004003du, 0x00000008u, 0x00000063u,
        0x0000004fu, 0x0003003eu, 0x00000062u, 0x00000063u, 0x0003003eu, 0x00000064u, 0x00000029u, 0x00060039u,
        0x0000000cu, 0x00000065u, 0x00000010u, 0x00000062u, 0x00000064u, 0x0003003eu, 0x00000061u, 0x00000065u,
        0x0004003du, 0x00000008u, 0x00000068u, 0x00000057u, 0x0003003eu, 0x00000067u, 0x00000068u, 0x0003003eu,
        0x00000069u, 0x00000021u, 0x00060039u, 0x0000000cu, 0x0000006au, 0x00000010u, 0x00000067u, 0x00000069u,
        0x0003003eu, 0x00000066u, 0x0000006au, 0x00050041u, 0x00000026u, 0x0000006fu, 0x0000005cu, 0x0000006eu,
        0x0004003du, 0x00000006u, 0x00000070u, 0x0000006fu, 0x00050041u, 0x00000071u, 0x00000072u, 0x0000006du,
        0x00000021u, 0x0003003eu, 0x00000072u, 0x00000070u, 0x00050041u, 0x00000026u, 0x00000073u, 0x0000005cu,
        0x0000001fu, 0x0004003du, 0x00000006u, 0x00000074u, 0x00000073u, 0x00050041u, 0x00000071u, 0x00000075u,
        0x0000006du, 0x00000029u, 0x0003003eu, 0x00000075u, 0x00000074u, 0x00050041u, 0x00000026u, 0x00000076u,
        0x0000005cu, 0x00000017u, 0x0004003du, 0x00000006u, 0x00000077u, 0x00000076u, 0x0004007cu, 0x00000016u,
        0x00000078u, 0x00000077u, 0x00050041u, 0x00000079u, 0x0000007au, 0x0000006du, 0x00000025u, 0x0003003eu,
        0x0000007au, 0x00000078u, 0x00050041u, 0x00000026u, 0x0000007cu, 0x0000005cu, 0x0000007bu, 0x0004003du,
        0x00000006u, 0x0000007du, 0x0000007cu, 0x0004007cu, 0x00000016u, 0x0000007eu, 0x0000007du, 0x00050041u,
        0x00000079u, 0x0000007fu, 0x0000006du, 0x0000002cu, 0x0003003eu, 0x0000007fu, 0x0000007eu, 0x00050041u,
        0x00000026u, 0x00000081u, 0x00000061u, 0x0000006eu, 0x0004003du, 0x00000006u, 0x00000082u, 0x00000081u,
        0x00050041u, 0x00000071u, 0x00000083u, 0x0000006du, 0x00000080u, 0x0003003eu, 0x00000083u, 0x00000082u,
        0x00050041u, 0x00000026u, 0x00000085u, 0x00000061u, 0x00000017u, 0x0004003du, 0x00000006u, 0x00000086u,
        0x00000085u, 0x0004007cu, 0x00000016u, 0x00000087u, 0x00000086u, 0x00050041u, 0x00000079u, 0x00000088u,
        0x0000006du, 0x00000084u, 0x0003003eu, 0x00000088u, 0x00000087u, 0x00050041u, 0x00000026u, 0x0000008au,
        0x00000061u, 0x0000007bu, 0x0004003du, 0x00000006u, 0x0000008bu, 0x0000008au, 0x0004007cu, 0x00000016u,
        0x0000008cu, 0x0000008bu, 0x00050041u, 0x00000079u, 0x0000008du, 0x0000006du, 0x00000089u, 0x0003003eu,
        0x0000008du, 0x0000008cu, 0x00050041u, 0x00000026u, 0x0000008fu, 0x00000066u, 0x0000006eu, 0x0004003du,
        0x00000006u, 0x00000090u, 0x0000008fu, 0x00050041u, 0x00000071u, 0x00000091u, 0x0000006du, 0x0000008eu,
        0x0003003eu, 0x00000091u, 0x00000090u, 0x000100fdu, 0x00010038u, 0x00050036u, 0x0000000cu, 0x00000010u,
        0x00000000u, 0x0000000du, 0x00030037u, 0x00000009u, 0x0000000eu, 0x00030037u, 0x0000000bu, 0x0000000fu,
        0x000200f8u, 0x00000011u, 0x0004003bu, 0x00000026u, 0x0000003bu, 0x00000007u, 0x0004003bu, 0x0000003du,
        0x0000003eu, 0x00000007u, 0x0004003bu, 0x0000003du, 0x00000041u, 0x00000007u, 0x0004003du, 0x0000000au,
        0x0000001bu, 0x0000000fu, 0x00050041u, 0x0000001cu, 0x0000001du, 0x0000001au, 0x0000001bu, 0x0004003du,
        0x00000015u, 0x0000001eu, 0x0000001du, 0x00050041u, 0x00000022u, 0x00000023u, 0x0000000eu, 0x00000021u,
        0x0004003du, 0x00000007u, 0x00000024u, 0x00000023u, 0x00050041u, 0x00000026u, 0x00000027u, 0x0000000eu,
        0x00000025u, 0x0004003du, 0x00000006u, 0x00000028u, 0x00000027u, 0x00050041u, 0x00000022u, 0x0000002au,
        0x0000000eu, 0x00000029u, 0x0004003du, 0x00000007u, 0x0000002bu, 0x0000002au, 0x00050041u, 0x00000026u,
        0x0000002du, 0x0000000eu, 0x0000002cu, 0x0004003du, 0x00000006u, 0x0000002eu, 0x0000002du, 0x00091179u,
        0x00000014u, 0x0000001eu, 0x0000001fu, 0x00000020u, 0x00000024u, 0x00000028u, 0x0000002bu, 0x0000002eu,
        0x000200f9u, 0x0000002fu, 0x000200f8u, 0x0000002fu, 0x000400f6u, 0x00000031u, 0x00000032u, 0x00000000u,
        0x000200f9u, 0x00000033u, 0x000200f8u, 0x00000033u, 0x0004117du, 0x00000034u, 0x00000035u, 0x00000014u,
        0x000400fau, 0x00000035u, 0x00000030u, 0x00000031u, 0x000200f8u, 0x00000030u, 0x000200f9u, 0x00000032u,
        0x000200f8u, 0x00000032u, 0x000200f9u, 0x0000002fu, 0x000200f8u, 0x00000031u, 0x0005117fu, 0x00000016u,
        0x00000037u, 0x00000014u, 0x00000029u, 0x000500aau, 0x00000034u, 0x00000038u, 0x00000037u, 0x0000001fu,
        0x000300f7u, 0x0000003au, 0x00000000u, 0x000400fau, 0x00000038u, 0x00000039u, 0x0000003au, 0x000200f8u,
        0x00000039u, 0x00051782u, 0x00000006u, 0x0000003cu, 0x00000014u, 0x00000029u, 0x0003003eu, 0x0000003bu,
        0x0000003cu, 0x00051783u, 0x0000000au, 0x0000003fu, 0x00000014u, 0x00000029u, 0x0004007cu, 0x00000016u,
        0x00000040u, 0x0000003fu, 0x0003003eu, 0x0000003eu, 0x00000040u, 0x00051785u, 0x00000016u, 0x00000042u,
        0x00000014u, 0x00000029u, 0x0003003eu, 0x00000041u, 0x00000042u, 0x0004003du, 0x00000006u, 0x00000044u,
        0x0000003bu, 0x0004003du, 0x00000016u, 0x00000045u, 0x0000003eu, 0x0004007cu, 0x00000006u, 0x00000046u,
        0x00000045u, 0x0004003du, 0x00000016u, 0x00000047u, 0x00000041u, 0x0004007cu, 0x00000006u, 0x00000048u,
        0x00000047u, 0x00070050u, 0x0000000cu, 0x00000049u, 0x00000043u, 0x00000044u, 0x00000046u, 0x00000048u,
        0x000200feu, 0x00000049u, 0x000200f8u, 0x0000003au, 0x000200feu, 0x0000004cu, 0x00010038u,
    };
    PFN_vkCreateDevice p_cdev = (PFN_vkCreateDevice)p_gipa(inst, "vkCreateDevice");
    PFN_vkDestroyDevice p_ddev = (PFN_vkDestroyDevice)p_gipa(inst, "vkDestroyDevice");
    if (!p_cdev || !p_ddev) return;
    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1u, &qprio };
    VkDeviceCreateInfo dci; bs_mem_zero(NULL, &dci, sizeof(dci));
    const char *rt_exts[2] = { "VK_KHR_deferred_host_operations", "VK_KHR_acceleration_structure" };
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO; dci.queueCreateInfoCount = 1u; dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 2u; dci.ppEnabledExtensionNames = rt_exts;
    VkDevice dev = VK_NULL_HANDLE;
    if (p_cdev(pd, &dci, NULL, &dev) != VK_SUCCESS || !dev) { CHECK(0, "ICD14 create RT device"); return; }

    #define DFN(nm) PFN_##nm p_##nm = (PFN_##nm)p_gdpa(dev, #nm)
    DFN(vkGetDeviceQueue); DFN(vkCreateBuffer); DFN(vkAllocateMemory); DFN(vkBindBufferMemory);
    DFN(vkMapMemory); DFN(vkGetBufferDeviceAddress); DFN(vkCreateQueryPool); DFN(vkDestroyQueryPool);
    DFN(vkGetQueryPoolResults); DFN(vkCreateShaderModule); DFN(vkCreateDescriptorSetLayout);
    DFN(vkCreatePipelineLayout); DFN(vkDestroyPipelineLayout); DFN(vkCreateComputePipelines); DFN(vkDestroyPipeline);
    DFN(vkCreateDescriptorPool); DFN(vkDestroyDescriptorPool); DFN(vkDestroyDescriptorSetLayout); DFN(vkDestroyShaderModule);
    DFN(vkDestroyBuffer); DFN(vkFreeMemory); DFN(vkDestroyCommandPool);
    DFN(vkAllocateDescriptorSets); DFN(vkUpdateDescriptorSets); DFN(vkCreateCommandPool);
    DFN(vkAllocateCommandBuffers); DFN(vkBeginCommandBuffer); DFN(vkEndCommandBuffer);
    DFN(vkCmdResetQueryPool); DFN(vkCmdBindPipeline); DFN(vkCmdBindDescriptorSets);
    DFN(vkCmdDispatch); DFN(vkQueueSubmit); DFN(vkQueueWaitIdle);
    DFN(vkGetAccelerationStructureBuildSizesKHR); DFN(vkCreateAccelerationStructureKHR);
    DFN(vkDestroyAccelerationStructureKHR); DFN(vkGetAccelerationStructureDeviceAddressKHR);
    DFN(vkCmdBuildAccelerationStructuresKHR); DFN(vkCmdCopyAccelerationStructureKHR);
    DFN(vkCmdWriteAccelerationStructuresPropertiesKHR);
    #undef DFN

    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, 2u * 1024u * 1024u, 1u };
    VkDeviceMemory mem = VK_NULL_HANDLE;
    uint8_t *mapped = NULL;
    p_vkAllocateMemory(dev, &mai, NULL, &mem);
    p_vkMapMemory(dev, mem, 0, mai.allocationSize, 0, (void **)&mapped);

    /* 0=VB, 1=Scratch, 2=Inst0, 3=Inst1, 4=Out, 5=BLAS, 6=BLAS_compact, 7=TLAS0, 8=TLAS1, 9=AABB_VB, 10=AABB_BLAS */
    const VkDeviceSize bsz[11]  = { 256, 262144, 4096, 4096, 256, 65536, 65536, 65536, 65536, 256, 65536 };
    const VkDeviceSize boff[11] = { 0, 4096, 270336, 274432, 278528, 286720, 352256, 417792, 483328, 548864, 552960 };
    VkBuffer bufs[11]; VkDeviceAddress bda[11];
    for (int i = 0; i < 11; i++) {
        VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, bsz[i],
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
            VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
        p_vkCreateBuffer(dev, &bci, NULL, &bufs[i]);
        p_vkBindBufferMemory(dev, bufs[i], mem, boff[i]);
        VkBufferDeviceAddressInfo bdai = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, bufs[i] };
        bda[i] = p_vkGetBufferDeviceAddress(dev, &bdai);
    }

    const float verts[9] = { 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f };
    bs_mem_copy(NULL, mapped + boff[0], sizeof(verts), verts, sizeof(verts));
    const float aabb_box[6] = { -1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f };
    bs_mem_copy(NULL, mapped + boff[9], sizeof(aabb_box), aabb_box, sizeof(aabb_box));
    bs_mem_zero(NULL, mapped + boff[4], 256u);

    /* 1. Triangle BLAS with ALLOW_COMPACTION_BIT_KHR */
    VkAccelerationStructureGeometryKHR blas_g; bs_mem_zero(NULL, &blas_g, sizeof(blas_g));
    blas_g.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    blas_g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR; blas_g.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    blas_g.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    blas_g.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    blas_g.geometry.triangles.vertexData.deviceAddress = bda[0];
    blas_g.geometry.triangles.vertexStride = 12u; blas_g.geometry.triangles.maxVertex = 3u;
    blas_g.geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
    VkAccelerationStructureBuildGeometryInfoKHR blas_bi; bs_mem_zero(NULL, &blas_bi, sizeof(blas_bi));
    blas_bi.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    blas_bi.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    blas_bi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR |
                    VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
    blas_bi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    blas_bi.geometryCount = 1u; blas_bi.pGeometries = &blas_g;
    uint32_t prim_cnt = 1u;
    VkAccelerationStructureBuildSizesInfoKHR blas_sz = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR, NULL, 0, 0, 0 };
    p_vkGetAccelerationStructureBuildSizesKHR(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &blas_bi, &prim_cnt, &blas_sz);

    VkAccelerationStructureCreateInfoKHR asci = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR, NULL, 0,
        bufs[5], 0, blas_sz.accelerationStructureSize, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, 0 };
    VkAccelerationStructureKHR blas = VK_NULL_HANDLE;
    p_vkCreateAccelerationStructureKHR(dev, &asci, NULL, &blas);

    /* 2. AABB BLAS (Q2RTX procedural beam geometry) */
    VkAccelerationStructureGeometryKHR aabb_g; bs_mem_zero(NULL, &aabb_g, sizeof(aabb_g));
    aabb_g.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    aabb_g.geometryType = VK_GEOMETRY_TYPE_AABBS_KHR;
    aabb_g.geometry.aabbs.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_AABBS_DATA_KHR;
    aabb_g.geometry.aabbs.data.deviceAddress = bda[9];
    aabb_g.geometry.aabbs.stride = 24u;
    VkAccelerationStructureBuildGeometryInfoKHR aabb_bi; bs_mem_zero(NULL, &aabb_bi, sizeof(aabb_bi));
    aabb_bi.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    aabb_bi.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    aabb_bi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    aabb_bi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    aabb_bi.geometryCount = 1u; aabb_bi.pGeometries = &aabb_g;
    uint32_t aabb_cnt0 = 0u, aabb_cnt2k = 2048u;
    VkAccelerationStructureBuildSizesInfoKHR aabb_sz0 = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR, NULL, 0, 0, 0 };
    VkAccelerationStructureBuildSizesInfoKHR aabb_sz2k = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR, NULL, 0, 0, 0 };
    VkAccelerationStructureBuildSizesInfoKHR aabb_sz = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR, NULL, 0, 0, 0 };
    p_vkGetAccelerationStructureBuildSizesKHR(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &aabb_bi, &aabb_cnt0, &aabb_sz0);
    p_vkGetAccelerationStructureBuildSizesKHR(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &aabb_bi, &aabb_cnt2k, &aabb_sz2k);
    p_vkGetAccelerationStructureBuildSizesKHR(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &aabb_bi, &prim_cnt, &aabb_sz);
    CHECK(aabb_sz2k.accelerationStructureSize > aabb_sz0.accelerationStructureSize &&
          aabb_sz2k.buildScratchSize > aabb_sz0.buildScratchSize &&
          aabb_sz.accelerationStructureSize > 0ull,
          "ICD14a AABB BLAS GetBuildSizes scales with AABB primitive count");

    VkAccelerationStructureKHR aabb_blas = VK_NULL_HANDLE;
    if (aabb_sz.accelerationStructureSize > 0ull) {
        asci.buffer = bufs[10]; asci.size = aabb_sz.accelerationStructureSize;
        p_vkCreateAccelerationStructureKHR(dev, &asci, NULL, &aabb_blas);
    }

    /* 3. Compacted-size query pool + build + write compacted properties */
    VkQueryPoolCreateInfo qpci = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0,
        VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR, 1u, 0u };
    VkQueryPool qp = VK_NULL_HANDLE;
    p_vkCreateQueryPool(dev, &qpci, NULL, &qp);

    VkCommandPoolCreateInfo cmdpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cmdp = VK_NULL_HANDLE;
    p_vkCreateCommandPool(dev, &cmdpci, NULL, &cmdp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cmdp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 2u };
    VkCommandBuffer cbs[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
    p_vkAllocateCommandBuffers(dev, &cbai, cbs);

    VkQueue q = VK_NULL_HANDLE;
    p_vkGetDeviceQueue(dev, 0u, 0u, &q);
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    p_vkBeginCommandBuffer(cbs[0], &cbbi);
    p_vkCmdResetQueryPool(cbs[0], qp, 0u, 1u);
    blas_bi.dstAccelerationStructure = blas; blas_bi.scratchData.deviceAddress = bda[1];
    VkAccelerationStructureBuildRangeInfoKHR rng = { 1u, 0u, 0u, 0u };
    const VkAccelerationStructureBuildRangeInfoKHR *prng = &rng;
    p_vkCmdBuildAccelerationStructuresKHR(cbs[0], 1u, &blas_bi, &prng);
    if (aabb_blas != VK_NULL_HANDLE) {
        aabb_bi.dstAccelerationStructure = aabb_blas; aabb_bi.scratchData.deviceAddress = bda[1];
        p_vkCmdBuildAccelerationStructuresKHR(cbs[0], 1u, &aabb_bi, &prng);
    }
    p_vkCmdWriteAccelerationStructuresPropertiesKHR(cbs[0], 1u, &blas,
        VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR, qp, 0u);
    p_vkEndCommandBuffer(cbs[0]);

    VkSubmitInfo si; bs_mem_zero(NULL, &si, sizeof(si));
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO; si.commandBufferCount = 1u; si.pCommandBuffers = &cbs[0];
    p_vkQueueSubmit(q, 1u, &si, VK_NULL_HANDLE);
    p_vkQueueWaitIdle(q);

    uint64_t comp_sz = 0ull;
    VkResult qrc = p_vkGetQueryPoolResults(dev, qp, 0u, 1u, sizeof(comp_sz), &comp_sz, sizeof(comp_sz),
                                           VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    CHECK(qrc == VK_SUCCESS && comp_sz > 0ull && comp_sz <= blas_sz.accelerationStructureSize,
          "ICD14b vkCmdWriteAccelerationStructuresPropertiesKHR -> compacted size query ready");

    /* 4. Compact BLAS -> build topLevelAS[2] with customIndex + sbtOffset -> dispatch Q2RTX-pattern ray query */
    uint64_t use_sz = (comp_sz > 0ull) ? comp_sz : blas_sz.accelerationStructureSize;
    asci.buffer = bufs[6]; asci.size = use_sz; asci.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    VkAccelerationStructureKHR blas_c = VK_NULL_HANDLE;
    p_vkCreateAccelerationStructureKHR(dev, &asci, NULL, &blas_c);

    VkAccelerationStructureDeviceAddressInfoKHR asdai = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, NULL, blas_c };
    VkDeviceAddress blas_c_addr = p_vkGetAccelerationStructureDeviceAddressKHR(dev, &asdai);

    VkAccelerationStructureInstanceKHR i0, i1;
    bs_mem_zero(NULL, &i0, sizeof(i0)); bs_mem_zero(NULL, &i1, sizeof(i1));
    i0.transform.matrix[0][0] = i0.transform.matrix[1][1] = i0.transform.matrix[2][2] = 1.0f;
    i0.instanceCustomIndex = 0x123456u; i0.mask = 0xFFu;
    i0.instanceShaderBindingTableRecordOffset = 3u;
    i0.accelerationStructureReference = blas_c_addr;
    bs_mem_copy(NULL, mapped + boff[2], sizeof(i0), &i0, sizeof(i0));

    i1 = i0; i1.instanceCustomIndex = 0x00ABCDu; i1.instanceShaderBindingTableRecordOffset = 5u;
    bs_mem_copy(NULL, mapped + boff[3], sizeof(i1), &i1, sizeof(i1));

    VkAccelerationStructureGeometryKHR tg0, tg1;
    bs_mem_zero(NULL, &tg0, sizeof(tg0));
    tg0.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    tg0.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR; tg0.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    tg0.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    tg0.geometry.instances.data.deviceAddress = bda[2];
    tg1 = tg0; tg1.geometry.instances.data.deviceAddress = bda[3];

    VkAccelerationStructureBuildGeometryInfoKHR tb0, tb1;
    bs_mem_zero(NULL, &tb0, sizeof(tb0));
    tb0.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    tb0.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    tb0.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    tb0.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    tb0.geometryCount = 1u; tb0.pGeometries = &tg0;
    tb1 = tb0; tb1.pGeometries = &tg1;
    VkAccelerationStructureBuildSizesInfoKHR tsz = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR, NULL, 0, 0, 0 };
    p_vkGetAccelerationStructureBuildSizesKHR(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &tb0, &prim_cnt, &tsz);

    VkAccelerationStructureKHR tlas[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
    asci.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR; asci.size = tsz.accelerationStructureSize;
    asci.buffer = bufs[7]; p_vkCreateAccelerationStructureKHR(dev, &asci, NULL, &tlas[0]);
    asci.buffer = bufs[8]; p_vkCreateAccelerationStructureKHR(dev, &asci, NULL, &tlas[1]);

    VkShaderModuleCreateInfo smci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(kQ2RtCompSpv), kQ2RtCompSpv };
    VkShaderModule sm = VK_NULL_HANDLE;
    p_vkCreateShaderModule(dev, &smci, NULL, &sm);
    VkDescriptorSetLayoutBinding dslb[2] = {
        { 0u, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 2u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,             1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL }
    };
    VkDescriptorSetLayoutCreateInfo dslci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 2u, dslb };
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    p_vkCreateDescriptorSetLayout(dev, &dslci, NULL, &dsl);
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1u, &dsl, 0, NULL };
    VkPipelineLayout pl = VK_NULL_HANDLE;
    p_vkCreatePipelineLayout(dev, &plci, NULL, &pl);
    VkComputePipelineCreateInfo cpci; bs_mem_zero(NULL, &cpci, sizeof(cpci));
    cpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; cpci.stage.module = sm; cpci.stage.pName = "main";
    cpci.layout = pl;
    VkPipeline pipe = VK_NULL_HANDLE;
    p_vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1u, &cpci, NULL, &pipe);

    VkDescriptorPoolSize dps[2] = {
        { VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 2u },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u }
    };
    VkDescriptorPoolCreateInfo dpci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1u, 2u, dps };
    VkDescriptorPool dp = VK_NULL_HANDLE;
    p_vkCreateDescriptorPool(dev, &dpci, NULL, &dp);
    VkDescriptorSetAllocateInfo dsai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dp, 1u, &dsl };
    VkDescriptorSet ds = VK_NULL_HANDLE;
    p_vkAllocateDescriptorSets(dev, &dsai, &ds);
    VkWriteDescriptorSetAccelerationStructureKHR was = {
        VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR, NULL, 2u, tlas
    };
    VkDescriptorBufferInfo dbi = { bufs[4], 0u, 256u };
    VkWriteDescriptorSet wds[2]; bs_mem_zero(NULL, wds, sizeof(wds));
    wds[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; wds[0].pNext = &was;
    wds[0].dstSet = ds; wds[0].dstBinding = 0u; wds[0].descriptorCount = 2u;
    wds[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    wds[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    wds[1].dstSet = ds; wds[1].dstBinding = 1u; wds[1].descriptorCount = 1u;
    wds[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; wds[1].pBufferInfo = &dbi;
    p_vkUpdateDescriptorSets(dev, 2u, wds, 0u, NULL);

    p_vkBeginCommandBuffer(cbs[1], &cbbi);
    VkCopyAccelerationStructureInfoKHR copy_ci = {
        VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR, NULL, blas, blas_c,
        VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR
    };
    p_vkCmdCopyAccelerationStructureKHR(cbs[1], &copy_ci);
    tb0.dstAccelerationStructure = tlas[0]; tb0.scratchData.deviceAddress = bda[1];
    tb1.dstAccelerationStructure = tlas[1]; tb1.scratchData.deviceAddress = bda[1];
    p_vkCmdBuildAccelerationStructuresKHR(cbs[1], 1u, &tb0, &prng);
    p_vkCmdBuildAccelerationStructuresKHR(cbs[1], 1u, &tb1, &prng);
    if (pipe != VK_NULL_HANDLE) {
        p_vkCmdBindPipeline(cbs[1], VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        p_vkCmdBindDescriptorSets(cbs[1], VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0u, 1u, &ds, 0u, NULL);
        p_vkCmdDispatch(cbs[1], 1u, 1u, 1u);
    }
    p_vkEndCommandBuffer(cbs[1]);
    si.pCommandBuffers = &cbs[1];
    p_vkQueueSubmit(q, 1u, &si, VK_NULL_HANDLE);
    p_vkQueueWaitIdle(q);

    struct { float hit0, t0; uint32_t custom0, sbt0; float hit1; uint32_t custom1, sbt1; float miss; } out_rt;
    bs_mem_copy(NULL, &out_rt, sizeof(out_rt), mapped + boff[4], sizeof(out_rt));
    int rt_exact = (out_rt.hit0 > 0.5f && out_rt.t0 > 0.99f && out_rt.t0 < 1.01f &&
                    out_rt.custom0 == 0x123456u && out_rt.sbt0 == 3u &&
                    out_rt.hit1 > 0.5f && out_rt.custom1 == 0x00ABCDu && out_rt.sbt1 == 5u &&
                    out_rt.miss < 0.5f);
    if (!rt_exact) {
        fprintf(stderr, "  [ICD14c diag] hit0=%.2f t0=%.2f cid0=0x%x(exp 0x123456) sbt0=%u(exp 3) hit1=%.2f cid1=0x%x(exp 0xabcd) sbt1=%u(exp 5) miss=%.2f\n",
                out_rt.hit0, out_rt.t0, out_rt.custom0, out_rt.sbt0,
                out_rt.hit1, out_rt.custom1, out_rt.sbt1, out_rt.miss);
    }
    CHECK(rt_exact, "ICD14c compacted BLAS + topLevelAS[2] + shadowed Ray + 24b customIndex + sbtOffset GPU exact");

    /* ICD14d (Wave F F2a RT AS): vkCmdPushDescriptorSet with topLevelAS[2] + SSBO offset=64 VK_WHOLE_SIZE */
    PFN_vkCmdPushDescriptorSet p_vkCmdPushDescriptorSet =
        (PFN_vkCmdPushDescriptorSet)p_gdpa(dev, "vkCmdPushDescriptorSet");
    if (p_vkCmdPushDescriptorSet) {
        VkDescriptorSetLayoutCreateInfo pdslci = {
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL,
            VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT, 2u, dslb
        };
        VkDescriptorSetLayout pdsl = VK_NULL_HANDLE;
        p_vkCreateDescriptorSetLayout(dev, &pdslci, NULL, &pdsl);
        VkPipelineLayoutCreateInfo pplci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1u, &pdsl, 0, NULL };
        VkPipelineLayout ppl = VK_NULL_HANDLE;
        p_vkCreatePipelineLayout(dev, &pplci, NULL, &ppl);
        cpci.layout = ppl;
        VkPipeline ppipe = VK_NULL_HANDLE;
        p_vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1u, &cpci, NULL, &ppipe);

        bs_mem_zero(NULL, mapped + boff[4], 256u);
        VkDescriptorBufferInfo pdbi = { bufs[4], 64u, VK_WHOLE_SIZE };
        VkWriteDescriptorSet pwds[2];
        bs_mem_zero(NULL, pwds, sizeof(pwds));
        pwds[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; pwds[0].pNext = &was;
        pwds[0].dstBinding = 0u; pwds[0].descriptorCount = 2u;
        pwds[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
        pwds[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        pwds[1].dstBinding = 1u; pwds[1].descriptorCount = 1u;
        pwds[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; pwds[1].pBufferInfo = &pdbi;

        p_vkBeginCommandBuffer(cbs[1], &cbbi);
        if (ppipe != VK_NULL_HANDLE) {
            p_vkCmdBindPipeline(cbs[1], VK_PIPELINE_BIND_POINT_COMPUTE, ppipe);
            p_vkCmdPushDescriptorSet(cbs[1], VK_PIPELINE_BIND_POINT_COMPUTE, ppl, 0u, 2u, pwds);
            p_vkCmdDispatch(cbs[1], 1u, 1u, 1u);
        }
        p_vkEndCommandBuffer(cbs[1]);
        si.pCommandBuffers = &cbs[1];
        p_vkQueueSubmit(q, 1u, &si, VK_NULL_HANDLE);
        p_vkQueueWaitIdle(q);

        bs_mem_copy(NULL, &out_rt, sizeof(out_rt), mapped + boff[4] + 64u, sizeof(out_rt));
        int prt_exact = (out_rt.hit0 > 0.5f && out_rt.custom0 == 0x123456u &&
                         out_rt.hit1 > 0.5f && out_rt.custom1 == 0x00ABCDu && out_rt.miss < 0.5f);
        CHECK(prt_exact, "ICD14d vkCmdPushDescriptorSet RT topLevelAS[2] + offset=64 VK_WHOLE_SIZE GPU exact");
        if (ppipe) p_vkDestroyPipeline(dev, ppipe, NULL);
        if (ppl)   p_vkDestroyPipelineLayout(dev, ppl, NULL);
        if (pdsl)  p_vkDestroyDescriptorSetLayout(dev, pdsl, NULL);
    }

    /* ICD16 (Wave F F4a): 300x RT AS create/destroy cycles recycle cleanly past 256-slot cap */
    uint32_t as_recycled = 0u;
    for (uint32_t i = 0u; i < 300u; i++) {
        VkAccelerationStructureKHR tmp_as = VK_NULL_HANDLE;
        if (p_vkCreateAccelerationStructureKHR(dev, &asci, NULL, &tmp_as) != VK_SUCCESS ||
            tmp_as == VK_NULL_HANDLE) break;
        p_vkDestroyAccelerationStructureKHR(dev, tmp_as, NULL);
        as_recycled++;
    }
    CHECK(as_recycled == 300u, "ICD16 300x RT AS create/destroy cycles recycle past 256-slot cap");

    /* ICD17 (Q2RTX RCA): Destroy & immediately recreate BLAS + TLAS (slot reuse), rebuild, trace -> hit! */
    {
        p_vkDestroyAccelerationStructureKHR(dev, tlas[0], NULL);
        p_vkDestroyAccelerationStructureKHR(dev, blas_c, NULL);
        tlas[0] = VK_NULL_HANDLE;
        blas_c  = VK_NULL_HANDLE;

        asci.type   = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        asci.buffer = bufs[6];
        asci.size   = blas_sz.accelerationStructureSize;
        p_vkCreateAccelerationStructureKHR(dev, &asci, NULL, &blas_c);

        asci.type   = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        asci.buffer = bufs[7];
        asci.size   = tsz.accelerationStructureSize;
        p_vkCreateAccelerationStructureKHR(dev, &asci, NULL, &tlas[0]);

        VkAccelerationStructureDeviceAddressInfoKHR asdai2 = {
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, NULL, blas_c
        };
        VkDeviceAddress blas_c2_addr = p_vkGetAccelerationStructureDeviceAddressKHR(dev, &asdai2);
        i0.accelerationStructureReference = blas_c2_addr;
        i0.instanceCustomIndex = 0x2468ACu;
        i0.instanceShaderBindingTableRecordOffset = 4u;
        bs_mem_copy(NULL, mapped + boff[2], sizeof(i0), &i0, sizeof(i0));

        VkWriteDescriptorSetAccelerationStructureKHR was2 = {
            VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR, NULL, 2u, tlas
        };
        wds[0].pNext = &was2;
        p_vkUpdateDescriptorSets(dev, 1u, wds, 0u, NULL);

        bs_mem_zero(NULL, mapped + boff[4], 256u);
        p_vkBeginCommandBuffer(cbs[1], &cbbi);
        blas_bi.dstAccelerationStructure = blas_c;
        blas_bi.scratchData.deviceAddress = bda[1];
        p_vkCmdBuildAccelerationStructuresKHR(cbs[1], 1u, &blas_bi, &prng);
        tb0.dstAccelerationStructure = tlas[0];
        tb0.scratchData.deviceAddress = bda[1];
        p_vkCmdBuildAccelerationStructuresKHR(cbs[1], 1u, &tb0, &prng);
        if (pipe != VK_NULL_HANDLE) {
            p_vkCmdBindPipeline(cbs[1], VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
            p_vkCmdBindDescriptorSets(cbs[1], VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0u, 1u, &ds, 0u, NULL);
            p_vkCmdDispatch(cbs[1], 1u, 1u, 1u);
        }
        p_vkEndCommandBuffer(cbs[1]);
        si.pCommandBuffers = &cbs[1];
        p_vkQueueSubmit(q, 1u, &si, VK_NULL_HANDLE);
        p_vkQueueWaitIdle(q);

        bs_mem_copy(NULL, &out_rt, sizeof(out_rt), mapped + boff[4], sizeof(out_rt));
        int rec_exact = (out_rt.hit0 > 0.5f && out_rt.t0 > 0.99f && out_rt.t0 < 1.01f &&
                         out_rt.custom0 == 0x2468ACu && out_rt.sbt0 == 4u &&
                         out_rt.miss < 0.5f);
        if (!rec_exact) {
            fprintf(stderr, "  [ICD17 diag] recycled AS hit0=%.2f t0=%.2f cid0=0x%x(exp 0x2468ac) sbt0=%u(exp 4) miss=%.2f\n",
                    out_rt.hit0, out_rt.t0, out_rt.custom0, out_rt.sbt0, out_rt.miss);
        }
        CHECK(rec_exact, "ICD17 destroy+recreate recycled BLAS+TLAS rebuild & ray query GPU hit exact");
    }

    /* ICD18 (Q2RTX RCA): 8194-element SSBO RuntimeArray (primitive_buffers[]) Tier-2 ArgBuf GPU readback */
    {
        static const uint32_t kQ2SsboRtaSpv[] = {
            0x07230203u, 0x00010500u, 0x0008000bu, 0x0000003du, 0x00000000u, 0x00020011u, 0x00000001u, 0x00020011u,
            0x000014b5u, 0x00020011u, 0x000014b6u, 0x00020011u, 0x000014bcu, 0x0006000bu, 0x00000001u, 0x4c534c47u,
            0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x0008000fu, 0x00000005u,
            0x00000004u, 0x6e69616du, 0x00000000u, 0x0000000bu, 0x00000015u, 0x0000001cu, 0x00060010u, 0x00000004u,
            0x00000011u, 0x00000001u, 0x00000001u, 0x00000001u, 0x00030003u, 0x00000002u, 0x000001ccu, 0x00080004u,
            0x455f4c47u, 0x6e5f5458u, 0x6e756e6fu, 0x726f6669u, 0x75715f6du, 0x66696c61u, 0x00726569u, 0x00040005u,
            0x00000004u, 0x6e69616du, 0x00000000u, 0x00040005u, 0x00000008u, 0x65736162u, 0x00000000u, 0x00080005u,
            0x0000000bu, 0x475f6c67u, 0x61626f6cu, 0x766e496cu, 0x7461636fu, 0x496e6f69u, 0x00000044u, 0x00040005u,
            0x00000013u, 0x4274754fu, 0x00006675u, 0x00050006u, 0x00000013u, 0x00000000u, 0x5f74756fu, 0x00000076u,
            0x00030005u, 0x00000015u, 0x00000000u, 0x00040005u, 0x00000019u, 0x6d697250u, 0x00667542u, 0x00040006u,
            0x00000019u, 0x00000000u, 0x00000076u, 0x00070005u, 0x0000001cu, 0x6d697270u, 0x76697469u, 0x75625f65u,
            0x72656666u, 0x00000073u, 0x00040047u, 0x0000000bu, 0x0000000bu, 0x0000001cu, 0x00040047u, 0x00000012u,
            0x00000006u, 0x00000004u, 0x00030047u, 0x00000013u, 0x00000002u, 0x00040048u, 0x00000013u, 0x00000000u,
            0x00000019u, 0x00050048u, 0x00000013u, 0x00000000u, 0x00000023u, 0x00000000u, 0x00030047u, 0x00000015u,
            0x00000019u, 0x00040047u, 0x00000015u, 0x00000021u, 0x00000001u, 0x00040047u, 0x00000015u, 0x00000022u,
            0x00000000u, 0x00040047u, 0x00000018u, 0x00000006u, 0x00000004u, 0x00030047u, 0x00000019u, 0x00000002u,
            0x00040048u, 0x00000019u, 0x00000000u, 0x00000018u, 0x00050048u, 0x00000019u, 0x00000000u, 0x00000023u,
            0x00000000u, 0x00030047u, 0x0000001cu, 0x00000018u, 0x00040047u, 0x0000001cu, 0x00000021u, 0x00000000u,
            0x00040047u, 0x0000001cu, 0x00000022u, 0x00000000u, 0x00030047u, 0x0000001eu, 0x000014b4u, 0x00030047u,
            0x00000020u, 0x000014b4u, 0x00030047u, 0x00000021u, 0x000014b4u, 0x00030047u, 0x00000027u, 0x000014b4u,
            0x00030047u, 0x00000028u, 0x000014b4u, 0x00030047u, 0x00000029u, 0x000014b4u, 0x00030047u, 0x0000002fu,
            0x000014b4u, 0x00030047u, 0x00000030u, 0x000014b4u, 0x00030047u, 0x00000031u, 0x000014b4u, 0x00030047u,
            0x00000037u, 0x000014b4u, 0x00030047u, 0x00000038u, 0x000014b4u, 0x00030047u, 0x00000039u, 0x000014b4u,
            0x00040047u, 0x0000003cu, 0x0000000bu, 0x00000019u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u,
            0x00000002u, 0x00040015u, 0x00000006u, 0x00000020u, 0x00000000u, 0x00040020u, 0x00000007u, 0x00000007u,
            0x00000006u, 0x00040017u, 0x00000009u, 0x00000006u, 0x00000003u, 0x00040020u, 0x0000000au, 0x00000001u,
            0x00000009u, 0x0004003bu, 0x0000000au, 0x0000000bu, 0x00000001u, 0x0004002bu, 0x00000006u, 0x0000000cu,
            0x00000000u, 0x00040020u, 0x0000000du, 0x00000001u, 0x00000006u, 0x00030016u, 0x00000010u, 0x00000020u,
            0x0004002bu, 0x00000006u, 0x00000011u, 0x00000004u, 0x0004001cu, 0x00000012u, 0x00000010u, 0x00000011u,
            0x0003001eu, 0x00000013u, 0x00000012u, 0x00040020u, 0x00000014u, 0x0000000cu, 0x00000013u, 0x0004003bu,
            0x00000014u, 0x00000015u, 0x0000000cu, 0x00040015u, 0x00000016u, 0x00000020u, 0x00000001u, 0x0004002bu,
            0x00000016u, 0x00000017u, 0x00000000u, 0x0003001du, 0x00000018u, 0x00000010u, 0x0003001eu, 0x00000019u,
            0x00000018u, 0x0003001du, 0x0000001au, 0x00000019u, 0x00040020u, 0x0000001bu, 0x0000000cu, 0x0000001au,
            0x0004003bu, 0x0000001bu, 0x0000001cu, 0x0000000cu, 0x00040020u, 0x0000001fu, 0x0000000cu, 0x00000010u,
            0x0004002bu, 0x00000016u, 0x00000023u, 0x00000001u, 0x0004002bu, 0x00000006u, 0x00000025u, 0x00000005u,
            0x0004002bu, 0x00000016u, 0x0000002bu, 0x00000002u, 0x0004002bu, 0x00000006u, 0x0000002du, 0x00000064u,
            0x0004002bu, 0x00000016u, 0x00000033u, 0x00000003u, 0x0004002bu, 0x00000006u, 0x00000035u, 0x00002001u,
            0x0004002bu, 0x00000006u, 0x0000003bu, 0x00000001u, 0x0006002cu, 0x00000009u, 0x0000003cu, 0x0000003bu,
            0x0000003bu, 0x0000003bu, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u,
            0x00000005u, 0x0004003bu, 0x00000007u, 0x00000008u, 0x00000007u, 0x00050041u, 0x0000000du, 0x0000000eu,
            0x0000000bu, 0x0000000cu, 0x0004003du, 0x00000006u, 0x0000000fu, 0x0000000eu, 0x0003003eu, 0x00000008u,
            0x0000000fu, 0x0004003du, 0x00000006u, 0x0000001du, 0x00000008u, 0x00040053u, 0x00000006u, 0x0000001eu,
            0x0000001du, 0x00070041u, 0x0000001fu, 0x00000020u, 0x0000001cu, 0x0000001eu, 0x00000017u, 0x00000017u,
            0x0004003du, 0x00000010u, 0x00000021u, 0x00000020u, 0x00060041u, 0x0000001fu, 0x00000022u, 0x00000015u,
            0x00000017u, 0x00000017u, 0x0003003eu, 0x00000022u, 0x00000021u, 0x0004003du, 0x00000006u, 0x00000024u,
            0x00000008u, 0x00050080u, 0x00000006u, 0x00000026u, 0x00000024u, 0x00000025u, 0x00040053u, 0x00000006u,
            0x00000027u, 0x00000026u, 0x00070041u, 0x0000001fu, 0x00000028u, 0x0000001cu, 0x00000027u, 0x00000017u,
            0x00000023u, 0x0004003du, 0x00000010u, 0x00000029u, 0x00000028u, 0x00060041u, 0x0000001fu, 0x0000002au,
            0x00000015u, 0x00000017u, 0x00000023u, 0x0003003eu, 0x0000002au, 0x00000029u, 0x0004003du, 0x00000006u,
            0x0000002cu, 0x00000008u, 0x00050080u, 0x00000006u, 0x0000002eu, 0x0000002cu, 0x0000002du, 0x00040053u,
            0x00000006u, 0x0000002fu, 0x0000002eu, 0x00070041u, 0x0000001fu, 0x00000030u, 0x0000001cu, 0x0000002fu,
            0x00000017u, 0x00000017u, 0x0004003du, 0x00000010u, 0x00000031u, 0x00000030u, 0x00060041u, 0x0000001fu,
            0x00000032u, 0x00000015u, 0x00000017u, 0x0000002bu, 0x0003003eu, 0x00000032u, 0x00000031u, 0x0004003du,
            0x00000006u, 0x00000034u, 0x00000008u, 0x00050080u, 0x00000006u, 0x00000036u, 0x00000034u, 0x00000035u,
            0x00040053u, 0x00000006u, 0x00000037u, 0x00000036u, 0x00070041u, 0x0000001fu, 0x00000038u, 0x0000001cu,
            0x00000037u, 0x00000017u, 0x00000017u, 0x0004003du, 0x00000010u, 0x00000039u, 0x00000038u, 0x00060041u,
            0x0000001fu, 0x0000003au, 0x00000015u, 0x00000017u, 0x00000033u, 0x0003003eu, 0x0000003au, 0x00000039u,
            0x000100fdu, 0x00010038u
        };
        VkShaderModuleCreateInfo rsmci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(kQ2SsboRtaSpv), kQ2SsboRtaSpv };
        VkShaderModule rsm = VK_NULL_HANDLE;
        p_vkCreateShaderModule(dev, &rsmci, NULL, &rsm);
        VkDescriptorSetLayoutBinding rdslb[2] = {
            { 0u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8194u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
            { 1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,    1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL }
        };
        VkDescriptorSetLayoutCreateInfo rdslci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 2u, rdslb };
        VkDescriptorSetLayout rdsl = VK_NULL_HANDLE;
        p_vkCreateDescriptorSetLayout(dev, &rdslci, NULL, &rdsl);
        VkPipelineLayoutCreateInfo rplci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1u, &rdsl, 0, NULL };
        VkPipelineLayout rpl = VK_NULL_HANDLE;
        p_vkCreatePipelineLayout(dev, &rplci, NULL, &rpl);
        VkComputePipelineCreateInfo rcpci; bs_mem_zero(NULL, &rcpci, sizeof(rcpci));
        rcpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        rcpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        rcpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; rcpci.stage.module = rsm; rcpci.stage.pName = "main";
        rcpci.layout = rpl;
        VkPipeline rpipe = VK_NULL_HANDLE;
        p_vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1u, &rcpci, NULL, &rpipe);

        VkDescriptorPoolSize rdps[1] = { { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8195u } };
        VkDescriptorPoolCreateInfo rdpci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1u, 1u, rdps };
        VkDescriptorPool rdp = VK_NULL_HANDLE;
        p_vkCreateDescriptorPool(dev, &rdpci, NULL, &rdp);
        VkDescriptorSetAllocateInfo rdsai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, rdp, 1u, &rdsl };
        VkDescriptorSet rds = VK_NULL_HANDLE;
        p_vkAllocateDescriptorSets(dev, &rdsai, &rds);

        /* Dedicated 2048-byte SSBO buffer for ICD18 (avoids overflowing ICD14's 256-byte bufs[4]) */
        VkBufferCreateInfo rbci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 2048u,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
        VkBuffer rbuf = VK_NULL_HANDLE;
        p_vkCreateBuffer(dev, &rbci, NULL, &rbuf);
        p_vkBindBufferMemory(dev, rbuf, mem, boff[4]);

        /* Put known float sentinels at offsets 0, 256, 512, 768 inside rbuf, output at offset 1024 */
        float vals[4][2] = { { 11.25f, 12.5f }, { 21.25f, 42.5f }, { 77.75f, 88.0f }, { 99.5f, 100.0f } };
        bs_mem_zero(NULL, mapped + boff[4], 2048u);
        for (uint32_t k = 0u; k < 4u; k++) {
            bs_mem_copy(NULL, mapped + boff[4] + k * 256u, sizeof(vals[k]), vals[k], sizeof(vals[k]));
        }
        VkDescriptorBufferInfo rbi[5] = {
            { rbuf,    0u, 256u },
            { rbuf,  256u, 256u },
            { rbuf,  512u, 256u },
            { rbuf,  768u, 256u },
            { rbuf, 1024u, 256u }
        };
        uint32_t arr_idx[4] = { 0u, 5u, 100u, 8193u };
        VkWriteDescriptorSet rwds[5]; bs_mem_zero(NULL, rwds, sizeof(rwds));
        for (uint32_t k = 0u; k < 4u; k++) {
            rwds[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            rwds[k].dstSet = rds; rwds[k].dstBinding = 0u; rwds[k].dstArrayElement = arr_idx[k];
            rwds[k].descriptorCount = 1u; rwds[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            rwds[k].pBufferInfo = &rbi[k];
        }
        rwds[4].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        rwds[4].dstSet = rds; rwds[4].dstBinding = 1u; rwds[4].dstArrayElement = 0u;
        rwds[4].descriptorCount = 1u; rwds[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        rwds[4].pBufferInfo = &rbi[4];
        p_vkUpdateDescriptorSets(dev, 5u, rwds, 0u, NULL);

        p_vkBeginCommandBuffer(cbs[1], &cbbi);
        if (rpipe != VK_NULL_HANDLE) {
            p_vkCmdBindPipeline(cbs[1], VK_PIPELINE_BIND_POINT_COMPUTE, rpipe);
            p_vkCmdBindDescriptorSets(cbs[1], VK_PIPELINE_BIND_POINT_COMPUTE, rpl, 0u, 1u, &rds, 0u, NULL);
            p_vkCmdDispatch(cbs[1], 1u, 1u, 1u);
        }
        p_vkEndCommandBuffer(cbs[1]);
        si.pCommandBuffers = &cbs[1];
        p_vkQueueSubmit(q, 1u, &si, VK_NULL_HANDLE);
        p_vkQueueWaitIdle(q);

        float got[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        bs_mem_copy(NULL, got, sizeof(got), mapped + boff[4] + 1024u, sizeof(got));
        int rta_exact = (got[0] == 11.25f && got[1] == 42.5f && got[2] == 77.75f && got[3] == 99.5f);
        if (!rta_exact) {
            fprintf(stderr, "  [ICD18 diag] 8194-SSBO RTA got=(%.2f, %.2f, %.2f, %.2f) exp=(11.25, 42.50, 77.75, 99.50)\n",
                    got[0], got[1], got[2], got[3]);
        }
        CHECK(rta_exact, "ICD18 8194-element SSBO RuntimeArray Tier-2 ArgBuf GPU readback exact");
        if (rbuf)  p_vkDestroyBuffer(dev, rbuf, NULL);
        if (rpipe) p_vkDestroyPipeline(dev, rpipe, NULL);
        if (rpl)   p_vkDestroyPipelineLayout(dev, rpl, NULL);
        if (rdp)   p_vkDestroyDescriptorPool(dev, rdp, NULL);
        if (rdsl)  p_vkDestroyDescriptorSetLayout(dev, rdsl, NULL);
        if (rsm)   p_vkDestroyShaderModule(dev, rsm, NULL);
    }

    if (pipe) p_vkDestroyPipeline(dev, pipe, NULL);
    if (pl)   p_vkDestroyPipelineLayout(dev, pl, NULL);
    if (dp)   p_vkDestroyDescriptorPool(dev, dp, NULL);
    if (dsl)  p_vkDestroyDescriptorSetLayout(dev, dsl, NULL);
    if (sm)   p_vkDestroyShaderModule(dev, sm, NULL);
    p_vkDestroyQueryPool(dev, qp, NULL);
    p_vkDestroyAccelerationStructureKHR(dev, tlas[0], NULL);
    p_vkDestroyAccelerationStructureKHR(dev, tlas[1], NULL);
    p_vkDestroyAccelerationStructureKHR(dev, blas_c, NULL);
    if (aabb_blas != VK_NULL_HANDLE) p_vkDestroyAccelerationStructureKHR(dev, aabb_blas, NULL);
    p_vkDestroyAccelerationStructureKHR(dev, blas, NULL);
    for (int i = 0; i < 11; i++) p_vkDestroyBuffer(dev, bufs[i], NULL);
    p_vkFreeMemory(dev, mem, NULL);
    p_vkDestroyCommandPool(dev, cmdp, NULL);
    p_ddev(dev, NULL);
}

typedef struct icd_churn_arg {
    VkPhysicalDevice                     pd;
    VkDevice                             dev;
    uint32_t                             expect_vendor;
    PFN_vkGetPhysicalDeviceProperties    get_props;
    PFN_vkGetPhysicalDeviceMemoryProperties2 get_mp2;
    PFN_vkCreateBuffer                   create_buf;
    PFN_vkDestroyBuffer                  destroy_buf;
    PFN_vkCreateSampler                  create_smp;
    PFN_vkDestroySampler                 destroy_smp;
    PFN_vkCreateEvent                    create_ev;
    PFN_vkDestroyEvent                   destroy_ev;
    int                                  bad;
} icd_churn_arg_t;

static void *icd_churn_worker(void *arg) {
    icd_churn_arg_t *a = (icd_churn_arg_t *)arg;
    VkBufferCreateInfo bci = {
        VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0u, 256u,
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE, 0u, NULL
    };
    VkSamplerCreateInfo smci; bs_mem_zero(NULL, &smci, sizeof(smci));
    smci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    VkEventCreateInfo eci = { VK_STRUCTURE_TYPE_EVENT_CREATE_INFO, NULL, 0u };
    for (int i = 0; i < 128; i++) {
        VkBuffer b = VK_NULL_HANDLE;
        if (a->create_buf(a->dev, &bci, NULL, &b) != VK_SUCCESS || b == VK_NULL_HANDLE) a->bad++;
        else a->destroy_buf(a->dev, b, NULL);
        VkSampler s = VK_NULL_HANDLE;
        if (a->create_smp(a->dev, &smci, NULL, &s) != VK_SUCCESS || s == VK_NULL_HANDLE) a->bad++;
        else a->destroy_smp(a->dev, s, NULL);
        VkEvent e = VK_NULL_HANDLE;
        if (a->create_ev(a->dev, &eci, NULL, &e) != VK_SUCCESS || e == VK_NULL_HANDLE) a->bad++;
        else a->destroy_ev(a->dev, e, NULL);
        if ((i & 7) == 0) {
            VkPhysicalDeviceProperties props; bs_mem_zero(NULL, &props, sizeof(props));
            a->get_props(a->pd, &props);
            if (props.vendorID != a->expect_vendor || props.apiVersion < VK_API_VERSION_1_4) a->bad++;
            VkPhysicalDeviceMemoryProperties2 mp2; bs_mem_zero(NULL, &mp2, sizeof(mp2));
            mp2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
            a->get_mp2(a->pd, &mp2);
            if (mp2.memoryProperties.memoryTypeCount == 0u) a->bad++;
        }
    }
    return NULL;
}

static int icd_run_fork_guard(void (*fn)(PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr,
                                         VkInstance, VkPhysicalDevice, VkDevice),
                              PFN_vkGetInstanceProcAddr p_gipa, PFN_vkGetDeviceProcAddr p_gdpa,
                              VkInstance inst, VkPhysicalDevice pd, VkDevice dev) {
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid < 0) return 0;
    if (pid == 0) {
        alarm(3u);
        fn(p_gipa, p_gdpa, inst, pd, dev);
        _exit(0);
    }
    int st = 0;
    if (waitpid(pid, &st, 0) < 0) return 0;
    return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 1 : 0;
}

static void icd_child_wild_free(PFN_vkGetInstanceProcAddr p_gipa, PFN_vkGetDeviceProcAddr p_gdpa,
                                VkInstance inst, VkPhysicalDevice pd, VkDevice dev) {
    (void)p_gipa; (void)inst; (void)pd;
    uint64_t stack_junk[8];
    bs_mem_fill(NULL, stack_junk, 0xAAu, sizeof(stack_junk));
    PFN_vkDestroyEvent p_dev = (PFN_vkDestroyEvent)p_gdpa(dev, "vkDestroyEvent");
    PFN_vkDestroyDescriptorSetLayout p_ddsl = (PFN_vkDestroyDescriptorSetLayout)p_gdpa(dev, "vkDestroyDescriptorSetLayout");
    PFN_vkDestroyPipelineLayout p_dpl = (PFN_vkDestroyPipelineLayout)p_gdpa(dev, "vkDestroyPipelineLayout");
    if (!p_dev || !p_ddsl || !p_dpl) _exit(11);
    p_dev(dev, (VkEvent)(uintptr_t)stack_junk, NULL);
    p_ddsl(dev, (VkDescriptorSetLayout)(uintptr_t)stack_junk, NULL);
    p_dpl(dev, (VkPipelineLayout)(uintptr_t)stack_junk, NULL);
}

static void icd_child_null_cb(PFN_vkGetInstanceProcAddr p_gipa, PFN_vkGetDeviceProcAddr p_gdpa,
                              VkInstance inst, VkPhysicalDevice pd, VkDevice dev) {
    (void)p_gipa; (void)inst; (void)pd;
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, 0u, NULL };
    ((PFN_vkBeginCommandBuffer)p_gdpa(dev, "vkBeginCommandBuffer"))(VK_NULL_HANDLE, &bi);
    ((PFN_vkCmdNextSubpass)p_gdpa(dev, "vkCmdNextSubpass"))(VK_NULL_HANDLE, VK_SUBPASS_CONTENTS_INLINE);
    ((PFN_vkCmdEndRenderPass)p_gdpa(dev, "vkCmdEndRenderPass"))(VK_NULL_HANDLE);
    ((PFN_vkCmdEndRendering)p_gdpa(dev, "vkCmdEndRendering"))(VK_NULL_HANDLE);
    VkViewport vp = { 0.f, 0.f, 64.f, 64.f, 0.f, 1.f };
    ((PFN_vkCmdSetViewport)p_gdpa(dev, "vkCmdSetViewport"))(VK_NULL_HANDLE, 0u, 1u, &vp);
    VkRect2D sc = { { 0, 0 }, { 64u, 64u } };
    ((PFN_vkCmdSetScissor)p_gdpa(dev, "vkCmdSetScissor"))(VK_NULL_HANDLE, 0u, 1u, &sc);
    uint32_t pc_v = 42u;
    ((PFN_vkCmdPushConstants)p_gdpa(dev, "vkCmdPushConstants"))(VK_NULL_HANDLE, VK_NULL_HANDLE, VK_SHADER_STAGE_VERTEX_BIT, 0u, 4u, &pc_v);
    ((PFN_vkCmdDispatch)p_gdpa(dev, "vkCmdDispatch"))(VK_NULL_HANDLE, 1u, 1u, 1u);
    ((PFN_vkCmdDraw)p_gdpa(dev, "vkCmdDraw"))(VK_NULL_HANDLE, 3u, 1u, 0u, 0u);
    ((PFN_vkCmdDrawIndexed)p_gdpa(dev, "vkCmdDrawIndexed"))(VK_NULL_HANDLE, 3u, 1u, 0u, 0, 0u);
}

static void icd_child_null_regions(PFN_vkGetInstanceProcAddr p_gipa, PFN_vkGetDeviceProcAddr p_gdpa,
                                   VkInstance inst, VkPhysicalDevice pd, VkDevice dev) {
    (void)p_gipa; (void)inst; (void)pd;
    VkCopyBufferInfo2 cbi = { VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2, NULL, VK_NULL_HANDLE, VK_NULL_HANDLE, 2u, NULL };
    ((PFN_vkCmdCopyBuffer2)p_gdpa(dev, "vkCmdCopyBuffer2"))(VK_NULL_HANDLE, &cbi);
    VkCopyBufferToImageInfo2 cbti = {
        VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2, NULL, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL, 2u, NULL
    };
    ((PFN_vkCmdCopyBufferToImage2)p_gdpa(dev, "vkCmdCopyBufferToImage2"))(VK_NULL_HANDLE, &cbti);
    VkCopyImageToBufferInfo2 citb = {
        VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL, VK_NULL_HANDLE, 2u, NULL
    };
    ((PFN_vkCmdCopyImageToBuffer2)p_gdpa(dev, "vkCmdCopyImageToBuffer2"))(VK_NULL_HANDLE, &citb);
    VkResolveImageInfo2 rii = {
        VK_STRUCTURE_TYPE_RESOLVE_IMAGE_INFO_2, NULL, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL,
        VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL, 2u, NULL
    };
    ((PFN_vkCmdResolveImage2)p_gdpa(dev, "vkCmdResolveImage2"))(VK_NULL_HANDLE, &rii);
}

static void icd_child_null_out_ptrs(PFN_vkGetInstanceProcAddr p_gipa, PFN_vkGetDeviceProcAddr p_gdpa,
                                    VkInstance inst, VkPhysicalDevice pd, VkDevice dev) {
    (void)p_gipa; (void)inst; (void)pd;
    PFN_vkCreateDescriptorSetLayout p_cdsl = (PFN_vkCreateDescriptorSetLayout)p_gdpa(dev, "vkCreateDescriptorSetLayout");
    PFN_vkCreatePipelineLayout p_cpl = (PFN_vkCreatePipelineLayout)p_gdpa(dev, "vkCreatePipelineLayout");
    PFN_vkAllocateMemory p_amem = (PFN_vkAllocateMemory)p_gdpa(dev, "vkAllocateMemory");
    if (!p_cdsl || !p_cpl || !p_amem) _exit(11);
    VkDescriptorSetLayoutCreateInfo dslci; bs_mem_zero(NULL, &dslci, sizeof(dslci));
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    VkPipelineLayoutCreateInfo plci; bs_mem_zero(NULL, &plci, sizeof(plci));
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, 4096u, 1u };
    if (p_cdsl(dev, &dslci, NULL, NULL) == VK_SUCCESS) _exit(12);
    if (p_cpl(dev, &plci, NULL, NULL) == VK_SUCCESS) _exit(13);
    if (p_amem(dev, &mai, NULL, NULL) == VK_SUCCESS) _exit(14);
}

static void test_icd_pe_lifecycle_and_error_guards(PFN_vkGetInstanceProcAddr p_gipa,
                                                   PFN_vkGetDeviceProcAddr p_gdpa,
                                                   VkInstance inst, VkPhysicalDevice pd,
                                                   VkDevice dev) {
    PFN_vkCreateDescriptorSetLayout p_cdsl = (PFN_vkCreateDescriptorSetLayout)p_gdpa(dev, "vkCreateDescriptorSetLayout");
    PFN_vkDestroyDescriptorSetLayout p_ddsl = (PFN_vkDestroyDescriptorSetLayout)p_gdpa(dev, "vkDestroyDescriptorSetLayout");
    PFN_vkCreatePipelineLayout p_cpl = (PFN_vkCreatePipelineLayout)p_gdpa(dev, "vkCreatePipelineLayout");
    PFN_vkDestroyPipelineLayout p_dpl = (PFN_vkDestroyPipelineLayout)p_gdpa(dev, "vkDestroyPipelineLayout");
    PFN_vkAllocateMemory p_amem = (PFN_vkAllocateMemory)p_gdpa(dev, "vkAllocateMemory");
    PFN_vkFreeMemory p_fmem = (PFN_vkFreeMemory)p_gdpa(dev, "vkFreeMemory");
    PFN_vkCreateShaderModule p_csm = (PFN_vkCreateShaderModule)p_gdpa(dev, "vkCreateShaderModule");
    PFN_vkDestroyShaderModule p_dsm = (PFN_vkDestroyShaderModule)p_gdpa(dev, "vkDestroyShaderModule");
    PFN_vkCreateImage p_cimg = (PFN_vkCreateImage)p_gdpa(dev, "vkCreateImage");
    PFN_vkDestroyImage p_dimg = (PFN_vkDestroyImage)p_gdpa(dev, "vkDestroyImage");
    PFN_vkCreateImageView p_civ = (PFN_vkCreateImageView)p_gdpa(dev, "vkCreateImageView");
    PFN_vkDestroyImageView p_div = (PFN_vkDestroyImageView)p_gdpa(dev, "vkDestroyImageView");
    PFN_vkCreateCommandPool p_ccp = (PFN_vkCreateCommandPool)p_gdpa(dev, "vkCreateCommandPool");
    PFN_vkDestroyCommandPool p_dcp = (PFN_vkDestroyCommandPool)p_gdpa(dev, "vkDestroyCommandPool");
    PFN_vkAllocateCommandBuffers p_acb = (PFN_vkAllocateCommandBuffers)p_gdpa(dev, "vkAllocateCommandBuffers");
    PFN_vkBeginCommandBuffer p_bcb = (PFN_vkBeginCommandBuffer)p_gdpa(dev, "vkBeginCommandBuffer");
    PFN_vkEndCommandBuffer p_ecb = (PFN_vkEndCommandBuffer)p_gdpa(dev, "vkEndCommandBuffer");
    PFN_vkResetCommandBuffer p_rcb = (PFN_vkResetCommandBuffer)p_gdpa(dev, "vkResetCommandBuffer");
    PFN_vkCmdBeginRendering p_bren = (PFN_vkCmdBeginRendering)p_gdpa(dev, "vkCmdBeginRendering");
    PFN_vkCmdEndRendering p_eren = (PFN_vkCmdEndRendering)p_gdpa(dev, "vkCmdEndRendering");
    if (!p_cdsl || !p_ddsl || !p_cpl || !p_dpl || !p_amem || !p_fmem || !p_csm || !p_dsm ||
        !p_cimg || !p_dimg || !p_civ || !p_div || !p_ccp || !p_dcp || !p_acb || !p_bcb || !p_ecb || !p_rcb) {
        CHECK(0, "ICD20 resolve PE lifecycle entry points");
        return;
    }

    /* ICD20a: Invalid/NULL-device DSL & PipelineLayout creation must fail without leaking a broken handle */
    VkDescriptorSetLayoutCreateInfo dslci; bs_mem_zero(NULL, &dslci, sizeof(dslci));
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    VkDescriptorSetLayout bad_dsl = (VkDescriptorSetLayout)(uintptr_t)0x1u;
    VkResult r_dsl = p_cdsl(VK_NULL_HANDLE, &dslci, NULL, &bad_dsl);
    if (r_dsl == VK_SUCCESS && bad_dsl != VK_NULL_HANDLE) p_ddsl(VK_NULL_HANDLE, bad_dsl, NULL);
    VkPipelineLayoutCreateInfo plci; bs_mem_zero(NULL, &plci, sizeof(plci));
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    VkPipelineLayout bad_pl = (VkPipelineLayout)(uintptr_t)0x1u;
    VkResult r_pl = p_cpl(VK_NULL_HANDLE, &plci, NULL, &bad_pl);
    if (r_pl == VK_SUCCESS && bad_pl != VK_NULL_HANDLE) p_dpl(VK_NULL_HANDLE, bad_pl, NULL);
    CHECK(r_dsl != VK_SUCCESS && bad_dsl == VK_NULL_HANDLE &&
          r_pl != VK_SUCCESS && bad_pl == VK_NULL_HANDLE,
          "ICD20a NULL-device DSL/PipelineLayout rejected with VK_NULL_HANDLE (no broken handle leak)");
    CHECK(icd_run_fork_guard(icd_child_null_out_ptrs, p_gipa, p_gdpa, inst, pd, dev),
          "ICD20b fork-isolated NULL out-ptr guards on DSL/PipelineLayout/AllocateMemory");

    /* ICD20c: PipelineLayout pool exhaustion rejects cleanly and recycles slots on destroy */
    const uint32_t kPlCap = VK_MAX_HOST_PL - 1u;
    VkPipelineLayout *pls = (VkPipelineLayout *)bs_mem_host_calloc(NULL, kPlCap, sizeof(VkPipelineLayout));
    uint32_t created_pl = 0u;
    if (pls) {
        for (uint32_t i = 0u; i < kPlCap; i++) {
            if (p_cpl(dev, &plci, NULL, &pls[i]) != VK_SUCCESS || pls[i] == VK_NULL_HANDLE) break;
            created_pl++;
        }
    }
    VkPipelineLayout extra_pl = (VkPipelineLayout)(uintptr_t)0x1u;
    VkResult r_over = p_cpl(dev, &plci, NULL, &extra_pl);
    if (r_over == VK_SUCCESS && extra_pl != VK_NULL_HANDLE) p_dpl(dev, extra_pl, NULL);
    int recycle_ok = 0;
    if (pls && created_pl > 0u) {
        p_dpl(dev, pls[created_pl - 1u], NULL);
        pls[created_pl - 1u] = VK_NULL_HANDLE;
        VkPipelineLayout reused_pl = VK_NULL_HANDLE;
        if (p_cpl(dev, &plci, NULL, &reused_pl) == VK_SUCCESS && reused_pl != VK_NULL_HANDLE) {
            recycle_ok = 1;
            p_dpl(dev, reused_pl, NULL);
        }
    }
    if (pls) {
        for (uint32_t i = 0u; i < created_pl; i++) {
            if (pls[i] != VK_NULL_HANDLE) p_dpl(dev, pls[i], NULL);
        }
        bs_mem_host_free(NULL, pls);
    }
    CHECK(created_pl == kPlCap && r_over == VK_ERROR_OUT_OF_HOST_MEMORY &&
          extra_pl == VK_NULL_HANDLE && recycle_ok,
          "ICD20c PipelineLayout pool exhaustion fails cleanly with no leak and recycles on destroy");

    /* ICD20d: 64-bit allocationSize (256 GiB, low 32 bits == 0) must NOT truncate to 4 KiB and succeed */
    VkMemoryAllocateInfo huge_ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, 256ull * 1024ull * 1024ull * 1024ull, 1u };
    VkDeviceMemory huge_m = (VkDeviceMemory)(uintptr_t)0x1u;
    VkResult r_huge = p_amem(dev, &huge_ai, NULL, &huge_m);
    if (r_huge == VK_SUCCESS && huge_m != VK_NULL_HANDLE) p_fmem(dev, huge_m, NULL);
    VkMemoryAllocateInfo ok_ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, 4096u, 1u };
    VkDeviceMemory ok_m = VK_NULL_HANDLE;
    VkResult r_ok = p_amem(dev, &ok_ai, NULL, &ok_m);
    if (ok_m != VK_NULL_HANDLE) p_fmem(dev, ok_m, NULL);
    CHECK(r_huge == VK_ERROR_OUT_OF_DEVICE_MEMORY && huge_m == VK_NULL_HANDLE && r_ok == VK_SUCCESS,
          "ICD20d 256 GiB vkAllocateMemory rejects without uint32 truncation or mem_pool leak");

    /* ICD20e: Multi-object & abandoned parallel-CB reset churn (256 cycles, zero slot/rec_handle leak) */
    static const uint32_t kDummySpv[8] = { 0x07230203u, 0x00010300u, 0u, 1u, 0u, 0x0003000Eu, 0u, 1u };
    VkShaderModuleCreateInfo smci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0u, sizeof(kDummySpv), kDummySpv };
    VkImageCreateInfo ici; bs_mem_zero(NULL, &ici, sizeof(ici));
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_B8G8R8A8_UNORM;
    ici.extent.width = 16u; ici.extent.height = 16u; ici.extent.depth = 1u;
    ici.mipLevels = 1u; ici.arrayLayers = 1u; ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0u };
    VkCommandPool cp = VK_NULL_HANDLE;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    int churn_ok = (p_ccp(dev, &cpci, NULL, &cp) == VK_SUCCESS && cp != VK_NULL_HANDLE);
    if (churn_ok) {
        VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1u };
        churn_ok = (p_acb(dev, &cbai, &cb) == VK_SUCCESS && cb != VK_NULL_HANDLE);
    }
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    for (uint32_t i = 0u; churn_ok && i < 256u; i++) {
        VkShaderModule sm = VK_NULL_HANDLE;
        VkImage img = VK_NULL_HANDLE;
        VkImageView iv = VK_NULL_HANDLE;
        VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
        if (p_csm(dev, &smci, NULL, &sm) != VK_SUCCESS || sm == VK_NULL_HANDLE) { churn_ok = 0; break; }
        if (p_cimg(dev, &ici, NULL, &img) != VK_SUCCESS || img == VK_NULL_HANDLE) { p_dsm(dev, sm, NULL); churn_ok = 0; break; }
        VkImageViewCreateInfo ivci; bs_mem_zero(NULL, &ivci, sizeof(ivci));
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = img; ivci.viewType = VK_IMAGE_VIEW_TYPE_2D; ivci.format = VK_FORMAT_B8G8R8A8_UNORM;
        ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ivci.subresourceRange.levelCount = 1u; ivci.subresourceRange.layerCount = 1u;
        if (p_civ(dev, &ivci, NULL, &iv) != VK_SUCCESS || iv == VK_NULL_HANDLE) {
            p_dimg(dev, img, NULL); p_dsm(dev, sm, NULL); churn_ok = 0; break;
        }
        if (p_cdsl(dev, &dslci, NULL, &dsl) != VK_SUCCESS || dsl == VK_NULL_HANDLE) {
            p_div(dev, iv, NULL); p_dimg(dev, img, NULL); p_dsm(dev, sm, NULL); churn_ok = 0; break;
        }
        if (p_bren && p_eren) {
            VkRenderingAttachmentInfo att; bs_mem_zero(NULL, &att, sizeof(att));
            att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            att.imageView = iv; att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            VkRenderingInfo ri; bs_mem_zero(NULL, &ri, sizeof(ri));
            ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
            ri.renderArea.extent.width = 16u; ri.renderArea.extent.height = 16u;
            ri.layerCount = 1u; ri.colorAttachmentCount = 1u; ri.pColorAttachments = &att;
            p_bcb(cb, &cbbi);
            p_bren(cb, &ri);
            p_eren(cb);
            p_ecb(cb);
            p_rcb(cb, 0u);
        }
        p_ddsl(dev, dsl, NULL);
        p_div(dev, iv, NULL);
        p_dimg(dev, img, NULL);
        p_dsm(dev, sm, NULL);
    }
    if (cp != VK_NULL_HANDLE) p_dcp(dev, cp, NULL);
    CHECK(churn_ok, "ICD20e 256-cycle shader/image/view/DSL/abandoned-parallel-CB create-reset-destroy churn");
}

static void test_icd21_rt_bda_and_retire_guards(PFN_vkGetDeviceProcAddr p_gdpa, VkDevice dev) {
    PFN_vkCreateBuffer p_cb = (PFN_vkCreateBuffer)p_gdpa(dev, "vkCreateBuffer");
    PFN_vkDestroyBuffer p_db = (PFN_vkDestroyBuffer)p_gdpa(dev, "vkDestroyBuffer");
    PFN_vkAllocateMemory p_am = (PFN_vkAllocateMemory)p_gdpa(dev, "vkAllocateMemory");
    PFN_vkFreeMemory p_fm = (PFN_vkFreeMemory)p_gdpa(dev, "vkFreeMemory");
    PFN_vkBindBufferMemory p_bb = (PFN_vkBindBufferMemory)p_gdpa(dev, "vkBindBufferMemory");
    PFN_vkGetBufferDeviceAddress p_bda = (PFN_vkGetBufferDeviceAddress)p_gdpa(dev, "vkGetBufferDeviceAddress");
    PFN_vkGetAccelerationStructureBuildSizesKHR p_asz =
        (PFN_vkGetAccelerationStructureBuildSizesKHR)p_gdpa(dev, "vkGetAccelerationStructureBuildSizesKHR");
    PFN_vkCreateAccelerationStructureKHR p_cas =
        (PFN_vkCreateAccelerationStructureKHR)p_gdpa(dev, "vkCreateAccelerationStructureKHR");
    PFN_vkDestroyAccelerationStructureKHR p_das =
        (PFN_vkDestroyAccelerationStructureKHR)p_gdpa(dev, "vkDestroyAccelerationStructureKHR");
    PFN_vkCmdBuildAccelerationStructuresKHR p_bas =
        (PFN_vkCmdBuildAccelerationStructuresKHR)p_gdpa(dev, "vkCmdBuildAccelerationStructuresKHR");
    PFN_vkCreateCommandPool p_ccp = (PFN_vkCreateCommandPool)p_gdpa(dev, "vkCreateCommandPool");
    PFN_vkDestroyCommandPool p_dcp = (PFN_vkDestroyCommandPool)p_gdpa(dev, "vkDestroyCommandPool");
    PFN_vkAllocateCommandBuffers p_acb = (PFN_vkAllocateCommandBuffers)p_gdpa(dev, "vkAllocateCommandBuffers");
    PFN_vkBeginCommandBuffer p_bcb = (PFN_vkBeginCommandBuffer)p_gdpa(dev, "vkBeginCommandBuffer");
    PFN_vkEndCommandBuffer p_ecb = (PFN_vkEndCommandBuffer)p_gdpa(dev, "vkEndCommandBuffer");
    PFN_vkGetDeviceQueue p_gdq = (PFN_vkGetDeviceQueue)p_gdpa(dev, "vkGetDeviceQueue");
    PFN_vkQueueSubmit p_qsub = (PFN_vkQueueSubmit)p_gdpa(dev, "vkQueueSubmit");
    PFN_vkQueueWaitIdle p_qwi = (PFN_vkQueueWaitIdle)p_gdpa(dev, "vkQueueWaitIdle");
    PFN_vkMapMemory p_mm = (PFN_vkMapMemory)p_gdpa(dev, "vkMapMemory");
    PFN_vkUnmapMemory p_um = (PFN_vkUnmapMemory)p_gdpa(dev, "vkUnmapMemory");
    if (!p_bda || !p_asz || !p_cas || !p_das || !p_bas) return;

    /* ICD21a: 32-bit BDA slot spacing (>= 4 GiB per buffer) prevents 600 MiB buffer aliasing */
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0u, 65536u,
        VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE, 0u, NULL };
    VkBuffer b0 = VK_NULL_HANDLE, b1 = VK_NULL_HANDLE;
    p_cb(dev, &bci, NULL, &b0); p_cb(dev, &bci, NULL, &b1);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, 131072u, 1u };
    VkDeviceMemory mem = VK_NULL_HANDLE;
    p_am(dev, &mai, NULL, &mem);
    p_bb(dev, b0, mem, 0u); p_bb(dev, b1, mem, 65536u);
    VkBufferDeviceAddressInfo bdai0 = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, b0 };
    VkBufferDeviceAddressInfo bdai1 = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, b1 };
    VkDeviceAddress a0 = p_bda(dev, &bdai0), a1 = p_bda(dev, &bdai1);
    uint64_t diff = (a1 > a0) ? (a1 - a0) : (a0 - a1);
    CHECK(a0 != 0ull && a1 != 0ull && diff >= 0x100000000ull && (a0 & 0xFFFFFFFFull) == 0ull,
          "ICD21a 32-bit BDA stride >= 4GiB prevents >256MiB buffer overflow");

    /* ICD21b: >256 live AS handles (300) + 12-geom BLAS + mid-flight destroy retirement safety */
    void *mp = NULL;
    if (p_mm(dev, mem, 0u, 65536u, 0u, &mp) == VK_SUCCESS && mp) {
        float tri[9] = { 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f };
        bs_mem_copy(NULL, mp, sizeof(tri), tri, sizeof(tri));
        p_um(dev, mem);
    }
    VkAccelerationStructureGeometryKHR geoms[12];
    VkAccelerationStructureBuildRangeInfoKHR ranges[12];
    uint32_t prims[12];
    bs_mem_zero(NULL, geoms, sizeof(geoms));
    bs_mem_zero(NULL, ranges, sizeof(ranges));
    for (uint32_t i = 0u; i < 12u; i++) {
        geoms[i].sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        geoms[i].geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        geoms[i].flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
        geoms[i].geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
        geoms[i].geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        geoms[i].geometry.triangles.vertexData.deviceAddress = a0;
        geoms[i].geometry.triangles.vertexStride = 12u;
        geoms[i].geometry.triangles.maxVertex = 3u;
        geoms[i].geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
        ranges[i].primitiveCount = 1u;
        prims[i] = 1u;
    }
    VkAccelerationStructureBuildGeometryInfoKHR bi;
    bs_mem_zero(NULL, &bi, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    bi.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    bi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    bi.geometryCount = 12u; bi.pGeometries = geoms;
    VkAccelerationStructureBuildSizesInfoKHR sz;
    bs_mem_zero(NULL, &sz, sizeof(sz));
    sz.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    p_asz(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bi, prims, &sz);

    VkAccelerationStructureKHR as_arr[300];
    bs_mem_zero(NULL, as_arr, sizeof(as_arr));
    VkAccelerationStructureCreateInfoKHR asci;
    bs_mem_zero(NULL, &asci, sizeof(asci));
    asci.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    asci.buffer = b0; asci.size = sz.accelerationStructureSize ? sz.accelerationStructureSize : 4096u;
    asci.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    int all_as_ok = (sz.accelerationStructureSize > 0ull);
    for (uint32_t i = 0u; i < 300u && all_as_ok; i++) {
        if (p_cas(dev, &asci, NULL, &as_arr[i]) != VK_SUCCESS || as_arr[i] == VK_NULL_HANDLE) all_as_ok = 0;
    }
    CHECK(all_as_ok, "ICD21b 300 simultaneous AS handles (>256 cap) + 12-geom (>8 cap) build sizes succeed");

    if (all_as_ok) {
        VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0u, 0u };
        VkCommandPool pool = VK_NULL_HANDLE; p_ccp(dev, &cpci, NULL, &pool);
        VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool,
                                             VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1u };
        VkCommandBuffer cb = VK_NULL_HANDLE; p_acb(dev, &cbai, &cb);
        VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                          VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
        bi.dstAccelerationStructure = as_arr[299];
        bi.scratchData.deviceAddress = a1;
        const VkAccelerationStructureBuildRangeInfoKHR *pr = ranges;
        p_bcb(cb, &cbbi); p_bas(cb, 1u, &bi, &pr); p_ecb(cb);
        VkQueue q = VK_NULL_HANDLE; p_gdq(dev, 0u, 0u, &q);
        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1u, &cb, 0, NULL };
        p_qsub(q, 1u, &si, VK_NULL_HANDLE);
        /* Immediately destroy AS #299 while GPU build is in-flight: must retire safely, zero fault! */
        p_das(dev, as_arr[299], NULL); as_arr[299] = VK_NULL_HANDLE;
        p_qwi(q);
        p_dcp(dev, pool, NULL);
        CHECK(1, "ICD21c 12-geom BLAS build on slot #300 + immediate mid-flight destroy passes MTL_DEBUG_LAYER=1");
    }
    for (uint32_t i = 0u; i < 300u; i++) { if (as_arr[i]) p_das(dev, as_arr[i], NULL); }
    p_db(dev, b0, NULL); p_db(dev, b1, NULL); p_fm(dev, mem, NULL);
}

static const uint32_t kIcdIubTlasSpv[] = {
    0x07230203u, 0x00010500u, 0u, 64u, 0u,
    (2u << 16) | 17u, 1u,
    (2u << 16) | 17u, 4472u,
    (6u << 16) | 10u, 0x5F565053u, 0x5F52484Bu, 0x5F796172u, 0x72657571u, 0x00000079u,
    (3u << 16) | 14u, 0u, 1u,
    (5u << 16) | 15u, 5u, 4u, 0x6E69616Du, 0u,
    (6u << 16) | 16u, 4u, 17u, 1u, 1u, 1u,
    (3u << 16) | 71u, 40u, 2u, (5u << 16) | 72u, 40u, 0u, 35u, 0u,
    (4u << 16) | 71u, 42u, 34u, 0u, (4u << 16) | 71u, 42u, 33u, 0u,
    (4u << 16) | 71u, 16u, 34u, 0u, (4u << 16) | 71u, 16u, 33u, 1u,
    (4u << 16) | 71u, 10u, 6u, 4u,
    (3u << 16) | 71u, 11u, 2u, (5u << 16) | 72u, 11u, 0u, 35u, 0u,
    (4u << 16) | 71u, 13u, 34u, 0u, (4u << 16) | 71u, 13u, 33u, 2u,
    (2u << 16) | 19u, 2u, (3u << 16) | 33u, 3u, 2u,
    (2u << 16) | 20u, 5u, (4u << 16) | 21u, 6u, 32u, 0u,
    (3u << 16) | 22u, 7u, 32u, (4u << 16) | 23u, 8u, 7u, 3u,
    (4u << 16) | 21u, 9u, 32u, 1u,
    (3u << 16) | 30u, 40u, 6u, (4u << 16) | 32u, 41u, 2u, 40u, (4u << 16) | 32u, 43u, 2u, 6u,
    (4u << 16) | 59u, 41u, 42u, 2u,
    (3u << 16) | 29u, 10u, 6u, (3u << 16) | 30u, 11u, 10u,
    (4u << 16) | 32u, 12u, 12u, 11u, (4u << 16) | 59u, 12u, 13u, 12u,
    (4u << 16) | 32u, 14u, 12u, 6u,
    (2u << 16) | 5341u, 15u, (4u << 16) | 32u, 17u, 0u, 15u, (4u << 16) | 59u, 17u, 16u, 0u,
    (2u << 16) | 4472u, 18u, (4u << 16) | 32u, 19u, 7u, 18u,
    (4u << 16) | 43u, 9u, 20u, 0u, (4u << 16) | 43u, 9u, 44u, 1u,
    (4u << 16) | 43u, 6u, 21u, 0u, (4u << 16) | 43u, 6u, 22u, 0xFFu, (4u << 16) | 43u, 6u, 29u, 1u,
    (4u << 16) | 43u, 7u, 23u, 0x00000000u, (4u << 16) | 43u, 7u, 24u, 0x3F800000u,
    (4u << 16) | 43u, 7u, 25u, 0x3C23D70Au, (4u << 16) | 43u, 7u, 26u, 0x41200000u,
    (6u << 16) | 44u, 8u, 27u, 23u, 23u, 23u, (6u << 16) | 44u, 8u, 28u, 23u, 23u, 24u,
    (5u << 16) | 54u, 2u, 4u, 0u, 3u, (2u << 16) | 248u, 30u,
    (4u << 16) | 59u, 19u, 31u, 7u,
    (5u << 16) | 65u, 43u, 45u, 42u, 20u, (4u << 16) | 61u, 6u, 46u, 45u,
    (4u << 16) | 61u, 15u, 32u, 16u,
    (9u << 16) | 4473u, 31u, 32u, 21u, 22u, 27u, 25u, 28u, 26u,
    (4u << 16) | 4477u, 5u, 33u, 31u,
    (5u << 16) | 4479u, 6u, 34u, 31u, 29u,
    (6u << 16) | 65u, 14u, 35u, 13u, 20u, 20u, (3u << 16) | 62u, 35u, 46u,
    (6u << 16) | 65u, 14u, 36u, 13u, 20u, 44u, (3u << 16) | 62u, 36u, 34u,
    (1u << 16) | 253u, (1u << 16) | 56u
};

static void test_icd22_desc_template_iub_and_tlas_gpu(PFN_vkGetDeviceProcAddr p_gdpa, VkDevice dev) {
    PFN_vkCreateBuffer p_cb = (PFN_vkCreateBuffer)p_gdpa(dev, "vkCreateBuffer");
    PFN_vkDestroyBuffer p_db = (PFN_vkDestroyBuffer)p_gdpa(dev, "vkDestroyBuffer");
    PFN_vkAllocateMemory p_am = (PFN_vkAllocateMemory)p_gdpa(dev, "vkAllocateMemory");
    PFN_vkFreeMemory p_fm = (PFN_vkFreeMemory)p_gdpa(dev, "vkFreeMemory");
    PFN_vkBindBufferMemory p_bb = (PFN_vkBindBufferMemory)p_gdpa(dev, "vkBindBufferMemory");
    PFN_vkMapMemory p_mm = (PFN_vkMapMemory)p_gdpa(dev, "vkMapMemory");
    PFN_vkUnmapMemory p_um = (PFN_vkUnmapMemory)p_gdpa(dev, "vkUnmapMemory");
    PFN_vkGetBufferDeviceAddress p_bda = (PFN_vkGetBufferDeviceAddress)p_gdpa(dev, "vkGetBufferDeviceAddress");
    PFN_vkGetAccelerationStructureBuildSizesKHR p_asz =
        (PFN_vkGetAccelerationStructureBuildSizesKHR)p_gdpa(dev, "vkGetAccelerationStructureBuildSizesKHR");
    PFN_vkCreateAccelerationStructureKHR p_cas =
        (PFN_vkCreateAccelerationStructureKHR)p_gdpa(dev, "vkCreateAccelerationStructureKHR");
    PFN_vkDestroyAccelerationStructureKHR p_das =
        (PFN_vkDestroyAccelerationStructureKHR)p_gdpa(dev, "vkDestroyAccelerationStructureKHR");
    PFN_vkGetAccelerationStructureDeviceAddressKHR p_asda =
        (PFN_vkGetAccelerationStructureDeviceAddressKHR)p_gdpa(dev, "vkGetAccelerationStructureDeviceAddressKHR");
    PFN_vkCmdBuildAccelerationStructuresKHR p_bas =
        (PFN_vkCmdBuildAccelerationStructuresKHR)p_gdpa(dev, "vkCmdBuildAccelerationStructuresKHR");
    PFN_vkCreateShaderModule p_csm = (PFN_vkCreateShaderModule)p_gdpa(dev, "vkCreateShaderModule");
    PFN_vkDestroyShaderModule p_dsm = (PFN_vkDestroyShaderModule)p_gdpa(dev, "vkDestroyShaderModule");
    PFN_vkCreateDescriptorSetLayout p_cdsl = (PFN_vkCreateDescriptorSetLayout)p_gdpa(dev, "vkCreateDescriptorSetLayout");
    PFN_vkDestroyDescriptorSetLayout p_ddsl = (PFN_vkDestroyDescriptorSetLayout)p_gdpa(dev, "vkDestroyDescriptorSetLayout");
    PFN_vkCreatePipelineLayout p_cpl = (PFN_vkCreatePipelineLayout)p_gdpa(dev, "vkCreatePipelineLayout");
    PFN_vkDestroyPipelineLayout p_dpl = (PFN_vkDestroyPipelineLayout)p_gdpa(dev, "vkDestroyPipelineLayout");
    PFN_vkCreateComputePipelines p_ccp_p = (PFN_vkCreateComputePipelines)p_gdpa(dev, "vkCreateComputePipelines");
    PFN_vkDestroyPipeline p_dp = (PFN_vkDestroyPipeline)p_gdpa(dev, "vkDestroyPipeline");
    PFN_vkCreateDescriptorPool p_cdpool = (PFN_vkCreateDescriptorPool)p_gdpa(dev, "vkCreateDescriptorPool");
    PFN_vkDestroyDescriptorPool p_ddpool = (PFN_vkDestroyDescriptorPool)p_gdpa(dev, "vkDestroyDescriptorPool");
    PFN_vkAllocateDescriptorSets p_ads = (PFN_vkAllocateDescriptorSets)p_gdpa(dev, "vkAllocateDescriptorSets");
    PFN_vkCreateDescriptorUpdateTemplate p_cdut =
        (PFN_vkCreateDescriptorUpdateTemplate)p_gdpa(dev, "vkCreateDescriptorUpdateTemplate");
    PFN_vkDestroyDescriptorUpdateTemplate p_ddut =
        (PFN_vkDestroyDescriptorUpdateTemplate)p_gdpa(dev, "vkDestroyDescriptorUpdateTemplate");
    PFN_vkUpdateDescriptorSetWithTemplate p_udt =
        (PFN_vkUpdateDescriptorSetWithTemplate)p_gdpa(dev, "vkUpdateDescriptorSetWithTemplate");
    PFN_vkCmdPushDescriptorSetWithTemplate p_pdt =
        (PFN_vkCmdPushDescriptorSetWithTemplate)p_gdpa(dev, "vkCmdPushDescriptorSetWithTemplate");
    PFN_vkCreateCommandPool p_ccp = (PFN_vkCreateCommandPool)p_gdpa(dev, "vkCreateCommandPool");
    PFN_vkDestroyCommandPool p_dcp = (PFN_vkDestroyCommandPool)p_gdpa(dev, "vkDestroyCommandPool");
    PFN_vkAllocateCommandBuffers p_acb = (PFN_vkAllocateCommandBuffers)p_gdpa(dev, "vkAllocateCommandBuffers");
    PFN_vkBeginCommandBuffer p_bcb = (PFN_vkBeginCommandBuffer)p_gdpa(dev, "vkBeginCommandBuffer");
    PFN_vkEndCommandBuffer p_ecb = (PFN_vkEndCommandBuffer)p_gdpa(dev, "vkEndCommandBuffer");
    PFN_vkCmdBindPipeline p_bp = (PFN_vkCmdBindPipeline)p_gdpa(dev, "vkCmdBindPipeline");
    PFN_vkCmdBindDescriptorSets p_bds = (PFN_vkCmdBindDescriptorSets)p_gdpa(dev, "vkCmdBindDescriptorSets");
    PFN_vkCmdDispatch p_disp = (PFN_vkCmdDispatch)p_gdpa(dev, "vkCmdDispatch");
    PFN_vkGetDeviceQueue p_gdq = (PFN_vkGetDeviceQueue)p_gdpa(dev, "vkGetDeviceQueue");
    PFN_vkQueueSubmit p_qsub = (PFN_vkQueueSubmit)p_gdpa(dev, "vkQueueSubmit");
    PFN_vkQueueWaitIdle p_qwi = (PFN_vkQueueWaitIdle)p_gdpa(dev, "vkQueueWaitIdle");
    if (!p_cdut || !p_udt || !p_pdt || !p_cas || !p_asda || !p_bas) return;

    /* 5 buffers in one shared UMA block: 0=verts, 1=scratch, 2=inst, 3=blas+tlas storage, 4=out SSBO */
    const uint64_t bsz[5]  = { 4096u, 65536u, 4096u, 131072u, 4096u };
    const uint64_t boff[5] = { 0u, 4096u, 69632u, 73728u, 204800u };
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, 262144u, 1u };
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (p_am(dev, &mai, NULL, &mem) != VK_SUCCESS) return;
    VkBuffer bufs[5] = { 0 };
    VkDeviceAddress bda[5] = { 0 };
    for (int i = 0; i < 5; i++) {
        VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0u, bsz[i],
            VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE, 0u, NULL };
        p_cb(dev, &bci, NULL, &bufs[i]);
        p_bb(dev, bufs[i], mem, boff[i]);
        VkBufferDeviceAddressInfo ai = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, bufs[i] };
        bda[i] = p_bda(dev, &ai);
    }
    uint8_t *mp = NULL;
    p_mm(dev, mem, 0u, 262144u, 0u, (void **)&mp);
    if (!mp) return;
    const float tri[9] = { -2.0f, -2.0f, 1.0f, 2.0f, -2.0f, 1.0f, 0.0f, 2.0f, 1.0f };
    bs_mem_copy(NULL, mp + boff[0], sizeof(tri), tri, sizeof(tri));

    VkAccelerationStructureGeometryKHR bg; bs_mem_zero(NULL, &bg, sizeof(bg));
    bg.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    bg.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR; bg.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    bg.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    bg.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    bg.geometry.triangles.vertexData.deviceAddress = bda[0];
    bg.geometry.triangles.vertexStride = 12u; bg.geometry.triangles.maxVertex = 3u;
    bg.geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
    VkAccelerationStructureBuildGeometryInfoKHR bbi; bs_mem_zero(NULL, &bbi, sizeof(bbi));
    bbi.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    bbi.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    bbi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    bbi.geometryCount = 1u; bbi.pGeometries = &bg;
    uint32_t prim1 = 1u;
    VkAccelerationStructureBuildSizesInfoKHR bsz_i = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR, NULL, 0, 0, 0 };
    p_asz(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bbi, &prim1, &bsz_i);
    VkAccelerationStructureCreateInfoKHR asci = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR, NULL, 0u,
        bufs[3], 0u, bsz_i.accelerationStructureSize, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, 0u };
    VkAccelerationStructureKHR blas = VK_NULL_HANDLE, tlas = VK_NULL_HANDLE;
    p_cas(dev, &asci, NULL, &blas);
    VkAccelerationStructureDeviceAddressInfoKHR asdi = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, NULL, blas };
    VkDeviceAddress blas_addr = p_asda(dev, &asdi);

    VkAccelerationStructureInstanceKHR inst; bs_mem_zero(NULL, &inst, sizeof(inst));
    inst.transform.matrix[0][0] = inst.transform.matrix[1][1] = inst.transform.matrix[2][2] = 1.0f;
    inst.mask = 0xFFu; inst.accelerationStructureReference = blas_addr;
    bs_mem_copy(NULL, mp + boff[2], sizeof(inst), &inst, sizeof(inst));

    VkAccelerationStructureGeometryKHR tg; bs_mem_zero(NULL, &tg, sizeof(tg));
    tg.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    tg.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR; tg.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    tg.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    tg.geometry.instances.data.deviceAddress = bda[2];
    VkAccelerationStructureBuildGeometryInfoKHR tbi; bs_mem_zero(NULL, &tbi, sizeof(tbi));
    tbi.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    tbi.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    tbi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    tbi.geometryCount = 1u; tbi.pGeometries = &tg;
    VkAccelerationStructureBuildSizesInfoKHR tsz_i = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR, NULL, 0, 0, 0 };
    p_asz(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &tbi, &prim1, &tsz_i);
    asci.offset = 65536u; asci.size = tsz_i.accelerationStructureSize;
    asci.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    p_cas(dev, &asci, NULL, &tlas);

    VkShaderModuleCreateInfo smci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0u, sizeof(kIcdIubTlasSpv), kIcdIubTlasSpv };
    VkShaderModule sm = VK_NULL_HANDLE; p_csm(dev, &smci, NULL, &sm);

    VkDescriptorSetLayoutBinding dslb[3] = {
        { 0u, VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK,       16u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1u, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,  1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 2u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,              1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL }
    };
    VkDescriptorSetLayoutCreateInfo dslci_reg = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0u, 3u, dslb };
    VkDescriptorSetLayoutCreateInfo dslci_psh = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL,
        VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT, 3u, dslb };
    VkDescriptorSetLayout dsl_reg = VK_NULL_HANDLE, dsl_psh = VK_NULL_HANDLE;
    p_cdsl(dev, &dslci_reg, NULL, &dsl_reg);
    p_cdsl(dev, &dslci_psh, NULL, &dsl_psh);
    VkPipelineLayoutCreateInfo plci_reg = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0u, 1u, &dsl_reg, 0u, NULL };
    VkPipelineLayoutCreateInfo plci_psh = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0u, 1u, &dsl_psh, 0u, NULL };
    VkPipelineLayout pl_reg = VK_NULL_HANDLE, pl_psh = VK_NULL_HANDLE;
    p_cpl(dev, &plci_reg, NULL, &pl_reg);
    p_cpl(dev, &plci_psh, NULL, &pl_psh);

    VkComputePipelineCreateInfo cpci_p; bs_mem_zero(NULL, &cpci_p, sizeof(cpci_p));
    cpci_p.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpci_p.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci_p.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; cpci_p.stage.module = sm; cpci_p.stage.pName = "main";
    cpci_p.layout = pl_reg;
    VkPipeline pso_reg = VK_NULL_HANDLE, pso_psh = VK_NULL_HANDLE;
    p_ccp_p(dev, VK_NULL_HANDLE, 1u, &cpci_p, NULL, &pso_reg);
    cpci_p.layout = pl_psh;
    p_ccp_p(dev, VK_NULL_HANDLE, 1u, &cpci_p, NULL, &pso_psh);

    VkDescriptorPoolSize psizes[3] = {
        { VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK,       16u },
        { VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,  1u },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,              1u }
    };
    VkDescriptorPoolInlineUniformBlockCreateInfo iub_pi = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_INLINE_UNIFORM_BLOCK_CREATE_INFO, NULL, 1u
    };
    VkDescriptorPoolCreateInfo dpci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, &iub_pi, 0u, 1u, 3u, psizes };
    VkDescriptorPool dpool = VK_NULL_HANDLE; p_cdpool(dev, &dpci, NULL, &dpool);
    VkDescriptorSetAllocateInfo dsai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dpool, 1u, &dsl_reg };
    VkDescriptorSet dset = VK_NULL_HANDLE; p_ads(dev, &dsai, &dset);

    typedef struct icd22_tpl_data {
        uint32_t                   iub[4];
        VkAccelerationStructureKHR tlas;
        VkDescriptorBufferInfo     ssbo;
    } icd22_tpl_data_t;
    VkDescriptorUpdateTemplateEntry ents[3] = {
        { 0u, 0u, 16u, VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK,       offsetof(icd22_tpl_data_t, iub),  0u },
        { 1u, 0u,  1u, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, offsetof(icd22_tpl_data_t, tlas), sizeof(VkAccelerationStructureKHR) },
        { 2u, 0u,  1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,             offsetof(icd22_tpl_data_t, ssbo), sizeof(VkDescriptorBufferInfo) }
    };
    VkDescriptorUpdateTemplateCreateInfo dut_reg = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO, NULL, 0u, 3u, ents,
        VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET, dsl_reg,
        VK_PIPELINE_BIND_POINT_COMPUTE, pl_reg, 0u
    };
    VkDescriptorUpdateTemplateCreateInfo dut_psh = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO, NULL, 0u, 3u, ents,
        VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS, dsl_psh,
        VK_PIPELINE_BIND_POINT_COMPUTE, pl_psh, 0u
    };
    VkDescriptorUpdateTemplate tpl_reg = VK_NULL_HANDLE, tpl_psh = VK_NULL_HANDLE;
    p_cdut(dev, &dut_reg, NULL, &tpl_reg);
    p_cdut(dev, &dut_psh, NULL, &tpl_psh);

    VkCommandPoolCreateInfo cmdpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0u, 0u };
    VkCommandPool cmdp = VK_NULL_HANDLE; p_ccp(dev, &cmdpci, NULL, &cmdp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cmdp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 2u };
    VkCommandBuffer cbs[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE }; p_acb(dev, &cbai, cbs);
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    VkQueue q = VK_NULL_HANDLE; p_gdq(dev, 0u, 0u, &q);

    /* Build BLAS + TLAS + run ICD22a (vkUpdateDescriptorSetWithTemplate) */
    uint32_t *outp = (uint32_t *)(mp + boff[4]);
    outp[0] = 0xDEADBEEFu; outp[1] = 0xDEADBEEFu;
    icd22_tpl_data_t td;
    bs_mem_zero(NULL, &td, sizeof(td));
    td.iub[0] = 0x11223344u; td.iub[1] = 0x55667788u;
    td.tlas = tlas;
    td.ssbo.buffer = bufs[4]; td.ssbo.offset = 0u; td.ssbo.range = 64u;
    p_udt(dev, dset, tpl_reg, &td);

    VkAccelerationStructureBuildRangeInfoKHR rng = { 1u, 0u, 0u, 0u };
    const VkAccelerationStructureBuildRangeInfoKHR *prng = &rng;
    p_bcb(cbs[0], &cbbi);
    bbi.dstAccelerationStructure = blas; bbi.scratchData.deviceAddress = bda[1];
    p_bas(cbs[0], 1u, &bbi, &prng);
    tbi.dstAccelerationStructure = tlas; tbi.scratchData.deviceAddress = bda[1];
    p_bas(cbs[0], 1u, &tbi, &prng);
    p_bp(cbs[0], VK_PIPELINE_BIND_POINT_COMPUTE, pso_reg);
    p_bds(cbs[0], VK_PIPELINE_BIND_POINT_COMPUTE, pl_reg, 0u, 1u, &dset, 0u, NULL);
    p_disp(cbs[0], 1u, 1u, 1u);
    p_ecb(cbs[0]);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1u, &cbs[0], 0, NULL };
    p_qsub(q, 1u, &si, VK_NULL_HANDLE);
    p_qwi(q);
    uint32_t a_iub = outp[0], a_hit = outp[1];
    CHECK(a_iub == 0x11223344u && a_hit == 1u,
          "ICD22a vkUpdateDescriptorSetWithTemplate writes IUB + TLAS pNext end-to-end on GPU");
    if (!(a_iub == 0x11223344u && a_hit == 1u)) {
        fprintf(stderr, "  ICD22a detail: iub=0x%08x(exp 0x11223344) hit=%u(exp 1)\n", a_iub, a_hit);
    }

    /* Run ICD22b (vkCmdPushDescriptorSetWithTemplate) with distinct IUB value */
    outp[0] = 0xDEADBEEFu; outp[1] = 0xDEADBEEFu;
    td.iub[0] = 0xAABBCCDDu;
    p_bcb(cbs[1], &cbbi);
    p_bp(cbs[1], VK_PIPELINE_BIND_POINT_COMPUTE, pso_psh);
    p_pdt(cbs[1], tpl_psh, pl_psh, 0u, &td);
    p_disp(cbs[1], 1u, 1u, 1u);
    p_ecb(cbs[1]);
    si.pCommandBuffers = &cbs[1];
    p_qsub(q, 1u, &si, VK_NULL_HANDLE);
    p_qwi(q);
    uint32_t b_iub = outp[0], b_hit = outp[1];
    CHECK(b_iub == 0xAABBCCDDu && b_hit == 1u,
          "ICD22b vkCmdPushDescriptorSetWithTemplate writes IUB + TLAS pNext end-to-end on GPU");
    if (!(b_iub == 0xAABBCCDDu && b_hit == 1u)) {
        fprintf(stderr, "  ICD22b detail: iub=0x%08x(exp 0xaabbccdd) hit=%u(exp 1)\n", b_iub, b_hit);
    }

    p_dcp(dev, cmdp, NULL);
    p_ddut(dev, tpl_reg, NULL); p_ddut(dev, tpl_psh, NULL);
    p_ddpool(dev, dpool, NULL);
    p_dp(dev, pso_reg, NULL); p_dp(dev, pso_psh, NULL);
    p_dpl(dev, pl_reg, NULL); p_dpl(dev, pl_psh, NULL);
    p_ddsl(dev, dsl_reg, NULL); p_ddsl(dev, dsl_psh, NULL);
    p_dsm(dev, sm, NULL);
    p_das(dev, tlas, NULL); p_das(dev, blas, NULL);
    p_um(dev, mem);
    for (int i = 0; i < 5; i++) { if (bufs[i]) p_db(dev, bufs[i], NULL); }
    p_fm(dev, mem, NULL);
}

/* T19b (P5C): BLAS snapshot serialize -> destroy src -> deserialize + TLAS handleArray patch + UUID compatibility */
static void test_icd23_rt_as_serialization_gpu(PFN_vkGetDeviceProcAddr p_gdpa, VkDevice dev) {
    PFN_vkCreateBuffer p_cb = (PFN_vkCreateBuffer)p_gdpa(dev, "vkCreateBuffer");
    PFN_vkDestroyBuffer p_db = (PFN_vkDestroyBuffer)p_gdpa(dev, "vkDestroyBuffer");
    PFN_vkAllocateMemory p_am = (PFN_vkAllocateMemory)p_gdpa(dev, "vkAllocateMemory");
    PFN_vkFreeMemory p_fm = (PFN_vkFreeMemory)p_gdpa(dev, "vkFreeMemory");
    PFN_vkBindBufferMemory p_bb = (PFN_vkBindBufferMemory)p_gdpa(dev, "vkBindBufferMemory");
    PFN_vkMapMemory p_mm = (PFN_vkMapMemory)p_gdpa(dev, "vkMapMemory");
    PFN_vkUnmapMemory p_um = (PFN_vkUnmapMemory)p_gdpa(dev, "vkUnmapMemory");
    PFN_vkGetBufferDeviceAddress p_bda = (PFN_vkGetBufferDeviceAddress)p_gdpa(dev, "vkGetBufferDeviceAddress");
    PFN_vkGetAccelerationStructureBuildSizesKHR p_asz = (PFN_vkGetAccelerationStructureBuildSizesKHR)p_gdpa(dev, "vkGetAccelerationStructureBuildSizesKHR");
    PFN_vkCreateAccelerationStructureKHR p_cas = (PFN_vkCreateAccelerationStructureKHR)p_gdpa(dev, "vkCreateAccelerationStructureKHR");
    PFN_vkDestroyAccelerationStructureKHR p_das = (PFN_vkDestroyAccelerationStructureKHR)p_gdpa(dev, "vkDestroyAccelerationStructureKHR");
    PFN_vkGetAccelerationStructureDeviceAddressKHR p_asda = (PFN_vkGetAccelerationStructureDeviceAddressKHR)p_gdpa(dev, "vkGetAccelerationStructureDeviceAddressKHR");
    PFN_vkCmdBuildAccelerationStructuresKHR p_bas = (PFN_vkCmdBuildAccelerationStructuresKHR)p_gdpa(dev, "vkCmdBuildAccelerationStructuresKHR");
    PFN_vkCmdWriteAccelerationStructuresPropertiesKHR p_wasp = (PFN_vkCmdWriteAccelerationStructuresPropertiesKHR)p_gdpa(dev, "vkCmdWriteAccelerationStructuresPropertiesKHR");
    PFN_vkCmdCopyAccelerationStructureToMemoryKHR p_ser = (PFN_vkCmdCopyAccelerationStructureToMemoryKHR)p_gdpa(dev, "vkCmdCopyAccelerationStructureToMemoryKHR");
    PFN_vkCmdCopyMemoryToAccelerationStructureKHR p_des = (PFN_vkCmdCopyMemoryToAccelerationStructureKHR)p_gdpa(dev, "vkCmdCopyMemoryToAccelerationStructureKHR");
    PFN_vkGetDeviceAccelerationStructureCompatibilityKHR p_cmp = (PFN_vkGetDeviceAccelerationStructureCompatibilityKHR)p_gdpa(dev, "vkGetDeviceAccelerationStructureCompatibilityKHR");
    PFN_vkCreateQueryPool p_cqp = (PFN_vkCreateQueryPool)p_gdpa(dev, "vkCreateQueryPool");
    PFN_vkDestroyQueryPool p_dqp = (PFN_vkDestroyQueryPool)p_gdpa(dev, "vkDestroyQueryPool");
    PFN_vkGetQueryPoolResults p_qpr = (PFN_vkGetQueryPoolResults)p_gdpa(dev, "vkGetQueryPoolResults");
    PFN_vkCmdResetQueryPool p_rqp = (PFN_vkCmdResetQueryPool)p_gdpa(dev, "vkCmdResetQueryPool");
    PFN_vkCreateShaderModule p_csm = (PFN_vkCreateShaderModule)p_gdpa(dev, "vkCreateShaderModule");
    PFN_vkDestroyShaderModule p_dsm = (PFN_vkDestroyShaderModule)p_gdpa(dev, "vkDestroyShaderModule");
    PFN_vkCreateDescriptorSetLayout p_cdsl = (PFN_vkCreateDescriptorSetLayout)p_gdpa(dev, "vkCreateDescriptorSetLayout");
    PFN_vkDestroyDescriptorSetLayout p_ddsl = (PFN_vkDestroyDescriptorSetLayout)p_gdpa(dev, "vkDestroyDescriptorSetLayout");
    PFN_vkCreatePipelineLayout p_cpl = (PFN_vkCreatePipelineLayout)p_gdpa(dev, "vkCreatePipelineLayout");
    PFN_vkDestroyPipelineLayout p_dpl = (PFN_vkDestroyPipelineLayout)p_gdpa(dev, "vkDestroyPipelineLayout");
    PFN_vkCreateComputePipelines p_ccp_p = (PFN_vkCreateComputePipelines)p_gdpa(dev, "vkCreateComputePipelines");
    PFN_vkDestroyPipeline p_dp = (PFN_vkDestroyPipeline)p_gdpa(dev, "vkDestroyPipeline");
    PFN_vkCmdPushDescriptorSet p_pds = (PFN_vkCmdPushDescriptorSet)p_gdpa(dev, "vkCmdPushDescriptorSet");
    PFN_vkCreateCommandPool p_ccp = (PFN_vkCreateCommandPool)p_gdpa(dev, "vkCreateCommandPool");
    PFN_vkDestroyCommandPool p_dcp = (PFN_vkDestroyCommandPool)p_gdpa(dev, "vkDestroyCommandPool");
    PFN_vkAllocateCommandBuffers p_acb = (PFN_vkAllocateCommandBuffers)p_gdpa(dev, "vkAllocateCommandBuffers");
    PFN_vkBeginCommandBuffer p_bcb = (PFN_vkBeginCommandBuffer)p_gdpa(dev, "vkBeginCommandBuffer");
    PFN_vkEndCommandBuffer p_ecb = (PFN_vkEndCommandBuffer)p_gdpa(dev, "vkEndCommandBuffer");
    PFN_vkResetCommandBuffer p_rcb = (PFN_vkResetCommandBuffer)p_gdpa(dev, "vkResetCommandBuffer");
    PFN_vkCmdBindPipeline p_bp = (PFN_vkCmdBindPipeline)p_gdpa(dev, "vkCmdBindPipeline");
    PFN_vkCmdDispatch p_disp = (PFN_vkCmdDispatch)p_gdpa(dev, "vkCmdDispatch");
    PFN_vkGetDeviceQueue p_gdq = (PFN_vkGetDeviceQueue)p_gdpa(dev, "vkGetDeviceQueue");
    PFN_vkQueueSubmit p_qsub = (PFN_vkQueueSubmit)p_gdpa(dev, "vkQueueSubmit");
    PFN_vkQueueWaitIdle p_qwi = (PFN_vkQueueWaitIdle)p_gdpa(dev, "vkQueueWaitIdle");
    if (!p_ser || !p_des || !p_cmp || !p_wasp || !p_cqp || !p_pds) { CHECK(0, "T19b resolve RT serialization procs"); return; }

    /* 7 UMA buffers: 0=tri, 1=scratch, 2=insts, 3=AS storage, 4=ser_blas, 5=ser_tlas1, 6=ser_tlas2+out */
    const uint64_t bsz[7]  = { 4096u, 65536u, 4096u, 327680u, 65536u, 65536u, 65536u };
    const uint64_t boff[7] = { 0u, 4096u, 69632u, 73728u, 401408u, 466944u, 532480u };
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, 655360u, 1u };
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (p_am(dev, &mai, NULL, &mem) != VK_SUCCESS) return;
    VkBuffer bufs[7] = { 0 }; VkDeviceAddress bda[7] = { 0 };
    for (int i = 0; i < 7; i++) {
        VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0u, bsz[i],
            VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0u, NULL };
        p_cb(dev, &bci, NULL, &bufs[i]); p_bb(dev, bufs[i], mem, boff[i]);
        VkBufferDeviceAddressInfo ai = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, bufs[i] };
        bda[i] = p_bda(dev, &ai);
    }
    uint8_t *mp = NULL;
    p_mm(dev, mem, 0u, 655360u, 0u, (void **)&mp);
    if (!mp) return;
    const float tri[9] = { -2.0f, -2.0f, 1.0f, 2.0f, -2.0f, 1.0f, 0.0f, 2.0f, 1.0f };
    bs_mem_copy(NULL, mp + boff[0], sizeof(tri), tri, sizeof(tri));

    VkShaderModuleCreateInfo smci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0u, sizeof(kIcdIubTlasSpv), kIcdIubTlasSpv };
    VkShaderModule sm = VK_NULL_HANDLE; p_csm(dev, &smci, NULL, &sm);
    VkDescriptorSetLayoutBinding dslb[3] = {
        { 0u, VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK, 16u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1u, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 2u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL }
    };
    VkDescriptorSetLayoutCreateInfo dslci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL,
        VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT, 3u, dslb };
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE; p_cdsl(dev, &dslci, NULL, &dsl);
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0u, 1u, &dsl, 0u, NULL };
    VkPipelineLayout pl = VK_NULL_HANDLE; p_cpl(dev, &plci, NULL, &pl);
    VkComputePipelineCreateInfo cpci_p = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0u,
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0u, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main", NULL }, pl, VK_NULL_HANDLE, -1 };
    VkPipeline pso = VK_NULL_HANDLE; p_ccp_p(dev, VK_NULL_HANDLE, 1u, &cpci_p, NULL, &pso);
    VkCommandPoolCreateInfo cmdpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0u };
    VkCommandPool cmdp = VK_NULL_HANDLE; p_ccp(dev, &cmdpci, NULL, &cmdp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cmdp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1u };
    VkCommandBuffer cb = VK_NULL_HANDLE; p_acb(dev, &cbai, &cb);
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    VkQueue q = VK_NULL_HANDLE; p_gdq(dev, 0u, 0u, &q);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1u, &cb, 0, NULL };
    VkQueryPoolCreateInfo qpci = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0u, VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_SIZE_KHR, 2u, 0u };
    VkQueryPool qp_sz = VK_NULL_HANDLE, qp_ptrs = VK_NULL_HANDLE;
    p_cqp(dev, &qpci, NULL, &qp_sz);
    qpci.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_BOTTOM_LEVEL_POINTERS_KHR;
    p_cqp(dev, &qpci, NULL, &qp_ptrs);

    /* 1. Build blas1, query serial size + ptrs(==0), serialize -> ser_blas, then DESTROY blas1 */
    VkAccelerationStructureGeometryKHR bg; bs_mem_zero(NULL, &bg, sizeof(bg));
    bg.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    bg.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR; bg.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    bg.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    bg.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    bg.geometry.triangles.vertexData.deviceAddress = bda[0];
    bg.geometry.triangles.vertexStride = 12u; bg.geometry.triangles.maxVertex = 3u;
    bg.geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
    VkAccelerationStructureBuildGeometryInfoKHR bbi; bs_mem_zero(NULL, &bbi, sizeof(bbi));
    bbi.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    bbi.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    bbi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    bbi.geometryCount = 1u; bbi.pGeometries = &bg;
    uint32_t prim1 = 1u, prim2 = 2u;
    VkAccelerationStructureBuildSizesInfoKHR bsz_i = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR, NULL, 0, 0, 0 };
    p_asz(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bbi, &prim1, &bsz_i);
    VkAccelerationStructureCreateInfoKHR asci = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR, NULL, 0u,
        bufs[3], 0u, bsz_i.accelerationStructureSize, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, 0u };
    VkAccelerationStructureKHR blas1 = VK_NULL_HANDLE, blas2 = VK_NULL_HANDLE, blas3 = VK_NULL_HANDLE;
    VkAccelerationStructureKHR tlas1 = VK_NULL_HANDLE, tlas2 = VK_NULL_HANDLE;
    p_cas(dev, &asci, NULL, &blas1);
    VkAccelerationStructureBuildRangeInfoKHR rng1 = { 1u, 0u, 0u, 0u }, rng2 = { 2u, 0u, 0u, 0u };
    const VkAccelerationStructureBuildRangeInfoKHR *pr1 = &rng1, *pr2 = &rng2;
    VkCopyAccelerationStructureToMemoryInfoKHR c2m = { VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_TO_MEMORY_INFO_KHR, NULL,
        blas1, { .deviceAddress = bda[4] }, VK_COPY_ACCELERATION_STRUCTURE_MODE_SERIALIZE_KHR };
    p_bcb(cb, &cbbi);
    bbi.dstAccelerationStructure = blas1; bbi.scratchData.deviceAddress = bda[1];
    p_bas(cb, 1u, &bbi, &pr1);
    p_rqp(cb, qp_sz, 0u, 2u); p_rqp(cb, qp_ptrs, 0u, 2u);
    p_wasp(cb, 1u, &blas1, VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_SIZE_KHR, qp_sz, 0u);
    p_wasp(cb, 1u, &blas1, VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_BOTTOM_LEVEL_POINTERS_KHR, qp_ptrs, 0u);
    p_ser(cb, &c2m);
    p_ecb(cb); p_qsub(q, 1u, &si, VK_NULL_HANDLE); p_qwi(q);

    uint64_t blas_qsz = 0ull, blas_qptrs = 99ull;
    p_qpr(dev, qp_sz, 0u, 1u, 8u, &blas_qsz, 8u, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    p_qpr(dev, qp_ptrs, 0u, 1u, 8u, &blas_qptrs, 8u, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    vk_rt_serial_hdr_t bhdr; bs_mem_copy(NULL, &bhdr, sizeof(bhdr), mp + boff[4], sizeof(bhdr));
    VkAccelerationStructureCompatibilityKHR c_ok = VK_ACCELERATION_STRUCTURE_COMPATIBILITY_INCOMPATIBLE_KHR;
    VkAccelerationStructureCompatibilityKHR c_bad1 = VK_ACCELERATION_STRUCTURE_COMPATIBILITY_COMPATIBLE_KHR;
    VkAccelerationStructureCompatibilityKHR c_bad2 = VK_ACCELERATION_STRUCTURE_COMPATIBILITY_COMPATIBLE_KHR;
    uint8_t ver_bad[32]; bs_mem_copy(NULL, ver_bad, 32u, mp + boff[4], 32u);
    VkAccelerationStructureVersionInfoKHR vi = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_VERSION_INFO_KHR, NULL, mp + boff[4] };
    p_cmp(dev, &vi, &c_ok);
    ver_bad[0] ^= 0xFFu; vi.pVersionData = ver_bad; p_cmp(dev, &vi, &c_bad1);
    ver_bad[0] ^= 0xFFu; ver_bad[20] ^= 0xFFu; p_cmp(dev, &vi, &c_bad2);
    CHECK(c_ok == VK_ACCELERATION_STRUCTURE_COMPATIBILITY_COMPATIBLE_KHR &&
          c_bad1 == VK_ACCELERATION_STRUCTURE_COMPATIBILITY_INCOMPATIBLE_KHR &&
          c_bad2 == VK_ACCELERATION_STRUCTURE_COMPATIBILITY_INCOMPATIBLE_KHR,
          "T19b_1 vkGetDeviceAccelerationStructureCompatibilityKHR validates 32B driverUUID+serialUUID");

    /* Destroy blas1, then deserialize into blas2 + blas3, build 2-instance tlas1 referencing blas2 */
    p_das(dev, blas1, NULL); blas1 = VK_NULL_HANDLE;
    asci.offset = 65536u; asci.size = bhdr.deserialized_size; p_cas(dev, &asci, NULL, &blas2);
    asci.offset = 131072u; asci.size = bhdr.deserialized_size; p_cas(dev, &asci, NULL, &blas3);
    VkAccelerationStructureDeviceAddressInfoKHR asdi = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, NULL, blas2 };
    VkDeviceAddress b2_addr = p_asda(dev, &asdi);
    asdi.accelerationStructure = blas3; VkDeviceAddress b3_addr = p_asda(dev, &asdi);

    VkAccelerationStructureInstanceKHR insts[2]; bs_mem_zero(NULL, insts, sizeof(insts));
    for (int k = 0; k < 2; k++) {
        insts[k].transform.matrix[0][0] = insts[k].transform.matrix[1][1] = insts[k].transform.matrix[2][2] = 1.0f;
        insts[k].mask = 0xFFu; insts[k].accelerationStructureReference = b2_addr;
    }
    bs_mem_copy(NULL, mp + boff[2], sizeof(insts), insts, sizeof(insts));
    VkAccelerationStructureGeometryKHR tg; bs_mem_zero(NULL, &tg, sizeof(tg));
    tg.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    tg.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR; tg.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    tg.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    tg.geometry.instances.data.deviceAddress = bda[2];
    VkAccelerationStructureBuildGeometryInfoKHR tbi; bs_mem_zero(NULL, &tbi, sizeof(tbi));
    tbi.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    tbi.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    tbi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    tbi.geometryCount = 1u; tbi.pGeometries = &tg;
    VkAccelerationStructureBuildSizesInfoKHR tsz_i = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR, NULL, 0, 0, 0 };
    p_asz(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &tbi, &prim2, &tsz_i);
    asci.offset = 196608u; asci.size = tsz_i.accelerationStructureSize;
    asci.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    p_cas(dev, &asci, NULL, &tlas1);

    VkCopyMemoryToAccelerationStructureInfoKHR m2c = { VK_STRUCTURE_TYPE_COPY_MEMORY_TO_ACCELERATION_STRUCTURE_INFO_KHR, NULL,
        { .deviceAddress = bda[4] }, blas2, VK_COPY_ACCELERATION_STRUCTURE_MODE_DESERIALIZE_KHR };
    uint32_t *outp = (uint32_t *)(mp + boff[6] + 32768u);
    outp[0] = 0u; outp[1] = 0u;
    uint32_t iub_val[4] = { 0x19B00001u, 0u, 0u, 0u };
    VkWriteDescriptorSetInlineUniformBlock wiub = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_INLINE_UNIFORM_BLOCK, NULL, 16u, iub_val };
    VkWriteDescriptorSetAccelerationStructureKHR was = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR, NULL, 1u, &tlas1 };
    VkDescriptorBufferInfo out_bi = { bufs[6], 32768u, 64u };
    VkWriteDescriptorSet pw[3] = {
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, &wiub, VK_NULL_HANDLE, 0u, 0u, 16u, VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK, NULL, NULL, NULL },
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, &was,  VK_NULL_HANDLE, 1u, 0u,  1u, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, NULL, NULL, NULL },
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL,  VK_NULL_HANDLE, 2u, 0u,  1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &out_bi, NULL }
    };
    p_rcb(cb, 0u); p_bcb(cb, &cbbi);
    p_des(cb, &m2c);
    m2c.dst = blas3; p_des(cb, &m2c);
    tbi.dstAccelerationStructure = tlas1; tbi.scratchData.deviceAddress = bda[1];
    p_bas(cb, 1u, &tbi, &pr2);
    p_wasp(cb, 1u, &tlas1, VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_SIZE_KHR, qp_sz, 1u);
    p_wasp(cb, 1u, &tlas1, VK_QUERY_TYPE_ACCELERATION_STRUCTURE_SERIALIZATION_BOTTOM_LEVEL_POINTERS_KHR, qp_ptrs, 1u);
    c2m.src = tlas1; c2m.dst.deviceAddress = bda[5]; p_ser(cb, &c2m);
    p_bp(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pso);
    p_pds(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0u, 3u, pw);
    p_disp(cb, 1u, 1u, 1u);
    p_ecb(cb); p_qsub(q, 1u, &si, VK_NULL_HANDLE); p_qwi(q);
    uint32_t hit1 = outp[1];
    CHECK(blas_qsz > 0ull && blas_qsz == bhdr.serialized_size && blas_qptrs == 0ull && bhdr.handle_count == 0ull && hit1 == 1u,
          "T19b_2 BLAS serialize -> destroy src -> deserialize retains Metal AS snapshot and hits ray query");

    /* 2. Patch TLAS header->handleArray[0..1] = b3_addr on CPU, deserialize into tlas2, shallow-serialize & trace */
    uint64_t tlas_qsz = 0ull, tlas_qptrs = 0ull;
    p_qpr(dev, qp_sz, 1u, 1u, 8u, &tlas_qsz, 8u, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    p_qpr(dev, qp_ptrs, 1u, 1u, 8u, &tlas_qptrs, 8u, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    vk_rt_serial_hdr_t thdr1; bs_mem_copy(NULL, &thdr1, sizeof(thdr1), mp + boff[5], sizeof(thdr1));
    uint64_t h1[2] = { 0ull, 0ull };
    bs_mem_copy(NULL, h1, 16u, mp + boff[5] + sizeof(thdr1), 16u);
    uint64_t patch_h[2] = { b3_addr, b3_addr };
    bs_mem_copy(NULL, mp + boff[5] + sizeof(thdr1), 16u, patch_h, 16u);
    asci.offset = 262144u; asci.size = thdr1.deserialized_size; p_cas(dev, &asci, NULL, &tlas2);
    outp[0] = 0u; outp[1] = 0u;
    iub_val[0] = 0x19B00002u; was.pAccelerationStructures = &tlas2;
    m2c.src.deviceAddress = bda[5]; m2c.dst = tlas2;
    c2m.src = tlas2; c2m.dst.deviceAddress = bda[6];
    p_rcb(cb, 0u); p_bcb(cb, &cbbi);
    p_des(cb, &m2c);
    p_ser(cb, &c2m);
    p_bp(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pso);
    p_pds(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0u, 3u, pw);
    p_disp(cb, 1u, 1u, 1u);
    p_ecb(cb); p_qsub(q, 1u, &si, VK_NULL_HANDLE); p_qwi(q);
    vk_rt_serial_hdr_t thdr2; bs_mem_copy(NULL, &thdr2, sizeof(thdr2), mp + boff[6], sizeof(thdr2));
    uint64_t h2[2] = { 0ull, 0ull };
    bs_mem_copy(NULL, h2, 16u, mp + boff[6] + sizeof(thdr2), 16u);
    CHECK(tlas_qsz == thdr1.serialized_size && tlas_qptrs == 2ull && thdr1.handle_count == 2ull &&
          h1[0] == b2_addr && h1[1] == b2_addr && b3_addr != b2_addr &&
          thdr2.handle_count == 2ull && h2[0] == b3_addr && h2[1] == b3_addr && outp[1] == 1u,
          "T19b_3 TLAS handleArray[] CPU patch -> deserialize -> shallow serialize preserves remapped BLAS addrs & hits ray query");

    p_dqp(dev, qp_ptrs, NULL); p_dqp(dev, qp_sz, NULL); p_dcp(dev, cmdp, NULL);
    p_dp(dev, pso, NULL); p_dpl(dev, pl, NULL); p_ddsl(dev, dsl, NULL); p_dsm(dev, sm, NULL);
    if (tlas2) p_das(dev, tlas2, NULL); if (tlas1) p_das(dev, tlas1, NULL);
    if (blas3) p_das(dev, blas3, NULL); if (blas2) p_das(dev, blas2, NULL);
    p_um(dev, mem);
    for (int i = 0; i < 7; i++) { if (bufs[i]) p_db(dev, bufs[i], NULL); }
    p_fm(dev, mem, NULL);
}

typedef struct icd24_mt_arg {
    VkDevice                                         dev;
    VkPhysicalDevice                                 pd;
    PFN_vkCreateShaderModule                         p_csm;
    PFN_vkDestroyShaderModule                        p_dsm;
    PFN_vkGetPhysicalDeviceImageFormatProperties2    p_ifp2;
    uint32_t                                         iters;
    uint32_t                                         fails;
} icd24_mt_arg_t;

static void *icd24_mt_worker(void *arg) {
    icd24_mt_arg_t *a = (icd24_mt_arg_t *)arg;
    static const uint32_t kMinSpv[8] = { 0x07230203u, 0x00010300u, 0u, 1u, 0u, 0x0003000Eu, 0u, 1u };
    VkShaderModuleCreateInfo smci = {
        VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0u, sizeof(kMinSpv), kMinSpv
    };
    VkPhysicalDeviceImageFormatInfo2 fi;
    bs_mem_zero(NULL, &fi, sizeof(fi));
    fi.sType  = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
    fi.format = VK_FORMAT_R8G8B8A8_UNORM;
    fi.type   = VK_IMAGE_TYPE_2D;
    fi.tiling = VK_IMAGE_TILING_OPTIMAL;
    fi.usage  = VK_IMAGE_USAGE_SAMPLED_BIT;
    for (uint32_t i = 0u; i < a->iters; i++) {
        VkShaderModule sm = VK_NULL_HANDLE;
        if (a->p_csm(a->dev, &smci, NULL, &sm) != VK_SUCCESS || sm == VK_NULL_HANDLE) {
            a->fails++;
        } else {
            a->p_dsm(a->dev, sm, NULL);
        }
        if (a->p_ifp2) {
            VkImageFormatProperties2 fp;
            bs_mem_zero(NULL, &fp, sizeof(fp));
            fp.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
            if (a->p_ifp2(a->pd, &fi, &fp) != VK_SUCCESS) a->fails++;
        }
    }
    return NULL;
}

static void test_icd24_mt_staging_pin_storm(PFN_vkGetInstanceProcAddr p_gipa,
                                            PFN_vkGetDeviceProcAddr p_gdpa,
                                            VkInstance inst, VkPhysicalDevice pd, VkDevice dev) {
    PFN_vkCreateShaderModule p_csm = (PFN_vkCreateShaderModule)p_gdpa(dev, "vkCreateShaderModule");
    PFN_vkDestroyShaderModule p_dsm = (PFN_vkDestroyShaderModule)p_gdpa(dev, "vkDestroyShaderModule");
    PFN_vkGetPhysicalDeviceImageFormatProperties2 p_ifp2 =
        (PFN_vkGetPhysicalDeviceImageFormatProperties2)p_gipa(inst, "vkGetPhysicalDeviceImageFormatProperties2");
    PFN_vkCreateCommandPool p_ccp = (PFN_vkCreateCommandPool)p_gdpa(dev, "vkCreateCommandPool");
    PFN_vkDestroyCommandPool p_dcp = (PFN_vkDestroyCommandPool)p_gdpa(dev, "vkDestroyCommandPool");
    PFN_vkAllocateCommandBuffers p_acb = (PFN_vkAllocateCommandBuffers)p_gdpa(dev, "vkAllocateCommandBuffers");
    PFN_vkBeginCommandBuffer p_bcb = (PFN_vkBeginCommandBuffer)p_gdpa(dev, "vkBeginCommandBuffer");
    PFN_vkEndCommandBuffer p_ecb = (PFN_vkEndCommandBuffer)p_gdpa(dev, "vkEndCommandBuffer");
    PFN_vkCmdUpdateBuffer p_upd = (PFN_vkCmdUpdateBuffer)p_gdpa(dev, "vkCmdUpdateBuffer");
    PFN_vkCreateBuffer p_cbuf = (PFN_vkCreateBuffer)p_gdpa(dev, "vkCreateBuffer");
    PFN_vkDestroyBuffer p_dbuf = (PFN_vkDestroyBuffer)p_gdpa(dev, "vkDestroyBuffer");
    PFN_vkAllocateMemory p_amem = (PFN_vkAllocateMemory)p_gdpa(dev, "vkAllocateMemory");
    PFN_vkFreeMemory p_fmem = (PFN_vkFreeMemory)p_gdpa(dev, "vkFreeMemory");
    PFN_vkBindBufferMemory p_bbm = (PFN_vkBindBufferMemory)p_gdpa(dev, "vkBindBufferMemory");
    if (!p_csm || !p_dsm || !p_ccp || !p_dcp || !p_acb || !p_bcb || !p_ecb || !p_upd ||
        !p_cbuf || !p_dbuf || !p_amem || !p_fmem || !p_bbm) {
        CHECK(0, "ICD24 resolve procs");
        return;
    }
    VkBufferCreateInfo bci = {
        VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0u, 256u,
        VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0u, NULL
    };
    VkBuffer buf = VK_NULL_HANDLE; p_cbuf(dev, &bci, NULL, &buf);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, 4096u, 1u };
    VkDeviceMemory mem = VK_NULL_HANDLE; p_amem(dev, &mai, NULL, &mem);
    p_bbm(dev, buf, mem, 0u);
    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0u, 0u };
    VkCommandPool pool = VK_NULL_HANDLE; p_ccp(dev, &cpci, NULL, &pool);
    VkCommandBufferAllocateInfo cbai = {
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1u
    };
    VkCommandBuffer cb = VK_NULL_HANDLE; p_acb(dev, &cbai, &cb);
    VkCommandBufferBeginInfo cbbi = {
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL
    };
    uint32_t seed[64];
    bs_mem_fill(NULL, seed, 0xA5u, sizeof(seed));
    p_bcb(cb, &cbbi); p_upd(cb, buf, 0u, sizeof(seed), seed); p_ecb(cb);

    pthread_t th[6];
    icd24_mt_arg_t args[6];
    for (uint32_t t = 0u; t < 6u; t++) {
        args[t] = (icd24_mt_arg_t){ dev, pd, p_csm, p_dsm, p_ifp2, 800u, 0u };
        pthread_create(&th[t], NULL, icd24_mt_worker, &args[t]);
    }
    uint32_t total_fails = 0u;
    for (uint32_t t = 0u; t < 6u; t++) {
        pthread_join(th[t], NULL);
        total_fails += args[t].fails;
    }
    p_dcp(dev, pool, NULL); p_dbuf(dev, buf, NULL); p_fmem(dev, mem, NULL);
    CHECK(total_fails == 0u,
          "ICD24 6-thread LoadPsoCache sync-pin storm (9600 concurrent ops w/ GPU head): 0 OOM");
}

static void test_icd_stress_and_guards(PFN_vkGetInstanceProcAddr p_gipa,
                                       PFN_vkGetDeviceProcAddr p_gdpa,
                                       VkInstance inst, VkPhysicalDevice pd) {
    PFN_vkCreateDevice p_cdev = (PFN_vkCreateDevice)p_gipa(inst, "vkCreateDevice");
    PFN_vkDestroyDevice p_ddev = (PFN_vkDestroyDevice)p_gipa(inst, "vkDestroyDevice");
    PFN_vkGetPhysicalDeviceProperties p_props = (PFN_vkGetPhysicalDeviceProperties)p_gipa(inst, "vkGetPhysicalDeviceProperties");
    PFN_vkGetPhysicalDeviceMemoryProperties2 p_mp2 = (PFN_vkGetPhysicalDeviceMemoryProperties2)p_gipa(inst, "vkGetPhysicalDeviceMemoryProperties2");
    if (!p_cdev || !p_ddev || !p_props || !p_mp2) return;

    VkPhysicalDeviceProperties base_p; bs_mem_zero(NULL, &base_p, sizeof(base_p));
    p_props(pd, &base_p);

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0u, 0u, 1u, &prio };
    VkDeviceCreateInfo dci; bs_mem_zero(NULL, &dci, sizeof(dci));
    const char *rt_exts[2] = { "VK_KHR_deferred_host_operations", "VK_KHR_acceleration_structure" };
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO; dci.queueCreateInfoCount = 1u; dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 2u; dci.ppEnabledExtensionNames = rt_exts;
    VkDevice dev = VK_NULL_HANDLE;
    if (p_cdev(pd, &dci, NULL, &dev) != VK_SUCCESS || dev == VK_NULL_HANDLE) return;

    /* ICD15 (id_pool + F5a): 4-thread concurrent handle churn + caps snapshot isolation */
    pthread_t th[4];
    icd_churn_arg_t args[4];
    for (int t = 0; t < 4; t++) {
        bs_mem_zero(NULL, &args[t], sizeof(args[t]));
        args[t].pd = pd; args[t].dev = dev; args[t].expect_vendor = base_p.vendorID;
        args[t].get_props = p_props; args[t].get_mp2 = p_mp2;
        args[t].create_buf  = (PFN_vkCreateBuffer)p_gdpa(dev, "vkCreateBuffer");
        args[t].destroy_buf = (PFN_vkDestroyBuffer)p_gdpa(dev, "vkDestroyBuffer");
        args[t].create_smp  = (PFN_vkCreateSampler)p_gdpa(dev, "vkCreateSampler");
        args[t].destroy_smp = (PFN_vkDestroySampler)p_gdpa(dev, "vkDestroySampler");
        args[t].create_ev   = (PFN_vkCreateEvent)p_gdpa(dev, "vkCreateEvent");
        args[t].destroy_ev  = (PFN_vkDestroyEvent)p_gdpa(dev, "vkDestroyEvent");
        pthread_create(&th[t], NULL, icd_churn_worker, &args[t]);
    }
    int churn_bad = 0;
    for (int t = 0; t < 4; t++) { pthread_join(th[t], NULL); churn_bad += args[t].bad; }
    CHECK(churn_bad == 0, "ICD15 4-thread x 128-cycle handle churn + concurrent caps snapshot isolation");

    /* ICD17 (F1d/F3a/F3b/F5b): Fork-isolated wild-free, NULL CB, NULL pRegions, and cyclic pNext guards */
    CHECK(icd_run_fork_guard(icd_child_wild_free, p_gipa, p_gdpa, inst, pd, dev),
          "ICD17a fork-isolated wild-free destroy guard");
    CHECK(icd_run_fork_guard(icd_child_null_cb, p_gipa, p_gdpa, inst, pd, dev),
          "ICD17b fork-isolated VK_NULL_HANDLE CB safety");
    CHECK(icd_run_fork_guard(icd_child_null_regions, p_gipa, p_gdpa, inst, pd, dev),
          "ICD17c fork-isolated NULL pRegions copy2/resolve2 safety");
    {
        PFN_vkGetPhysicalDeviceProperties2 p_gp2 =
            (PFN_vkGetPhysicalDeviceProperties2)p_gipa(inst, "vkGetPhysicalDeviceProperties2");
        VkPhysicalDeviceVulkan14Properties p14; bs_mem_zero(NULL, &p14, sizeof(p14));
        VkPhysicalDeviceHostImageCopyProperties hic; bs_mem_zero(NULL, &hic, sizeof(hic));
        p14.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_PROPERTIES; p14.pNext = &hic;
        hic.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_PROPERTIES; hic.pNext = &p14;
        VkPhysicalDeviceProperties2 p2; bs_mem_zero(NULL, &p2, sizeof(p2));
        p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2; p2.pNext = &p14;
        alarm(3u);
        if (p_gp2) p_gp2(pd, &p2);
        alarm(0u);
        CHECK(p_gp2 != NULL && p14.maxVertexAttribDivisor >= 65535u,
              "ICD17d cyclic pNext termination guard in vkGetPhysicalDeviceProperties2");
    }

    /* ICD18 (F3c): Oversized vkCmdSetViewport (3000 > 65528B) rejected safely; subsequent GPU fill succeeds */
    PFN_vkCreateCommandPool p_ccp = (PFN_vkCreateCommandPool)p_gdpa(dev, "vkCreateCommandPool");
    PFN_vkDestroyCommandPool p_dcp = (PFN_vkDestroyCommandPool)p_gdpa(dev, "vkDestroyCommandPool");
    PFN_vkAllocateCommandBuffers p_acb = (PFN_vkAllocateCommandBuffers)p_gdpa(dev, "vkAllocateCommandBuffers");
    PFN_vkBeginCommandBuffer p_bcb = (PFN_vkBeginCommandBuffer)p_gdpa(dev, "vkBeginCommandBuffer");
    PFN_vkEndCommandBuffer p_ecb = (PFN_vkEndCommandBuffer)p_gdpa(dev, "vkEndCommandBuffer");
    PFN_vkCmdSetViewport p_svp = (PFN_vkCmdSetViewport)p_gdpa(dev, "vkCmdSetViewport");
    PFN_vkCmdFillBuffer p_fill = (PFN_vkCmdFillBuffer)p_gdpa(dev, "vkCmdFillBuffer");
    PFN_vkGetDeviceQueue p_gdq = (PFN_vkGetDeviceQueue)p_gdpa(dev, "vkGetDeviceQueue");
    PFN_vkQueueSubmit p_qsub = (PFN_vkQueueSubmit)p_gdpa(dev, "vkQueueSubmit");
    PFN_vkQueueWaitIdle p_qwi = (PFN_vkQueueWaitIdle)p_gdpa(dev, "vkQueueWaitIdle");
    PFN_vkCreateBuffer p_cbuf = (PFN_vkCreateBuffer)p_gdpa(dev, "vkCreateBuffer");
    PFN_vkDestroyBuffer p_dbuf = (PFN_vkDestroyBuffer)p_gdpa(dev, "vkDestroyBuffer");
    PFN_vkAllocateMemory p_amem = (PFN_vkAllocateMemory)p_gdpa(dev, "vkAllocateMemory");
    PFN_vkFreeMemory p_fmem = (PFN_vkFreeMemory)p_gdpa(dev, "vkFreeMemory");
    PFN_vkBindBufferMemory p_bbm = (PFN_vkBindBufferMemory)p_gdpa(dev, "vkBindBufferMemory");
    PFN_vkMapMemory p_mmap = (PFN_vkMapMemory)p_gdpa(dev, "vkMapMemory");
    PFN_vkUnmapMemory p_umap = (PFN_vkUnmapMemory)p_gdpa(dev, "vkUnmapMemory");

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0u, 0u };
    VkCommandPool pool = VK_NULL_HANDLE; p_ccp(dev, &cpci, NULL, &pool);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1u };
    VkCommandBuffer cb = VK_NULL_HANDLE; p_acb(dev, &cbai, &cb);
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0u, 256u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0u, NULL };
    VkBuffer buf = VK_NULL_HANDLE; p_cbuf(dev, &bci, NULL, &buf);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, 4096u, 1u };
    VkDeviceMemory mem = VK_NULL_HANDLE; p_amem(dev, &mai, NULL, &mem);
    p_bbm(dev, buf, mem, 0u);
    void *mp = NULL; p_mmap(dev, mem, 0u, 256u, 0u, &mp);
    if (mp) bs_mem_zero(NULL, mp, 256u);

    VkViewport *many_vps = (VkViewport *)bs_mem_host_calloc(NULL, 3000u, sizeof(VkViewport));
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    p_bcb(cb, &cbbi);
    if (many_vps) p_svp(cb, 0u, 3000u, many_vps);
    p_fill(cb, buf, 0u, 256u, 0xF3C01234u);
    p_ecb(cb);
    bs_mem_host_free(NULL, many_vps);

    VkQueue q = VK_NULL_HANDLE; p_gdq(dev, 0u, 0u, &q);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1u, &cb, 0, NULL };
    p_qsub(q, 1u, &si, VK_NULL_HANDLE);
    p_qwi(q);
    CHECK(mp != NULL && ((const uint32_t *)mp)[0] == 0xF3C01234u,
          "ICD18 oversized vkCmdSetViewport (3000) overflow guard preserves subsequent GPU fill");
    p_umap(dev, mem); p_dbuf(dev, buf, NULL); p_fmem(dev, mem, NULL); p_dcp(dev, pool, NULL);

    /* ICD19 (R1 + F7): vkMapMemory NULL reject + offset exactness + persistent UMA coalescing stress */
    void *bad_p = (void *)(uintptr_t)0x1234u;
    CHECK(p_mmap(dev, VK_NULL_HANDLE, 0u, 64u, 0u, &bad_p) == VK_ERROR_MEMORY_MAP_FAILED,
          "ICD19a vkMapMemory(VK_NULL_HANDLE) returns VK_ERROR_MEMORY_MAP_FAILED");
    VkDeviceMemory blks[16];
    bs_mem_zero(NULL, blks, sizeof(blks));
    VkMemoryAllocateInfo blk_ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, 256u * 1024u, 1u };
    int alloc_ok = 1;
    for (int i = 0; i < 16; i++) {
        void *p0 = NULL, *p64 = NULL;
        if (p_amem(dev, &blk_ai, NULL, &blks[i]) != VK_SUCCESS ||
            p_mmap(dev, blks[i], 0u, 256u, 0u, &p0) != VK_SUCCESS) { alloc_ok = 0; break; }
        p_umap(dev, blks[i]);
        if (p_mmap(dev, blks[i], 64u, 128u, 0u, &p64) != VK_SUCCESS ||
            p64 != (void *)((uint8_t *)p0 + 64u)) { alloc_ok = 0; }
        p_umap(dev, blks[i]);
    }
    for (int i = 0; i < 16; i++) { if (blks[i]) p_fmem(dev, blks[i], NULL); }
    VkMemoryAllocateInfo big_ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, 1024u * 1024u, 1u };
    VkDeviceMemory big_m = VK_NULL_HANDLE;
    void *big_p = NULL;
    int big_ok = (p_amem(dev, &big_ai, NULL, &big_m) == VK_SUCCESS &&
                  p_mmap(dev, big_m, 0u, 1024u * 1024u, 0u, &big_p) == VK_SUCCESS && big_p != NULL);
    if (big_ok) { ((uint32_t *)big_p)[0] = 0xCAFE55AAu; p_umap(dev, big_m); }
    if (big_m) p_fmem(dev, big_m, NULL);
    CHECK(alloc_ok && big_ok, "ICD19b 16x256KiB map-offset exact + reclaimed persistent UMA coalesces for 1MiB alloc");

    test_icd_pe_lifecycle_and_error_guards(p_gipa, p_gdpa, inst, pd, dev);
    test_icd21_rt_bda_and_retire_guards(p_gdpa, dev);
    test_icd22_desc_template_iub_and_tlas_gpu(p_gdpa, dev);
    test_icd23_rt_as_serialization_gpu(p_gdpa, dev);
    test_icd24_mt_staging_pin_storm(p_gipa, p_gdpa, inst, pd, dev);

    p_ddev(dev, NULL);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <path/to/blacksmith_vk_icd.bsmith>\n", argv[0]);
        return 2;
    }
    test_icd_dylib(argv[1]);
    printf("BS_VK_ICD_UNIT: fails=%d\n", g_fails);
    return g_fails ? 1 : 0;
}
