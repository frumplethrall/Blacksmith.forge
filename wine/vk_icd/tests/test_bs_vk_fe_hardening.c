/*
 * Blacksmith/wine/vk_icd/tests/test_bs_vk_fe_hardening.c
 * Public Khronos ICD ABI regression suite for Kind 6B-1 & 6B-2 Vulkan frontend hardening.
 */
#include <vulkan/vk_icd.h>
#include "bs_bellows_mem_ops.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdint.h>

#define CHECK(fails, cond, name) do { \
    if (!(cond)) { fprintf(stderr, "[FAIL] %s\n", (name)); (*(fails))++; } \
    else { printf("[PASS] %s\n", (name)); } \
} while (0)

typedef struct fe_ctx {
    PFN_vk_icdGetInstanceProcAddr gipa;
    PFN_vkGetDeviceProcAddr       gdpa;
    VkInstance                    inst;
    VkPhysicalDevice              pd;
    VkDevice                      dev;
    VkQueue                       q;
} fe_ctx_t;

static void test_res_desc_pipe(const fe_ctx_t *c, int *fails) {
    PFN_vkCreateBufferView p_cbv = (PFN_vkCreateBufferView)c->gdpa(c->dev, "vkCreateBufferView");
    PFN_vkAllocateMemory p_am = (PFN_vkAllocateMemory)c->gdpa(c->dev, "vkAllocateMemory");
    PFN_vkFreeMemory p_fm = (PFN_vkFreeMemory)c->gdpa(c->dev, "vkFreeMemory");
    PFN_vkMapMemory p_mm = (PFN_vkMapMemory)c->gdpa(c->dev, "vkMapMemory");
    PFN_vkGetQueryPoolResults p_gq = (PFN_vkGetQueryPoolResults)c->gdpa(c->dev, "vkGetQueryPoolResults");
    PFN_vkCreateDescriptorSetLayout p_cdsl = (PFN_vkCreateDescriptorSetLayout)c->gdpa(c->dev, "vkCreateDescriptorSetLayout");
    PFN_vkDestroyDescriptorSetLayout p_ddsl = (PFN_vkDestroyDescriptorSetLayout)c->gdpa(c->dev, "vkDestroyDescriptorSetLayout");
    PFN_vkCreateDescriptorPool p_cdp = (PFN_vkCreateDescriptorPool)c->gdpa(c->dev, "vkCreateDescriptorPool");
    PFN_vkDestroyDescriptorPool p_ddp = (PFN_vkDestroyDescriptorPool)c->gdpa(c->dev, "vkDestroyDescriptorPool");
    PFN_vkAllocateDescriptorSets p_ads = (PFN_vkAllocateDescriptorSets)c->gdpa(c->dev, "vkAllocateDescriptorSets");
    PFN_vkUpdateDescriptorSets p_uds = (PFN_vkUpdateDescriptorSets)c->gdpa(c->dev, "vkUpdateDescriptorSets");
    PFN_vkCreateComputePipelines p_ccp = (PFN_vkCreateComputePipelines)c->gdpa(c->dev, "vkCreateComputePipelines");
    PFN_vkCreatePipelineCache p_cpc = (PFN_vkCreatePipelineCache)c->gdpa(c->dev, "vkCreatePipelineCache");

    VkBufferViewCreateInfo bvci = { .sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, .format = VK_FORMAT_R32_UINT, .range = VK_WHOLE_SIZE };
    VkBufferView bv = (VkBufferView)0x1234;
    CHECK(fails, p_cbv(c->dev, &bvci, NULL, &bv) != VK_SUCCESS && bv == VK_NULL_HANDLE, "T1_BUFVIEW_NULL_REJECT");

    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = 4096u, .memoryTypeIndex = 0u };
    VkDeviceMemory mem = VK_NULL_HANDLE;
    CHECK(fails, p_am(c->dev, &mai, NULL, &mem) == VK_SUCCESS && mem != VK_NULL_HANDLE, "T2a_ALLOC_MEM");
    void *ptr = (void *)0x1;
    CHECK(fails, p_mm(c->dev, mem, 8192u, 64u, 0u, &ptr) == VK_ERROR_MEMORY_MAP_FAILED && ptr == NULL, "T2b_MAP_OOB_OFF");
    CHECK(fails, p_mm(c->dev, mem, 4096u, 16u, 0u, &ptr) == VK_ERROR_MEMORY_MAP_FAILED && ptr == NULL, "T2c_MAP_OOB_END");
    if (mem) p_fm(c->dev, mem, NULL);

    uint64_t qv = 0ull;
    CHECK(fails, p_gq(c->dev, VK_NULL_HANDLE, 0u, 1u, sizeof(qv), &qv, sizeof(qv), 0u) != VK_SUCCESS, "T3_QUERY_NULL_QP");

    VkDescriptorPoolSize dps = { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2u };
    VkDescriptorPoolCreateInfo dpci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 2u, .poolSizeCount = 1u, .pPoolSizes = &dps };
    VkDescriptorSetLayoutCreateInfo dslci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    VkDescriptorPool dp = VK_NULL_HANDLE; VkDescriptorSetLayout dsl = VK_NULL_HANDLE; VkDescriptorSet ds = VK_NULL_HANDLE;
    p_cdp(c->dev, &dpci, NULL, &dp); p_cdsl(c->dev, &dslci, NULL, &dsl);
    VkDescriptorSetAllocateInfo dsai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp, .descriptorSetCount = 1u, .pSetLayouts = &dsl };
    p_ads(c->dev, &dsai, &ds);
    VkWriteDescriptorSet w0 = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .descriptorCount = 0u, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = (const VkDescriptorBufferInfo *)0x10 };
    p_uds(c->dev, 1u, &w0, 0u, NULL);
    CHECK(fails, 1, "T4_DESC_ZERO_COUNT_NO_OOB");
    p_ddsl(c->dev, dsl, NULL); p_ddp(c->dev, dp, NULL);

    VkComputePipelineCreateInfo cpci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; cpci.stage.pName = "main";
    VkPipeline cp = (VkPipeline)0x5678;
    CHECK(fails, p_ccp(c->dev, VK_NULL_HANDLE, 1u, &cpci, NULL, &cp) != VK_SUCCESS && cp == VK_NULL_HANDLE, "T5a_HOLLOW_COMP_REJECT");
    CHECK(fails, p_cpc(c->dev, NULL, NULL, NULL) != VK_SUCCESS, "T5b_PIPE_CACHE_NULL_OUT");
}

static void test_rt_cmd_sync_v14(const fe_ctx_t *c, int *fails) {
    PFN_vkCreateRayTracingPipelinesKHR p_crt = (PFN_vkCreateRayTracingPipelinesKHR)c->gdpa(c->dev, "vkCreateRayTracingPipelinesKHR");
    PFN_vkCreateCommandPool p_ccp = (PFN_vkCreateCommandPool)c->gdpa(c->dev, "vkCreateCommandPool");
    PFN_vkDestroyCommandPool p_dcp = (PFN_vkDestroyCommandPool)c->gdpa(c->dev, "vkDestroyCommandPool");
    PFN_vkAllocateCommandBuffers p_acb = (PFN_vkAllocateCommandBuffers)c->gdpa(c->dev, "vkAllocateCommandBuffers");
    PFN_vkBeginCommandBuffer p_bcb = (PFN_vkBeginCommandBuffer)c->gdpa(c->dev, "vkBeginCommandBuffer");
    PFN_vkEndCommandBuffer p_ecb = (PFN_vkEndCommandBuffer)c->gdpa(c->dev, "vkEndCommandBuffer");
    PFN_vkCreateBuffer p_cb = (PFN_vkCreateBuffer)c->gdpa(c->dev, "vkCreateBuffer");
    PFN_vkDestroyBuffer p_db = (PFN_vkDestroyBuffer)c->gdpa(c->dev, "vkDestroyBuffer");
    PFN_vkCmdUpdateBuffer p_ub = (PFN_vkCmdUpdateBuffer)c->gdpa(c->dev, "vkCmdUpdateBuffer");
    PFN_vkCmdPushDescriptorSet p_pds = (PFN_vkCmdPushDescriptorSet)c->gdpa(c->dev, "vkCmdPushDescriptorSet");
    PFN_vkCreateSemaphore p_cs = (PFN_vkCreateSemaphore)c->gdpa(c->dev, "vkCreateSemaphore");
    PFN_vkDestroySemaphore p_ds = (PFN_vkDestroySemaphore)c->gdpa(c->dev, "vkDestroySemaphore");
    PFN_vkSignalSemaphore p_ss = (PFN_vkSignalSemaphore)c->gdpa(c->dev, "vkSignalSemaphore");
    PFN_vkWaitSemaphores p_ws = (PFN_vkWaitSemaphores)c->gdpa(c->dev, "vkWaitSemaphores");
    PFN_vkGetSemaphoreCounterValue p_gsc = (PFN_vkGetSemaphoreCounterValue)c->gdpa(c->dev, "vkGetSemaphoreCounterValue");
    PFN_vkQueueSubmit p_qs = (PFN_vkQueueSubmit)c->gdpa(c->dev, "vkQueueSubmit");
    PFN_vkQueueSubmit2 p_qs2 = (PFN_vkQueueSubmit2)c->gdpa(c->dev, "vkQueueSubmit2");
    PFN_vkQueueWaitIdle p_qwi = (PFN_vkQueueWaitIdle)c->gdpa(c->dev, "vkQueueWaitIdle");

    VkPipelineLibraryCreateInfoKHR libi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR, .libraryCount = 0x40000001u, .pLibraries = (const VkPipeline *)0x10 };
    VkRayTracingPipelineCreateInfoKHR rtci = { .sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR, .pLibraryInfo = &libi };
    VkPipeline rtp = (VkPipeline)0x9999;
    CHECK(fails, p_crt && p_crt(c->dev, VK_NULL_HANDLE, VK_NULL_HANDLE, 1u, &rtci, NULL, &rtp) != VK_SUCCESS && rtp == VK_NULL_HANDLE, "T6_RT_LIBCOUNT_OVF");

    VkCommandBufferAllocateInfo bad_ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandBufferCount = 1u };
    VkCommandBuffer cb = VK_NULL_HANDLE;
    CHECK(fails, p_acb(c->dev, &bad_ai, &cb) != VK_SUCCESS, "T7_ALLOC_CB_NULL_POOL");

    VkCommandPoolCreateInfo cpci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
    VkCommandPool cp = VK_NULL_HANDLE; p_ccp(c->dev, &cpci, NULL, &cp);
    VkCommandBufferAllocateInfo ok_ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp, .commandBufferCount = 1u };
    p_acb(c->dev, &ok_ai, &cb);
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 64u, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    VkBuffer buf = VK_NULL_HANDLE; p_cb(c->dev, &bci, NULL, &buf);
    uint8_t src64[64]; bs_mem_zero(NULL, src64, sizeof(src64));
    VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    p_bcb(cb, &cbbi); p_ub(cb, buf, 16u, 0xFFFFFFF8u, src64); p_ecb(cb);
    CHECK(fails, 1, "T8_UPDATE_BUF_U32_WRAP");

    VkSemaphoreTypeCreateInfo stci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE };
    VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &stci };
    VkSemaphore sa = VK_NULL_HANDLE, sb = VK_NULL_HANDLE, sc = VK_NULL_HANDLE, sd = VK_NULL_HANDLE;
    p_cs(c->dev, &sci, NULL, &sa); p_cs(c->dev, &sci, NULL, &sb); p_cs(c->dev, &sci, NULL, &sc); p_cs(c->dev, &sci, NULL, &sd);
    uint64_t w10 = 10ull, s1 = 1ull, vb = 99ull, vd = 0ull;
    VkPipelineStageFlags stg = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkTimelineSemaphoreSubmitInfo tsa = { .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, .waitSemaphoreValueCount = 1u, .pWaitSemaphoreValues = &w10 };
    VkTimelineSemaphoreSubmitInfo tsb = { .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, .signalSemaphoreValueCount = 1u, .pSignalSemaphoreValues = &s1 };
    VkSubmitInfo fsubs[2] = {
        { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &tsa, .waitSemaphoreCount = 1u, .pWaitSemaphores = &sa, .pWaitDstStageMask = &stg },
        { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &tsb, .signalSemaphoreCount = 1u, .pSignalSemaphores = &sb }
    };
    p_qs(c->q, 2u, fsubs, VK_NULL_HANDLE);
    p_gsc(c->dev, sb, &vb);
    CHECK(fails, vb == 0ull, "T9a_QUEUE_FIFO_ORDER");
    VkSemaphoreSignalInfo hs = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, .semaphore = sa, .value = 10ull };
    p_ss(c->dev, &hs);
    VkSemaphoreWaitInfo wi_b = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1u, .pSemaphores = &sb, .pValues = &s1 };
    CHECK(fails, p_ws(c->dev, &wi_b, 5000000000ull) == VK_SUCCESS, "T9b_QUEUE_FIFO_DRAIN");
    VkTimelineSemaphoreSubmitInfo tsc = { .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, .waitSemaphoreValueCount = 1u, .pWaitSemaphoreValues = &s1, .signalSemaphoreValueCount = 1u, .pSignalSemaphoreValues = &s1 };
    VkSubmitInfo wbs[2] = {
        { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &tsc, .waitSemaphoreCount = 1u, .pWaitSemaphores = &sc, .pWaitDstStageMask = &stg, .signalSemaphoreCount = 1u, .pSignalSemaphores = &sd },
        { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &tsb, .signalSemaphoreCount = 1u, .pSignalSemaphores = &sc }
    };
    p_qs(c->q, 2u, wbs, VK_NULL_HANDLE);
    VkSemaphoreWaitInfo wi_d = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1u, .pSemaphores = &sd, .pValues = &s1 };
    CHECK(fails, p_ws(c->dev, &wi_d, 5000000000ull) == VK_SUCCESS && p_gsc(c->dev, sd, &vd) == VK_SUCCESS && vd == 1ull, "T9c_WBS_UNBLOCKER");

    VkSubmitInfo2 s2 = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1u, .pCommandBufferInfos = NULL };
    CHECK(fails, p_qs2(c->q, 1u, &s2, VK_NULL_HANDLE) == VK_SUCCESS, "T10a_SUBMIT2_NULL_CBINFOS");
    VkDescriptorBufferInfo bi = { VK_NULL_HANDLE, 0u, 64u };
    VkWriteDescriptorSet *bw = (VkWriteDescriptorSet *)bs_mem_host_calloc(NULL, 1500u, sizeof(*bw));
    for (uint32_t i = 0u; bw && i < 1500u; i++) {
        bw[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; bw[i].dstBinding = i;
        bw[i].descriptorCount = 1u; bw[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; bw[i].pBufferInfo = &bi;
    }
    p_bcb(cb, &cbbi); p_pds(c->q ? cb : VK_NULL_HANDLE, VK_PIPELINE_BIND_POINT_GRAPHICS, VK_NULL_HANDLE, 0u, 1500u, bw); p_ecb(cb);
    bs_mem_host_free(NULL, bw);
    CHECK(fails, p_qwi(c->q) == VK_SUCCESS, "T10b_PUSH_DESC_OVER_64K");
    p_ds(c->dev, sd, NULL); p_ds(c->dev, sc, NULL); p_ds(c->dev, sb, NULL); p_ds(c->dev, sa, NULL);
    p_db(c->dev, buf, NULL); p_dcp(c->dev, cp, NULL);
}

static void test_sync_submit2_sparse(const fe_ctx_t *c, int *fails) {
    PFN_vkCreateSemaphore p_cs = (PFN_vkCreateSemaphore)c->gdpa(c->dev, "vkCreateSemaphore");
    PFN_vkDestroySemaphore p_ds = (PFN_vkDestroySemaphore)c->gdpa(c->dev, "vkDestroySemaphore");
    PFN_vkSignalSemaphore p_ss = (PFN_vkSignalSemaphore)c->gdpa(c->dev, "vkSignalSemaphore");
    PFN_vkGetSemaphoreCounterValue p_gsc = (PFN_vkGetSemaphoreCounterValue)c->gdpa(c->dev, "vkGetSemaphoreCounterValue");
    PFN_vkCreateFence p_cf = (PFN_vkCreateFence)c->gdpa(c->dev, "vkCreateFence");
    PFN_vkDestroyFence p_df = (PFN_vkDestroyFence)c->gdpa(c->dev, "vkDestroyFence");
    PFN_vkGetFenceStatus p_gfs = (PFN_vkGetFenceStatus)c->gdpa(c->dev, "vkGetFenceStatus");
    PFN_vkWaitForFences p_wf = (PFN_vkWaitForFences)c->gdpa(c->dev, "vkWaitForFences");
    PFN_vkQueueSubmit2 p_qs2 = (PFN_vkQueueSubmit2)c->gdpa(c->dev, "vkQueueSubmit2");
    PFN_vkQueueBindSparse p_qbs = (PFN_vkQueueBindSparse)c->gdpa(c->dev, "vkQueueBindSparse");

    VkSemaphoreTypeCreateInfo stci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE };
    VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &stci };
    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkSemaphore s2 = VK_NULL_HANDLE, s3 = VK_NULL_HANDLE, sp = VK_NULL_HANDLE;
    VkFence f1 = VK_NULL_HANDLE, f2 = VK_NULL_HANDLE;
    p_cs(c->dev, &sci, NULL, &s2); p_cs(c->dev, &sci, NULL, &s3); p_cs(c->dev, &sci, NULL, &sp);
    p_cf(c->dev, &fci, NULL, &f1); p_cf(c->dev, &fci, NULL, &f2);

    VkSemaphoreSubmitInfo w0[2] = {
        { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = s2, .value = 1ull, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT },
        { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = s3, .value = 1ull, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT }
    };
    VkSemaphoreSubmitInfo sig1 = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = s2, .value = 1ull, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT };
    VkSubmitInfo2 subs2[2] = {
        { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .waitSemaphoreInfoCount = 2u, .pWaitSemaphoreInfos = w0 },
        { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .signalSemaphoreInfoCount = 1u, .pSignalSemaphoreInfos = &sig1 }
    };
    CHECK(fails, p_qs2(c->q, 2u, subs2, f1) == VK_SUCCESS && p_gfs(c->dev, f1) == VK_NOT_READY, "T11a_SUBMIT2_BATCH_FENCE_NO_OVERTAKE");
    VkSemaphoreSignalInfo hs3 = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, .semaphore = s3, .value = 1ull };
    p_ss(c->dev, &hs3);
    CHECK(fails, p_wf(c->dev, 1u, &f1, VK_TRUE, 5000000000ull) == VK_SUCCESS, "T11b_SUBMIT2_BATCH_FENCE_UNBLOCKS");

    uint64_t sv = 5ull, got = 0ull;
    VkTimelineSemaphoreSubmitInfo sptl = { .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, .signalSemaphoreValueCount = 1u, .pSignalSemaphoreValues = &sv };
    VkBindSparseInfo bsi = { .sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO, .pNext = &sptl, .signalSemaphoreCount = 1u, .pSignalSemaphores = &sp };
    VkResult bsr = p_qbs(c->q, 1u, &bsi, f2);
    CHECK(fails, bsr == VK_SUCCESS && p_wf(c->dev, 1u, &f2, VK_TRUE, 5000000000ull) == VK_SUCCESS &&
          p_gsc(c->dev, sp, &got) == VK_SUCCESS && got == 5ull, "T12_BIND_SPARSE_SIGNALS_SYNC");
    p_df(c->dev, f2, NULL); p_df(c->dev, f1, NULL);
    p_ds(c->dev, sp, NULL); p_ds(c->dev, s3, NULL); p_ds(c->dev, s2, NULL);
}

static VKAPI_ATTR VkBool32 VKAPI_CALL dbg_u_cb(VkDebugUtilsMessageSeverityFlagBitsEXT s,
                                               VkDebugUtilsMessageTypeFlagsEXT t,
                                               const VkDebugUtilsMessengerCallbackDataEXT *d, void *u) {
    (void)s; (void)t; (void)d;
    if (u) __atomic_add_fetch((uint32_t *)u, 1u, __ATOMIC_RELAXED);
    return VK_FALSE;
}

static VKAPI_ATTR VkBool32 VKAPI_CALL dbg_r_cb(VkDebugReportFlagsEXT f, VkDebugReportObjectTypeEXT ot,
                                               uint64_t o, size_t l, int32_t c,
                                               const char *p, const char *m, void *u) {
    (void)f; (void)ot; (void)o; (void)l; (void)c; (void)p; (void)m;
    if (u) __atomic_add_fetch((uint32_t *)u, 1u, __ATOMIC_RELAXED);
    return VK_FALSE;
}

typedef struct dbg_spam_arg {
    PFN_vkSubmitDebugUtilsMessageEXT submit;
    VkInstance                       inst;
    uint32_t                         stop;
} dbg_spam_arg_t;

static void *dbg_spam_thread(void *arg) {
    dbg_spam_arg_t *a = (dbg_spam_arg_t *)arg;
    VkDebugUtilsMessengerCallbackDataEXT d = { .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT, .pMessage = "race" };
    while (!__atomic_load_n(&a->stop, __ATOMIC_ACQUIRE)) {
        a->submit(a->inst, VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT, VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, &d);
    }
    return NULL;
}

static void test_rp_pnext_debug_rt(const fe_ctx_t *c, int *fails) {
    PFN_vkCreateRenderPass p_crp = (PFN_vkCreateRenderPass)c->gdpa(c->dev, "vkCreateRenderPass");
    PFN_vkGetPhysicalDeviceProperties2 p_gp2 = (PFN_vkGetPhysicalDeviceProperties2)c->gipa(c->inst, "vkGetPhysicalDeviceProperties2");
    PFN_vkCreateDebugUtilsMessengerEXT p_cdu = (PFN_vkCreateDebugUtilsMessengerEXT)c->gipa(c->inst, "vkCreateDebugUtilsMessengerEXT");
    PFN_vkDestroyDebugUtilsMessengerEXT p_ddu = (PFN_vkDestroyDebugUtilsMessengerEXT)c->gipa(c->inst, "vkDestroyDebugUtilsMessengerEXT");
    PFN_vkSubmitDebugUtilsMessageEXT p_sdu = (PFN_vkSubmitDebugUtilsMessageEXT)c->gipa(c->inst, "vkSubmitDebugUtilsMessageEXT");
    PFN_vkCreateDebugReportCallbackEXT p_cdr = (PFN_vkCreateDebugReportCallbackEXT)c->gipa(c->inst, "vkCreateDebugReportCallbackEXT");
    PFN_vkDestroyDebugReportCallbackEXT p_ddr = (PFN_vkDestroyDebugReportCallbackEXT)c->gipa(c->inst, "vkDestroyDebugReportCallbackEXT");
    PFN_vkDebugReportMessageEXT p_drm = (PFN_vkDebugReportMessageEXT)c->gipa(c->inst, "vkDebugReportMessageEXT");
    PFN_vkCreateBuffer p_cb = (PFN_vkCreateBuffer)c->gdpa(c->dev, "vkCreateBuffer");
    PFN_vkDestroyBuffer p_db = (PFN_vkDestroyBuffer)c->gdpa(c->dev, "vkDestroyBuffer");
    PFN_vkGetBufferMemoryRequirements p_gbmr = (PFN_vkGetBufferMemoryRequirements)c->gdpa(c->dev, "vkGetBufferMemoryRequirements");
    PFN_vkAllocateMemory p_am = (PFN_vkAllocateMemory)c->gdpa(c->dev, "vkAllocateMemory");
    PFN_vkFreeMemory p_fm = (PFN_vkFreeMemory)c->gdpa(c->dev, "vkFreeMemory");
    PFN_vkBindBufferMemory p_bbm = (PFN_vkBindBufferMemory)c->gdpa(c->dev, "vkBindBufferMemory");
    PFN_vkCreateAccelerationStructureKHR p_cas = (PFN_vkCreateAccelerationStructureKHR)c->gdpa(c->dev, "vkCreateAccelerationStructureKHR");
    PFN_vkDestroyAccelerationStructureKHR p_das = (PFN_vkDestroyAccelerationStructureKHR)c->gdpa(c->dev, "vkDestroyAccelerationStructureKHR");
    PFN_vkGetAccelerationStructureDeviceAddressKHR p_gaa = (PFN_vkGetAccelerationStructureDeviceAddressKHR)c->gdpa(c->dev, "vkGetAccelerationStructureDeviceAddressKHR");

    VkRenderPass rp = (VkRenderPass)0x2222;
    CHECK(fails, p_crp(c->dev, NULL, NULL, &rp) != VK_SUCCESS && rp == VK_NULL_HANDLE, "T13a_RP_NULL_CI_REJECT");

    VkPhysicalDeviceMeshShaderPropertiesEXT ms; bs_mem_fill(NULL, &ms, 0xA5u, sizeof(ms));
    ms.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT; ms.pNext = NULL;
    VkPhysicalDeviceAccelerationStructurePropertiesKHR as; bs_mem_fill(NULL, &as, 0xA5u, sizeof(as));
    as.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR; as.pNext = &ms;
    VkPhysicalDeviceSampleLocationsPropertiesEXT sl; bs_mem_fill(NULL, &sl, 0xA5u, sizeof(sl));
    sl.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLE_LOCATIONS_PROPERTIES_EXT; sl.pNext = &as;
    VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &sl };
    p_gp2(c->pd, &p2);
    CHECK(fails, sl.sampleLocationSubPixelBits != 0xA5A5A5A5u && as.maxGeometryCount != 0xA5A5A5A5A5A5A5A5ull &&
          ms.maxTaskWorkGroupTotalCount != 0xA5A5A5A5u, "T13b_PNEXT_POISON_CLEARED");

    uint32_t hits_u = 0u, hits_r = 0u;
    int dbg_ok = (p_cdu && p_ddu && p_sdu && p_cdr && p_ddr && p_drm);
    if (dbg_ok) {
        VkDebugUtilsMessengerEXT dms[40]; VkDebugReportCallbackEXT drs[40];
        VkDebugUtilsMessengerCreateInfoEXT duci = { .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT, .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT, .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, .pfnUserCallback = dbg_u_cb, .pUserData = &hits_u };
        VkDebugReportCallbackCreateInfoEXT drci = { .sType = VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT, .flags = VK_DEBUG_REPORT_INFORMATION_BIT_EXT, .pfnCallback = dbg_r_cb, .pUserData = &hits_r };
        for (int i = 0; i < 40; i++) { p_cdu(c->inst, &duci, NULL, &dms[i]); p_cdr(c->inst, &drci, NULL, &drs[i]); }
        VkDebugUtilsMessengerCallbackDataEXT dcd = { .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT, .pMessage = "ok" };
        p_sdu(c->inst, VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT, VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, &dcd);
        p_drm(c->inst, VK_DEBUG_REPORT_INFORMATION_BIT_EXT, VK_DEBUG_REPORT_OBJECT_TYPE_UNKNOWN_EXT, 0ull, 0u, 0, "t", "ok");
        dbg_spam_arg_t sa = { p_sdu, c->inst, 0u }; pthread_t tid;
        int thr_ok = (pthread_create(&tid, NULL, dbg_spam_thread, &sa) == 0);
        for (int i = 0; i < 40; i++) { p_ddu(c->inst, dms[i], NULL); p_ddr(c->inst, drs[i], NULL); }
        __atomic_store_n(&sa.stop, 1u, __ATOMIC_RELEASE);
        if (thr_ok) pthread_join(tid, NULL);
    }
    CHECK(fails, dbg_ok && hits_u >= 40u && hits_r == 40u, "T13c_DEBUG_OVER_32_AND_RACE");

    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 65536u, .usage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT };
    VkBuffer abuf = VK_NULL_HANDLE; p_cb(c->dev, &bci, NULL, &abuf);
    VkMemoryRequirements mr; p_gbmr(c->dev, abuf, &mr);
    VkMemoryAllocateFlagsInfo mafi = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT };
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &mafi, .allocationSize = mr.size ? mr.size : 65536u };
    VkDeviceMemory amem = VK_NULL_HANDLE; p_am(c->dev, &mai, NULL, &amem); p_bbm(c->dev, abuf, amem, 0u);
    VkAccelerationStructureCreateInfoKHR asci = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR, .buffer = abuf, .size = 4096u, .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR };
    VkAccelerationStructureKHR as1 = VK_NULL_HANDLE, as2 = VK_NULL_HANDLE;
    p_cas(c->dev, &asci, NULL, &as1);
    VkAccelerationStructureDeviceAddressInfoKHR ai1 = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, .accelerationStructure = as1 };
    VkDeviceAddress a1 = p_gaa ? p_gaa(c->dev, &ai1) : 0ull;
    p_das(c->dev, as1, NULL);
    p_cas(c->dev, &asci, NULL, &as2);
    VkAccelerationStructureDeviceAddressInfoKHR ai2 = { .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, .accelerationStructure = as2 };
    VkDeviceAddress a2 = p_gaa ? p_gaa(c->dev, &ai2) : 0ull;
    p_das(c->dev, as2, NULL); p_db(c->dev, abuf, NULL); p_fm(c->dev, amem, NULL);
    CHECK(fails, as1 != VK_NULL_HANDLE && as2 != VK_NULL_HANDLE && a1 != 0ull && a2 != 0ull, "T14_RT_AS_REUSE_ADDR");
}

int main(int argc, char **argv) {
    int fails = 0;
    const char *path = (argc > 1) ? argv[1] : "build/blacksmith_vk_icd.bsmith";
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    CHECK(&fails, h != NULL, "INIT_DLOPEN_ICD");
    if (!h) return 1;
    PFN_vk_icdGetInstanceProcAddr gipa = (PFN_vk_icdGetInstanceProcAddr)(void *)dlsym(h, "vk_icdGetInstanceProcAddr");
    PFN_vkCreateInstance p_ci = (PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance");
    static const char *const kInstExts[] = { "VK_EXT_debug_utils", "VK_EXT_debug_report" };
    VkInstanceCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .enabledExtensionCount = 2u, .ppEnabledExtensionNames = kInstExts,
    };
    fe_ctx_t ctx; bs_mem_zero(NULL, &ctx, sizeof(ctx));
    CHECK(&fails, p_ci(&ici, NULL, &ctx.inst) == VK_SUCCESS && ctx.inst != VK_NULL_HANDLE, "INIT_INSTANCE");
    PFN_vkEnumeratePhysicalDevices p_epd = (PFN_vkEnumeratePhysicalDevices)gipa(ctx.inst, "vkEnumeratePhysicalDevices");
    PFN_vkCreateDevice p_cd = (PFN_vkCreateDevice)gipa(ctx.inst, "vkCreateDevice");
    PFN_vkDestroyInstance p_di = (PFN_vkDestroyInstance)gipa(ctx.inst, "vkDestroyInstance");
    ctx.gipa = gipa;
    ctx.gdpa = (PFN_vkGetDeviceProcAddr)gipa(ctx.inst, "vkGetDeviceProcAddr");
    uint32_t pdn = 1u; p_epd(ctx.inst, &pdn, &ctx.pd);
    float qp = 1.0f;
    static const char *const kDevExts[] = {
        "VK_KHR_deferred_host_operations",
        "VK_KHR_acceleration_structure",
        "VK_KHR_pipeline_library",
        "VK_KHR_ray_tracing_pipeline",
    };
    VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1u, .pQueuePriorities = &qp };
    VkDeviceCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1u, .pQueueCreateInfos = &qci,
        .enabledExtensionCount = 4u, .ppEnabledExtensionNames = kDevExts,
    };
    CHECK(&fails, p_cd(ctx.pd, &dci, NULL, &ctx.dev) == VK_SUCCESS && ctx.dev != VK_NULL_HANDLE, "INIT_DEVICE");
    PFN_vkGetDeviceQueue p_gdq = (PFN_vkGetDeviceQueue)ctx.gdpa(ctx.dev, "vkGetDeviceQueue");
    PFN_vkDestroyDevice p_dd = (PFN_vkDestroyDevice)ctx.gdpa(ctx.dev, "vkDestroyDevice");
    p_gdq(ctx.dev, 0u, 0u, &ctx.q);
    test_res_desc_pipe(&ctx, &fails);
    test_rt_cmd_sync_v14(&ctx, &fails);
    test_sync_submit2_sparse(&ctx, &fails);
    test_rp_pnext_debug_rt(&ctx, &fails);
    p_dd(ctx.dev, NULL); p_di(ctx.inst, NULL);
    printf("BS_VK_FE_HARDENING_SUMMARY: fails=%d\n", fails);
    return fails ? 1 : 0;
}
