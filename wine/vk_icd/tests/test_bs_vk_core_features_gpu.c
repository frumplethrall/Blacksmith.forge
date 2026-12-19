/*
 * Blacksmith/wine/vk_icd/tests/test_bs_vk_core_features_gpu.c
 * Real-boundary Khronos Vulkan Loader + VK_LAYER_KHRONOS_validation +
 * BS_CORE_STRICT=1 + BLACKSMITH_VK_STRICT=1 + MTL_DEBUG_LAYER=1 GPU regression
 * suite for Core 1.0 VkPhysicalDeviceFeatures:
 *   - Kind #3A: pipelineStatisticsQuery (VK_QUERY_TYPE_PIPELINE_STATISTICS)
 *   - Kind #3B: wideLines (line topologies, dynamic lineWidth, POLYGON_MODE_LINE, w<=0 clip)
 */
#include <vulkan/vulkan.h>
#include "bs_abi_vk_wire.h"
#include "bs_bellows_mem_ops.h"
#include "shaders/dxvk_exts_spv.h"
#include "shaders/k1c_shaders_spv.h"
#include "shaders/xfb_shaders_spv.h"
#include "vk_icd_nibbler_gate.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct val_state {
    int unexpected_errors;
    int unexpected_warnings;
    int fails;
} val_state_t;

typedef struct gpu_buf {
    VkBuffer       buf;
    VkDeviceMemory mem;
    void          *cpu;
    VkDeviceSize   size;
} gpu_buf_t;

typedef struct pstat_ctx {
    VkDevice                         dev;
    VkQueue                          q;
    VkPhysicalDeviceMemoryProperties mp;
    VkCommandPool                    pool;
    VkCommandBuffer                  cmd;
    VkFence                          fence;
    VkImage                          img;
    VkDeviceMemory                   imem;
    VkImageView                      iv;
    VkRenderPass                     rp;
    VkFramebuffer                    fb;
    VkPipelineLayout                 gfx_pl;
    VkPipeline                       gfx_pipe;
    VkPipeline                       discard_pipe;
    VkDescriptorSetLayout            comp_dsl;
    VkPipelineLayout                 comp_pl;
    VkPipeline                       comp_pipe;
    VkDescriptorPool                 dp;
    VkDescriptorSet                  ds;
    gpu_buf_t                        ssbo[3];
    gpu_buf_t                        copy_buf;
    VkQueryPool                      pstat_qp;
    VkQueryPool                      occ_qp;
} pstat_ctx_t;

#define CHECK(st, cond, fmt, ...) do {                                        \
    if (!(cond)) {                                                            \
        fprintf(stderr, "[FAIL] " fmt "\n", ##__VA_ARGS__);                   \
        (st)->fails++;                                                        \
    } else {                                                                  \
        printf("[PASS] " fmt "\n", ##__VA_ARGS__);                            \
    }                                                                         \
} while (0)

static const VkQueryPipelineStatisticFlags kPstatMask =
    VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_VERTICES_BIT |
    VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT |
    VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT |
    VK_QUERY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS_BIT |
    VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT |
    VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT |
    VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT;

enum {
    PSTAT_IDX_IA_VERTS = 0,
    PSTAT_IDX_IA_PRIMS = 1,
    PSTAT_IDX_VS_INV   = 2,
    PSTAT_IDX_CLIP_INV = 3,
    PSTAT_IDX_CLIP_PRM = 4,
    PSTAT_IDX_FS_INV   = 5,
    PSTAT_IDX_CS_INV   = 6,
    PSTAT_VAL_COUNT    = 7,
    PSTAT_AVAIL_IDX    = 7,
    PSTAT_STRIDE_ELEMS = 8,
    PSTAT_QUERY_COUNT  = 5
};

static VKAPI_ATTR VkBool32 VKAPI_CALL debug_cb(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT msg_type,
    const VkDebugUtilsMessengerCallbackDataEXT *data,
    void *user_data) {
    val_state_t *st = (val_state_t *)user_data;
    const char *id_name = (data && data->pMessageIdName) ? data->pMessageIdName : "(none)";
    const char *msg     = (data && data->pMessage) ? data->pMessage : "(null)";
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        fprintf(stderr, "  [VUID-ERROR] [%s] %s\n", id_name, msg);
        if (st) st->unexpected_errors++;
    } else if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) &&
               (msg_type & (VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                            VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT))) {
        fprintf(stderr, "  [VUID-WARN] [%s] %s\n", id_name, msg);
        if (st) st->unexpected_warnings++;
    }
    return VK_FALSE;
}

static VkResult create_validated_instance(val_state_t *st, VkInstance *out_inst,
                                          VkDebugUtilsMessengerEXT *out_msg) {
    const char *layers[] = { "VK_LAYER_KHRONOS_validation" };
    const char *exts[]   = { VK_EXT_DEBUG_UTILS_EXTENSION_NAME };

    VkDebugUtilsMessengerCreateInfoEXT dci;
    bs_mem_zero(NULL, &dci, sizeof(dci));
    dci.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    dci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
    dci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                      VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                      VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    dci.pfnUserCallback = debug_cb;
    dci.pUserData       = st;

    VkApplicationInfo app;
    bs_mem_zero(NULL, &app, sizeof(app));
    app.sType              = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName   = "bs_vk_core_features_gpu";
    app.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    app.pEngineName        = "Blacksmith";
    app.engineVersion      = VK_MAKE_VERSION(4, 0, 0);
    app.apiVersion         = VK_API_VERSION_1_4;

    VkInstanceCreateInfo ici;
    bs_mem_zero(NULL, &ici, sizeof(ici));
    ici.sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pNext                   = &dci;
    ici.pApplicationInfo        = &app;
    ici.enabledLayerCount       = 1u;
    ici.ppEnabledLayerNames     = layers;
    ici.enabledExtensionCount   = 1u;
    ici.ppEnabledExtensionNames = exts;

    VkResult r = vkCreateInstance(&ici, NULL, out_inst);
    if (r != VK_SUCCESS) return r;
    PFN_vkCreateDebugUtilsMessengerEXT p_create =
        (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(*out_inst, "vkCreateDebugUtilsMessengerEXT");
    if (!p_create) return VK_ERROR_EXTENSION_NOT_PRESENT;
    return p_create(*out_inst, &dci, NULL, out_msg);
}

static void destroy_validated_instance(VkInstance inst, VkDebugUtilsMessengerEXT msg) {
    if (!inst) return;
    if (msg != VK_NULL_HANDLE) {
        PFN_vkDestroyDebugUtilsMessengerEXT p_destroy =
            (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(inst, "vkDestroyDebugUtilsMessengerEXT");
        if (p_destroy) p_destroy(inst, msg, NULL);
    }
    vkDestroyInstance(inst, NULL);
}

static uint32_t find_mem_type(const VkPhysicalDeviceMemoryProperties *mp,
                              uint32_t bits, VkMemoryPropertyFlags req) {
    for (uint32_t i = 0u; i < mp->memoryTypeCount; i++) {
        if ((bits & (1u << i)) && ((mp->memoryTypes[i].propertyFlags & req) == req)) return i;
    }
    return UINT32_MAX;
}

static int create_gpu_buf(VkDevice dev, const VkPhysicalDeviceMemoryProperties *mp,
                          VkDeviceSize sz, VkBufferUsageFlags usage, gpu_buf_t *out) {
    bs_mem_zero(NULL, out, sizeof(*out));
    out->size = sz;
    VkBufferCreateInfo bci;
    bs_mem_zero(NULL, &bci, sizeof(bci));
    bci.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size        = sz;
    bci.usage       = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(dev, &bci, NULL, &out->buf) != VK_SUCCESS) return 0;

    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev, out->buf, &mr);
    uint32_t mt = find_mem_type(mp, mr.memoryTypeBits,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mt == UINT32_MAX) return 0;

    VkMemoryAllocateInfo mai;
    bs_mem_zero(NULL, &mai, sizeof(mai));
    mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize  = mr.size;
    mai.memoryTypeIndex = mt;
    if (vkAllocateMemory(dev, &mai, NULL, &out->mem) != VK_SUCCESS) return 0;
    if (vkBindBufferMemory(dev, out->buf, out->mem, 0u) != VK_SUCCESS) return 0;
    if (vkMapMemory(dev, out->mem, 0u, sz, 0u, &out->cpu) != VK_SUCCESS) return 0;
    bs_mem_zero(NULL, out->cpu, (size_t)sz);
    return 1;
}

static void destroy_gpu_buf(VkDevice dev, gpu_buf_t *b) {
    if (!b) return;
    if (b->cpu && b->mem) vkUnmapMemory(dev, b->mem);
    if (b->buf) vkDestroyBuffer(dev, b->buf, NULL);
    if (b->mem) vkFreeMemory(dev, b->mem, NULL);
    bs_mem_zero(NULL, b, sizeof(*b));
}

static VkShaderModule create_spv_mod(VkDevice dev, const uint32_t *words, size_t byte_len) {
    VkShaderModuleCreateInfo smci;
    bs_mem_zero(NULL, &smci, sizeof(smci));
    smci.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smci.codeSize = byte_len;
    smci.pCode    = words;
    VkShaderModule m = VK_NULL_HANDLE;
    if (vkCreateShaderModule(dev, &smci, NULL, &m) != VK_SUCCESS) return VK_NULL_HANDLE;
    return m;
}

static VkPipeline build_gfx_pipe(VkDevice dev, VkRenderPass rp, VkPipelineLayout pl,
                                 VkShaderModule vs, VkShaderModule fs, int raster_discard) {
    VkPipelineShaderStageCreateInfo stages[2];
    bs_mem_zero(NULL, stages, sizeof(stages));
    stages[0].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage  = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs;
    stages[0].pName  = "main";
    stages[1].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fs;
    stages[1].pName  = "main";

    VkPipelineVertexInputStateCreateInfo vi;
    bs_mem_zero(NULL, &vi, sizeof(vi));
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    VkPipelineInputAssemblyStateCreateInfo ia;
    bs_mem_zero(NULL, &ia, sizeof(ia));
    ia.sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkViewport vp = { 0.0f, 0.0f, 16.0f, 16.0f, 0.0f, 1.0f };
    VkRect2D sc   = { { 0, 0 }, { 16u, 16u } };
    VkPipelineViewportStateCreateInfo vps;
    bs_mem_zero(NULL, &vps, sizeof(vps));
    vps.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vps.viewportCount = 1u;
    vps.pViewports    = &vp;
    vps.scissorCount  = 1u;
    vps.pScissors     = &sc;

    VkPipelineRasterizationStateCreateInfo rs;
    bs_mem_zero(NULL, &rs, sizeof(rs));
    rs.sType                   = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.rasterizerDiscardEnable = raster_discard ? VK_TRUE : VK_FALSE;
    rs.polygonMode             = VK_POLYGON_MODE_FILL;
    rs.cullMode                = VK_CULL_MODE_NONE;
    rs.frontFace               = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth               = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms;
    bs_mem_zero(NULL, &ms, sizeof(ms));
    ms.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState ba;
    bs_mem_zero(NULL, &ba, sizeof(ba));
    ba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

    VkPipelineColorBlendStateCreateInfo cb;
    bs_mem_zero(NULL, &cb, sizeof(cb));
    cb.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1u;
    cb.pAttachments    = &ba;

    VkGraphicsPipelineCreateInfo gpci;
    bs_mem_zero(NULL, &gpci, sizeof(gpci));
    gpci.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gpci.stageCount          = raster_discard ? 1u : 2u;
    gpci.pStages             = stages;
    gpci.pVertexInputState   = &vi;
    gpci.pInputAssemblyState = &ia;
    gpci.pViewportState      = &vps;
    gpci.pRasterizationState = &rs;
    gpci.pMultisampleState   = &ms;
    gpci.pColorBlendState    = &cb;
    gpci.layout              = pl;
    gpci.renderPass          = rp;

    VkPipeline pipe = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1u, &gpci, NULL, &pipe) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return pipe;
}

static int init_pstat_render_target(pstat_ctx_t *c) {
    VkImageCreateInfo ici;
    bs_mem_zero(NULL, &ici, sizeof(ici));
    ici.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType     = VK_IMAGE_TYPE_2D;
    ici.format        = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent        = (VkExtent3D){ 16u, 16u, 1u };
    ici.mipLevels     = 1u;
    ici.arrayLayers   = 1u;
    ici.samples       = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ici.usage         = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ici.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(c->dev, &ici, NULL, &c->img) != VK_SUCCESS) return 0;

    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(c->dev, c->img, &mr);
    uint32_t mt = find_mem_type(&c->mp, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mt == UINT32_MAX) return 0;
    VkMemoryAllocateInfo mai;
    bs_mem_zero(NULL, &mai, sizeof(mai));
    mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize  = mr.size;
    mai.memoryTypeIndex = mt;
    if (vkAllocateMemory(c->dev, &mai, NULL, &c->imem) != VK_SUCCESS) return 0;
    if (vkBindImageMemory(c->dev, c->img, c->imem, 0u) != VK_SUCCESS) return 0;

    VkImageViewCreateInfo ivci;
    bs_mem_zero(NULL, &ivci, sizeof(ivci));
    ivci.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image                           = c->img;
    ivci.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format                          = VK_FORMAT_R8G8B8A8_UNORM;
    ivci.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.levelCount     = 1u;
    ivci.subresourceRange.layerCount     = 1u;
    if (vkCreateImageView(c->dev, &ivci, NULL, &c->iv) != VK_SUCCESS) return 0;

    VkAttachmentDescription att;
    bs_mem_zero(NULL, &att, sizeof(att));
    att.format         = VK_FORMAT_R8G8B8A8_UNORM;
    att.samples        = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout  = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout    = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkAttachmentReference ref = { 0u, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp;
    bs_mem_zero(NULL, &sp, sizeof(sp));
    sp.pipelineBindPoint    = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = 1u;
    sp.pColorAttachments    = &ref;

    VkRenderPassCreateInfo rpci;
    bs_mem_zero(NULL, &rpci, sizeof(rpci));
    rpci.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 1u;
    rpci.pAttachments    = &att;
    rpci.subpassCount    = 1u;
    rpci.pSubpasses      = &sp;
    if (vkCreateRenderPass(c->dev, &rpci, NULL, &c->rp) != VK_SUCCESS) return 0;

    VkFramebufferCreateInfo fbci;
    bs_mem_zero(NULL, &fbci, sizeof(fbci));
    fbci.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fbci.renderPass      = c->rp;
    fbci.attachmentCount = 1u;
    fbci.pAttachments    = &c->iv;
    fbci.width           = 16u;
    fbci.height          = 16u;
    fbci.layers          = 1u;
    return vkCreateFramebuffer(c->dev, &fbci, NULL, &c->fb) == VK_SUCCESS;
}

static int init_pstat_compute(pstat_ctx_t *c) {
    VkDescriptorSetLayoutBinding b[3];
    bs_mem_zero(NULL, b, sizeof(b));
    for (uint32_t i = 0u; i < 3u; i++) {
        b[i].binding         = i;
        b[i].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        b[i].descriptorCount = 1u;
        b[i].stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo dslci;
    bs_mem_zero(NULL, &dslci, sizeof(dslci));
    dslci.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = 3u;
    dslci.pBindings    = b;
    if (vkCreateDescriptorSetLayout(c->dev, &dslci, NULL, &c->comp_dsl) != VK_SUCCESS) return 0;

    VkPipelineLayoutCreateInfo plci;
    bs_mem_zero(NULL, &plci, sizeof(plci));
    plci.sType          = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 1u;
    plci.pSetLayouts    = &c->comp_dsl;
    if (vkCreatePipelineLayout(c->dev, &plci, NULL, &c->comp_pl) != VK_SUCCESS) return 0;

    VkShaderModule cs = create_spv_mod(c->dev, k_spv_add_comp, sizeof(k_spv_add_comp));
    if (!cs) return 0;
    VkComputePipelineCreateInfo cpci;
    bs_mem_zero(NULL, &cpci, sizeof(cpci));
    cpci.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpci.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = cs;
    cpci.stage.pName  = "main";
    cpci.layout       = c->comp_pl;
    VkResult r = vkCreateComputePipelines(c->dev, VK_NULL_HANDLE, 1u, &cpci, NULL, &c->comp_pipe);
    vkDestroyShaderModule(c->dev, cs, NULL);
    if (r != VK_SUCCESS) return 0;

    for (uint32_t i = 0u; i < 3u; i++) {
        if (!create_gpu_buf(c->dev, &c->mp, 1024u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &c->ssbo[i])) {
            return 0;
        }
    }
    uint32_t *a = (uint32_t *)c->ssbo[0].cpu;
    uint32_t *b0 = (uint32_t *)c->ssbo[1].cpu;
    for (uint32_t i = 0u; i < 192u; i++) {
        a[i]  = i + 1u;
        b0[i] = 100u;
    }

    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3u };
    VkDescriptorPoolCreateInfo dpci;
    bs_mem_zero(NULL, &dpci, sizeof(dpci));
    dpci.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets       = 1u;
    dpci.poolSizeCount = 1u;
    dpci.pPoolSizes    = &ps;
    if (vkCreateDescriptorPool(c->dev, &dpci, NULL, &c->dp) != VK_SUCCESS) return 0;

    VkDescriptorSetAllocateInfo dsai;
    bs_mem_zero(NULL, &dsai, sizeof(dsai));
    dsai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool     = c->dp;
    dsai.descriptorSetCount = 1u;
    dsai.pSetLayouts        = &c->comp_dsl;
    if (vkAllocateDescriptorSets(c->dev, &dsai, &c->ds) != VK_SUCCESS) return 0;

    VkDescriptorBufferInfo dbis[3];
    VkWriteDescriptorSet writes[3];
    bs_mem_zero(NULL, dbis, sizeof(dbis));
    bs_mem_zero(NULL, writes, sizeof(writes));
    for (uint32_t i = 0u; i < 3u; i++) {
        dbis[i].buffer          = c->ssbo[i].buf;
        dbis[i].offset          = 0u;
        dbis[i].range           = 1024u;
        writes[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet          = c->ds;
        writes[i].dstBinding      = i;
        writes[i].descriptorCount = 1u;
        writes[i].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[i].pBufferInfo     = &dbis[i];
    }
    vkUpdateDescriptorSets(c->dev, 3u, writes, 0u, NULL);
    return 1;
}

static int init_pstat_ctx(pstat_ctx_t *c, VkPhysicalDevice pd) {
    bs_mem_zero(NULL, c, sizeof(*c));
    vkGetPhysicalDeviceMemoryProperties(pd, &c->mp);

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci;
    bs_mem_zero(NULL, &qci, sizeof(qci));
    qci.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = 0u;
    qci.queueCount       = 1u;
    qci.pQueuePriorities = &prio;

    VkPhysicalDeviceFeatures en;
    bs_mem_zero(NULL, &en, sizeof(en));
    en.pipelineStatisticsQuery = VK_TRUE;

    VkDeviceCreateInfo dci;
    bs_mem_zero(NULL, &dci, sizeof(dci));
    dci.sType                = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1u;
    dci.pQueueCreateInfos    = &qci;
    dci.pEnabledFeatures     = &en;
    if (vkCreateDevice(pd, &dci, NULL, &c->dev) != VK_SUCCESS || !c->dev) return 0;
    vkGetDeviceQueue(c->dev, 0u, 0u, &c->q);

    VkCommandPoolCreateInfo cpci;
    bs_mem_zero(NULL, &cpci, sizeof(cpci));
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    if (vkCreateCommandPool(c->dev, &cpci, NULL, &c->pool) != VK_SUCCESS) return 0;

    VkCommandBufferAllocateInfo cbai;
    bs_mem_zero(NULL, &cbai, sizeof(cbai));
    cbai.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool        = c->pool;
    cbai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1u;
    if (vkAllocateCommandBuffers(c->dev, &cbai, &c->cmd) != VK_SUCCESS) return 0;

    VkFenceCreateInfo fci;
    bs_mem_zero(NULL, &fci, sizeof(fci));
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (vkCreateFence(c->dev, &fci, NULL, &c->fence) != VK_SUCCESS) return 0;

    if (!init_pstat_render_target(c)) return 0;

    VkPipelineLayoutCreateInfo plci;
    bs_mem_zero(NULL, &plci, sizeof(plci));
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    if (vkCreatePipelineLayout(c->dev, &plci, NULL, &c->gfx_pl) != VK_SUCCESS) return 0;

    VkShaderModule vs = create_spv_mod(c->dev, k_spv_tri_vert, sizeof(k_spv_tri_vert));
    VkShaderModule fs = create_spv_mod(c->dev, k_spv_tri_frag, sizeof(k_spv_tri_frag));
    if (!vs || !fs) {
        if (vs) vkDestroyShaderModule(c->dev, vs, NULL);
        if (fs) vkDestroyShaderModule(c->dev, fs, NULL);
        return 0;
    }
    c->gfx_pipe     = build_gfx_pipe(c->dev, c->rp, c->gfx_pl, vs, fs, 0);
    c->discard_pipe = build_gfx_pipe(c->dev, c->rp, c->gfx_pl, vs, fs, 1);
    vkDestroyShaderModule(c->dev, vs, NULL);
    vkDestroyShaderModule(c->dev, fs, NULL);
    if (!c->gfx_pipe || !c->discard_pipe) return 0;

    if (!init_pstat_compute(c)) return 0;
    if (!create_gpu_buf(c->dev, &c->mp, 4096u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &c->copy_buf)) return 0;

    VkQueryPoolCreateInfo qpci;
    bs_mem_zero(NULL, &qpci, sizeof(qpci));
    qpci.sType              = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    qpci.queryType          = VK_QUERY_TYPE_PIPELINE_STATISTICS;
    qpci.queryCount         = PSTAT_QUERY_COUNT;
    qpci.pipelineStatistics = kPstatMask;
    if (vkCreateQueryPool(c->dev, &qpci, NULL, &c->pstat_qp) != VK_SUCCESS) return 0;

    bs_mem_zero(NULL, &qpci, sizeof(qpci));
    qpci.sType      = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    qpci.queryType  = VK_QUERY_TYPE_OCCLUSION;
    qpci.queryCount = 1u;
    return vkCreateQueryPool(c->dev, &qpci, NULL, &c->occ_qp) == VK_SUCCESS;
}

static void destroy_pstat_ctx(pstat_ctx_t *c) {
    if (!c || !c->dev) return;
    vkDeviceWaitIdle(c->dev);
    if (c->occ_qp)       vkDestroyQueryPool(c->dev, c->occ_qp, NULL);
    if (c->pstat_qp)     vkDestroyQueryPool(c->dev, c->pstat_qp, NULL);
    destroy_gpu_buf(c->dev, &c->copy_buf);
    for (uint32_t i = 0u; i < 3u; i++) destroy_gpu_buf(c->dev, &c->ssbo[i]);
    if (c->dp)           vkDestroyDescriptorPool(c->dev, c->dp, NULL);
    if (c->comp_pipe)    vkDestroyPipeline(c->dev, c->comp_pipe, NULL);
    if (c->comp_pl)      vkDestroyPipelineLayout(c->dev, c->comp_pl, NULL);
    if (c->comp_dsl)     vkDestroyDescriptorSetLayout(c->dev, c->comp_dsl, NULL);
    if (c->discard_pipe) vkDestroyPipeline(c->dev, c->discard_pipe, NULL);
    if (c->gfx_pipe)     vkDestroyPipeline(c->dev, c->gfx_pipe, NULL);
    if (c->gfx_pl)       vkDestroyPipelineLayout(c->dev, c->gfx_pl, NULL);
    if (c->fb)           vkDestroyFramebuffer(c->dev, c->fb, NULL);
    if (c->rp)           vkDestroyRenderPass(c->dev, c->rp, NULL);
    if (c->iv)           vkDestroyImageView(c->dev, c->iv, NULL);
    if (c->img)          vkDestroyImage(c->dev, c->img, NULL);
    if (c->imem)         vkFreeMemory(c->dev, c->imem, NULL);
    if (c->fence)        vkDestroyFence(c->dev, c->fence, NULL);
    if (c->pool)         vkDestroyCommandPool(c->dev, c->pool, NULL);
    vkDestroyDevice(c->dev, NULL);
    bs_mem_zero(NULL, c, sizeof(*c));
}

static int record_and_submit_pstat(pstat_ctx_t *c) {
    VkCommandBufferBeginInfo bi;
    bs_mem_zero(NULL, &bi, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    if (vkBeginCommandBuffer(c->cmd, &bi) != VK_SUCCESS) return 0;

    vkCmdResetQueryPool(c->cmd, c->pstat_qp, 0u, PSTAT_QUERY_COUNT);
    vkCmdResetQueryPool(c->cmd, c->occ_qp, 0u, 1u);

    VkClearValue clr;
    bs_mem_zero(NULL, &clr, sizeof(clr));
    VkRenderPassBeginInfo rpbi;
    bs_mem_zero(NULL, &rpbi, sizeof(rpbi));
    rpbi.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rpbi.renderPass      = c->rp;
    rpbi.framebuffer     = c->fb;
    rpbi.renderArea      = (VkRect2D){ { 0, 0 }, { 16u, 16u } };
    rpbi.clearValueCount = 1u;
    rpbi.pClearValues    = &clr;

    /* Query 0: fullscreen triangle inside render pass (3 verts, 1 prim, >=256 FS invs) */
    vkCmdBeginRenderPass(c->cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBeginQuery(c->cmd, c->pstat_qp, 0u, 0u);
    vkCmdBindPipeline(c->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, c->gfx_pipe);
    vkCmdDraw(c->cmd, 3u, 1u, 0u, 0u);
    vkCmdEndQuery(c->cmd, c->pstat_qp, 0u);

    /* Query 1: rasterizerDiscardEnable == VK_TRUE (6 verts, 2 prims, 0 clip/FS) */
    vkCmdBeginQuery(c->cmd, c->pstat_qp, 1u, 0u);
    vkCmdBindPipeline(c->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, c->discard_pipe);
    vkCmdDraw(c->cmd, 6u, 1u, 0u, 0u);
    vkCmdEndQuery(c->cmd, c->pstat_qp, 1u);
    vkCmdEndRenderPass(c->cmd);

    /* Query 2: compute dispatch outside render pass (3 * 64 = 192 CS invs) */
    vkCmdBeginQuery(c->cmd, c->pstat_qp, 2u, 0u);
    vkCmdBindPipeline(c->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c->comp_pipe);
    vkCmdBindDescriptorSets(c->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c->comp_pl, 0u, 1u, &c->ds, 0u, NULL);
    vkCmdDispatch(c->cmd, 3u, 1u, 1u);
    vkCmdEndQuery(c->cmd, c->pstat_qp, 2u);

    /* Query 3: pipeline statistics spanning an entire render pass (begin/end outside RP) */
    vkCmdBeginQuery(c->cmd, c->pstat_qp, 3u, 0u);
    vkCmdBeginRenderPass(c->cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(c->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, c->gfx_pipe);
    vkCmdDraw(c->cmd, 3u, 1u, 0u, 0u);
    vkCmdEndRenderPass(c->cmd);
    vkCmdEndQuery(c->cmd, c->pstat_qp, 3u);

    /* Query 4 + Occlusion 0: simultaneous occlusion + pipeline statistics inside render pass,
     * followed by a post-occlusion draw proving clean Metal 4 visibility-offset split/resume. */
    vkCmdBeginRenderPass(c->cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBeginQuery(c->cmd, c->pstat_qp, 4u, 0u);
    vkCmdBeginQuery(c->cmd, c->occ_qp, 0u, 0u);
    vkCmdBindPipeline(c->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, c->gfx_pipe);
    vkCmdDraw(c->cmd, 3u, 1u, 0u, 0u);
    vkCmdEndQuery(c->cmd, c->occ_qp, 0u);
    vkCmdDraw(c->cmd, 3u, 1u, 0u, 0u);
    vkCmdEndQuery(c->cmd, c->pstat_qp, 4u);
    vkCmdEndRenderPass(c->cmd);

    /* Copy queries 0..3 as 64-bit + availability at offset 0, and 32-bit + availability at offset 1024 */
    vkCmdCopyQueryPoolResults(c->cmd, c->pstat_qp, 0u, 4u, c->copy_buf.buf, 0u,
                              PSTAT_STRIDE_ELEMS * sizeof(uint64_t),
                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT |
                              VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    vkCmdCopyQueryPoolResults(c->cmd, c->pstat_qp, 0u, 4u, c->copy_buf.buf, 1024u,
                              PSTAT_STRIDE_ELEMS * sizeof(uint32_t),
                              VK_QUERY_RESULT_WAIT_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);

    if (vkEndCommandBuffer(c->cmd) != VK_SUCCESS) return 0;

    VkSubmitInfo si;
    bs_mem_zero(NULL, &si, sizeof(si));
    si.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1u;
    si.pCommandBuffers    = &c->cmd;
    if (vkQueueSubmit(c->q, 1u, &si, c->fence) != VK_SUCCESS) return 0;
    return vkWaitForFences(c->dev, 1u, &c->fence, VK_TRUE, 5000000000ull) == VK_SUCCESS;
}

static void verify_pstat_results(val_state_t *st, pstat_ctx_t *c) {
    uint64_t q64[PSTAT_QUERY_COUNT][PSTAT_STRIDE_ELEMS];
    uint32_t q32[PSTAT_QUERY_COUNT][PSTAT_STRIDE_ELEMS];
    bs_mem_zero(NULL, q64, sizeof(q64));
    bs_mem_zero(NULL, q32, sizeof(q32));

    VkResult r64 = vkGetQueryPoolResults(c->dev, c->pstat_qp, 0u, PSTAT_QUERY_COUNT,
                                         sizeof(q64), q64, sizeof(q64[0]),
                                         VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT |
                                         VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    VkResult r32 = vkGetQueryPoolResults(c->dev, c->pstat_qp, 0u, PSTAT_QUERY_COUNT,
                                         sizeof(q32), q32, sizeof(q32[0]),
                                         VK_QUERY_RESULT_WAIT_BIT |
                                         VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    CHECK(st, r64 == VK_SUCCESS && r32 == VK_SUCCESS,
          "P2a vkGetQueryPoolResults 64-bit (%d) & 32-bit (%d)", (int)r64, (int)r32);

    /* Q0: inside-RP fullscreen triangle */
    CHECK(st,
          q64[0][PSTAT_IDX_IA_VERTS] == 3ull && q64[0][PSTAT_IDX_IA_PRIMS] == 1ull &&
          q64[0][PSTAT_IDX_VS_INV] == 3ull && q64[0][PSTAT_IDX_CLIP_INV] >= 1ull &&
          q64[0][PSTAT_IDX_CLIP_PRM] >= 1ull && q64[0][PSTAT_IDX_FS_INV] >= 256ull &&
          q64[0][PSTAT_IDX_CS_INV] == 0ull && q64[0][PSTAT_AVAIL_IDX] == 1ull,
          "P2b Q0 draw stats: ia=(%llu,%llu) vs=%llu clip=(%llu,%llu) fs=%llu cs=%llu avail=%llu",
          (unsigned long long)q64[0][0], (unsigned long long)q64[0][1],
          (unsigned long long)q64[0][2], (unsigned long long)q64[0][3],
          (unsigned long long)q64[0][4], (unsigned long long)q64[0][5],
          (unsigned long long)q64[0][6], (unsigned long long)q64[0][7]);

    /* Q1: rasterizerDiscardEnable == VK_TRUE */
    CHECK(st,
          q64[1][PSTAT_IDX_IA_VERTS] == 6ull && q64[1][PSTAT_IDX_IA_PRIMS] == 2ull &&
          q64[1][PSTAT_IDX_VS_INV] == 6ull && q64[1][PSTAT_IDX_CLIP_INV] == 0ull &&
          q64[1][PSTAT_IDX_CLIP_PRM] == 0ull && q64[1][PSTAT_IDX_FS_INV] == 0ull &&
          q64[1][PSTAT_IDX_CS_INV] == 0ull && q64[1][PSTAT_AVAIL_IDX] == 1ull,
          "P3 Q1 rasterizerDiscard stats: ia=(%llu,%llu) vs=%llu clip=(%llu,%llu) fs=%llu avail=%llu",
          (unsigned long long)q64[1][0], (unsigned long long)q64[1][1],
          (unsigned long long)q64[1][2], (unsigned long long)q64[1][3],
          (unsigned long long)q64[1][4], (unsigned long long)q64[1][5],
          (unsigned long long)q64[1][7]);

    /* Q2: compute dispatch (3 * 64 = 192) */
    const uint32_t *out_ssbo = (const uint32_t *)c->ssbo[2].cpu;
    CHECK(st,
          q64[2][PSTAT_IDX_IA_VERTS] == 0ull && q64[2][PSTAT_IDX_FS_INV] == 0ull &&
          q64[2][PSTAT_IDX_CS_INV] == 192ull && q64[2][PSTAT_AVAIL_IDX] == 1ull &&
          out_ssbo[0] == 101u && out_ssbo[191] == 292u,
          "P4a Q2 compute stats: cs=%llu avail=%llu ssbo=(%u,%u)",
          (unsigned long long)q64[2][PSTAT_IDX_CS_INV],
          (unsigned long long)q64[2][PSTAT_AVAIL_IDX], out_ssbo[0], out_ssbo[191]);

    /* Q3: spanning render pass (begin/end outside RP) */
    CHECK(st,
          q64[3][PSTAT_IDX_IA_VERTS] == 3ull && q64[3][PSTAT_IDX_IA_PRIMS] == 1ull &&
          q64[3][PSTAT_IDX_VS_INV] == 3ull && q64[3][PSTAT_IDX_FS_INV] >= 256ull &&
          q64[3][PSTAT_AVAIL_IDX] == 1ull,
          "P4b Q3 spanning-RP stats: ia=(%llu,%llu) vs=%llu fs=%llu avail=%llu",
          (unsigned long long)q64[3][0], (unsigned long long)q64[3][1],
          (unsigned long long)q64[3][2], (unsigned long long)q64[3][5],
          (unsigned long long)q64[3][7]);

    /* Verify 32-bit host results match 64-bit host results */
    int match_32 = 1;
    for (uint32_t q = 0u; q < PSTAT_QUERY_COUNT; q++) {
        for (uint32_t k = 0u; k < PSTAT_STRIDE_ELEMS; k++) {
            if ((uint64_t)q32[q][k] != q64[q][k]) match_32 = 0;
        }
    }
    CHECK(st, match_32, "P4c 32-bit vkGetQueryPoolResults matches 64-bit across all 5 queries");

    /* Verify vkCmdCopyQueryPoolResults (64-bit at 0 and 32-bit at 1024) matches host results for Q0..Q3 */
    const uint64_t *c64 = (const uint64_t *)c->copy_buf.cpu;
    const uint32_t *c32 = (const uint32_t *)((const uint8_t *)c->copy_buf.cpu + 1024u);
    int copy_ok = 1;
    for (uint32_t q = 0u; q < 4u; q++) {
        for (uint32_t k = 0u; k < PSTAT_STRIDE_ELEMS; k++) {
            uint64_t got64 = c64[q * PSTAT_STRIDE_ELEMS + k];
            uint32_t got32 = c32[q * PSTAT_STRIDE_ELEMS + k];
            if (got64 != q64[q][k] || (uint64_t)got32 != q64[q][k]) copy_ok = 0;
        }
    }
    CHECK(st, copy_ok, "P4d vkCmdCopyQueryPoolResults 64-bit & 32-bit match host results (Q0..Q3)");

    /* Q4 + Occlusion 0: simultaneous occlusion priority + pipeline stats */
    uint64_t occ_res[2] = { 0ull, 0ull };
    VkResult rocc = vkGetQueryPoolResults(c->dev, c->occ_qp, 0u, 1u,
                                          sizeof(occ_res), occ_res, sizeof(occ_res),
                                          VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT |
                                          VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    CHECK(st,
          rocc == VK_SUCCESS && occ_res[0] >= 256ull && occ_res[1] == 1ull &&
          q64[4][PSTAT_IDX_IA_VERTS] == 6ull && q64[4][PSTAT_IDX_IA_PRIMS] == 2ull &&
          q64[4][PSTAT_IDX_VS_INV] == 6ull && q64[4][PSTAT_IDX_FS_INV] >= 256ull &&
          q64[4][PSTAT_AVAIL_IDX] == 1ull,
          "P5 simultaneous occ=(%llu,avail=%llu) + resumed pstat Q4 ia=(%llu,%llu) vs=%llu fs=%llu avail=%llu",
          (unsigned long long)occ_res[0], (unsigned long long)occ_res[1],
          (unsigned long long)q64[4][0], (unsigned long long)q64[4][1],
          (unsigned long long)q64[4][2], (unsigned long long)q64[4][5],
          (unsigned long long)q64[4][7]);
}

static void run_pipeline_statistics_tests(val_state_t *st, VkPhysicalDevice pd) {
    VkPhysicalDeviceFeatures f1;
    bs_mem_zero(NULL, &f1, sizeof(f1));
    vkGetPhysicalDeviceFeatures(pd, &f1);

    VkPhysicalDeviceFeatures2 f2;
    bs_mem_zero(NULL, &f2, sizeof(f2));
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    vkGetPhysicalDeviceFeatures2(pd, &f2);

    CHECK(st, f1.pipelineStatisticsQuery == VK_TRUE && f2.features.pipelineStatisticsQuery == VK_TRUE,
          "P1a VkPhysicalDeviceFeatures.pipelineStatisticsQuery advertised (f1=%u, f2=%u)",
          (unsigned)f1.pipelineStatisticsQuery, (unsigned)f2.features.pipelineStatisticsQuery);

    pstat_ctx_t ctx;
    int ok = init_pstat_ctx(&ctx, pd);
    CHECK(st, ok, "P1b vkCreateDevice(pipelineStatisticsQuery=TRUE) + resources + query pools");
    if (ok) {
        int ran = record_and_submit_pstat(&ctx);
        CHECK(st, ran, "P1c record & submit pipeline statistics command buffer");
        if (ran) verify_pstat_results(st, &ctx);
    }
    destroy_pstat_ctx(&ctx);
}

static void run_multi_device_isolation_tests(val_state_t *st, VkPhysicalDevice pd) {
    pstat_ctx_t d1, d2;
    bs_mem_zero(NULL, &d1, sizeof(d1));
    bs_mem_zero(NULL, &d2, sizeof(d2));
    int ok1 = init_pstat_ctx(&d1, pd);
    CHECK(st, ok1, "M1a create primary VkDevice + resources/pipelines/query pools");
    VkEvent ev1 = VK_NULL_HANDLE, ev2 = VK_NULL_HANDLE;
    VkEventCreateInfo eci;
    bs_mem_zero(NULL, &eci, sizeof(eci));
    eci.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO;
    if (ok1) {
        CHECK(st, vkCreateEvent(d1.dev, &eci, NULL, &ev1) == VK_SUCCESS && ev1 != VK_NULL_HANDLE &&
                  vkSetEvent(d1.dev, ev1) == VK_SUCCESS &&
                  vkGetEventStatus(d1.dev, ev1) == VK_EVENT_SET,
              "M1b dev1 event created and signaled");
    }

    int ok2 = ok1 ? init_pstat_ctx(&d2, pd) : 0;
    CHECK(st, ok2, "M2a create concurrent secondary VkDevice on same VkInstance");
    if (ok2) {
        uint32_t *b2 = (uint32_t *)d2.ssbo[1].cpu;
        for (uint32_t i = 0u; i < 192u; i++) b2[i] = 1000u;
        CHECK(st, vkCreateEvent(d2.dev, &eci, NULL, &ev2) == VK_SUCCESS && ev2 != VK_NULL_HANDLE &&
                  vkGetEventStatus(d2.dev, ev2) == VK_EVENT_RESET,
              "M2b dev2 event created in reset state");
        CHECK(st, vkGetEventStatus(d1.dev, ev1) == VK_EVENT_SET,
              "M2c dev1 event stayed SET after dev2 created colliding event");

        /* Run both devices interleaved while both are live */
        int r1 = record_and_submit_pstat(&d1);
        int r2 = record_and_submit_pstat(&d2);
        const uint32_t *o1 = (const uint32_t *)d1.ssbo[2].cpu;
        const uint32_t *o2 = (const uint32_t *)d2.ssbo[2].cpu;
        CHECK(st, r1 && r2 && o1[0] == 101u && o1[191] == 292u && o2[0] == 1001u && o2[191] == 1192u,
              "M3 interleaved dual-device compute/gfx outputs isolated: d1=(%u,%u) d2=(%u,%u)",
              o1[0], o1[191], o2[0], o2[191]);
        if (r1) verify_pstat_results(st, &d1);

        /* Destroy dev2 completely, then verify dev1 still executes cleanly */
        if (ev2) { vkDestroyEvent(d2.dev, ev2, NULL); ev2 = VK_NULL_HANDLE; }
        destroy_pstat_ctx(&d2);

        bs_mem_zero(NULL, d1.ssbo[2].cpu, 1024u);
        CHECK(st, vkGetEventStatus(d1.dev, ev1) == VK_EVENT_SET,
              "M4a dev1 event remained SET after dev2 teardown");
        int r1_after = vkResetFences(d1.dev, 1u, &d1.fence) == VK_SUCCESS && record_and_submit_pstat(&d1);
        CHECK(st, r1_after, "M4b dev1 re-submitted cleanly after dev2 teardown");
        if (r1_after) verify_pstat_results(st, &d1);
    }
    if (ev2 && d2.dev) vkDestroyEvent(d2.dev, ev2, NULL);
    destroy_pstat_ctx(&d2);
    if (ev1 && d1.dev) vkDestroyEvent(d1.dev, ev1, NULL);
    destroy_pstat_ctx(&d1);
}

typedef struct wl_vtx {
    float pos[4];
    float col[4];
} wl_vtx_t;

typedef struct wl_ctx {
    VkDevice                         dev;
    VkQueue                          q;
    VkPhysicalDeviceMemoryProperties mp;
    VkCommandPool                    pool;
    VkCommandBuffer                  cmd;
    VkFence                          fence;
    VkImage                          img;
    VkDeviceMemory                   imem;
    VkImageView                      iv;
    VkRenderPass                     rp;
    VkFramebuffer                    fb;
    VkPipelineLayout                 pl;
    VkShaderModule                   vs;
    VkShaderModule                   fs;
    gpu_buf_t                        vb;
    gpu_buf_t                        rb;
} wl_ctx_t;

static int init_wl_ctx(wl_ctx_t *c, VkPhysicalDevice pd) {
    bs_mem_zero(NULL, c, sizeof(*c));
    vkGetPhysicalDeviceMemoryProperties(pd, &c->mp);
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci;
    bs_mem_zero(NULL, &qci, sizeof(qci));
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueCount = 1u;
    qci.pQueuePriorities = &prio;

    VkPhysicalDeviceFeatures en;
    bs_mem_zero(NULL, &en, sizeof(en));
    en.wideLines        = VK_TRUE;
    en.fillModeNonSolid = VK_TRUE;

    VkDeviceCreateInfo dci;
    bs_mem_zero(NULL, &dci, sizeof(dci));
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1u;
    dci.pQueueCreateInfos    = &qci;
    dci.pEnabledFeatures     = &en;
    if (vkCreateDevice(pd, &dci, NULL, &c->dev) != VK_SUCCESS || !c->dev) return 0;
    vkGetDeviceQueue(c->dev, 0u, 0u, &c->q);

    VkCommandPoolCreateInfo cpci;
    bs_mem_zero(NULL, &cpci, sizeof(cpci));
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    if (vkCreateCommandPool(c->dev, &cpci, NULL, &c->pool) != VK_SUCCESS) return 0;

    VkCommandBufferAllocateInfo cbai;
    bs_mem_zero(NULL, &cbai, sizeof(cbai));
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = c->pool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1u;
    if (vkAllocateCommandBuffers(c->dev, &cbai, &c->cmd) != VK_SUCCESS) return 0;

    VkFenceCreateInfo fci;
    bs_mem_zero(NULL, &fci, sizeof(fci));
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (vkCreateFence(c->dev, &fci, NULL, &c->fence) != VK_SUCCESS) return 0;

    VkImageCreateInfo ici;
    bs_mem_zero(NULL, &ici, sizeof(ici));
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent = (VkExtent3D){ 64u, 64u, 1u };
    ici.mipLevels = 1u;
    ici.arrayLayers = 1u;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(c->dev, &ici, NULL, &c->img) != VK_SUCCESS) return 0;

    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(c->dev, c->img, &mr);
    uint32_t mt = find_mem_type(&c->mp, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mt == UINT32_MAX) return 0;
    VkMemoryAllocateInfo mai;
    bs_mem_zero(NULL, &mai, sizeof(mai));
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = mt;
    if (vkAllocateMemory(c->dev, &mai, NULL, &c->imem) != VK_SUCCESS) return 0;
    if (vkBindImageMemory(c->dev, c->img, c->imem, 0u) != VK_SUCCESS) return 0;

    VkImageViewCreateInfo ivci;
    bs_mem_zero(NULL, &ivci, sizeof(ivci));
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = c->img;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = VK_FORMAT_R8G8B8A8_UNORM;
    ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.levelCount = 1u;
    ivci.subresourceRange.layerCount = 1u;
    if (vkCreateImageView(c->dev, &ivci, NULL, &c->iv) != VK_SUCCESS) return 0;

    VkAttachmentDescription att;
    bs_mem_zero(NULL, &att, sizeof(att));
    att.format = VK_FORMAT_R8G8B8A8_UNORM;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

    VkAttachmentReference ref = { 0u, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp;
    bs_mem_zero(NULL, &sp, sizeof(sp));
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = 1u;
    sp.pColorAttachments = &ref;

    VkRenderPassCreateInfo rpci;
    bs_mem_zero(NULL, &rpci, sizeof(rpci));
    rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 1u;
    rpci.pAttachments = &att;
    rpci.subpassCount = 1u;
    rpci.pSubpasses = &sp;
    if (vkCreateRenderPass(c->dev, &rpci, NULL, &c->rp) != VK_SUCCESS) return 0;

    VkFramebufferCreateInfo fbci;
    bs_mem_zero(NULL, &fbci, sizeof(fbci));
    fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fbci.renderPass = c->rp;
    fbci.attachmentCount = 1u;
    fbci.pAttachments = &c->iv;
    fbci.width = 64u;
    fbci.height = 64u;
    fbci.layers = 1u;
    if (vkCreateFramebuffer(c->dev, &fbci, NULL, &c->fb) != VK_SUCCESS) return 0;

    VkPipelineLayoutCreateInfo plci;
    bs_mem_zero(NULL, &plci, sizeof(plci));
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    if (vkCreatePipelineLayout(c->dev, &plci, NULL, &c->pl) != VK_SUCCESS) return 0;

    c->vs = create_spv_mod(c->dev, k_spv_xfb_draw_replay_vert, sizeof(k_spv_xfb_draw_replay_vert));
    c->fs = create_spv_mod(c->dev, k_spv_rob2_vtx_pull_frag, sizeof(k_spv_rob2_vtx_pull_frag));
    if (!c->vs || !c->fs) return 0;
    if (!create_gpu_buf(c->dev, &c->mp, 4096u, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &c->vb)) return 0;
    return create_gpu_buf(c->dev, &c->mp, 64u * 64u * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &c->rb);
}

static void destroy_wl_ctx(wl_ctx_t *c) {
    if (!c || !c->dev) return;
    vkDeviceWaitIdle(c->dev);
    destroy_gpu_buf(c->dev, &c->rb);
    destroy_gpu_buf(c->dev, &c->vb);
    if (c->fs)    vkDestroyShaderModule(c->dev, c->fs, NULL);
    if (c->vs)    vkDestroyShaderModule(c->dev, c->vs, NULL);
    if (c->pl)    vkDestroyPipelineLayout(c->dev, c->pl, NULL);
    if (c->fb)    vkDestroyFramebuffer(c->dev, c->fb, NULL);
    if (c->rp)    vkDestroyRenderPass(c->dev, c->rp, NULL);
    if (c->iv)    vkDestroyImageView(c->dev, c->iv, NULL);
    if (c->img)   vkDestroyImage(c->dev, c->img, NULL);
    if (c->imem)  vkFreeMemory(c->dev, c->imem, NULL);
    if (c->fence) vkDestroyFence(c->dev, c->fence, NULL);
    if (c->pool)  vkDestroyCommandPool(c->dev, c->pool, NULL);
    vkDestroyDevice(c->dev, NULL);
    bs_mem_zero(NULL, c, sizeof(*c));
}

static VkPipeline build_wl_pipe(const wl_ctx_t *c, VkPrimitiveTopology topo, VkPolygonMode pmode,
                                VkCullModeFlags cull, float line_width, int dyn_lw) {
    VkPipelineShaderStageCreateInfo stg[2];
    bs_mem_zero(NULL, stg, sizeof(stg));
    stg[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stg[0].stage = VK_SHADER_STAGE_VERTEX_BIT; stg[0].module = c->vs; stg[0].pName = "main";
    stg[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stg[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; stg[1].module = c->fs; stg[1].pName = "main";

    VkVertexInputBindingDescription vbd = { 0u, (uint32_t)sizeof(wl_vtx_t), VK_VERTEX_INPUT_RATE_VERTEX };
    VkVertexInputAttributeDescription vad[2] = {
        { 0u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, 0u },
        { 1u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, 16u },
    };
    VkPipelineVertexInputStateCreateInfo vi;
    bs_mem_zero(NULL, &vi, sizeof(vi));
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vi.vertexBindingDescriptionCount = 1u; vi.pVertexBindingDescriptions = &vbd;
    vi.vertexAttributeDescriptionCount = 2u; vi.pVertexAttributeDescriptions = vad;

    VkPipelineInputAssemblyStateCreateInfo ia;
    bs_mem_zero(NULL, &ia, sizeof(ia));
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = topo;

    VkViewport vp = { 0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f };
    VkRect2D sc = { { 0, 0 }, { 64u, 64u } };
    VkPipelineViewportStateCreateInfo vps;
    bs_mem_zero(NULL, &vps, sizeof(vps));
    vps.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vps.viewportCount = 1u; vps.pViewports = &vp;
    vps.scissorCount = 1u; vps.pScissors = &sc;

    VkPipelineRasterizationStateCreateInfo rs;
    bs_mem_zero(NULL, &rs, sizeof(rs));
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = pmode;
    rs.cullMode = cull;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = line_width;

    VkPipelineMultisampleStateCreateInfo ms;
    bs_mem_zero(NULL, &ms, sizeof(ms));
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState ba;
    bs_mem_zero(NULL, &ba, sizeof(ba));
    ba.colorWriteMask = 0xFu;
    VkPipelineColorBlendStateCreateInfo cb;
    bs_mem_zero(NULL, &cb, sizeof(cb));
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1u; cb.pAttachments = &ba;

    VkDynamicState ds_lw = VK_DYNAMIC_STATE_LINE_WIDTH;
    VkPipelineDynamicStateCreateInfo dsi;
    bs_mem_zero(NULL, &dsi, sizeof(dsi));
    dsi.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dsi.dynamicStateCount = dyn_lw ? 1u : 0u;
    dsi.pDynamicStates = dyn_lw ? &ds_lw : NULL;

    VkGraphicsPipelineCreateInfo gpci;
    bs_mem_zero(NULL, &gpci, sizeof(gpci));
    gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gpci.stageCount = 2u; gpci.pStages = stg;
    gpci.pVertexInputState = &vi; gpci.pInputAssemblyState = &ia;
    gpci.pViewportState = &vps; gpci.pRasterizationState = &rs;
    gpci.pMultisampleState = &ms; gpci.pColorBlendState = &cb;
    gpci.pDynamicState = dyn_lw ? &dsi : NULL;
    gpci.layout = c->pl; gpci.renderPass = c->rp;

    VkPipeline p = VK_NULL_HANDLE;
    return (vkCreateGraphicsPipelines(c->dev, VK_NULL_HANDLE, 1u, &gpci, NULL, &p) == VK_SUCCESS) ? p : VK_NULL_HANDLE;
}

static int run_wl_pass(wl_ctx_t *c, VkPipeline pipe, const wl_vtx_t *verts, uint32_t vcnt,
                       int use_dyn, float lw0, uint32_t draw0_cnt, float lw1, uint32_t draw1_off, uint32_t draw1_cnt) {
    bs_mem_copy(NULL, c->vb.cpu, c->vb.size, verts, (size_t)vcnt * sizeof(wl_vtx_t));
    bs_mem_zero(NULL, c->rb.cpu, c->rb.size);
    vkResetFences(c->dev, 1u, &c->fence);
    vkResetCommandBuffer(c->cmd, 0u);

    VkCommandBufferBeginInfo bi;
    bs_mem_zero(NULL, &bi, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    if (vkBeginCommandBuffer(c->cmd, &bi) != VK_SUCCESS) return 0;

    VkClearValue clr;
    bs_mem_zero(NULL, &clr, sizeof(clr));
    VkRenderPassBeginInfo rpbi;
    bs_mem_zero(NULL, &rpbi, sizeof(rpbi));
    rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rpbi.renderPass = c->rp; rpbi.framebuffer = c->fb;
    rpbi.renderArea = (VkRect2D){ { 0, 0 }, { 64u, 64u } };
    rpbi.clearValueCount = 1u; rpbi.pClearValues = &clr;

    VkDeviceSize voff = 0u;
    vkCmdBeginRenderPass(c->cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(c->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdBindVertexBuffers(c->cmd, 0u, 1u, &c->vb.buf, &voff);
    if (use_dyn) vkCmdSetLineWidth(c->cmd, lw0);
    vkCmdDraw(c->cmd, draw0_cnt, 1u, 0u, 0u);
    if (draw1_cnt > 0u) {
        if (use_dyn) vkCmdSetLineWidth(c->cmd, lw1);
        vkCmdDraw(c->cmd, draw1_cnt, 1u, draw1_off, 0u);
    }
    vkCmdEndRenderPass(c->cmd);

    VkBufferImageCopy bic;
    bs_mem_zero(NULL, &bic, sizeof(bic));
    bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    bic.imageSubresource.layerCount = 1u;
    bic.imageExtent = (VkExtent3D){ 64u, 64u, 1u };
    vkCmdCopyImageToBuffer(c->cmd, c->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, c->rb.buf, 1u, &bic);
    if (vkEndCommandBuffer(c->cmd) != VK_SUCCESS) return 0;

    VkSubmitInfo si;
    bs_mem_zero(NULL, &si, sizeof(si));
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1u; si.pCommandBuffers = &c->cmd;
    if (vkQueueSubmit(c->q, 1u, &si, c->fence) != VK_SUCCESS) return 0;
    return vkWaitForFences(c->dev, 1u, &c->fence, VK_TRUE, 5000000000ull) == VK_SUCCESS;
}

static uint32_t wl_count_col_lit(const uint8_t *rgba, uint32_t x, uint32_t y0, uint32_t y1) {
    uint32_t n = 0u;
    for (uint32_t y = y0; y < y1; y++) {
        const uint8_t *p = rgba + (y * 64u + x) * 4u;
        if (p[0] || p[1] || p[2] || p[3]) n++;
    }
    return n;
}

static uint32_t wl_count_row_lit(const uint8_t *rgba, uint32_t y, uint32_t x0, uint32_t x1) {
    uint32_t n = 0u;
    for (uint32_t x = x0; x < x1; x++) {
        const uint8_t *p = rgba + (y * 64u + x) * 4u;
        if (p[0] || p[1] || p[2] || p[3]) n++;
    }
    return n;
}

static void run_wide_lines_tests(val_state_t *st, VkPhysicalDevice pd) {
    VkPhysicalDeviceFeatures f1;
    VkPhysicalDeviceFeatures2 f2;
    VkPhysicalDeviceProperties props;
    bs_mem_zero(NULL, &f1, sizeof(f1));
    bs_mem_zero(NULL, &f2, sizeof(f2));
    bs_mem_zero(NULL, &props, sizeof(props));
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    vkGetPhysicalDeviceFeatures(pd, &f1);
    vkGetPhysicalDeviceFeatures2(pd, &f2);
    vkGetPhysicalDeviceProperties(pd, &props);

    CHECK(st,
          f1.wideLines == VK_TRUE && f2.features.wideLines == VK_TRUE &&
          props.limits.lineWidthRange[0] == 1.0f && props.limits.lineWidthRange[1] >= 8.0f &&
          props.limits.lineWidthGranularity > 0.0f,
          "W1a wideLines advertised (f1=%u,f2=%u) range=[%.1f,%.1f] gran=%.3f",
          (unsigned)f1.wideLines, (unsigned)f2.features.wideLines,
          props.limits.lineWidthRange[0], props.limits.lineWidthRange[1],
          props.limits.lineWidthGranularity);

    wl_ctx_t c;
    int ok = init_wl_ctx(&c, pd);
    CHECK(st, ok, "W1b vkCreateDevice(wideLines=TRUE, fillModeNonSolid=TRUE) + 64x64 RT");
    if (!ok) { destroy_wl_ctx(&c); return; }

    /* W2: Static X-major wide line (width=8.0, CULL_FRONT_AND_BACK must NOT cull lines) */
    VkPipeline p_static = build_wl_pipe(&c, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_POLYGON_MODE_FILL,
                                        VK_CULL_MODE_FRONT_AND_BACK, 8.0f, 0);
    const wl_vtx_t v_h[2] = {
        { { -0.5f, 0.0f, 0.5f, 1.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
        { {  0.5f, 0.0f, 0.5f, 1.0f }, { 0.0f, 1.0f, 0.0f, 1.0f } },
    };
    const uint8_t *px = (const uint8_t *)c.rb.cpu;
    int r2 = p_static && run_wl_pass(&c, p_static, v_h, 2u, 0, 8.0f, 2u, 0.0f, 0u, 0u);
    uint32_t h_rows = r2 ? wl_count_col_lit(px, 32u, 0u, 64u) : 0u;
    const uint8_t *mid = px + (32u * 64u + 32u) * 4u;
    CHECK(st, r2 && h_rows == 8u && mid[0] >= 115u && mid[0] <= 140u && mid[1] >= 115u && mid[1] <= 140u && mid[2] == 0u,
          "W2 static X-major wide line (w=8, CULL_BOTH): col32_rows=%u mid_rgba=(%u,%u,%u,%u)",
          h_rows, mid[0], mid[1], mid[2], mid[3]);
    if (p_static) vkDestroyPipeline(c.dev, p_static, NULL);

    /* W3: Dynamic vkCmdSetLineWidth Y-major vertical LINE_STRIP (w=6 left, w=1 right) */
    VkPipeline p_dyn = build_wl_pipe(&c, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP, VK_POLYGON_MODE_FILL,
                                     VK_CULL_MODE_NONE, 1.0f, 1);
    const wl_vtx_t v_v[4] = {
        { { -0.5f,     -0.5f, 0.5f, 1.0f }, { 0.0f, 0.0f, 1.0f, 1.0f } },
        { { -0.5f,      0.5f, 0.5f, 1.0f }, { 0.0f, 0.0f, 1.0f, 1.0f } },
        { {  0.515625f,-0.5f, 0.5f, 1.0f }, { 1.0f, 1.0f, 0.0f, 1.0f } },
        { {  0.515625f, 0.5f, 0.5f, 1.0f }, { 1.0f, 1.0f, 0.0f, 1.0f } },
    };
    int r3 = p_dyn && run_wl_pass(&c, p_dyn, v_v, 4u, 1, 6.0f, 2u, 1.0f, 2u, 2u);
    uint32_t w6_cols = r3 ? wl_count_row_lit(px, 32u, 0u, 32u) : 0u;
    uint32_t w1_cols = r3 ? wl_count_row_lit(px, 32u, 32u, 64u) : 0u;
    CHECK(st, r3 && w6_cols == 6u && w1_cols == 1u,
          "W3 dynamic vkCmdSetLineWidth Y-major: w=6 -> %u cols, w=1 -> %u cols", w6_cols, w1_cols);
    if (p_dyn) vkDestroyPipeline(c.dev, p_dyn, NULL);

    /* W4: VK_POLYGON_MODE_LINE wide triangle (w=4) + BACK face culling */
    VkPipeline p_poly = build_wl_pipe(&c, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_POLYGON_MODE_LINE,
                                      VK_CULL_MODE_BACK_BIT, 4.0f, 0);
    const wl_vtx_t v_ccw[3] = {
        { { -0.6f,  0.6f, 0.5f, 1.0f }, { 1.0f, 0.0f, 1.0f, 1.0f } },
        { {  0.6f,  0.6f, 0.5f, 1.0f }, { 1.0f, 0.0f, 1.0f, 1.0f } },
        { {  0.0f, -0.6f, 0.5f, 1.0f }, { 1.0f, 0.0f, 1.0f, 1.0f } },
    };
    const wl_vtx_t v_cw[3] = { v_ccw[0], v_ccw[2], v_ccw[1] };
    int r4a = p_poly && run_wl_pass(&c, p_poly, v_ccw, 3u, 0, 4.0f, 3u, 0.0f, 0u, 0u);
    uint32_t edge_rows = r4a ? wl_count_col_lit(px, 32u, 44u, 60u) : 0u;
    const uint8_t *ctr = px + (32u * 64u + 32u) * 4u;
    int ctr_black = (ctr[0] == 0u && ctr[1] == 0u && ctr[2] == 0u && ctr[3] == 0u);
    CHECK(st, r4a && edge_rows >= 4u && ctr_black,
          "W4a POLYGON_MODE_LINE front CCW (w=4): bottom_edge_rows=%u center_black=%d",
          edge_rows, ctr_black);

    int r4b = p_poly && run_wl_pass(&c, p_poly, v_cw, 3u, 0, 4.0f, 3u, 0.0f, 0u, 0u);
    uint32_t cw_lit = 0u;
    if (r4b) {
        for (uint32_t y = 0u; y < 64u; y++) cw_lit += wl_count_row_lit(px, y, 0u, 64u);
    }
    CHECK(st, r4b && cw_lit == 0u,
          "W4b POLYGON_MODE_LINE back CW culled (CULL_BACK): lit_pixels=%u", cw_lit);
    if (p_poly) vkDestroyPipeline(c.dev, p_poly, NULL);

    /* W5: Near-plane (w <= 0) clipped wide line (w=6) extends only toward left edge */
    VkPipeline p_clip = build_wl_pipe(&c, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_POLYGON_MODE_FILL,
                                      VK_CULL_MODE_NONE, 6.0f, 0);
    const wl_vtx_t v_clip[2] = {
        { { -0.25f, 0.0f, 0.5f,  1.0f }, { 0.0f, 1.0f, 1.0f, 1.0f } },
        { { -1.75f, 0.0f, 0.0f, -1.0f }, { 0.0f, 1.0f, 1.0f, 1.0f } },
    };
    int r5 = p_clip && run_wl_pass(&c, p_clip, v_clip, 2u, 0, 6.0f, 2u, 0.0f, 0u, 0u);
    uint32_t left_rows  = r5 ? wl_count_col_lit(px, 12u, 0u, 64u) : 0u;
    uint32_t right_rows = r5 ? wl_count_col_lit(px, 48u, 0u, 64u) : 0u;
    CHECK(st, r5 && left_rows == 6u && right_rows == 0u,
          "W5 w<=0 clipped wide line (w=6): left_col12=%u rows, right_col48=%u rows",
          left_rows, right_rows);
    if (p_clip) vkDestroyPipeline(c.dev, p_clip, NULL);

    destroy_wl_ctx(&c);
}

static int alias_copy_img_to_buf(VkDevice dev, VkQueue q, VkCommandBuffer cmd, VkFence fence,
                                 VkImage img, VkBuffer dst, uint32_t dim) {
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                    VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    if (vkResetCommandBuffer(cmd, 0u) != VK_SUCCESS || vkBeginCommandBuffer(cmd, &bi) != VK_SUCCESS) return 0;
    VkImageMemoryBarrier b = {
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0u, VK_ACCESS_TRANSFER_READ_BIT,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img,
        { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u }
    };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0u, 0u, NULL, 0u, NULL, 1u, &b);
    VkBufferImageCopy r = { 0u, 0u, 0u, { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { 0, 0, 0 }, { dim, dim, 1u } };
    vkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, 1u, &r);
    if (vkEndCommandBuffer(cmd) != VK_SUCCESS) return 0;
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0u, NULL, NULL, 1u, &cmd, 0u, NULL };
    if (vkResetFences(dev, 1u, &fence) != VK_SUCCESS || vkQueueSubmit(q, 1u, &si, fence) != VK_SUCCESS) return 0;
    return vkWaitForFences(dev, 1u, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS;
}

static int alias_px_near(const uint8_t *px, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    int dr = (int)px[0] - (int)r, dg = (int)px[1] - (int)g,
        db = (int)px[2] - (int)b, da = (int)px[3] - (int)a;
    return dr >= -1 && dr <= 1 && dg >= -1 && dg <= 1 && db >= -1 && db <= 1 && da >= -1 && da <= 1;
}

static int alias_clear_img(VkDevice dev, VkQueue q, VkCommandBuffer cmd, VkFence fence,
                           VkImage img, VkImageView iv, uint32_t dim, const float rgba[4]) {
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                    VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    if (vkResetCommandBuffer(cmd, 0u) != VK_SUCCESS || vkBeginCommandBuffer(cmd, &bi) != VK_SUCCESS) return 0;
    VkImageMemoryBarrier to_att = {
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0u, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img,
        { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u }
    };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         0u, 0u, NULL, 0u, NULL, 1u, &to_att);
    VkRenderingAttachmentInfo ca;
    bs_mem_zero(NULL, &ca, sizeof(ca));
    ca.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    ca.imageView = iv;
    ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    bs_mem_copy(NULL, ca.clearValue.color.float32, 16u, rgba, 16u);
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0u, { { 0, 0 }, { dim, dim } },
                           1u, 0u, 1u, &ca, NULL, NULL };
    vkCmdBeginRendering(cmd, &ri);
    vkCmdEndRendering(cmd);
    VkImageMemoryBarrier done_att = {
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img,
        { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u }
    };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0u, 0u, NULL, 0u, NULL, 1u, &done_att);
    if (vkEndCommandBuffer(cmd) != VK_SUCCESS) return 0;
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0u, NULL, NULL, 1u, &cmd, 0u, NULL };
    if (vkResetFences(dev, 1u, &fence) != VK_SUCCESS || vkQueueSubmit(q, 1u, &si, fence) != VK_SUCCESS) return 0;
    return vkWaitForFences(dev, 1u, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS;
}

static void run_image_memory_alias_tests(val_state_t *st, VkPhysicalDevice pd) {
    const uint32_t dim = 512u; /* 1 MiB RGBA8 exercises phys_deferred pre-materialize aliasing */
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0u, 0u, 1u, &prio };
    VkPhysicalDeviceVulkan13Features f13;
    bs_mem_zero(NULL, &f13, sizeof(f13));
    f13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    f13.dynamicRendering = VK_TRUE;
    VkDeviceCreateInfo dci;
    bs_mem_zero(NULL, &dci, sizeof(dci));
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &f13; dci.queueCreateInfoCount = 1u; dci.pQueueCreateInfos = &qci;
    VkDevice dev = VK_NULL_HANDLE;
    if (vkCreateDevice(pd, &dci, NULL, &dev) != VK_SUCCESS || !dev) {
        CHECK(st, 0, "A1 create device for image memory-alias tests");
        return;
    }
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    VkQueue q = VK_NULL_HANDLE; vkGetDeviceQueue(dev, 0u, 0u, &q);
    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL,
                                     VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0u };
    VkCommandPool pool = VK_NULL_HANDLE; vkCreateCommandPool(dev, &cpci, NULL, &pool);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL,
                                         pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1u };
    VkCommandBuffer cmd = VK_NULL_HANDLE; vkAllocateCommandBuffers(dev, &cbai, &cmd);
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0u };
    VkFence fence = VK_NULL_HANDLE; vkCreateFence(dev, &fci, NULL, &fence);

    /* Owner has SAMPLED|TRANSFER_SRC only (no RT); alias adds COLOR_ATTACHMENT -> tests usage union */
    VkImageCreateInfo ici;
    bs_mem_zero(NULL, &ici, sizeof(ici));
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.flags = VK_IMAGE_CREATE_ALIAS_BIT;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent = (VkExtent3D){ dim, dim, 1u };
    ici.mipLevels = 1u; ici.arrayLayers = 1u;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage img_owner = VK_NULL_HANDLE, img_alias = VK_NULL_HANDLE, img_alias3 = VK_NULL_HANDLE;
    vkCreateImage(dev, &ici, NULL, &img_owner);
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(dev, img_owner, &mr);
    uint32_t mt = find_mem_type(&mp, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, mt };
    VkDeviceMemory mem = VK_NULL_HANDLE;
    vkAllocateMemory(dev, &mai, NULL, &mem);
    vkBindImageMemory(dev, img_owner, mem, 0u);

    ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    vkCreateImage(dev, &ici, NULL, &img_alias);
    vkBindImageMemory(dev, img_alias, mem, 0u);

    VkImageViewCreateInfo ivci = {
        VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0u, img_alias, VK_IMAGE_VIEW_TYPE_2D,
        VK_FORMAT_R8G8B8A8_UNORM, {0,0,0,0}, { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u }
    };
    VkImageView iv_alias = VK_NULL_HANDLE;
    vkCreateImageView(dev, &ivci, NULL, &iv_alias);

    gpu_buf_t rb;
    bs_mem_zero(NULL, &rb, sizeof(rb));
    int rb_ok = create_gpu_buf(dev, &mp, dim * dim * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb);
    if (rb_ok) bs_mem_zero(NULL, rb.cpu, dim * dim * 4u);

    const float clr1[4] = { 0.25f, 0.50f, 0.75f, 1.00f };
    int w1 = alias_clear_img(dev, q, cmd, fence, img_alias, iv_alias, dim, clr1);
    int c1 = w1 && rb_ok && alias_copy_img_to_buf(dev, q, cmd, fence, img_owner, rb.buf, dim);
    const uint8_t *p0 = rb_ok ? (const uint8_t *)rb.cpu : NULL;
    const uint8_t *pm = rb_ok ? ((const uint8_t *)rb.cpu + (255u * dim + 255u) * 4u) : NULL;
    CHECK(st, c1 && p0 && pm && alias_px_near(p0, 64u, 128u, 191u, 255u) && alias_px_near(pm, 64u, 128u, 191u, 255u),
          "A1 512x512 aliased RT write -> SAMPLED owner readback exact (usage union + phys_deferred): p0=(%u,%u,%u,%u) pm=(%u,%u,%u,%u) c1=%d",
          p0 ? p0[0] : 0u, p0 ? p0[1] : 0u, p0 ? p0[2] : 0u, p0 ? p0[3] : 0u,
          pm ? pm[0] : 0u, pm ? pm[1] : 0u, pm ? pm[2] : 0u, pm ? pm[3] : 0u, c1);

    /* Destroy original owner, then bind a 3rd aliased image onto surviving img_alias */
    vkDestroyImage(dev, img_owner, NULL);
    img_owner = VK_NULL_HANDLE;
    ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    vkCreateImage(dev, &ici, NULL, &img_alias3);
    vkBindImageMemory(dev, img_alias3, mem, 0u);
    if (rb_ok) bs_mem_zero(NULL, rb.cpu, dim * dim * 4u);
    int c2 = rb_ok && alias_copy_img_to_buf(dev, q, cmd, fence, img_alias3, rb.buf, dim);
    CHECK(st, c2 && p0 && pm && alias_px_near(p0, 64u, 128u, 191u, 255u) && alias_px_near(pm, 64u, 128u, 191u, 255u),
          "A2 owner-destroy survival + 3rd aliased image readback exact: (%u,%u,%u,%u)",
          p0 ? p0[0] : 0u, p0 ? p0[1] : 0u, p0 ? p0[2] : 0u, p0 ? p0[3] : 0u);

    /* A3: Pre-materialized 512x512 owner promoted via MTLStageBlit right before parallel-encoded CLEAR */
    VkDeviceMemory mem2 = VK_NULL_HANDLE;
    vkAllocateMemory(dev, &mai, NULL, &mem2);
    ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage img_pre = VK_NULL_HANDLE, img_pre_rt = VK_NULL_HANDLE;
    vkCreateImage(dev, &ici, NULL, &img_pre);
    vkBindImageMemory(dev, img_pre, mem2, 0u);
    /* Force materialization before aliasing so binding img_pre_rt runs tm_promote_preserve_texels blit */
    int pre_mat = rb_ok && alias_copy_img_to_buf(dev, q, cmd, fence, img_pre, rb.buf, dim);
    ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    vkCreateImage(dev, &ici, NULL, &img_pre_rt);
    vkBindImageMemory(dev, img_pre_rt, mem2, 0u);
    ivci.image = img_pre_rt;
    VkImageView iv_pre_rt = VK_NULL_HANDLE;
    vkCreateImageView(dev, &ivci, NULL, &iv_pre_rt);
    const float clr3[4] = { 0.80f, 0.20f, 0.60f, 1.00f };
    int w3 = pre_mat && alias_clear_img(dev, q, cmd, fence, img_pre_rt, iv_pre_rt, dim, clr3);
    if (rb_ok) bs_mem_zero(NULL, rb.cpu, dim * dim * 4u);
    int c3 = w3 && rb_ok && alias_copy_img_to_buf(dev, q, cmd, fence, img_pre, rb.buf, dim);
    CHECK(st, c3 && p0 && pm && alias_px_near(p0, 204u, 51u, 153u, 255u) && alias_px_near(pm, 204u, 51u, 153u, 255u),
          "A3 pre-materialized 512x512 promote-blit -> parallel CLEAR cross-CB barrier exact: p0=(%u,%u,%u,%u) pm=(%u,%u,%u,%u)",
          p0 ? p0[0] : 0u, p0 ? p0[1] : 0u, p0 ? p0[2] : 0u, p0 ? p0[3] : 0u,
          pm ? pm[0] : 0u, pm ? pm[1] : 0u, pm ? pm[2] : 0u, pm ? pm[3] : 0u);

    vkDeviceWaitIdle(dev);
    destroy_gpu_buf(dev, &rb);
    if (iv_pre_rt)  vkDestroyImageView(dev, iv_pre_rt, NULL);
    if (img_pre_rt) vkDestroyImage(dev, img_pre_rt, NULL);
    if (img_pre)    vkDestroyImage(dev, img_pre, NULL);
    if (mem2)       vkFreeMemory(dev, mem2, NULL);
    if (iv_alias)   vkDestroyImageView(dev, iv_alias, NULL);
    if (img_alias3) vkDestroyImage(dev, img_alias3, NULL);
    if (img_alias)  vkDestroyImage(dev, img_alias, NULL);
    if (img_owner)  vkDestroyImage(dev, img_owner, NULL);
    if (mem)        vkFreeMemory(dev, mem, NULL);
    if (fence)      vkDestroyFence(dev, fence, NULL);
    if (pool)       vkDestroyCommandPool(dev, pool, NULL);
    vkDestroyDevice(dev, NULL);
}

static const uint32_t k_spv_bda_read_comp[261] = {
    0x07230203u, 0x00010600u, 0x0008000bu, 0x0000001eu, 0x00000000u, 0x00020011u, 0x00000001u, 0x00020011u, 0x000014e3u, 0x0006000bu,
    0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x000014e4u, 0x00000001u, 0x0007000fu, 0x00000005u,
    0x00000004u, 0x6e69616du, 0x00000000u, 0x00000009u, 0x00000010u, 0x00060010u, 0x00000004u, 0x00000011u, 0x00000001u, 0x00000001u,
    0x00000001u, 0x00030003u, 0x00000002u, 0x000001c2u, 0x00070004u, 0x455f4c47u, 0x625f5458u, 0x65666675u, 0x65725f72u, 0x65726566u,
    0x0065636eu, 0x00040005u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00040005u, 0x00000007u, 0x4274754fu, 0x00006675u, 0x00050006u,
    0x00000007u, 0x00000000u, 0x5f74756fu, 0x00000076u, 0x00030005u, 0x00000009u, 0x00000000u, 0x00030005u, 0x0000000du, 0x00004350u,
    0x00040006u, 0x0000000du, 0x00000000u, 0x00637273u, 0x00050006u, 0x0000000du, 0x00000001u, 0x30646170u, 0x00000000u, 0x00050006u,
    0x0000000du, 0x00000002u, 0x31646170u, 0x00000000u, 0x00040005u, 0x0000000eu, 0x52637253u, 0x00006665u, 0x00040006u, 0x0000000eu,
    0x00000000u, 0x00000076u, 0x00030005u, 0x00000010u, 0x00006370u, 0x00030047u, 0x00000007u, 0x00000002u, 0x00040048u, 0x00000007u,
    0x00000000u, 0x00000019u, 0x00050048u, 0x00000007u, 0x00000000u, 0x00000023u, 0x00000000u, 0x00030047u, 0x00000009u, 0x00000019u,
    0x00040047u, 0x00000009u, 0x00000021u, 0x00000000u, 0x00040047u, 0x00000009u, 0x00000022u, 0x00000000u, 0x00030047u, 0x0000000du,
    0x00000002u, 0x00050048u, 0x0000000du, 0x00000000u, 0x00000023u, 0x00000000u, 0x00050048u, 0x0000000du, 0x00000001u, 0x00000023u,
    0x00000008u, 0x00050048u, 0x0000000du, 0x00000002u, 0x00000023u, 0x0000000cu, 0x00030047u, 0x0000000eu, 0x00000002u, 0x00040048u,
    0x0000000eu, 0x00000000u, 0x00000018u, 0x00050048u, 0x0000000eu, 0x00000000u, 0x00000023u, 0x00000000u, 0x00020013u, 0x00000002u,
    0x00030021u, 0x00000003u, 0x00000002u, 0x00040015u, 0x00000006u, 0x00000020u, 0x00000000u, 0x0003001eu, 0x00000007u, 0x00000006u,
    0x00040020u, 0x00000008u, 0x0000000cu, 0x00000007u, 0x0004003bu, 0x00000008u, 0x00000009u, 0x0000000cu, 0x00040015u, 0x0000000au,
    0x00000020u, 0x00000001u, 0x0004002bu, 0x0000000au, 0x0000000bu, 0x00000000u, 0x00030027u, 0x0000000cu, 0x000014e5u, 0x0005001eu,
    0x0000000du, 0x0000000cu, 0x00000006u, 0x00000006u, 0x0003001eu, 0x0000000eu, 0x00000006u, 0x00040020u, 0x0000000cu, 0x000014e5u,
    0x0000000eu, 0x00040020u, 0x0000000fu, 0x00000009u, 0x0000000du, 0x0004003bu, 0x0000000fu, 0x00000010u, 0x00000009u, 0x00040020u,
    0x00000011u, 0x00000009u, 0x0000000cu, 0x00040020u, 0x00000014u, 0x000014e5u, 0x00000006u, 0x0004002bu, 0x00000006u, 0x00000017u,
    0x5a5a0000u, 0x00040020u, 0x00000019u, 0x0000000cu, 0x00000006u, 0x00040017u, 0x0000001bu, 0x00000006u, 0x00000003u, 0x0004002bu,
    0x00000006u, 0x0000001cu, 0x00000001u, 0x0006002cu, 0x0000001bu, 0x0000001du, 0x0000001cu, 0x0000001cu, 0x0000001cu, 0x00050036u,
    0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x00050041u, 0x00000011u, 0x00000012u, 0x00000010u,
    0x0000000bu, 0x0004003du, 0x0000000cu, 0x00000013u, 0x00000012u, 0x00050041u, 0x00000014u, 0x00000015u, 0x00000013u, 0x0000000bu,
    0x0006003du, 0x00000006u, 0x00000016u, 0x00000015u, 0x00000002u, 0x00000004u, 0x000500c6u, 0x00000006u, 0x00000018u, 0x00000016u,
    0x00000017u, 0x00050041u, 0x00000019u, 0x0000001au, 0x00000009u, 0x0000000bu, 0x0003003eu, 0x0000001au, 0x00000018u, 0x000100fdu,
    0x00010038u,
};

static void run_high_slot_bda_tests(val_state_t *st, VkPhysicalDevice pd) {
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0u, 0u, 1u, &prio };
    VkPhysicalDeviceVulkan12Features f12;
    bs_mem_zero(NULL, &f12, sizeof(f12));
    f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    f12.bufferDeviceAddress = VK_TRUE;
    f12.bufferDeviceAddressCaptureReplay = VK_TRUE;
    VkDeviceCreateInfo dci;
    bs_mem_zero(NULL, &dci, sizeof(dci));
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &f12;
    dci.queueCreateInfoCount = 1u;
    dci.pQueueCreateInfos = &qci;
    VkDevice dev = VK_NULL_HANDLE;
    if (vkCreateDevice(pd, &dci, NULL, &dev) != VK_SUCCESS || !dev) {
        CHECK(st, 0, "B0 create Vulkan 1.2 BDA capture/replay device");
        return;
    }
    VkQueue q = VK_NULL_HANDLE;
    vkGetDeviceQueue(dev, 0u, 0u, &q);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);

    const uint32_t slots[2] = { 70000u, 262140u };
    VkBuffer bufs[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
    VkDeviceMemory mems[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
    void *cpus[2] = { NULL, NULL };
    VkDeviceAddress addrs[2] = { 0ull, 0ull };
    int alloc_ok = 1;
    for (int i = 0; i < 2; i++) {
        uint64_t want = BS_BDA_VA_BASE + ((uint64_t)slots[i] << BS_BDA_SLOT_SHIFT);
        VkBufferOpaqueCaptureAddressCreateInfo oci = {
            VK_STRUCTURE_TYPE_BUFFER_OPAQUE_CAPTURE_ADDRESS_CREATE_INFO, NULL, want
        };
        VkBufferCreateInfo bci = {
            VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &oci,
            VK_BUFFER_CREATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT, 256u,
            VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            VK_SHARING_MODE_EXCLUSIVE, 0u, NULL
        };
        VkMemoryRequirements mr;
        if (vkCreateBuffer(dev, &bci, NULL, &bufs[i]) != VK_SUCCESS) { alloc_ok = 0; break; }
        vkGetBufferMemoryRequirements(dev, bufs[i], &mr);
        uint32_t mt = find_mem_type(&mp, mr.memoryTypeBits,
                                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VkMemoryAllocateFlagsInfo afi = {
            VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, NULL,
            VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT | VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT, 0u
        };
        VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &afi, mr.size, mt };
        if (mt == UINT32_MAX || vkAllocateMemory(dev, &mai, NULL, &mems[i]) != VK_SUCCESS ||
            vkBindBufferMemory(dev, bufs[i], mems[i], 0u) != VK_SUCCESS ||
            vkMapMemory(dev, mems[i], 0u, 256u, 0u, &cpus[i]) != VK_SUCCESS) { alloc_ok = 0; break; }
        VkBufferDeviceAddressInfo bai = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, bufs[i] };
        addrs[i] = vkGetBufferDeviceAddress(dev, &bai);
        VkDeviceMemoryOpaqueCaptureAddressInfo moi = { VK_STRUCTURE_TYPE_DEVICE_MEMORY_OPAQUE_CAPTURE_ADDRESS_INFO, NULL, mems[i] };
        uint64_t mopq = vkGetDeviceMemoryOpaqueCaptureAddress(dev, &moi);
        if (addrs[i] != want || addrs[i] >= VK_MEM_OPAQUE_ADDR_BASE || mopq < VK_MEM_OPAQUE_ADDR_BASE) alloc_ok = 0;
    }
    CHECK(st, alloc_ok, "B1 high-slot (>65535) BDA buffers 70000 & 262140 allocated cleanly without VA overlap");

    gpu_buf_t out_buf;
    int gpu_ok = 0;
    if (alloc_ok && create_gpu_buf(dev, &mp, 64u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &out_buf)) {
        *(uint32_t *)cpus[0] = 0xC0FFEE42u;
        *(uint32_t *)cpus[1] = 0x12345678u;
        VkDescriptorSetLayoutBinding b0 = { 0u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
        VkDescriptorSetLayoutCreateInfo dlci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0u, 1u, &b0 };
        VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
        vkCreateDescriptorSetLayout(dev, &dlci, NULL, &dsl);
        VkPushConstantRange pcr = { VK_SHADER_STAGE_COMPUTE_BIT, 0u, 16u };
        VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0u, 1u, &dsl, 1u, &pcr };
        VkPipelineLayout pl = VK_NULL_HANDLE;
        vkCreatePipelineLayout(dev, &plci, NULL, &pl);
        VkShaderModule sm = create_spv_mod(dev, k_spv_bda_read_comp, sizeof(k_spv_bda_read_comp));
        VkComputePipelineCreateInfo cpci;
        bs_mem_zero(NULL, &cpci, sizeof(cpci));
        cpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cpci.stage.module = sm;
        cpci.stage.pName = "main";
        cpci.layout = pl;
        VkPipeline pipe = VK_NULL_HANDLE;
        vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1u, &cpci, NULL, &pipe);
        VkDescriptorPoolSize dps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u };
        VkDescriptorPoolCreateInfo dpci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0u, 1u, 1u, &dps };
        VkDescriptorPool dp = VK_NULL_HANDLE;
        vkCreateDescriptorPool(dev, &dpci, NULL, &dp);
        VkDescriptorSetAllocateInfo dsai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dp, 1u, &dsl };
        VkDescriptorSet ds = VK_NULL_HANDLE;
        vkAllocateDescriptorSets(dev, &dsai, &ds);
        VkDescriptorBufferInfo dbi = { out_buf.buf, 0u, 64u };
        VkWriteDescriptorSet wds = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 0u, 0u, 1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi, NULL };
        vkUpdateDescriptorSets(dev, 1u, &wds, 0u, NULL);

        VkCommandPoolCreateInfo pci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0u };
        VkCommandPool pool = VK_NULL_HANDLE;
        vkCreateCommandPool(dev, &pci, NULL, &pool);
        VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1u };
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        vkAllocateCommandBuffers(dev, &cbai, &cmd);
        VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0u };
        VkFence fence = VK_NULL_HANDLE;
        vkCreateFence(dev, &fci, NULL, &fence);

        uint32_t res[2] = { 0u, 0u };
        for (int i = 0; i < 2; i++) {
            uint64_t pc[2] = { addrs[i], 0ull };
            VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
            vkResetCommandBuffer(cmd, 0u);
            vkBeginCommandBuffer(cmd, &bi);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0u, 1u, &ds, 0u, NULL);
            vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0u, 16u, pc);
            vkCmdDispatch(cmd, 1u, 1u, 1u);
            vkEndCommandBuffer(cmd);
            VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0u, NULL, NULL, 1u, &cmd, 0u, NULL };
            vkResetFences(dev, 1u, &fence);
            vkQueueSubmit(q, 1u, &si, fence);
            vkWaitForFences(dev, 1u, &fence, VK_TRUE, 5000000000ull);
            res[i] = *(const uint32_t *)out_buf.cpu;
        }
        gpu_ok = (res[0] == (0xC0FFEE42u ^ 0x5A5A0000u) && res[1] == (0x12345678u ^ 0x5A5A0000u));
        CHECK(st, gpu_ok, "B2 GPU BDA read at slots 70000 & 262140 exact: got=(0x%08x,0x%08x)", res[0], res[1]);

        vkDestroyFence(dev, fence, NULL);
        vkDestroyCommandPool(dev, pool, NULL);
        vkDestroyDescriptorPool(dev, dp, NULL);
        vkDestroyPipeline(dev, pipe, NULL);
        vkDestroyShaderModule(dev, sm, NULL);
        vkDestroyPipelineLayout(dev, pl, NULL);
        vkDestroyDescriptorSetLayout(dev, dsl, NULL);
        destroy_gpu_buf(dev, &out_buf);
    }
    for (int i = 0; i < 2; i++) {
        if (cpus[i] && mems[i]) vkUnmapMemory(dev, mems[i]);
        if (bufs[i]) vkDestroyBuffer(dev, bufs[i], NULL);
        if (mems[i]) vkFreeMemory(dev, mems[i], NULL);
    }
    vkDestroyDevice(dev, NULL);
}

int main(void) {
    val_state_t st;
    bs_mem_zero(NULL, &st, sizeof(st));
    char nib_dir[128];
    bs_mem_zero(NULL, nib_dir, sizeof(nib_dir));
    int has_nib = vk_icd_nibbler_gate_begin(nib_dir, "core_features_gpu");

    VkInstance inst = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT msg = VK_NULL_HANDLE;
    CHECK(&st, create_validated_instance(&st, &inst, &msg) == VK_SUCCESS && inst != VK_NULL_HANDLE,
          "T0 create validated VkInstance (VK_LAYER_KHRONOS_validation)");
    if (inst != VK_NULL_HANDLE) {
        uint32_t pd_cnt = 1u;
        VkPhysicalDevice pd = VK_NULL_HANDLE;
        VkResult r = vkEnumeratePhysicalDevices(inst, &pd_cnt, &pd);
        CHECK(&st, (r == VK_SUCCESS || r == VK_INCOMPLETE) && pd != VK_NULL_HANDLE,
              "T0 enumerate physical device");
        if (pd != VK_NULL_HANDLE) {
            run_pipeline_statistics_tests(&st, pd);
            run_wide_lines_tests(&st, pd);
            run_multi_device_isolation_tests(&st, pd);
            run_image_memory_alias_tests(&st, pd);
            run_high_slot_bda_tests(&st, pd);
        }
        destroy_validated_instance(inst, msg);
    }
    CHECK(&st, st.unexpected_errors == 0 && st.unexpected_warnings == 0,
          "T9 zero unexpected Khronos VUID errors (%d) and warnings (%d)",
          st.unexpected_errors, st.unexpected_warnings);
    if (has_nib && vk_icd_nibbler_gate_verify_and_clean(nib_dir, "BS_VK_CORE_FEATURES_GPU") != 0) {
        st.fails++;
    }
    printf("BS_VK_CORE_FEATURES_GPU: fails=%d\n", st.fails);
    return st.fails ? 1 : 0;
}
