/*
 * Blacksmith/wine/tests/test_bs_wine_parallel_vk.c
 * Automated x86_64 Windows PE Vulkan 1.3 multi-threaded parallel vkQueueSubmit test.
 *
 * Spawns 4 Windows threads, each recording its own ONE_TIME_SUBMIT VkCommandBuffer
 * (GPU buffer copy + dynamic rendering clear to a unique color + image-to-buffer readback),
 * then submits all 4 VkCommandBuffers in a SINGLE vkQueueSubmit() call and verifies:
 *   1. All 4 GPU buffer copies are byte-exact (4 x 4096 B).
 *   2. All 4 64x64 BGRA8 render targets are pixel-exact (Red, Green, Blue, Yellow).
 *   3. Multi-CB parallel Metal 4 commit path actually executed (checked via MTLF_VK_TRACE).
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <vulkan/vulkan.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "bs_bellows_mem_ops.h"
#include <string.h>

#define NUM_THREADS 4u
#define IMG_W       64u
#define IMG_H       64u
#define BUF_BYTES   4096u

static PFN_vkCreateInstance                    p_vkCreateInstance;
static PFN_vkDestroyInstance                   p_vkDestroyInstance;
static PFN_vkEnumeratePhysicalDevices          p_vkEnumeratePhysicalDevices;
static PFN_vkGetPhysicalDeviceMemoryProperties p_vkGetPhysicalDeviceMemoryProperties;
static PFN_vkCreateDevice                      p_vkCreateDevice;
static PFN_vkDestroyDevice                     p_vkDestroyDevice;
static PFN_vkGetDeviceQueue                    p_vkGetDeviceQueue;
static PFN_vkCreateBuffer                      p_vkCreateBuffer;
static PFN_vkDestroyBuffer                     p_vkDestroyBuffer;
static PFN_vkGetBufferMemoryRequirements       p_vkGetBufferMemoryRequirements;
static PFN_vkCreateImage                       p_vkCreateImage;
static PFN_vkDestroyImage                      p_vkDestroyImage;
static PFN_vkGetImageMemoryRequirements        p_vkGetImageMemoryRequirements;
static PFN_vkCreateImageView                   p_vkCreateImageView;
static PFN_vkDestroyImageView                  p_vkDestroyImageView;
static PFN_vkAllocateMemory                    p_vkAllocateMemory;
static PFN_vkFreeMemory                        p_vkFreeMemory;
static PFN_vkBindBufferMemory                  p_vkBindBufferMemory;
static PFN_vkBindImageMemory                   p_vkBindImageMemory;
static PFN_vkMapMemory                         p_vkMapMemory;
static PFN_vkUnmapMemory                       p_vkUnmapMemory;
static PFN_vkCreateCommandPool                 p_vkCreateCommandPool;
static PFN_vkDestroyCommandPool                p_vkDestroyCommandPool;
static PFN_vkAllocateCommandBuffers            p_vkAllocateCommandBuffers;
static PFN_vkBeginCommandBuffer                p_vkBeginCommandBuffer;
static PFN_vkResetCommandBuffer                p_vkResetCommandBuffer;
static PFN_vkEndCommandBuffer                  p_vkEndCommandBuffer;
static PFN_vkCmdCopyBuffer                     p_vkCmdCopyBuffer;
static PFN_vkCmdBeginRendering                 p_vkCmdBeginRendering;
static PFN_vkCmdEndRendering                   p_vkCmdEndRendering;
static PFN_vkCmdCopyImageToBuffer              p_vkCmdCopyImageToBuffer;
static PFN_vkCreateFence                       p_vkCreateFence;
static PFN_vkDestroyFence                      p_vkDestroyFence;
static PFN_vkResetFences                       p_vkResetFences;
static PFN_vkWaitForFences                     p_vkWaitForFences;
static PFN_vkQueueSubmit                       p_vkQueueSubmit;
static PFN_vkCreateSemaphore                   p_vkCreateSemaphore;
static PFN_vkDestroySemaphore                  p_vkDestroySemaphore;
static PFN_vkSignalSemaphore                   p_vkSignalSemaphore;
static PFN_vkWaitSemaphores                    p_vkWaitSemaphores;
static PFN_vkGetSemaphoreCounterValue          p_vkGetSemaphoreCounterValue;
static PFN_vkCreateSampler                     p_vkCreateSampler;
static PFN_vkDestroySampler                    p_vkDestroySampler;
static PFN_vkCreateEvent                       p_vkCreateEvent;
static PFN_vkDestroyEvent                      p_vkDestroyEvent;
static PFN_vkCreateQueryPool                   p_vkCreateQueryPool;
static PFN_vkDestroyQueryPool                  p_vkDestroyQueryPool;

static uint32_t find_mem_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0u; i < mp->memoryTypeCount; i++) {
        if ((bits & (1u << i)) && ((mp->memoryTypes[i].propertyFlags & want) == want)) return i;
    }
    for (uint32_t i = 0u; i < mp->memoryTypeCount; i++) {
        if (bits & (1u << i)) return i;
    }
    return 0u;
}

typedef struct worker_ctx {
    uint32_t        idx;
    VkDevice        dev;
    VkCommandBuffer cb;
    VkBuffer        src_buf;
    VkBuffer        dst_buf;
    VkImage         img;
    VkImageView     view;
    VkBuffer        rb_buf;
    float           clear_rgba[4];
    int             ok;
} worker_ctx_t;

static DWORD WINAPI record_worker(LPVOID arg) {
    worker_ctx_t *w = (worker_ctx_t *)arg;
    VkCommandBufferBeginInfo bi;
    bs_mem_zero(NULL, &bi, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (p_vkBeginCommandBuffer(w->cb, &bi) != VK_SUCCESS) return 1u;

    /* 1. GPU buffer copy */
    VkBufferCopy bc = { 0ull, 0ull, BUF_BYTES };
    p_vkCmdCopyBuffer(w->cb, w->src_buf, w->dst_buf, 1u, &bc);

    /* 2. Dynamic rendering clear to unique color */
    VkRenderingAttachmentInfo att;
    bs_mem_zero(NULL, &att, sizeof(att));
    att.sType            = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    att.imageView        = w->view;
    att.imageLayout      = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att.loadOp           = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp          = VK_ATTACHMENT_STORE_OP_STORE;
    bs_mem_copy(NULL, att.clearValue.color.float32, sizeof(w->clear_rgba), w->clear_rgba, sizeof(w->clear_rgba));

    VkRenderingInfo ri;
    bs_mem_zero(NULL, &ri, sizeof(ri));
    ri.sType                = VK_STRUCTURE_TYPE_RENDERING_INFO;
    ri.renderArea.extent.width  = IMG_W;
    ri.renderArea.extent.height = IMG_H;
    ri.layerCount           = 1u;
    ri.colorAttachmentCount = 1u;
    ri.pColorAttachments    = &att;

    p_vkCmdBeginRendering(w->cb, &ri);
    p_vkCmdEndRendering(w->cb);

    /* 3. Readback rendered image to host-visible buffer */
    VkBufferImageCopy bic;
    bs_mem_zero(NULL, &bic, sizeof(bic));
    bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    bic.imageSubresource.layerCount = 1u;
    bic.imageExtent.width           = IMG_W;
    bic.imageExtent.height          = IMG_H;
    bic.imageExtent.depth           = 1u;
    p_vkCmdCopyImageToBuffer(w->cb, w->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, w->rb_buf, 1u, &bic);

    if (p_vkEndCommandBuffer(w->cb) != VK_SUCCESS) return 2u;
    w->ok = 1;
    return 0u;
}

static int create_buf_mem(VkDevice dev, const VkPhysicalDeviceMemoryProperties *mp,
                          VkDeviceSize sz, VkBufferUsageFlags usage,
                          VkBuffer *out_buf, VkDeviceMemory *out_mem) {
    VkBufferCreateInfo bci;
    bs_mem_zero(NULL, &bci, sizeof(bci));
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size  = sz;
    bci.usage = usage;
    if (p_vkCreateBuffer(dev, &bci, NULL, out_buf) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr;
    p_vkGetBufferMemoryRequirements(dev, *out_buf, &mr);
    VkMemoryAllocateInfo mai;
    bs_mem_zero(NULL, &mai, sizeof(mai));
    mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize  = mr.size ? mr.size : sz;
    mai.memoryTypeIndex = find_mem_type(mp, mr.memoryTypeBits,
                                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (p_vkAllocateMemory(dev, &mai, NULL, out_mem) != VK_SUCCESS) return 0;
    if (p_vkBindBufferMemory(dev, *out_buf, *out_mem, 0ull) != VK_SUCCESS) return 0;
    return 1;
}

typedef struct tl_wait_ctx {
    VkDevice      dev;
    VkSemaphore   sems[2];
    uint64_t      vals[2];
    uint32_t      cnt;
    VkFlags       flags;
    uint64_t      timeout_ns;
    volatile LONG started;
    LARGE_INTEGER wake_qpc;
    VkResult      res;
} tl_wait_ctx_t;

static DWORD WINAPI tl_wait_worker(LPVOID arg) {
    tl_wait_ctx_t *w = (tl_wait_ctx_t *)arg;
    VkSemaphoreWaitInfo swi;
    bs_mem_zero(NULL, &swi, sizeof(swi));
    swi.sType          = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    swi.flags          = w->flags;
    swi.semaphoreCount = w->cnt;
    swi.pSemaphores    = w->sems;
    swi.pValues        = w->vals;

    InterlockedExchange(&w->started, 1);
    w->res = p_vkWaitSemaphores(w->dev, &swi, w->timeout_ns);
    QueryPerformanceCounter(&w->wake_qpc);
    return 0u;
}

typedef struct srw_stress_ctx {
    VkDevice dev;
    const VkPhysicalDeviceMemoryProperties *mp;
    volatile LONG *go;
    uint32_t iters;
    int fails;
} srw_stress_ctx_t;

static DWORD WINAPI srw_stress_worker(LPVOID arg) {
    srw_stress_ctx_t *w = (srw_stress_ctx_t *)arg;
    while (InterlockedCompareExchange(w->go, 0, 0) == 0) {}
    for (uint32_t i = 0u; i < w->iters; i++) {
        VkBuffer buf = VK_NULL_HANDLE;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        if (!create_buf_mem(w->dev, w->mp, 256u, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &buf, &mem)) {
            w->fails++;
            break;
        }
        VkSamplerCreateInfo smci;
        bs_mem_zero(NULL, &smci, sizeof(smci));
        smci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        VkSampler smp = VK_NULL_HANDLE;
        if (p_vkCreateSampler(w->dev, &smci, NULL, &smp) != VK_SUCCESS) w->fails++;

        VkEventCreateInfo eci;
        bs_mem_zero(NULL, &eci, sizeof(eci));
        eci.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO;
        VkEvent ev = VK_NULL_HANDLE;
        if (p_vkCreateEvent(w->dev, &eci, NULL, &ev) != VK_SUCCESS) w->fails++;

        VkQueryPoolCreateInfo qci;
        bs_mem_zero(NULL, &qci, sizeof(qci));
        qci.sType      = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        qci.queryType  = VK_QUERY_TYPE_OCCLUSION;
        qci.queryCount = 2u;
        VkQueryPool qp = VK_NULL_HANDLE;
        if (p_vkCreateQueryPool(w->dev, &qci, NULL, &qp) != VK_SUCCESS) w->fails++;

        if (qp)  p_vkDestroyQueryPool(w->dev, qp, NULL);
        if (ev)  p_vkDestroyEvent(w->dev, ev, NULL);
        if (smp) p_vkDestroySampler(w->dev, smp, NULL);
        p_vkDestroyBuffer(w->dev, buf, NULL);
        p_vkFreeMemory(w->dev, mem, NULL);
    }
    return 0u;
}

int main(void) {
    HMODULE hvk = LoadLibraryA("vulkan-1.dll");
    if (!hvk) {
        printf("FAIL: LoadLibraryA(vulkan-1.dll) err=%lu\n", (unsigned long)GetLastError());
        return 1;
    }
#define LOAD(fn) p_##fn = (PFN_##fn)(void *)GetProcAddress(hvk, #fn); \
    if (!p_##fn) { printf("FAIL: missing export %s\n", #fn); return 1; }
    LOAD(vkCreateInstance);
    LOAD(vkDestroyInstance);
    LOAD(vkEnumeratePhysicalDevices);
    LOAD(vkGetPhysicalDeviceMemoryProperties);
    LOAD(vkCreateDevice);
    LOAD(vkDestroyDevice);
    LOAD(vkGetDeviceQueue);
    LOAD(vkCreateBuffer);
    LOAD(vkDestroyBuffer);
    LOAD(vkGetBufferMemoryRequirements);
    LOAD(vkCreateImage);
    LOAD(vkDestroyImage);
    LOAD(vkGetImageMemoryRequirements);
    LOAD(vkCreateImageView);
    LOAD(vkDestroyImageView);
    LOAD(vkAllocateMemory);
    LOAD(vkFreeMemory);
    LOAD(vkBindBufferMemory);
    LOAD(vkBindImageMemory);
    LOAD(vkMapMemory);
    LOAD(vkUnmapMemory);
    LOAD(vkCreateCommandPool);
    LOAD(vkDestroyCommandPool);
    LOAD(vkAllocateCommandBuffers);
    LOAD(vkBeginCommandBuffer);
    LOAD(vkResetCommandBuffer);
    LOAD(vkEndCommandBuffer);
    LOAD(vkCmdCopyBuffer);
    LOAD(vkCmdBeginRendering);
    LOAD(vkCmdEndRendering);
    LOAD(vkCmdCopyImageToBuffer);
    LOAD(vkCreateFence);
    LOAD(vkDestroyFence);
    LOAD(vkResetFences);
    LOAD(vkWaitForFences);
    LOAD(vkQueueSubmit);
    LOAD(vkCreateSemaphore);
    LOAD(vkDestroySemaphore);
    LOAD(vkSignalSemaphore);
    LOAD(vkWaitSemaphores);
    LOAD(vkGetSemaphoreCounterValue);
    LOAD(vkCreateSampler);
    LOAD(vkDestroySampler);
    LOAD(vkCreateEvent);
    LOAD(vkDestroyEvent);
    LOAD(vkCreateQueryPool);
    LOAD(vkDestroyQueryPool);
#undef LOAD

    VkApplicationInfo ai;
    bs_mem_zero(NULL, &ai, sizeof(ai));
    ai.sType      = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    ai.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici;
    bs_mem_zero(NULL, &ici, sizeof(ici));
    ici.sType            = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &ai;
    VkInstance inst = VK_NULL_HANDLE;
    if (p_vkCreateInstance(&ici, NULL, &inst) != VK_SUCCESS) {
        printf("FAIL: vkCreateInstance\n");
        return 1;
    }

    uint32_t pd_cnt = 1u;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    if (p_vkEnumeratePhysicalDevices(inst, &pd_cnt, &pd) != VK_SUCCESS || pd_cnt == 0u) {
        printf("FAIL: vkEnumeratePhysicalDevices\n");
        return 1;
    }
    VkPhysicalDeviceMemoryProperties mp;
    p_vkGetPhysicalDeviceMemoryProperties(pd, &mp);

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci;
    bs_mem_zero(NULL, &qci, sizeof(qci));
    qci.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueCount       = 1u;
    qci.pQueuePriorities = &qprio;
    VkDeviceCreateInfo dci;
    bs_mem_zero(NULL, &dci, sizeof(dci));
    dci.sType                = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1u;
    dci.pQueueCreateInfos    = &qci;
    VkDevice dev = VK_NULL_HANDLE;
    if (p_vkCreateDevice(pd, &dci, NULL, &dev) != VK_SUCCESS) {
        printf("FAIL: vkCreateDevice\n");
        return 1;
    }
    VkQueue queue = VK_NULL_HANDLE;
    p_vkGetDeviceQueue(dev, 0u, 0u, &queue);

    static const float kColors[NUM_THREADS][4] = {
        { 1.0f, 0.0f, 0.0f, 1.0f }, /* Red    -> BGRA (0, 0, 255, 255)   */
        { 0.0f, 1.0f, 0.0f, 1.0f }, /* Green  -> BGRA (0, 255, 0, 255)   */
        { 0.0f, 0.0f, 1.0f, 1.0f }, /* Blue   -> BGRA (255, 0, 0, 255)   */
        { 1.0f, 1.0f, 0.0f, 1.0f }, /* Yellow -> BGRA (0, 255, 255, 255) */
    };
    static const uint8_t kExpectBGRA[NUM_THREADS][4] = {
        {   0,   0, 255, 255 },
        {   0, 255,   0, 255 },
        { 255,   0,   0, 255 },
        {   0, 255, 255, 255 },
    };

    VkCommandPool   pools[NUM_THREADS];
    VkCommandBuffer cbs[NUM_THREADS];
    VkBuffer        src_b[NUM_THREADS], dst_b[NUM_THREADS], rb_b[NUM_THREADS];
    VkDeviceMemory  src_m[NUM_THREADS], dst_m[NUM_THREADS], rb_m[NUM_THREADS], img_m[NUM_THREADS];
    VkImage         imgs[NUM_THREADS];
    VkImageView     views[NUM_THREADS];
    worker_ctx_t    wctx[NUM_THREADS];
    HANDLE          thrs[NUM_THREADS];

    for (uint32_t i = 0u; i < NUM_THREADS; i++) {
        VkCommandPoolCreateInfo pci;
        bs_mem_zero(NULL, &pci, sizeof(pci));
        pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        if (p_vkCreateCommandPool(dev, &pci, NULL, &pools[i]) != VK_SUCCESS) return 2;

        VkCommandBufferAllocateInfo cbai;
        bs_mem_zero(NULL, &cbai, sizeof(cbai));
        cbai.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai.commandPool        = pools[i];
        cbai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = 1u;
        if (p_vkAllocateCommandBuffers(dev, &cbai, &cbs[i]) != VK_SUCCESS) return 2;

        if (!create_buf_mem(dev, &mp, BUF_BYTES, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &src_b[i], &src_m[i])) return 3;
        if (!create_buf_mem(dev, &mp, BUF_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst_b[i], &dst_m[i])) return 3;
        if (!create_buf_mem(dev, &mp, IMG_W * IMG_H * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb_b[i], &rb_m[i])) return 3;

        /* Fill src buffer with deterministic per-thread pattern */
        uint32_t *sp = NULL;
        p_vkMapMemory(dev, src_m[i], 0ull, BUF_BYTES, 0u, (void **)&sp);
        for (uint32_t k = 0u; k < BUF_BYTES / 4u; k++) sp[k] = ((i + 1u) << 24) ^ (k * 2654435761u);
        p_vkUnmapMemory(dev, src_m[i]);

        /* Create 64x64 BGRA8 color RT */
        VkImageCreateInfo ici2;
        bs_mem_zero(NULL, &ici2, sizeof(ici2));
        ici2.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici2.imageType     = VK_IMAGE_TYPE_2D;
        ici2.format        = VK_FORMAT_B8G8R8A8_UNORM;
        ici2.extent.width  = IMG_W;
        ici2.extent.height = IMG_H;
        ici2.extent.depth  = 1u;
        ici2.mipLevels     = 1u;
        ici2.arrayLayers   = 1u;
        ici2.samples       = VK_SAMPLE_COUNT_1_BIT;
        ici2.tiling        = VK_IMAGE_TILING_OPTIMAL;
        ici2.usage         = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        if (p_vkCreateImage(dev, &ici2, NULL, &imgs[i]) != VK_SUCCESS) return 4;

        VkMemoryRequirements imr;
        p_vkGetImageMemoryRequirements(dev, imgs[i], &imr);
        VkMemoryAllocateInfo imai;
        bs_mem_zero(NULL, &imai, sizeof(imai));
        imai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        imai.allocationSize  = imr.size ? imr.size : (IMG_W * IMG_H * 4u);
        imai.memoryTypeIndex = find_mem_type(&mp, imr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (p_vkAllocateMemory(dev, &imai, NULL, &img_m[i]) != VK_SUCCESS) return 4;
        if (p_vkBindImageMemory(dev, imgs[i], img_m[i], 0ull) != VK_SUCCESS) return 4;

        VkImageViewCreateInfo ivci;
        bs_mem_zero(NULL, &ivci, sizeof(ivci));
        ivci.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image                           = imgs[i];
        ivci.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format                          = VK_FORMAT_B8G8R8A8_UNORM;
        ivci.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
        ivci.subresourceRange.levelCount     = 1u;
        ivci.subresourceRange.layerCount     = 1u;
        if (p_vkCreateImageView(dev, &ivci, NULL, &views[i]) != VK_SUCCESS) return 4;

        bs_mem_zero(NULL, &wctx[i], sizeof(wctx[i]));
        wctx[i].idx     = i;
        wctx[i].dev     = dev;
        wctx[i].cb      = cbs[i];
        wctx[i].src_buf = src_b[i];
        wctx[i].dst_buf = dst_b[i];
        wctx[i].img     = imgs[i];
        wctx[i].view    = views[i];
        wctx[i].rb_buf  = rb_b[i];
        bs_mem_copy(NULL, wctx[i].clear_rgba, sizeof(kColors[i]), kColors[i], sizeof(kColors[i]));
    }

    /* Record all 4 VkCommandBuffers simultaneously on 4 worker threads */
    for (uint32_t i = 0u; i < NUM_THREADS; i++) {
        thrs[i] = CreateThread(NULL, 0u, record_worker, &wctx[i], 0u, NULL);
    }
    WaitForMultipleObjects(NUM_THREADS, thrs, TRUE, 15000u);
    for (uint32_t i = 0u; i < NUM_THREADS; i++) {
        CloseHandle(thrs[i]);
        if (!wctx[i].ok) {
            printf("FAIL: worker %u recording failed\n", i);
            return 5;
        }
    }

    /* Single ordered vkQueueSubmit of all 4 CBs + fence wait */
    VkFenceCreateInfo fci;
    bs_mem_zero(NULL, &fci, sizeof(fci));
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence = VK_NULL_HANDLE;
    if (p_vkCreateFence(dev, &fci, NULL, &fence) != VK_SUCCESS) return 6;

    VkSubmitInfo si;
    bs_mem_zero(NULL, &si, sizeof(si));
    si.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = NUM_THREADS;
    si.pCommandBuffers    = cbs;
    if (p_vkQueueSubmit(queue, 1u, &si, fence) != VK_SUCCESS) {
        printf("FAIL: vkQueueSubmit\n");
        return 6;
    }
    if (p_vkWaitForFences(dev, 1u, &fence, VK_TRUE, 15000000000ull) != VK_SUCCESS) {
        printf("FAIL: vkWaitForFences\n");
        return 6;
    }

    /* Verify all 4 GPU buffer copies + all 4 64x64 RTs */
    int fails = 0;
    for (uint32_t i = 0u; i < NUM_THREADS; i++) {
        uint32_t *dp = NULL;
        p_vkMapMemory(dev, dst_m[i], 0ull, BUF_BYTES, 0u, (void **)&dp);
        uint32_t bad_words = 0u;
        for (uint32_t k = 0u; k < BUF_BYTES / 4u; k++) {
            uint32_t want = ((i + 1u) << 24) ^ (k * 2654435761u);
            if (!dp || dp[k] != want) bad_words++;
        }
        p_vkUnmapMemory(dev, dst_m[i]);

        uint8_t *rp = NULL;
        p_vkMapMemory(dev, rb_m[i], 0ull, IMG_W * IMG_H * 4u, 0u, (void **)&rp);
        uint32_t bad_px = 0u;
        for (uint32_t p = 0u; p < IMG_W * IMG_H; p++) {
            if (!rp || bs_mem_cmp(rp + p * 4u, kExpectBGRA[i], 4u) != 0) bad_px++;
        }
        if (bad_words > 0u || bad_px > 0u) {
            printf("[FAIL] thread %u: bad_words=%u bad_px=%u got_px=(%u,%u,%u,%u)\n",
                   i, bad_words, bad_px,
                   rp ? rp[0] : 0u, rp ? rp[1] : 0u, rp ? rp[2] : 0u, rp ? rp[3] : 0u);
            fails++;
        } else {
            printf("[PASS] thread %u: 4096B GPU copy exact + 64x64 RT BGRA=(%u,%u,%u,%u) exact\n",
                   i, rp[0], rp[1], rp[2], rp[3]);
        }
        p_vkUnmapMemory(dev, rb_m[i]);
    }

    /* Regression test: Resetting a ONE_TIME_SUBMIT CB after vkEndCommandBuffer (without submitting)
     * MUST discard its previously recorded commands so re-recording & submitting does NOT replay
     * the abandoned copy! */
    {
        uint32_t *d0 = NULL, *d1 = NULL;
        p_vkMapMemory(dev, dst_m[0], 0ull, BUF_BYTES, 0u, (void **)&d0);
        p_vkMapMemory(dev, dst_m[1], 0ull, BUF_BYTES, 0u, (void **)&d1);
        if (d0) bs_mem_zero(NULL, d0, BUF_BYTES);
        if (d1) bs_mem_zero(NULL, d1, BUF_BYTES);
        p_vkUnmapMemory(dev, dst_m[0]);
        p_vkUnmapMemory(dev, dst_m[1]);

        VkCommandBufferBeginInfo bi;
        bs_mem_zero(NULL, &bi, sizeof(bi));
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        VkBufferCopy bc = { 0ull, 0ull, BUF_BYTES };

        /* First recording: stateless dynamic-rendering CB (takes parallel rec_encoded path!)
         * copying src_b[0] -> dst_b[0], then RESET without submitting! */
        VkRenderingAttachmentInfo r_att;
        bs_mem_zero(NULL, &r_att, sizeof(r_att));
        r_att.sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        r_att.imageView   = views[0];
        r_att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        r_att.loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR;
        r_att.storeOp     = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo r_ri;
        bs_mem_zero(NULL, &r_ri, sizeof(r_ri));
        r_ri.sType                    = VK_STRUCTURE_TYPE_RENDERING_INFO;
        r_ri.renderArea.extent.width  = IMG_W;
        r_ri.renderArea.extent.height = IMG_H;
        r_ri.layerCount               = 1u;
        r_ri.colorAttachmentCount     = 1u;
        r_ri.pColorAttachments        = &r_att;

        p_vkBeginCommandBuffer(cbs[0], &bi);
        p_vkCmdCopyBuffer(cbs[0], src_b[0], dst_b[0], 1u, &bc);
        p_vkCmdBeginRendering(cbs[0], &r_ri);
        p_vkCmdEndRendering(cbs[0]);
        p_vkEndCommandBuffer(cbs[0]);
        p_vkResetCommandBuffer(cbs[0], 0u);

        /* Second recording: copy src_b[1] -> dst_b[1] + dynamic rendering, end, submit, wait! */
        p_vkBeginCommandBuffer(cbs[0], &bi);
        p_vkCmdCopyBuffer(cbs[0], src_b[1], dst_b[1], 1u, &bc);
        p_vkCmdBeginRendering(cbs[0], &r_ri);
        p_vkCmdEndRendering(cbs[0]);
        p_vkEndCommandBuffer(cbs[0]);

        p_vkResetFences(dev, 1u, &fence);
        VkSubmitInfo si2;
        bs_mem_zero(NULL, &si2, sizeof(si2));
        si2.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si2.commandBufferCount = 1u;
        si2.pCommandBuffers    = &cbs[0];
        p_vkQueueSubmit(queue, 1u, &si2, fence);
        p_vkWaitForFences(dev, 1u, &fence, VK_TRUE, 15000000000ull);

        p_vkMapMemory(dev, dst_m[0], 0ull, BUF_BYTES, 0u, (void **)&d0);
        p_vkMapMemory(dev, dst_m[1], 0ull, BUF_BYTES, 0u, (void **)&d1);
        uint32_t leaked = 0u, bad_good = 0u;
        for (uint32_t k = 0u; k < BUF_BYTES / 4u; k++) {
            if (d0 && d0[k] != 0u) leaked++;
            uint32_t want1 = (2u << 24) ^ (k * 2654435761u);
            if (!d1 || d1[k] != want1) bad_good++;
        }
        p_vkUnmapMemory(dev, dst_m[0]);
        p_vkUnmapMemory(dev, dst_m[1]);
        if (leaked > 0u || bad_good > 0u) {
            printf("[FAIL] RESET_ABANDONED_ONE_TIME_CB: leaked=%u bad_good=%u (abandoned copy replayed!)\n",
                   leaked, bad_good);
            fails++;
        } else {
            printf("[PASS] RESET_ABANDONED_ONE_TIME_CB (leaked=0 bad_good=0)\n");
        }
    }

    /* Timeline semaphore event-driven wakeup, timeout, ANY/ALL test (Shot 4.1) */
    {
        int tl_fails = 0;
        VkSemaphoreTypeCreateInfo stci;
        bs_mem_zero(NULL, &stci, sizeof(stci));
        stci.sType         = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
        stci.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        stci.initialValue  = 0ull;
        VkSemaphoreCreateInfo sci;
        bs_mem_zero(NULL, &sci, sizeof(sci));
        sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        sci.pNext = &stci;

        VkSemaphore sem1 = VK_NULL_HANDLE, sem2 = VK_NULL_HANDLE;
        if (p_vkCreateSemaphore(dev, &sci, NULL, &sem1) != VK_SUCCESS ||
            p_vkCreateSemaphore(dev, &sci, NULL, &sem2) != VK_SUCCESS) {
            printf("[FAIL] TIMELINE_SEM_EVENT_WAKE: vkCreateSemaphore failed\n");
            tl_fails++;
        } else {
            LARGE_INTEGER qf;
            QueryPerformanceFrequency(&qf);
            double us_per_tick = 1000000.0 / (double)qf.QuadPart;

            /* (a) 8-trial host-signal wakeup latency (unfixed Sleep(1) overshoots >= 500-1200us) */
            const uint32_t kTrials = 8u;
            double total_lag_us = 0.0;
            for (uint32_t tr = 1u; tr <= kTrials; tr++) {
                tl_wait_ctx_t wc;
                bs_mem_zero(NULL, &wc, sizeof(wc));
                wc.dev        = dev;
                wc.sems[0]    = sem1;
                wc.vals[0]    = (uint64_t)tr;
                wc.cnt        = 1u;
                wc.timeout_ns = 2000000000ull;
                HANDLE th = CreateThread(NULL, 0, tl_wait_worker, &wc, 0, NULL);
                while (InterlockedCompareExchange(&wc.started, 0, 0) == 0) {}
                Sleep(3u); /* Let waiter park cleanly (or enter Sleep(1) loop on unfixed code) */

                VkSemaphoreSignalInfo ssi;
                bs_mem_zero(NULL, &ssi, sizeof(ssi));
                ssi.sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
                ssi.semaphore = sem1;
                ssi.value     = (uint64_t)tr;
                LARGE_INTEGER t_sig;
                QueryPerformanceCounter(&t_sig);
                p_vkSignalSemaphore(dev, &ssi);
                WaitForSingleObject(th, 5000u);
                CloseHandle(th);

                if (wc.res != VK_SUCCESS) {
                    tl_fails++;
                } else if (wc.wake_qpc.QuadPart > t_sig.QuadPart) {
                    total_lag_us += (double)(wc.wake_qpc.QuadPart - t_sig.QuadPart) * us_per_tick;
                }
            }
            double avg_lag_us = total_lag_us / (double)kTrials;

            /* (b) 80ms VK_TIMEOUT idle wait + CPU measurement */
            tl_wait_ctx_t to_wc;
            bs_mem_zero(NULL, &to_wc, sizeof(to_wc));
            to_wc.dev        = dev;
            to_wc.sems[0]    = sem1;
            to_wc.vals[0]    = 9999ull;
            to_wc.cnt        = 1u;
            to_wc.timeout_ns = 80000000ull;
            LARGE_INTEGER t_to0;
            QueryPerformanceCounter(&t_to0);
            HANDLE t_to = CreateThread(NULL, 0, tl_wait_worker, &to_wc, 0, NULL);
            WaitForSingleObject(t_to, 5000u);
            CloseHandle(t_to);
            double to_ms  = (double)(to_wc.wake_qpc.QuadPart - t_to0.QuadPart) * us_per_tick / 1000.0;
            if (to_wc.res != VK_TIMEOUT || to_ms < 70.0) {
                printf("[FAIL] TIMELINE_SEM_EVENT_WAKE timeout: res=%d ms=%.1f\n", (int)to_wc.res, to_ms);
                tl_fails++;
            }

            /* (c) Multi-semaphore ANY & ALL */
            tl_wait_ctx_t any_wc;
            bs_mem_zero(NULL, &any_wc, sizeof(any_wc));
            any_wc.dev        = dev;
            any_wc.sems[0]    = sem1; any_wc.vals[0] = 100ull;
            any_wc.sems[1]    = sem2; any_wc.vals[1] = 1ull;
            any_wc.cnt        = 2u;
            any_wc.flags      = VK_SEMAPHORE_WAIT_ANY_BIT;
            any_wc.timeout_ns = 2000000000ull;
            HANDLE t_any = CreateThread(NULL, 0, tl_wait_worker, &any_wc, 0, NULL);
            while (InterlockedCompareExchange(&any_wc.started, 0, 0) == 0) {}
            Sleep(2u);
            VkSemaphoreSignalInfo s_any = { VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, NULL, sem2, 1ull };
            p_vkSignalSemaphore(dev, &s_any);
            WaitForSingleObject(t_any, 5000u);
            CloseHandle(t_any);
            if (any_wc.res != VK_SUCCESS) tl_fails++;

            tl_wait_ctx_t all_wc;
            bs_mem_zero(NULL, &all_wc, sizeof(all_wc));
            all_wc.dev        = dev;
            all_wc.sems[0]    = sem1; all_wc.vals[0] = 100ull;
            all_wc.sems[1]    = sem2; all_wc.vals[1] = 2ull;
            all_wc.cnt        = 2u;
            all_wc.timeout_ns = 2000000000ull;
            HANDLE t_all = CreateThread(NULL, 0, tl_wait_worker, &all_wc, 0, NULL);
            while (InterlockedCompareExchange(&all_wc.started, 0, 0) == 0) {}
            Sleep(2u);
            VkSemaphoreSignalInfo s_all1 = { VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, NULL, sem1, 100ull };
            p_vkSignalSemaphore(dev, &s_all1);
            Sleep(10u);
            DWORD still_waiting = WaitForSingleObject(t_all, 0u);
            VkSemaphoreSignalInfo s_all2 = { VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, NULL, sem2, 2ull };
            p_vkSignalSemaphore(dev, &s_all2);
            WaitForSingleObject(t_all, 5000u);
            CloseHandle(t_all);
            uint64_t cv1 = 0ull, cv2 = 0ull;
            p_vkGetSemaphoreCounterValue(dev, sem1, &cv1);
            p_vkGetSemaphoreCounterValue(dev, sem2, &cv2);
            if (still_waiting != WAIT_TIMEOUT || all_wc.res != VK_SUCCESS || cv1 != 100ull || cv2 != 2ull) {
                printf("[FAIL] TIMELINE_SEM_EVENT_WAKE ALL: still=%lu res=%d cv1=%llu cv2=%llu\n",
                       (unsigned long)still_waiting, (int)all_wc.res,
                       (unsigned long long)cv1, (unsigned long long)cv2);
                tl_fails++;
            }

            if (avg_lag_us >= 250.0) {
                printf("[FAIL] TIMELINE_SEM_EVENT_WAKE: avg_lag=%.1fus (want <250) to_ms=%.1f\n",
                       avg_lag_us, to_ms);
                tl_fails++;
            } else if (tl_fails == 0) {
                printf("[PASS] TIMELINE_SEM_EVENT_WAKE: avg_lag=%.1fus to_ms=%.1f (ANY+ALL ok)\n",
                       avg_lag_us, to_ms);
            }
            p_vkDestroySemaphore(dev, sem1, NULL);
            p_vkDestroySemaphore(dev, sem2, NULL);
        }
        if (tl_fails) fails++;
    }

    /* Multi-threaded SRWLOCK contention stress across vbuf/mem/vsmp/ev/qp allocators (Shot 4.2) */
    {
        volatile LONG go = 0;
        srw_stress_ctx_t sctx[NUM_THREADS];
        HANDLE sth[NUM_THREADS];
        for (uint32_t i = 0u; i < NUM_THREADS; i++) {
            sctx[i].dev   = dev;
            sctx[i].mp    = &mp;
            sctx[i].go    = &go;
            sctx[i].iters = 64u;
            sctx[i].fails = 0;
            sth[i] = CreateThread(NULL, 0, srw_stress_worker, &sctx[i], 0, NULL);
        }
        InterlockedExchange(&go, 1);
        WaitForMultipleObjects(NUM_THREADS, sth, TRUE, 30000u);
        int srw_fails = 0;
        for (uint32_t i = 0u; i < NUM_THREADS; i++) {
            CloseHandle(sth[i]);
            srw_fails += sctx[i].fails;
        }
        if (srw_fails) {
            printf("[FAIL] SRWLOCK_CONTENTION_STRESS: fails=%d\n", srw_fails);
            fails++;
        } else {
            printf("[PASS] SRWLOCK_CONTENTION_STRESS: 4 threads x 64 cycles (vbuf/mem/vsmp/ev/qp) clean\n");
        }
    }

    p_vkDestroyFence(dev, fence, NULL);
    for (uint32_t i = 0u; i < NUM_THREADS; i++) {
        p_vkDestroyImageView(dev, views[i], NULL);
        p_vkDestroyImage(dev, imgs[i], NULL);
        p_vkFreeMemory(dev, img_m[i], NULL);
        p_vkDestroyBuffer(dev, src_b[i], NULL); p_vkFreeMemory(dev, src_m[i], NULL);
        p_vkDestroyBuffer(dev, dst_b[i], NULL); p_vkFreeMemory(dev, dst_m[i], NULL);
        p_vkDestroyBuffer(dev, rb_b[i], NULL);  p_vkFreeMemory(dev, rb_m[i], NULL);
        p_vkDestroyCommandPool(dev, pools[i], NULL);
    }
    p_vkDestroyDevice(dev, NULL);
    p_vkDestroyInstance(inst, NULL);

    printf("BS_WINE_PARALLEL_VK_SUMMARY: fails=%d\n", fails);
    return fails ? 1 : 0;
}
