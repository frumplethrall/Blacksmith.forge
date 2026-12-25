/*
 * Blacksmith/wine/vk_icd/tests/test_bs_vk_timeline_poll_gpu.c
 * Pure-C23 black-box GPU regression tests for Kind #3B timeline semaphore poll throttling.
 */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "bs_bellows_mem_ops.h"
#include "vk_icd_nibbler_gate.h"

typedef PFN_vkVoidFunction (*pfn_icd_gipa_t)(VkInstance, const char *);

typedef struct {
    VkDevice dev; VkQueue q; VkBuffer buf; VkDeviceMemory mem; uint32_t *mapped;
    VkCommandPool cp; VkSemaphore sem;
    PFN_vkDestroyDevice destroy_dev; PFN_vkGetDeviceQueue get_q;
    PFN_vkCreateBuffer create_buf; PFN_vkDestroyBuffer destroy_buf;
    PFN_vkGetBufferMemoryRequirements buf_reqs; PFN_vkAllocateMemory alloc_mem;
    PFN_vkFreeMemory free_mem; PFN_vkBindBufferMemory bind_buf;
    PFN_vkMapMemory map_mem; PFN_vkUnmapMemory unmap_mem;
    PFN_vkCreateCommandPool create_cp; PFN_vkDestroyCommandPool destroy_cp;
    PFN_vkAllocateCommandBuffers alloc_cb; PFN_vkBeginCommandBuffer begin_cb;
    PFN_vkEndCommandBuffer end_cb; PFN_vkCmdFillBuffer fill_buf;
    PFN_vkCreateSemaphore create_sem; PFN_vkDestroySemaphore destroy_sem;
    PFN_vkGetSemaphoreCounterValue get_val; PFN_vkWaitSemaphores wait_sems;
    PFN_vkQueueSubmit submit; PFN_vkQueueWaitIdle q_idle;
    PFN_vkCreateSwapchainKHR create_sc; PFN_vkDestroySwapchainKHR destroy_sc;
    PFN_vkQueuePresentKHR present;
} tl_dev_t;

static uint64_t tl_now_ns(void) {
    struct timespec ts = {0};
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static uint32_t tl_find_host_mem(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits) {
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0u; i < mp->memoryTypeCount; i++) {
        if ((bits & (1u << i)) && (mp->memoryTypes[i].propertyFlags & want) == want) return i;
    }
    return 0u;
}

static void tl_dev_destroy(tl_dev_t *d) {
    if (!d || d->dev == VK_NULL_HANDLE) return;
    if (d->sem != VK_NULL_HANDLE) d->destroy_sem(d->dev, d->sem, NULL);
    if (d->cp != VK_NULL_HANDLE) d->destroy_cp(d->dev, d->cp, NULL);
    if (d->mapped) d->unmap_mem(d->dev, d->mem);
    if (d->buf != VK_NULL_HANDLE) d->destroy_buf(d->dev, d->buf, NULL);
    if (d->mem != VK_NULL_HANDLE) d->free_mem(d->dev, d->mem, NULL);
    d->destroy_dev(d->dev, NULL);
    bs_mem_zero(NULL, d, sizeof(*d));
}

static int tl_dev_create(tl_dev_t *d, PFN_vkCreateDevice fn_cd, PFN_vkGetDeviceProcAddr fn_gdpa,
                         const VkPhysicalDeviceMemoryProperties *mp, VkPhysicalDevice pd) {
    bs_mem_zero(NULL, d, sizeof(*d));
    float prio = 1.0f;
    const char *dexts[] = { "VK_KHR_swapchain" };
    VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1u, .pQueuePriorities = &prio };
    VkPhysicalDeviceTimelineSemaphoreFeatures tsf = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES, .timelineSemaphore = VK_TRUE };
    VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &tsf, .queueCreateInfoCount = 1u,
                               .pQueueCreateInfos = &qci, .enabledExtensionCount = 1u, .ppEnabledExtensionNames = dexts };
    if (fn_cd(pd, &dci, NULL, &d->dev) != VK_SUCCESS) return 0;
#define LD(f, n) if (!(d->f = (PFN_##n)fn_gdpa(d->dev, #n))) { tl_dev_destroy(d); return 0; }
    LD(destroy_dev, vkDestroyDevice) LD(get_q, vkGetDeviceQueue) LD(create_buf, vkCreateBuffer)
    LD(destroy_buf, vkDestroyBuffer) LD(buf_reqs, vkGetBufferMemoryRequirements) LD(alloc_mem, vkAllocateMemory)
    LD(free_mem, vkFreeMemory) LD(bind_buf, vkBindBufferMemory) LD(map_mem, vkMapMemory)
    LD(unmap_mem, vkUnmapMemory) LD(create_cp, vkCreateCommandPool) LD(destroy_cp, vkDestroyCommandPool)
    LD(alloc_cb, vkAllocateCommandBuffers) LD(begin_cb, vkBeginCommandBuffer) LD(end_cb, vkEndCommandBuffer)
    LD(fill_buf, vkCmdFillBuffer) LD(create_sem, vkCreateSemaphore) LD(destroy_sem, vkDestroySemaphore)
    LD(get_val, vkGetSemaphoreCounterValue) LD(wait_sems, vkWaitSemaphores) LD(submit, vkQueueSubmit)
    LD(q_idle, vkQueueWaitIdle) LD(create_sc, vkCreateSwapchainKHR) LD(destroy_sc, vkDestroySwapchainKHR)
    LD(present, vkQueuePresentKHR)
#undef LD
    d->get_q(d->dev, 0u, 0u, &d->q);
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 4096u, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    if (d->create_buf(d->dev, &bci, NULL, &d->buf) != VK_SUCCESS) { tl_dev_destroy(d); return 0; }
    VkMemoryRequirements mr = {0};
    d->buf_reqs(d->dev, d->buf, &mr);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size ? mr.size : 4096u,
                                 .memoryTypeIndex = tl_find_host_mem(mp, mr.memoryTypeBits) };
    if (d->alloc_mem(d->dev, &mai, NULL, &d->mem) != VK_SUCCESS ||
        d->bind_buf(d->dev, d->buf, d->mem, 0u) != VK_SUCCESS ||
        d->map_mem(d->dev, d->mem, 0u, 4096u, 0u, (void **)&d->mapped) != VK_SUCCESS) { tl_dev_destroy(d); return 0; }
    d->mapped[0] = 0u;
    VkCommandPoolCreateInfo cpci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
    VkSemaphoreTypeCreateInfo stci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE };
    VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &stci };
    if (d->create_cp(d->dev, &cpci, NULL, &d->cp) != VK_SUCCESS ||
        d->create_sem(d->dev, &sci, NULL, &d->sem) != VK_SUCCESS) { tl_dev_destroy(d); return 0; }
    return 1;
}

static VkCommandBuffer tl_record_fill(const tl_dev_t *d, uint32_t val) {
    VkCommandBuffer cb = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = d->cp,
                                       .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1u };
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT };
    if (d->alloc_cb(d->dev, &ai, &cb) != VK_SUCCESS || d->begin_cb(cb, &bi) != VK_SUCCESS) return VK_NULL_HANDLE;
    d->fill_buf(cb, d->buf, 0u, 16u, val);
    return (d->end_cb(cb) == VK_SUCCESS) ? cb : VK_NULL_HANDLE;
}

static VkResult tl_submit_sig(const tl_dev_t *d, VkCommandBuffer cb, uint64_t val) {
    VkTimelineSemaphoreSubmitInfo ts = { .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
                                         .signalSemaphoreValueCount = 1u, .pSignalSemaphoreValues = &val };
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &ts, .commandBufferCount = 1u,
                        .pCommandBuffers = &cb, .signalSemaphoreCount = 1u, .pSignalSemaphores = &d->sem };
    return d->submit(d->q, 1u, &si, VK_NULL_HANDLE);
}

static int run_p2_p5(const tl_dev_t *d) {
    VkCommandBuffer cb = tl_record_fill(d, 0xCAFEBEEFu);
    if (cb == VK_NULL_HANDLE) return 1;
    d->mapped[0] = 0u;
    uint64_t t0 = tl_now_ns(), cv = 0ull, polls = 0ull;
    if (tl_submit_sig(d, cb, 1ull) != VK_SUCCESS) return 1;
    while (cv < 1ull && (tl_now_ns() - t0) < 2000000000ull) { (void)d->get_val(d->dev, d->sem, &cv); polls++; }
    double ms = (double)(tl_now_ns() - t0) / 1e6;
    if (cv != 1ull || d->mapped[0] != 0xCAFEBEEFu || ms < 1.5 || ms >= 500.0) {
        fprintf(stderr, "[FAIL] P2 spin-waiter: cv=%llu buf0=0x%08x elapsed=%.3fms polls=%llu\n",
                (unsigned long long)cv, d->mapped[0], ms, (unsigned long long)polls);
        return 1;
    }
    printf("[PASS] P2 spin-waiter: cv=%llu buf0=0x%08x elapsed=%.3fms polls=%llu\n",
           (unsigned long long)cv, d->mapped[0], ms, (unsigned long long)polls);
    for (uint32_t i = 0u; i < 10000u; i++) {
        uint64_t rv = 0ull;
        if (d->get_val(d->dev, d->sem, &rv) != VK_SUCCESS || rv != 1ull) return 1;
    }
    printf("[PASS] P5 retired fast path: 10000 polls returned cv=1\n");
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <blacksmith_vk_icd.bsmith>\n", argv[0]); return 2; }
    char nib_dir[128];
    if (!vk_icd_nibbler_gate_begin(nib_dir, "timeline_poll")) return 2;
    void *dl = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    pfn_icd_gipa_t gipa = dl ? (pfn_icd_gipa_t)(uintptr_t)dlsym(dl, "vk_icdGetInstanceProcAddr") : NULL;
    PFN_vkCreateInstance fn_ci = gipa ? (PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance") : NULL;
    if (!fn_ci) return 2;
    const char *iexts[] = { "VK_KHR_surface" };
    VkApplicationInfo ai = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai,
                                 .enabledExtensionCount = 1u, .ppEnabledExtensionNames = iexts };
    VkInstance inst = VK_NULL_HANDLE;
    if (fn_ci(&ici, NULL, &inst) != VK_SUCCESS) return 2;
    PFN_vkDestroyInstance fn_di = (PFN_vkDestroyInstance)gipa(inst, "vkDestroyInstance");
    PFN_vkEnumeratePhysicalDevices fn_epd = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceMemoryProperties fn_mp = (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(inst, "vkGetPhysicalDeviceMemoryProperties");
    PFN_vkCreateDevice fn_cd = (PFN_vkCreateDevice)gipa(inst, "vkCreateDevice");
    PFN_vkGetDeviceProcAddr fn_gdpa = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");
    uint32_t cnt = 1u; VkPhysicalDevice pd = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties mp = {0};
    if (!fn_di || !fn_epd || !fn_mp || !fn_cd || !fn_gdpa || fn_epd(inst, &cnt, &pd) != VK_SUCCESS || cnt == 0u) return 2;
    fn_mp(pd, &mp);
    tl_dev_t d2 = {0};
    int fails = (!tl_dev_create(&d2, fn_cd, fn_gdpa, &mp, pd) || run_p2_p5(&d2) != 0) ? 1 : 0;
    tl_dev_destroy(&d2);
    fn_di(inst, NULL);
    dlclose(dl);
    fails += vk_icd_nibbler_gate_verify_and_clean(nib_dir, "BS_VK_TIMELINE_POLL_GPU");
    printf("BS_VK_TIMELINE_POLL_GPU: fails=%d\n", fails);
    return fails ? 1 : 0;
}
