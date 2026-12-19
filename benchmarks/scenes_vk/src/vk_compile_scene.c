/*
 * wayback/benchmarks/scenes_vk/src/vk_compile_scene.c
 * Scenes benchmark, Vulkan port, Scene 1's "Sampler + Shader Compile": a Windows x64 Vulkan program run under
 * Wine + FEX. It loads whichever vulkan-1.dll Wine gives it (ours, or Wine's own over MoltenVK), so one .exe
 * measures both.
 *
 * Measured, with the same work as the old benchmark's Scene 1 (2 render pipelines + 1 sampler):
 *   create_ms   from the first vkCreateShaderModule until the last vkCreateGraphicsPipelines returns
 *   usable_ms   from the same start until a first draw with both pipelines has finished on the GPU and its centre
 *               pixel is back on the CPU (a driver may return from vkCreateGraphicsPipelines before compiling)
 *   frame_ms    the same command buffer submitted again, pipelines already built: what a draw itself costs
 * Three passes:
 *   cold       the shaders as built, first time in the process
 *   warm_new   the VARIANT=1 shaders with their marker constant rewritten to a value new to this run: SPIR-V no cache
 *              has seen, compiled once the compiler is already running, so it separates one-time start-up from the
 *              cost of each new pipeline
 *   repeat     the cold pass's modules and pipelines made again (every cache warm)
 * cold and warm_new are split (unless SCENE_SPLIT=0): the shadow pipeline is built and drawn alone, then the main
 * pipeline is built and the whole frame drawn, so each pipeline's create and usable time is its own. repeat is always
 * one combined pass, as before.
 * The centre pixel is checked against the colour the shaders must produce, so a pipeline that silently fails cannot
 * pass as fast.
 */
#define VK_NO_PROTOTYPES
#define WIN32_LEAN_AND_MEAN
#include <vulkan/vulkan.h>
#include <windows.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "scene1_spv.h"

#define W_COLOR 1280u
#define H_COLOR 720u
#define SHADOW_DIM 1024u
#define ALBEDO_DIM 256u

/* ---- Vulkan entry points, loaded at run time ---------------------------------------------------------------- */
#define VK_GLOBAL_FNS(X) X(vkCreateInstance)
#define VK_INSTANCE_FNS(X) \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkCreateDevice) \
    X(vkGetDeviceProcAddr)
#define VK_DEVICE_FNS(X) \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkDeviceWaitIdle) X(vkCreateShaderModule) X(vkDestroyShaderModule) \
    X(vkCreateSampler) X(vkDestroySampler) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateRenderPass) X(vkDestroyRenderPass) \
    X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) X(vkCreateImage) X(vkDestroyImage) \
    X(vkGetImageMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) X(vkBindImageMemory) \
    X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateFramebuffer) X(vkDestroyFramebuffer) X(vkCreateBuffer) \
    X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkMapMemory) X(vkUnmapMemory) \
    X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) \
    X(vkEndCommandBuffer) X(vkCmdPipelineBarrier) X(vkCmdClearColorImage) X(vkCmdBeginRenderPass) \
    X(vkCmdEndRenderPass) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdBindVertexBuffers) X(vkCmdDraw) \
    X(vkCmdCopyImageToBuffer) X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCreateFence) X(vkDestroyFence) \
    X(vkWaitForFences) X(vkResetFences) X(vkQueueSubmit)

#define DECLARE_FN(name) static PFN_##name name;
static PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;
VK_GLOBAL_FNS(DECLARE_FN)
VK_INSTANCE_FNS(DECLARE_FN)
VK_DEVICE_FNS(DECLARE_FN)

static int64_t g_qpc_freq;

static double now_ms(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)g_qpc_freq;
}

#define CHECK(call)                                                                       \
    do {                                                                                  \
        VkResult r_ = (call);                                                             \
        if (r_ != VK_SUCCESS) {                                                           \
            printf("VKSCENE FAIL: %s returned %d (line %d)\n", #call, (int)r_, __LINE__); \
            fflush(stdout);                                                               \
            exit(1);                                                                      \
        }                                                                                 \
    } while (0)

/* ---- Small helpers ------------------------------------------------------------------------------------------ */
typedef struct gpu {
    VkInstance instance;
    VkPhysicalDevice phys;
    VkDevice device;
    VkQueue queue;
    uint32_t queue_family;
    VkPhysicalDeviceMemoryProperties mem_props;
} gpu_t;

static uint32_t find_memory(const gpu_t *g, uint32_t type_bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < g->mem_props.memoryTypeCount; i++) {
        if ((type_bits & (1u << i)) && (g->mem_props.memoryTypes[i].propertyFlags & want) == want) return i;
    }
    printf("VKSCENE FAIL: no memory type for bits 0x%x flags 0x%x\n", type_bits, (unsigned)want);
    exit(1);
}

typedef struct image {
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
} image_t;

static image_t make_image(const gpu_t *g, uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage,
                          VkImageAspectFlags aspect) {
    image_t im;
    memset(&im, 0, sizeof(im));
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = fmt;
    ci.extent.width = w;
    ci.extent.height = h;
    ci.extent.depth = 1;
    ci.mipLevels = 1;
    ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    CHECK(vkCreateImage(g->device, &ci, NULL, &im.image));
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(g->device, im.image, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = mr.size;
    ai.memoryTypeIndex = find_memory(g, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    CHECK(vkAllocateMemory(g->device, &ai, NULL, &im.memory));
    CHECK(vkBindImageMemory(g->device, im.image, im.memory, 0));
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = im.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = fmt;
    vi.subresourceRange.aspectMask = aspect;
    vi.subresourceRange.levelCount = 1;
    vi.subresourceRange.layerCount = 1;
    CHECK(vkCreateImageView(g->device, &vi, NULL, &im.view));
    return im;
}

typedef struct buffer {
    VkBuffer buffer;
    VkDeviceMemory memory;
    void *map;
} buffer_t;

static buffer_t make_host_buffer(const gpu_t *g, VkDeviceSize size, VkBufferUsageFlags usage) {
    buffer_t b;
    memset(&b, 0, sizeof(b));
    VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    ci.size = size;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    CHECK(vkCreateBuffer(g->device, &ci, NULL, &b.buffer));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(g->device, b.buffer, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = mr.size;
    ai.memoryTypeIndex =
        find_memory(g, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    CHECK(vkAllocateMemory(g->device, &ai, NULL, &b.memory));
    CHECK(vkBindBufferMemory(g->device, b.buffer, b.memory, 0));
    CHECK(vkMapMemory(g->device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.map));
    return b;
}

static void image_barrier(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect, VkImageLayout from,
                          VkImageLayout to, VkAccessFlags src_acc, VkAccessFlags dst_acc,
                          VkPipelineStageFlags src_stg, VkPipelineStageFlags dst_stg) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = src_acc;
    b.dstAccessMask = dst_acc;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange.aspectMask = aspect;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(cb, src_stg, dst_stg, 0, 0, NULL, 0, NULL, 1, &b);
}

static void submit_wait(const gpu_t *g, VkCommandBuffer cb, VkFence fence) {
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    CHECK(vkResetFences(g->device, 1, &fence));
    CHECK(vkQueueSubmit(g->queue, 1, &si, fence));
    CHECK(vkWaitForFences(g->device, 1, &fence, VK_TRUE, 10ull * 1000ull * 1000ull * 1000ull));
}

/* ---- The scene ---------------------------------------------------------------------------------------------- */
typedef struct scene {
    VkRenderPass rp_shadow, rp_main;
    VkFramebuffer fb_shadow, fb_main;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout layout;
    VkDescriptorSet set;
    image_t color, depth, shadow, albedo;
    buffer_t vbo, ubo, readback;
} scene_t;

typedef struct built {
    VkShaderModule shadow_vs, corridor_vs, corridor_ps;
    VkSampler sampler;
    VkPipeline pso_shadow, pso_main;
} built_t;

/* One set of the scene's three SPIR-V modules (byte lengths, 4-byte aligned). */
typedef struct spv_set {
    const unsigned char *shadow_vs, *corridor_vs, *corridor_ps;
    unsigned int shadow_vs_len, corridor_vs_len, corridor_ps_len;
} spv_set_t;

/* A copy of a VARIANT=1 module with every VARIANT_K word (shaders/scene1.hlsl) replaced by a value unique to `salt`
 * (1..4095), so no cache can have seen it. Returns NULL if the module has no VARIANT_K word. */
#define VARIANT_K_F 1.2345678e-8f
static unsigned char *unique_copy(const unsigned char *spv, unsigned int len, uint32_t salt) {
    float k = VARIANT_K_F;
    float nk = k * (1.0f + (float)salt / 1048576.0f);
    uint32_t kbits, nbits;
    memcpy(&kbits, &k, 4);
    memcpy(&nbits, &nk, 4);
    unsigned char *out = (unsigned char *)malloc(len);
    if (!out) return NULL;
    memcpy(out, spv, len);
    uint32_t patched = 0;
    for (unsigned int i = 5; i < len / 4u; i++) {
        uint32_t wv;
        memcpy(&wv, out + 4u * i, 4);
        if (wv == kbits) {
            memcpy(out + 4u * i, &nbits, 4);
            patched++;
        }
    }
    if (patched == 0) {
        free(out);
        return NULL;
    }
    return out;
}

static VkShaderModule make_module(const gpu_t *g, const unsigned char *code, unsigned int len) {
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = len;
    ci.pCode = (const uint32_t *)(const void *)code;
    VkShaderModule m;
    CHECK(vkCreateShaderModule(g->device, &ci, NULL, &m));
    return m;
}

static VkPipeline make_pipeline(const gpu_t *g, const scene_t *s, VkRenderPass rp, VkShaderModule vs,
                                const char *vs_entry, VkShaderModule ps, const char *ps_entry, int shadow) {
    VkPipelineShaderStageCreateInfo st[2];
    memset(st, 0, sizeof(st));
    st[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    st[0].module = vs;
    st[0].pName = vs_entry;
    st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    st[1].module = ps;
    st[1].pName = ps_entry;

    VkVertexInputBindingDescription vb = {0, 32u, VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription va[3] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
        {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12},
        {2, 0, VK_FORMAT_R32G32_SFLOAT, 24},
    };
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &vb;
    vi.vertexAttributeDescriptionCount = 3;
    vi.pVertexAttributeDescriptions = va;
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    if (shadow) {
        /* The old scene's shadow-pass depth bias: constant 2.0, slope 1.5, clamp 0.01. */
        rs.depthBiasEnable = VK_TRUE;
        rs.depthBiasConstantFactor = 2.0f;
        rs.depthBiasSlopeFactor = 1.5f;
        rs.depthBiasClamp = 0.01f;
    }
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = VK_TRUE;
    ds.depthWriteEnable = VK_TRUE;
    ds.depthCompareOp = VK_COMPARE_OP_LESS;
    VkPipelineColorBlendAttachmentState cba;
    memset(&cba, 0, sizeof(cba));
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                         VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = shadow ? 0u : 1u;
    cb.pAttachments = shadow ? NULL : &cba;
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = 2;
    dy.pDynamicStates = dyn;

    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.stageCount = ps ? 2u : 1u;
    ci.pStages = st;
    ci.pVertexInputState = &vi;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vp;
    ci.pRasterizationState = &rs;
    ci.pMultisampleState = &ms;
    ci.pDepthStencilState = &ds;
    ci.pColorBlendState = &cb;
    ci.pDynamicState = &dy;
    ci.layout = s->layout;
    ci.renderPass = rp;
    VkPipeline p;
    CHECK(vkCreateGraphicsPipelines(g->device, VK_NULL_HANDLE, 1, &ci, NULL, &p));
    return p;
}

static void make_sampler(const gpu_t *g, built_t *b) {
    VkSamplerCreateInfo sc = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sc.magFilter = VK_FILTER_LINEAR;
    sc.minFilter = VK_FILTER_LINEAR;
    sc.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sc.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sc.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sc.maxAnisotropy = 1.0f;
    sc.maxLod = 32.0f;
    CHECK(vkCreateSampler(g->device, &sc, NULL, &b->sampler));
}

static void build_shadow(const gpu_t *g, const scene_t *s, const spv_set_t *v, built_t *b) {
    b->shadow_vs = make_module(g, v->shadow_vs, v->shadow_vs_len);
    b->pso_shadow = make_pipeline(g, s, s->rp_shadow, b->shadow_vs, "shadow_vs", VK_NULL_HANDLE, NULL, 1);
}

static void build_main(const gpu_t *g, const scene_t *s, const spv_set_t *v, built_t *b) {
    b->corridor_vs = make_module(g, v->corridor_vs, v->corridor_vs_len);
    b->corridor_ps = make_module(g, v->corridor_ps, v->corridor_ps_len);
    b->pso_main = make_pipeline(g, s, s->rp_main, b->corridor_vs, "corridor_vs", b->corridor_ps, "corridor_ps", 0);
}

/* The timed part: everything the old benchmark's "Sampler + Shader Compile" covered. */
static void build_pipelines(const gpu_t *g, const scene_t *s, const spv_set_t *v, built_t *b) {
    b->shadow_vs = make_module(g, v->shadow_vs, v->shadow_vs_len);
    b->corridor_vs = make_module(g, v->corridor_vs, v->corridor_vs_len);
    b->corridor_ps = make_module(g, v->corridor_ps, v->corridor_ps_len);
    make_sampler(g, b);
    b->pso_shadow = make_pipeline(g, s, s->rp_shadow, b->shadow_vs, "shadow_vs", VK_NULL_HANDLE, NULL, 1);
    b->pso_main = make_pipeline(g, s, s->rp_main, b->corridor_vs, "corridor_vs", b->corridor_ps, "corridor_ps", 0);
}

static void bind_sampler(const gpu_t *g, const scene_t *s, VkSampler smp) {
    VkDescriptorBufferInfo bi = {s->ubo.buffer, 0, 256};
    VkDescriptorImageInfo ii[3] = {
        {VK_NULL_HANDLE, s->albedo.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {VK_NULL_HANDLE, s->shadow.view, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL},
        {smp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED},
    };
    VkWriteDescriptorSet w[4];
    memset(w, 0, sizeof(w));
    for (uint32_t i = 0; i < 4; i++) {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w[i].dstSet = s->set;
        w[i].dstBinding = i;
        w[i].descriptorCount = 1;
    }
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    w[0].pBufferInfo = &bi;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    w[1].pImageInfo = &ii[0];
    w[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    w[2].pImageInfo = &ii[1];
    w[3].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    w[3].pImageInfo = &ii[2];
    vkUpdateDescriptorSets(g->device, 4, w, 0, NULL);
}

static void record_shadow_pass(const scene_t *s, const built_t *b, VkCommandBuffer cb) {
    VkDeviceSize zero = 0;
    VkClearValue clr_shadow;
    clr_shadow.depthStencil.depth = 1.0f;
    clr_shadow.depthStencil.stencil = 0;
    VkRenderPassBeginInfo rb = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rb.renderPass = s->rp_shadow;
    rb.framebuffer = s->fb_shadow;
    rb.renderArea.extent.width = SHADOW_DIM;
    rb.renderArea.extent.height = SHADOW_DIM;
    rb.clearValueCount = 1;
    rb.pClearValues = &clr_shadow;
    vkCmdBeginRenderPass(cb, &rb, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport v = {0.0f, 0.0f, (float)SHADOW_DIM, (float)SHADOW_DIM, 0.0f, 1.0f};
    VkRect2D sc = {{0, 0}, {SHADOW_DIM, SHADOW_DIM}};
    vkCmdSetViewport(cb, 0, 1, &v);
    vkCmdSetScissor(cb, 0, 1, &sc);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, b->pso_shadow);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s->layout, 0, 1, &s->set, 0, NULL);
    vkCmdBindVertexBuffers(cb, 0, 1, &s->vbo.buffer, &zero);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRenderPass(cb);
}

/* The shadow pass alone: what the split passes draw once the shadow pipeline exists. */
static void record_shadow_only(const scene_t *s, const built_t *b, VkCommandBuffer cb) {
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(vkBeginCommandBuffer(cb, &bi));
    record_shadow_pass(s, b, cb);
    CHECK(vkEndCommandBuffer(cb));
}

/* One frame: the shadow pass, then the lit pass that samples it, then the centre pixel copied out. */
static void record_frame(const scene_t *s, const built_t *b, VkCommandBuffer cb) {
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(vkBeginCommandBuffer(cb, &bi));
    VkDeviceSize zero = 0;
    record_shadow_pass(s, b, cb);

    VkRenderPassBeginInfo rb = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    VkClearValue clr_main[2];
    clr_main[0].color.float32[0] = 0.04f;
    clr_main[0].color.float32[1] = 0.06f;
    clr_main[0].color.float32[2] = 0.11f;
    clr_main[0].color.float32[3] = 1.0f;
    clr_main[1].depthStencil.depth = 1.0f;
    clr_main[1].depthStencil.stencil = 0;
    rb.renderPass = s->rp_main;
    rb.framebuffer = s->fb_main;
    rb.renderArea.extent.width = W_COLOR;
    rb.renderArea.extent.height = H_COLOR;
    rb.clearValueCount = 2;
    rb.pClearValues = clr_main;
    vkCmdBeginRenderPass(cb, &rb, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport v2 = {0.0f, 0.0f, (float)W_COLOR, (float)H_COLOR, 0.0f, 1.0f};
    VkRect2D sc2 = {{0, 0}, {W_COLOR, H_COLOR}};
    vkCmdSetViewport(cb, 0, 1, &v2);
    vkCmdSetScissor(cb, 0, 1, &sc2);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, b->pso_main);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s->layout, 0, 1, &s->set, 0, NULL);
    vkCmdBindVertexBuffers(cb, 0, 1, &s->vbo.buffer, &zero);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRenderPass(cb);

    VkBufferImageCopy cp;
    memset(&cp, 0, sizeof(cp));
    cp.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    cp.imageSubresource.layerCount = 1;
    cp.imageOffset.x = (int32_t)(W_COLOR / 2u);
    cp.imageOffset.y = (int32_t)(H_COLOR / 2u);
    cp.imageExtent.width = 1;
    cp.imageExtent.height = 1;
    cp.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(cb, s->color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s->readback.buffer, 1, &cp);
    VkBufferMemoryBarrier hb = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    hb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    hb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    hb.buffer = s->readback.buffer;
    hb.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1, &hb, 0, NULL);
    CHECK(vkEndCommandBuffer(cb));
}

/* The colour the shaders must give the centre pixel with this scene's identity matrices and grey albedo:
 * 0.6 * (0.14 + 0.45 * 0.92) = 0.332, about 85 of 255 in every channel (rim light is ~0 facing the camera). */
static int pixel_ok(const uint8_t *bgra) {
    for (int c = 0; c < 3; c++) {
        if (bgra[c] < 60 || bgra[c] > 110) return 0;
    }
    return 1;
}

static void make_scene(const gpu_t *g, scene_t *s, VkCommandBuffer setup_cb, VkFence fence) {
    memset(s, 0, sizeof(*s));
    s->color = make_image(g, W_COLOR, H_COLOR, VK_FORMAT_B8G8R8A8_UNORM,
                          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                          VK_IMAGE_ASPECT_COLOR_BIT);
    s->depth = make_image(g, W_COLOR, H_COLOR, VK_FORMAT_D32_SFLOAT_S8_UINT,
                          VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                          VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
    s->shadow = make_image(g, SHADOW_DIM, SHADOW_DIM, VK_FORMAT_D32_SFLOAT,
                           VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                           VK_IMAGE_ASPECT_DEPTH_BIT);
    s->albedo = make_image(g, ALBEDO_DIM, ALBEDO_DIM, VK_FORMAT_R8G8B8A8_UNORM,
                           VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT);

    /* One full-screen triangle at depth 0.5 facing the camera: pos, normal, uv (32 bytes each). */
    s->vbo = make_host_buffer(g, 96, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    const float verts[24] = {
        -1.0f, -1.0f, 0.5f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
        3.0f,  -1.0f, 0.5f, 0.0f, 0.0f, 1.0f, 2.0f, 0.0f,
        -1.0f, 3.0f,  0.5f, 0.0f, 0.0f, 1.0f, 0.0f, 2.0f,
    };
    memcpy(s->vbo.map, verts, sizeof(verts));
    /* Frame uniforms: three identity matrices, camera, light direction, params (240 bytes). */
    s->ubo = make_host_buffer(g, 256, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    float u[64];
    memset(u, 0, sizeof(u));
    for (int m = 0; m < 3; m++) {
        for (int d = 0; d < 4; d++) u[m * 16 + d * 5] = 1.0f;
    }
    const float tail[12] = {0.0f, 0.4f, 3.8f, 0.0f, -0.35f, -0.82f, -0.45f, 0.0f, 0.0f, 1280.0f, 720.0f, 0.0f};
    memcpy(&u[48], tail, sizeof(tail));
    memcpy(s->ubo.map, u, sizeof(u));
    s->readback = make_host_buffer(g, 256, VK_BUFFER_USAGE_TRANSFER_DST_BIT);

    /* Render passes: the shadow map ends readable by the lit pass; the colour target ends ready to copy out. */
    VkAttachmentDescription sa;
    memset(&sa, 0, sizeof(sa));
    sa.format = VK_FORMAT_D32_SFLOAT;
    sa.samples = VK_SAMPLE_COUNT_1_BIT;
    sa.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    sa.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    sa.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    sa.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    sa.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    sa.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    VkAttachmentReference sref = {0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription ssub;
    memset(&ssub, 0, sizeof(ssub));
    ssub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    ssub.pDepthStencilAttachment = &sref;
    VkSubpassDependency sdep = {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, 0};
    VkRenderPassCreateInfo rci = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rci.attachmentCount = 1;
    rci.pAttachments = &sa;
    rci.subpassCount = 1;
    rci.pSubpasses = &ssub;
    rci.dependencyCount = 1;
    rci.pDependencies = &sdep;
    CHECK(vkCreateRenderPass(g->device, &rci, NULL, &s->rp_shadow));

    VkAttachmentDescription ma[2];
    memset(ma, 0, sizeof(ma));
    ma[0].format = VK_FORMAT_B8G8R8A8_UNORM;
    ma[0].samples = VK_SAMPLE_COUNT_1_BIT;
    ma[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    ma[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    ma[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    ma[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    ma[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ma[0].finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    ma[1] = ma[0];
    ma[1].format = VK_FORMAT_D32_SFLOAT_S8_UINT;
    ma[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    ma[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    ma[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkAttachmentReference cref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference dref = {1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription msub;
    memset(&msub, 0, sizeof(msub));
    msub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    msub.colorAttachmentCount = 1;
    msub.pColorAttachments = &cref;
    msub.pDepthStencilAttachment = &dref;
    VkSubpassDependency mdep = {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                VK_ACCESS_TRANSFER_READ_BIT, 0};
    rci.attachmentCount = 2;
    rci.pAttachments = ma;
    rci.pSubpasses = &msub;
    rci.pDependencies = &mdep;
    CHECK(vkCreateRenderPass(g->device, &rci, NULL, &s->rp_main));

    VkFramebufferCreateInfo fci = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fci.renderPass = s->rp_shadow;
    fci.attachmentCount = 1;
    fci.pAttachments = &s->shadow.view;
    fci.width = SHADOW_DIM;
    fci.height = SHADOW_DIM;
    fci.layers = 1;
    CHECK(vkCreateFramebuffer(g->device, &fci, NULL, &s->fb_shadow));
    VkImageView mviews[2] = {s->color.view, s->depth.view};
    fci.renderPass = s->rp_main;
    fci.attachmentCount = 2;
    fci.pAttachments = mviews;
    fci.width = W_COLOR;
    fci.height = H_COLOR;
    CHECK(vkCreateFramebuffer(g->device, &fci, NULL, &s->fb_main));

    VkDescriptorSetLayoutBinding lb[4] = {
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
        {2, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
        {3, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
    };
    VkDescriptorSetLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 4;
    lci.pBindings = lb;
    CHECK(vkCreateDescriptorSetLayout(g->device, &lci, NULL, &s->dsl));
    VkPipelineLayoutCreateInfo plci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &s->dsl;
    CHECK(vkCreatePipelineLayout(g->device, &plci, NULL, &s->layout));
    VkDescriptorPoolSize ps[3] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2}, {VK_DESCRIPTOR_TYPE_SAMPLER, 1}};
    VkDescriptorPoolCreateInfo pci = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = 1;
    pci.poolSizeCount = 3;
    pci.pPoolSizes = ps;
    VkDescriptorPool pool;
    CHECK(vkCreateDescriptorPool(g->device, &pci, NULL, &pool));
    VkDescriptorSetAllocateInfo dai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dai.descriptorPool = pool;
    dai.descriptorSetCount = 1;
    dai.pSetLayouts = &s->dsl;
    CHECK(vkAllocateDescriptorSets(g->device, &dai, &s->set));

    /* The albedo texture filled with grey (0.6) and left readable by the lit pass. */
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(vkBeginCommandBuffer(setup_cb, &bi));
    image_barrier(setup_cb, s->albedo.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                  VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkClearColorValue grey = {{0.6f, 0.6f, 0.6f, 1.0f}};
    VkImageSubresourceRange rr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(setup_cb, s->albedo.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &grey, 1, &rr);
    image_barrier(setup_cb, s->albedo.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                  VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    CHECK(vkEndCommandBuffer(setup_cb));
    submit_wait(g, setup_cb, fence);
}

static void destroy_built(const gpu_t *g, built_t *b) {
    vkDestroyPipeline(g->device, b->pso_shadow, NULL);
    vkDestroyPipeline(g->device, b->pso_main, NULL);
    vkDestroySampler(g->device, b->sampler, NULL);
    vkDestroyShaderModule(g->device, b->shadow_vs, NULL);
    vkDestroyShaderModule(g->device, b->corridor_vs, NULL);
    vkDestroyShaderModule(g->device, b->corridor_ps, NULL);
}

/* Builds the pipelines, then draws with them once; prints create, usable and frame times and the pixel check. */
static int timed_pass(const char *label, const gpu_t *g, const scene_t *s, const spv_set_t *v, built_t *b,
                      VkCommandBuffer cb, VkFence fence) {
    memset((uint8_t *)s->readback.map, 0, 4);
    double t0 = now_ms();
    build_pipelines(g, s, v, b);
    double t_created = now_ms();
    bind_sampler(g, s, b->sampler);
    record_frame(s, b, cb);
    submit_wait(g, cb, fence);
    double t_usable = now_ms();
    uint8_t px[4];
    memcpy(px, s->readback.map, 4);
    double t_f0 = now_ms();
    submit_wait(g, cb, fence);
    double t_f1 = now_ms();
    int ok = pixel_ok(px);
    printf("VKSCENE %-6s create_ms=%.3f usable_ms=%.3f frame_ms=%.3f pixel_bgra=%u,%u,%u,%u expected~85,85,85 %s\n",
           label, t_created - t0, t_usable - t0, t_f1 - t_f0, px[0], px[1], px[2], px[3], ok ? "PIXEL_OK" : "PIXEL_WRONG");
    fflush(stdout);
    return ok;
}

/* The same work one pipeline at a time: the shadow pipeline (with the sampler) is built and its pass drawn and
 * finished, then the main pipeline is built and the whole frame drawn. Each pipeline's usable time runs from the
 * start of its own creation until its draw has finished on the GPU. */
static int split_pass(const char *label, const gpu_t *g, const scene_t *s, const spv_set_t *v, built_t *b,
                      VkCommandBuffer cb_shadow, VkCommandBuffer cb_frame, VkFence fence) {
    memset((uint8_t *)s->readback.map, 0, 4);
    double t0 = now_ms();
    make_sampler(g, b);
    build_shadow(g, s, v, b);
    double t_shadow_created = now_ms();
    bind_sampler(g, s, b->sampler);
    record_shadow_only(s, b, cb_shadow);
    submit_wait(g, cb_shadow, fence);
    double t_shadow_usable = now_ms();
    build_main(g, s, v, b);
    double t_main_created = now_ms();
    record_frame(s, b, cb_frame);
    submit_wait(g, cb_frame, fence);
    double t_main_usable = now_ms();
    uint8_t px[4];
    memcpy(px, s->readback.map, 4);
    double t_f0 = now_ms();
    submit_wait(g, cb_frame, fence);
    double t_f1 = now_ms();
    int ok = pixel_ok(px);
    printf("VKSCENE %-8s split shadow_create_ms=%.3f shadow_usable_ms=%.3f main_create_ms=%.3f main_usable_ms=%.3f "
           "total_usable_ms=%.3f frame_ms=%.3f pixel_bgra=%u,%u,%u,%u %s\n",
           label, t_shadow_created - t0, t_shadow_usable - t0, t_main_created - t_shadow_usable,
           t_main_usable - t_shadow_usable, t_main_usable - t0, t_f1 - t_f0, px[0], px[1], px[2], px[3],
           ok ? "PIXEL_OK" : "PIXEL_WRONG");
    fflush(stdout);
    return ok;
}

int main(void) {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_qpc_freq = f.QuadPart;

    double t_load0 = now_ms();
    HMODULE lib = LoadLibraryA("vulkan-1.dll");
    if (!lib) {
        printf("VKSCENE FAIL: LoadLibrary(vulkan-1.dll) error %lu\n", (unsigned long)GetLastError());
        return 1;
    }
    vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(lib, "vkGetInstanceProcAddr");
    if (!vkGetInstanceProcAddr) {
        printf("VKSCENE FAIL: vulkan-1.dll has no vkGetInstanceProcAddr\n");
        return 1;
    }
#define LOAD_GLOBAL(name) name = (PFN_##name)vkGetInstanceProcAddr(VK_NULL_HANDLE, #name);
    VK_GLOBAL_FNS(LOAD_GLOBAL)

    gpu_t g;
    memset(&g, 0, sizeof(g));
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "vk_compile_scene";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    CHECK(vkCreateInstance(&ici, NULL, &g.instance));
#define LOAD_INSTANCE(name)                                                    \
    name = (PFN_##name)vkGetInstanceProcAddr(g.instance, #name);               \
    if (!name) {                                                               \
        printf("VKSCENE FAIL: missing %s\n", #name);                           \
        return 1;                                                              \
    }
    VK_INSTANCE_FNS(LOAD_INSTANCE)

    uint32_t n = 1;
    VkResult er = vkEnumeratePhysicalDevices(g.instance, &n, &g.phys);
    if ((er != VK_SUCCESS && er != VK_INCOMPLETE) || n == 0) {
        printf("VKSCENE FAIL: no physical device (%d)\n", (int)er);
        return 1;
    }
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(g.phys, &props);
    vkGetPhysicalDeviceMemoryProperties(g.phys, &g.mem_props);
    uint32_t qn = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g.phys, &qn, NULL);
    VkQueueFamilyProperties qf[16];
    if (qn > 16) qn = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(g.phys, &qn, qf);
    g.queue_family = UINT32_MAX;
    for (uint32_t i = 0; i < qn; i++) {
        if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            g.queue_family = i;
            break;
        }
    }
    if (g.queue_family == UINT32_MAX) {
        printf("VKSCENE FAIL: no graphics queue\n");
        return 1;
    }
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = g.queue_family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    CHECK(vkCreateDevice(g.phys, &dci, NULL, &g.device));
#define LOAD_DEVICE(name)                                                      \
    name = (PFN_##name)vkGetDeviceProcAddr(g.device, #name);                   \
    if (!name) {                                                               \
        printf("VKSCENE FAIL: missing %s\n", #name);                           \
        return 1;                                                              \
    }
    VK_DEVICE_FNS(LOAD_DEVICE)
    vkGetDeviceQueue(g.device, g.queue_family, 0, &g.queue);
    double t_dev = now_ms();
    printf("VKSCENE device: \"%s\" api=%u.%u.%u driver=0x%x vendor=0x%x startup_ms=%.1f\n", props.deviceName,
           VK_API_VERSION_MAJOR(props.apiVersion), VK_API_VERSION_MINOR(props.apiVersion),
           VK_API_VERSION_PATCH(props.apiVersion), props.driverVersion, props.vendorID, t_dev - t_load0);
    printf("VKSCENE shaders: spirv_bytes shadow_vs=%u corridor_vs=%u corridor_ps=%u (dxc from scene1.hlsl)\n",
           g_spv_shadow_vs_len, g_spv_corridor_vs_len, g_spv_corridor_ps_len);
    fflush(stdout);

    VkCommandPoolCreateInfo cpci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = g.queue_family;
    VkCommandPool cpool;
    CHECK(vkCreateCommandPool(g.device, &cpci, NULL, &cpool));
    VkCommandBuffer cbs[6];
    VkCommandBufferAllocateInfo cbai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cbai.commandPool = cpool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 6;
    CHECK(vkAllocateCommandBuffers(g.device, &cbai, cbs));
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    CHECK(vkCreateFence(g.device, &fci, NULL, &fence));

    scene_t s;
    make_scene(&g, &s, cbs[0], fence);

    spv_set_t base = {g_spv_shadow_vs, g_spv_corridor_vs, g_spv_corridor_ps,
                      g_spv_shadow_vs_len, g_spv_corridor_vs_len, g_spv_corridor_ps_len};
    LARGE_INTEGER salt_t;
    QueryPerformanceCounter(&salt_t);
    uint32_t salt = (uint32_t)(salt_t.QuadPart % 4095) + 1u;
    unsigned char *u_svs = unique_copy(g_spv_shadow_vs_v, g_spv_shadow_vs_v_len, salt);
    unsigned char *u_cvs = unique_copy(g_spv_corridor_vs_v, g_spv_corridor_vs_v_len, salt);
    unsigned char *u_cps = unique_copy(g_spv_corridor_ps_v, g_spv_corridor_ps_v_len, salt);
    if (!u_svs || !u_cvs || !u_cps) {
        printf("VKSCENE FAIL: a VARIANT=1 module has no VARIANT_K constant to rewrite\n");
        return 1;
    }
    spv_set_t uniq = {u_svs, u_cvs, u_cps, g_spv_shadow_vs_v_len, g_spv_corridor_vs_v_len, g_spv_corridor_ps_v_len};
    const char *split_env = getenv("SCENE_SPLIT");
    int split = !(split_env && split_env[0] == '0');
    printf("VKSCENE passes: cold, warm_new (variant salt %u), repeat; split=%d\n", salt, split);
    fflush(stdout);

    built_t cold, warm, repeat;
    memset(&cold, 0, sizeof(cold));
    memset(&warm, 0, sizeof(warm));
    memset(&repeat, 0, sizeof(repeat));
    int ok_cold = split ? split_pass("cold", &g, &s, &base, &cold, cbs[1], cbs[2], fence)
                        : timed_pass("cold", &g, &s, &base, &cold, cbs[1], fence);
    int ok_warm = split ? split_pass("warm_new", &g, &s, &uniq, &warm, cbs[3], cbs[4], fence)
                        : timed_pass("warm_new", &g, &s, &uniq, &warm, cbs[3], fence);
    int ok_rep = timed_pass("repeat", &g, &s, &base, &repeat, cbs[5], fence);
    ok_rep = ok_rep && ok_warm;

    CHECK(vkDeviceWaitIdle(g.device));
    destroy_built(&g, &cold);
    destroy_built(&g, &warm);
    destroy_built(&g, &repeat);
    free(u_svs);
    free(u_cvs);
    free(u_cps);
    vkDestroyFence(g.device, fence, NULL);
    vkDestroyCommandPool(g.device, cpool, NULL);
    vkDestroyDevice(g.device, NULL);
    vkDestroyInstance(g.instance, NULL);
    printf("VKSCENE done: %s\n", (ok_cold && ok_rep) ? "PASS" : "FAIL (a frame did not draw what the shaders must)");
    fflush(stdout);
    return (ok_cold && ok_rep) ? 0 : 3;
}
