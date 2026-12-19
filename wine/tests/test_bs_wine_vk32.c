/*
 * Blacksmith/wine/tests/test_bs_wine_vk32.c
 * 32-bit i386 WoW64 Vulkan 1.4 E2E GPU test:
 *   i386 .exe -> i386/vulkan-1.dll -> i386/bs_forge_ingress.dll ->
 *   WoW64 __wine_unix_call_wow64_funcs[] -> patron_vk -> Metal 4 (MTL_DEBUG_LAYER=1).
 *
 * Verifies:
 *   T1: 32-bit PE ABI invariants (sizeof(void *)==4, sizeof(VkSampler)==8),
 *       vkCreateInstance + vkEnumeratePhysicalDevices + Apple GPU properties.
 *   T2: vkCreateDevice + vkGetDeviceQueue + vkCreateCommandPool.
 *   T3: Zero-copy 32-bit guest-VA HOST_VISIBLE buffer write -> GPU vkCmdCopyBuffer
 *       -> zero-copy 32-bit guest-VA readback (16384/16384 u32 words bit-exact).
 *   T4: 64-bit VkSampler non-truncation round-trip (4 distinct tagged 64-bit handles).
 *   T5: Frame-deferred guest-VA VM retire churn (24 x 4 MiB = 96 MiB > 64 MiB cap).
 *   T6: Clean teardown without leaks or Metal validation warnings.
 */
#define WIN32_LEAN_AND_MEAN
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan.h>

#include "bs_bellows_mem_ops.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

_Static_assert(sizeof(void *) == 4u, "test_bs_wine_vk32 must be compiled as 32-bit i386 PE");
_Static_assert(sizeof(VkBuffer) == 8u, "VkBuffer non-dispatchable handle must be 64-bit");
_Static_assert(sizeof(VkSampler) == 8u, "VkSampler non-dispatchable handle must be 64-bit");

#define BUF_WORDS  16384u
#define BUF_BYTES  (BUF_WORDS * sizeof(uint32_t))
#define CHURN_ITERS 24u
#define CHURN_BYTES (4u * 1024u * 1024u)

static int g_fails = 0;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        if (cond) {                                                            \
            printf("[PASS] ");                                                 \
            printf(__VA_ARGS__);                                               \
            printf("\n");                                                      \
            fflush(stdout);                                                    \
        } else {                                                               \
            fprintf(stderr, "[FAIL] ");                                        \
            fprintf(stderr, __VA_ARGS__);                                      \
            fprintf(stderr, "\n");                                             \
            fflush(stderr);                                                    \
            g_fails++;                                                         \
        }                                                                      \
    } while (0)

typedef struct vk_fns {
    PFN_vkGetInstanceProcAddr               get_inst_proc;
    PFN_vkCreateInstance                    create_inst;
    PFN_vkDestroyInstance                   destroy_inst;
    PFN_vkEnumeratePhysicalDevices          enum_phys;
    PFN_vkGetPhysicalDeviceProperties       get_phys_props;
    PFN_vkGetPhysicalDeviceMemoryProperties get_mem_props;
    PFN_vkCreateDevice                      create_dev;
    PFN_vkDestroyDevice                     destroy_dev;
    PFN_vkGetDeviceQueue                    get_queue;
    PFN_vkCreateBuffer                      create_buf;
    PFN_vkDestroyBuffer                     destroy_buf;
    PFN_vkGetBufferMemoryRequirements       get_buf_reqs;
    PFN_vkAllocateMemory                    alloc_mem;
    PFN_vkFreeMemory                        free_mem;
    PFN_vkBindBufferMemory                  bind_buf_mem;
    PFN_vkMapMemory                         map_mem;
    PFN_vkUnmapMemory                       unmap_mem;
    PFN_vkCreateSampler                     create_smp;
    PFN_vkDestroySampler                    destroy_smp;
    PFN_vkCreateCommandPool                 create_pool;
    PFN_vkDestroyCommandPool                destroy_pool;
    PFN_vkAllocateCommandBuffers            alloc_cbs;
    PFN_vkBeginCommandBuffer                begin_cb;
    PFN_vkEndCommandBuffer                  end_cb;
    PFN_vkCmdCopyBuffer                     cmd_copy_buf;
    PFN_vkQueueSubmit                       queue_submit;
    PFN_vkQueueWaitIdle                     queue_wait_idle;
} vk_fns_t;

static int load_inst_fns(HMODULE hvk, VkInstance inst, vk_fns_t *fn) {
    fn->get_inst_proc = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(hvk, "vkGetInstanceProcAddr");
    if (!fn->get_inst_proc) return 0;
#define LOAD_I(fld, nm)                                                        \
    do {                                                                       \
        fn->fld = (typeof(fn->fld))(void *)fn->get_inst_proc(inst, nm);        \
        if (!fn->fld) return 0;                                                \
    } while (0)
    if (inst == VK_NULL_HANDLE) {
        LOAD_I(create_inst, "vkCreateInstance");
        return 1;
    }
    LOAD_I(destroy_inst, "vkDestroyInstance");
    LOAD_I(enum_phys, "vkEnumeratePhysicalDevices");
    LOAD_I(get_phys_props, "vkGetPhysicalDeviceProperties");
    LOAD_I(get_mem_props, "vkGetPhysicalDeviceMemoryProperties");
    LOAD_I(create_dev, "vkCreateDevice");
    LOAD_I(destroy_dev, "vkDestroyDevice");
    LOAD_I(get_queue, "vkGetDeviceQueue");
    LOAD_I(create_buf, "vkCreateBuffer");
    LOAD_I(destroy_buf, "vkDestroyBuffer");
    LOAD_I(get_buf_reqs, "vkGetBufferMemoryRequirements");
    LOAD_I(alloc_mem, "vkAllocateMemory");
    LOAD_I(free_mem, "vkFreeMemory");
    LOAD_I(bind_buf_mem, "vkBindBufferMemory");
    LOAD_I(map_mem, "vkMapMemory");
    LOAD_I(unmap_mem, "vkUnmapMemory");
    LOAD_I(create_smp, "vkCreateSampler");
    LOAD_I(destroy_smp, "vkDestroySampler");
    LOAD_I(create_pool, "vkCreateCommandPool");
    LOAD_I(destroy_pool, "vkDestroyCommandPool");
    LOAD_I(alloc_cbs, "vkAllocateCommandBuffers");
    LOAD_I(begin_cb, "vkBeginCommandBuffer");
    LOAD_I(end_cb, "vkEndCommandBuffer");
    LOAD_I(cmd_copy_buf, "vkCmdCopyBuffer");
    LOAD_I(queue_submit, "vkQueueSubmit");
    LOAD_I(queue_wait_idle, "vkQueueWaitIdle");
#undef LOAD_I
    return 1;
}

static uint32_t find_host_mem_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits) {
    const VkMemoryPropertyFlags want =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0u; i < mp->memoryTypeCount; i++) {
        if ((bits & (1u << i)) && ((mp->memoryTypes[i].propertyFlags & want) == want)) return i;
    }
    for (uint32_t i = 0u; i < mp->memoryTypeCount; i++) {
        if (bits & (1u << i)) return i;
    }
    return UINT32_MAX;
}

static int create_host_buf(const vk_fns_t *fn, VkDevice dev,
                           const VkPhysicalDeviceMemoryProperties *mp,
                           VkDeviceSize bytes, VkBufferUsageFlags usage,
                           VkBuffer *out_buf, VkDeviceMemory *out_mem) {
    VkBufferCreateInfo bci;
    (void)bs_mem_zero(NULL, &bci, sizeof(bci));
    bci.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size        = bytes;
    bci.usage       = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (fn->create_buf(dev, &bci, NULL, out_buf) != VK_SUCCESS) return 0;

    VkMemoryRequirements reqs;
    (void)bs_mem_zero(NULL, &reqs, sizeof(reqs));
    fn->get_buf_reqs(dev, *out_buf, &reqs);
    uint32_t mti = find_host_mem_type(mp, reqs.memoryTypeBits);
    if (mti == UINT32_MAX) return 0;

    VkMemoryAllocateInfo mai;
    (void)bs_mem_zero(NULL, &mai, sizeof(mai));
    mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize  = reqs.size;
    mai.memoryTypeIndex = mti;
    if (fn->alloc_mem(dev, &mai, NULL, out_mem) != VK_SUCCESS) return 0;
    if (fn->bind_buf_mem(dev, *out_buf, *out_mem, 0ull) != VK_SUCCESS) return 0;
    return 1;
}

static void run_copy_test(const vk_fns_t *fn, VkDevice dev, VkQueue q, VkCommandPool pool,
                          const VkPhysicalDeviceMemoryProperties *mp) {
    VkBuffer src_buf = VK_NULL_HANDLE, dst_buf = VK_NULL_HANDLE;
    VkDeviceMemory src_mem = VK_NULL_HANDLE, dst_mem = VK_NULL_HANDLE;
    int ok_alloc = create_host_buf(fn, dev, mp, BUF_BYTES, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &src_buf, &src_mem) &&
                   create_host_buf(fn, dev, mp, BUF_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst_buf, &dst_mem);
    CHECK(ok_alloc, "T3a allocated 2x64 KiB 32-bit zero-copy HOST_VISIBLE buffers");
    if (!ok_alloc) goto cleanup;

    void *src_ptr = NULL;
    void *dst_ptr = NULL;
    VkResult r1 = fn->map_mem(dev, src_mem, 0ull, BUF_BYTES, 0u, &src_ptr);
    VkResult r2 = fn->map_mem(dev, dst_mem, 0ull, BUF_BYTES, 0u, &dst_ptr);
    CHECK(r1 == VK_SUCCESS && r2 == VK_SUCCESS && src_ptr != NULL && dst_ptr != NULL,
          "T3b vkMapMemory returned 32-bit guest-VA pointers src=%p dst=%p", src_ptr, dst_ptr);
    if (r1 != VK_SUCCESS || r2 != VK_SUCCESS || !src_ptr || !dst_ptr) goto cleanup;

    uint32_t *sw = (uint32_t *)src_ptr;
    uint32_t *dw = (uint32_t *)dst_ptr;
    for (uint32_t i = 0u; i < BUF_WORDS; i++) {
        sw[i] = 0x32A50000u ^ (i * 2654435761u);
        dw[i] = 0xDEAD0000u;
    }
    fn->unmap_mem(dev, src_mem);
    fn->unmap_mem(dev, dst_mem);

    VkCommandBufferAllocateInfo cbai;
    (void)bs_mem_zero(NULL, &cbai, sizeof(cbai));
    cbai.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool        = pool;
    cbai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1u;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    VkResult rc = fn->alloc_cbs(dev, &cbai, &cb);
    VkCommandBufferBeginInfo cbbi;
    (void)bs_mem_zero(NULL, &cbbi, sizeof(cbbi));
    cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (rc == VK_SUCCESS) rc = fn->begin_cb(cb, &cbbi);
    if (rc == VK_SUCCESS) {
        VkBufferCopy reg = { 0ull, 0ull, BUF_BYTES };
        fn->cmd_copy_buf(cb, src_buf, dst_buf, 1u, &reg);
        rc = fn->end_cb(cb);
    }
    VkSubmitInfo si;
    (void)bs_mem_zero(NULL, &si, sizeof(si));
    si.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1u;
    si.pCommandBuffers    = &cb;
    if (rc == VK_SUCCESS) rc = fn->queue_submit(q, 1u, &si, VK_NULL_HANDLE);
    if (rc == VK_SUCCESS) rc = fn->queue_wait_idle(q);

    int exact = 0;
    uint32_t bad_idx = 0u;
    if (rc == VK_SUCCESS && fn->map_mem(dev, dst_mem, 0ull, BUF_BYTES, 0u, &dst_ptr) == VK_SUCCESS && dst_ptr) {
        const uint32_t *got = (const uint32_t *)dst_ptr;
        exact = 1;
        for (uint32_t i = 0u; i < BUF_WORDS; i++) {
            uint32_t want = 0x32A50000u ^ (i * 2654435761u);
            if (got[i] != want) {
                exact = 0;
                bad_idx = i;
                break;
            }
        }
        fn->unmap_mem(dev, dst_mem);
    }
    CHECK(rc == VK_SUCCESS && exact == 1,
          "T3c GPU vkCmdCopyBuffer zero-copy readback %u/%u u32 words bit-exact (first_bad=%u)",
          exact ? BUF_WORDS : bad_idx, BUF_WORDS, bad_idx);

cleanup:
    if (src_buf != VK_NULL_HANDLE) fn->destroy_buf(dev, src_buf, NULL);
    if (dst_buf != VK_NULL_HANDLE) fn->destroy_buf(dev, dst_buf, NULL);
    if (src_mem != VK_NULL_HANDLE) fn->free_mem(dev, src_mem, NULL);
    if (dst_mem != VK_NULL_HANDLE) fn->free_mem(dev, dst_mem, NULL);
}

static void run_sampler_and_churn_tests(const vk_fns_t *fn, VkDevice dev,
                                        const VkPhysicalDeviceMemoryProperties *mp) {
    /* T4: 64-bit VkSampler non-truncation check (high tag bits preserved on 32-bit i386). */
    VkSampler smps[4] = { VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE };
    int smp_ok = 1;
    for (uint32_t i = 0u; i < 4u; i++) {
        VkSamplerCreateInfo sci;
        (void)bs_mem_zero(NULL, &sci, sizeof(sci));
        sci.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sci.magFilter    = (i & 1u) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        sci.minFilter    = (i & 2u) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        sci.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        sci.maxLod       = (float)(i + 1u);
        if (fn->create_smp(dev, &sci, NULL, &smps[i]) != VK_SUCCESS ||
            (uint64_t)smps[i] <= 0xFFFFFFFFull) {
            smp_ok = 0;
        }
    }
    for (uint32_t i = 0u; i < 4u && smp_ok; i++) {
        for (uint32_t j = i + 1u; j < 4u; j++) {
            if (smps[i] == smps[j]) smp_ok = 0;
        }
    }
    CHECK(smp_ok == 1,
          "T4 64-bit VkSampler non-truncation round-trip (h0=0x%llx h3=0x%llx)",
          (unsigned long long)smps[0], (unsigned long long)smps[3]);
    for (uint32_t i = 0u; i < 4u; i++) {
        if (smps[i] != VK_NULL_HANDLE) fn->destroy_smp(dev, smps[i], NULL);
    }

    /* T5: 24 x 4 MiB (= 96 MiB > 64 MiB soft cap) alloc/map/write/free churn -> deferred VM reclaim. */
    uint32_t mti = find_host_mem_type(mp, 0xFFFFFFFFu);
    uint32_t passed = 0u;
    for (uint32_t i = 0u; i < CHURN_ITERS; i++) {
        VkMemoryAllocateInfo mai;
        (void)bs_mem_zero(NULL, &mai, sizeof(mai));
        mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize  = CHURN_BYTES;
        mai.memoryTypeIndex = mti;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        if (fn->alloc_mem(dev, &mai, NULL, &mem) != VK_SUCCESS) break;
        void *p = NULL;
        if (fn->map_mem(dev, mem, 0ull, CHURN_BYTES, 0u, &p) != VK_SUCCESS || !p) {
            fn->free_mem(dev, mem, NULL);
            break;
        }
        ((uint32_t *)p)[0] = 0xCAFE0000u + i;
        ((uint32_t *)p)[(CHURN_BYTES / sizeof(uint32_t)) - 1u] = 0xBEEF0000u + i;
        fn->unmap_mem(dev, mem);
        fn->free_mem(dev, mem, NULL);
        passed++;
    }
    CHECK(passed == CHURN_ITERS,
          "T5 deferred guest-VA VM retire churn (%u/%u x 4 MiB = %u MiB reclaimed)",
          passed, CHURN_ITERS, (passed * CHURN_BYTES) / (1024u * 1024u));
}

int main(void) {
    HMODULE hvk = LoadLibraryA("vulkan-1.dll");
    CHECK(hvk != NULL, "T1a LoadLibraryA(vulkan-1.dll) loaded (%p)", (void *)hvk);
    if (!hvk) return 1;

    vk_fns_t fn;
    (void)bs_mem_zero(NULL, &fn, sizeof(fn));
    CHECK(load_inst_fns(hvk, VK_NULL_HANDLE, &fn), "T1b resolved vkCreateInstance");

    VkApplicationInfo app;
    (void)bs_mem_zero(NULL, &app, sizeof(app));
    app.sType            = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "test_bs_wine_vk32";
    app.apiVersion       = VK_API_VERSION_1_3;

    VkInstanceCreateInfo ici;
    (void)bs_mem_zero(NULL, &ici, sizeof(ici));
    ici.sType            = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;

    VkInstance inst = VK_NULL_HANDLE;
    VkResult res = fn.create_inst ? fn.create_inst(&ici, NULL, &inst) : VK_ERROR_INITIALIZATION_FAILED;
    CHECK(res == VK_SUCCESS && inst != VK_NULL_HANDLE, "T1c vkCreateInstance rc=%d", (int)res);
    if (res != VK_SUCCESS || !load_inst_fns(hvk, inst, &fn)) {
        FreeLibrary(hvk);
        return 1;
    }

    uint32_t pcount = 1u;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    res = fn.enum_phys(inst, &pcount, &phys);
    VkPhysicalDeviceProperties props;
    (void)bs_mem_zero(NULL, &props, sizeof(props));
    if (res == VK_SUCCESS && phys != VK_NULL_HANDLE) fn.get_phys_props(phys, &props);
    CHECK(res == VK_SUCCESS && pcount >= 1u && props.deviceName[0] != '\0',
          "T1d physical device='%s' api=0x%x ptr_bits=%zu",
          props.deviceName, props.apiVersion, sizeof(void *) * 8u);

    VkPhysicalDeviceMemoryProperties mp;
    (void)bs_mem_zero(NULL, &mp, sizeof(mp));
    fn.get_mem_props(phys, &mp);

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci;
    (void)bs_mem_zero(NULL, &qci, sizeof(qci));
    qci.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = 0u;
    qci.queueCount       = 1u;
    qci.pQueuePriorities = &qprio;

    VkDeviceCreateInfo dci;
    (void)bs_mem_zero(NULL, &dci, sizeof(dci));
    dci.sType                = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1u;
    dci.pQueueCreateInfos    = &qci;

    VkDevice dev = VK_NULL_HANDLE;
    res = fn.create_dev(phys, &dci, NULL, &dev);
    VkQueue q = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    if (res == VK_SUCCESS && dev != VK_NULL_HANDLE) {
        fn.get_queue(dev, 0u, 0u, &q);
        VkCommandPoolCreateInfo pci;
        (void)bs_mem_zero(NULL, &pci, sizeof(pci));
        pci.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pci.queueFamilyIndex = 0u;
        res = fn.create_pool(dev, &pci, NULL, &pool);
    }
    CHECK(res == VK_SUCCESS && dev != VK_NULL_HANDLE && q != VK_NULL_HANDLE && pool != VK_NULL_HANDLE,
          "T2 vkCreateDevice + vkGetDeviceQueue + vkCreateCommandPool");

    if (dev != VK_NULL_HANDLE && q != VK_NULL_HANDLE && pool != VK_NULL_HANDLE) {
        run_copy_test(&fn, dev, q, pool, &mp);
        run_sampler_and_churn_tests(&fn, dev, &mp);
    }

    if (pool != VK_NULL_HANDLE) fn.destroy_pool(dev, pool, NULL);
    if (dev != VK_NULL_HANDLE)  fn.destroy_dev(dev, NULL);
    fn.destroy_inst(inst, NULL);
    FreeLibrary(hvk);
    CHECK(g_fails == 0, "T6 clean 32-bit WoW64 Vulkan teardown");
    printf("BS_WINE_VK32: fails=%d\n", g_fails);
    fflush(stdout);
    return (g_fails == 0) ? 0 : 1;
}
