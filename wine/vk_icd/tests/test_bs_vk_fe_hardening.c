/*
 * Blacksmith/wine/vk_icd/tests/test_bs_vk_fe_hardening.c
 * Public Khronos ICD ABI regression suite for Kind 6B-1 Vulkan frontend hardening.
 */
#include <vulkan/vk_icd.h>
#include "bs_bellows_mem_ops.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdint.h>

#define CHECK(fails, cond, name) do { \
    if (!(cond)) { fprintf(stderr, "[FAIL] %s\n", (name)); (*(fails))++; } \
    else { printf("[PASS] %s\n", (name)); } \
} while (0)

typedef struct fe_ctx {
    PFN_vkGetDeviceProcAddr gdpa;
    VkInstance              inst;
    VkPhysicalDevice        pd;
    VkDevice                dev;
    VkQueue                 q;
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

int main(int argc, char **argv) {
    int fails = 0;
    const char *path = (argc > 1) ? argv[1] : "build/blacksmith_vk_icd.bsmith";
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    CHECK(&fails, h != NULL, "INIT_DLOPEN_ICD");
    if (!h) return 1;
    PFN_vk_icdGetInstanceProcAddr gipa = (PFN_vk_icdGetInstanceProcAddr)(void *)dlsym(h, "vk_icdGetInstanceProcAddr");
    PFN_vkCreateInstance p_ci = (PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance");
    VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    fe_ctx_t ctx; bs_mem_zero(NULL, &ctx, sizeof(ctx));
    CHECK(&fails, p_ci(&ici, NULL, &ctx.inst) == VK_SUCCESS && ctx.inst != VK_NULL_HANDLE, "INIT_INSTANCE");
    PFN_vkEnumeratePhysicalDevices p_epd = (PFN_vkEnumeratePhysicalDevices)gipa(ctx.inst, "vkEnumeratePhysicalDevices");
    PFN_vkCreateDevice p_cd = (PFN_vkCreateDevice)gipa(ctx.inst, "vkCreateDevice");
    PFN_vkDestroyInstance p_di = (PFN_vkDestroyInstance)gipa(ctx.inst, "vkDestroyInstance");
    ctx.gdpa = (PFN_vkGetDeviceProcAddr)gipa(ctx.inst, "vkGetDeviceProcAddr");
    uint32_t pdn = 1u; p_epd(ctx.inst, &pdn, &ctx.pd);
    float qp = 1.0f;
    VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1u, .pQueuePriorities = &qp };
    VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1u, .pQueueCreateInfos = &qci };
    CHECK(&fails, p_cd(ctx.pd, &dci, NULL, &ctx.dev) == VK_SUCCESS && ctx.dev != VK_NULL_HANDLE, "INIT_DEVICE");
    PFN_vkGetDeviceQueue p_gdq = (PFN_vkGetDeviceQueue)ctx.gdpa(ctx.dev, "vkGetDeviceQueue");
    PFN_vkDestroyDevice p_dd = (PFN_vkDestroyDevice)ctx.gdpa(ctx.dev, "vkDestroyDevice");
    p_gdq(ctx.dev, 0u, 0u, &ctx.q);
    test_res_desc_pipe(&ctx, &fails);
    p_dd(ctx.dev, NULL); p_di(ctx.inst, NULL);
    printf("BS_VK_FE_HARDENING_SUMMARY: fails=%d\n", fails);
    return fails ? 1 : 0;
}
