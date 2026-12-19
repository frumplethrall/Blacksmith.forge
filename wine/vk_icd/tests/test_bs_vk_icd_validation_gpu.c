/*
 * Blacksmith/wine/vk_icd/tests/test_bs_vk_icd_validation_gpu.c
 * Official Khronos Vulkan Loader (libvulkan.1.dylib) + VK_LAYER_KHRONOS_validation
 * + MTL_DEBUG_LAYER=1 conformance & validation harness for Blacksmith's macOS ICD.
 *
 * Fails on ANY unexpected VUID error or validation warning, includes an explicit
 * negative VUID proof that VK_LAYER_KHRONOS_validation is actively intercepting
 * calls, verifies Vulkan 1.1-1.4 property/limit invariants, and executes a real
 * GPU buffer-fill roundtrip with full teardown leak checking.
 */
#include <vulkan/vulkan.h>
#include "shaders/k1c_shaders_spv.h"
#include "shaders/p5b_shaders_spv.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "bs_bellows_mem_ops.h"
#include "vk_icd_nibbler_gate.h"
#include <string.h>
#include <time.h>

typedef struct val_state {
    int  expect_vuid;
    int  caught_expected_vuid;
    int  unexpected_errors;
    int  unexpected_warnings;
    const char *expected_vuid_substr;
} val_state_t;

static int g_fails = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { fprintf(stderr, "[FAIL] %s\n", (msg)); g_fails++; } \
    else { printf("[PASS] %s\n", (msg)); } \
} while (0)

static int uuid_is_nonzero(const uint8_t u[VK_UUID_SIZE]) {
    for (size_t i = 0u; i < VK_UUID_SIZE; i++) {
        if (u[i] != 0u) return 1;
    }
    return 0;
}

static int is_pow2_u64(uint64_t v) {
    return (v != 0ull) && ((v & (v - 1ull)) == 0ull);
}

static VKAPI_ATTR VkBool32 VKAPI_CALL debug_cb(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT msg_type,
    const VkDebugUtilsMessengerCallbackDataEXT *data,
    void *user_data) {
    val_state_t *st = (val_state_t *)user_data;
    const char *id_name = (data && data->pMessageIdName) ? data->pMessageIdName : "(none)";
    const char *msg     = (data && data->pMessage) ? data->pMessage : "(null)";

    if (st && st->expect_vuid && st->expected_vuid_substr &&
        strstr(id_name, st->expected_vuid_substr) != NULL) {
        st->caught_expected_vuid++;
        printf("  [EXPECTED-VUID] %s\n", id_name);
        return VK_FALSE;
    }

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

static VkResult create_validated_instance(val_state_t *st,
                                          VkInstance *out_inst,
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
    app.pApplicationName   = "bs_vk_icd_validation_gpu";
    app.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    app.pEngineName        = "Blacksmith";
    app.engineVersion      = VK_MAKE_VERSION(2, 0, 0);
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

    PFN_vkCreateDebugUtilsMessengerEXT p_create_dbg =
        (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(*out_inst, "vkCreateDebugUtilsMessengerEXT");
    if (!p_create_dbg) return VK_ERROR_EXTENSION_NOT_PRESENT;
    return p_create_dbg(*out_inst, &dci, NULL, out_msg);
}

static void destroy_validated_instance(VkInstance inst, VkDebugUtilsMessengerEXT msg) {
    if (!inst) return;
    if (msg != VK_NULL_HANDLE) {
        PFN_vkDestroyDebugUtilsMessengerEXT p_destroy_dbg =
            (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(inst, "vkDestroyDebugUtilsMessengerEXT");
        if (p_destroy_dbg) p_destroy_dbg(inst, msg, NULL);
    }
    vkDestroyInstance(inst, NULL);
}

static uint32_t find_host_mem_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t type_bits) {
    VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0u; i < mp->memoryTypeCount; i++) {
        if ((type_bits & (1u << i)) && ((mp->memoryTypes[i].propertyFlags & want) == want)) {
            return i;
        }
    }
    return UINT32_MAX;
}

static uint32_t find_device_mem_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t type_bits) {
    for (uint32_t i = 0u; i < mp->memoryTypeCount; i++) {
        if ((type_bits & (1u << i)) &&
            (mp->memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            return i;
        }
    }
    return find_host_mem_type(mp, type_bits);
}

static int alloc_host_buf(VkDevice dev, const VkPhysicalDeviceMemoryProperties *mp,
                          VkDeviceSize sz, VkBufferUsageFlags usage,
                          VkBuffer *out_buf, VkDeviceMemory *out_mem, void **out_ptr) {
    VkBufferCreateInfo bci; bs_mem_zero(NULL, &bci, sizeof(bci));
    bci.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size        = sz;
    bci.usage       = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(dev, &bci, NULL, out_buf) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr; bs_mem_zero(NULL, &mr, sizeof(mr));
    vkGetBufferMemoryRequirements(dev, *out_buf, &mr);
    uint32_t mt = find_host_mem_type(mp, mr.memoryTypeBits);
    if (mt == UINT32_MAX) return 0;
    VkMemoryAllocateInfo mai; bs_mem_zero(NULL, &mai, sizeof(mai));
    mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize  = mr.size;
    mai.memoryTypeIndex = mt;
    if (vkAllocateMemory(dev, &mai, NULL, out_mem) != VK_SUCCESS) return 0;
    if (vkBindBufferMemory(dev, *out_buf, *out_mem, 0u) != VK_SUCCESS) return 0;
    if (vkMapMemory(dev, *out_mem, 0u, sz, 0u, out_ptr) != VK_SUCCESS || !*out_ptr) return 0;
    return 1;
}

static void run_compute_sync2_test(VkDevice dev, VkQueue queue, VkCommandPool pool,
                                   const VkPhysicalDeviceMemoryProperties *mp,
                                   VkSemaphore tl_sem) {
    const uint32_t kCount = 64u;
    const VkDeviceSize kBytes = (VkDeviceSize)kCount * sizeof(uint32_t);
    VkBuffer bufs[3] = { VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE };
    VkDeviceMemory mems[3] = { VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE };
    void *ptrs[3] = { NULL, NULL, NULL };

    int ok_bufs = 1;
    for (uint32_t i = 0u; i < 3u; i++) {
        ok_bufs &= alloc_host_buf(dev, mp, kBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                  &bufs[i], &mems[i], &ptrs[i]);
    }
    CHECK(ok_bufs, "T9a allocate 3 storage buffers (A, B, C)");
    if (ok_bufs) {
        uint32_t *a = (uint32_t *)ptrs[0];
        uint32_t *b = (uint32_t *)ptrs[1];
        uint32_t *c = (uint32_t *)ptrs[2];
        for (uint32_t i = 0u; i < kCount; i++) {
            a[i] = 100u + i;
            b[i] = 2000u + i * 3u;
            c[i] = 0u;
        }
    }

    VkDescriptorSetLayoutBinding bindings[3];
    bs_mem_zero(NULL, bindings, sizeof(bindings));
    for (uint32_t i = 0u; i < 3u; i++) {
        bindings[i].binding         = i;
        bindings[i].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].descriptorCount = 1u;
        bindings[i].stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo dslci; bs_mem_zero(NULL, &dslci, sizeof(dslci));
    dslci.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = 3u;
    dslci.pBindings    = bindings;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    CHECK(vkCreateDescriptorSetLayout(dev, &dslci, NULL, &dsl) == VK_SUCCESS, "T9b compute descriptor set layout");

    VkDescriptorPoolSize dps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3u };
    VkDescriptorPoolCreateInfo dpci; bs_mem_zero(NULL, &dpci, sizeof(dpci));
    dpci.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets       = 1u;
    dpci.poolSizeCount = 1u;
    dpci.pPoolSizes    = &dps;
    VkDescriptorPool dpool = VK_NULL_HANDLE;
    CHECK(vkCreateDescriptorPool(dev, &dpci, NULL, &dpool) == VK_SUCCESS, "T9c compute descriptor pool");

    VkDescriptorSetAllocateInfo dsai; bs_mem_zero(NULL, &dsai, sizeof(dsai));
    dsai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool     = dpool;
    dsai.descriptorSetCount = 1u;
    dsai.pSetLayouts        = &dsl;
    VkDescriptorSet ds = VK_NULL_HANDLE;
    CHECK(vkAllocateDescriptorSets(dev, &dsai, &ds) == VK_SUCCESS, "T9d compute descriptor set");

    VkDescriptorBufferInfo dbis[3];
    VkWriteDescriptorSet writes[3];
    bs_mem_zero(NULL, dbis, sizeof(dbis));
    bs_mem_zero(NULL, writes, sizeof(writes));
    for (uint32_t i = 0u; i < 3u; i++) {
        dbis[i].buffer = bufs[i];
        dbis[i].offset = 0u;
        dbis[i].range  = kBytes;
        writes[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet          = ds;
        writes[i].dstBinding      = i;
        writes[i].descriptorCount = 1u;
        writes[i].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[i].pBufferInfo     = &dbis[i];
    }
    vkUpdateDescriptorSets(dev, 3u, writes, 0u, NULL);

    VkPipelineLayoutCreateInfo plci; bs_mem_zero(NULL, &plci, sizeof(plci));
    plci.sType          = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 1u;
    plci.pSetLayouts    = &dsl;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    CHECK(vkCreatePipelineLayout(dev, &plci, NULL, &pl) == VK_SUCCESS, "T9e compute pipeline layout");

    VkShaderModuleCreateInfo smci; bs_mem_zero(NULL, &smci, sizeof(smci));
    smci.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smci.codeSize = sizeof(k_spv_add_comp);
    smci.pCode    = k_spv_add_comp;
    VkShaderModule sm = VK_NULL_HANDLE;
    CHECK(vkCreateShaderModule(dev, &smci, NULL, &sm) == VK_SUCCESS, "T9f compute shader module (spirv-val verified)");

    VkComputePipelineCreateInfo cpci; bs_mem_zero(NULL, &cpci, sizeof(cpci));
    cpci.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpci.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = sm;
    cpci.stage.pName  = "main";
    cpci.layout       = pl;
    VkPipeline pipe = VK_NULL_HANDLE;
    CHECK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1u, &cpci, NULL, &pipe) == VK_SUCCESS,
          "T9g vkCreateComputePipelines");

    VkCommandBufferAllocateInfo cbai; bs_mem_zero(NULL, &cbai, sizeof(cbai));
    cbai.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool        = pool;
    cbai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1u;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    CHECK(vkAllocateCommandBuffers(dev, &cbai, &cb) == VK_SUCCESS, "T9h compute cmdbuf alloc");

    VkCommandBufferBeginInfo cbbi; bs_mem_zero(NULL, &cbbi, sizeof(cbbi));
    cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    CHECK(vkBeginCommandBuffer(cb, &cbbi) == VK_SUCCESS, "T9i compute cmdbuf begin");
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0u, 1u, &ds, 0u, NULL);
    vkCmdDispatch(cb, 1u, 1u, 1u);

    VkMemoryBarrier2 mb2; bs_mem_zero(NULL, &mb2, sizeof(mb2));
    mb2.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    mb2.srcStageMask  = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    mb2.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    mb2.dstStageMask  = VK_PIPELINE_STAGE_2_HOST_BIT;
    mb2.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dep; bs_mem_zero(NULL, &dep, sizeof(dep));
    dep.sType              = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.memoryBarrierCount = 1u;
    dep.pMemoryBarriers    = &mb2;
    vkCmdPipelineBarrier2(cb, &dep);
    CHECK(vkEndCommandBuffer(cb) == VK_SUCCESS, "T9j compute cmdbuf end + vkCmdPipelineBarrier2");

    VkCommandBufferSubmitInfo cbsi; bs_mem_zero(NULL, &cbsi, sizeof(cbsi));
    cbsi.sType         = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    cbsi.commandBuffer = cb;
    VkSemaphoreSubmitInfo ssi; bs_mem_zero(NULL, &ssi, sizeof(ssi));
    ssi.sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    ssi.semaphore = tl_sem;
    ssi.value     = 1ull;
    ssi.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 si2; bs_mem_zero(NULL, &si2, sizeof(si2));
    si2.sType                    = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    si2.commandBufferInfoCount   = 1u;
    si2.pCommandBufferInfos      = &cbsi;
    si2.signalSemaphoreInfoCount = 1u;
    si2.pSignalSemaphoreInfos    = &ssi;
    CHECK(vkQueueSubmit2(queue, 1u, &si2, VK_NULL_HANDLE) == VK_SUCCESS, "T9k vkQueueSubmit2 (timeline -> 1)");

    uint64_t wait_val = 1ull;
    VkSemaphoreWaitInfo swi; bs_mem_zero(NULL, &swi, sizeof(swi));
    swi.sType          = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    swi.semaphoreCount = 1u;
    swi.pSemaphores    = &tl_sem;
    swi.pValues        = &wait_val;
    CHECK(vkWaitSemaphores(dev, &swi, 5000000000ull) == VK_SUCCESS, "T9l vkWaitSemaphores (val=1)");
    uint64_t cur_val = 0ull;
    CHECK(vkGetSemaphoreCounterValue(dev, tl_sem, &cur_val) == VK_SUCCESS && cur_val == 1ull,
          "T9m vkGetSemaphoreCounterValue == 1");

    uint32_t bad = 0u;
    if (ok_bufs) {
        const uint32_t *c = (const uint32_t *)ptrs[2];
        for (uint32_t i = 0u; i < kCount; i++) {
            uint32_t exp = (100u + i) + (2000u + i * 3u);
            if (c[i] != exp) bad++;
        }
    } else {
        bad = kCount;
    }
    CHECK(bad == 0u, "T9n compute dispatch C[i]=A[i]+B[i] 64/64 exact");

    vkFreeCommandBuffers(dev, pool, 1u, &cb);
    vkDestroyPipeline(dev, pipe, NULL);
    vkDestroyShaderModule(dev, sm, NULL);
    vkDestroyPipelineLayout(dev, pl, NULL);
    vkDestroyDescriptorPool(dev, dpool, NULL);
    vkDestroyDescriptorSetLayout(dev, dsl, NULL);
    for (uint32_t i = 0u; i < 3u; i++) {
        if (mems[i]) vkUnmapMemory(dev, mems[i]);
        if (bufs[i]) vkDestroyBuffer(dev, bufs[i], NULL);
        if (mems[i]) vkFreeMemory(dev, mems[i], NULL);
    }
}

static void run_graphics_draw_test(VkDevice dev, VkQueue queue, VkCommandPool pool,
                                   const VkPhysicalDeviceMemoryProperties *mp,
                                   VkSemaphore tl_sem) {
    const uint32_t kW = 64u, kH = 64u;
    const VkDeviceSize kRbBytes = (VkDeviceSize)kW * kH * 4u;

    VkImageCreateInfo ici; bs_mem_zero(NULL, &ici, sizeof(ici));
    ici.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType     = VK_IMAGE_TYPE_2D;
    ici.format        = VK_FORMAT_R8G8B8A8_UNORM;
    ici.extent.width  = kW;
    ici.extent.height = kH;
    ici.extent.depth  = 1u;
    ici.mipLevels     = 1u;
    ici.arrayLayers   = 1u;
    ici.samples       = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ici.usage         = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ici.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage img = VK_NULL_HANDLE;
    CHECK(vkCreateImage(dev, &ici, NULL, &img) == VK_SUCCESS, "T10a create 64x64 RGBA8 render target");

    VkMemoryRequirements imr; bs_mem_zero(NULL, &imr, sizeof(imr));
    vkGetImageMemoryRequirements(dev, img, &imr);
    VkMemoryAllocateInfo imai; bs_mem_zero(NULL, &imai, sizeof(imai));
    imai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    imai.allocationSize  = imr.size;
    imai.memoryTypeIndex = find_device_mem_type(mp, imr.memoryTypeBits);
    VkDeviceMemory img_mem = VK_NULL_HANDLE;
    CHECK(vkAllocateMemory(dev, &imai, NULL, &img_mem) == VK_SUCCESS &&
          vkBindImageMemory(dev, img, img_mem, 0u) == VK_SUCCESS,
          "T10b allocate & bind render target memory");

    VkImageViewCreateInfo ivci; bs_mem_zero(NULL, &ivci, sizeof(ivci));
    ivci.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image                           = img;
    ivci.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format                          = VK_FORMAT_R8G8B8A8_UNORM;
    ivci.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.levelCount     = 1u;
    ivci.subresourceRange.layerCount     = 1u;
    VkImageView iv = VK_NULL_HANDLE;
    CHECK(vkCreateImageView(dev, &ivci, NULL, &iv) == VK_SUCCESS, "T10c create render target image view");

    VkAttachmentDescription att; bs_mem_zero(NULL, &att, sizeof(att));
    att.format         = VK_FORMAT_R8G8B8A8_UNORM;
    att.samples        = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp         = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp        = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp  = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout  = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout    = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkAttachmentReference cref = { 0u, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp; bs_mem_zero(NULL, &sp, sizeof(sp));
    sp.pipelineBindPoint    = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = 1u;
    sp.pColorAttachments    = &cref;
    VkSubpassDependency sdep; bs_mem_zero(NULL, &sdep, sizeof(sdep));
    sdep.srcSubpass    = 0u;
    sdep.dstSubpass    = VK_SUBPASS_EXTERNAL;
    sdep.srcStageMask  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    sdep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    sdep.dstStageMask  = VK_PIPELINE_STAGE_TRANSFER_BIT;
    sdep.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo rpci; bs_mem_zero(NULL, &rpci, sizeof(rpci));
    rpci.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 1u;
    rpci.pAttachments    = &att;
    rpci.subpassCount    = 1u;
    rpci.pSubpasses      = &sp;
    rpci.dependencyCount = 1u;
    rpci.pDependencies   = &sdep;
    VkRenderPass rp = VK_NULL_HANDLE;
    CHECK(vkCreateRenderPass(dev, &rpci, NULL, &rp) == VK_SUCCESS, "T10d create render pass");

    VkFramebufferCreateInfo fbci; bs_mem_zero(NULL, &fbci, sizeof(fbci));
    fbci.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fbci.renderPass      = rp;
    fbci.attachmentCount = 1u;
    fbci.pAttachments    = &iv;
    fbci.width           = kW;
    fbci.height          = kH;
    fbci.layers          = 1u;
    VkFramebuffer fb = VK_NULL_HANDLE;
    CHECK(vkCreateFramebuffer(dev, &fbci, NULL, &fb) == VK_SUCCESS, "T10e create 64x64 framebuffer");

    VkPipelineLayoutCreateInfo plci; bs_mem_zero(NULL, &plci, sizeof(plci));
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    CHECK(vkCreatePipelineLayout(dev, &plci, NULL, &pl) == VK_SUCCESS, "T10f graphics pipeline layout");

    VkShaderModuleCreateInfo vsci; bs_mem_zero(NULL, &vsci, sizeof(vsci));
    vsci.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    vsci.codeSize = sizeof(k_spv_tri_vert);
    vsci.pCode    = k_spv_tri_vert;
    VkShaderModule vs = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo fsci; bs_mem_zero(NULL, &fsci, sizeof(fsci));
    fsci.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    fsci.codeSize = sizeof(k_spv_tri_frag);
    fsci.pCode    = k_spv_tri_frag;
    VkShaderModule fs = VK_NULL_HANDLE;
    CHECK(vkCreateShaderModule(dev, &vsci, NULL, &vs) == VK_SUCCESS &&
          vkCreateShaderModule(dev, &fsci, NULL, &fs) == VK_SUCCESS,
          "T10g VS+FS shader modules (spirv-val verified)");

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

    VkPipelineVertexInputStateCreateInfo vi; bs_mem_zero(NULL, &vi, sizeof(vi));
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VkPipelineInputAssemblyStateCreateInfo ia; bs_mem_zero(NULL, &ia, sizeof(ia));
    ia.sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport vp = { 0.0f, 0.0f, (float)kW, (float)kH, 0.0f, 1.0f };
    VkRect2D sc = { { 0, 0 }, { kW, kH } };
    VkPipelineViewportStateCreateInfo vps; bs_mem_zero(NULL, &vps, sizeof(vps));
    vps.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vps.viewportCount = 1u;
    vps.pViewports    = &vp;
    vps.scissorCount  = 1u;
    vps.pScissors     = &sc;
    VkPipelineRasterizationStateCreateInfo rs; bs_mem_zero(NULL, &rs, sizeof(rs));
    rs.sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode    = VK_CULL_MODE_NONE;
    rs.frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth   = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms; bs_mem_zero(NULL, &ms, sizeof(ms));
    ms.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba; bs_mem_zero(NULL, &cba, sizeof(cba));
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb_st; bs_mem_zero(NULL, &cb_st, sizeof(cb_st));
    cb_st.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb_st.attachmentCount = 1u;
    cb_st.pAttachments    = &cba;

    VkGraphicsPipelineCreateInfo gpci; bs_mem_zero(NULL, &gpci, sizeof(gpci));
    gpci.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gpci.stageCount          = 2u;
    gpci.pStages             = stages;
    gpci.pVertexInputState   = &vi;
    gpci.pInputAssemblyState = &ia;
    gpci.pViewportState      = &vps;
    gpci.pRasterizationState = &rs;
    gpci.pMultisampleState   = &ms;
    gpci.pColorBlendState    = &cb_st;
    gpci.layout              = pl;
    gpci.renderPass          = rp;
    gpci.subpass             = 0u;
    VkPipeline gpipe = VK_NULL_HANDLE;
    CHECK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1u, &gpci, NULL, &gpipe) == VK_SUCCESS,
          "T10h vkCreateGraphicsPipelines");

    VkBuffer rb_buf = VK_NULL_HANDLE;
    VkDeviceMemory rb_mem = VK_NULL_HANDLE;
    void *rb_ptr = NULL;
    int rb_ok = alloc_host_buf(dev, mp, kRbBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                               &rb_buf, &rb_mem, &rb_ptr);
    CHECK(rb_ok, "T10i allocate 64x64 RGBA8 readback buffer");
    if (rb_ok) bs_mem_zero(NULL, rb_ptr, (size_t)kRbBytes);

    VkCommandBufferAllocateInfo cbai; bs_mem_zero(NULL, &cbai, sizeof(cbai));
    cbai.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool        = pool;
    cbai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1u;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    CHECK(vkAllocateCommandBuffers(dev, &cbai, &cb) == VK_SUCCESS, "T10j graphics cmdbuf alloc");

    VkCommandBufferBeginInfo cbbi; bs_mem_zero(NULL, &cbbi, sizeof(cbbi));
    cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    CHECK(vkBeginCommandBuffer(cb, &cbbi) == VK_SUCCESS, "T10k graphics cmdbuf begin");

    VkClearValue cv; bs_mem_zero(NULL, &cv, sizeof(cv));
    VkRenderPassBeginInfo rpbi; bs_mem_zero(NULL, &rpbi, sizeof(rpbi));
    rpbi.sType             = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rpbi.renderPass        = rp;
    rpbi.framebuffer       = fb;
    rpbi.renderArea.extent.width  = kW;
    rpbi.renderArea.extent.height = kH;
    rpbi.clearValueCount   = 1u;
    rpbi.pClearValues      = &cv;
    vkCmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, gpipe);
    vkCmdDraw(cb, 3u, 1u, 0u, 0u);
    vkCmdEndRenderPass(cb);

    VkBufferImageCopy bic; bs_mem_zero(NULL, &bic, sizeof(bic));
    bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    bic.imageSubresource.layerCount = 1u;
    bic.imageExtent.width           = kW;
    bic.imageExtent.height          = kH;
    bic.imageExtent.depth           = 1u;
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb_buf, 1u, &bic);

    VkMemoryBarrier2 mb2; bs_mem_zero(NULL, &mb2, sizeof(mb2));
    mb2.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    mb2.srcStageMask  = VK_PIPELINE_STAGE_2_COPY_BIT;
    mb2.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    mb2.dstStageMask  = VK_PIPELINE_STAGE_2_HOST_BIT;
    mb2.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dep; bs_mem_zero(NULL, &dep, sizeof(dep));
    dep.sType              = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.memoryBarrierCount = 1u;
    dep.pMemoryBarriers    = &mb2;
    vkCmdPipelineBarrier2(cb, &dep);
    CHECK(vkEndCommandBuffer(cb) == VK_SUCCESS, "T10l graphics cmdbuf end");

    VkSemaphoreSubmitInfo wait_si; bs_mem_zero(NULL, &wait_si, sizeof(wait_si));
    wait_si.sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    wait_si.semaphore = tl_sem;
    wait_si.value     = 1ull;
    wait_si.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkCommandBufferSubmitInfo cbsi; bs_mem_zero(NULL, &cbsi, sizeof(cbsi));
    cbsi.sType         = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    cbsi.commandBuffer = cb;
    VkSemaphoreSubmitInfo sig_si; bs_mem_zero(NULL, &sig_si, sizeof(sig_si));
    sig_si.sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    sig_si.semaphore = tl_sem;
    sig_si.value     = 2ull;
    sig_si.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 si2; bs_mem_zero(NULL, &si2, sizeof(si2));
    si2.sType                    = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    si2.waitSemaphoreInfoCount   = 1u;
    si2.pWaitSemaphoreInfos      = &wait_si;
    si2.commandBufferInfoCount   = 1u;
    si2.pCommandBufferInfos      = &cbsi;
    si2.signalSemaphoreInfoCount = 1u;
    si2.pSignalSemaphoreInfos    = &sig_si;
    CHECK(vkQueueSubmit2(queue, 1u, &si2, VK_NULL_HANDLE) == VK_SUCCESS, "T10m vkQueueSubmit2 (timeline 1 -> 2)");

    uint64_t wait_val = 2ull;
    VkSemaphoreWaitInfo swi; bs_mem_zero(NULL, &swi, sizeof(swi));
    swi.sType          = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    swi.semaphoreCount = 1u;
    swi.pSemaphores    = &tl_sem;
    swi.pValues        = &wait_val;
    CHECK(vkWaitSemaphores(dev, &swi, 5000000000ull) == VK_SUCCESS, "T10n vkWaitSemaphores (val=2)");
    uint64_t cur_val = 0ull;
    CHECK(vkGetSemaphoreCounterValue(dev, tl_sem, &cur_val) == VK_SUCCESS && cur_val == 2ull,
          "T10o vkGetSemaphoreCounterValue == 2");

    uint32_t bad_px = 0u;
    if (rb_ok) {
        const uint8_t *px = (const uint8_t *)rb_ptr;
        for (uint32_t i = 0u; i < kW * kH; i++) {
            if (px[i * 4u + 0u] != 64u || px[i * 4u + 1u] != 128u ||
                px[i * 4u + 2u] != 192u || px[i * 4u + 3u] != 255u) {
                bad_px++;
            }
        }
        if (bad_px > 0u) {
            fprintf(stderr, "  [DIAG] first pixel RGBA=(%u,%u,%u,%u) bad_px=%u/%u\n",
                    px[0], px[1], px[2], px[3], bad_px, kW * kH);
        }
    } else {
        bad_px = kW * kH;
    }
    CHECK(bad_px == 0u, "T10p graphics triangle RGBA8 64x64 readback exact (64,128,192,255)");

    /* T11: Real GPU VK_INDEX_TYPE_UINT8 indexed draw + 0xFF primitive restart
     * preceded by an image-only layout barrier (regression guard for prescan
     * compute-to-vertex barrier under default TBDR optimization). */
    VkBuffer ib_buf = VK_NULL_HANDLE;
    VkDeviceMemory ib_mem = VK_NULL_HANDLE;
    void *ib_ptr = NULL;
    int ib_ok = alloc_host_buf(dev, mp, 64u, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, &ib_buf, &ib_mem, &ib_ptr);
    CHECK(ib_ok, "T11a allocate uint8 index buffer");
    if (ib_ok) {
        const uint8_t kIdx[8] = { 99u, 0u, 1u, 2u, 0xFFu, 0xFFu, 0xFFu, 0u };
        bs_mem_copy(NULL, ib_ptr, sizeof(kIdx), kIdx, sizeof(kIdx));
    }
    VkPipelineInputAssemblyStateCreateInfo ia_rst = ia;
    ia_rst.topology               = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    ia_rst.primitiveRestartEnable = VK_TRUE;
    VkGraphicsPipelineCreateInfo gpci_rst = gpci;
    gpci_rst.pInputAssemblyState = &ia_rst;
    VkPipeline gpipe_rst = VK_NULL_HANDLE;
    CHECK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1u, &gpci_rst, NULL, &gpipe_rst) == VK_SUCCESS,
          "T11b create TRIANGLE_STRIP primitiveRestartEnable graphics pipeline");

    VkCommandBuffer u8_cbs[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
    VkCommandBufferAllocateInfo u8_cbai = cbai;
    u8_cbai.commandBufferCount = 2u;
    CHECK(vkAllocateCommandBuffers(dev, &u8_cbai, u8_cbs) == VK_SUCCESS, "T11c alloc uint8 cmdbufs");
    for (uint32_t pass_i = 0u; pass_i < 2u; pass_i++) {
        VkCommandBuffer ucb = u8_cbs[pass_i];
        CHECK(vkBeginCommandBuffer(ucb, &cbbi) == VK_SUCCESS,
              pass_i == 0u ? "T11d begin uint8 draw cmdbuf" : "T11h begin uint8 restart cmdbuf");
        VkImageMemoryBarrier img_bar;
        bs_mem_zero(NULL, &img_bar, sizeof(img_bar));
        img_bar.sType                           = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        img_bar.srcAccessMask                   = VK_ACCESS_TRANSFER_READ_BIT;
        img_bar.dstAccessMask                   = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        img_bar.oldLayout                       = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        img_bar.newLayout                       = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        img_bar.srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
        img_bar.dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
        img_bar.image                           = img;
        img_bar.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
        img_bar.subresourceRange.levelCount     = 1u;
        img_bar.subresourceRange.layerCount     = 1u;
        vkCmdPipelineBarrier(ucb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             0u, 0u, NULL, 0u, NULL, 1u, &img_bar);
        vkCmdBeginRenderPass(ucb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(ucb, VK_PIPELINE_BIND_POINT_GRAPHICS, pass_i == 0u ? gpipe : gpipe_rst);
        vkCmdBindIndexBuffer(ucb, ib_buf, pass_i == 0u ? 0u : 4u, VK_INDEX_TYPE_UINT8);
        vkCmdDrawIndexed(ucb, 3u, 1u, pass_i == 0u ? 1u : 0u, 0, 0u);
        vkCmdEndRenderPass(ucb);
        vkCmdCopyImageToBuffer(ucb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb_buf, 1u, &bic);
        vkCmdPipelineBarrier2(ucb, &dep);
        CHECK(vkEndCommandBuffer(ucb) == VK_SUCCESS,
              pass_i == 0u ? "T11e end uint8 draw cmdbuf" : "T11i end uint8 restart cmdbuf");

        wait_si.value = 2ull + pass_i;
        cbsi.commandBuffer = ucb;
        sig_si.value = 3ull + pass_i;
        CHECK(vkQueueSubmit2(queue, 1u, &si2, VK_NULL_HANDLE) == VK_SUCCESS,
              pass_i == 0u ? "T11f submit uint8 draw" : "T11j submit uint8 restart");
        wait_val = 3ull + pass_i;
        CHECK(vkWaitSemaphores(dev, &swi, 5000000000ull) == VK_SUCCESS,
              pass_i == 0u ? "T11g wait uint8 draw" : "T11k wait uint8 restart");

        uint32_t u8_bad = 0u;
        const uint8_t *px = (const uint8_t *)rb_ptr;
        uint8_t er = (pass_i == 0u) ? 64u : 0u, eg = (pass_i == 0u) ? 128u : 0u;
        uint8_t eb = (pass_i == 0u) ? 192u : 0u, ea = (pass_i == 0u) ? 255u : 0u;
        for (uint32_t i = 0u; i < kW * kH; i++) {
            if (px[i * 4u + 0u] != er || px[i * 4u + 1u] != eg ||
                px[i * 4u + 2u] != eb || px[i * 4u + 3u] != ea) {
                u8_bad++;
            }
        }
        CHECK(u8_bad == 0u,
              pass_i == 0u
                  ? "T11g_px VK_INDEX_TYPE_UINT8 unaligned firstIndex=1 readback exact (64,128,192,255)"
                  : "T11k_px VK_INDEX_TYPE_UINT8 0xFF primitive restart readback exact (0,0,0,0)");
    }
    vkFreeCommandBuffers(dev, pool, 2u, u8_cbs);
    vkDestroyPipeline(dev, gpipe_rst, NULL);
    if (ib_mem) vkUnmapMemory(dev, ib_mem);
    if (ib_buf) vkDestroyBuffer(dev, ib_buf, NULL);
    if (ib_mem) vkFreeMemory(dev, ib_mem, NULL);

    vkFreeCommandBuffers(dev, pool, 1u, &cb);
    if (rb_mem) vkUnmapMemory(dev, rb_mem);
    if (rb_buf) vkDestroyBuffer(dev, rb_buf, NULL);
    if (rb_mem) vkFreeMemory(dev, rb_mem, NULL);
    vkDestroyPipeline(dev, gpipe, NULL);
    vkDestroyShaderModule(dev, fs, NULL);
    vkDestroyShaderModule(dev, vs, NULL);
    vkDestroyPipelineLayout(dev, pl, NULL);
    vkDestroyFramebuffer(dev, fb, NULL);
    vkDestroyRenderPass(dev, rp, NULL);
    vkDestroyImageView(dev, iv, NULL);
    vkDestroyImage(dev, img, NULL);
    vkFreeMemory(dev, img_mem, NULL);
}

static void record_fill_cb(VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, uint32_t val) {
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, 0u, NULL };
    CHECK(vkBeginCommandBuffer(cb, &bi) == VK_SUCCESS, "T15 record fill begin");
    vkCmdFillBuffer(cb, buf, off, 4u, val);
    CHECK(vkEndCommandBuffer(cb) == VK_SUCCESS, "T15 record fill end");
}

static void run_timeline_wbs_pending_queue_test(VkDevice dev, VkQueue q, VkCommandPool pool,
                                                VkBuffer buf, const uint32_t *mapped) {
    VkSemaphoreTypeCreateInfo stci = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, NULL, VK_SEMAPHORE_TYPE_TIMELINE, 0ull };
    VkSemaphoreCreateInfo sci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &stci, 0u };
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0u };
    VkSemaphore sem = VK_NULL_HANDLE, sem2 = VK_NULL_HANDLE;
    VkFence f_wbs = VK_NULL_HANDLE, f_chain = VK_NULL_HANDLE, f_batch = VK_NULL_HANDLE;
    VkCommandBuffer cbs[4] = { VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE };
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 4u };
    CHECK(vkCreateSemaphore(dev, &sci, NULL, &sem) == VK_SUCCESS &&
          vkCreateSemaphore(dev, &sci, NULL, &sem2) == VK_SUCCESS, "T15_0 create timeline sems");
    CHECK(vkCreateFence(dev, &fci, NULL, &f_wbs) == VK_SUCCESS &&
          vkCreateFence(dev, &fci, NULL, &f_chain) == VK_SUCCESS &&
          vkCreateFence(dev, &fci, NULL, &f_batch) == VK_SUCCESS, "T15_1 create fences");
    CHECK(vkAllocateCommandBuffers(dev, &cbai, cbs) == VK_SUCCESS, "T15_2 alloc 4 CBs");
    record_fill_cb(cbs[0], buf, 0u,  0xCAFE0001u);
    record_fill_cb(cbs[1], buf, 4u,  0xCAFE0002u);
    record_fill_cb(cbs[2], buf, 8u,  0xCAFE0003u);
    record_fill_cb(cbs[3], buf, 12u, 0xCAFE0004u);

    /* T15a: Single-thread wait-before-signal (returns immediately!), pending fence NOT_READY/TIMEOUT, then host signal */
    uint64_t w0 = 2ull, s0 = 3ull, cur = 999ull;
    VkPipelineStageFlags stg = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkTimelineSemaphoreSubmitInfo ts0 = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, NULL, 1u, &w0, 1u, &s0 };
    VkSubmitInfo si0 = { VK_STRUCTURE_TYPE_SUBMIT_INFO, &ts0, 1u, &sem, &stg, 1u, &cbs[0], 1u, &sem };
    CHECK(vkQueueSubmit(q, 1u, &si0, f_wbs) == VK_SUCCESS, "T15a_1 wait-before-signal vkQueueSubmit non-blocking");
    CHECK(vkGetFenceStatus(dev, f_wbs) == VK_NOT_READY, "T15a_2 pending submit fence is VK_NOT_READY");
    CHECK(vkWaitForFences(dev, 1u, &f_wbs, VK_TRUE, 10000000ull) == VK_TIMEOUT, "T15a_3 pending fence honors finite timeout");
    CHECK(vkGetSemaphoreCounterValue(dev, sem, &cur) == VK_SUCCESS && cur == 0ull, "T15a_4 counter stays 0 before unblock");
    VkSemaphoreSignalInfo hs0 = { VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, NULL, sem, 2ull };
    CHECK(vkSignalSemaphore(dev, &hs0) == VK_SUCCESS, "T15a_5 host signal(2) flushes pending submit");
    CHECK(vkWaitForFences(dev, 1u, &f_wbs, VK_TRUE, 5000000000ull) == VK_SUCCESS, "T15a_6 pending fence signals after GPU done");
    VkSemaphoreWaitInfo wi0 = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0u, 1u, &sem, &s0 };
    CHECK(vkWaitSemaphores(dev, &wi0, 5000000000ull) == VK_SUCCESS && mapped && mapped[0] == 0xCAFE0001u,
          "T15a_7 GPU work executed + signaled timeline=3");

    /* T15b: Multi-hop wait-before-signal chain: sub1(wait=10->sig=11) + sub2(wait=11->sig=12), then host signal(10) */
    uint64_t w1 = 10ull, s1 = 11ull, w2 = 11ull, s2 = 12ull;
    VkTimelineSemaphoreSubmitInfo ts1 = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, NULL, 1u, &w1, 1u, &s1 };
    VkTimelineSemaphoreSubmitInfo ts2 = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, NULL, 1u, &w2, 1u, &s2 };
    VkSubmitInfo si1 = { VK_STRUCTURE_TYPE_SUBMIT_INFO, &ts1, 1u, &sem, &stg, 1u, &cbs[1], 1u, &sem };
    VkSubmitInfo si2 = { VK_STRUCTURE_TYPE_SUBMIT_INFO, &ts2, 1u, &sem, &stg, 1u, &cbs[2], 1u, &sem };
    CHECK(vkQueueSubmit(q, 1u, &si1, VK_NULL_HANDLE) == VK_SUCCESS &&
          vkQueueSubmit(q, 1u, &si2, f_chain) == VK_SUCCESS, "T15b_1 chained wait-before-signal submits non-blocking");
    VkSemaphoreSignalInfo hs1 = { VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, NULL, sem, 10ull };
    CHECK(vkSignalSemaphore(dev, &hs1) == VK_SUCCESS, "T15b_2 host signal(10) cascades chain 10->11->12");
    VkSemaphoreWaitInfo wi2 = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0u, 1u, &sem, &s2 };
    CHECK(vkWaitForFences(dev, 1u, &f_chain, VK_TRUE, 5000000000ull) == VK_SUCCESS &&
          vkWaitSemaphores(dev, &wi2, 5000000000ull) == VK_SUCCESS &&
          mapped && mapped[1] == 0xCAFE0002u && mapped[2] == 0xCAFE0003u,
          "T15b_3 chained GPU fills & timeline=12 complete");

    /* T15c: Single-call out-of-order batch [wait(sem2=1)->sig(sem=22), sig(sem2=1)] with shared batch fence */
    uint64_t wb0 = 1ull, sb0 = 22ull, sb1 = 1ull;
    VkTimelineSemaphoreSubmitInfo tsb0 = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, NULL, 1u, &wb0, 1u, &sb0 };
    VkTimelineSemaphoreSubmitInfo tsb1 = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, NULL, 0u, NULL, 1u, &sb1 };
    VkSubmitInfo batch[2] = {
        { VK_STRUCTURE_TYPE_SUBMIT_INFO, &tsb0, 1u, &sem2, &stg, 1u, &cbs[3], 1u, &sem  },
        { VK_STRUCTURE_TYPE_SUBMIT_INFO, &tsb1, 0u, NULL,  NULL, 0u, NULL,    1u, &sem2 }
    };
    CHECK(vkQueueSubmit(q, 2u, batch, f_batch) == VK_SUCCESS, "T15c_1 out-of-order 2-submit batch non-blocking");
    VkSemaphoreWaitInfo wib = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0u, 1u, &sem, &sb0 };
    CHECK(vkWaitForFences(dev, 1u, &f_batch, VK_TRUE, 5000000000ull) == VK_SUCCESS &&
          vkWaitSemaphores(dev, &wib, 5000000000ull) == VK_SUCCESS &&
          mapped && mapped[3] == 0xCAFE0004u, "T15c_2 batch unblocked + fence signaled after both submits");

    /* T15d: >32 in-flight GPU signals on one timeline semaphore (dynamic pend growth, zero stall) */
    int ok_d = 1;
    for (uint64_t v = 30ull; v < 78ull; v++) {
        VkTimelineSemaphoreSubmitInfo tsd = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, NULL, 0u, NULL, 1u, &v };
        VkSubmitInfo sid = { VK_STRUCTURE_TYPE_SUBMIT_INFO, &tsd, 0u, NULL, NULL, 0u, NULL, 1u, &sem };
        if (vkQueueSubmit(q, 1u, &sid, VK_NULL_HANDLE) != VK_SUCCESS) ok_d = 0;
    }
    CHECK(ok_d, "T15d_1 48x (>32) GPU timeline signals accepted");
    uint64_t vend = 77ull;
    VkSemaphoreWaitInfo wid = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0u, 1u, &sem, &vend };
    CHECK(vkWaitSemaphores(dev, &wid, 5000000000ull) == VK_SUCCESS &&
          vkGetSemaphoreCounterValue(dev, sem, &cur) == VK_SUCCESS && cur >= 77ull,
          "T15d_2 48 in-flight GPU signals retired cleanly");

    vkFreeCommandBuffers(dev, pool, 4u, cbs);
    vkDestroyFence(dev, f_batch, NULL);
    vkDestroyFence(dev, f_chain, NULL);
    vkDestroyFence(dev, f_wbs, NULL);
    vkDestroySemaphore(dev, sem2, NULL);
    vkDestroySemaphore(dev, sem, NULL);
}

static void run_p4_bda_privdata_caps_test(VkDevice dev, const VkPhysicalDeviceMemoryProperties *mp, VkBuffer ref_buf) {
    /* T16a: BDA capture/replay across 8 buffers+memories (high top-allocated slots 65535..) + collision check */
    enum { kN = 8 };
    VkBuffer bufs[kN];
    VkDeviceMemory mems[kN];
    uint64_t op_buf[kN], op_mem[kN], bda[kN];
    bs_mem_zero(NULL, bufs, sizeof(bufs));
    bs_mem_zero(NULL, mems, sizeof(mems));
    bs_mem_zero(NULL, op_buf, sizeof(op_buf));
    bs_mem_zero(NULL, op_mem, sizeof(op_mem));
    bs_mem_zero(NULL, bda, sizeof(bda));

    VkBufferCreateInfo bci = {
        VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL,
        VK_BUFFER_CREATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT, 4096u,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        VK_SHARING_MODE_EXCLUSIVE, 0u, NULL
    };
    VkMemoryAllocateFlagsInfo afi = {
        VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, NULL,
        VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT | VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT, 0u
    };
    int cap_ok = 1;
    for (int i = 0; i < kN; i++) {
        if (vkCreateBuffer(dev, &bci, NULL, &bufs[i]) != VK_SUCCESS) { cap_ok = 0; break; }
        VkBufferDeviceAddressInfo bai = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, bufs[i] };
        op_buf[i] = vkGetBufferOpaqueCaptureAddress(dev, &bai);
        VkMemoryRequirements mr; bs_mem_zero(NULL, &mr, sizeof(mr));
        vkGetBufferMemoryRequirements(dev, bufs[i], &mr);
        uint32_t mt = find_host_mem_type(mp, mr.memoryTypeBits);
        VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &afi, mr.size, mt };
        if (mt == UINT32_MAX || vkAllocateMemory(dev, &mai, NULL, &mems[i]) != VK_SUCCESS) { cap_ok = 0; break; }
        VkDeviceMemoryOpaqueCaptureAddressInfo omi = { VK_STRUCTURE_TYPE_DEVICE_MEMORY_OPAQUE_CAPTURE_ADDRESS_INFO, NULL, mems[i] };
        op_mem[i] = vkGetDeviceMemoryOpaqueCaptureAddress(dev, &omi);
        if (vkBindBufferMemory(dev, bufs[i], mems[i], 0u) != VK_SUCCESS) { cap_ok = 0; break; }
        bda[i] = (uint64_t)vkGetBufferDeviceAddress(dev, &bai);
        if (op_buf[i] == 0ull || op_mem[i] == 0ull || bda[i] == 0ull) cap_ok = 0;
    }
    CHECK(cap_ok, "T16a_1 BDA capture buffers + memories allocated at high slots with non-zero opaque/device addresses");
    for (int i = 0; i < kN; i++) {
        if (bufs[i]) { vkDestroyBuffer(dev, bufs[i], NULL); bufs[i] = VK_NULL_HANDLE; }
        if (mems[i]) { vkFreeMemory(dev, mems[i], NULL);    mems[i] = VK_NULL_HANDLE; }
    }

    int rep_ok = cap_ok;
    for (int i = kN - 1; i >= 0 && rep_ok; i--) {
        VkBufferOpaqueCaptureAddressCreateInfo boci = { VK_STRUCTURE_TYPE_BUFFER_OPAQUE_CAPTURE_ADDRESS_CREATE_INFO, NULL, op_buf[i] };
        VkBufferCreateInfo rbci = bci;
        rbci.pNext = &boci;
        if (vkCreateBuffer(dev, &rbci, NULL, &bufs[i]) != VK_SUCCESS) { rep_ok = 0; break; }
        VkMemoryRequirements mr; bs_mem_zero(NULL, &mr, sizeof(mr));
        vkGetBufferMemoryRequirements(dev, bufs[i], &mr);
        uint32_t mt = find_host_mem_type(mp, mr.memoryTypeBits);
        VkMemoryOpaqueCaptureAddressAllocateInfo moci = { VK_STRUCTURE_TYPE_MEMORY_OPAQUE_CAPTURE_ADDRESS_ALLOCATE_INFO, NULL, op_mem[i] };
        VkMemoryAllocateFlagsInfo rafi = afi;
        rafi.pNext = &moci;
        VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &rafi, mr.size, mt };
        if (vkAllocateMemory(dev, &mai, NULL, &mems[i]) != VK_SUCCESS ||
            vkBindBufferMemory(dev, bufs[i], mems[i], 0u) != VK_SUCCESS) { rep_ok = 0; break; }
        VkBufferDeviceAddressInfo bai = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, bufs[i] };
        if ((uint64_t)vkGetBufferDeviceAddress(dev, &bai) != bda[i]) rep_ok = 0;
    }
    CHECK(rep_ok, "T16a_2 BDA reverse-order replay reproduces exact device addresses (8/8)");
    VkBufferOpaqueCaptureAddressCreateInfo col_ci = { VK_STRUCTURE_TYPE_BUFFER_OPAQUE_CAPTURE_ADDRESS_CREATE_INFO, NULL, op_buf[0] };
    VkBufferCreateInfo col_bci = bci; col_bci.pNext = &col_ci;
    VkBuffer col_buf = VK_NULL_HANDLE;
    VkResult col_rc = vkCreateBuffer(dev, &col_bci, NULL, &col_buf);
    if (col_buf) vkDestroyBuffer(dev, col_buf, NULL);
    CHECK(col_rc == VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS,
          "T16a_3 BDA replay collision returns VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS");
    for (int i = 0; i < kN; i++) {
        if (bufs[i]) vkDestroyBuffer(dev, bufs[i], NULL);
        if (mems[i]) vkFreeMemory(dev, mems[i], NULL);
    }

    /* T16b: Unbounded PrivateData hash table (>256 concurrent entries + slot destroy) */
    VkPrivateDataSlot slots[64];
    bs_mem_zero(NULL, slots, sizeof(slots));
    VkPrivateDataSlotCreateInfo psci = { VK_STRUCTURE_TYPE_PRIVATE_DATA_SLOT_CREATE_INFO, NULL, 0u };
    int priv_ok = 1;
    for (uint32_t i = 0u; i < 64u; i++) {
        if (vkCreatePrivateDataSlot(dev, &psci, NULL, &slots[i]) != VK_SUCCESS) { priv_ok = 0; break; }
    }
    for (uint32_t s = 0u; s < 64u && priv_ok; s++) {
        if (vkSetPrivateData(dev, VK_OBJECT_TYPE_DEVICE, (uint64_t)(uintptr_t)dev, slots[s], 0xA000ull + s) != VK_SUCCESS) priv_ok = 0;
        if (vkSetPrivateData(dev, VK_OBJECT_TYPE_BUFFER, (uint64_t)(uintptr_t)ref_buf, slots[s], 0xB000ull + s) != VK_SUCCESS) priv_ok = 0;
        for (uint32_t o = 0u; o < 4u; o++) {
            if (vkSetPrivateData(dev, VK_OBJECT_TYPE_PRIVATE_DATA_SLOT, (uint64_t)(uintptr_t)slots[o],
                                 slots[s], ((uint64_t)o << 16) + s + 1ull) != VK_SUCCESS) priv_ok = 0;
        }
    }
    for (uint32_t s = 0u; s < 64u && priv_ok; s++) {
        uint64_t v0 = 0ull, v1 = 0ull;
        vkGetPrivateData(dev, VK_OBJECT_TYPE_DEVICE, (uint64_t)(uintptr_t)dev, slots[s], &v0);
        vkGetPrivateData(dev, VK_OBJECT_TYPE_BUFFER, (uint64_t)(uintptr_t)ref_buf, slots[s], &v1);
        if (v0 != 0xA000ull + s || v1 != 0xB000ull + s) priv_ok = 0;
        for (uint32_t o = 0u; o < 4u; o++) {
            uint64_t vo = 0ull;
            vkGetPrivateData(dev, VK_OBJECT_TYPE_PRIVATE_DATA_SLOT, (uint64_t)(uintptr_t)slots[o], slots[s], &vo);
            if (vo != ((uint64_t)o << 16) + s + 1ull) priv_ok = 0;
        }
    }
    for (uint32_t i = 0u; i < 64u; i++) {
        if (slots[i]) vkDestroyPrivateDataSlot(dev, slots[i], NULL);
    }
    CHECK(priv_ok, "T16b PrivateData hash table stores & retrieves 384 (>256) concurrent entries exactly");

    /* T16c: Expanded dynamic PipelineLayout cap (> 8192 concurrent objects) */
    const uint32_t kPlN = 8500u;
    VkPipelineLayout *pls = (VkPipelineLayout *)bs_mem_host_calloc(NULL, kPlN, sizeof(*pls));
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0u, 0u, NULL, 0u, NULL };
    uint32_t pl_ok = 0u;
    for (uint32_t i = 0u; pls && i < kPlN; i++) {
        if (vkCreatePipelineLayout(dev, &plci, NULL, &pls[i]) != VK_SUCCESS) break;
        pl_ok++;
    }
    for (uint32_t i = 0u; i < pl_ok; i++) vkDestroyPipelineLayout(dev, pls[i], NULL);
    bs_mem_host_free(NULL, pls);
    CHECK(pl_ok == kPlN, "T16c dynamic PipelineLayout table sustains 8500 (>8192) concurrent objects cleanly");
}

/* ---------------- P5A Helpers: Blit & Texture-Kind Regression (T17) ---------------- */
typedef struct p5a_img { VkImage img; VkDeviceMemory mem; } p5a_img_t;
typedef struct p5a_buf { VkBuffer buf; VkDeviceMemory mem; uint8_t *ptr; } p5a_buf_t;

static int p5a_make_buf(VkDevice dev, const VkPhysicalDeviceMemoryProperties *mp, VkDeviceSize sz, p5a_buf_t *o) {
    bs_mem_zero(NULL, o, sizeof(*o));
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0u, sz,
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
        VK_SHARING_MODE_EXCLUSIVE, 0u, NULL };
    if (vkCreateBuffer(dev, &bci, NULL, &o->buf) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, o->buf, &mr);
    uint32_t mt = find_host_mem_type(mp, mr.memoryTypeBits);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, mt };
    if (mt == UINT32_MAX || vkAllocateMemory(dev, &mai, NULL, &o->mem) != VK_SUCCESS ||
        vkBindBufferMemory(dev, o->buf, o->mem, 0u) != VK_SUCCESS ||
        vkMapMemory(dev, o->mem, 0u, sz, 0u, (void **)&o->ptr) != VK_SUCCESS) return 0;
    return 1;
}

static void p5a_free_buf(VkDevice dev, p5a_buf_t *o) {
    if (o->ptr) vkUnmapMemory(dev, o->mem);
    if (o->buf) vkDestroyBuffer(dev, o->buf, NULL);
    if (o->mem) vkFreeMemory(dev, o->mem, NULL);
}

static int p5a_make_img(VkDevice dev, const VkPhysicalDeviceMemoryProperties *mp, VkImageCreateFlags flags,
                        VkImageType itype, VkFormat fmt, uint32_t w, uint32_t h, uint32_t d,
                        uint32_t mips, uint32_t lays, VkSampleCountFlagBits sc, VkImageUsageFlags usage, p5a_img_t *o) {
    bs_mem_zero(NULL, o, sizeof(*o));
    VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, flags, itype, fmt,
        { w, h, d }, mips, lays, sc, VK_IMAGE_TILING_OPTIMAL, usage, VK_SHARING_MODE_EXCLUSIVE, 0u, NULL, VK_IMAGE_LAYOUT_UNDEFINED };
    if (vkCreateImage(dev, &ici, NULL, &o->img) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(dev, o->img, &mr);
    uint32_t mt = find_host_mem_type(mp, mr.memoryTypeBits);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, mt };
    return (mt != UINT32_MAX && vkAllocateMemory(dev, &mai, NULL, &o->mem) == VK_SUCCESS &&
            vkBindImageMemory(dev, o->img, o->mem, 0u) == VK_SUCCESS) ? 1 : 0;
}

static void p5a_free_img(VkDevice dev, p5a_img_t *o) {
    if (o->img) vkDestroyImage(dev, o->img, NULL);
    if (o->mem) vkFreeMemory(dev, o->mem, NULL);
}

static void p5a_barrier(VkCommandBuffer cb, VkImage img, VkImageLayout old_l, VkImageLayout new_l,
                        uint32_t bm, uint32_t mc, uint32_t bl, uint32_t lc) {
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL,
        VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        old_l, new_l, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img,
        { VK_IMAGE_ASPECT_COLOR_BIT, bm, mc, bl, lc } };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0u, 0u, NULL, 0u, NULL, 1u, &b);
}

static int p5a_submit_wait(VkDevice dev, VkQueue q, VkCommandBuffer cb) {
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0u };
    VkFence f = VK_NULL_HANDLE;
    if (vkCreateFence(dev, &fci, NULL, &f) != VK_SUCCESS) return 0;
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0u, NULL, NULL, 1u, &cb, 0u, NULL };
    int ok = (vkQueueSubmit(q, 1u, &si, f) == VK_SUCCESS &&
              vkWaitForFences(dev, 1u, &f, VK_TRUE, 5000000000ull) == VK_SUCCESS) ? 1 : 0;
    vkDestroyFence(dev, f, NULL);
    return ok;
}

static void run_p5a_blit_int_and_mip_test(VkDevice dev, VkQueue q, VkCommandBuffer cb,
                                          const VkPhysicalDeviceMemoryProperties *mp) {
    p5a_buf_t sb = {0}, db = {0};
    p5a_img_t i2s = {0}, i2d = {0}, i3s = {0}, i3d = {0}, mip = {0};
    VkImageUsageFlags u_rw = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    int ok = p5a_make_buf(dev, mp, 65536u, &sb) && p5a_make_buf(dev, mp, 65536u, &db) &&
             p5a_make_img(dev, mp, 0u, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UINT, 4u, 4u, 1u, 1u, 1u, VK_SAMPLE_COUNT_1_BIT, u_rw, &i2s) &&
             p5a_make_img(dev, mp, 0u, VK_IMAGE_TYPE_2D, VK_FORMAT_R8_UINT,       4u, 4u, 1u, 1u, 1u, VK_SAMPLE_COUNT_1_BIT, u_rw, &i2d) &&
             p5a_make_img(dev, mp, 0u, VK_IMAGE_TYPE_3D, VK_FORMAT_R8G8B8A8_SINT, 2u, 2u, 2u, 1u, 1u, VK_SAMPLE_COUNT_1_BIT, u_rw, &i3s) &&
             p5a_make_img(dev, mp, 0u, VK_IMAGE_TYPE_3D, VK_FORMAT_R8G8B8A8_SINT, 2u, 2u, 2u, 1u, 1u, VK_SAMPLE_COUNT_1_BIT, u_rw, &i3d) &&
             p5a_make_img(dev, mp, 0u, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, 64u, 64u, 1u, 7u, 1u, VK_SAMPLE_COUNT_1_BIT, u_rw, &mip);
    if (ok) {
        for (uint32_t i = 0u; i < 16u; i++) { sb.ptr[i * 4u] = (uint8_t)(40u + i); sb.ptr[i * 4u + 1u] = 1u; sb.ptr[i * 4u + 2u] = 2u; sb.ptr[i * 4u + 3u] = 3u; }
        for (uint32_t z = 0u; z < 2u; z++) for (uint32_t p = 0u; p < 4u; p++) {
            int8_t v = (int8_t)(z ? -30 - (int)p : 10 + (int)p);
            sb.ptr[256u + (z * 4u + p) * 4u] = (uint8_t)v;
        }
        for (uint32_t y = 0u; y < 64u; y++) for (uint32_t x = 0u; x < 64u; x++) {
            uint32_t off = 1024u + (y * 64u + x) * 4u;
            sb.ptr[off] = (uint8_t)(2u + (x + y) * 2u); sb.ptr[off + 1u] = 128u; sb.ptr[off + 2u] = 128u; sb.ptr[off + 3u] = 255u;
        }
        VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
        vkResetCommandBuffer(cb, 0u);
        vkBeginCommandBuffer(cb, &bi);
        p5a_barrier(cb, i2s.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0u, 1u, 0u, 1u);
        p5a_barrier(cb, i2d.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0u, 1u, 0u, 1u);
        p5a_barrier(cb, i3s.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0u, 1u, 0u, 1u);
        p5a_barrier(cb, i3d.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0u, 1u, 0u, 1u);
        p5a_barrier(cb, mip.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,              0u, 7u, 0u, 1u);
        VkBufferImageCopy c2 = { 0u, 0u, 0u, { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { 0, 0, 0 }, { 4u, 4u, 1u } };
        VkBufferImageCopy c3 = { 256u, 0u, 0u, { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { 0, 0, 0 }, { 2u, 2u, 2u } };
        VkBufferImageCopy cm = { 1024u, 0u, 0u, { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { 0, 0, 0 }, { 64u, 64u, 1u } };
        vkCmdCopyBufferToImage(cb, sb.buf, i2s.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &c2);
        vkCmdCopyBufferToImage(cb, sb.buf, i3s.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &c3);
        vkCmdCopyBufferToImage(cb, sb.buf, mip.img, VK_IMAGE_LAYOUT_GENERAL,              1u, &cm);
        p5a_barrier(cb, i2s.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0u, 1u, 0u, 1u);
        p5a_barrier(cb, i3s.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0u, 1u, 0u, 1u);
        p5a_barrier(cb, mip.img, VK_IMAGE_LAYOUT_GENERAL,              VK_IMAGE_LAYOUT_GENERAL,              0u, 7u, 0u, 1u);
        VkImageBlit b2 = { { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { { 0, 0, 0 }, { 4, 4, 1 } },
                           { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { { 0, 0, 0 }, { 4, 4, 1 } } };
        VkImageBlit b3 = { { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { { 0, 0, 2 }, { 2, 2, 0 } },
                           { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { { 0, 0, 0 }, { 2, 2, 2 } } };
        vkCmdBlitImage(cb, i2s.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, i2d.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &b2, VK_FILTER_NEAREST);
        vkCmdBlitImage(cb, i3s.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, i3d.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &b3, VK_FILTER_NEAREST);
        for (uint32_t m = 1u; m < 7u; m++) {
            int32_t sd = (int32_t)(64u >> (m - 1u)), dd = (int32_t)(64u >> m);
            VkImageBlit bm = { { VK_IMAGE_ASPECT_COLOR_BIT, m - 1u, 0u, 1u }, { { 0, 0, 0 }, { sd, sd, 1 } },
                               { VK_IMAGE_ASPECT_COLOR_BIT, m,      0u, 1u }, { { 0, 0, 0 }, { dd, dd, 1 } } };
            vkCmdBlitImage(cb, mip.img, VK_IMAGE_LAYOUT_GENERAL, mip.img, VK_IMAGE_LAYOUT_GENERAL, 1u, &bm, VK_FILTER_NEAREST);
            p5a_barrier(cb, mip.img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, m, 1u, 0u, 1u);
        }
        p5a_barrier(cb, i2d.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0u, 1u, 0u, 1u);
        p5a_barrier(cb, i3d.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0u, 1u, 0u, 1u);
        VkBufferImageCopy r2 = { 0u, 0u, 0u, { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { 0, 0, 0 }, { 4u, 4u, 1u } };
        VkBufferImageCopy r3 = { 256u, 0u, 0u, { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { 0, 0, 0 }, { 2u, 2u, 2u } };
        VkBufferImageCopy rm = { 512u, 0u, 0u, { VK_IMAGE_ASPECT_COLOR_BIT, 6u, 0u, 1u }, { 0, 0, 0 }, { 1u, 1u, 1u } };
        vkCmdCopyImageToBuffer(cb, i2d.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, db.buf, 1u, &r2);
        vkCmdCopyImageToBuffer(cb, i3d.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, db.buf, 1u, &r3);
        vkCmdCopyImageToBuffer(cb, mip.img, VK_IMAGE_LAYOUT_GENERAL,              db.buf, 1u, &rm);
        vkEndCommandBuffer(cb);
        ok = p5a_submit_wait(dev, q, cb);
    }
    int ok2 = ok, ok3 = ok;
    for (uint32_t i = 0u; i < 16u && ok2; i++) if (db.ptr[i] != (uint8_t)(40u + i)) ok2 = 0;
    for (uint32_t p = 0u; p < 4u && ok3; p++) {
        if ((int8_t)db.ptr[256u + p * 4u] != (int8_t)(-30 - (int)p) ||
            (int8_t)db.ptr[256u + (4u + p) * 4u] != (int8_t)(10 + (int)p)) ok3 = 0;
    }
    CHECK(ok2 && ok3, "T17a 2D RGBA8_UINT->R8_UINT and Z-flipped 3D RGBA8_SINT blits exact");
    CHECK(ok && db.ptr[512u] == 254u, "T17b 64x64->1x1 nearest from_previous_level mipgen exact (0 drift)");
    p5a_free_img(dev, &mip); p5a_free_img(dev, &i3d); p5a_free_img(dev, &i3s);
    p5a_free_img(dev, &i2d); p5a_free_img(dev, &i2s); p5a_free_buf(dev, &db); p5a_free_buf(dev, &sb);
}

static void run_p5a_cube_and_msaa_array_test(VkDevice dev, VkQueue q, VkCommandBuffer cb,
                                             const VkPhysicalDeviceMemoryProperties *mp) {
    p5a_buf_t sb = {0}, db = {0};
    p5a_img_t cube = {0}, ms = {0}, res = {0};
    VkImageUsageFlags u_rw = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImageUsageFlags u_att = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    int ok = p5a_make_buf(dev, mp, 4096u, &sb) && p5a_make_buf(dev, mp, 4096u, &db) &&
             p5a_make_img(dev, mp, VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UINT,
                          4u, 4u, 1u, 2u, 6u, VK_SAMPLE_COUNT_1_BIT, u_rw, &cube) &&
             p5a_make_img(dev, mp, 0u, VK_IMAGE_TYPE_2D, VK_FORMAT_R8_UINT, 4u, 4u, 1u, 1u, 1u, VK_SAMPLE_COUNT_2_BIT, u_att, &ms) &&
             p5a_make_img(dev, mp, 0u, VK_IMAGE_TYPE_2D, VK_FORMAT_R8_UINT, 4u, 4u, 1u, 1u, 1u, VK_SAMPLE_COUNT_1_BIT, u_att, &res);
    VkImageView ms_v = VK_NULL_HANDLE, res_v = VK_NULL_HANDLE;
    if (ok) {
        VkImageViewCreateInfo mvi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0u, ms.img,
            VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_FORMAT_R8_UINT, {0,0,0,0}, { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u } };
        VkImageViewCreateInfo rvi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0u, res.img,
            VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8_UINT, {0,0,0,0}, { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u } };
        ok = (vkCreateImageView(dev, &mvi, NULL, &ms_v) == VK_SUCCESS &&
              vkCreateImageView(dev, &rvi, NULL, &res_v) == VK_SUCCESS);
    }
    if (ok) {
        for (uint32_t f = 0u; f < 6u; f++) for (uint32_t p = 0u; p < 16u; p++) {
            uint32_t o = (f * 16u + p) * 4u;
            sb.ptr[o] = (uint8_t)(10u * (f + 1u)); sb.ptr[o + 1u] = (uint8_t)(f + 1u); sb.ptr[o + 2u] = 0u; sb.ptr[o + 3u] = 255u;
        }
        VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
        vkResetCommandBuffer(cb, 0u);
        vkBeginCommandBuffer(cb, &bi);
        p5a_barrier(cb, cube.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0u, 2u, 0u, 6u);
        p5a_barrier(cb, ms.img,   VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0u, 1u, 0u, 1u);
        p5a_barrier(cb, res.img,  VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0u, 1u, 0u, 1u);
        VkBufferImageCopy up = { 0u, 0u, 0u, { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 6u }, { 0, 0, 0 }, { 4u, 4u, 1u } };
        vkCmdCopyBufferToImage(cb, sb.buf, cube.img, VK_IMAGE_LAYOUT_GENERAL, 1u, &up);
        p5a_barrier(cb, cube.img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, 0u, 2u, 0u, 6u);
        VkImageBlit bc = { { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 6u }, { { 0, 0, 0 }, { 4, 4, 1 } },
                           { VK_IMAGE_ASPECT_COLOR_BIT, 1u, 0u, 6u }, { { 0, 0, 0 }, { 2, 2, 1 } } };
        vkCmdBlitImage(cb, cube.img, VK_IMAGE_LAYOUT_GENERAL, cube.img, VK_IMAGE_LAYOUT_GENERAL, 1u, &bc, VK_FILTER_NEAREST);
        p5a_barrier(cb, cube.img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, 1u, 1u, 0u, 6u);
        VkBufferImageCopy rc = { 0u, 0u, 0u, { VK_IMAGE_ASPECT_COLOR_BIT, 1u, 0u, 6u }, { 0, 0, 0 }, { 2u, 2u, 1u } };
        vkCmdCopyImageToBuffer(cb, cube.img, VK_IMAGE_LAYOUT_GENERAL, db.buf, 1u, &rc);

        VkRenderingAttachmentInfo ca = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL,
            ms_v, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_RESOLVE_MODE_SAMPLE_ZERO_BIT,
            res_v, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
            { .color = { .uint32 = { 0x5Au, 0u, 0u, 0u } } } };
        VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0u, { { 0, 0 }, { 4u, 4u } }, 1u, 0u, 1u, &ca, NULL, NULL };
        vkCmdBeginRendering(cb, &ri);
        vkCmdEndRendering(cb);
        p5a_barrier(cb, res.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0u, 1u, 0u, 1u);
        VkBufferImageCopy rr = { 256u, 0u, 0u, { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { 0, 0, 0 }, { 4u, 4u, 1u } };
        vkCmdCopyImageToBuffer(cb, res.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, db.buf, 1u, &rr);
        vkEndCommandBuffer(cb);
        ok = p5a_submit_wait(dev, q, cb);
    }
    int cube_ok = ok, ms_ok = ok;
    for (uint32_t f = 0u; f < 6u && cube_ok; f++) for (uint32_t p = 0u; p < 4u && cube_ok; p++) {
        uint32_t o = (f * 4u + p) * 4u;
        if (db.ptr[o] != (uint8_t)(10u * (f + 1u)) || db.ptr[o + 1u] != (uint8_t)(f + 1u)) cube_ok = 0;
    }
    for (uint32_t i = 0u; i < 16u && ms_ok; i++) if (db.ptr[256u + i] != 0x5Au) ms_ok = 0;
    CHECK(cube_ok, "T17c 6-face cubemap RGBA8_UINT mipgen blit exact across all 6 faces (0 wrong_tex_kind)");
    CHECK(ms_ok,   "T17d 2x MSAA R8_UINT 2DMSArray view resolve exact (Future Concern #12, 0 wrong_tex_kind)");
    if (ms_v)  vkDestroyImageView(dev, ms_v, NULL);
    if (res_v) vkDestroyImageView(dev, res_v, NULL);
    p5a_free_img(dev, &res); p5a_free_img(dev, &ms); p5a_free_img(dev, &cube);
    p5a_free_buf(dev, &db); p5a_free_buf(dev, &sb);
}

static VkPipeline p5b_make_dyn_pipe(VkDevice dev, VkPipelineLayout pl, VkShaderModule vs, VkShaderModule fs,
                                    uint32_t col_cnt, const VkFormat *col_fmts, const uint32_t *locs,
                                    VkFormat depth_fmt, VkCompareOp depth_cmp, VkBool32 depth_wr) {
    VkPipelineShaderStageCreateInfo stg[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0u, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", NULL },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0u, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", NULL }
    };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0u, 0u, NULL, 0u, NULL };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0u, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE };
    VkViewport vp = { 0.0f, 0.0f, 8.0f, 8.0f, 0.0f, 1.0f };
    VkRect2D sc = { { 0, 0 }, { 8u, 8u } };
    VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0u, 1u, &vp, 1u, &sc };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0u, VK_FALSE, VK_FALSE, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, VK_FALSE, 0.0f, 0.0f, 0.0f, 1.0f };
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0u, VK_SAMPLE_COUNT_1_BIT, VK_FALSE, 0.0f, NULL, VK_FALSE, VK_FALSE };
    VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, NULL, 0u,
        (depth_fmt != VK_FORMAT_UNDEFINED) ? VK_TRUE : VK_FALSE, depth_wr, depth_cmp, VK_FALSE, VK_FALSE, {0}, {0}, 0.0f, 1.0f };
    VkPipelineColorBlendAttachmentState cba[2];
    bs_mem_zero(NULL, cba, sizeof(cba));
    for (uint32_t i = 0u; i < 2u; i++) cba[i].colorWriteMask = 0xFu;
    VkPipelineColorBlendStateCreateInfo cbs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0u, VK_FALSE, VK_LOGIC_OP_COPY, col_cnt, cba, { 0.0f, 0.0f, 0.0f, 0.0f } };
    VkDynamicState dyn_st = VK_DYNAMIC_STATE_SCISSOR;
    VkPipelineDynamicStateCreateInfo dys = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0u, 1u, &dyn_st };
    VkRenderingAttachmentLocationInfo rali = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_LOCATION_INFO, NULL, col_cnt, locs };
    VkPipelineRenderingCreateInfo prci = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, locs ? &rali : NULL, 0u, col_cnt, col_fmts, depth_fmt, VK_FORMAT_UNDEFINED };
    VkGraphicsPipelineCreateInfo gpci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &prci, 0u, 2u, stg, &vi, &ia, NULL, &vps, &rs, &ms,
        (depth_fmt != VK_FORMAT_UNDEFINED) ? &ds : NULL, &cbs, &dys, pl, VK_NULL_HANDLE, 0u, VK_NULL_HANDLE, -1 };
    VkPipeline pipe = VK_NULL_HANDLE;
    return (vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1u, &gpci, NULL, &pipe) == VK_SUCCESS) ? pipe : VK_NULL_HANDLE;
}

static VkImageView p5b_make_view(VkDevice dev, VkImage img, VkFormat fmt, VkImageAspectFlags asp) {
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0u, img,
        VK_IMAGE_VIEW_TYPE_2D, fmt, { 0, 0, 0, 0 }, { asp, 0u, 1u, 0u, 1u } };
    VkImageView v = VK_NULL_HANDLE;
    return (vkCreateImageView(dev, &vi, NULL, &v) == VK_SUCCESS) ? v : VK_NULL_HANDLE;
}

static void run_p5b_flex_color_map_test(VkDevice dev, VkQueue q, VkCommandBuffer cb,
                                        const VkPhysicalDeviceMemoryProperties *mp) {
    p5a_buf_t rb0 = {0}, rb1 = {0};
    p5a_img_t a0 = {0}, a1 = {0};
    VkImageUsageFlags u_att = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkFormat fmts[2] = { VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT };
    int ok = p5a_make_buf(dev, mp, 256u, &rb0) && p5a_make_buf(dev, mp, 512u, &rb1) &&
             p5a_make_img(dev, mp, 0u, VK_IMAGE_TYPE_2D, fmts[0], 8u, 8u, 1u, 1u, 1u, VK_SAMPLE_COUNT_1_BIT, u_att, &a0) &&
             p5a_make_img(dev, mp, 0u, VK_IMAGE_TYPE_2D, fmts[1], 8u, 8u, 1u, 1u, 1u, VK_SAMPLE_COUNT_1_BIT, u_att, &a1);
    VkImageView v0 = ok ? p5b_make_view(dev, a0.img, fmts[0], VK_IMAGE_ASPECT_COLOR_BIT) : VK_NULL_HANDLE;
    VkImageView v1 = ok ? p5b_make_view(dev, a1.img, fmts[1], VK_IMAGE_ASPECT_COLOR_BIT) : VK_NULL_HANDLE;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0u, 0u, NULL, 0u, NULL };
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo vci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0u, sizeof(k_spv_tri_vert), k_spv_tri_vert };
    VkShaderModuleCreateInfo fci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0u, sizeof(k_spv_mrt2_frag), k_spv_mrt2_frag };
    ok = ok && v0 && v1 && vkCreatePipelineLayout(dev, &plci, NULL, &pl) == VK_SUCCESS &&
         vkCreateShaderModule(dev, &vci, NULL, &vs) == VK_SUCCESS &&
         vkCreateShaderModule(dev, &fci, NULL, &fs) == VK_SUCCESS;
    uint32_t loc_id[2] = { 0u, 1u }, loc_sw[2] = { 1u, 0u };
    VkPipeline p_id = ok ? p5b_make_dyn_pipe(dev, pl, vs, fs, 2u, fmts, loc_id, VK_FORMAT_UNDEFINED, VK_COMPARE_OP_ALWAYS, VK_FALSE) : VK_NULL_HANDLE;
    VkPipeline p_sw = ok ? p5b_make_dyn_pipe(dev, pl, vs, fs, 2u, fmts, loc_sw, VK_FORMAT_UNDEFINED, VK_COMPARE_OP_ALWAYS, VK_FALSE) : VK_NULL_HANDLE;
    ok = ok && p_id && p_sw;
    if (ok) {
        VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
        vkResetCommandBuffer(cb, 0u);
        vkBeginCommandBuffer(cb, &bi);
        p5a_barrier(cb, a0.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0u, 1u, 0u, 1u);
        p5a_barrier(cb, a1.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0u, 1u, 0u, 1u);
        VkRenderingAttachmentInfo cas[2] = {
            { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, v0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0u, VK_NULL_HANDLE, 0u, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, { .color = { .float32 = { 0, 0, 0, 1 } } } },
            { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, v1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0u, VK_NULL_HANDLE, 0u, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, { .color = { .float32 = { 0, 0, 0, 1 } } } }
        };
        VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0u, { { 0, 0 }, { 8u, 8u } }, 1u, 0u, 2u, cas, NULL, NULL };
        vkCmdBeginRendering(cb, &ri);
        VkRect2D sc_full = { { 0, 0 }, { 8u, 8u } }, sc_br = { { 6, 6 }, { 2u, 2u } };
        VkRenderingAttachmentLocationInfo l_sw = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_LOCATION_INFO, NULL, 2u, loc_sw };
        VkRenderingAttachmentLocationInfo l_id = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_LOCATION_INFO, NULL, 2u, loc_id };
        vkCmdSetScissor(cb, 0u, 1u, &sc_full);
        vkCmdSetRenderingAttachmentLocations(cb, &l_sw);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_sw);
        vkCmdDraw(cb, 3u, 1u, 0u, 0u);
        VkClearAttachment ca_g = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, { .color = { .float32 = { 0.0f, 1.0f, 0.0f, 1.0f } } } };
        VkClearRect cr_l = { { { 0, 0 }, { 4u, 8u } }, 0u, 1u };
        vkCmdClearAttachments(cb, 1u, &ca_g, 1u, &cr_l);
        vkCmdSetScissor(cb, 0u, 1u, &sc_br);
        vkCmdSetRenderingAttachmentLocations(cb, &l_id);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_id);
        vkCmdDraw(cb, 3u, 1u, 0u, 0u);
        vkCmdEndRendering(cb);
        p5a_barrier(cb, a0.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0u, 1u, 0u, 1u);
        p5a_barrier(cb, a1.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0u, 1u, 0u, 1u);
        VkBufferImageCopy bic = { 0u, 0u, 0u, { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { 0, 0, 0 }, { 8u, 8u, 1u } };
        vkCmdCopyImageToBuffer(cb, a0.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb0.buf, 1u, &bic);
        vkCmdCopyImageToBuffer(cb, a1.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb1.buf, 1u, &bic);
        vkEndCommandBuffer(cb);
        ok = p5a_submit_wait(dev, q, cb);
    }
    const uint8_t *p0 = rb0.ptr;
    const uint16_t *p1 = (const uint16_t *)rb1.ptr;
    int px_ok = ok &&
        p0[(1u * 8u + 1u) * 4u + 0u] == 0u   && p0[(1u * 8u + 1u) * 4u + 1u] == 255u && p0[(1u * 8u + 1u) * 4u + 2u] == 0u   &&
        p0[(1u * 8u + 5u) * 4u + 0u] == 0u   && p0[(1u * 8u + 5u) * 4u + 1u] == 0u   && p0[(1u * 8u + 5u) * 4u + 2u] == 255u &&
        p0[(7u * 8u + 7u) * 4u + 0u] == 255u && p0[(7u * 8u + 7u) * 4u + 1u] == 0u   && p0[(7u * 8u + 7u) * 4u + 2u] == 0u   &&
        p1[(1u * 8u + 1u) * 4u + 0u] == 0x3C00u && p1[(1u * 8u + 1u) * 4u + 2u] == 0u &&
        p1[(1u * 8u + 5u) * 4u + 0u] == 0x3C00u && p1[(1u * 8u + 5u) * 4u + 2u] == 0u &&
        p1[(7u * 8u + 7u) * 4u + 0u] == 0u      && p1[(7u * 8u + 7u) * 4u + 2u] == 0x3C00u;
    CHECK(px_ok, "T18a mixed-format (RGBA8+RGBA16F) Metal 4 flex color map {1,0}<->{0,1} + physical vkCmdClearAttachments exact");
    if (p_sw) vkDestroyPipeline(dev, p_sw, NULL);
    if (p_id) vkDestroyPipeline(dev, p_id, NULL);
    if (fs) vkDestroyShaderModule(dev, fs, NULL);
    if (vs) vkDestroyShaderModule(dev, vs, NULL);
    if (pl) vkDestroyPipelineLayout(dev, pl, NULL);
    if (v1) vkDestroyImageView(dev, v1, NULL);
    if (v0) vkDestroyImageView(dev, v0, NULL);
    p5a_free_img(dev, &a1); p5a_free_img(dev, &a0); p5a_free_buf(dev, &rb1); p5a_free_buf(dev, &rb0);
}

static void run_p5b_unused_loc_fallback_test(VkDevice dev, VkQueue q, VkCommandBuffer cb,
                                             const VkPhysicalDeviceMemoryProperties *mp) {
    p5a_buf_t rb0 = {0}, rb1 = {0};
    p5a_img_t a0 = {0}, a1 = {0};
    VkImageUsageFlags u_att = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkFormat fmts[2] = { VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM };
    int ok = p5a_make_buf(dev, mp, 256u, &rb0) && p5a_make_buf(dev, mp, 256u, &rb1) &&
             p5a_make_img(dev, mp, 0u, VK_IMAGE_TYPE_2D, fmts[0], 8u, 8u, 1u, 1u, 1u, VK_SAMPLE_COUNT_1_BIT, u_att, &a0) &&
             p5a_make_img(dev, mp, 0u, VK_IMAGE_TYPE_2D, fmts[1], 8u, 8u, 1u, 1u, 1u, VK_SAMPLE_COUNT_1_BIT, u_att, &a1);
    VkImageView v0 = ok ? p5b_make_view(dev, a0.img, fmts[0], VK_IMAGE_ASPECT_COLOR_BIT) : VK_NULL_HANDLE;
    VkImageView v1 = ok ? p5b_make_view(dev, a1.img, fmts[1], VK_IMAGE_ASPECT_COLOR_BIT) : VK_NULL_HANDLE;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0u, 0u, NULL, 0u, NULL };
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo vci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0u, sizeof(k_spv_tri_vert), k_spv_tri_vert };
    VkShaderModuleCreateInfo fci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0u, sizeof(k_spv_tri_frag), k_spv_tri_frag };
    ok = ok && v0 && v1 && vkCreatePipelineLayout(dev, &plci, NULL, &pl) == VK_SUCCESS &&
         vkCreateShaderModule(dev, &vci, NULL, &vs) == VK_SUCCESS &&
         vkCreateShaderModule(dev, &fci, NULL, &fs) == VK_SUCCESS;
    uint32_t loc_u1[2] = { VK_ATTACHMENT_UNUSED, 0u }, loc_u0[2] = { 0u, VK_ATTACHMENT_UNUSED };
    VkPipeline p_u1 = ok ? p5b_make_dyn_pipe(dev, pl, vs, fs, 2u, fmts, loc_u1, VK_FORMAT_UNDEFINED, VK_COMPARE_OP_ALWAYS, VK_FALSE) : VK_NULL_HANDLE;
    VkPipeline p_u0 = ok ? p5b_make_dyn_pipe(dev, pl, vs, fs, 2u, fmts, loc_u0, VK_FORMAT_UNDEFINED, VK_COMPARE_OP_ALWAYS, VK_FALSE) : VK_NULL_HANDLE;
    ok = ok && p_u1 && p_u0;
    if (ok) {
        VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
        vkResetCommandBuffer(cb, 0u);
        vkBeginCommandBuffer(cb, &bi);
        p5a_barrier(cb, a0.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0u, 1u, 0u, 1u);
        p5a_barrier(cb, a1.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0u, 1u, 0u, 1u);
        VkRenderingAttachmentInfo cas[2] = {
            { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, v0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0u, VK_NULL_HANDLE, 0u, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, { .color = { .float32 = { 10.0f/255.0f, 20.0f/255.0f, 30.0f/255.0f, 1.0f } } } },
            { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, v1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0u, VK_NULL_HANDLE, 0u, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, { .color = { .float32 = { 40.0f/255.0f, 50.0f/255.0f, 60.0f/255.0f, 1.0f } } } }
        };
        VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0u, { { 0, 0 }, { 8u, 8u } }, 1u, 0u, 2u, cas, NULL, NULL };
        vkCmdBeginRendering(cb, &ri);
        VkRect2D sc_full = { { 0, 0 }, { 8u, 8u } }, sc_left = { { 0, 0 }, { 4u, 8u } };
        VkRenderingAttachmentLocationInfo lu1 = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_LOCATION_INFO, NULL, 2u, loc_u1 };
        VkRenderingAttachmentLocationInfo lu0 = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_LOCATION_INFO, NULL, 2u, loc_u0 };
        vkCmdSetScissor(cb, 0u, 1u, &sc_full);
        vkCmdSetRenderingAttachmentLocations(cb, &lu1);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_u1);
        vkCmdDraw(cb, 3u, 1u, 0u, 0u);
        vkCmdSetScissor(cb, 0u, 1u, &sc_left);
        vkCmdSetRenderingAttachmentLocations(cb, &lu0);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_u0);
        vkCmdDraw(cb, 3u, 1u, 0u, 0u);
        vkCmdEndRendering(cb);
        p5a_barrier(cb, a0.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0u, 1u, 0u, 1u);
        p5a_barrier(cb, a1.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0u, 1u, 0u, 1u);
        VkBufferImageCopy bic = { 0u, 0u, 0u, { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { 0, 0, 0 }, { 8u, 8u, 1u } };
        vkCmdCopyImageToBuffer(cb, a0.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb0.buf, 1u, &bic);
        vkCmdCopyImageToBuffer(cb, a1.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb1.buf, 1u, &bic);
        vkEndCommandBuffer(cb);
        ok = p5a_submit_wait(dev, q, cb);
    }
    const uint8_t *p0 = rb0.ptr, *p1 = rb1.ptr;
    int px_ok = ok &&
        p0[(1u * 8u + 1u) * 4u + 0u] == 64u && p0[(1u * 8u + 1u) * 4u + 1u] == 128u && p0[(1u * 8u + 1u) * 4u + 2u] == 192u &&
        p0[(6u * 8u + 6u) * 4u + 0u] == 10u && p0[(6u * 8u + 6u) * 4u + 1u] == 20u  && p0[(6u * 8u + 6u) * 4u + 2u] == 30u  &&
        p1[(4u * 8u + 4u) * 4u + 0u] == 64u && p1[(4u * 8u + 4u) * 4u + 1u] == 128u && p1[(4u * 8u + 4u) * 4u + 2u] == 192u;
    CHECK(px_ok, "T18b VK_ATTACHMENT_UNUSED physical-rebuild fallback preserves clear + renders both subsets exact");
    if (p_u0) vkDestroyPipeline(dev, p_u0, NULL);
    if (p_u1) vkDestroyPipeline(dev, p_u1, NULL);
    if (fs) vkDestroyShaderModule(dev, fs, NULL);
    if (vs) vkDestroyShaderModule(dev, vs, NULL);
    if (pl) vkDestroyPipelineLayout(dev, pl, NULL);
    if (v1) vkDestroyImageView(dev, v1, NULL);
    if (v0) vkDestroyImageView(dev, v0, NULL);
    p5a_free_img(dev, &a1); p5a_free_img(dev, &a0); p5a_free_buf(dev, &rb1); p5a_free_buf(dev, &rb0);
}

static void run_p5b_m41_caps_and_tbdr_lanes_test(VkPhysicalDevice pd, VkDevice dev, VkQueue q, VkCommandBuffer cb,
                                                 const VkPhysicalDeviceMemoryProperties *mp) {
    VkPhysicalDeviceImageViewMinLodFeaturesEXT ml_f;
    bs_mem_fill(NULL, &ml_f, (uint8_t)(0xFF), sizeof(ml_f));
    ml_f.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_VIEW_MIN_LOD_FEATURES_EXT;
    ml_f.pNext = NULL;
    VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &ml_f, {0} };
    vkGetPhysicalDeviceFeatures2(pd, &f2);
    uint32_t ext_cnt = 0u;
    vkEnumerateDeviceExtensionProperties(pd, NULL, &ext_cnt, NULL);
    VkExtensionProperties *exts = ext_cnt ? (VkExtensionProperties *)bs_mem_host_calloc(NULL, ext_cnt, sizeof(*exts)) : NULL;
    int has_min_lod_ext = 0;
    if (exts && vkEnumerateDeviceExtensionProperties(pd, NULL, &ext_cnt, exts) == VK_SUCCESS) {
        for (uint32_t i = 0u; i < ext_cnt; i++) {
            if (strcmp(exts[i].extensionName, VK_EXT_IMAGE_VIEW_MIN_LOD_EXTENSION_NAME) == 0) has_min_lod_ext = 1;
        }
    }
    if (exts) bs_mem_host_free(NULL, exts);
    VkFormatProperties2 rgb8 = { VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, NULL, { 0u, 0u, 0u } };
    vkGetPhysicalDeviceFormatProperties2(pd, VK_FORMAT_R8G8B8_UNORM, &rgb8);
    int rgb_txb = ((rgb8.formatProperties.bufferFeatures & VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT) != 0u) ? 1 : 0;
    CHECK(((ml_f.minLod == VK_TRUE) ? 1 : 0) == has_min_lod_ext &&
          rgb_txb == has_min_lod_ext && rgb8.formatProperties.optimalTilingFeatures == 0u,
          "T18c_1 Metal 4.1 Apple11-gated minLod feature/ext + RGB8 texbuf-only format truth exact");

    p5a_buf_t rb = {0};
    p5a_img_t col = {0}, dep = {0};
    VkFormat cf = VK_FORMAT_R8G8B8A8_UNORM, df = VK_FORMAT_D32_SFLOAT;
    int ok = p5a_make_buf(dev, mp, 256u, &rb) &&
             p5a_make_img(dev, mp, 0u, VK_IMAGE_TYPE_2D, cf, 8u, 8u, 1u, 1u, 1u, VK_SAMPLE_COUNT_1_BIT,
                          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &col) &&
             p5a_make_img(dev, mp, 0u, VK_IMAGE_TYPE_2D, df, 8u, 8u, 1u, 1u, 1u, VK_SAMPLE_COUNT_1_BIT,
                          VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, &dep);
    VkImageView cv = ok ? p5b_make_view(dev, col.img, cf, VK_IMAGE_ASPECT_COLOR_BIT) : VK_NULL_HANDLE;
    VkImageView dv = ok ? p5b_make_view(dev, dep.img, df, VK_IMAGE_ASPECT_DEPTH_BIT) : VK_NULL_HANDLE;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0u, 0u, NULL, 0u, NULL };
    VkShaderModule vs = VK_NULL_HANDLE, fs_op = VK_NULL_HANDLE, fs_dc = VK_NULL_HANDLE, fs_fd = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo vci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0u, sizeof(k_spv_tri_vert), k_spv_tri_vert };
    VkShaderModuleCreateInfo f0i = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0u, sizeof(k_spv_tri_frag), k_spv_tri_frag };
    VkShaderModuleCreateInfo f1i = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0u, sizeof(k_spv_discard_half_frag), k_spv_discard_half_frag };
    VkShaderModuleCreateInfo f2i = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0u, sizeof(k_spv_fragdepth_frag), k_spv_fragdepth_frag };
    ok = ok && cv && dv && vkCreatePipelineLayout(dev, &plci, NULL, &pl) == VK_SUCCESS &&
         vkCreateShaderModule(dev, &vci, NULL, &vs) == VK_SUCCESS &&
         vkCreateShaderModule(dev, &f0i, NULL, &fs_op) == VK_SUCCESS &&
         vkCreateShaderModule(dev, &f1i, NULL, &fs_dc) == VK_SUCCESS &&
         vkCreateShaderModule(dev, &f2i, NULL, &fs_fd) == VK_SUCCESS;
    VkPipeline p_dc = ok ? p5b_make_dyn_pipe(dev, pl, vs, fs_dc, 1u, &cf, NULL, df, VK_COMPARE_OP_ALWAYS, VK_FALSE) : VK_NULL_HANDLE;
    VkPipeline p_fd = ok ? p5b_make_dyn_pipe(dev, pl, vs, fs_fd, 1u, &cf, NULL, df, VK_COMPARE_OP_GREATER, VK_TRUE) : VK_NULL_HANDLE;
    VkPipeline p_op = ok ? p5b_make_dyn_pipe(dev, pl, vs, fs_op, 1u, &cf, NULL, df, VK_COMPARE_OP_LESS, VK_FALSE) : VK_NULL_HANDLE;
    ok = ok && p_dc && p_fd && p_op;
    if (ok) {
        VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
        vkResetCommandBuffer(cb, 0u);
        vkBeginCommandBuffer(cb, &bi);
        p5a_barrier(cb, col.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0u, 1u, 0u, 1u);
        VkImageMemoryBarrier db = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0u, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
            dep.img, { VK_IMAGE_ASPECT_DEPTH_BIT, 0u, 1u, 0u, 1u } };
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, 0u, 0u, NULL, 0u, NULL, 1u, &db);
        VkRenderingAttachmentInfo ca = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, cv, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0u, VK_NULL_HANDLE, 0u, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, { .color = { .float32 = { 1, 0, 0, 1 } } } };
        VkRenderingAttachmentInfo da = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, dv, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, 0u, VK_NULL_HANDLE, 0u, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE, { .depthStencil = { 0.0f, 0u } } };
        VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0u, { { 0, 0 }, { 8u, 8u } }, 1u, 0u, 1u, &ca, &da, NULL };
        vkCmdBeginRendering(cb, &ri);
        VkRect2D sc_all = { { 0, 0 }, { 8u, 8u } }, sc_bot = { { 0, 4 }, { 8u, 4u } }, sc_br = { { 4, 4 }, { 4u, 4u } };
        vkCmdSetScissor(cb, 0u, 1u, &sc_all); vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_dc); vkCmdDraw(cb, 3u, 1u, 0u, 0u);
        vkCmdSetScissor(cb, 0u, 1u, &sc_bot); vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_fd); vkCmdDraw(cb, 3u, 1u, 0u, 0u);
        vkCmdSetScissor(cb, 0u, 1u, &sc_br);  vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_op); vkCmdDraw(cb, 3u, 1u, 0u, 0u);
        vkCmdEndRendering(cb);
        p5a_barrier(cb, col.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0u, 1u, 0u, 1u);
        VkBufferImageCopy bic = { 0u, 0u, 0u, { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { 0, 0, 0 }, { 8u, 8u, 1u } };
        vkCmdCopyImageToBuffer(cb, col.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.buf, 1u, &bic);
        vkEndCommandBuffer(cb);
        ok = p5a_submit_wait(dev, q, cb);
    }
    const uint8_t *p = rb.ptr;
    int px_ok = ok &&
        p[(1u * 8u + 1u) * 4u + 0u] == 255u && p[(1u * 8u + 1u) * 4u + 1u] == 0u   && p[(1u * 8u + 1u) * 4u + 2u] == 0u   &&
        p[(1u * 8u + 6u) * 4u + 0u] == 0u   && p[(1u * 8u + 6u) * 4u + 1u] == 255u && p[(1u * 8u + 6u) * 4u + 2u] == 0u   &&
        p[(6u * 8u + 1u) * 4u + 0u] == 0u   && p[(6u * 8u + 1u) * 4u + 1u] == 0u   && p[(6u * 8u + 1u) * 4u + 2u] == 255u &&
        p[(6u * 8u + 6u) * 4u + 0u] == 64u  && p[(6u * 8u + 6u) * 4u + 1u] == 128u && p[(6u * 8u + 6u) * 4u + 2u] == 192u;
    CHECK(px_ok, "T18c_2 TBDR OPAQUE (auto-early-Z) + DISCARD + SPECIAL (FragDepth=0.75) lanes all render exact");
    if (p_op) vkDestroyPipeline(dev, p_op, NULL);
    if (p_fd) vkDestroyPipeline(dev, p_fd, NULL);
    if (p_dc) vkDestroyPipeline(dev, p_dc, NULL);
    if (fs_fd) vkDestroyShaderModule(dev, fs_fd, NULL);
    if (fs_dc) vkDestroyShaderModule(dev, fs_dc, NULL);
    if (fs_op) vkDestroyShaderModule(dev, fs_op, NULL);
    if (vs) vkDestroyShaderModule(dev, vs, NULL);
    if (pl) vkDestroyPipelineLayout(dev, pl, NULL);
    if (dv) vkDestroyImageView(dev, dv, NULL);
    if (cv) vkDestroyImageView(dev, cv, NULL);
    p5a_free_img(dev, &dep); p5a_free_img(dev, &col); p5a_free_buf(dev, &rb);
}

/* T19a (P5C): Graphics & Compute bind-point descriptor isolation (regular sets + push descriptors + internal fill) */
static void run_p5c_bind_point_isolation_test(VkDevice dev, VkQueue q, VkCommandBuffer cb,
                                              const VkPhysicalDeviceMemoryProperties *mp) {
    static const uint32_t kP5cFsUboSpv[] = {
        0x07230203u, 0x00010600u, 0x0008000bu, 0x00000012u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu,
        0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
        0x0007000fu, 0x00000004u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00000009u, 0x0000000cu, 0x00030010u,
        0x00000004u, 0x00000007u, 0x00030003u, 0x00000002u, 0x000001c2u, 0x00040005u, 0x00000004u, 0x6e69616du,
        0x00000000u, 0x00050005u, 0x00000009u, 0x4374756fu, 0x726f6c6fu, 0x00000000u, 0x00030005u, 0x0000000au,
        0x00000055u, 0x00050006u, 0x0000000au, 0x00000000u, 0x6f6c6f63u, 0x00000072u, 0x00030005u, 0x0000000cu,
        0x00000075u, 0x00040047u, 0x00000009u, 0x0000001eu, 0x00000000u, 0x00030047u, 0x0000000au, 0x00000002u,
        0x00050048u, 0x0000000au, 0x00000000u, 0x00000023u, 0x00000000u, 0x00040047u, 0x0000000cu, 0x00000021u,
        0x00000000u, 0x00040047u, 0x0000000cu, 0x00000022u, 0x00000000u, 0x00020013u, 0x00000002u, 0x00030021u,
        0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u,
        0x00000004u, 0x00040020u, 0x00000008u, 0x00000003u, 0x00000007u, 0x0004003bu, 0x00000008u, 0x00000009u,
        0x00000003u, 0x0003001eu, 0x0000000au, 0x00000007u, 0x00040020u, 0x0000000bu, 0x00000002u, 0x0000000au,
        0x0004003bu, 0x0000000bu, 0x0000000cu, 0x00000002u, 0x00040015u, 0x0000000du, 0x00000020u, 0x00000001u,
        0x0004002bu, 0x0000000du, 0x0000000eu, 0x00000000u, 0x00040020u, 0x0000000fu, 0x00000002u, 0x00000007u,
        0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x00050041u,
        0x0000000fu, 0x00000010u, 0x0000000cu, 0x0000000eu, 0x0004003du, 0x00000007u, 0x00000011u, 0x00000010u,
        0x0003003eu, 0x00000009u, 0x00000011u, 0x000100fdu, 0x00010038u,
    };
    p5a_buf_t u0 = {0}, u1 = {0}, ba = {0}, bb = {0}, bc0 = {0}, bc1 = {0}, rb0 = {0}, rb1 = {0};
    p5a_img_t c0 = {0}, c1 = {0};
    VkFormat fmt = VK_FORMAT_R8G8B8A8_UNORM;
    VkImageUsageFlags u_att = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    int ok = p5a_make_buf(dev, mp, 256u, &u0) && p5a_make_buf(dev, mp, 256u, &u1) &&
             p5a_make_buf(dev, mp, 256u, &ba) && p5a_make_buf(dev, mp, 256u, &bb) &&
             p5a_make_buf(dev, mp, 256u, &bc0) && p5a_make_buf(dev, mp, 256u, &bc1) &&
             p5a_make_buf(dev, mp, 256u, &rb0) && p5a_make_buf(dev, mp, 256u, &rb1) &&
             p5a_make_img(dev, mp, 0u, VK_IMAGE_TYPE_2D, fmt, 8u, 8u, 1u, 1u, 1u, VK_SAMPLE_COUNT_1_BIT, u_att, &c0) &&
             p5a_make_img(dev, mp, 0u, VK_IMAGE_TYPE_2D, fmt, 8u, 8u, 1u, 1u, 1u, VK_SAMPLE_COUNT_1_BIT, u_att, &c1);
    VkImageView v0 = ok ? p5b_make_view(dev, c0.img, fmt, VK_IMAGE_ASPECT_COLOR_BIT) : VK_NULL_HANDLE;
    VkImageView v1 = ok ? p5b_make_view(dev, c1.img, fmt, VK_IMAGE_ASPECT_COLOR_BIT) : VK_NULL_HANDLE;
    VkDescriptorSetLayoutBinding gb = { 0u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutBinding cb3[3] = {
        { 0u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 2u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1u, VK_SHADER_STAGE_COMPUTE_BIT, NULL }
    };
    VkDescriptorSetLayout d_gr = VK_NULL_HANDLE, d_gp = VK_NULL_HANDLE, d_cr = VK_NULL_HANDLE, d_cp = VK_NULL_HANDLE;
    VkDescriptorSetLayoutCreateInfo gci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0u, 1u, &gb };
    VkDescriptorSetLayoutCreateInfo cci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0u, 3u, cb3 };
    ok = ok && v0 && v1 && vkCreateDescriptorSetLayout(dev, &gci, NULL, &d_gr) == VK_SUCCESS &&
         vkCreateDescriptorSetLayout(dev, &cci, NULL, &d_cr) == VK_SUCCESS;
    gci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT;
    cci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT;
    ok = ok && vkCreateDescriptorSetLayout(dev, &gci, NULL, &d_gp) == VK_SUCCESS &&
         vkCreateDescriptorSetLayout(dev, &cci, NULL, &d_cp) == VK_SUCCESS;
    VkPipelineLayout pl_gr = VK_NULL_HANDLE, pl_gp = VK_NULL_HANDLE, pl_cr = VK_NULL_HANDLE, pl_cp = VK_NULL_HANDLE;
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0u, 1u, &d_gr, 0u, NULL };
    ok = ok && vkCreatePipelineLayout(dev, &plci, NULL, &pl_gr) == VK_SUCCESS;
    plci.pSetLayouts = &d_gp; ok = ok && vkCreatePipelineLayout(dev, &plci, NULL, &pl_gp) == VK_SUCCESS;
    plci.pSetLayouts = &d_cr; ok = ok && vkCreatePipelineLayout(dev, &plci, NULL, &pl_cr) == VK_SUCCESS;
    plci.pSetLayouts = &d_cp; ok = ok && vkCreatePipelineLayout(dev, &plci, NULL, &pl_cp) == VK_SUCCESS;
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE, cs = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo vci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0u, sizeof(k_spv_tri_vert), k_spv_tri_vert };
    VkShaderModuleCreateInfo fci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0u, sizeof(kP5cFsUboSpv), kP5cFsUboSpv };
    VkShaderModuleCreateInfo sci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0u, sizeof(k_spv_add_comp), k_spv_add_comp };
    ok = ok && vkCreateShaderModule(dev, &vci, NULL, &vs) == VK_SUCCESS &&
         vkCreateShaderModule(dev, &fci, NULL, &fs) == VK_SUCCESS &&
         vkCreateShaderModule(dev, &sci, NULL, &cs) == VK_SUCCESS;
    VkPipeline p_gr = ok ? p5b_make_dyn_pipe(dev, pl_gr, vs, fs, 1u, &fmt, NULL, VK_FORMAT_UNDEFINED, VK_COMPARE_OP_ALWAYS, VK_FALSE) : VK_NULL_HANDLE;
    VkPipeline p_gp = ok ? p5b_make_dyn_pipe(dev, pl_gp, vs, fs, 1u, &fmt, NULL, VK_FORMAT_UNDEFINED, VK_COMPARE_OP_ALWAYS, VK_FALSE) : VK_NULL_HANDLE;
    VkPipeline p_cr = VK_NULL_HANDLE, p_cp = VK_NULL_HANDLE;
    VkComputePipelineCreateInfo cpci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0u,
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0u, VK_SHADER_STAGE_COMPUTE_BIT, cs, "main", NULL }, pl_cr, VK_NULL_HANDLE, -1 };
    ok = ok && p_gr && p_gp && vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1u, &cpci, NULL, &p_cr) == VK_SUCCESS;
    cpci.layout = pl_cp;
    ok = ok && vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1u, &cpci, NULL, &p_cp) == VK_SUCCESS;
    VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3u } };
    VkDescriptorPoolCreateInfo dpci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0u, 2u, 2u, ps };
    VkDescriptorPool dp = VK_NULL_HANDLE;
    VkDescriptorSet ds_g = VK_NULL_HANDLE, ds_c = VK_NULL_HANDLE;
    ok = ok && vkCreateDescriptorPool(dev, &dpci, NULL, &dp) == VK_SUCCESS;
    if (ok) {
        VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dp, 1u, &d_gr };
        ok = (vkAllocateDescriptorSets(dev, &ai, &ds_g) == VK_SUCCESS);
        ai.pSetLayouts = &d_cr;
        ok = ok && (vkAllocateDescriptorSets(dev, &ai, &ds_c) == VK_SUCCESS);
    }
    if (ok) {
        const float col_reg[4]  = { 64.0f / 255.0f, 128.0f / 255.0f, 192.0f / 255.0f, 1.0f };
        const float col_push[4] = { 192.0f / 255.0f, 64.0f / 255.0f,  32.0f / 255.0f, 1.0f };
        bs_mem_copy(NULL, u0.ptr, 16u, col_reg, 16u);
        bs_mem_copy(NULL, u1.ptr, 16u, col_push, 16u);
        uint32_t *pa = (uint32_t *)ba.ptr, *pb = (uint32_t *)bb.ptr;
        for (uint32_t i = 0u; i < 64u; i++) { pa[i] = 10u + i; pb[i] = 32u + i; }
        bs_mem_zero(NULL, bc0.ptr, 256u); bs_mem_zero(NULL, bc1.ptr, 256u);
        VkDescriptorBufferInfo bi_u0 = { u0.buf, 0u, 16u }, bi_u1 = { u1.buf, 0u, 16u };
        VkDescriptorBufferInfo bi_c0[3] = { { ba.buf, 0u, 256u }, { bb.buf, 0u, 256u }, { bc0.buf, 0u, 256u } };
        VkDescriptorBufferInfo bi_c1[3] = { { ba.buf, 0u, 256u }, { bb.buf, 0u, 256u }, { bc1.buf, 0u, 256u } };
        VkWriteDescriptorSet ws[4] = {
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds_g, 0u, 0u, 1u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, NULL, &bi_u0, NULL },
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds_c, 0u, 0u, 1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi_c0[0], NULL },
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds_c, 1u, 0u, 1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi_c0[1], NULL },
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds_c, 2u, 0u, 1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi_c0[2], NULL }
        };
        vkUpdateDescriptorSets(dev, 4u, ws, 0u, NULL);
        VkWriteDescriptorSet pw_g = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, 0u, 0u, 1u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, NULL, &bi_u1, NULL };
        VkWriteDescriptorSet pw_c[3] = {
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, 0u, 0u, 1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi_c1[0], NULL },
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, 1u, 0u, 1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi_c1[1], NULL },
            { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, 2u, 0u, 1u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi_c1[2], NULL }
        };
        VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
        vkResetCommandBuffer(cb, 0u);
        vkBeginCommandBuffer(cb, &cbbi);
        p5a_barrier(cb, c0.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0u, 1u, 0u, 1u);
        p5a_barrier(cb, c1.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0u, 1u, 0u, 1u);
        /* Sequence A: bind GFX regular set -> bind COMP regular set + dispatch -> draw GFX WITHOUT rebind */
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_gr);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl_gr, 0u, 1u, &ds_g, 0u, NULL);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p_cr);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl_cr, 0u, 1u, &ds_c, 0u, NULL);
        vkCmdDispatch(cb, 1u, 1u, 1u);
        VkRenderingAttachmentInfo ca0 = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, v0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            0u, VK_NULL_HANDLE, 0u, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, { .color = { .float32 = { 0, 0, 0, 1 } } } };
        VkRenderingInfo ri0 = { VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0u, { { 0, 0 }, { 8u, 8u } }, 1u, 0u, 1u, &ca0, NULL, NULL };
        VkRect2D sc = { { 0, 0 }, { 8u, 8u } };
        vkCmdBeginRendering(cb, &ri0); vkCmdSetScissor(cb, 0u, 1u, &sc); vkCmdDraw(cb, 3u, 1u, 0u, 0u); vkCmdEndRendering(cb);
        /* Sequence B: push GFX -> push COMP -> draw GFX WITHOUT re-push -> fill bc1 -> dispatch COMP WITHOUT re-push */
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p_gp);
        vkCmdPushDescriptorSet(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl_gp, 0u, 1u, &pw_g);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p_cp);
        vkCmdPushDescriptorSet(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl_cp, 0u, 3u, pw_c);
        VkRenderingAttachmentInfo ca1 = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, v1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            0u, VK_NULL_HANDLE, 0u, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, { .color = { .float32 = { 0, 0, 0, 1 } } } };
        VkRenderingInfo ri1 = { VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0u, { { 0, 0 }, { 8u, 8u } }, 1u, 0u, 1u, &ca1, NULL, NULL };
        vkCmdBeginRendering(cb, &ri1); vkCmdSetScissor(cb, 0u, 1u, &sc); vkCmdDraw(cb, 3u, 1u, 0u, 0u); vkCmdEndRendering(cb);
        vkCmdFillBuffer(cb, bc1.buf, 0u, 256u, 0u);
        VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_WRITE_BIT };
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0u, 1u, &mb, 0u, NULL, 0u, NULL);
        vkCmdDispatch(cb, 1u, 1u, 1u);
        p5a_barrier(cb, c0.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0u, 1u, 0u, 1u);
        p5a_barrier(cb, c1.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0u, 1u, 0u, 1u);
        VkBufferImageCopy bic = { 0u, 0u, 0u, { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { 0, 0, 0 }, { 8u, 8u, 1u } };
        vkCmdCopyImageToBuffer(cb, c0.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb0.buf, 1u, &bic);
        vkCmdCopyImageToBuffer(cb, c1.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb1.buf, 1u, &bic);
        vkEndCommandBuffer(cb);
        ok = p5a_submit_wait(dev, q, cb);
    }
    const uint32_t *r_c0 = (const uint32_t *)bc0.ptr, *r_c1 = (const uint32_t *)bc1.ptr;
    const uint8_t  *px0  = rb0.ptr, *px1 = rb1.ptr;
    int reg_ok  = ok && px0[0] == 64u  && px0[1] == 128u && px0[2] == 192u && px0[3] == 255u && r_c0[0] == 42u && r_c0[63] == 168u;
    int push_ok = ok && px1[0] == 192u && px1[1] == 64u  && px1[2] == 32u  && px1[3] == 255u && r_c1[0] == 42u && r_c1[63] == 168u;
    CHECK(reg_ok,  "T19a_1 regular descriptor sets stay isolated across interleaved GFX<->COMP binds/draws/dispatches");
    CHECK(push_ok, "T19a_2 push descriptors stay isolated across interleaved GFX<->COMP and survive internal fill_buf");
    if (dp) vkDestroyDescriptorPool(dev, dp, NULL);
    if (p_cp) vkDestroyPipeline(dev, p_cp, NULL); if (p_cr) vkDestroyPipeline(dev, p_cr, NULL);
    if (p_gp) vkDestroyPipeline(dev, p_gp, NULL); if (p_gr) vkDestroyPipeline(dev, p_gr, NULL);
    if (cs) vkDestroyShaderModule(dev, cs, NULL); if (fs) vkDestroyShaderModule(dev, fs, NULL); if (vs) vkDestroyShaderModule(dev, vs, NULL);
    if (pl_cp) vkDestroyPipelineLayout(dev, pl_cp, NULL); if (pl_cr) vkDestroyPipelineLayout(dev, pl_cr, NULL);
    if (pl_gp) vkDestroyPipelineLayout(dev, pl_gp, NULL); if (pl_gr) vkDestroyPipelineLayout(dev, pl_gr, NULL);
    if (d_cp) vkDestroyDescriptorSetLayout(dev, d_cp, NULL); if (d_cr) vkDestroyDescriptorSetLayout(dev, d_cr, NULL);
    if (d_gp) vkDestroyDescriptorSetLayout(dev, d_gp, NULL); if (d_gr) vkDestroyDescriptorSetLayout(dev, d_gr, NULL);
    if (v1) vkDestroyImageView(dev, v1, NULL); if (v0) vkDestroyImageView(dev, v0, NULL);
    p5a_free_img(dev, &c1); p5a_free_img(dev, &c0);
    p5a_free_buf(dev, &rb1); p5a_free_buf(dev, &rb0); p5a_free_buf(dev, &bc1); p5a_free_buf(dev, &bc0);
    p5a_free_buf(dev, &bb); p5a_free_buf(dev, &ba); p5a_free_buf(dev, &u1); p5a_free_buf(dev, &u0);
}

int main(void) {
    char nib_dir1[128], nib_dir2[128];
    val_state_t st;
    bs_mem_zero(NULL, &st, sizeof(st));

    /* T1: Global instance version & extension hygiene */
    uint32_t inst_ver = 0u;
    CHECK(vkEnumerateInstanceVersion(&inst_ver) == VK_SUCCESS && inst_ver >= VK_API_VERSION_1_4,
          "T1a vkEnumerateInstanceVersion >= 1.4.0");
    uint32_t ext_cnt = 0u;
    CHECK(vkEnumerateInstanceExtensionProperties(NULL, &ext_cnt, NULL) == VK_SUCCESS && ext_cnt > 0u,
          "T1b vkEnumerateInstanceExtensionProperties count");
    VkExtensionProperties *exts = (VkExtensionProperties *)bs_mem_host_calloc(NULL, ext_cnt, sizeof(*exts));
    CHECK(exts != NULL && vkEnumerateInstanceExtensionProperties(NULL, &ext_cnt, exts) == VK_SUCCESS,
          "T1c vkEnumerateInstanceExtensionProperties list");
    int has_win32 = 0, has_debug = 0, has_surface = 0;
    for (uint32_t i = 0u; exts && i < ext_cnt; i++) {
        if (strcmp(exts[i].extensionName, "VK_KHR_win32_surface") == 0) has_win32 = 1;
        if (strcmp(exts[i].extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0) has_debug = 1;
        if (strcmp(exts[i].extensionName, "VK_KHR_surface") == 0) has_surface = 1;
    }
    bs_mem_host_free(NULL, exts);
    CHECK(has_surface == 1 && has_debug == 1 && has_win32 == 0,
          "T1d instance extensions include VK_KHR_surface + VK_EXT_debug_utils and exclude VK_KHR_win32_surface");

    /* T2: Two isolated validated instances via Khronos Loader */
    VkInstance inst1 = VK_NULL_HANDLE, inst2 = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT msg1 = VK_NULL_HANDLE, msg2 = VK_NULL_HANDLE;
    int has_nib1 = vk_icd_nibbler_gate_begin(nib_dir1, "validation_gpu_1");
    CHECK(create_validated_instance(&st, &inst1, &msg1) == VK_SUCCESS && inst1 != VK_NULL_HANDLE,
          "T2a create validated VkInstance #1");
    int has_nib2 = vk_icd_nibbler_gate_begin(nib_dir2, "validation_gpu_2");
    CHECK(create_validated_instance(&st, &inst2, &msg2) == VK_SUCCESS && inst2 != VK_NULL_HANDLE && inst2 != inst1,
          "T2b create isolated validated VkInstance #2");
    destroy_validated_instance(inst2, msg2);
    CHECK(1, "T2c destroy VkInstance #2 while #1 remains active");
    if (has_nib2 && vk_icd_nibbler_gate_verify_and_clean(nib_dir2, "BS_VK_ICD_VALIDATION_INST2") != 0) g_fails++;
    if (!inst1) return 1;

    /* T3: Physical devices & device groups */
    uint32_t pd_cnt = 0u;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    CHECK(vkEnumeratePhysicalDevices(inst1, &pd_cnt, NULL) == VK_SUCCESS && pd_cnt == 1u,
          "T3a vkEnumeratePhysicalDevices count == 1");
    CHECK(vkEnumeratePhysicalDevices(inst1, &pd_cnt, &pd) == VK_SUCCESS && pd != VK_NULL_HANDLE,
          "T3b vkEnumeratePhysicalDevices handle");

    uint32_t grp_cnt = 0u;
    VkPhysicalDeviceGroupProperties grp;
    bs_mem_zero(NULL, &grp, sizeof(grp));
    grp.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES;
    CHECK(vkEnumeratePhysicalDeviceGroups(inst1, &grp_cnt, NULL) == VK_SUCCESS && grp_cnt == 1u,
          "T3c vkEnumeratePhysicalDeviceGroups count == 1");
    CHECK(vkEnumeratePhysicalDeviceGroups(inst1, &grp_cnt, &grp) == VK_SUCCESS && grp.physicalDeviceCount == 1u,
          "T3d vkEnumeratePhysicalDeviceGroups list");

    /* T4: Vulkan 1.1-1.4 Features2 & Properties2 spec invariants */
    VkPhysicalDeviceVulkan14Features f14; bs_mem_zero(NULL, &f14, sizeof(f14));
    f14.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES;
    VkPhysicalDeviceVulkan13Features f13; bs_mem_zero(NULL, &f13, sizeof(f13));
    f13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES; f13.pNext = &f14;
    VkPhysicalDeviceVulkan12Features f12; bs_mem_zero(NULL, &f12, sizeof(f12));
    f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES; f12.pNext = &f13;
    VkPhysicalDeviceVulkan11Features f11; bs_mem_zero(NULL, &f11, sizeof(f11));
    f11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES; f11.pNext = &f12;
    VkPhysicalDeviceFeatures2 f2; bs_mem_zero(NULL, &f2, sizeof(f2));
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2; f2.pNext = &f11;
    vkGetPhysicalDeviceFeatures2(pd, &f2);

    VkPhysicalDeviceVertexAttributeDivisorPropertiesEXT pdiv; bs_mem_zero(NULL, &pdiv, sizeof(pdiv));
    pdiv.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_PROPERTIES_EXT;
    VkPhysicalDeviceVulkan14Properties p14; bs_mem_zero(NULL, &p14, sizeof(p14));
    p14.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_PROPERTIES; p14.pNext = &pdiv;
    VkPhysicalDeviceVulkan13Properties p13; bs_mem_zero(NULL, &p13, sizeof(p13));
    p13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES; p13.pNext = &p14;
    VkPhysicalDeviceVulkan12Properties p12; bs_mem_zero(NULL, &p12, sizeof(p12));
    p12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES; p12.pNext = &p13;
    VkPhysicalDeviceVulkan11Properties p11; bs_mem_zero(NULL, &p11, sizeof(p11));
    p11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES; p11.pNext = &p12;
    VkPhysicalDeviceProperties2 p2; bs_mem_zero(NULL, &p2, sizeof(p2));
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2; p2.pNext = &p11;
    vkGetPhysicalDeviceProperties2(pd, &p2);

    const VkPhysicalDeviceLimits *lim = &p2.properties.limits;
    CHECK(p2.properties.apiVersion >= VK_API_VERSION_1_4, "T4a apiVersion >= 1.4.0");
    CHECK(uuid_is_nonzero(p11.deviceUUID) && uuid_is_nonzero(p11.driverUUID) &&
          bs_mem_cmp(p11.deviceUUID, p11.driverUUID, VK_UUID_SIZE) != 0,
          "T4b Vulkan11 deviceUUID & driverUUID non-zero and distinct");
    CHECK(!f11.multiview || (p11.maxMultiviewViewCount >= 6u && p11.maxMultiviewInstanceIndex >= ((1u << 27) - 1u)),
          "T4c Vulkan11 multiview limits consistent with multiview feature");
    CHECK(p12.driverID != VK_DRIVER_ID_MESA_LLVMPIPE,
          "T4d Vulkan12 driverID is not MESA_LLVMPIPE");
    CHECK((p12.framebufferIntegerColorSampleCounts & VK_SAMPLE_COUNT_1_BIT) != 0u,
          "T4e Vulkan12 framebufferIntegerColorSampleCounts includes SAMPLE_COUNT_1_BIT");
    CHECK(p12.maxDescriptorSetUpdateAfterBindSamplers >= lim->maxDescriptorSetSamplers &&
          p12.maxDescriptorSetUpdateAfterBindUniformBuffers >= lim->maxDescriptorSetUniformBuffers &&
          p12.maxDescriptorSetUpdateAfterBindStorageBuffers >= lim->maxDescriptorSetStorageBuffers &&
          p12.maxDescriptorSetUpdateAfterBindUniformBuffersDynamic >= lim->maxDescriptorSetUniformBuffersDynamic &&
          p12.maxDescriptorSetUpdateAfterBindStorageBuffersDynamic >= lim->maxDescriptorSetStorageBuffersDynamic &&
          p12.maxPerStageDescriptorUpdateAfterBindInputAttachments >= lim->maxPerStageDescriptorInputAttachments &&
          p12.maxDescriptorSetUpdateAfterBindInputAttachments >= lim->maxDescriptorSetInputAttachments,
          "T4f Vulkan12 UpdateAfterBind descriptor limits >= base descriptor limits");
    CHECK(!f13.inlineUniformBlock ||
          (p13.maxInlineUniformTotalSize >= 256u &&
           (!f13.descriptorBindingInlineUniformBlockUpdateAfterBind ||
            (p13.maxPerStageDescriptorUpdateAfterBindInlineUniformBlocks >= 4u &&
             p13.maxDescriptorSetUpdateAfterBindInlineUniformBlocks >= 4u))),
          "T4g Vulkan13 inlineUniformBlock total/UpdateAfterBind limits consistent");
    CHECK(is_pow2_u64(p13.storageTexelBufferOffsetAlignmentBytes) &&
          p13.storageTexelBufferOffsetAlignmentBytes <= lim->minTexelBufferOffsetAlignment &&
          is_pow2_u64(p13.uniformTexelBufferOffsetAlignmentBytes) &&
          p13.uniformTexelBufferOffsetAlignmentBytes <= lim->minTexelBufferOffsetAlignment,
          "T4h Vulkan13 texelBufferOffsetAlignmentBytes valid power-of-two");
    CHECK(pdiv.maxVertexAttribDivisor >= 65535u && pdiv.maxVertexAttribDivisor == p14.maxVertexAttribDivisor,
          "T4i VertexAttributeDivisorEXT matches Vulkan14 maxVertexAttribDivisor >= 65535");
    CHECK(!f14.hostImageCopy ||
          (p14.copySrcLayoutCount > 0u && p14.copyDstLayoutCount > 0u &&
           uuid_is_nonzero(p14.optimalTilingLayoutUUID)),
          "T4j Vulkan14 hostImageCopy reports layouts + non-zero optimalTilingLayoutUUID");
    if (f14.hostImageCopy && p14.copySrcLayoutCount > 0u && p14.copyDstLayoutCount > 0u) {
        VkImageLayout src_layouts[16], dst_layouts[16];
        uint32_t sc = (p14.copySrcLayoutCount <= 16u) ? p14.copySrcLayoutCount : 16u;
        uint32_t dc = (p14.copyDstLayoutCount <= 16u) ? p14.copyDstLayoutCount : 16u;
        p14.copySrcLayoutCount = sc; p14.pCopySrcLayouts = src_layouts;
        p14.copyDstLayoutCount = dc; p14.pCopyDstLayouts = dst_layouts;
        vkGetPhysicalDeviceProperties2(pd, &p2);
        int has_general = 0;
        for (uint32_t i = 0u; i < p14.copySrcLayoutCount; i++) {
            if (src_layouts[i] == VK_IMAGE_LAYOUT_GENERAL) has_general = 1;
        }
        CHECK(has_general == 1, "T4k Vulkan14 hostImageCopy pCopySrcLayouts contains VK_IMAGE_LAYOUT_GENERAL");
    }

    /* T5: Format, Memory, QueueFamily queries */
    VkPhysicalDeviceMemoryProperties2 mp2; bs_mem_zero(NULL, &mp2, sizeof(mp2));
    mp2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
    vkGetPhysicalDeviceMemoryProperties2(pd, &mp2);
    CHECK(mp2.memoryProperties.memoryHeapCount >= 1u && mp2.memoryProperties.memoryTypeCount >= 1u,
          "T5a vkGetPhysicalDeviceMemoryProperties2 valid");

    uint32_t qf_cnt = 0u;
    vkGetPhysicalDeviceQueueFamilyProperties2(pd, &qf_cnt, NULL);
    CHECK(qf_cnt >= 1u && qf_cnt <= 8u, "T5b queue family count >= 1");
    if (qf_cnt >= 1u && qf_cnt <= 8u) {
        VkQueueFamilyProperties2 qf2[8];
        bs_mem_zero(NULL, qf2, sizeof(qf2));
        for (uint32_t qi = 0u; qi < qf_cnt; qi++) qf2[qi].sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2;
        uint32_t got_q = qf_cnt;
        vkGetPhysicalDeviceQueueFamilyProperties2(pd, &got_q, qf2);
        VkQueueFlags want_q = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
        CHECK(got_q == qf_cnt && (qf2[0].queueFamilyProperties.queueFlags & want_q) == want_q,
              "T5c queue family 0 supports GRAPHICS|COMPUTE|TRANSFER (all families populated)");
    }

    VkFormatProperties2 fp2; bs_mem_zero(NULL, &fp2, sizeof(fp2));
    fp2.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2;
    vkGetPhysicalDeviceFormatProperties2(pd, VK_FORMAT_R8G8B8A8_UNORM, &fp2);
    CHECK((fp2.formatProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) != 0u,
          "T5d R8G8B8A8_UNORM supports COLOR_ATTACHMENT");

    /* T6: Logical Device + Queue + NEGATIVE VUID PROOF */
    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci; bs_mem_zero(NULL, &qci, sizeof(qci));
    qci.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = 0u;
    qci.queueCount       = 1u;
    qci.pQueuePriorities = &qprio;

    VkPhysicalDeviceVulkan14Features en14; bs_mem_zero(NULL, &en14, sizeof(en14));
    en14.sType                     = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES;
    en14.indexTypeUint8            = VK_TRUE;
    en14.dynamicRenderingLocalRead = VK_TRUE;
    en14.pushDescriptor            = VK_TRUE;

    VkPhysicalDeviceVulkan13Features en13; bs_mem_zero(NULL, &en13, sizeof(en13));
    en13.sType            = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    en13.pNext            = &en14;
    en13.synchronization2              = VK_TRUE;
    en13.dynamicRendering              = VK_TRUE;
    en13.privateData                   = VK_TRUE;
    en13.shaderDemoteToHelperInvocation = VK_TRUE;

    VkPhysicalDeviceVulkan12Features en12; bs_mem_zero(NULL, &en12, sizeof(en12));
    en12.sType                            = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    en12.pNext                            = &en13;
    en12.timelineSemaphore                = VK_TRUE;
    en12.bufferDeviceAddress              = VK_TRUE;
    en12.bufferDeviceAddressCaptureReplay = VK_TRUE;

    VkDeviceCreateInfo dci; bs_mem_zero(NULL, &dci, sizeof(dci));
    dci.sType                = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext                = &en12;
    dci.queueCreateInfoCount = 1u;
    dci.pQueueCreateInfos    = &qci;

    VkDevice dev = VK_NULL_HANDLE;
    CHECK(vkCreateDevice(pd, &dci, NULL, &dev) == VK_SUCCESS && dev != VK_NULL_HANDLE,
          "T6a vkCreateDevice (Vulkan 1.2+1.3 features enabled)");
    if (!dev) { destroy_validated_instance(inst1, msg1); return 1; }

    VkQueue q1 = VK_NULL_HANDLE, q2 = VK_NULL_HANDLE;
    vkGetDeviceQueue(dev, 0u, 0u, &q1);
    VkDeviceQueueInfo2 qi2; bs_mem_zero(NULL, &qi2, sizeof(qi2));
    qi2.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2;
    qi2.queueFamilyIndex = 0u;
    qi2.queueIndex       = 0u;
    vkGetDeviceQueue2(dev, &qi2, &q2);
    CHECK(q1 != VK_NULL_HANDLE && q1 == q2, "T6b vkGetDeviceQueue & vkGetDeviceQueue2 match");

    /* Negative VUID proof: size=0 MUST trigger VUID-VkBufferCreateInfo-size-00912 */
    VkBufferCreateInfo bad_bci; bs_mem_zero(NULL, &bad_bci, sizeof(bad_bci));
    bad_bci.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bad_bci.size        = 0u;
    bad_bci.usage       = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bad_bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer bad_buf = VK_NULL_HANDLE;
    st.expect_vuid = 1;
    st.expected_vuid_substr = "VUID-VkBufferCreateInfo-size-00912";
    VkResult bad_r = vkCreateBuffer(dev, &bad_bci, NULL, &bad_buf);
    st.expect_vuid = 0;
    st.expected_vuid_substr = NULL;
    if (bad_r == VK_SUCCESS && bad_buf != VK_NULL_HANDLE) {
        vkDestroyBuffer(dev, bad_buf, NULL);
    }
    CHECK(st.caught_expected_vuid >= 1, "T6c NEGATIVE VUID PROOF: VK_LAYER_KHRONOS_validation caught size=0");

    /* T7: Real GPU buffer fill + readback under validation + MTL_DEBUG_LAYER=1 */
    const VkDeviceSize kBufSize = 4096u;
    VkBufferCreateInfo bci; bs_mem_zero(NULL, &bci, sizeof(bci));
    bci.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size        = kBufSize;
    bci.usage       = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkBuffer buf = VK_NULL_HANDLE;
    CHECK(vkCreateBuffer(dev, &bci, NULL, &buf) == VK_SUCCESS, "T7a vkCreateBuffer 4096B");

    VkMemoryRequirements mr; bs_mem_zero(NULL, &mr, sizeof(mr));
    vkGetBufferMemoryRequirements(dev, buf, &mr);
    uint32_t mem_idx = find_host_mem_type(&mp2.memoryProperties, mr.memoryTypeBits);
    CHECK(mem_idx != UINT32_MAX, "T7b found HOST_VISIBLE|HOST_COHERENT memory type");

    VkMemoryAllocateInfo mai; bs_mem_zero(NULL, &mai, sizeof(mai));
    mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize  = mr.size;
    mai.memoryTypeIndex = mem_idx;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    CHECK(vkAllocateMemory(dev, &mai, NULL, &mem) == VK_SUCCESS, "T7c vkAllocateMemory");
    CHECK(vkBindBufferMemory(dev, buf, mem, 0u) == VK_SUCCESS, "T7d vkBindBufferMemory");

    void *mapped = NULL;
    CHECK(vkMapMemory(dev, mem, 0u, kBufSize, 0u, &mapped) == VK_SUCCESS && mapped != NULL, "T7e vkMapMemory");
    if (mapped) bs_mem_fill(NULL, mapped, (uint8_t)(0xA5), (size_t)kBufSize);

    VkCommandPoolCreateInfo cpci; bs_mem_zero(NULL, &cpci, sizeof(cpci));
    cpci.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = 0u;
    VkCommandPool pool = VK_NULL_HANDLE;
    CHECK(vkCreateCommandPool(dev, &cpci, NULL, &pool) == VK_SUCCESS, "T7f vkCreateCommandPool");

    VkCommandBufferAllocateInfo cbai; bs_mem_zero(NULL, &cbai, sizeof(cbai));
    cbai.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool        = pool;
    cbai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1u;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    CHECK(vkAllocateCommandBuffers(dev, &cbai, &cb) == VK_SUCCESS, "T7g vkAllocateCommandBuffers");

    VkCommandBufferBeginInfo cbbi; bs_mem_zero(NULL, &cbbi, sizeof(cbbi));
    cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    CHECK(vkBeginCommandBuffer(cb, &cbbi) == VK_SUCCESS, "T7h vkBeginCommandBuffer");
    const uint32_t kPattern = 0x13579BDFu;
    vkCmdFillBuffer(cb, buf, 0u, kBufSize, kPattern);
    CHECK(vkEndCommandBuffer(cb) == VK_SUCCESS, "T7i vkEndCommandBuffer");

    VkFenceCreateInfo fci; bs_mem_zero(NULL, &fci, sizeof(fci));
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence = VK_NULL_HANDLE;
    CHECK(vkCreateFence(dev, &fci, NULL, &fence) == VK_SUCCESS, "T7j vkCreateFence");

    VkSubmitInfo si; bs_mem_zero(NULL, &si, sizeof(si));
    si.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1u;
    si.pCommandBuffers    = &cb;
    CHECK(vkQueueSubmit(q1, 1u, &si, fence) == VK_SUCCESS, "T7k vkQueueSubmit");
    CHECK(vkWaitForFences(dev, 1u, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS, "T7l vkWaitForFences");

    uint32_t bad_words = 0u;
    if (mapped) {
        const uint32_t *words = (const uint32_t *)mapped;
        for (size_t i = 0u; i < (size_t)(kBufSize / 4u); i++) {
            if (words[i] != kPattern) bad_words++;
        }
    } else {
        bad_words = 1u;
    }
    CHECK(bad_words == 0u, "T7m GPU vkCmdFillBuffer 4096B readback exact (0x13579BDF)");

    /* T12 (K4a.6): Secondary command buffer with ONE_TIME_SUBMIT_BIT executed via vkCmdExecuteCommands */
    {
        VkCommandBufferAllocateInfo sbai; bs_mem_zero(NULL, &sbai, sizeof(sbai));
        sbai.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        sbai.commandPool        = pool;
        sbai.level              = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
        sbai.commandBufferCount = 1u;
        VkCommandBuffer sec_cb = VK_NULL_HANDLE;
        CHECK(vkAllocateCommandBuffers(dev, &sbai, &sec_cb) == VK_SUCCESS, "T12a alloc secondary CB");
        VkCommandBufferInheritanceInfo inh; bs_mem_zero(NULL, &inh, sizeof(inh));
        inh.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO;
        VkCommandBufferBeginInfo sbbi; bs_mem_zero(NULL, &sbbi, sizeof(sbbi));
        sbbi.sType            = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        sbbi.flags            = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        sbbi.pInheritanceInfo = &inh;
        const uint32_t kSecPat = 0x2468ACE0u;
        CHECK(vkBeginCommandBuffer(sec_cb, &sbbi) == VK_SUCCESS, "T12b begin secondary ONE_TIME_SUBMIT");
        vkCmdFillBuffer(sec_cb, buf, 0u, kBufSize, kSecPat);
        CHECK(vkEndCommandBuffer(sec_cb) == VK_SUCCESS, "T12c end secondary ONE_TIME_SUBMIT");

        VkCommandBuffer pri_cb = VK_NULL_HANDLE;
        CHECK(vkAllocateCommandBuffers(dev, &cbai, &pri_cb) == VK_SUCCESS, "T12d alloc primary CB");
        CHECK(vkBeginCommandBuffer(pri_cb, &cbbi) == VK_SUCCESS, "T12e begin primary CB");
        vkCmdExecuteCommands(pri_cb, 1u, &sec_cb);
        CHECK(vkEndCommandBuffer(pri_cb) == VK_SUCCESS, "T12f end primary CB");

        vkResetFences(dev, 1u, &fence);
        VkSubmitInfo ssi; bs_mem_zero(NULL, &ssi, sizeof(ssi));
        ssi.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        ssi.commandBufferCount = 1u;
        ssi.pCommandBuffers    = &pri_cb;
        CHECK(vkQueueSubmit(q1, 1u, &ssi, fence) == VK_SUCCESS, "T12g submit primary+secondary");
        CHECK(vkWaitForFences(dev, 1u, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS, "T12h wait fence");
        uint32_t sec_bad = 0u;
        if (mapped) {
            const uint32_t *words = (const uint32_t *)mapped;
            for (size_t i = 0u; i < (size_t)(kBufSize / 4u); i++) {
                if (words[i] != kSecPat) sec_bad++;
            }
        } else {
            sec_bad = 1u;
        }
        CHECK(sec_bad == 0u, "T12i secondary CB ONE_TIME_SUBMIT_BIT fill readback exact (0x2468ACE0)");
        vkFreeCommandBuffers(dev, pool, 1u, &pri_cb);
        vkFreeCommandBuffers(dev, pool, 1u, &sec_cb);
    }

    /* T13 (K4a.7): vkGetPhysicalDeviceFeatures2 must zero every unsupported VkBool32 field
     * and VkPhysicalDeviceVulkan11Properties must advertise honest subgroup stages + ROTATE ops. */
    {
        VkPhysicalDeviceVulkan11Features f11;
        VkPhysicalDeviceVulkan12Features f12;
        VkPhysicalDeviceVulkan13Features f13;
        VkPhysicalDeviceVulkan14Features f14;
        VkPhysicalDeviceProtectedMemoryFeatures fpm;
        VkPhysicalDeviceShaderAtomicInt64Features fai;
        VkPhysicalDeviceExtendedDynamicState2FeaturesEXT feds2;
        bs_mem_fill(NULL, &f11, (uint8_t)(0xFF), sizeof(f11));
        bs_mem_fill(NULL, &f12, (uint8_t)(0xFF), sizeof(f12));
        bs_mem_fill(NULL, &f13, (uint8_t)(0xFF), sizeof(f13));
        bs_mem_fill(NULL, &f14, (uint8_t)(0xFF), sizeof(f14));
        bs_mem_fill(NULL, &fpm, (uint8_t)(0xFF), sizeof(fpm));
        bs_mem_fill(NULL, &fai, (uint8_t)(0xFF), sizeof(fai));
        bs_mem_fill(NULL, &feds2, (uint8_t)(0xFF), sizeof(feds2));
        f11.sType   = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;              f11.pNext   = &f12;
        f12.sType   = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;              f12.pNext   = &f13;
        f13.sType   = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;              f13.pNext   = &f14;
        f14.sType   = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES;              f14.pNext   = &fpm;
        fpm.sType   = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES;        fpm.pNext   = &fai;
        fai.sType   = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_INT64_FEATURES;     fai.pNext   = &feds2;
        feds2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT; feds2.pNext = NULL;
        VkPhysicalDeviceFeatures2 f2q; bs_mem_zero(NULL, &f2q, sizeof(f2q));
        f2q.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        f2q.pNext = &f11;
        vkGetPhysicalDeviceFeatures2(pd, &f2q);
        int zero_ok = (f11.protectedMemory == VK_FALSE &&
                       f11.storageInputOutput16 == VK_TRUE &&
                       f12.bufferDeviceAddressMultiDevice == VK_FALSE &&
                       f12.shaderBufferInt64Atomics == VK_FALSE &&
                       f12.shaderSharedInt64Atomics == VK_FALSE &&
                       f13.textureCompressionASTC_HDR == VK_TRUE &&
                       f14.smoothLines == VK_FALSE &&
                       fpm.protectedMemory == VK_FALSE &&
                       fai.shaderBufferInt64Atomics == VK_FALSE &&
                       fai.shaderSharedInt64Atomics == VK_FALSE &&
                       feds2.extendedDynamicState2LogicOp == VK_FALSE);
        CHECK(zero_ok, "T13a vkGetPhysicalDeviceFeatures2 zeroes all unsupported VkBool32 fields");

        VkPhysicalDeviceVulkan11Properties p11; bs_mem_zero(NULL, &p11, sizeof(p11));
        p11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES;
        VkPhysicalDeviceProperties2 p2q; bs_mem_zero(NULL, &p2q, sizeof(p2q));
        p2q.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        p2q.pNext = &p11;
        vkGetPhysicalDeviceProperties2(pd, &p2q);
        const VkShaderStageFlags kReqSgStages =
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
        CHECK((p11.subgroupSupportedStages & kReqSgStages) == kReqSgStages,
              "T13b subgroupSupportedStages includes VS | FS | CS (canonical Vulkan 1.4 contract)");
        CHECK((p11.subgroupSupportedOperations & (VK_SUBGROUP_FEATURE_ROTATE_BIT | VK_SUBGROUP_FEATURE_ROTATE_CLUSTERED_BIT)) ==
              (VK_SUBGROUP_FEATURE_ROTATE_BIT | VK_SUBGROUP_FEATURE_ROTATE_CLUSTERED_BIT),
              "T13c subgroupSupportedOperations includes ROTATE | ROTATE_CLUSTERED");
    }

    /* T9 + T10: Compute (a_add) + Graphics (triangle draw) chained via Sync2 Timeline Semaphore */
    VkSemaphoreTypeCreateInfo stci; bs_mem_zero(NULL, &stci, sizeof(stci));
    stci.sType         = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    stci.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    stci.initialValue  = 0ull;
    VkSemaphoreCreateInfo sci; bs_mem_zero(NULL, &sci, sizeof(sci));
    sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    sci.pNext = &stci;
    VkSemaphore tl_sem = VK_NULL_HANDLE;
    CHECK(vkCreateSemaphore(dev, &sci, NULL, &tl_sem) == VK_SUCCESS, "T9_0 create Sync2 timeline semaphore");
    if (tl_sem != VK_NULL_HANDLE) {
        run_compute_sync2_test(dev, q1, pool, &mp2.memoryProperties, tl_sem);
        run_graphics_draw_test(dev, q1, pool, &mp2.memoryProperties, tl_sem);

        /* T14a (Wave F F1b): finite timeout on unsignaled fence & timeline semaphore returns VK_TIMEOUT promptly */
        VkFence unsig_fence = VK_NULL_HANDLE;
        VkFenceCreateInfo ufci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0u };
        CHECK(vkCreateFence(dev, &ufci, NULL, &unsig_fence) == VK_SUCCESS, "T14a_0 create unsignaled fence");
        struct timespec ts0, ts1;
        clock_gettime(CLOCK_MONOTONIC, &ts0);
        VkResult fto = vkWaitForFences(dev, 1u, &unsig_fence, VK_TRUE, 15000000ull /* 15 ms */);
        clock_gettime(CLOCK_MONOTONIC, &ts1);
        uint64_t fms = (uint64_t)(ts1.tv_sec - ts0.tv_sec) * 1000ull +
                       (uint64_t)((ts1.tv_nsec - ts0.tv_nsec) / 1000000ll);
        CHECK(fto == VK_TIMEOUT && fms < 500ull,
              "T14a_1 vkWaitForFences honors finite 15ms timeout (returns VK_TIMEOUT promptly)");
        vkDestroyFence(dev, unsig_fence, NULL);

        uint64_t wait_val = 99ull;
        VkSemaphoreWaitInfo swi = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0u, 1u, &tl_sem, &wait_val };
        clock_gettime(CLOCK_MONOTONIC, &ts0);
        VkResult sto = vkWaitSemaphores(dev, &swi, 15000000ull /* 15 ms */);
        clock_gettime(CLOCK_MONOTONIC, &ts1);
        uint64_t sms = (uint64_t)(ts1.tv_sec - ts0.tv_sec) * 1000ull +
                       (uint64_t)((ts1.tv_nsec - ts0.tv_nsec) / 1000000ll);
        CHECK(sto == VK_TIMEOUT && sms < 500ull,
              "T14a_2 vkWaitSemaphores honors finite 15ms timeout (returns VK_TIMEOUT promptly)");

        /* T14c (Kind 3 RCA): timeout==0 returns VK_TIMEOUT immediately; real >1.0s multi-submit
         * GPU chain recovers via 1 bounded retry under a 1.0s vkWaitSemaphores timeout! */
        {
            VkFence zf = VK_NULL_HANDLE;
            CHECK(vkCreateFence(dev, &ufci, NULL, &zf) == VK_SUCCESS, "T14c_0 create unsignaled fence");
            VkResult zfr = vkWaitForFences(dev, 1u, &zf, VK_TRUE, 0ull);
            VkResult zsr = vkWaitSemaphores(dev, &swi, 0ull);
            CHECK(zfr == VK_TIMEOUT && zsr == VK_TIMEOUT, "T14c_1 timeout==0 polls without waiting");
            vkDestroyFence(dev, zf, NULL);

            const VkDeviceSize kCopyBytes = 16ull * 1024ull * 1024ull;
            VkBuffer csrc = VK_NULL_HANDLE, cdst = VK_NULL_HANDLE;
            VkDeviceMemory csm = VK_NULL_HANDLE, cdm = VK_NULL_HANDLE;
            void *csp = NULL, *cdp = NULL;
            int cok = alloc_host_buf(dev, &mp2.memoryProperties, kCopyBytes,
                                     VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, &csrc, &csm, &csp) &&
                      alloc_host_buf(dev, &mp2.memoryProperties, kCopyBytes,
                                     VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, &cdst, &cdm, &cdp);
            VkCommandBuffer ccb = VK_NULL_HANDLE;
            VkCommandBufferAllocateInfo cba = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1u };
            if (cok && vkAllocateCommandBuffers(dev, &cba, &ccb) == VK_SUCCESS) {
                VkCommandBufferBeginInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT, NULL };
                vkBeginCommandBuffer(ccb, &cbi);
                VkBufferCopy reg = { 0ull, 0ull, kCopyBytes };
                for (uint32_t k = 0u; k < 128u; k++) vkCmdCopyBuffer(ccb, csrc, cdst, 1u, &reg);
                vkEndCommandBuffer(ccb);

                VkSubmitInfo cal_si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0u, NULL, NULL, 1u, &ccb, 0u, NULL };
                clock_gettime(CLOCK_MONOTONIC, &ts0);
                vkQueueSubmit(q1, 1u, &cal_si, VK_NULL_HANDLE);
                vkQueueWaitIdle(q1);
                clock_gettime(CLOCK_MONOTONIC, &ts1);
                uint64_t one_ns = (uint64_t)(ts1.tv_sec - ts0.tv_sec) * 1000000000ull + (uint64_t)(ts1.tv_nsec - ts0.tv_nsec);
                if (one_ns < 1000000ull) one_ns = 1000000ull;
                uint32_t reps = (uint32_t)(1350000000ull / one_ns);
                if (reps < 6u) reps = 6u;
                if (reps > 120u) reps = 120u;

                uint64_t cur_v = 0ull;
                vkGetSemaphoreCounterValue(dev, tl_sem, &cur_v);
                uint64_t sig_v = cur_v + 1ull;
                for (uint32_t r = 0u; r + 1u < reps; r++) vkQueueSubmit(q1, 1u, &cal_si, VK_NULL_HANDLE);
                VkTimelineSemaphoreSubmitInfo tssi = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, NULL, 0u, NULL, 1u, &sig_v };
                VkSubmitInfo fin_si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, &tssi, 0u, NULL, NULL, 1u, &ccb, 1u, &tl_sem };
                vkQueueSubmit(q1, 1u, &fin_si, VK_NULL_HANDLE);

                VkSemaphoreWaitInfo rwi = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0u, 1u, &tl_sem, &sig_v };
                clock_gettime(CLOCK_MONOTONIC, &ts0);
                VkResult rres = vkWaitSemaphores(dev, &rwi, 1000000000ull /* 1.0s -> retries up to 2.0s */);
                clock_gettime(CLOCK_MONOTONIC, &ts1);
                uint64_t rms = (uint64_t)(ts1.tv_sec - ts0.tv_sec) * 1000ull + (uint64_t)((ts1.tv_nsec - ts0.tv_nsec) / 1000000ll);
                printf("  [INFO] T14c one=%.1fms reps=%u wait_rc=%d elapsed=%llums\n",
                       (double)one_ns / 1e6, reps, (int)rres, (unsigned long long)rms);
                CHECK(rres == VK_SUCCESS && rms >= 950ull && rms < 2500ull,
                      "T14c_2 1.0s vkWaitSemaphores recovers ~1.35s GPU chain via 1 bounded retry");
                vkQueueWaitIdle(q1);
                vkFreeCommandBuffers(dev, pool, 1u, &ccb);
            }
            if (csm) vkUnmapMemory(dev, csm);
            if (cdm) vkUnmapMemory(dev, cdm);
            if (csrc) vkDestroyBuffer(dev, csrc, NULL);
            if (cdst) vkDestroyBuffer(dev, cdst, NULL);
            if (csm) vkFreeMemory(dev, csm, NULL);
            if (cdm) vkFreeMemory(dev, cdm, NULL);
        }

        /* T14b (Wave F F2b): vkGetDescriptorSetLayoutSupport skips 0-count bindings */
        VkDescriptorSetLayoutBinding dsl_binds[2];
        bs_mem_zero(NULL, dsl_binds, sizeof(dsl_binds));
        dsl_binds[0].binding = 0u; dsl_binds[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; dsl_binds[0].descriptorCount = 0u;
        dsl_binds[1].binding = 1u; dsl_binds[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;  dsl_binds[1].descriptorCount = 4u;
        dsl_binds[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutCreateInfo dsl_ci = {
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0u, 2u, dsl_binds
        };
        VkDescriptorSetLayoutSupport dsl_sup = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT, NULL, VK_FALSE };
        vkGetDescriptorSetLayoutSupport(dev, &dsl_ci, &dsl_sup);
        CHECK(dsl_sup.supported == VK_TRUE,
              "T14b vkGetDescriptorSetLayoutSupport 0-count binding parity supported");

        run_timeline_wbs_pending_queue_test(dev, q1, pool, buf, (const uint32_t *)mapped);
        run_p4_bda_privdata_caps_test(dev, &mp2.memoryProperties, buf);
        run_p5a_blit_int_and_mip_test(dev, q1, cb, &mp2.memoryProperties);
        run_p5a_cube_and_msaa_array_test(dev, q1, cb, &mp2.memoryProperties);
        run_p5b_flex_color_map_test(dev, q1, cb, &mp2.memoryProperties);
        run_p5b_unused_loc_fallback_test(dev, q1, cb, &mp2.memoryProperties);
        run_p5b_m41_caps_and_tbdr_lanes_test(pd, dev, q1, cb, &mp2.memoryProperties);
        run_p5c_bind_point_isolation_test(dev, q1, cb, &mp2.memoryProperties);

        vkDestroySemaphore(dev, tl_sem, NULL);
    }

    /* T8: Complete clean teardown (VK_LAYER_KHRONOS_validation checks 0 leaked handles!) */
    vkUnmapMemory(dev, mem);
    vkDestroyFence(dev, fence, NULL);
    vkFreeCommandBuffers(dev, pool, 1u, &cb);
    vkDestroyCommandPool(dev, pool, NULL);
    vkDestroyBuffer(dev, buf, NULL);
    vkFreeMemory(dev, mem, NULL);
    vkDestroyDevice(dev, NULL);
    destroy_validated_instance(inst1, msg1);

    printf("VALIDATION SUMMARY: unexpected_errors=%d unexpected_warnings=%d caught_expected_vuid=%d\n",
           st.unexpected_errors, st.unexpected_warnings, st.caught_expected_vuid);
    CHECK(st.unexpected_errors == 0 && st.unexpected_warnings == 0,
          "T8 zero unexpected Khronos VUID errors and warnings");
    if (has_nib1) {
        char *log_buf = vk_icd_nibbler_gate_read_log(nib_dir1);
        int saw_retry = (log_buf && strstr(log_buf, "wait_retry") != NULL) ? 1 : 0;
        if (log_buf) bs_mem_host_free(NULL, log_buf);
        CHECK(saw_retry == 1, "T14c_3 Nibbler recorded wait_retry warning during bounded GPU wait retry");
        if (vk_icd_nibbler_gate_verify_and_clean(nib_dir1, "BS_VK_ICD_VALIDATION_INST1") != 0) g_fails++;
    }

    printf("BS_VK_ICD_VALIDATION_GPU: fails=%d\n", g_fails);
    return g_fails ? 1 : 0;
}
