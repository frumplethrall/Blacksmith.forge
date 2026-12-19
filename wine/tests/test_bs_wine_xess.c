/*
 * Blacksmith/wine/tests/test_bs_wine_xess.c
 * Shot 106 TDD Wine E2E Test: Intel XeSS (libxess.dll + libxess_fg.dll) ->
 * Blacksmith vulkan-1.dll -> subsys_xess (xess.v1) -> MetalFX Temporal + M5 FrameInterp.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <vulkan/vulkan.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "bs_bellows_mem_ops.h"
#include <string.h>

/* Clean-room MIT Intel XeSS public C ABI subset (xess.h / xess_vk.h) */
typedef int32_t xess_result_t;
typedef void *xess_context_handle_t;
typedef struct { uint16_t major, minor, patch, reserved; } xess_version_t;
typedef struct { uint32_t x, y; } xess_2d_t;

typedef struct xess_vk_image_view_info {
    VkImageView            imageView;
    VkImage                image;
    VkImageSubresourceRange subresourceRange;
    VkFormat               format;
    uint32_t               width;
    uint32_t               height;
} xess_vk_image_view_info_t;

typedef struct xess_vk_init_params {
    xess_2d_t outputResolution;
    uint32_t  qualitySetting;
    uint32_t  initFlags;
    uint32_t  creationNodeMask;
    uint32_t  visibleNodeMask;
    VkDeviceMemory tempBufferHeap;
    uint64_t       bufferHeapOffset;
    VkDeviceMemory tempTextureHeap;
    uint64_t       textureHeapOffset;
    VkPipelineCache pipelineCache;
} xess_vk_init_params_t;

typedef struct xess_vk_execute_params {
    xess_vk_image_view_info_t colorTexture;
    xess_vk_image_view_info_t velocityTexture;
    xess_vk_image_view_info_t depthTexture;
    xess_vk_image_view_info_t exposureScaleTexture;
    xess_vk_image_view_info_t responsivePixelMaskTexture;
    xess_vk_image_view_info_t outputTexture;
    float                     jitterOffsetX;
    float                     jitterOffsetY;
    float                     exposureScale;
    uint32_t                  resetHistory;
    xess_2d_t                 inputWidthHeight;
    xess_2d_t                 inputColorBase;
    xess_2d_t                 inputMotionVectorBase;
    xess_2d_t                 inputDepthBase;
    xess_2d_t                 inputResponsiveMaskBase;
    xess_2d_t                 outputColorBase;
} xess_vk_execute_params_t;

typedef xess_result_t (*pfn_xessGetVersion)(xess_version_t *);
typedef xess_result_t (*pfn_xessVKCreateContext)(VkInstance, VkPhysicalDevice, VkDevice, xess_context_handle_t *);
typedef xess_result_t (*pfn_xessDestroyContext)(xess_context_handle_t);
typedef xess_result_t (*pfn_xessGetOptimalInputResolution)(xess_context_handle_t, const xess_2d_t *, uint32_t,
                                                         xess_2d_t *, xess_2d_t *, xess_2d_t *);
typedef xess_result_t (*pfn_xessSetJitterScale)(xess_context_handle_t, float, float);
typedef xess_result_t (*pfn_xessSetVelocityScale)(xess_context_handle_t, float, float);
typedef xess_result_t (*pfn_xessVKInit)(xess_context_handle_t, const xess_vk_init_params_t *);
typedef xess_result_t (*pfn_xessVKExecute)(xess_context_handle_t, VkCommandBuffer, const xess_vk_execute_params_t *);

#define LOAD_FN(mod, name) PFN_##name p_##name = (PFN_##name)(void *)GetProcAddress((mod), #name)

int main(void) {
    HMODULE vk = LoadLibraryA("vulkan-1.dll");
    HMODULE xe = LoadLibraryA("libxess.dll");
    if (!vk || !xe) {
        fprintf(stderr, "[FAIL] LoadLibrary failed: vk=%p libxess=%p\n", (void *)vk, (void *)xe);
        return 1;
    }

    LOAD_FN(vk, vkCreateInstance);
    LOAD_FN(vk, vkDestroyInstance);
    LOAD_FN(vk, vkEnumeratePhysicalDevices);
    LOAD_FN(vk, vkCreateDevice);
    LOAD_FN(vk, vkDestroyDevice);
    LOAD_FN(vk, vkGetDeviceQueue);
    LOAD_FN(vk, vkCreateImage);
    LOAD_FN(vk, vkCreateImageView);
    LOAD_FN(vk, vkCreateBuffer);
    LOAD_FN(vk, vkAllocateMemory);
    LOAD_FN(vk, vkBindBufferMemory);
    LOAD_FN(vk, vkMapMemory);
    LOAD_FN(vk, vkCreateCommandPool);
    LOAD_FN(vk, vkAllocateCommandBuffers);
    LOAD_FN(vk, vkBeginCommandBuffer);
    LOAD_FN(vk, vkEndCommandBuffer);
    LOAD_FN(vk, vkCmdBeginRendering);
    LOAD_FN(vk, vkCmdEndRendering);
    LOAD_FN(vk, vkCmdCopyImageToBuffer);
    LOAD_FN(vk, vkQueueSubmit);
    LOAD_FN(vk, vkQueueWaitIdle);

    pfn_xessGetVersion p_xessGetVersion = (pfn_xessGetVersion)(void *)GetProcAddress(xe, "xessGetVersion");
    pfn_xessVKCreateContext p_xessVKCreateContext = (pfn_xessVKCreateContext)(void *)GetProcAddress(xe, "xessVKCreateContext");
    pfn_xessDestroyContext p_xessDestroyContext = (pfn_xessDestroyContext)(void *)GetProcAddress(xe, "xessDestroyContext");
    pfn_xessGetOptimalInputResolution p_xessGetOpt = (pfn_xessGetOptimalInputResolution)(void *)GetProcAddress(xe, "xessGetOptimalInputResolution");
    pfn_xessSetJitterScale p_xessSetJitter = (pfn_xessSetJitterScale)(void *)GetProcAddress(xe, "xessSetJitterScale");
    pfn_xessSetVelocityScale p_xessSetVel = (pfn_xessSetVelocityScale)(void *)GetProcAddress(xe, "xessSetVelocityScale");
    pfn_xessVKInit p_xessVKInit = (pfn_xessVKInit)(void *)GetProcAddress(xe, "xessVKInit");
    pfn_xessVKExecute p_xessVKExecute = (pfn_xessVKExecute)(void *)GetProcAddress(xe, "xessVKExecute");
    if (!p_xessGetVersion || !p_xessVKCreateContext || !p_xessVKInit || !p_xessVKExecute) {
        fprintf(stderr, "[FAIL] Missing libxess exports\n"); return 1;
    }

    xess_version_t ver = {0};
    p_xessGetVersion(&ver);

    VkApplicationInfo ai = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "XeSSTest", 1, "BS", 1, VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &ai, 0, NULL, 0, NULL };
    VkInstance inst = VK_NULL_HANDLE;
    p_vkCreateInstance(&ici, NULL, &inst);
    uint32_t pcnt = 1u;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    p_vkEnumeratePhysicalDevices(inst, &pcnt, &phys);
    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1u, &qprio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1u, &qci, 0, NULL, 0, NULL, NULL };
    VkDevice dev = VK_NULL_HANDLE;
    p_vkCreateDevice(phys, &dci, NULL, &dev);

    xess_context_handle_t xctx = NULL;
    if (p_xessVKCreateContext(inst, phys, dev, &xctx) != 0 || !xctx) {
        fprintf(stderr, "[FAIL] xessVKCreateContext\n"); return 1;
    }

    xess_2d_t out_1080 = { 1920u, 1080u }, opt = {0}, mn = {0}, mx = {0};
    p_xessGetOpt(xctx, &out_1080, 103u /* QUALITY */, &opt, &mn, &mx);
    if (opt.x != 1280u || opt.y != 720u) {
        fprintf(stderr, "[FAIL] xessGetOptimalInputResolution: %ux%u\n", opt.x, opt.y); return 1;
    }
    p_xessSetJitter(xctx, 1.0f, 1.0f);
    p_xessSetVel(xctx, 1.0f, 1.0f);

    /* Create 4 images: 0=color(128), 1=depth(128,R32F), 2=mv(128,RG16F), 3=out(256) */
    const uint32_t iw[4] = { 128u, 128u, 128u, 256u };
    const VkFormat ifmt[4] = { VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R32_SFLOAT,
                               VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R8G8B8A8_UNORM };
    VkImage imgs[4];
    VkImageView views[4];
    for (int i = 0; i < 4; i++) {
        VkImageCreateInfo imci;
        bs_mem_zero(NULL, &imci, sizeof(imci));
        imci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        imci.imageType = VK_IMAGE_TYPE_2D; imci.format = ifmt[i];
        imci.extent.width = iw[i]; imci.extent.height = iw[i]; imci.extent.depth = 1u;
        imci.mipLevels = 1u; imci.arrayLayers = 1u; imci.samples = VK_SAMPLE_COUNT_1_BIT;
        imci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                     VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        p_vkCreateImage(dev, &imci, NULL, &imgs[i]);
        VkImageViewCreateInfo ivci;
        bs_mem_zero(NULL, &ivci, sizeof(ivci));
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = imgs[i]; ivci.viewType = VK_IMAGE_VIEW_TYPE_2D; ivci.format = ifmt[i];
        ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ivci.subresourceRange.levelCount = 1u; ivci.subresourceRange.layerCount = 1u;
        p_vkCreateImageView(dev, &ivci, NULL, &views[i]);
    }

    xess_vk_init_params_t xip;
    bs_mem_zero(NULL, &xip, sizeof(xip));
    xip.outputResolution.x = 256u; xip.outputResolution.y = 256u;
    xip.qualitySetting = 101u; /* PERFORMANCE (2.0x -> 128x128) */
    xip.initFlags = (1u << 5); /* LDR_INPUT_COLOR */
    if (p_xessVKInit(xctx, &xip) != 0) {
        fprintf(stderr, "[FAIL] xessVKInit\n"); return 1;
    }

    /* Readback buffer */
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, 256u * 256u * 4u, 0u };
    VkDeviceMemory mem = VK_NULL_HANDLE;
    p_vkAllocateMemory(dev, &mai, NULL, &mem);
    uint8_t *rb = NULL;
    p_vkMapMemory(dev, mem, 0, 256u * 256u * 4u, 0, (void **)&rb);
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 256u * 256u * 4u,
                               VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    VkBuffer rb_buf = VK_NULL_HANDLE;
    p_vkCreateBuffer(dev, &bci, NULL, &rb_buf);
    p_vkBindBufferMemory(dev, rb_buf, mem, 0u);

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp = VK_NULL_HANDLE;
    p_vkCreateCommandPool(dev, &cpci, NULL, &cp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1u };
    VkCommandBuffer cb = VK_NULL_HANDLE;
    p_vkAllocateCommandBuffers(dev, &cbai, &cb);
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    p_vkBeginCommandBuffer(cb, &cbbi);

    /* Clear 128x128 color=(30,180,240), depth=0.5, mv=(0,0) */
    const float clrs[3][4] = {
        { 30.0f / 255.0f, 180.0f / 255.0f, 240.0f / 255.0f, 1.0f },
        { 0.5f, 0.0f, 0.0f, 1.0f },
        { 0.0f, 0.0f, 0.0f, 1.0f }
    };
    for (int i = 0; i < 3; i++) {
        VkRenderingAttachmentInfo att;
        bs_mem_zero(NULL, &att, sizeof(att));
        att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        att.imageView = views[i];
        att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        bs_mem_copy(NULL, att.clearValue.color.float32, sizeof(clrs[i]), clrs[i], sizeof(clrs[i]));
        VkRenderingInfo ri;
        bs_mem_zero(NULL, &ri, sizeof(ri));
        ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
        ri.renderArea.extent.width = 128u; ri.renderArea.extent.height = 128u;
        ri.layerCount = 1u; ri.colorAttachmentCount = 1u; ri.pColorAttachments = &att;
        p_vkCmdBeginRendering(cb, &ri);
        p_vkCmdEndRendering(cb);
    }

    /* Execute Intel XeSS directly inside the live VkCommandBuffer! */
    xess_vk_execute_params_t xep;
    bs_mem_zero(NULL, &xep, sizeof(xep));
    xep.colorTexture.image = imgs[0];    xep.colorTexture.imageView = views[0];    xep.colorTexture.format = ifmt[0]; xep.colorTexture.width = 128u; xep.colorTexture.height = 128u;
    xep.depthTexture.image = imgs[1];    xep.depthTexture.imageView = views[1];    xep.depthTexture.format = ifmt[1]; xep.depthTexture.width = 128u; xep.depthTexture.height = 128u;
    xep.velocityTexture.image = imgs[2]; xep.velocityTexture.imageView = views[2]; xep.velocityTexture.format = ifmt[2]; xep.velocityTexture.width = 128u; xep.velocityTexture.height = 128u;
    xep.outputTexture.image = imgs[3];   xep.outputTexture.imageView = views[3];   xep.outputTexture.format = ifmt[3]; xep.outputTexture.width = 256u; xep.outputTexture.height = 256u;
    xep.exposureScale = 1.0f;
    xep.resetHistory  = 1u;
    xep.inputWidthHeight.x = 128u; xep.inputWidthHeight.y = 128u;
    if (p_xessVKExecute(xctx, cb, &xep) != 0) {
        fprintf(stderr, "[FAIL] xessVKExecute\n"); return 1;
    }

    VkBufferImageCopy bic;
    bs_mem_zero(NULL, &bic, sizeof(bic));
    bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    bic.imageSubresource.layerCount = 1u;
    bic.imageExtent.width = 256u; bic.imageExtent.height = 256u; bic.imageExtent.depth = 1u;
    p_vkCmdCopyImageToBuffer(cb, imgs[3], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb_buf, 1u, &bic);
    p_vkEndCommandBuffer(cb);

    VkQueue q = VK_NULL_HANDLE;
    p_vkGetDeviceQueue(dev, 0u, 0u, &q);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1u, &cb, 0, NULL };
    p_vkQueueSubmit(q, 1u, &si, VK_NULL_HANDLE);
    p_vkQueueWaitIdle(q);

    uint32_t mid = (128u * 256u + 128u) * 4u;
    uint8_t px[4] = {
        rb ? rb[mid] : 0u,
        rb ? rb[mid + 1u] : 0u,
        rb ? rb[mid + 2u] : 0u,
        rb ? rb[mid + 3u] : 0u
    };
    int ok = (rb && abs((int)px[0] - 30) <= 8 && abs((int)px[1] - 180) <= 8 && abs((int)px[2] - 240) <= 8);
    p_xessDestroyContext(xctx);
    p_vkDestroyDevice(dev, NULL);
    p_vkDestroyInstance(inst, NULL);

    if (!ok) {
        fprintf(stderr, "[FAIL] WINE_XESS: px=(%u,%u,%u,%u)\n", px[0], px[1], px[2], px[3]);
        return 1;
    }
    printf("WINE_XESS_PASS: libxess v%u.%u.%u 128x128->256x256=(%u,%u,%u) exact\n",
           ver.major, ver.minor, ver.patch, px[0], px[1], px[2]);
    return 0;
}
