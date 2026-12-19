/*
 * Blacksmith/wine/vk_icd/tests/test_bs_vk_dxvk_exts_gpu.c
 * Real-boundary Khronos Vulkan Loader + VK_LAYER_KHRONOS_validation +
 * MTL_DEBUG_LAYER=1 GPU regression suite for DXVK prerequisite extensions:
 *   - Kind 1: VK_EXT_depth_clip_enable (all 4 depthClamp/depthClip states)
 *   - Kind 2: VK_EXT_robustness2 (robustBufferAccess2 + nullDescriptor + Props2)
 */
#include <vulkan/vulkan.h>
#include "bs_bellows_mem_ops.h"
#include "shaders/dxvk_exts_spv.h"
#include "shaders/k1c_shaders_spv.h"
#include "shaders/logic_op_spv.h"
#include "vk_icd_nibbler_gate.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct val_state {
    int unexpected_errors;
    int unexpected_warnings;
    int fails;
} val_state_t;

#define CHECK(st, cond, fmt, ...) do {                                        \
    if (!(cond)) {                                                            \
        fprintf(stderr, "[FAIL] " fmt "\n", ##__VA_ARGS__);                   \
        (st)->fails++;                                                        \
    } else {                                                                  \
        printf("[PASS] " fmt "\n", ##__VA_ARGS__);                            \
    }                                                                         \
} while (0)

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
    app.pApplicationName   = "bs_vk_dxvk_exts_gpu";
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

static int px_near(const uint8_t got[4], const uint8_t exp[4]) {
    for (int i = 0; i < 4; i++) {
        int d = (int)got[i] - (int)exp[i];
        if (d < -1 || d > 1) return 0;
    }
    return 1;
}

typedef struct depth_clip_case {
    const char *name;
    VkBool32    depth_clamp;
    int         use_ext;
    VkBool32    depth_clip;
    int         expect_drawn;
} depth_clip_case_t;

static const depth_clip_case_t kDepthClipCases[] = {
    { "default_clip (clamp=0, no ext)",       VK_FALSE, 0, VK_FALSE, 0 },
    { "default_clamp (clamp=1, no ext)",      VK_TRUE,  0, VK_FALSE, 1 },
    { "ext_override_clip (clamp=1, clip=1)",  VK_TRUE,  1, VK_TRUE,  0 },
    { "ext_override_unclip (clamp=0, clip=0)",VK_FALSE, 1, VK_FALSE, 1 },
};

static VkPipeline build_depth_clip_pipe(VkDevice dev, VkRenderPass rp, VkPipelineLayout pl,
                                        VkShaderModule vs, VkShaderModule fs,
                                        const depth_clip_case_t *tc) {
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

    VkPipelineRasterizationDepthClipStateCreateInfoEXT dci;
    bs_mem_zero(NULL, &dci, sizeof(dci));
    dci.sType           = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT;
    dci.depthClipEnable = tc->depth_clip;

    VkPipelineRasterizationStateCreateInfo rs;
    bs_mem_zero(NULL, &rs, sizeof(rs));
    rs.sType            = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.pNext            = tc->use_ext ? &dci : NULL;
    rs.depthClampEnable = tc->depth_clamp;
    rs.polygonMode      = VK_POLYGON_MODE_FILL;
    rs.cullMode         = VK_CULL_MODE_NONE;
    rs.frontFace        = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth        = 1.0f;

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
    gpci.stageCount          = 2u;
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

static void run_depth_clip_tests(val_state_t *st, VkPhysicalDevice pd) {
    /* T1a: Extension enumeration advertises VK_EXT_depth_clip_enable v1 */
    uint32_t ext_cnt = 0u;
    CHECK(st, vkEnumerateDeviceExtensionProperties(pd, NULL, &ext_cnt, NULL) == VK_SUCCESS && ext_cnt > 0u,
          "T1a enumerate device extensions count=%u", ext_cnt);
    VkExtensionProperties *exts = (VkExtensionProperties *)bs_mem_host_calloc(NULL, ext_cnt, sizeof(*exts));
    int found_ext = 0;
    uint32_t ext_ver = 0u;
    if (exts && vkEnumerateDeviceExtensionProperties(pd, NULL, &ext_cnt, exts) == VK_SUCCESS) {
        for (uint32_t i = 0u; i < ext_cnt; i++) {
            if (strcmp(exts[i].extensionName, VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME) == 0) {
                found_ext = 1;
                ext_ver   = exts[i].specVersion;
                break;
            }
        }
    }
    bs_mem_host_free(NULL, exts);
    CHECK(st, found_ext && ext_ver == 1u,
          "T1b %s advertised specVersion=%u", VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME, ext_ver);

    /* T1c: vkGetPhysicalDeviceFeatures2 populates depthClipEnable == VK_TRUE */
    VkPhysicalDeviceDepthClipEnableFeaturesEXT dc_feat;
    bs_mem_zero(NULL, &dc_feat, sizeof(dc_feat));
    dc_feat.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT;
    VkPhysicalDeviceFeatures2 f2;
    bs_mem_zero(NULL, &f2, sizeof(f2));
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f2.pNext = &dc_feat;
    vkGetPhysicalDeviceFeatures2(pd, &f2);
    CHECK(st, dc_feat.depthClipEnable == VK_TRUE && f2.features.depthClamp == VK_TRUE,
          "T1c Features2 depthClipEnable=%u depthClamp=%u",
          (unsigned)dc_feat.depthClipEnable, (unsigned)f2.features.depthClamp);

    /* T1d: vkCreateDevice enabling VK_EXT_depth_clip_enable + depthClamp */
    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci;
    bs_mem_zero(NULL, &qci, sizeof(qci));
    qci.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = 0u;
    qci.queueCount       = 1u;
    qci.pQueuePriorities = &qprio;

    VkPhysicalDeviceDepthClipEnableFeaturesEXT req_dc;
    bs_mem_zero(NULL, &req_dc, sizeof(req_dc));
    req_dc.sType           = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT;
    req_dc.depthClipEnable = VK_TRUE;

    VkPhysicalDeviceFeatures2 req_f2;
    bs_mem_zero(NULL, &req_f2, sizeof(req_f2));
    req_f2.sType               = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    req_f2.pNext               = &req_dc;
    req_f2.features.depthClamp = VK_TRUE;

    const char *dev_exts[] = { VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME };
    VkDeviceCreateInfo dci;
    bs_mem_zero(NULL, &dci, sizeof(dci));
    dci.sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext                   = &req_f2;
    dci.queueCreateInfoCount    = 1u;
    dci.pQueueCreateInfos       = &qci;
    dci.enabledExtensionCount   = 1u;
    dci.ppEnabledExtensionNames = dev_exts;

    VkDevice dev = VK_NULL_HANDLE;
    CHECK(st, vkCreateDevice(pd, &dci, NULL, &dev) == VK_SUCCESS && dev != VK_NULL_HANDLE,
          "T1d vkCreateDevice with VK_EXT_depth_clip_enable");
    if (!dev) return;

    VkQueue q = VK_NULL_HANDLE;
    vkGetDeviceQueue(dev, 0u, 0u, &q);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);

    /* Create 16x16 RGBA8 color target + host-visible readback buffer */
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
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkImage img = VK_NULL_HANDLE;
    VkMemoryRequirements imr;
    vkCreateImage(dev, &ici, NULL, &img);
    vkGetImageMemoryRequirements(dev, img, &imr);
    VkMemoryAllocateInfo imai;
    bs_mem_zero(NULL, &imai, sizeof(imai));
    imai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    imai.allocationSize  = imr.size;
    imai.memoryTypeIndex = find_mem_type(&mp, imr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory imem = VK_NULL_HANDLE;
    vkAllocateMemory(dev, &imai, NULL, &imem);
    vkBindImageMemory(dev, img, imem, 0u);

    VkImageViewCreateInfo ivci;
    bs_mem_zero(NULL, &ivci, sizeof(ivci));
    ivci.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image                           = img;
    ivci.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format                          = VK_FORMAT_R8G8B8A8_UNORM;
    ivci.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.levelCount     = 1u;
    ivci.subresourceRange.layerCount     = 1u;
    VkImageView iv = VK_NULL_HANDLE;
    vkCreateImageView(dev, &ivci, NULL, &iv);

    VkBufferCreateInfo bci;
    bs_mem_zero(NULL, &bci, sizeof(bci));
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size  = 16u * 16u * 4u;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer rbuf = VK_NULL_HANDLE;
    VkMemoryRequirements bmr;
    vkCreateBuffer(dev, &bci, NULL, &rbuf);
    vkGetBufferMemoryRequirements(dev, rbuf, &bmr);
    VkMemoryAllocateInfo bmai;
    bs_mem_zero(NULL, &bmai, sizeof(bmai));
    bmai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    bmai.allocationSize  = bmr.size;
    bmai.memoryTypeIndex = find_mem_type(&mp, bmr.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkDeviceMemory bmem = VK_NULL_HANDLE;
    vkAllocateMemory(dev, &bmai, NULL, &bmem);
    vkBindBufferMemory(dev, rbuf, bmem, 0u);

    VkAttachmentDescription att;
    bs_mem_zero(NULL, &att, sizeof(att));
    att.format         = VK_FORMAT_R8G8B8A8_UNORM;
    att.samples        = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout  = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout    = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

    VkAttachmentReference aref = { 0u, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp;
    bs_mem_zero(NULL, &sp, sizeof(sp));
    sp.pipelineBindPoint    = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = 1u;
    sp.pColorAttachments    = &aref;

    VkSubpassDependency dep;
    bs_mem_zero(NULL, &dep, sizeof(dep));
    dep.srcSubpass    = 0u;
    dep.dstSubpass    = VK_SUBPASS_EXTERNAL;
    dep.srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstStageMask  = VK_PIPELINE_STAGE_TRANSFER_BIT;
    dep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;

    VkRenderPassCreateInfo rpci;
    bs_mem_zero(NULL, &rpci, sizeof(rpci));
    rpci.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 1u;
    rpci.pAttachments    = &att;
    rpci.subpassCount    = 1u;
    rpci.pSubpasses      = &sp;
    rpci.dependencyCount = 1u;
    rpci.pDependencies   = &dep;
    VkRenderPass rp = VK_NULL_HANDLE;
    vkCreateRenderPass(dev, &rpci, NULL, &rp);

    VkFramebufferCreateInfo fbci;
    bs_mem_zero(NULL, &fbci, sizeof(fbci));
    fbci.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fbci.renderPass      = rp;
    fbci.attachmentCount = 1u;
    fbci.pAttachments    = &iv;
    fbci.width           = 16u;
    fbci.height          = 16u;
    fbci.layers          = 1u;
    VkFramebuffer fb = VK_NULL_HANDLE;
    vkCreateFramebuffer(dev, &fbci, NULL, &fb);

    VkPipelineLayoutCreateInfo plci;
    bs_mem_zero(NULL, &plci, sizeof(plci));
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    vkCreatePipelineLayout(dev, &plci, NULL, &pl);

    VkShaderModuleCreateInfo vsci = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = sizeof(k_spv_depth_clip_z15_vert),
        .pCode = k_spv_depth_clip_z15_vert
    };
    VkShaderModuleCreateInfo fsci = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = sizeof(k_spv_tri_frag),
        .pCode = k_spv_tri_frag
    };
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    vkCreateShaderModule(dev, &vsci, NULL, &vs);
    vkCreateShaderModule(dev, &fsci, NULL, &fs);

    VkCommandPoolCreateInfo cpci;
    bs_mem_zero(NULL, &cpci, sizeof(cpci));
    cpci.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = 0u;
    VkCommandPool pool = VK_NULL_HANDLE;
    vkCreateCommandPool(dev, &cpci, NULL, &pool);

    VkCommandBufferAllocateInfo cbai;
    bs_mem_zero(NULL, &cbai, sizeof(cbai));
    cbai.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool        = pool;
    cbai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1u;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(dev, &cbai, &cmd);

    VkFenceCreateInfo fci;
    bs_mem_zero(NULL, &fci, sizeof(fci));
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence = VK_NULL_HANDLE;
    vkCreateFence(dev, &fci, NULL, &fence);

    /* T2: Execute all 4 (depthClampEnable, depthClipEnable) GPU draw states */
    const uint8_t kClearPx[4] = { 16u, 32u, 48u, 255u };
    const uint8_t kTriPx[4]   = { 64u, 128u, 192u, 255u };
    const size_t ncases = sizeof(kDepthClipCases) / sizeof(kDepthClipCases[0]);
    for (size_t ci = 0u; ci < ncases; ci++) {
        const depth_clip_case_t *tc = &kDepthClipCases[ci];
        VkPipeline pipe = build_depth_clip_pipe(dev, rp, pl, vs, fs, tc);
        CHECK(st, pipe != VK_NULL_HANDLE, "T2.%zu build pipeline: %s", ci, tc->name);
        if (!pipe) continue;

        VkCommandBufferBeginInfo bi;
        bs_mem_zero(NULL, &bi, sizeof(bi));
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cmd, &bi);

        VkClearValue clr;
        clr.color.float32[0] = 16.0f / 255.0f;
        clr.color.float32[1] = 32.0f / 255.0f;
        clr.color.float32[2] = 48.0f / 255.0f;
        clr.color.float32[3] = 1.0f;
        VkRenderPassBeginInfo rpbi;
        bs_mem_zero(NULL, &rpbi, sizeof(rpbi));
        rpbi.sType             = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass        = rp;
        rpbi.framebuffer       = fb;
        rpbi.renderArea.extent = (VkExtent2D){ 16u, 16u };
        rpbi.clearValueCount   = 1u;
        rpbi.pClearValues      = &clr;
        vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        vkCmdDraw(cmd, 3u, 1u, 0u, 0u);
        vkCmdEndRenderPass(cmd);

        VkBufferImageCopy bic;
        bs_mem_zero(NULL, &bic, sizeof(bic));
        bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        bic.imageSubresource.layerCount = 1u;
        bic.imageExtent                 = (VkExtent3D){ 16u, 16u, 1u };
        vkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rbuf, 1u, &bic);
        vkEndCommandBuffer(cmd);

        VkSubmitInfo si;
        bs_mem_zero(NULL, &si, sizeof(si));
        si.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1u;
        si.pCommandBuffers    = &cmd;
        vkQueueSubmit(q, 1u, &si, fence);
        vkWaitForFences(dev, 1u, &fence, VK_TRUE, 5000000000ull);
        vkResetFences(dev, 1u, &fence);

        uint8_t *mapped = NULL;
        vkMapMemory(dev, bmem, 0u, 16u * 16u * 4u, 0u, (void **)&mapped);
        const uint8_t *px = mapped ? &mapped[(8u * 16u + 8u) * 4u] : kClearPx;
        const uint8_t *exp = tc->expect_drawn ? kTriPx : kClearPx;
        CHECK(st, mapped != NULL && px_near(px, exp),
              "T2.%zu GPU pixel %s got=(%u,%u,%u,%u) exp=(%u,%u,%u,%u)",
              ci, tc->name, px[0], px[1], px[2], px[3], exp[0], exp[1], exp[2], exp[3]);
        if (mapped) vkUnmapMemory(dev, bmem);

        vkDestroyPipeline(dev, pipe, NULL);
        vkResetCommandPool(dev, pool, 0u);
    }

    vkDeviceWaitIdle(dev);
    vkDestroyFence(dev, fence, NULL);
    vkDestroyCommandPool(dev, pool, NULL);
    vkDestroyShaderModule(dev, fs, NULL);
    vkDestroyShaderModule(dev, vs, NULL);
    vkDestroyPipelineLayout(dev, pl, NULL);
    vkDestroyFramebuffer(dev, fb, NULL);
    vkDestroyRenderPass(dev, rp, NULL);
    vkDestroyBuffer(dev, rbuf, NULL);
    vkFreeMemory(dev, bmem, NULL);
    vkDestroyImageView(dev, iv, NULL);
    vkDestroyImage(dev, img, NULL);
    vkFreeMemory(dev, imem, NULL);
    vkDestroyDevice(dev, NULL);
}

static int create_host_buf(VkDevice dev, const VkPhysicalDeviceMemoryProperties *mp,
                           VkDeviceSize sz, VkBufferUsageFlags usage,
                           VkBuffer *out_buf, VkDeviceMemory *out_mem) {
    VkBufferCreateInfo bci;
    bs_mem_zero(NULL, &bci, sizeof(bci));
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size  = sz;
    bci.usage = usage;
    if (vkCreateBuffer(dev, &bci, NULL, out_buf) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev, *out_buf, &mr);
    VkMemoryAllocateInfo mai;
    bs_mem_zero(NULL, &mai, sizeof(mai));
    mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize  = mr.size;
    mai.memoryTypeIndex = find_mem_type(mp, mr.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(dev, &mai, NULL, out_mem) != VK_SUCCESS) return 0;
    return vkBindBufferMemory(dev, *out_buf, *out_mem, 0u) == VK_SUCCESS;
}

static void run_robustness2_neg_feat_test(val_state_t *st) {
    /* Unvalidated instance verifies our ICD itself rejects unsupported sparseImageFloat32AtomicAdd=VK_TRUE. */
    VkApplicationInfo app;
    bs_mem_zero(NULL, &app, sizeof(app));
    app.sType      = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_4;
    VkInstanceCreateInfo ici;
    bs_mem_zero(NULL, &ici, sizeof(ici));
    ici.sType            = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    VkInstance inst = VK_NULL_HANDLE;
    if (vkCreateInstance(&ici, NULL, &inst) != VK_SUCCESS || !inst) {
        CHECK(st, 0, "R0 create unvalidated instance for negative feature check");
        return;
    }
    uint32_t pd_cnt = 1u;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    vkEnumeratePhysicalDevices(inst, &pd_cnt, &pd);
    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci;
    bs_mem_zero(NULL, &qci, sizeof(qci));
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueCount = 1u; qci.pQueuePriorities = &qprio;
    VkPhysicalDeviceShaderAtomicFloatFeaturesEXT bad_af;
    bs_mem_zero(NULL, &bad_af, sizeof(bad_af));
    bad_af.sType                       = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT;
    bad_af.sparseImageFloat32AtomicAdd = VK_TRUE;
    const char *exts[] = { VK_EXT_SHADER_ATOMIC_FLOAT_EXTENSION_NAME };
    VkDeviceCreateInfo dci;
    bs_mem_zero(NULL, &dci, sizeof(dci));
    dci.sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext                   = &bad_af;
    dci.queueCreateInfoCount    = 1u;
    dci.pQueueCreateInfos       = &qci;
    dci.enabledExtensionCount   = 1u;
    dci.ppEnabledExtensionNames = exts;
    VkDevice bad_dev = VK_NULL_HANDLE;
    VkResult rc = pd ? vkCreateDevice(pd, &dci, NULL, &bad_dev) : VK_ERROR_INITIALIZATION_FAILED;
    if (bad_dev) vkDestroyDevice(bad_dev, NULL);
    CHECK(st, rc == VK_ERROR_FEATURE_NOT_PRESENT && bad_dev == VK_NULL_HANDLE,
          "R1d negative unsupported sparseImageFloat32AtomicAdd=VK_TRUE rejected rc=%d", (int)rc);
    vkDestroyInstance(inst, NULL);
}

static void run_rob2_compute_checks(val_state_t *st, VkDevice dev, VkQueue q,
                                    const VkPhysicalDeviceMemoryProperties *mp,
                                    VkCommandPool pool, VkCommandBuffer cmd, VkFence fence) {
    VkDescriptorSetLayoutBinding binds[7];
    bs_mem_zero(NULL, binds, sizeof(binds));
    const VkDescriptorType kTypes[7] = {
        VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
        VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,
        VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
    };
    for (uint32_t i = 0u; i < 7u; i++) {
        binds[i].binding         = i;
        binds[i].descriptorType  = kTypes[i];
        binds[i].descriptorCount = 1u;
        binds[i].stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo dslci;
    bs_mem_zero(NULL, &dslci, sizeof(dslci));
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = 7u; dslci.pBindings = binds;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    vkCreateDescriptorSetLayout(dev, &dslci, NULL, &dsl);

    VkPipelineLayoutCreateInfo plci;
    bs_mem_zero(NULL, &plci, sizeof(plci));
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 1u; plci.pSetLayouts = &dsl;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    vkCreatePipelineLayout(dev, &plci, NULL, &pl);

    VkShaderModuleCreateInfo smci = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = sizeof(k_spv_rob2_compute_comp),
        .pCode = k_spv_rob2_compute_comp
    };
    VkShaderModule cs = VK_NULL_HANDLE;
    vkCreateShaderModule(dev, &smci, NULL, &cs);

    VkComputePipelineCreateInfo cpci;
    bs_mem_zero(NULL, &cpci, sizeof(cpci));
    cpci.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpci.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = cs;
    cpci.stage.pName  = "main";
    cpci.layout       = pl;
    VkPipeline pipe = VK_NULL_HANDLE;
    CHECK(st, vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1u, &cpci, NULL, &pipe) == VK_SUCCESS && pipe,
          "R2a create compute pipeline with robustBufferAccess2 + nullDescriptor");

    VkSamplerCreateInfo sci;
    bs_mem_zero(NULL, &sci, sizeof(sci));
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter = VK_FILTER_NEAREST; sci.minFilter = VK_FILTER_NEAREST;
    VkSampler smp = VK_NULL_HANDLE;
    vkCreateSampler(dev, &sci, NULL, &smp);

    VkBuffer ubo_buf = VK_NULL_HANDLE, ssbo_buf = VK_NULL_HANDLE, out_buf = VK_NULL_HANDLE;
    VkDeviceMemory ubo_mem = VK_NULL_HANDLE, ssbo_mem = VK_NULL_HANDLE, out_mem = VK_NULL_HANDLE;
    create_host_buf(dev, mp, 128u, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &ubo_buf, &ubo_mem);
    create_host_buf(dev, mp, 128u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &ssbo_buf, &ssbo_mem);
    create_host_buf(dev, mp, 128u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &out_buf, &out_mem);

    uint32_t *um = NULL, *sm = NULL, *om = NULL;
    vkMapMemory(dev, ubo_mem, 0u, 128u, 0u, (void **)&um);
    vkMapMemory(dev, ssbo_mem, 0u, 128u, 0u, (void **)&sm);
    vkMapMemory(dev, out_mem, 0u, 128u, 0u, (void **)&om);
    for (uint32_t i = 0u; i < 32u; i++) { um[i] = 0xA5A5A5A5u; sm[i] = 0xA5A5A5A5u; om[i] = 0xCCCCCCCCu; }
    um[0] = 0x11223344u;
    sm[0] = 0x55667788u;

    VkDescriptorPoolSize psizes[6] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2u },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4u },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2u },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2u },
        { VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 2u },
        { VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 2u },
    };
    VkDescriptorPoolCreateInfo dpci;
    bs_mem_zero(NULL, &dpci, sizeof(dpci));
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = 2u; dpci.poolSizeCount = 6u; dpci.pPoolSizes = psizes;
    VkDescriptorPool dpool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(dev, &dpci, NULL, &dpool);

    VkDescriptorSetLayout dsls[2] = { dsl, dsl };
    VkDescriptorSet ds[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
    VkDescriptorSetAllocateInfo dsai;
    bs_mem_zero(NULL, &dsai, sizeof(dsai));
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = dpool; dsai.descriptorSetCount = 2u; dsai.pSetLayouts = dsls;
    vkAllocateDescriptorSets(dev, &dsai, ds);

    VkDescriptorBufferInfo b_ubo_real  = { ubo_buf,  0u, 16u };
    VkDescriptorBufferInfo b_ssbo_real = { ssbo_buf, 0u, 16u };
    VkDescriptorBufferInfo b_null      = { VK_NULL_HANDLE, 0u, VK_WHOLE_SIZE };
    VkDescriptorBufferInfo b_out       = { out_buf,  0u, 128u };
    VkDescriptorImageInfo  i_null_cis  = { smp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkDescriptorImageInfo  i_null_si   = { VK_NULL_HANDLE, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL };
    VkBufferView           bv_null     = VK_NULL_HANDLE;

    /* ds[0]: real 16B UBO/SSBO (OOB robustness2) + null textures/texel-buffers */
    /* ds[1]: ALL null UBO/SSBO/textures/texel-buffers */
    for (uint32_t si_idx = 0u; si_idx < 2u; si_idx++) {
        VkWriteDescriptorSet ws[7];
        bs_mem_zero(NULL, ws, sizeof(ws));
        for (uint32_t bi = 0u; bi < 7u; bi++) {
            ws[bi].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            ws[bi].dstSet          = ds[si_idx];
            ws[bi].dstBinding      = bi;
            ws[bi].descriptorCount = 1u;
            ws[bi].descriptorType  = kTypes[bi];
        }
        ws[0].pBufferInfo      = (si_idx == 0u) ? &b_ubo_real  : &b_null;
        ws[1].pBufferInfo      = (si_idx == 0u) ? &b_ssbo_real : &b_null;
        ws[2].pImageInfo       = &i_null_cis;
        ws[3].pImageInfo       = &i_null_si;
        ws[4].pTexelBufferView = &bv_null;
        ws[5].pTexelBufferView = &bv_null;
        ws[6].pBufferInfo      = &b_out;
        vkUpdateDescriptorSets(dev, 7u, ws, 0u, NULL);
    }

    /* Pass 1: OOB UBO/SSBO + null textures/texel-buffers */
    /* Pass 2 & 3: null UBO/SSBO (twice to prove null SSBO write did not poison shared guard_buf) */
    for (uint32_t pass = 0u; pass < 3u; pass++) {
        for (uint32_t i = 0u; i < 32u; i++) om[i] = 0xCCCCCCCCu;
        VkCommandBufferBeginInfo bi;
        bs_mem_zero(NULL, &bi, sizeof(bi));
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cmd, &bi);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        VkDescriptorSet bind_ds = (pass == 0u) ? ds[0] : ds[1];
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0u, 1u, &bind_ds, 0u, NULL);
        vkCmdDispatch(cmd, 1u, 1u, 1u);
        vkEndCommandBuffer(cmd);

        VkSubmitInfo sub;
        bs_mem_zero(NULL, &sub, sizeof(sub));
        sub.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        sub.commandBufferCount = 1u; sub.pCommandBuffers = &cmd;
        vkQueueSubmit(q, 1u, &sub, fence);
        vkWaitForFences(dev, 1u, &fence, VK_TRUE, 5000000000ull);
        vkResetFences(dev, 1u, &fence);
        vkResetCommandPool(dev, pool, 0u);

        if (pass == 0u) {
            CHECK(st, om[0] == 0x11223344u && om[1] == 0u,
                  "R2b UBO in-bounds=0x%x OOB=0x%x (exp 0x11223344, 0)", om[0], om[1]);
            CHECK(st, om[2] == 4u && om[3] == 0x55667788u && om[4] == 0u && om[5] == 0u,
                  "R2c SSBO len=%u in=0x%x OOB_rd=0x%x OOB_atom=0x%x", om[2], om[3], om[4], om[5]);
            CHECK(st, sm[16] == 0xA5A5A5A5u && sm[17] == 0xA5A5A5A5u,
                  "R2d SSBO OOB write/atomic discarded (sentinel[16]=0x%x [17]=0x%x)", sm[16], sm[17]);
            CHECK(st, om[7] == 0u && om[8] == 0u && om[9] == 0u && om[10] == 0u,
                  "R2e null sampled2D sample=0x%x fetch=0x%x size=(%u,%u)", om[7], om[8], om[9], om[10]);
            CHECK(st, om[11] == 0u && om[12] == 0u && om[13] == 0u,
                  "R2f null storage2D read=0x%x size=(%u,%u) + write discarded", om[11], om[12], om[13]);
            CHECK(st, om[14] == 0u && om[15] == 0u && om[16] == 0u && om[17] == 0u,
                  "R2g null texelBufs utb=(0x%x,sz=%u) stb=(0x%x,sz=%u)", om[14], om[15], om[16], om[17]);
        } else if (pass == 1u) {
            CHECK(st, om[0] == 0u && om[1] == 0u && om[2] == 0u && om[3] == 0u && om[4] == 0u && om[6] == 0u,
                  "R2h null UBO/SSBO reads=0 len=%u atom=%u", om[2], om[6]);
        } else {
            CHECK(st, om[0] == 0u && om[3] == 0u,
                  "R2i guard_buf unpoisoned after null SSBO write (ubo0=0x%x ssbo0=0x%x)", om[0], om[3]);
        }
    }

    vkUnmapMemory(dev, out_mem);
    vkUnmapMemory(dev, ssbo_mem);
    vkUnmapMemory(dev, ubo_mem);
    vkDestroyDescriptorPool(dev, dpool, NULL);
    vkDestroyBuffer(dev, out_buf, NULL);  vkFreeMemory(dev, out_mem, NULL);
    vkDestroyBuffer(dev, ssbo_buf, NULL); vkFreeMemory(dev, ssbo_mem, NULL);
    vkDestroyBuffer(dev, ubo_buf, NULL);  vkFreeMemory(dev, ubo_mem, NULL);
    vkDestroySampler(dev, smp, NULL);
    vkDestroyPipeline(dev, pipe, NULL);
    vkDestroyShaderModule(dev, cs, NULL);
    vkDestroyPipelineLayout(dev, pl, NULL);
    vkDestroyDescriptorSetLayout(dev, dsl, NULL);
}

static void run_rob2_vtx_ib_checks(val_state_t *st, VkDevice dev, VkQueue q,
                                   const VkPhysicalDeviceMemoryProperties *mp,
                                   VkCommandPool pool, VkCommandBuffer cmd, VkFence fence) {
    VkImageCreateInfo ici;
    bs_mem_zero(NULL, &ici, sizeof(ici));
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D; ici.format = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent = (VkExtent3D){ 16u, 16u, 1u };
    ici.mipLevels = 1u; ici.arrayLayers = 1u; ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage img = VK_NULL_HANDLE;
    vkCreateImage(dev, &ici, NULL, &img);
    VkMemoryRequirements imr;
    vkGetImageMemoryRequirements(dev, img, &imr);
    VkMemoryAllocateInfo imai;
    bs_mem_zero(NULL, &imai, sizeof(imai));
    imai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    imai.allocationSize = imr.size;
    imai.memoryTypeIndex = find_mem_type(mp, imr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory imem = VK_NULL_HANDLE;
    vkAllocateMemory(dev, &imai, NULL, &imem);
    vkBindImageMemory(dev, img, imem, 0u);

    VkImageViewCreateInfo ivci;
    bs_mem_zero(NULL, &ivci, sizeof(ivci));
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = img; ivci.viewType = VK_IMAGE_VIEW_TYPE_2D; ivci.format = VK_FORMAT_R8G8B8A8_UNORM;
    ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.levelCount = 1u; ivci.subresourceRange.layerCount = 1u;
    VkImageView iv = VK_NULL_HANDLE;
    vkCreateImageView(dev, &ivci, NULL, &iv);

    VkBuffer rbuf = VK_NULL_HANDLE, vb_real = VK_NULL_HANDLE, vb_small = VK_NULL_HANDLE, ib_real = VK_NULL_HANDLE;
    VkDeviceMemory rmem = VK_NULL_HANDLE, vb_rmem = VK_NULL_HANDLE, vb_smem = VK_NULL_HANDLE, ib_rmem = VK_NULL_HANDLE;
    create_host_buf(dev, mp, 16u * 16u * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rbuf, &rmem);
    create_host_buf(dev, mp, 48u, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &vb_real, &vb_rmem);
    create_host_buf(dev, mp, 16u, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &vb_small, &vb_smem);
    create_host_buf(dev, mp, 16u, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, &ib_real, &ib_rmem);

    float *vrm = NULL, *vsm = NULL;
    uint16_t *ibm = NULL;
    vkMapMemory(dev, vb_rmem, 0u, 48u, 0u, (void **)&vrm);
    for (int i = 0; i < 3; i++) {
        vrm[i * 4 + 0] = 64.0f / 255.0f; vrm[i * 4 + 1] = 128.0f / 255.0f;
        vrm[i * 4 + 2] = 192.0f / 255.0f; vrm[i * 4 + 3] = 1.0f;
    }
    vkUnmapMemory(dev, vb_rmem);
    vkMapMemory(dev, vb_smem, 0u, 16u, 0u, (void **)&vsm);
    vsm[0] = 1.0f; vsm[1] = 0.0f; vsm[2] = 0.0f; vsm[3] = 1.0f;
    vkUnmapMemory(dev, vb_smem);
    vkMapMemory(dev, ib_rmem, 0u, 16u, 0u, (void **)&ibm);
    ibm[0] = 0u; ibm[1] = 1u; ibm[2] = 2u;
    vkUnmapMemory(dev, ib_rmem);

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
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT; dep.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    dep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; dep.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo rpci;
    bs_mem_zero(NULL, &rpci, sizeof(rpci));
    rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 1u; rpci.pAttachments = &att;
    rpci.subpassCount = 1u; rpci.pSubpasses = &sp;
    rpci.dependencyCount = 1u; rpci.pDependencies = &dep;
    VkRenderPass rp = VK_NULL_HANDLE;
    vkCreateRenderPass(dev, &rpci, NULL, &rp);

    VkFramebufferCreateInfo fbci;
    bs_mem_zero(NULL, &fbci, sizeof(fbci));
    fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fbci.renderPass = rp; fbci.attachmentCount = 1u; fbci.pAttachments = &iv;
    fbci.width = 16u; fbci.height = 16u; fbci.layers = 1u;
    VkFramebuffer fb = VK_NULL_HANDLE;
    vkCreateFramebuffer(dev, &fbci, NULL, &fb);

    VkPipelineLayoutCreateInfo plci;
    bs_mem_zero(NULL, &plci, sizeof(plci));
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    vkCreatePipelineLayout(dev, &plci, NULL, &pl);

    VkShaderModuleCreateInfo vsci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(k_spv_rob2_vtx_pull_vert), .pCode = k_spv_rob2_vtx_pull_vert };
    VkShaderModuleCreateInfo fsci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof(k_spv_rob2_vtx_pull_frag), .pCode = k_spv_rob2_vtx_pull_frag };
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    vkCreateShaderModule(dev, &vsci, NULL, &vs);
    vkCreateShaderModule(dev, &fsci, NULL, &fs);

    VkPipelineShaderStageCreateInfo stages[2];
    bs_mem_zero(NULL, stages, sizeof(stages));
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT; stages[0].module = vs; stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; stages[1].module = fs; stages[1].pName = "main";
    VkVertexInputBindingDescription vbd = { 0u, 16u, VK_VERTEX_INPUT_RATE_VERTEX };
    VkVertexInputAttributeDescription vad = { 0u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, 0u };
    VkPipelineVertexInputStateCreateInfo vi;
    bs_mem_zero(NULL, &vi, sizeof(vi));
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vi.vertexBindingDescriptionCount = 1u; vi.pVertexBindingDescriptions = &vbd;
    vi.vertexAttributeDescriptionCount = 1u; vi.pVertexAttributeDescriptions = &vad;
    VkPipelineInputAssemblyStateCreateInfo ia;
    bs_mem_zero(NULL, &ia, sizeof(ia));
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO; ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport vp = { 0.0f, 0.0f, 16.0f, 16.0f, 0.0f, 1.0f };
    VkRect2D sc   = { { 0, 0 }, { 16u, 16u } };
    VkPipelineViewportStateCreateInfo vps;
    bs_mem_zero(NULL, &vps, sizeof(vps));
    vps.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vps.viewportCount = 1u; vps.pViewports = &vp; vps.scissorCount = 1u; vps.pScissors = &sc;
    VkPipelineRasterizationStateCreateInfo rs;
    bs_mem_zero(NULL, &rs, sizeof(rs));
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms;
    bs_mem_zero(NULL, &ms, sizeof(ms));
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO; ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState ba;
    bs_mem_zero(NULL, &ba, sizeof(ba));
    ba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb;
    bs_mem_zero(NULL, &cb, sizeof(cb));
    cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO; cb.attachmentCount = 1u; cb.pAttachments = &ba;
    VkGraphicsPipelineCreateInfo gpci;
    bs_mem_zero(NULL, &gpci, sizeof(gpci));
    gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gpci.stageCount = 2u; gpci.pStages = stages; gpci.pVertexInputState = &vi; gpci.pInputAssemblyState = &ia;
    gpci.pViewportState = &vps; gpci.pRasterizationState = &rs; gpci.pMultisampleState = &ms;
    gpci.pColorBlendState = &cb; gpci.layout = pl; gpci.renderPass = rp;
    VkPipeline pipe = VK_NULL_HANDLE;
    vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1u, &gpci, NULL, &pipe);

    const uint8_t kClearPx[4] = { 128u, 128u, 128u, 255u };
    const uint8_t kRealPx[4]  = { 64u, 128u, 192u, 255u };
    const uint8_t kZeroPx[4]  = { 0u, 0u, 0u, 255u };
    const char *kCaseNames[4] = { "in_bounds_vb", "oob_vb_robust2", "rebind_null_vb", "rebind_null_ib" };
    const uint8_t *kExpPx[4]  = { kRealPx, kZeroPx, kZeroPx, kClearPx };

    for (uint32_t ci = 0u; ci < 4u; ci++) {
        VkCommandBufferBeginInfo bi;
        bs_mem_zero(NULL, &bi, sizeof(bi));
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cmd, &bi);
        VkClearValue clr;
        clr.color.float32[0] = 128.0f / 255.0f; clr.color.float32[1] = 128.0f / 255.0f;
        clr.color.float32[2] = 128.0f / 255.0f; clr.color.float32[3] = 1.0f;
        VkRenderPassBeginInfo rpbi;
        bs_mem_zero(NULL, &rpbi, sizeof(rpbi));
        rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass = rp; rpbi.framebuffer = fb;
        rpbi.renderArea.extent = (VkExtent2D){ 16u, 16u };
        rpbi.clearValueCount = 1u; rpbi.pClearValues = &clr;
        vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        VkDeviceSize zoff = 0u;
        VkBuffer null_b = VK_NULL_HANDLE;
        if (ci == 0u) {
            vkCmdBindVertexBuffers(cmd, 0u, 1u, &vb_real, &zoff);
            vkCmdDraw(cmd, 3u, 1u, 0u, 0u);
        } else if (ci == 1u) {
            vkCmdBindVertexBuffers(cmd, 0u, 1u, &vb_small, &zoff);
            vkCmdDraw(cmd, 3u, 1u, 3u, 0u);
        } else if (ci == 2u) {
            vkCmdBindVertexBuffers(cmd, 0u, 1u, &vb_real, &zoff);
            vkCmdBindVertexBuffers(cmd, 0u, 1u, &null_b, &zoff);
            vkCmdDraw(cmd, 3u, 1u, 0u, 0u);
        } else {
            vkCmdBindVertexBuffers(cmd, 0u, 1u, &vb_real, &zoff);
            vkCmdBindIndexBuffer(cmd, ib_real, 0u, VK_INDEX_TYPE_UINT16);
            vkCmdBindIndexBuffer(cmd, VK_NULL_HANDLE, 0u, VK_INDEX_TYPE_UINT16);
            vkCmdDrawIndexed(cmd, 3u, 1u, 0u, 0, 0u);
        }
        vkCmdEndRenderPass(cmd);
        VkBufferImageCopy bic;
        bs_mem_zero(NULL, &bic, sizeof(bic));
        bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        bic.imageSubresource.layerCount = 1u;
        bic.imageExtent = (VkExtent3D){ 16u, 16u, 1u };
        vkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rbuf, 1u, &bic);
        vkEndCommandBuffer(cmd);

        VkSubmitInfo sub;
        bs_mem_zero(NULL, &sub, sizeof(sub));
        sub.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        sub.commandBufferCount = 1u; sub.pCommandBuffers = &cmd;
        vkQueueSubmit(q, 1u, &sub, fence);
        vkWaitForFences(dev, 1u, &fence, VK_TRUE, 5000000000ull);
        vkResetFences(dev, 1u, &fence);
        vkResetCommandPool(dev, pool, 0u);

        uint8_t *mapped = NULL;
        vkMapMemory(dev, rmem, 0u, 16u * 16u * 4u, 0u, (void **)&mapped);
        const uint8_t *px = mapped ? &mapped[(8u * 16u + 8u) * 4u] : kClearPx;
        CHECK(st, mapped != NULL && px_near(px, kExpPx[ci]),
              "R3.%u VB/IB %s got=(%u,%u,%u,%u) exp=(%u,%u,%u,%u)",
              ci, kCaseNames[ci], px[0], px[1], px[2], px[3],
              kExpPx[ci][0], kExpPx[ci][1], kExpPx[ci][2], kExpPx[ci][3]);
        if (mapped) vkUnmapMemory(dev, rmem);
    }

    vkDestroyPipeline(dev, pipe, NULL);
    vkDestroyShaderModule(dev, fs, NULL);
    vkDestroyShaderModule(dev, vs, NULL);
    vkDestroyPipelineLayout(dev, pl, NULL);
    vkDestroyFramebuffer(dev, fb, NULL);
    vkDestroyRenderPass(dev, rp, NULL);
    vkDestroyBuffer(dev, ib_real, NULL);  vkFreeMemory(dev, ib_rmem, NULL);
    vkDestroyBuffer(dev, vb_small, NULL); vkFreeMemory(dev, vb_smem, NULL);
    vkDestroyBuffer(dev, vb_real, NULL);  vkFreeMemory(dev, vb_rmem, NULL);
    vkDestroyBuffer(dev, rbuf, NULL);     vkFreeMemory(dev, rmem, NULL);
    vkDestroyImageView(dev, iv, NULL);
    vkDestroyImage(dev, img, NULL);
    vkFreeMemory(dev, imem, NULL);
}

static void run_robustness2_tests(val_state_t *st, VkPhysicalDevice pd) {
    /* R1a: Extension enumeration advertises VK_EXT_robustness2 v1 */
    uint32_t ext_cnt = 0u;
    vkEnumerateDeviceExtensionProperties(pd, NULL, &ext_cnt, NULL);
    VkExtensionProperties *exts = (VkExtensionProperties *)bs_mem_host_calloc(NULL, ext_cnt ? ext_cnt : 1u, sizeof(*exts));
    int found_ext = 0;
    uint32_t ext_ver = 0u;
    if (exts && ext_cnt > 0u && vkEnumerateDeviceExtensionProperties(pd, NULL, &ext_cnt, exts) == VK_SUCCESS) {
        for (uint32_t i = 0u; i < ext_cnt; i++) {
            if (strcmp(exts[i].extensionName, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME) == 0) {
                found_ext = 1; ext_ver = exts[i].specVersion; break;
            }
        }
    }
    bs_mem_host_free(NULL, exts);
    CHECK(st, found_ext && ext_ver == 1u,
          "R1a %s advertised specVersion=%u", VK_EXT_ROBUSTNESS_2_EXTENSION_NAME, ext_ver);

    /* R1b: Features2 returns robustBufferAccess2=1, robustImageAccess2=1, nullDescriptor=1 */
    VkPhysicalDeviceRobustness2FeaturesEXT r2f;
    bs_mem_zero(NULL, &r2f, sizeof(r2f));
    r2f.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT;
    VkPhysicalDeviceFeatures2 f2;
    bs_mem_zero(NULL, &f2, sizeof(f2));
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f2.pNext = &r2f;
    vkGetPhysicalDeviceFeatures2(pd, &f2);
    CHECK(st, r2f.robustBufferAccess2 == VK_TRUE && r2f.robustImageAccess2 == VK_TRUE && r2f.nullDescriptor == VK_TRUE,
          "R1b Features2 robustBuf2=%u robustImg2=%u nullDesc=%u",
          (unsigned)r2f.robustBufferAccess2, (unsigned)r2f.robustImageAccess2, (unsigned)r2f.nullDescriptor);

    /* R1c: Properties2 returns 1-byte robust buffer access size alignment */
    VkPhysicalDeviceRobustness2PropertiesEXT r2p;
    bs_mem_zero(NULL, &r2p, sizeof(r2p));
    r2p.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_PROPERTIES_EXT;
    VkPhysicalDeviceProperties2 p2;
    bs_mem_zero(NULL, &p2, sizeof(p2));
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &r2p;
    vkGetPhysicalDeviceProperties2(pd, &p2);
    CHECK(st, r2p.robustStorageBufferAccessSizeAlignment == 1ull &&
              r2p.robustUniformBufferAccessSizeAlignment == 1ull,
          "R1c Properties2 ssboAlign=%llu uboAlign=%llu",
          (unsigned long long)r2p.robustStorageBufferAccessSizeAlignment,
          (unsigned long long)r2p.robustUniformBufferAccessSizeAlignment);

    /* R1e: vkCreateDevice enabling VK_EXT_robustness2 (robustBuf2 + nullDescriptor) + maintenance6 */
    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci;
    bs_mem_zero(NULL, &qci, sizeof(qci));
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueCount = 1u; qci.pQueuePriorities = &qprio;

    VkPhysicalDeviceMaintenance6Features req_m6;
    bs_mem_zero(NULL, &req_m6, sizeof(req_m6));
    req_m6.sType        = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_6_FEATURES;
    req_m6.maintenance6 = VK_TRUE;

    VkPhysicalDeviceRobustness2FeaturesEXT req_r2;
    bs_mem_zero(NULL, &req_r2, sizeof(req_r2));
    req_r2.sType               = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT;
    req_r2.pNext               = &req_m6;
    req_r2.robustBufferAccess2 = VK_TRUE;
    req_r2.robustImageAccess2  = VK_TRUE;
    req_r2.nullDescriptor      = VK_TRUE;

    VkPhysicalDeviceFeatures2 req_f2;
    bs_mem_zero(NULL, &req_f2, sizeof(req_f2));
    req_f2.sType                       = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    req_f2.pNext                       = &req_r2;
    req_f2.features.robustBufferAccess = VK_TRUE;

    const char *dev_exts[] = { VK_EXT_ROBUSTNESS_2_EXTENSION_NAME };
    VkDeviceCreateInfo dci;
    bs_mem_zero(NULL, &dci, sizeof(dci));
    dci.sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext                   = &req_f2;
    dci.queueCreateInfoCount    = 1u;
    dci.pQueueCreateInfos       = &qci;
    dci.enabledExtensionCount   = 1u;
    dci.ppEnabledExtensionNames = dev_exts;

    VkDevice dev = VK_NULL_HANDLE;
    CHECK(st, vkCreateDevice(pd, &dci, NULL, &dev) == VK_SUCCESS && dev != VK_NULL_HANDLE,
          "R1e vkCreateDevice with VK_EXT_robustness2 (robustBuf2 + nullDescriptor)");
    if (!dev) return;

    VkQueue q = VK_NULL_HANDLE;
    vkGetDeviceQueue(dev, 0u, 0u, &q);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);

    VkCommandPoolCreateInfo cpci;
    bs_mem_zero(NULL, &cpci, sizeof(cpci));
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandPool pool = VK_NULL_HANDLE;
    vkCreateCommandPool(dev, &cpci, NULL, &pool);
    VkCommandBufferAllocateInfo cbai;
    bs_mem_zero(NULL, &cbai, sizeof(cbai));
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = pool; cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cbai.commandBufferCount = 1u;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(dev, &cbai, &cmd);
    VkFenceCreateInfo fci;
    bs_mem_zero(NULL, &fci, sizeof(fci));
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence = VK_NULL_HANDLE;
    vkCreateFence(dev, &fci, NULL, &fence);

    run_rob2_compute_checks(st, dev, q, &mp, pool, cmd, fence);
    run_rob2_vtx_ib_checks(st, dev, q, &mp, pool, cmd, fence);

    vkDeviceWaitIdle(dev);
    vkDestroyFence(dev, fence, NULL);
    vkDestroyCommandPool(dev, pool, NULL);
    vkDestroyDevice(dev, NULL);
}

static uint8_t eval_logic_op_u8(uint32_t op, uint8_t s, uint8_t d) {
    uint8_t r = 0u;
    if (op & 1u) r |= (uint8_t)(s & d);
    if (op & 2u) r |= (uint8_t)(s & (uint8_t)~d);
    if (op & 4u) r |= (uint8_t)((uint8_t)~s & d);
    if (op & 8u) r |= (uint8_t)((uint8_t)~s & (uint8_t)~d);
    return r;
}

typedef struct logic_rt {
    VkImage        img;
    VkDeviceMemory imem;
    VkImageView    iv;
    VkRenderPass   rp;
    VkFramebuffer  fb;
    VkBuffer       rbuf;
    VkDeviceMemory rmem;
    uint32_t       bpp;
} logic_rt_t;

static int logic_rt_init(VkDevice dev, const VkPhysicalDeviceMemoryProperties *mp,
                         VkFormat fmt, uint32_t bpp, logic_rt_t *rt) {
    bs_mem_zero(NULL, rt, sizeof(*rt));
    rt->bpp = bpp;
    VkImageCreateInfo ici;
    bs_mem_zero(NULL, &ici, sizeof(ici));
    ici.sType       = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType   = VK_IMAGE_TYPE_2D;
    ici.format      = fmt;
    ici.extent      = (VkExtent3D){ 8u, 8u, 1u };
    ici.mipLevels   = 1u;
    ici.arrayLayers = 1u;
    ici.samples     = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling      = VK_IMAGE_TILING_OPTIMAL;
    ici.usage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateImage(dev, &ici, NULL, &rt->img) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(dev, rt->img, &mr);
    uint32_t mt = find_mem_type(mp, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mt == UINT32_MAX) mt = find_mem_type(mp, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    VkMemoryAllocateInfo mai;
    bs_mem_zero(NULL, &mai, sizeof(mai));
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = mt;
    if (vkAllocateMemory(dev, &mai, NULL, &rt->imem) != VK_SUCCESS) return 0;
    if (vkBindImageMemory(dev, rt->img, rt->imem, 0u) != VK_SUCCESS) return 0;

    VkImageViewCreateInfo ivci;
    bs_mem_zero(NULL, &ivci, sizeof(ivci));
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = rt->img;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = fmt;
    ivci.subresourceRange = (VkImageSubresourceRange){ VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u };
    if (vkCreateImageView(dev, &ivci, NULL, &rt->iv) != VK_SUCCESS) return 0;

    VkAttachmentDescription att;
    bs_mem_zero(NULL, &att, sizeof(att));
    att.format        = fmt;
    att.samples       = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp        = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp       = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout   = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkAttachmentReference cref = { 0u, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub;
    bs_mem_zero(NULL, &sub, sizeof(sub));
    sub.pipelineBindPoint    = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1u;
    sub.pColorAttachments    = &cref;
    VkRenderPassCreateInfo rpci;
    bs_mem_zero(NULL, &rpci, sizeof(rpci));
    rpci.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 1u;
    rpci.pAttachments    = &att;
    rpci.subpassCount    = 1u;
    rpci.pSubpasses      = &sub;
    if (vkCreateRenderPass(dev, &rpci, NULL, &rt->rp) != VK_SUCCESS) return 0;

    VkFramebufferCreateInfo fbci;
    bs_mem_zero(NULL, &fbci, sizeof(fbci));
    fbci.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fbci.renderPass      = rt->rp;
    fbci.attachmentCount = 1u;
    fbci.pAttachments    = &rt->iv;
    fbci.width           = 8u;
    fbci.height          = 8u;
    fbci.layers          = 1u;
    if (vkCreateFramebuffer(dev, &fbci, NULL, &rt->fb) != VK_SUCCESS) return 0;

    VkBufferCreateInfo bci;
    bs_mem_zero(NULL, &bci, sizeof(bci));
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size  = (VkDeviceSize)64u * bpp;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vkCreateBuffer(dev, &bci, NULL, &rt->rbuf) != VK_SUCCESS) return 0;
    vkGetBufferMemoryRequirements(dev, rt->rbuf, &mr);
    mt = find_mem_type(mp, mr.memoryTypeBits,
                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    mai.allocationSize  = mr.size;
    mai.memoryTypeIndex = mt;
    if (vkAllocateMemory(dev, &mai, NULL, &rt->rmem) != VK_SUCCESS) return 0;
    return (vkBindBufferMemory(dev, rt->rbuf, rt->rmem, 0u) == VK_SUCCESS) ? 1 : 0;
}

static void logic_rt_destroy(VkDevice dev, logic_rt_t *rt) {
    if (rt->rbuf) vkDestroyBuffer(dev, rt->rbuf, NULL);
    if (rt->rmem) vkFreeMemory(dev, rt->rmem, NULL);
    if (rt->fb)   vkDestroyFramebuffer(dev, rt->fb, NULL);
    if (rt->rp)   vkDestroyRenderPass(dev, rt->rp, NULL);
    if (rt->iv)   vkDestroyImageView(dev, rt->iv, NULL);
    if (rt->img)  vkDestroyImage(dev, rt->img, NULL);
    if (rt->imem) vkFreeMemory(dev, rt->imem, NULL);
}

static VkPipeline build_logic_pipe(VkDevice dev, VkRenderPass rp, VkPipelineLayout pl,
                                   VkShaderModule vs, VkShaderModule fs,
                                   VkLogicOp op, VkBool32 blend_en, VkColorComponentFlags wmask) {
    VkPipelineShaderStageCreateInfo stg[2];
    bs_mem_zero(NULL, stg, sizeof(stg));
    stg[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stg[0].stage = VK_SHADER_STAGE_VERTEX_BIT; stg[0].module = vs; stg[0].pName = "main";
    stg[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stg[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; stg[1].module = fs; stg[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vi;
    bs_mem_zero(NULL, &vi, sizeof(vi));
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VkPipelineInputAssemblyStateCreateInfo ia;
    bs_mem_zero(NULL, &ia, sizeof(ia));
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport vp = { 0.0f, 0.0f, 8.0f, 8.0f, 0.0f, 1.0f };
    VkRect2D sc = { { 0, 0 }, { 8u, 8u } };
    VkPipelineViewportStateCreateInfo vps;
    bs_mem_zero(NULL, &vps, sizeof(vps));
    vps.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vps.viewportCount = 1u; vps.pViewports = &vp; vps.scissorCount = 1u; vps.pScissors = &sc;
    VkPipelineRasterizationStateCreateInfo rs;
    bs_mem_zero(NULL, &rs, sizeof(rs));
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms;
    bs_mem_zero(NULL, &ms, sizeof(ms));
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState ba;
    bs_mem_zero(NULL, &ba, sizeof(ba));
    ba.blendEnable         = blend_en;
    ba.srcColorBlendFactor = VK_BLEND_FACTOR_ZERO;
    ba.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
    ba.colorBlendOp        = VK_BLEND_OP_ADD;
    ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    ba.alphaBlendOp        = VK_BLEND_OP_ADD;
    ba.colorWriteMask      = wmask;
    VkPipelineColorBlendStateCreateInfo cb;
    bs_mem_zero(NULL, &cb, sizeof(cb));
    cb.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.logicOpEnable   = VK_TRUE;
    cb.logicOp         = op;
    cb.attachmentCount = 1u;
    cb.pAttachments    = &ba;
    VkGraphicsPipelineCreateInfo pci;
    bs_mem_zero(NULL, &pci, sizeof(pci));
    pci.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pci.stageCount          = 2u;
    pci.pStages             = stg;
    pci.pVertexInputState   = &vi;
    pci.pInputAssemblyState = &ia;
    pci.pViewportState      = &vps;
    pci.pRasterizationState = &rs;
    pci.pMultisampleState   = &ms;
    pci.pColorBlendState    = &cb;
    pci.layout              = pl;
    pci.renderPass          = rp;
    VkPipeline pipe = VK_NULL_HANDLE;
    vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1u, &pci, NULL, &pipe);
    return pipe;
}

static int run_logic_draw_readback(VkDevice dev, VkQueue q, VkCommandPool pool, VkCommandBuffer cmd,
                                   VkFence fence, const logic_rt_t *rt, VkPipelineLayout pl,
                                   VkPipeline pipe, const VkClearValue *clr, const void *pc16,
                                   void *out_px, uint32_t out_bytes) {
    VkCommandBufferBeginInfo bi;
    bs_mem_zero(NULL, &bi, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkResetCommandPool(dev, pool, 0u);
    vkBeginCommandBuffer(cmd, &bi);
    VkRenderPassBeginInfo rpbi;
    bs_mem_zero(NULL, &rpbi, sizeof(rpbi));
    rpbi.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rpbi.renderPass      = rt->rp;
    rpbi.framebuffer     = rt->fb;
    rpbi.renderArea      = (VkRect2D){ { 0, 0 }, { 8u, 8u } };
    rpbi.clearValueCount = 1u;
    rpbi.pClearValues    = clr;
    vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0u, 16u, pc16);
    vkCmdDraw(cmd, 3u, 1u, 0u, 0u);
    vkCmdEndRenderPass(cmd);
    VkBufferImageCopy bic;
    bs_mem_zero(NULL, &bic, sizeof(bic));
    bic.imageSubresource = (VkImageSubresourceLayers){ VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u };
    bic.imageExtent      = (VkExtent3D){ 8u, 8u, 1u };
    vkCmdCopyImageToBuffer(cmd, rt->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rt->rbuf, 1u, &bic);
    vkEndCommandBuffer(cmd);
    VkSubmitInfo si;
    bs_mem_zero(NULL, &si, sizeof(si));
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1u; si.pCommandBuffers = &cmd;
    vkResetFences(dev, 1u, &fence);
    if (vkQueueSubmit(q, 1u, &si, fence) != VK_SUCCESS) return 0;
    if (vkWaitForFences(dev, 1u, &fence, VK_TRUE, 5000000000ull) != VK_SUCCESS) return 0;
    void *mapped = NULL;
    if (vkMapMemory(dev, rt->rmem, 0u, (VkDeviceSize)64u * rt->bpp, 0u, &mapped) != VK_SUCCESS || !mapped) return 0;
    bs_mem_copy(NULL, out_px, out_bytes, (const uint8_t *)mapped + (size_t)(4u * 8u + 4u) * rt->bpp, out_bytes);
    vkUnmapMemory(dev, rt->rmem);
    return 1;
}

static void run_logic_op_format_checks(val_state_t *st, VkDevice dev, VkQueue q,
                                       const VkPhysicalDeviceMemoryProperties *mp,
                                       VkCommandPool pool, VkCommandBuffer cmd, VkFence fence,
                                       VkPipelineLayout pl, VkShaderModule vs,
                                       VkShaderModule fs_f, VkShaderModule fs_u, VkShaderModule fs_i) {
    const uint8_t dst_b[4] = { 0x33u, 0xCCu, 0x55u, 0xAAu };
    const uint8_t src_b[4] = { 0x55u, 0xAAu, 0x0Fu, 0xF0u };
    const VkColorComponentFlags kAll = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                       VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    const VkLogicOp kOps4[4] = {
        VK_LOGIC_OP_XOR, VK_LOGIC_OP_NAND, VK_LOGIC_OP_INVERT, VK_LOGIC_OP_COPY_INVERTED
    };

    /* L2 + L3: All 16 VkLogicOp values + writeMask + blendEnable override on RGBA8_UNORM */
    logic_rt_t rt_u8;
    if (logic_rt_init(dev, mp, VK_FORMAT_R8G8B8A8_UNORM, 4u, &rt_u8)) {
        VkClearValue clr = { .color = { .float32 = {
            dst_b[0] / 255.0f, dst_b[1] / 255.0f, dst_b[2] / 255.0f, dst_b[3] / 255.0f
        } } };
        float pc[4] = { src_b[0] / 255.0f, src_b[1] / 255.0f, src_b[2] / 255.0f, src_b[3] / 255.0f };
        int all16_ok = 1;
        uint32_t bad_op = 0u;
        uint8_t bad_got[4] = {0}, bad_exp[4] = {0};
        for (uint32_t op = 0u; op < 16u; op++) {
            VkPipeline pipe = build_logic_pipe(dev, rt_u8.rp, pl, vs, fs_f, (VkLogicOp)op, VK_FALSE, kAll);
            uint8_t got[4] = {0}, exp[4];
            for (int c = 0; c < 4; c++) exp[c] = eval_logic_op_u8(op, src_b[c], dst_b[c]);
            int ok = (pipe != VK_NULL_HANDLE &&
                      run_logic_draw_readback(dev, q, pool, cmd, fence, &rt_u8, pl, pipe, &clr, pc, got, 4u) &&
                      bs_mem_cmp(got, exp, 4u) == 0);
            if (!ok && all16_ok) {
                all16_ok = 0; bad_op = op;
                bs_mem_copy(NULL, bad_got, 4u, got, 4u); bs_mem_copy(NULL, bad_exp, 4u, exp, 4u);
            }
            if (pipe) vkDestroyPipeline(dev, pipe, NULL);
        }
        CHECK(st, all16_ok, "L2 RGBA8_UNORM all 16 VkLogicOp bit-exact (first_bad=%u got=%02x,%02x,%02x,%02x exp=%02x,%02x,%02x,%02x)",
              bad_op, bad_got[0], bad_got[1], bad_got[2], bad_got[3], bad_exp[0], bad_exp[1], bad_exp[2], bad_exp[3]);

        VkPipeline pmask = build_logic_pipe(dev, rt_u8.rp, pl, vs, fs_f, VK_LOGIC_OP_XOR, VK_TRUE,
                                            VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_B_BIT);
        uint8_t mgot[4] = {0};
        const uint8_t mexp[4] = { 0x66u, 0xCCu, 0x5Au, 0xAAu };
        int mok = (pmask != VK_NULL_HANDLE &&
                   run_logic_draw_readback(dev, q, pool, cmd, fence, &rt_u8, pl, pmask, &clr, pc, mgot, 4u) &&
                   bs_mem_cmp(mgot, mexp, 4u) == 0);
        if (pmask) vkDestroyPipeline(dev, pmask, NULL);
        CHECK(st, mok, "L3 RGBA8_UNORM writeMask(R|B) + blendEnable override got=%02x,%02x,%02x,%02x exp=66,cc,5a,aa",
              mgot[0], mgot[1], mgot[2], mgot[3]);
    }
    logic_rt_destroy(dev, &rt_u8);

    /* L4: RGBA8_UINT bit-exact */
    logic_rt_t rt_ui8;
    if (logic_rt_init(dev, mp, VK_FORMAT_R8G8B8A8_UINT, 4u, &rt_ui8)) {
        VkClearValue clr = { .color = { .uint32 = { dst_b[0], dst_b[1], dst_b[2], dst_b[3] } } };
        uint32_t pc[4] = { src_b[0], src_b[1], src_b[2], src_b[3] };
        int ok_all = 1;
        uint8_t got[4] = {0}, exp[4] = {0};
        for (uint32_t i = 0u; i < 4u && ok_all; i++) {
            VkPipeline pipe = build_logic_pipe(dev, rt_ui8.rp, pl, vs, fs_u, kOps4[i], VK_FALSE, kAll);
            for (int c = 0; c < 4; c++) exp[c] = eval_logic_op_u8((uint32_t)kOps4[i], src_b[c], dst_b[c]);
            if (!pipe || !run_logic_draw_readback(dev, q, pool, cmd, fence, &rt_ui8, pl, pipe, &clr, pc, got, 4u) ||
                bs_mem_cmp(got, exp, 4u) != 0) ok_all = 0;
            if (pipe) vkDestroyPipeline(dev, pipe, NULL);
        }
        CHECK(st, ok_all, "L4 RGBA8_UINT XOR/NAND/INVERT/COPY_INVERTED bit-exact got=%02x,%02x,%02x,%02x exp=%02x,%02x,%02x,%02x",
              got[0], got[1], got[2], got[3], exp[0], exp[1], exp[2], exp[3]);
    }
    logic_rt_destroy(dev, &rt_ui8);

    /* L5: RGBA8_SINT bit-exact (tests 8-bit sign-extension before Metal saturating int store) */
    logic_rt_t rt_si8;
    if (logic_rt_init(dev, mp, VK_FORMAT_R8G8B8A8_SINT, 4u, &rt_si8)) {
        VkClearValue clr = { .color = { .int32 = { (int8_t)dst_b[0], (int8_t)dst_b[1], (int8_t)dst_b[2], (int8_t)dst_b[3] } } };
        int32_t pc[4] = { (int8_t)src_b[0], (int8_t)src_b[1], (int8_t)src_b[2], (int8_t)src_b[3] };
        int ok_all = 1;
        uint8_t got[4] = {0}, exp[4] = {0};
        for (uint32_t i = 0u; i < 4u && ok_all; i++) {
            VkPipeline pipe = build_logic_pipe(dev, rt_si8.rp, pl, vs, fs_i, kOps4[i], VK_FALSE, kAll);
            for (int c = 0; c < 4; c++) exp[c] = eval_logic_op_u8((uint32_t)kOps4[i], src_b[c], dst_b[c]);
            if (!pipe || !run_logic_draw_readback(dev, q, pool, cmd, fence, &rt_si8, pl, pipe, &clr, pc, got, 4u) ||
                bs_mem_cmp(got, exp, 4u) != 0) ok_all = 0;
            if (pipe) vkDestroyPipeline(dev, pipe, NULL);
        }
        CHECK(st, ok_all, "L5 RGBA8_SINT XOR/NAND/INVERT/COPY_INVERTED sign-extended bit-exact got=%02x,%02x,%02x,%02x exp=%02x,%02x,%02x,%02x",
              got[0], got[1], got[2], got[3], exp[0], exp[1], exp[2], exp[3]);
    }
    logic_rt_destroy(dev, &rt_si8);

    /* L6: RGBA8_SNORM bit-exact */
    logic_rt_t rt_sn8;
    if (logic_rt_init(dev, mp, VK_FORMAT_R8G8B8A8_SNORM, 4u, &rt_sn8)) {
        VkClearValue clr = { .color = { .float32 = {
            (int8_t)dst_b[0] / 127.0f, (int8_t)dst_b[1] / 127.0f,
            (int8_t)dst_b[2] / 127.0f, (int8_t)dst_b[3] / 127.0f
        } } };
        float pc[4] = {
            (int8_t)src_b[0] / 127.0f, (int8_t)src_b[1] / 127.0f,
            (int8_t)src_b[2] / 127.0f, (int8_t)src_b[3] / 127.0f
        };
        const VkLogicOp kSnOps[2] = { VK_LOGIC_OP_XOR, VK_LOGIC_OP_INVERT };
        int ok_all = 1;
        uint8_t got[4] = {0}, exp[4] = {0};
        for (uint32_t i = 0u; i < 2u && ok_all; i++) {
            VkPipeline pipe = build_logic_pipe(dev, rt_sn8.rp, pl, vs, fs_f, kSnOps[i], VK_FALSE, kAll);
            for (int c = 0; c < 4; c++) exp[c] = eval_logic_op_u8((uint32_t)kSnOps[i], src_b[c], dst_b[c]);
            if (!pipe || !run_logic_draw_readback(dev, q, pool, cmd, fence, &rt_sn8, pl, pipe, &clr, pc, got, 4u) ||
                bs_mem_cmp(got, exp, 4u) != 0) ok_all = 0;
            if (pipe) vkDestroyPipeline(dev, pipe, NULL);
        }
        CHECK(st, ok_all, "L6 RGBA8_SNORM XOR/INVERT bit-exact got=%02x,%02x,%02x,%02x exp=%02x,%02x,%02x,%02x",
              got[0], got[1], got[2], got[3], exp[0], exp[1], exp[2], exp[3]);
    }
    logic_rt_destroy(dev, &rt_sn8);

    /* L7: R16G16B16A16_SFLOAT passes through unmodified even with logicOpEnable=TRUE + CLEAR */
    logic_rt_t rt_f16;
    if (logic_rt_init(dev, mp, VK_FORMAT_R16G16B16A16_SFLOAT, 8u, &rt_f16)) {
        VkClearValue clr = { .color = { .float32 = { 0.25f, 0.50f, 0.75f, 1.0f } } };
        float pc[4] = { 0.50f, 0.25f, 1.0f, 0.125f };
        const uint16_t fexp[4] = { 0x3800u, 0x3400u, 0x3C00u, 0x3000u };
        uint16_t fgot[4] = {0};
        VkPipeline pclr = build_logic_pipe(dev, rt_f16.rp, pl, vs, fs_f, VK_LOGIC_OP_CLEAR, VK_FALSE, kAll);
        int fok = (pclr != VK_NULL_HANDLE &&
                   run_logic_draw_readback(dev, q, pool, cmd, fence, &rt_f16, pl, pclr, &clr, pc, fgot, 8u) &&
                   bs_mem_cmp(fgot, fexp, 8u) == 0);
        if (pclr) vkDestroyPipeline(dev, pclr, NULL);
        CHECK(st, fok, "L7 RGBA16_SFLOAT logicOp=CLEAR pass-through got=%04x,%04x,%04x,%04x exp=3800,3400,3c00,3000",
              fgot[0], fgot[1], fgot[2], fgot[3]);
    }
    logic_rt_destroy(dev, &rt_f16);
}

static void run_logic_op_tests(val_state_t *st, VkPhysicalDevice pd) {
    VkPhysicalDeviceFeatures feats;
    bs_mem_zero(NULL, &feats, sizeof(feats));
    vkGetPhysicalDeviceFeatures(pd, &feats);
    CHECK(st, feats.logicOp == VK_TRUE, "L1a VkPhysicalDeviceFeatures::logicOp == VK_TRUE");

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci;
    bs_mem_zero(NULL, &qci, sizeof(qci));
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueCount = 1u; qci.pQueuePriorities = &qprio;
    VkPhysicalDeviceFeatures en;
    bs_mem_zero(NULL, &en, sizeof(en));
    en.logicOp = VK_TRUE;
    VkDeviceCreateInfo dci;
    bs_mem_zero(NULL, &dci, sizeof(dci));
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1u; dci.pQueueCreateInfos = &qci;
    dci.pEnabledFeatures = &en;
    VkDevice dev = VK_NULL_HANDLE;
    CHECK(st, vkCreateDevice(pd, &dci, NULL, &dev) == VK_SUCCESS && dev != VK_NULL_HANDLE,
          "L1b vkCreateDevice with logicOp=VK_TRUE");
    if (!dev) return;

    VkQueue q = VK_NULL_HANDLE;
    vkGetDeviceQueue(dev, 0u, 0u, &q);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    VkCommandPoolCreateInfo cpci;
    bs_mem_zero(NULL, &cpci, sizeof(cpci));
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandPool pool = VK_NULL_HANDLE;
    vkCreateCommandPool(dev, &cpci, NULL, &pool);
    VkCommandBufferAllocateInfo cbai;
    bs_mem_zero(NULL, &cbai, sizeof(cbai));
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = pool; cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cbai.commandBufferCount = 1u;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(dev, &cbai, &cmd);
    VkFenceCreateInfo fci;
    bs_mem_zero(NULL, &fci, sizeof(fci));
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence = VK_NULL_HANDLE;
    vkCreateFence(dev, &fci, NULL, &fence);

    VkPushConstantRange pcr = { VK_SHADER_STAGE_FRAGMENT_BIT, 0u, 16u };
    VkPipelineLayoutCreateInfo plci;
    bs_mem_zero(NULL, &plci, sizeof(plci));
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.pushConstantRangeCount = 1u; plci.pPushConstantRanges = &pcr;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    vkCreatePipelineLayout(dev, &plci, NULL, &pl);

    VkShaderModuleCreateInfo smci;
    bs_mem_zero(NULL, &smci, sizeof(smci));
    smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    VkShaderModule vs = VK_NULL_HANDLE, fs_f = VK_NULL_HANDLE, fs_u = VK_NULL_HANDLE, fs_i = VK_NULL_HANDLE;
    smci.codeSize = sizeof(k_spv_tri_vert); smci.pCode = k_spv_tri_vert;
    vkCreateShaderModule(dev, &smci, NULL, &vs);
    smci.codeSize = sizeof(k_spv_logic_op_float_frag); smci.pCode = k_spv_logic_op_float_frag;
    vkCreateShaderModule(dev, &smci, NULL, &fs_f);
    smci.codeSize = sizeof(k_spv_logic_op_uint_frag); smci.pCode = k_spv_logic_op_uint_frag;
    vkCreateShaderModule(dev, &smci, NULL, &fs_u);
    smci.codeSize = sizeof(k_spv_logic_op_sint_frag); smci.pCode = k_spv_logic_op_sint_frag;
    vkCreateShaderModule(dev, &smci, NULL, &fs_i);

    run_logic_op_format_checks(st, dev, q, &mp, pool, cmd, fence, pl, vs, fs_f, fs_u, fs_i);

    vkDeviceWaitIdle(dev);
    if (fs_i) vkDestroyShaderModule(dev, fs_i, NULL);
    if (fs_u) vkDestroyShaderModule(dev, fs_u, NULL);
    if (fs_f) vkDestroyShaderModule(dev, fs_f, NULL);
    if (vs)   vkDestroyShaderModule(dev, vs, NULL);
    if (pl)   vkDestroyPipelineLayout(dev, pl, NULL);
    if (fence) vkDestroyFence(dev, fence, NULL);
    if (pool)  vkDestroyCommandPool(dev, pool, NULL);
    vkDestroyDevice(dev, NULL);
}

int main(void) {
    val_state_t st;
    bs_mem_zero(NULL, &st, sizeof(st));
    char nib_dir[128];
    bs_mem_zero(NULL, nib_dir, sizeof(nib_dir));
    int has_nib = vk_icd_nibbler_gate_begin(nib_dir, "dxvk_exts_gpu");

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
            run_depth_clip_tests(&st, pd);
            run_robustness2_tests(&st, pd);
            run_logic_op_tests(&st, pd);
        }
        destroy_validated_instance(inst, msg);
    }
    run_robustness2_neg_feat_test(&st);
    CHECK(&st, st.unexpected_errors == 0 && st.unexpected_warnings == 0,
          "T3 zero unexpected Khronos VUID errors (%d) and warnings (%d)",
          st.unexpected_errors, st.unexpected_warnings);
    if (has_nib && vk_icd_nibbler_gate_verify_and_clean(nib_dir, "BS_VK_DXVK_EXTS_GPU") != 0) {
        st.fails++;
    }
    printf("BS_VK_DXVK_EXTS_GPU: fails=%d\n", st.fails);
    return st.fails ? 1 : 0;
}
