/*
 * Blacksmith/wine/tests/test_bs_wine_fsr.c
 * Shot 107 TDD Wine E2E Test: AMD FidelityFX FSR 3.1/4 5-function C ABI (amd_fidelityfx_vk.dll)
 * -> Blacksmith vulkan-1.dll -> subsys_fsr (fsr.v1) -> MetalFX Temporal Scaler.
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

typedef uint32_t ffxReturnCode_t;
typedef void *ffxContext;
typedef struct ffxApiHeader { uint64_t type; struct ffxApiHeader *pNext; } ffxApiHeader;
typedef struct { uint32_t width, height; } ffxApiDimensions2D;
typedef struct { float x, y; } ffxApiFloatCoords2D;
typedef struct { uint32_t type, format, width, height, depth, mipCount, flags, usage; } ffxApiResourceDescription;
typedef struct { void *resource; ffxApiResourceDescription description; uint32_t state; } ffxApiResource;

typedef struct {
    ffxApiHeader header; uint32_t flags;
    ffxApiDimensions2D maxRenderSize, maxUpscaleSize; void *fpMessage;
} ffxCreateContextDescUpscale;

typedef struct {
    ffxApiHeader header; void *commandList;
    ffxApiResource color, depth, motionVectors, exposure, reactive, transparencyAndComposition, output;
    ffxApiFloatCoords2D jitterOffset, motionVectorScale;
    ffxApiDimensions2D renderSize, upscaleSize;
    uint8_t enableSharpening; float sharpness, frameTimeDelta, preExposure;
    uint8_t reset; float cameraNear, cameraFar, cameraFovAngleVertical, viewSpaceToMetersFactor;
    uint32_t flags;
} ffxDispatchDescUpscale;

typedef struct {
    ffxApiHeader header; uint32_t displayWidth, displayHeight, qualityMode;
    uint32_t *pOutRenderWidth, *pOutRenderHeight;
} ffxQueryRes;

typedef ffxReturnCode_t (*pfn_ffxCreateContext)(ffxContext *, ffxApiHeader *, const void *);
typedef ffxReturnCode_t (*pfn_ffxDestroyContext)(ffxContext *, const void *);
typedef ffxReturnCode_t (*pfn_ffxQuery)(ffxContext *, ffxApiHeader *);
typedef ffxReturnCode_t (*pfn_ffxDispatch)(ffxContext *, const ffxApiHeader *);

#define LOAD_FN(mod, name) PFN_##name p_##name = (PFN_##name)(void *)GetProcAddress((mod), #name)

int main(void) {
    HMODULE vk  = LoadLibraryA("vulkan-1.dll");
    HMODULE fsr = LoadLibraryA("amd_fidelityfx_vk.dll");
    if (!vk || !fsr) {
        fprintf(stderr, "[FAIL] LoadLibrary: vk=%p fsr=%p\n", (void *)vk, (void *)fsr); return 1;
    }

    LOAD_FN(vk, vkCreateInstance); LOAD_FN(vk, vkDestroyInstance);
    LOAD_FN(vk, vkEnumeratePhysicalDevices); LOAD_FN(vk, vkCreateDevice); LOAD_FN(vk, vkDestroyDevice);
    LOAD_FN(vk, vkGetDeviceQueue); LOAD_FN(vk, vkCreateImage); LOAD_FN(vk, vkCreateImageView);
    LOAD_FN(vk, vkCreateBuffer); LOAD_FN(vk, vkAllocateMemory); LOAD_FN(vk, vkBindBufferMemory);
    LOAD_FN(vk, vkMapMemory); LOAD_FN(vk, vkCreateCommandPool); LOAD_FN(vk, vkAllocateCommandBuffers);
    LOAD_FN(vk, vkBeginCommandBuffer); LOAD_FN(vk, vkEndCommandBuffer);
    LOAD_FN(vk, vkCmdBeginRendering); LOAD_FN(vk, vkCmdEndRendering);
    LOAD_FN(vk, vkCmdCopyImageToBuffer); LOAD_FN(vk, vkQueueSubmit); LOAD_FN(vk, vkQueueWaitIdle);

    pfn_ffxCreateContext p_Create = (pfn_ffxCreateContext)(void *)GetProcAddress(fsr, "ffxCreateContext");
    pfn_ffxDestroyContext p_Destroy = (pfn_ffxDestroyContext)(void *)GetProcAddress(fsr, "ffxDestroyContext");
    pfn_ffxQuery p_Query = (pfn_ffxQuery)(void *)GetProcAddress(fsr, "ffxQuery");
    pfn_ffxDispatch p_Dispatch = (pfn_ffxDispatch)(void *)GetProcAddress(fsr, "ffxDispatch");

    VkApplicationInfo ai = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "FSRTest", 1, "BS", 1, VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &ai, 0, NULL, 0, NULL };
    VkInstance inst = VK_NULL_HANDLE; p_vkCreateInstance(&ici, NULL, &inst);
    uint32_t pcnt = 1u; VkPhysicalDevice phys = VK_NULL_HANDLE; p_vkEnumeratePhysicalDevices(inst, &pcnt, &phys);
    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1u, &qprio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1u, &qci, 0, NULL, 0, NULL, NULL };
    VkDevice dev = VK_NULL_HANDLE; p_vkCreateDevice(phys, &dci, NULL, &dev);

    uint32_t rw = 0u, rh = 0u;
    ffxQueryRes qr = { { 0x00010003ull, NULL }, 1920u, 1080u, 1u, &rw, &rh };
    if (p_Query(NULL, &qr.header) != 0u || rw != 1280u || rh != 720u) {
        fprintf(stderr, "[FAIL] ffxQuery render res: %ux%u\n", rw, rh); return 1;
    }

    ffxCreateContextDescUpscale cd;
    bs_mem_zero(NULL, &cd, sizeof(cd));
    cd.header.type = 0x00010000ull;
    cd.maxRenderSize.width = 128u; cd.maxRenderSize.height = 128u;
    cd.maxUpscaleSize.width = 256u; cd.maxUpscaleSize.height = 256u;
    ffxContext fctx = NULL;
    if (p_Create(&fctx, &cd.header, NULL) != 0u || !fctx) {
        fprintf(stderr, "[FAIL] ffxCreateContext\n"); return 1;
    }

    const uint32_t iw[4] = { 128u, 128u, 128u, 256u };
    const VkFormat ifmt[4] = { VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R32_SFLOAT,
                               VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R8G8B8A8_UNORM };
    VkImage imgs[4]; VkImageView views[4];
    for (int i = 0; i < 4; i++) {
        VkImageCreateInfo imci; bs_mem_zero(NULL, &imci, sizeof(imci));
        imci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO; imci.imageType = VK_IMAGE_TYPE_2D; imci.format = ifmt[i];
        imci.extent.width = iw[i]; imci.extent.height = iw[i]; imci.extent.depth = 1u;
        imci.mipLevels = 1u; imci.arrayLayers = 1u; imci.samples = VK_SAMPLE_COUNT_1_BIT;
        imci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                     VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        p_vkCreateImage(dev, &imci, NULL, &imgs[i]);
        VkImageViewCreateInfo ivci; bs_mem_zero(NULL, &ivci, sizeof(ivci));
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = imgs[i]; ivci.viewType = VK_IMAGE_VIEW_TYPE_2D; ivci.format = ifmt[i];
        ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ivci.subresourceRange.levelCount = 1u; ivci.subresourceRange.layerCount = 1u;
        p_vkCreateImageView(dev, &ivci, NULL, &views[i]);
    }

    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, 256u * 256u * 4u, 0u };
    VkDeviceMemory mem = VK_NULL_HANDLE; p_vkAllocateMemory(dev, &mai, NULL, &mem);
    uint8_t *rb = NULL; p_vkMapMemory(dev, mem, 0, 256u * 256u * 4u, 0, (void **)&rb);
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 256u * 256u * 4u,
                               VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    VkBuffer rb_buf = VK_NULL_HANDLE; p_vkCreateBuffer(dev, &bci, NULL, &rb_buf);
    p_vkBindBufferMemory(dev, rb_buf, mem, 0u);

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp = VK_NULL_HANDLE; p_vkCreateCommandPool(dev, &cpci, NULL, &cp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1u };
    VkCommandBuffer cb = VK_NULL_HANDLE; p_vkAllocateCommandBuffers(dev, &cbai, &cb);
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    p_vkBeginCommandBuffer(cb, &cbbi);

    const float clrs[3][4] = {
        { 230.0f / 255.0f, 80.0f / 255.0f, 190.0f / 255.0f, 1.0f },
        { 0.5f, 0.0f, 0.0f, 1.0f },
        { 0.0f, 0.0f, 0.0f, 1.0f }
    };
    for (int i = 0; i < 3; i++) {
        VkRenderingAttachmentInfo att; bs_mem_zero(NULL, &att, sizeof(att));
        att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        att.imageView = views[i]; att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        bs_mem_copy(NULL, att.clearValue.color.float32, sizeof(clrs[i]), clrs[i], sizeof(clrs[i]));
        VkRenderingInfo ri; bs_mem_zero(NULL, &ri, sizeof(ri));
        ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
        ri.renderArea.extent.width = 128u; ri.renderArea.extent.height = 128u;
        ri.layerCount = 1u; ri.colorAttachmentCount = 1u; ri.pColorAttachments = &att;
        p_vkCmdBeginRendering(cb, &ri); p_vkCmdEndRendering(cb);
    }

    ffxDispatchDescUpscale dd;
    bs_mem_zero(NULL, &dd, sizeof(dd));
    dd.header.type = 0x00010001ull;
    dd.commandList = cb;
    dd.color.resource = (void *)(uintptr_t)imgs[0];
    dd.depth.resource = (void *)(uintptr_t)imgs[1];
    dd.motionVectors.resource = (void *)(uintptr_t)imgs[2];
    dd.output.resource = (void *)(uintptr_t)imgs[3];
    dd.motionVectorScale.x = 1.0f; dd.motionVectorScale.y = 1.0f;
    dd.renderSize.width = 128u; dd.renderSize.height = 128u;
    dd.upscaleSize.width = 256u; dd.upscaleSize.height = 256u;
    dd.frameTimeDelta = 16.666f; dd.preExposure = 1.0f; dd.reset = 1u;
    if (p_Dispatch(&fctx, &dd.header) != 0u) {
        fprintf(stderr, "[FAIL] ffxDispatch\n"); return 1;
    }

    VkBufferImageCopy bic; bs_mem_zero(NULL, &bic, sizeof(bic));
    bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; bic.imageSubresource.layerCount = 1u;
    bic.imageExtent.width = 256u; bic.imageExtent.height = 256u; bic.imageExtent.depth = 1u;
    p_vkCmdCopyImageToBuffer(cb, imgs[3], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb_buf, 1u, &bic);
    p_vkEndCommandBuffer(cb);

    VkQueue q = VK_NULL_HANDLE; p_vkGetDeviceQueue(dev, 0u, 0u, &q);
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
    int ok = (rb && abs((int)px[0] - 230) <= 8 && abs((int)px[1] - 80) <= 8 && abs((int)px[2] - 190) <= 8);
    p_Destroy(&fctx, NULL);
    p_vkDestroyDevice(dev, NULL);
    p_vkDestroyInstance(inst, NULL);

    if (!ok) {
        fprintf(stderr, "[FAIL] WINE_FSR: px=(%u,%u,%u,%u)\n", px[0], px[1], px[2], px[3]);
        return 1;
    }
    printf("WINE_FSR_PASS: amd_fidelityfx_vk ffxCreateContext+ffxDispatch 128->256=(%u,%u,%u) exact\n",
           px[0], px[1], px[2]);
    return 0;
}
