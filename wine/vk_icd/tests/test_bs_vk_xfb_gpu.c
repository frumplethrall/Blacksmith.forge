/*
 * Blacksmith/wine/vk_icd/tests/test_bs_vk_xfb_gpu.c
 * Real-boundary Khronos Vulkan Loader + VK_LAYER_KHRONOS_validation +
 * BS_CORE_STRICT=1 + BLACKSMITH_VK_STRICT=1 + MTL_DEBUG_LAYER=1 GPU regression
 * suite for DXVK prerequisite Kind 3: VK_EXT_transform_feedback.
 */
#include <vulkan/vulkan.h>
#include "bs_bellows_mem_ops.h"
#include "shaders/dxvk_exts_spv.h"
#include "shaders/xfb_shaders_spv.h"
#include "vk_icd_nibbler_gate.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct val_state {
    int unexpected_errors;
    int unexpected_warnings;
    int fails;
} val_state_t;

typedef struct xfb_procs {
    PFN_vkCmdBindTransformFeedbackBuffersEXT bind_bufs;
    PFN_vkCmdBeginTransformFeedbackEXT       begin_xfb;
    PFN_vkCmdEndTransformFeedbackEXT         end_xfb;
    PFN_vkCmdBeginQueryIndexedEXT            begin_qidx;
    PFN_vkCmdEndQueryIndexedEXT              end_qidx;
    PFN_vkCmdDrawIndirectByteCountEXT        draw_ind_bc;
} xfb_procs_t;

typedef struct gpu_buf {
    VkBuffer       buf;
    VkDeviceMemory mem;
    void          *cpu;
    VkDeviceSize   size;
} gpu_buf_t;

typedef struct test_ctx {
    VkDevice                         dev;
    VkQueue                          q;
    VkPhysicalDeviceMemoryProperties mp;
    VkCommandPool                    pool;
    VkCommandBuffer                  cmd;
    VkFence                          fence;
    VkImage                          img;
    VkDeviceMemory                   imem;
    VkImageView                      iv;
    gpu_buf_t                        rbuf;
    VkRenderPass                     rp;
    VkFramebuffer                    fb;
    VkPipelineLayout                 pl;
    xfb_procs_t                      p;
} test_ctx_t;

typedef struct vtx_pc {
    float pos[4];
    float col[4];
} vtx_pc_t;

typedef struct xfb_b1_vtx {
    uint32_t meta[2];
    float    tag;
    uint32_t pad;
} xfb_b1_vtx_t;

#define CHECK(st, cond, fmt, ...) do {                                        \
    if (!(cond)) {                                                            \
        fprintf(stderr, "[FAIL] " fmt "\n", ##__VA_ARGS__);                   \
        (st)->fails++;                                                        \
    } else {                                                                  \
        printf("[PASS] " fmt "\n", ##__VA_ARGS__);                            \
    }                                                                         \
} while (0)

static int f_near(float a, float b) {
    float d = a - b;
    return (d >= -1e-4f && d <= 1e-4f) ? 1 : 0;
}

static int px_near(const uint8_t got[4], const uint8_t exp[4]) {
    for (int i = 0; i < 4; i++) {
        int d = (int)got[i] - (int)exp[i];
        if (d < -1 || d > 1) return 0;
    }
    return 1;
}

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
    app.sType            = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "bs_vk_xfb_gpu";
    app.pEngineName      = "Blacksmith";
    app.apiVersion       = VK_API_VERSION_1_4;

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

static int buf_create(const test_ctx_t *tc, VkDeviceSize sz, VkBufferUsageFlags usage, gpu_buf_t *out) {
    bs_mem_zero(NULL, out, sizeof(*out));
    out->size = sz;
    VkBufferCreateInfo bci;
    bs_mem_zero(NULL, &bci, sizeof(bci));
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size  = sz;
    bci.usage = usage;
    if (vkCreateBuffer(tc->dev, &bci, NULL, &out->buf) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(tc->dev, out->buf, &mr);
    VkMemoryAllocateInfo mai;
    bs_mem_zero(NULL, &mai, sizeof(mai));
    mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize  = mr.size;
    mai.memoryTypeIndex = find_mem_type(&tc->mp, mr.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(tc->dev, &mai, NULL, &out->mem) != VK_SUCCESS) return 0;
    if (vkBindBufferMemory(tc->dev, out->buf, out->mem, 0u) != VK_SUCCESS) return 0;
    return vkMapMemory(tc->dev, out->mem, 0u, sz, 0u, &out->cpu) == VK_SUCCESS && out->cpu != NULL;
}

static void buf_destroy(const test_ctx_t *tc, gpu_buf_t *b) {
    if (!b) return;
    if (b->cpu) vkUnmapMemory(tc->dev, b->mem);
    if (b->buf) vkDestroyBuffer(tc->dev, b->buf, NULL);
    if (b->mem) vkFreeMemory(tc->dev, b->mem, NULL);
    bs_mem_zero(NULL, b, sizeof(*b));
}

static void buf_fill_u32(gpu_buf_t *b, uint32_t pat) {
    uint32_t *p = (uint32_t *)b->cpu;
    for (VkDeviceSize i = 0u; i < b->size / 4u; i++) p[i] = pat;
}

static void submit_and_wait(const test_ctx_t *tc) {
    VkSubmitInfo si;
    bs_mem_zero(NULL, &si, sizeof(si));
    si.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1u;
    si.pCommandBuffers    = &tc->cmd;
    vkQueueSubmit(tc->q, 1u, &si, tc->fence);
    vkWaitForFences(tc->dev, 1u, &tc->fence, VK_TRUE, 5000000000ull);
    vkResetFences(tc->dev, 1u, &tc->fence);
    vkResetCommandPool(tc->dev, tc->pool, 0u);
}

static void begin_cmd(const test_ctx_t *tc) {
    VkCommandBufferBeginInfo bi;
    bs_mem_zero(NULL, &bi, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(tc->cmd, &bi);
}

static void begin_rp(const test_ctx_t *tc, float r, float g, float b) {
    VkClearValue clr;
    clr.color.float32[0] = r; clr.color.float32[1] = g;
    clr.color.float32[2] = b; clr.color.float32[3] = 1.0f;
    VkRenderPassBeginInfo rpbi;
    bs_mem_zero(NULL, &rpbi, sizeof(rpbi));
    rpbi.sType             = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rpbi.renderPass        = tc->rp;
    rpbi.framebuffer       = tc->fb;
    rpbi.renderArea.extent = (VkExtent2D){ 16u, 16u };
    rpbi.clearValueCount   = 1u;
    rpbi.pClearValues      = &clr;
    vkCmdBeginRenderPass(tc->cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
}

static void copy_color_to_rbuf(const test_ctx_t *tc) {
    VkBufferImageCopy bic;
    bs_mem_zero(NULL, &bic, sizeof(bic));
    bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    bic.imageSubresource.layerCount = 1u;
    bic.imageExtent                 = (VkExtent3D){ 16u, 16u, 1u };
    vkCmdCopyImageToBuffer(tc->cmd, tc->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, tc->rbuf.buf, 1u, &bic);
}

static VkShaderModule make_mod(VkDevice dev, const uint32_t *code, size_t bytes) {
    VkShaderModuleCreateInfo ci;
    bs_mem_zero(NULL, &ci, sizeof(ci));
    ci.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = bytes;
    ci.pCode    = code;
    VkShaderModule m = VK_NULL_HANDLE;
    vkCreateShaderModule(dev, &ci, NULL, &m);
    return m;
}

typedef struct pipe_opts {
    VkShaderModule      vs;
    VkShaderModule      gs;
    VkShaderModule      fs;
    VkPrimitiveTopology topo;
    int                 has_vb;
    VkBool32            raster_discard;
    int                 dyn_raster_discard;
    int                 use_stream_ci;
    uint32_t            raster_stream;
} pipe_opts_t;

static VkPipeline build_pipe(const test_ctx_t *tc, const pipe_opts_t *o) {
    VkPipelineShaderStageCreateInfo stages[3];
    bs_mem_zero(NULL, stages, sizeof(stages));
    uint32_t sc = 0u;
    stages[sc].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[sc].stage = VK_SHADER_STAGE_VERTEX_BIT; stages[sc].module = o->vs; stages[sc].pName = "main"; sc++;
    if (o->gs) {
        stages[sc].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[sc].stage = VK_SHADER_STAGE_GEOMETRY_BIT; stages[sc].module = o->gs; stages[sc].pName = "main"; sc++;
    }
    if (o->fs) {
        stages[sc].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[sc].stage = VK_SHADER_STAGE_FRAGMENT_BIT; stages[sc].module = o->fs; stages[sc].pName = "main"; sc++;
    }

    VkVertexInputBindingDescription vbd = { 0u, (uint32_t)sizeof(vtx_pc_t), VK_VERTEX_INPUT_RATE_VERTEX };
    VkVertexInputAttributeDescription vad[2] = {
        { 0u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, 0u },
        { 1u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, 16u },
    };
    VkPipelineVertexInputStateCreateInfo vi;
    bs_mem_zero(NULL, &vi, sizeof(vi));
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    if (o->has_vb) {
        vi.vertexBindingDescriptionCount   = 1u; vi.pVertexBindingDescriptions   = &vbd;
        vi.vertexAttributeDescriptionCount = 2u; vi.pVertexAttributeDescriptions = vad;
    }

    VkPipelineInputAssemblyStateCreateInfo ia;
    bs_mem_zero(NULL, &ia, sizeof(ia));
    ia.sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = o->topo;

    VkViewport vp = { 0.0f, 0.0f, 16.0f, 16.0f, 0.0f, 1.0f };
    VkRect2D scis = { { 0, 0 }, { 16u, 16u } };
    VkPipelineViewportStateCreateInfo vps;
    bs_mem_zero(NULL, &vps, sizeof(vps));
    vps.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vps.viewportCount = 1u; vps.pViewports = &vp;
    vps.scissorCount  = 1u; vps.pScissors  = &scis;

    VkPipelineRasterizationStateStreamCreateInfoEXT rsci;
    bs_mem_zero(NULL, &rsci, sizeof(rsci));
    rsci.sType               = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_STREAM_CREATE_INFO_EXT;
    rsci.rasterizationStream = o->raster_stream;

    VkPipelineRasterizationStateCreateInfo rs;
    bs_mem_zero(NULL, &rs, sizeof(rs));
    rs.sType                   = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.pNext                   = o->use_stream_ci ? &rsci : NULL;
    rs.rasterizerDiscardEnable = o->raster_discard;
    rs.polygonMode             = VK_POLYGON_MODE_FILL;
    rs.cullMode                = VK_CULL_MODE_NONE;
    rs.frontFace               = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth               = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms;
    bs_mem_zero(NULL, &ms, sizeof(ms));
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState ba;
    bs_mem_zero(NULL, &ba, sizeof(ba));
    ba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb;
    bs_mem_zero(NULL, &cb, sizeof(cb));
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = 1u; cb.pAttachments = &ba;

    VkDynamicState dyn_st = VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE;
    VkPipelineDynamicStateCreateInfo dsci;
    bs_mem_zero(NULL, &dsci, sizeof(dsci));
    dsci.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dsci.dynamicStateCount = o->dyn_raster_discard ? 1u : 0u;
    dsci.pDynamicStates    = o->dyn_raster_discard ? &dyn_st : NULL;

    VkGraphicsPipelineCreateInfo gpci;
    bs_mem_zero(NULL, &gpci, sizeof(gpci));
    gpci.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gpci.stageCount          = sc;
    gpci.pStages             = stages;
    gpci.pVertexInputState   = &vi;
    gpci.pInputAssemblyState = &ia;
    gpci.pViewportState      = &vps;
    gpci.pRasterizationState = &rs;
    gpci.pMultisampleState   = &ms;
    gpci.pColorBlendState    = &cb;
    gpci.pDynamicState       = o->dyn_raster_discard ? &dsci : NULL;
    gpci.layout              = tc->pl;
    gpci.renderPass          = tc->rp;

    VkPipeline pipe = VK_NULL_HANDLE;
    vkCreateGraphicsPipelines(tc->dev, VK_NULL_HANDLE, 1u, &gpci, NULL, &pipe);
    return pipe;
}

static int ctx_init(val_state_t *st, VkPhysicalDevice pd, test_ctx_t *tc) {
    bs_mem_zero(NULL, tc, sizeof(*tc));
    /* X1a: Extension advertisement */
    uint32_t ext_cnt = 0u;
    vkEnumerateDeviceExtensionProperties(pd, NULL, &ext_cnt, NULL);
    VkExtensionProperties *exts = (VkExtensionProperties *)bs_mem_host_calloc(NULL, ext_cnt ? ext_cnt : 1u, sizeof(*exts));
    int found = 0; uint32_t ver = 0u;
    if (exts && ext_cnt > 0u && vkEnumerateDeviceExtensionProperties(pd, NULL, &ext_cnt, exts) == VK_SUCCESS) {
        for (uint32_t i = 0u; i < ext_cnt; i++) {
            if (strcmp(exts[i].extensionName, VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME) == 0) {
                found = 1; ver = exts[i].specVersion; break;
            }
        }
    }
    bs_mem_host_free(NULL, exts);
    CHECK(st, found && ver == 1u, "X1a %s advertised specVersion=%u", VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME, ver);

    /* X1b: Features2 */
    VkPhysicalDeviceTransformFeedbackFeaturesEXT xfb_f;
    bs_mem_zero(NULL, &xfb_f, sizeof(xfb_f));
    xfb_f.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT;
    VkPhysicalDeviceFeatures2 f2;
    bs_mem_zero(NULL, &f2, sizeof(f2));
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f2.pNext = &xfb_f;
    vkGetPhysicalDeviceFeatures2(pd, &f2);
    CHECK(st, xfb_f.transformFeedback == VK_TRUE && xfb_f.geometryStreams == VK_TRUE &&
              f2.features.geometryShader == VK_TRUE,
          "X1b Features2 xfb=%u geomStreams=%u geomShader=%u",
          (unsigned)xfb_f.transformFeedback, (unsigned)xfb_f.geometryStreams, (unsigned)f2.features.geometryShader);

    /* X1c: Properties2 */
    VkPhysicalDeviceTransformFeedbackPropertiesEXT xfb_p;
    bs_mem_zero(NULL, &xfb_p, sizeof(xfb_p));
    xfb_p.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_PROPERTIES_EXT;
    VkPhysicalDeviceProperties2 p2;
    bs_mem_zero(NULL, &p2, sizeof(p2));
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &xfb_p;
    vkGetPhysicalDeviceProperties2(pd, &p2);
    CHECK(st, xfb_p.maxTransformFeedbackStreams == 4u &&
              xfb_p.maxTransformFeedbackBuffers == 4u &&
              xfb_p.maxTransformFeedbackBufferSize >= (64ull * 1024ull * 1024ull) &&
              xfb_p.maxTransformFeedbackStreamDataSize == 2048u &&
              xfb_p.maxTransformFeedbackBufferDataSize == 2048u &&
              xfb_p.maxTransformFeedbackBufferDataStride == 2048u &&
              xfb_p.transformFeedbackQueries == VK_TRUE &&
              xfb_p.transformFeedbackStreamsLinesTriangles == VK_TRUE &&
              xfb_p.transformFeedbackRasterizationStreamSelect == VK_TRUE &&
              xfb_p.transformFeedbackDraw == VK_TRUE,
          "X1c Properties2 streams=%u bufs=%u stride=%u q=%u lt=%u rsel=%u draw=%u",
          xfb_p.maxTransformFeedbackStreams, xfb_p.maxTransformFeedbackBuffers,
          xfb_p.maxTransformFeedbackBufferDataStride, (unsigned)xfb_p.transformFeedbackQueries,
          (unsigned)xfb_p.transformFeedbackStreamsLinesTriangles,
          (unsigned)xfb_p.transformFeedbackRasterizationStreamSelect,
          (unsigned)xfb_p.transformFeedbackDraw);

    /* X1d: Device creation + extension proc resolution */
    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci;
    bs_mem_zero(NULL, &qci, sizeof(qci));
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueCount = 1u; qci.pQueuePriorities = &qprio;

    VkPhysicalDeviceTransformFeedbackFeaturesEXT req_xfb;
    bs_mem_zero(NULL, &req_xfb, sizeof(req_xfb));
    req_xfb.sType             = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT;
    req_xfb.transformFeedback = VK_TRUE;
    req_xfb.geometryStreams   = VK_TRUE;

    VkPhysicalDeviceFeatures2 req_f2;
    bs_mem_zero(NULL, &req_f2, sizeof(req_f2));
    req_f2.sType                   = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    req_f2.pNext                   = &req_xfb;
    req_f2.features.geometryShader = VK_TRUE;

    const char *dev_exts[] = { VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME };
    VkDeviceCreateInfo dci;
    bs_mem_zero(NULL, &dci, sizeof(dci));
    dci.sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext                   = &req_f2;
    dci.queueCreateInfoCount    = 1u;
    dci.pQueueCreateInfos       = &qci;
    dci.enabledExtensionCount   = 1u;
    dci.ppEnabledExtensionNames = dev_exts;

    CHECK(st, vkCreateDevice(pd, &dci, NULL, &tc->dev) == VK_SUCCESS && tc->dev != VK_NULL_HANDLE,
          "X1d vkCreateDevice with VK_EXT_transform_feedback");
    if (!tc->dev) return 0;

    tc->p.bind_bufs   = (PFN_vkCmdBindTransformFeedbackBuffersEXT)vkGetDeviceProcAddr(tc->dev, "vkCmdBindTransformFeedbackBuffersEXT");
    tc->p.begin_xfb   = (PFN_vkCmdBeginTransformFeedbackEXT)vkGetDeviceProcAddr(tc->dev, "vkCmdBeginTransformFeedbackEXT");
    tc->p.end_xfb     = (PFN_vkCmdEndTransformFeedbackEXT)vkGetDeviceProcAddr(tc->dev, "vkCmdEndTransformFeedbackEXT");
    tc->p.begin_qidx  = (PFN_vkCmdBeginQueryIndexedEXT)vkGetDeviceProcAddr(tc->dev, "vkCmdBeginQueryIndexedEXT");
    tc->p.end_qidx    = (PFN_vkCmdEndQueryIndexedEXT)vkGetDeviceProcAddr(tc->dev, "vkCmdEndQueryIndexedEXT");
    tc->p.draw_ind_bc = (PFN_vkCmdDrawIndirectByteCountEXT)vkGetDeviceProcAddr(tc->dev, "vkCmdDrawIndirectByteCountEXT");
    CHECK(st, tc->p.bind_bufs && tc->p.begin_xfb && tc->p.end_xfb &&
              tc->p.begin_qidx && tc->p.end_qidx && tc->p.draw_ind_bc,
          "X1e resolved all 6 VK_EXT_transform_feedback device command procs");
    if (!tc->p.bind_bufs || !tc->p.begin_xfb || !tc->p.end_xfb ||
        !tc->p.begin_qidx || !tc->p.end_qidx || !tc->p.draw_ind_bc) return 0;

    vkGetDeviceQueue(tc->dev, 0u, 0u, &tc->q);
    vkGetPhysicalDeviceMemoryProperties(pd, &tc->mp);

    VkCommandPoolCreateInfo cpci;
    bs_mem_zero(NULL, &cpci, sizeof(cpci));
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    vkCreateCommandPool(tc->dev, &cpci, NULL, &tc->pool);
    VkCommandBufferAllocateInfo cbai;
    bs_mem_zero(NULL, &cbai, sizeof(cbai));
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = tc->pool; cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cbai.commandBufferCount = 1u;
    vkAllocateCommandBuffers(tc->dev, &cbai, &tc->cmd);
    VkFenceCreateInfo fci;
    bs_mem_zero(NULL, &fci, sizeof(fci));
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    vkCreateFence(tc->dev, &fci, NULL, &tc->fence);

    VkImageCreateInfo ici;
    bs_mem_zero(NULL, &ici, sizeof(ici));
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D; ici.format = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent = (VkExtent3D){ 16u, 16u, 1u };
    ici.mipLevels = 1u; ici.arrayLayers = 1u; ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    vkCreateImage(tc->dev, &ici, NULL, &tc->img);
    VkMemoryRequirements imr;
    vkGetImageMemoryRequirements(tc->dev, tc->img, &imr);
    VkMemoryAllocateInfo imai;
    bs_mem_zero(NULL, &imai, sizeof(imai));
    imai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    imai.allocationSize = imr.size;
    imai.memoryTypeIndex = find_mem_type(&tc->mp, imr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    vkAllocateMemory(tc->dev, &imai, NULL, &tc->imem);
    vkBindImageMemory(tc->dev, tc->img, tc->imem, 0u);

    VkImageViewCreateInfo ivci;
    bs_mem_zero(NULL, &ivci, sizeof(ivci));
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = tc->img; ivci.viewType = VK_IMAGE_VIEW_TYPE_2D; ivci.format = VK_FORMAT_R8G8B8A8_UNORM;
    ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.levelCount = 1u; ivci.subresourceRange.layerCount = 1u;
    vkCreateImageView(tc->dev, &ivci, NULL, &tc->iv);

    buf_create(tc, 16u * 16u * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &tc->rbuf);

    VkAttachmentDescription att;
    bs_mem_zero(NULL, &att, sizeof(att));
    att.format = VK_FORMAT_R8G8B8A8_UNORM; att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED; att.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkAttachmentReference aref = { 0u, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp;
    bs_mem_zero(NULL, &sp, sizeof(sp));
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = 1u; sp.pColorAttachments = &aref;
    VkSubpassDependency dep;
    bs_mem_zero(NULL, &dep, sizeof(dep));
    dep.srcSubpass = 0u; dep.dstSubpass = VK_SUBPASS_EXTERNAL;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    dep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo rpci;
    bs_mem_zero(NULL, &rpci, sizeof(rpci));
    rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 1u; rpci.pAttachments = &att;
    rpci.subpassCount = 1u; rpci.pSubpasses = &sp;
    rpci.dependencyCount = 1u; rpci.pDependencies = &dep;
    vkCreateRenderPass(tc->dev, &rpci, NULL, &tc->rp);

    VkFramebufferCreateInfo fbci;
    bs_mem_zero(NULL, &fbci, sizeof(fbci));
    fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fbci.renderPass = tc->rp; fbci.attachmentCount = 1u; fbci.pAttachments = &tc->iv;
    fbci.width = 16u; fbci.height = 16u; fbci.layers = 1u;
    vkCreateFramebuffer(tc->dev, &fbci, NULL, &tc->fb);

    VkPipelineLayoutCreateInfo plci;
    bs_mem_zero(NULL, &plci, sizeof(plci));
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    vkCreatePipelineLayout(tc->dev, &plci, NULL, &tc->pl);
    return 1;
}

static void ctx_destroy(test_ctx_t *tc) {
    if (!tc->dev) return;
    vkDeviceWaitIdle(tc->dev);
    if (tc->pl)    vkDestroyPipelineLayout(tc->dev, tc->pl, NULL);
    if (tc->fb)    vkDestroyFramebuffer(tc->dev, tc->fb, NULL);
    if (tc->rp)    vkDestroyRenderPass(tc->dev, tc->rp, NULL);
    buf_destroy(tc, &tc->rbuf);
    if (tc->iv)    vkDestroyImageView(tc->dev, tc->iv, NULL);
    if (tc->img)   vkDestroyImage(tc->dev, tc->img, NULL);
    if (tc->imem)  vkFreeMemory(tc->dev, tc->imem, NULL);
    if (tc->fence) vkDestroyFence(tc->dev, tc->fence, NULL);
    if (tc->pool)  vkDestroyCommandPool(tc->dev, tc->pool, NULL);
    vkDestroyDevice(tc->dev, NULL);
    tc->dev = VK_NULL_HANDLE;
}

static void run_vs_xfb_suite(val_state_t *st, const test_ctx_t *tc) {
    VkShaderModule vs_cap = make_mod(tc->dev, k_spv_xfb_vs_capture_vert, sizeof(k_spv_xfb_vs_capture_vert));
    VkShaderModule vs_rep = make_mod(tc->dev, k_spv_xfb_draw_replay_vert, sizeof(k_spv_xfb_draw_replay_vert));
    VkShaderModule fs_col = make_mod(tc->dev, k_spv_rob2_vtx_pull_frag, sizeof(k_spv_rob2_vtx_pull_frag));
    VkShaderModule fs_all = make_mod(tc->dev, k_spv_xfb_consume_all_frag, sizeof(k_spv_xfb_consume_all_frag));

    pipe_opts_t po_cap = { vs_cap, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, 1, VK_TRUE, 0, 0, 0u };
    pipe_opts_t po_rep = { vs_rep, VK_NULL_HANDLE, fs_col,         VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, 1, VK_FALSE, 0, 0, 0u };
    pipe_opts_t po_dyn = { vs_cap, VK_NULL_HANDLE, fs_all,         VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, 1, VK_FALSE, 1, 0, 0u };
    VkPipeline p_cap = build_pipe(tc, &po_cap);
    VkPipeline p_rep = build_pipe(tc, &po_rep);
    VkPipeline p_dyn = build_pipe(tc, &po_dyn);
    CHECK(st, p_cap && p_rep && p_dyn, "X2.0 built VS XFB, replay, and dynamic-discard pipelines");
    if (!p_cap || !p_rep || !p_dyn) goto cleanup_pipes;

    /* Source vertex buffer (9 verts = 3 triangles):
     *   tri 0 (verts 0..2): fullscreen RED
     *   tri 1 (verts 3..5): fullscreen GREEN
     *   tri 2 (verts 6..8): fullscreen YELLOW */
    gpu_buf_t vb, ib, indb, xfb0, xfb1, ctr0, ctr1, qdst;
    VkBufferUsageFlags xfb_u = VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT |
                               VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                               VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VkBufferUsageFlags ctr_u = VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT |
                               VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    buf_create(tc, 9u * sizeof(vtx_pc_t), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &vb);
    buf_create(tc, 16u, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, &ib);
    buf_create(tc, 64u, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, &indb);
    buf_create(tc, 512u, xfb_u, &xfb0);
    buf_create(tc, 512u, xfb_u, &xfb1);
    buf_create(tc, 64u, ctr_u, &ctr0);
    buf_create(tc, 64u, ctr_u, &ctr1);
    buf_create(tc, 64u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &qdst);

    static const vtx_pc_t kSrcVerts[9] = {
        { { -1.0f, -1.0f, 0.5f, 1.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
        { {  3.0f, -1.0f, 0.5f, 1.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
        { { -1.0f,  3.0f, 0.5f, 1.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
        { { -1.0f, -1.0f, 0.5f, 1.0f }, { 0.0f, 1.0f, 0.0f, 1.0f } },
        { {  3.0f, -1.0f, 0.5f, 1.0f }, { 0.0f, 1.0f, 0.0f, 1.0f } },
        { { -1.0f,  3.0f, 0.5f, 1.0f }, { 0.0f, 1.0f, 0.0f, 1.0f } },
        { { -1.0f, -1.0f, 0.5f, 1.0f }, { 1.0f, 1.0f, 0.0f, 1.0f } },
        { {  3.0f, -1.0f, 0.5f, 1.0f }, { 1.0f, 1.0f, 0.0f, 1.0f } },
        { { -1.0f,  3.0f, 0.5f, 1.0f }, { 1.0f, 1.0f, 0.0f, 1.0f } },
    };
    bs_mem_copy(NULL, vb.cpu, vb.size, kSrcVerts, sizeof(kSrcVerts));
    uint16_t idx[3] = { 5u, 4u, 3u };
    bs_mem_copy(NULL, ib.cpu, ib.size, idx, sizeof(idx));

    /* ---- X2: Multi-draw (direct + indexed) into 2 XFB buffers with different strides ---- */
    buf_fill_u32(&xfb0, 0xA5A5A5A5u);
    buf_fill_u32(&xfb1, 0xA5A5A5A5u);
    buf_fill_u32(&ctr0, 0x55555555u);
    buf_fill_u32(&ctr1, 0x55555555u);

    begin_cmd(tc);
    begin_rp(tc, 0.0f, 0.0f, 0.0f);
    vkCmdBindPipeline(tc->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p_cap);
    VkDeviceSize zoff = 0u;
    vkCmdBindVertexBuffers(tc->cmd, 0u, 1u, &vb.buf, &zoff);
    vkCmdBindIndexBuffer(tc->cmd, ib.buf, 0u, VK_INDEX_TYPE_UINT16);
    VkBuffer xbufs[2] = { xfb0.buf, xfb1.buf };
    VkDeviceSize xoffs[2] = { 0u, 0u };
    VkDeviceSize xszs[2]  = { VK_WHOLE_SIZE, VK_WHOLE_SIZE };
    VkBuffer cbufs[2] = { ctr0.buf, ctr1.buf };
    VkDeviceSize coffs[2] = { 0u, 0u };
    tc->p.bind_bufs(tc->cmd, 0u, 2u, xbufs, xoffs, xszs);
    tc->p.begin_xfb(tc->cmd, 0u, 0u, NULL, NULL);
    vkCmdDraw(tc->cmd, 3u, 1u, 0u, 2u);
    vkCmdDrawIndexed(tc->cmd, 3u, 1u, 0u, 0, 3u);
    tc->p.end_xfb(tc->cmd, 0u, 2u, cbufs, coffs);
    vkCmdEndRenderPass(tc->cmd);
    vkEndCommandBuffer(tc->cmd);
    submit_and_wait(tc);

    const vtx_pc_t *b0 = (const vtx_pc_t *)xfb0.cpu;
    const xfb_b1_vtx_t *b1 = (const xfb_b1_vtx_t *)xfb1.cpu;
    uint32_t c0 = ((const uint32_t *)ctr0.cpu)[0], c1 = ((const uint32_t *)ctr1.cpu)[0];
    int x2_ok = (c0 == 192u && c1 == 96u);
    const uint32_t kExpVid[6] = { 0u, 1u, 2u, 5u, 4u, 3u };
    const uint32_t kExpIid[6] = { 2u, 2u, 2u, 3u, 3u, 3u };
    for (uint32_t i = 0u; i < 6u; i++) {
        uint32_t vi = kExpVid[i];
        for (int k = 0; k < 4; k++) {
            if (!f_near(b0[i].pos[k], kSrcVerts[vi].pos[k]) || !f_near(b0[i].col[k], kSrcVerts[vi].col[k])) x2_ok = 0;
        }
        if (b1[i].meta[0] != vi + 100u || b1[i].meta[1] != kExpIid[i] + 200u ||
            !f_near(b1[i].tag, (float)vi * 2.5f + 1.0f)) {
            x2_ok = 0;
        }
    }
    uint32_t can0 = ((const uint32_t *)xfb0.cpu)[192u / 4u];
    uint32_t can1 = ((const uint32_t *)xfb1.cpu)[96u / 4u];
    CHECK(st, x2_ok && can0 == 0xA5A5A5A5u && can1 == 0xA5A5A5A5u,
          "X2a VS multi-draw (direct+indexed) 2-buf XFB c0=%u c1=%u can=(0x%x,0x%x)", c0, c1, can0, can1);

    /* ---- X2b: vkCmdDrawIndirect while XFB is active (64B tess-indirect path) ---- */
    VkDrawIndirectCommand dic = { 3u, 1u, 6u, 5u }; /* tri 2 (YELLOW), firstVertex=6, firstInstance=5 */
    bs_mem_copy(NULL, indb.cpu, indb.size, &dic, sizeof(dic));
    buf_fill_u32(&xfb0, 0xA5A5A5A5u);
    buf_fill_u32(&xfb1, 0xA5A5A5A5u);
    buf_fill_u32(&ctr0, 0u);
    buf_fill_u32(&ctr1, 0u);
    begin_cmd(tc);
    begin_rp(tc, 0.0f, 0.0f, 0.0f);
    vkCmdBindPipeline(tc->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p_cap);
    vkCmdBindVertexBuffers(tc->cmd, 0u, 1u, &vb.buf, &zoff);
    tc->p.bind_bufs(tc->cmd, 0u, 2u, xbufs, xoffs, xszs);
    tc->p.begin_xfb(tc->cmd, 0u, 0u, NULL, NULL);
    vkCmdDrawIndirect(tc->cmd, indb.buf, 0u, 1u, (uint32_t)sizeof(dic));
    tc->p.end_xfb(tc->cmd, 0u, 2u, cbufs, coffs);
    vkCmdEndRenderPass(tc->cmd);
    vkEndCommandBuffer(tc->cmd);
    submit_and_wait(tc);
    c0 = ((const uint32_t *)ctr0.cpu)[0];
    c1 = ((const uint32_t *)ctr1.cpu)[0];
    int x2b_ok = (c0 == 96u && c1 == 48u &&
                  f_near(b0[0].col[0], 1.0f) && f_near(b0[0].col[1], 1.0f) && f_near(b0[0].col[2], 0.0f) &&
                  b1[0].meta[0] == 106u && b1[0].meta[1] == 205u && b1[2].meta[0] == 108u);
    CHECK(st, x2b_ok, "X2b vkCmdDrawIndirect with XFB active c0=%u c1=%u meta0=(%u,%u)",
          c0, c1, b1[0].meta[0], b1[0].meta[1]);

    /* ---- X3: Pause & Resume via pCounterBuffers ---- */
    buf_fill_u32(&xfb0, 0xA5A5A5A5u);
    buf_fill_u32(&xfb1, 0xA5A5A5A5u);
    buf_fill_u32(&ctr0, 0u);
    buf_fill_u32(&ctr1, 0u);

    begin_cmd(tc);
    begin_rp(tc, 0.0f, 0.0f, 0.0f);
    vkCmdBindPipeline(tc->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p_cap);
    vkCmdBindVertexBuffers(tc->cmd, 0u, 1u, &vb.buf, &zoff);
    tc->p.bind_bufs(tc->cmd, 0u, 2u, xbufs, xoffs, xszs);
    tc->p.begin_xfb(tc->cmd, 0u, 0u, NULL, NULL);
    vkCmdDraw(tc->cmd, 3u, 1u, 0u, 0u);
    tc->p.end_xfb(tc->cmd, 0u, 2u, cbufs, coffs);
    vkCmdEndRenderPass(tc->cmd);

    VkMemoryBarrier mb;
    bs_mem_zero(NULL, &mb, sizeof(mb));
    mb.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT;
    mb.dstAccessMask = VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | VK_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ_BIT_EXT |
                       VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
    vkCmdPipelineBarrier(tc->cmd, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                         VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT |
                         VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, 0u, 1u, &mb, 0u, NULL, 0u, NULL);

    begin_rp(tc, 0.0f, 0.0f, 0.0f);
    vkCmdBindPipeline(tc->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p_cap);
    vkCmdBindVertexBuffers(tc->cmd, 0u, 1u, &vb.buf, &zoff);
    tc->p.bind_bufs(tc->cmd, 0u, 2u, xbufs, xoffs, xszs);
    tc->p.begin_xfb(tc->cmd, 0u, 2u, cbufs, coffs);
    vkCmdDraw(tc->cmd, 3u, 1u, 3u, 1u);
    tc->p.end_xfb(tc->cmd, 0u, 2u, cbufs, coffs);
    vkCmdEndRenderPass(tc->cmd);
    vkEndCommandBuffer(tc->cmd);
    submit_and_wait(tc);

    c0 = ((const uint32_t *)ctr0.cpu)[0];
    c1 = ((const uint32_t *)ctr1.cpu)[0];
    int x3_ok = (c0 == 192u && c1 == 96u &&
                 f_near(b0[0].col[0], 1.0f) && f_near(b0[0].col[1], 0.0f) &&
                 f_near(b0[3].col[0], 0.0f) && f_near(b0[3].col[1], 1.0f) &&
                 b1[0].meta[0] == 100u && b1[3].meta[0] == 103u && b1[3].meta[1] == 201u &&
                 ((const uint32_t *)xfb0.cpu)[192u / 4u] == 0xA5A5A5A5u);
    CHECK(st, x3_ok, "X3 pause/resume via pCounterBuffers c0=%u c1=%u v0.r=%.1f v3.g=%.1f",
          c0, c1, b0[0].col[0], b0[3].col[1]);

    /* ---- X6: vkCmdDrawIndirectByteCountEXT round-trip (uses X3's xfb0 + ctr0 = 192B: red tri + green tri) ---- */
    const uint32_t kCOffs[3] = { 0u, 96u, 256u };
    const uint8_t  kExp[3][4] = {
        { 0u, 255u, 0u, 255u },   /* counterOffset=0   -> 6 verts (red then green) -> GREEN */
        { 255u, 0u, 0u, 255u },   /* counterOffset=96  -> 3 verts (red only)       -> RED   */
        { 0u, 0u, 255u, 255u },   /* counterOffset=256 -> underflow -> 0 verts     -> BLUE  */
    };
    const char *kCNames[3] = { "off=0(green)", "off=96(red)", "off=256(underflow->blue)" };
    for (uint32_t ti = 0u; ti < 3u; ti++) {
        begin_cmd(tc);
        begin_rp(tc, 0.0f, 0.0f, 1.0f);
        vkCmdBindPipeline(tc->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p_rep);
        vkCmdBindVertexBuffers(tc->cmd, 0u, 1u, &xfb0.buf, &zoff);
        tc->p.draw_ind_bc(tc->cmd, 1u, 0u, ctr0.buf, 0u, kCOffs[ti], (uint32_t)sizeof(vtx_pc_t));
        vkCmdEndRenderPass(tc->cmd);
        copy_color_to_rbuf(tc);
        vkEndCommandBuffer(tc->cmd);
        submit_and_wait(tc);

        const uint8_t *px = &((const uint8_t *)tc->rbuf.cpu)[(8u * 16u + 8u) * 4u];
        CHECK(st, px_near(px, kExp[ti]), "X6.%u DrawIndirectByteCount %s got=(%u,%u,%u,%u)",
              ti, kCNames[ti], px[0], px[1], px[2], px[3]);
    }

    /* ---- X4: Overflow clamp (room for 1 tri while drawing 3 tris) + XFB Stream Query ---- */
    VkQueryPoolCreateInfo qpci;
    bs_mem_zero(NULL, &qpci, sizeof(qpci));
    qpci.sType      = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    qpci.queryType  = VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT;
    qpci.queryCount = 2u;
    VkQueryPool qp = VK_NULL_HANDLE;
    vkCreateQueryPool(tc->dev, &qpci, NULL, &qp);

    buf_fill_u32(&xfb0, 0xDEADBEEFu);
    buf_fill_u32(&xfb1, 0xDEADBEEFu);
    buf_fill_u32(&ctr0, 0u);
    buf_fill_u32(&ctr1, 0u);
    buf_fill_u32(&qdst, 0x77777777u);

    begin_cmd(tc);
    vkCmdResetQueryPool(tc->cmd, qp, 0u, 2u);
    begin_rp(tc, 0.0f, 0.0f, 0.0f);
    vkCmdBindPipeline(tc->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p_cap);
    vkCmdBindVertexBuffers(tc->cmd, 0u, 1u, &vb.buf, &zoff);
    VkDeviceSize ovf_szs[2] = { 96u, 48u }; /* Exact room for 1 triangle (3 verts) each! */
    tc->p.bind_bufs(tc->cmd, 0u, 2u, xbufs, xoffs, ovf_szs);
    tc->p.begin_qidx(tc->cmd, qp, 0u, 0u, 0u);
    tc->p.begin_xfb(tc->cmd, 0u, 0u, NULL, NULL);
    vkCmdDraw(tc->cmd, 9u, 1u, 0u, 0u); /* 3 triangles! */
    tc->p.end_xfb(tc->cmd, 0u, 2u, cbufs, coffs);
    tc->p.end_qidx(tc->cmd, qp, 0u, 0u);
    vkCmdEndRenderPass(tc->cmd);
    vkCmdCopyQueryPoolResults(tc->cmd, qp, 0u, 1u, qdst.buf, 0u, 24u,
                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    vkCmdCopyQueryPoolResults(tc->cmd, qp, 0u, 1u, qdst.buf, 32u, 8u, VK_QUERY_RESULT_WAIT_BIT);
    vkEndCommandBuffer(tc->cmd);
    submit_and_wait(tc);

    c0 = ((const uint32_t *)ctr0.cpu)[0];
    c1 = ((const uint32_t *)ctr1.cpu)[0];
    uint32_t ovf_can0 = ((const uint32_t *)xfb0.cpu)[96u / 4u];
    uint32_t ovf_can1 = ((const uint32_t *)xfb1.cpu)[48u / 4u];
    CHECK(st, c0 == 96u && c1 == 48u && ovf_can0 == 0xDEADBEEFu && ovf_can1 == 0xDEADBEEFu,
          "X4a overflow clamp c0=%u c1=%u canary=(0x%x,0x%x)", c0, c1, ovf_can0, ovf_can1);

    uint64_t qr64[3] = { 0ull, 0ull, 0ull };
    uint32_t qr32[2] = { 0u, 0u };
    VkResult r64 = vkGetQueryPoolResults(tc->dev, qp, 0u, 1u, sizeof(qr64), qr64, sizeof(qr64),
                                         VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    VkResult r32 = vkGetQueryPoolResults(tc->dev, qp, 0u, 1u, sizeof(qr32), qr32, sizeof(qr32),
                                         VK_QUERY_RESULT_WAIT_BIT);
    CHECK(st, r64 == VK_SUCCESS && qr64[0] == 1ull && qr64[1] == 3ull && qr64[2] == 1ull &&
              r32 == VK_SUCCESS && qr32[0] == 1u && qr32[1] == 3u,
          "X4b GetQueryPoolResults overflow 64=(%llu,%llu,avail=%llu) 32=(%u,%u)",
          (unsigned long long)qr64[0], (unsigned long long)qr64[1], (unsigned long long)qr64[2], qr32[0], qr32[1]);

    const uint64_t *cq64 = (const uint64_t *)qdst.cpu;
    const uint32_t *cq32 = (const uint32_t *)((const uint8_t *)qdst.cpu + 32u);
    CHECK(st, cq64[0] == 1ull && cq64[1] == 3ull && cq64[2] == 1ull && cq32[0] == 1u && cq32[1] == 3u,
          "X4c CmdCopyQueryPoolResults overflow 64=(%llu,%llu,avail=%llu) 32=(%u,%u)",
          (unsigned long long)cq64[0], (unsigned long long)cq64[1], (unsigned long long)cq64[2], cq32[0], cq32[1]);

    /* ---- X7: Dynamic VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE (TRUE & FALSE) + XFB Active ---- */
    const uint8_t kClearPx[4] = { 16u, 32u, 48u, 255u };
    const uint8_t kRedPx[4]   = { 255u, 0u, 0u, 255u };
    for (int disc = 1; disc >= 0; disc--) {
        buf_fill_u32(&xfb0, 0xA5A5A5A5u);
        buf_fill_u32(&ctr0, 0u);
        begin_cmd(tc);
        begin_rp(tc, 16.0f / 255.0f, 32.0f / 255.0f, 48.0f / 255.0f);
        vkCmdBindPipeline(tc->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p_dyn);
        vkCmdSetRasterizerDiscardEnable(tc->cmd, disc ? VK_TRUE : VK_FALSE);
        vkCmdBindVertexBuffers(tc->cmd, 0u, 1u, &vb.buf, &zoff);
        tc->p.bind_bufs(tc->cmd, 0u, 2u, xbufs, xoffs, xszs);
        tc->p.begin_xfb(tc->cmd, 0u, 0u, NULL, NULL);
        vkCmdDraw(tc->cmd, 3u, 1u, 0u, 0u);
        tc->p.end_xfb(tc->cmd, 0u, 2u, cbufs, coffs);
        vkCmdEndRenderPass(tc->cmd);
        copy_color_to_rbuf(tc);
        vkEndCommandBuffer(tc->cmd);
        submit_and_wait(tc);

        c0 = ((const uint32_t *)ctr0.cpu)[0];
        const uint8_t *dpx = &((const uint8_t *)tc->rbuf.cpu)[(8u * 16u + 8u) * 4u];
        CHECK(st, c0 == 96u && f_near(b0[0].col[0], 1.0f) && px_near(dpx, disc ? kClearPx : kRedPx),
              "X7%c dynamic rasterizerDiscardEnable=%s XFB c0=%u px=(%u,%u,%u,%u)",
              disc ? 'a' : 'b', disc ? "TRUE" : "FALSE", c0, dpx[0], dpx[1], dpx[2], dpx[3]);
    }

    vkDestroyQueryPool(tc->dev, qp, NULL);
    buf_destroy(tc, &qdst);
    buf_destroy(tc, &ctr1); buf_destroy(tc, &ctr0);
    buf_destroy(tc, &xfb1); buf_destroy(tc, &xfb0);
    buf_destroy(tc, &indb); buf_destroy(tc, &ib); buf_destroy(tc, &vb);
cleanup_pipes:
    if (p_dyn) vkDestroyPipeline(tc->dev, p_dyn, NULL);
    if (p_rep) vkDestroyPipeline(tc->dev, p_rep, NULL);
    if (p_cap) vkDestroyPipeline(tc->dev, p_cap, NULL);
    vkDestroyShaderModule(tc->dev, fs_all, NULL);
    vkDestroyShaderModule(tc->dev, fs_col, NULL);
    vkDestroyShaderModule(tc->dev, vs_rep, NULL);
    vkDestroyShaderModule(tc->dev, vs_cap, NULL);
}

static void run_gs_multistream_suite(val_state_t *st, const test_ctx_t *tc) {
    VkShaderModule vs_gs = make_mod(tc->dev, k_spv_xfb_gs_pass_vert, sizeof(k_spv_xfb_gs_pass_vert));
    VkShaderModule gs_ms = make_mod(tc->dev, k_spv_xfb_gs_multistream_geom, sizeof(k_spv_xfb_gs_multistream_geom));
    VkShaderModule fs_cl = make_mod(tc->dev, k_spv_rob2_vtx_pull_frag, sizeof(k_spv_rob2_vtx_pull_frag));

    pipe_opts_t po = { vs_gs, gs_ms, fs_cl, VK_PRIMITIVE_TOPOLOGY_POINT_LIST, 0, VK_FALSE, 0, 1, 1u };
    VkPipeline pipe = build_pipe(tc, &po);
    CHECK(st, pipe != VK_NULL_HANDLE, "X5.0 built GS multi-stream XFB pipeline (rasterizationStream=1)");
    if (!pipe) goto cleanup;

    VkBufferUsageFlags xfb_u = VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT |
                               VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VkBufferUsageFlags ctr_u = VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_COUNTER_BUFFER_BIT_EXT |
                               VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    gpu_buf_t xfb0, xfb1, ctr0, ctr1;
    buf_create(tc, 256u, xfb_u, &xfb0);
    buf_create(tc, 256u, xfb_u, &xfb1);
    buf_create(tc, 64u, ctr_u, &ctr0);
    buf_create(tc, 64u, ctr_u, &ctr1);
    buf_fill_u32(&xfb0, 0xA5A5A5A5u);
    buf_fill_u32(&xfb1, 0xA5A5A5A5u);
    buf_fill_u32(&ctr0, 0u);
    buf_fill_u32(&ctr1, 0u);

    VkQueryPoolCreateInfo qpci;
    bs_mem_zero(NULL, &qpci, sizeof(qpci));
    qpci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    qpci.queryType = VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT;
    qpci.queryCount = 2u;
    VkQueryPool qp = VK_NULL_HANDLE;
    vkCreateQueryPool(tc->dev, &qpci, NULL, &qp);

    begin_cmd(tc);
    vkCmdResetQueryPool(tc->cmd, qp, 0u, 2u);
    begin_rp(tc, 16.0f / 255.0f, 32.0f / 255.0f, 48.0f / 255.0f);
    vkCmdBindPipeline(tc->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    VkBuffer xbufs[2] = { xfb0.buf, xfb1.buf };
    VkDeviceSize xoffs[2] = { 0u, 0u };
    VkDeviceSize xszs[2]  = { VK_WHOLE_SIZE, VK_WHOLE_SIZE };
    VkBuffer cbufs[2] = { ctr0.buf, ctr1.buf };
    VkDeviceSize coffs[2] = { 0u, 0u };
    tc->p.bind_bufs(tc->cmd, 0u, 2u, xbufs, xoffs, xszs);
    tc->p.begin_qidx(tc->cmd, qp, 0u, 0u, 0u); /* stream 0 */
    tc->p.begin_qidx(tc->cmd, qp, 1u, 0u, 1u); /* stream 1 */
    tc->p.begin_xfb(tc->cmd, 0u, 0u, NULL, NULL);
    vkCmdDraw(tc->cmd, 1u, 1u, 0u, 0u);
    tc->p.end_xfb(tc->cmd, 0u, 2u, cbufs, coffs);
    tc->p.end_qidx(tc->cmd, qp, 0u, 0u);
    tc->p.end_qidx(tc->cmd, qp, 1u, 1u);
    vkCmdEndRenderPass(tc->cmd);
    copy_color_to_rbuf(tc);
    vkEndCommandBuffer(tc->cmd);
    submit_and_wait(tc);

    uint32_t c0 = ((const uint32_t *)ctr0.cpu)[0];
    uint32_t c1 = ((const uint32_t *)ctr1.cpu)[0];
    const float *s0 = (const float *)xfb0.cpu;
    const vtx_pc_t *s1 = (const vtx_pc_t *)xfb1.cpu;
    int s0_ok = (c0 == 96u);
    for (int t = 0; t < 2; t++) {
        for (int v = 0; v < 3; v++) {
            int idx = (t * 3 + v) * 4;
            if (!f_near(s0[idx + 0], 0.0f) || !f_near(s0[idx + 1], (float)t) ||
                !f_near(s0[idx + 2], (float)v) || !f_near(s0[idx + 3], 10.0f + (float)(t * 3 + v))) {
                s0_ok = 0;
            }
        }
    }
    int s1_ok = (c1 == 96u);
    const float kTriX[3] = { -1.0f, 3.0f, -1.0f };
    const float kTriY[3] = { -1.0f, -1.0f, 3.0f };
    for (int v = 0; v < 3; v++) {
        if (!f_near(s1[v].pos[0], kTriX[v]) || !f_near(s1[v].pos[1], kTriY[v]) ||
            !f_near(s1[v].col[0], 64.0f / 255.0f) || !f_near(s1[v].col[1], 192.0f / 255.0f) ||
            !f_near(s1[v].col[2], 128.0f / 255.0f)) {
            s1_ok = 0;
        }
    }
    CHECK(st, s0_ok && s1_ok, "X5a GS multi-stream XFB capture c0=%u (2 tris) c1=%u (1 tri)", c0, c1);

    uint64_t qs[2][2] = { { 0ull, 0ull }, { 0ull, 0ull } };
    VkResult qr = vkGetQueryPoolResults(tc->dev, qp, 0u, 2u, sizeof(qs), qs, sizeof(qs[0]),
                                        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    CHECK(st, qr == VK_SUCCESS && qs[0][0] == 2ull && qs[0][1] == 2ull &&
              qs[1][0] == 1ull && qs[1][1] == 1ull,
          "X5b per-stream XFB queries s0=(%llu,%llu) s1=(%llu,%llu)",
          (unsigned long long)qs[0][0], (unsigned long long)qs[0][1],
          (unsigned long long)qs[1][0], (unsigned long long)qs[1][1]);

    const uint8_t kTeal[4] = { 64u, 192u, 128u, 255u };
    const uint8_t *px = &((const uint8_t *)tc->rbuf.cpu)[(8u * 16u + 8u) * 4u];
    CHECK(st, px_near(px, kTeal), "X5c rasterizationStream=1 rasterized teal=(%u,%u,%u,%u)",
          px[0], px[1], px[2], px[3]);

    vkDestroyQueryPool(tc->dev, qp, NULL);
    buf_destroy(tc, &ctr1); buf_destroy(tc, &ctr0);
    buf_destroy(tc, &xfb1); buf_destroy(tc, &xfb0);
cleanup:
    if (pipe) vkDestroyPipeline(tc->dev, pipe, NULL);
    vkDestroyShaderModule(tc->dev, fs_cl, NULL);
    vkDestroyShaderModule(tc->dev, gs_ms, NULL);
    vkDestroyShaderModule(tc->dev, vs_gs, NULL);
}

int main(void) {
    val_state_t st;
    bs_mem_zero(NULL, &st, sizeof(st));
    char nib_dir[128];
    bs_mem_zero(NULL, nib_dir, sizeof(nib_dir));
    int has_nib = vk_icd_nibbler_gate_begin(nib_dir, "xfb_gpu");

    VkInstance inst = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT msg = VK_NULL_HANDLE;
    CHECK(&st, create_validated_instance(&st, &inst, &msg) == VK_SUCCESS && inst != VK_NULL_HANDLE,
          "X0 create validated VkInstance (VK_LAYER_KHRONOS_validation)");
    if (inst != VK_NULL_HANDLE) {
        uint32_t pd_cnt = 1u;
        VkPhysicalDevice pd = VK_NULL_HANDLE;
        VkResult r = vkEnumeratePhysicalDevices(inst, &pd_cnt, &pd);
        CHECK(&st, (r == VK_SUCCESS || r == VK_INCOMPLETE) && pd != VK_NULL_HANDLE,
              "X0 enumerate physical device");
        if (pd != VK_NULL_HANDLE) {
            test_ctx_t tc;
            if (ctx_init(&st, pd, &tc)) {
                run_vs_xfb_suite(&st, &tc);
                run_gs_multistream_suite(&st, &tc);
            }
            ctx_destroy(&tc);
        }
        destroy_validated_instance(inst, msg);
    }
    CHECK(&st, st.unexpected_errors == 0 && st.unexpected_warnings == 0,
          "X8 zero unexpected Khronos VUID errors (%d) and warnings (%d)",
          st.unexpected_errors, st.unexpected_warnings);
    if (has_nib && vk_icd_nibbler_gate_verify_and_clean(nib_dir, "BS_VK_XFB_GPU") != 0) {
        st.fails++;
    }
    printf("BS_VK_XFB_GPU: fails=%d\n", st.fails);
    return st.fails ? 1 : 0;
}
