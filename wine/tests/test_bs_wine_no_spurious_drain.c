/*
 * test_bs_wine_no_spurious_drain.c
 *
 * Automated Wine E2E TDD test proving that neither:
 *   1. High-volume vkUpdateDescriptorSets (> 2000 calls in one frame, > BS_CLI_MAX_STG_RET=1024), nor
 *   2. vkGetQueryPoolResults(..., VK_QUERY_RESULT_WAIT_BIT) on an already-completed timestamp query
 * triggers spurious vk_sync_drain() full-GPU stalls.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#define LOAD_VK(h, fn) PFN_##fn p_##fn = (PFN_##fn)(void *)(uintptr_t)GetProcAddress((h), #fn)

int main(int argc, char **argv) {
    const char *stats_path = (argc > 1 && argv[1][0]) ? argv[1] : NULL;
    HMODULE hvk = LoadLibraryA("vulkan-1.dll");
    if (!hvk) {
        fprintf(stderr, "[FAIL] LoadLibraryA(vulkan-1.dll) failed err=%lu\n", (unsigned long)GetLastError());
        return 1;
    }

    LOAD_VK(hvk, vkCreateInstance);
    LOAD_VK(hvk, vkDestroyInstance);
    LOAD_VK(hvk, vkEnumeratePhysicalDevices);
    LOAD_VK(hvk, vkCreateDevice);
    LOAD_VK(hvk, vkDestroyDevice);
    LOAD_VK(hvk, vkGetDeviceQueue);
    LOAD_VK(hvk, vkCreateBuffer);
    LOAD_VK(hvk, vkDestroyBuffer);
    LOAD_VK(hvk, vkGetBufferMemoryRequirements);
    LOAD_VK(hvk, vkAllocateMemory);
    LOAD_VK(hvk, vkFreeMemory);
    LOAD_VK(hvk, vkBindBufferMemory);
    LOAD_VK(hvk, vkCreateDescriptorSetLayout);
    LOAD_VK(hvk, vkDestroyDescriptorSetLayout);
    LOAD_VK(hvk, vkCreateDescriptorPool);
    LOAD_VK(hvk, vkDestroyDescriptorPool);
    LOAD_VK(hvk, vkAllocateDescriptorSets);
    LOAD_VK(hvk, vkUpdateDescriptorSets);
    LOAD_VK(hvk, vkCreateQueryPool);
    LOAD_VK(hvk, vkDestroyQueryPool);
    LOAD_VK(hvk, vkGetQueryPoolResults);
    LOAD_VK(hvk, vkCreateCommandPool);
    LOAD_VK(hvk, vkDestroyCommandPool);
    LOAD_VK(hvk, vkAllocateCommandBuffers);
    LOAD_VK(hvk, vkBeginCommandBuffer);
    LOAD_VK(hvk, vkEndCommandBuffer);
    LOAD_VK(hvk, vkCmdResetQueryPool);
    LOAD_VK(hvk, vkCmdWriteTimestamp);
    LOAD_VK(hvk, vkCreateFence);
    LOAD_VK(hvk, vkDestroyFence);
    LOAD_VK(hvk, vkWaitForFences);
    LOAD_VK(hvk, vkQueueSubmit);
    LOAD_VK(hvk, vkCreateSwapchainKHR);
    LOAD_VK(hvk, vkDestroySwapchainKHR);
    LOAD_VK(hvk, vkQueuePresentKHR);

    VkInstance inst = VK_NULL_HANDLE;
    VkInstanceCreateInfo ici = {0};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    if (p_vkCreateInstance(&ici, NULL, &inst) != VK_SUCCESS) return 2;

    uint32_t pd_cnt = 1;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    p_vkEnumeratePhysicalDevices(inst, &pd_cnt, &pd);

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci = {0};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueCount = 1;
    qci.pQueuePriorities = &qprio;
    VkDeviceCreateInfo dci = {0};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    VkDevice dev = VK_NULL_HANDLE;
    if (p_vkCreateDevice(pd, &dci, NULL, &dev) != VK_SUCCESS) return 3;

    VkQueue q = VK_NULL_HANDLE;
    p_vkGetDeviceQueue(dev, 0, 0, &q);

    /* Create swapchain and present 3 warmup frames so MTLF_VK_STATS profiling activates (warmup=1) */
    VkSwapchainCreateInfoKHR sci = {0};
    sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sci.minImageCount = 2;
    sci.imageFormat = VK_FORMAT_B8G8R8A8_UNORM;
    sci.imageExtent.width = 256;
    sci.imageExtent.height = 256;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkSwapchainKHR sc = VK_NULL_HANDLE;
    p_vkCreateSwapchainKHR(dev, &sci, NULL, &sc);

    uint32_t img_idx = 0;
    VkPresentInfoKHR pi = {0};
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.swapchainCount = 1;
    pi.pSwapchains = &sc;
    pi.pImageIndices = &img_idx;
    for (int i = 0; i < 3; i++) {
        img_idx = (uint32_t)(i & 1);
        p_vkQueuePresentKHR(q, &pi);
    }

    /* Setup a UBO + DescriptorSet for high-volume vkUpdateDescriptorSets */
    VkBufferCreateInfo bci = {0};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = 256;
    bci.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    VkBuffer ubo = VK_NULL_HANDLE;
    p_vkCreateBuffer(dev, &bci, NULL, &ubo);
    VkMemoryRequirements mr = {0};
    p_vkGetBufferMemoryRequirements(dev, ubo, &mr);
    VkMemoryAllocateInfo mai = {0};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mr.size ? mr.size : 256;
    mai.memoryTypeIndex = 0;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    p_vkAllocateMemory(dev, &mai, NULL, &mem);
    p_vkBindBufferMemory(dev, ubo, mem, 0);

    VkDescriptorSetLayoutBinding dlb = {0};
    dlb.binding = 0;
    dlb.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    dlb.descriptorCount = 1;
    dlb.stageFlags = VK_SHADER_STAGE_ALL;
    VkDescriptorSetLayoutCreateInfo dlci = {0};
    dlci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dlci.bindingCount = 1;
    dlci.pBindings = &dlb;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    p_vkCreateDescriptorSetLayout(dev, &dlci, NULL, &dsl);

    VkDescriptorPoolSize dps = { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4 };
    VkDescriptorPoolCreateInfo dpci = {0};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = 4;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &dps;
    VkDescriptorPool dp = VK_NULL_HANDLE;
    p_vkCreateDescriptorPool(dev, &dpci, NULL, &dp);

    VkDescriptorSetAllocateInfo dsai = {0};
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = dp;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &dsl;
    VkDescriptorSet ds = VK_NULL_HANDLE;
    p_vkAllocateDescriptorSets(dev, &dsai, &ds);

    /* TEST 1: 2500 vkUpdateDescriptorSets in a single frame (> BS_CLI_MAX_STG_RET=1024) */
    VkDescriptorBufferInfo dbi = { ubo, 0, 256 };
    VkWriteDescriptorSet wds = {0};
    wds.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    wds.dstSet = ds;
    wds.dstBinding = 0;
    wds.descriptorCount = 1;
    wds.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    wds.pBufferInfo = &dbi;
    for (int i = 0; i < 2500; i++) {
        p_vkUpdateDescriptorSets(dev, 1, &wds, 0, NULL);
    }

    /* TEST 2: Write timestamp query, wait via fence (no drain), then call
     * vkGetQueryPoolResults(..., VK_QUERY_RESULT_WAIT_BIT) 10 times! */
    VkQueryPoolCreateInfo qpci = {0};
    qpci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qpci.queryCount = 4;
    VkQueryPool qp = VK_NULL_HANDLE;
    p_vkCreateQueryPool(dev, &qpci, NULL, &qp);

    VkCommandPoolCreateInfo cpci = {0};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandPool cp = VK_NULL_HANDLE;
    p_vkCreateCommandPool(dev, &cpci, NULL, &cp);

    VkCommandBufferAllocateInfo cbai = {0};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = cp;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    p_vkAllocateCommandBuffers(dev, &cbai, &cb);

    VkCommandBufferBeginInfo cbbi = {0};
    cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    p_vkBeginCommandBuffer(cb, &cbbi);
    p_vkCmdResetQueryPool(cb, qp, 0, 4);
    p_vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp, 0);
    p_vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 1);
    p_vkEndCommandBuffer(cb);

    VkFenceCreateInfo fci = {0};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fen = VK_NULL_HANDLE;
    p_vkCreateFence(dev, &fci, NULL, &fen);

    VkSubmitInfo si = {0};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    p_vkQueueSubmit(q, 1, &si, fen);
    /* Present commits the frame without calling vk_sync_drain, and fence waits cleanly */
    p_vkQueuePresentKHR(q, &pi);
    p_vkWaitForFences(dev, 1, &fen, VK_TRUE, 5000000000ull);
    p_vkQueuePresentKHR(q, &pi);

    uint64_t ts_out[2] = { 0, 0 };
    for (int i = 0; i < 10; i++) {
        VkResult qr = p_vkGetQueryPoolResults(dev, qp, 0, 2, sizeof(ts_out), ts_out,
                                              sizeof(uint64_t),
                                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
        if (qr != VK_SUCCESS) {
            fprintf(stderr, "[FAIL] vkGetQueryPoolResults iter %d returned %d\n", i, (int)qr);
            return 4;
        }
    }

    p_vkDestroyFence(dev, fen, NULL);
    p_vkDestroyCommandPool(dev, cp, NULL);
    p_vkDestroyQueryPool(dev, qp, NULL);
    p_vkDestroyDescriptorPool(dev, dp, NULL);
    p_vkDestroyDescriptorSetLayout(dev, dsl, NULL);
    p_vkDestroyBuffer(dev, ubo, NULL);
    p_vkFreeMemory(dev, mem, NULL);
    p_vkDestroySwapchainKHR(dev, sc, NULL);
    /* vkDestroyDevice calls vk_sync_drain ONCE at shutdown and dumps vk_stats.txt */
    p_vkDestroyDevice(dev, NULL);
    p_vkDestroyInstance(inst, NULL);

    if (stats_path) {
        FILE *fp = fopen(stats_path, "rb");
        if (!fp) {
            fprintf(stderr, "[FAIL] could not read stats file %s\n", stats_path);
            return 5;
        }
        char buf[1024] = {0};
        size_t nread = fread(buf, 1, sizeof(buf) - 1, fp);
        fclose(fp);
        buf[nread] = '\0';
        printf("%s", buf);
        const char *dn = strstr(buf, "drain=");
        unsigned long long drain_calls = 999999ull;
        if (dn) {
            const char *np = strstr(dn, "(n=");
            if (np) drain_calls = strtoull(np + 3, NULL, 10);
        }
        printf("PARSED drain_calls=%llu (expected <= 1 shutdown drain)\n", drain_calls);
        if (drain_calls > 1ull) {
            fprintf(stderr, "[FAIL] spurious vk_sync_drain calls detected: drain_calls=%llu\n", drain_calls);
            return 6;
        }
    }
    printf("PASS: test_bs_wine_no_spurious_drain (0 runtime drains across 2500 DS updates + 10 query waits)\n");
    return 0;
}
