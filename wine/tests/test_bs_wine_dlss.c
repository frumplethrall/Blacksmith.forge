/*
 * Blacksmith/wine/tests/test_bs_wine_dlss.c
 * Shot 109 TDD Wine E2E Test: NVIDIA NGX (_nvngx.dll) + MIT Streamline (sl.interposer.dll)
 * + Opt-in MTLF_FAKE_NV=1 -> Blacksmith vulkan-1.dll -> subsys_dlss (dlss.v1) -> MetalFX.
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

/* Clean-room NGX C ABI subset */
typedef uint32_t NVSDK_NGX_Result;
typedef struct { uint32_t Id; } NVSDK_NGX_Handle;
typedef struct {
    VkImageView             ImageView;
    VkImage                 Image;
    VkImageSubresourceRange SubresourceRange;
    VkFormat                Format;
    uint32_t                Width;
    uint32_t                Height;
} NVSDK_NGX_ImageViewInfo_VK;
typedef struct {
    union { NVSDK_NGX_ImageViewInfo_VK ImageViewInfo; } Resource;
    uint32_t Type; /* 0 = ImageView */
    uint8_t  ReadWrite;
} NVSDK_NGX_Resource_VK;

typedef NVSDK_NGX_Result (*pfn_NGX_VK_Init)(uint64_t, const wchar_t *, VkInstance, VkPhysicalDevice, VkDevice, void *, void *, void *, uint32_t);
typedef NVSDK_NGX_Result (*pfn_NGX_VK_Shutdown)(VkDevice);
typedef NVSDK_NGX_Result (*pfn_NGX_VK_GetCaps)(void **);
typedef NVSDK_NGX_Result (*pfn_NGX_VK_AllocParams)(void **);
typedef NVSDK_NGX_Result (*pfn_NGX_VK_DestroyParams)(void *);
typedef NVSDK_NGX_Result (*pfn_NGX_VK_CreateFeature)(VkCommandBuffer, uint32_t, void *, NVSDK_NGX_Handle **);
typedef NVSDK_NGX_Result (*pfn_NGX_VK_ReleaseFeature)(NVSDK_NGX_Handle *);
typedef NVSDK_NGX_Result (*pfn_NGX_VK_EvalFeature)(VkCommandBuffer, const NVSDK_NGX_Handle *, const void *, void *);
typedef void (*pfn_NGX_Param_SetUI)(void *, const char *, uint32_t);
typedef void (*pfn_NGX_Param_SetF)(void *, const char *, float);
typedef void (*pfn_NGX_Param_SetVoid)(void *, const char *, void *);
typedef NVSDK_NGX_Result (*pfn_NGX_Param_GetUI)(const void *, const char *, uint32_t *);

/* Clean-room MIT Streamline C ABI subset */
typedef struct { uint64_t next; uint32_t structType; uint32_t version; } sl_base_t;
typedef struct {
    uint32_t type; uint64_t native; uint64_t memory; uint64_t view;
    uint32_t state; uint32_t width; uint32_t height; uint32_t nativeFormat;
    uint32_t mipLevels; uint32_t arrayLayers; uint64_t gpuVirtualAddress; uint32_t flags;
} sl_resource_t;
typedef struct {
    sl_resource_t *resource; uint32_t type; uint32_t lifecycle;
    struct { uint32_t top, left, width, height; } extent;
} sl_resource_tag_t;
typedef struct { uint32_t id; } sl_viewport_handle_t;
typedef struct { uint32_t index; } sl_frame_token_t;

typedef int32_t (*pfn_slInit)(const void *, uint64_t);
typedef int32_t (*pfn_slShutdown)(void);
typedef int32_t (*pfn_slIsFeatureSupported)(uint32_t, const void *);
typedef int32_t (*pfn_slSetTag)(const sl_viewport_handle_t *, const sl_resource_tag_t *, uint32_t, void *);
typedef int32_t (*pfn_slEvaluateFeature)(uint32_t, const sl_frame_token_t *, const void *const *, uint32_t, void *);

#define LOAD_FN(mod, name) PFN_##name p_##name = (PFN_##name)(void *)GetProcAddress((mod), #name)

int main(void) {
    HMODULE vk  = LoadLibraryA("vulkan-1.dll");
    HMODULE ngx = LoadLibraryA("_nvngx.dll");
    HMODULE sl  = LoadLibraryA("sl.interposer.dll");
    if (!vk || !ngx || !sl) {
        fprintf(stderr, "[FAIL] LoadLibrary: vk=%p _nvngx=%p sl=%p\n", (void *)vk, (void *)ngx, (void *)sl);
        return 1;
    }

    LOAD_FN(vk, vkCreateInstance); LOAD_FN(vk, vkDestroyInstance);
    LOAD_FN(vk, vkEnumeratePhysicalDevices); LOAD_FN(vk, vkGetPhysicalDeviceProperties);
    LOAD_FN(vk, vkGetPhysicalDeviceProperties2);
    LOAD_FN(vk, vkEnumerateDeviceExtensionProperties);
    LOAD_FN(vk, vkCreateDevice); LOAD_FN(vk, vkDestroyDevice);
    LOAD_FN(vk, vkGetDeviceQueue); LOAD_FN(vk, vkCreateImage); LOAD_FN(vk, vkCreateImageView);
    LOAD_FN(vk, vkCreateBuffer); LOAD_FN(vk, vkAllocateMemory); LOAD_FN(vk, vkBindBufferMemory);
    LOAD_FN(vk, vkMapMemory); LOAD_FN(vk, vkCreateCommandPool); LOAD_FN(vk, vkAllocateCommandBuffers);
    LOAD_FN(vk, vkBeginCommandBuffer); LOAD_FN(vk, vkEndCommandBuffer);
    LOAD_FN(vk, vkCmdBeginRendering); LOAD_FN(vk, vkCmdEndRendering);
    LOAD_FN(vk, vkCmdCopyImageToBuffer); LOAD_FN(vk, vkQueueSubmit); LOAD_FN(vk, vkQueueWaitIdle);

    VkApplicationInfo ai = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "DLSSTest", 1, "BS", 1, VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &ai, 0, NULL, 0, NULL };
    VkInstance inst = VK_NULL_HANDLE; p_vkCreateInstance(&ici, NULL, &inst);
    uint32_t pcnt = 1u; VkPhysicalDevice phys = VK_NULL_HANDLE; p_vkEnumeratePhysicalDevices(inst, &pcnt, &phys);

    /* Verify MTLF_FAKE_NV=1 NVIDIA vendor ID & NVX extension shim */
    VkPhysicalDeviceProperties props;
    bs_mem_zero(NULL, &props, sizeof(props));
    p_vkGetPhysicalDeviceProperties(phys, &props);
    uint32_t ecnt = 0u;
    p_vkEnumerateDeviceExtensionProperties(phys, NULL, &ecnt, NULL);
    VkExtensionProperties *exts = (VkExtensionProperties *)bs_mem_host_calloc(NULL, ecnt ? ecnt : 1u, sizeof(*exts));
    p_vkEnumerateDeviceExtensionProperties(phys, NULL, &ecnt, exts);
    int has_nvx_bin = 0, has_nvx_iv = 0, has_ext_bda = 0, has_push_desc = 0;
    for (uint32_t i = 0u; i < ecnt; i++) {
        if (strcmp(exts[i].extensionName, "VK_NVX_binary_import") == 0)          has_nvx_bin   = 1;
        if (strcmp(exts[i].extensionName, "VK_NVX_image_view_handle") == 0)      has_nvx_iv    = 1;
        if (strcmp(exts[i].extensionName, "VK_EXT_buffer_device_address") == 0)  has_ext_bda   = 1;
        if (strcmp(exts[i].extensionName, "VK_KHR_push_descriptor") == 0)        has_push_desc = 1;
    }
    bs_mem_host_free(NULL, exts);
    uint32_t nv_major = (props.driverVersion >> 22) & 0x3FFu;
    uint32_t nv_minor = (props.driverVersion >> 14) & 0xFFu;
    if (props.vendorID != 0x10DEu || !has_nvx_bin || !has_nvx_iv || !has_ext_bda || !has_push_desc ||
        props.driverVersion < 0x98960000u || strstr(props.deviceName, "NVIDIA") == NULL) {
        fprintf(stderr, "[FAIL] FAKE_NV: vendor=0x%x drv=0x%08x (%u.%02u) name='%s' nvx=%d/%d ext_bda=%d push=%d\n",
                props.vendorID, props.driverVersion, nv_major, nv_minor, props.deviceName,
                has_nvx_bin, has_nvx_iv, has_ext_bda, has_push_desc);
        return 1;
    }

    /* Verify VkPhysicalDeviceIDProperties.deviceLUIDValid (required by nvsdk_ngx_vulkan_lib GetLUIDFromVkPhysicalDevice) */
    VkPhysicalDeviceIDProperties idp;
    bs_mem_zero(NULL, &idp, sizeof(idp));
    idp.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
    VkPhysicalDeviceProperties2 props2;
    bs_mem_zero(NULL, &props2, sizeof(props2));
    props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    props2.pNext = &idp;
    if (!p_vkGetPhysicalDeviceProperties2) {
        fprintf(stderr, "[FAIL] vkGetPhysicalDeviceProperties2 missing\n");
        return 1;
    }
    p_vkGetPhysicalDeviceProperties2(phys, &props2);
    uint64_t luid_u64 = 0ull;
    bs_mem_copy(NULL, &luid_u64, sizeof(luid_u64), idp.deviceLUID, sizeof(luid_u64));
    if (idp.deviceLUIDValid != VK_TRUE || luid_u64 == 0ull) {
        fprintf(stderr, "[FAIL] NGX_LUID: deviceLUIDValid=%u luid=0x%llx nodeMask=0x%x\n",
                (unsigned)idp.deviceLUIDValid, (unsigned long long)luid_u64, (unsigned)idp.deviceNodeMask);
        return 1;
    }

    /* Verify Authenticode signature on _nvngx.dll via CryptQueryObject + WinVerifyTrust
     * (mirrors nvsdk_ngx_lib_windows.cpp VerifySignature(path, NULL)) */
    {
        wchar_t ngx_path[MAX_PATH];
        bs_mem_zero(NULL, ngx_path, sizeof(ngx_path));
        DWORD nlen = GetModuleFileNameW(ngx, ngx_path, MAX_PATH);
        HMODULE hCrypt = LoadLibraryA("crypt32.dll");
        HMODULE hTrust = LoadLibraryA("wintrust.dll");
        typedef BOOL (WINAPI *pfn_CryptQueryObject)(DWORD, const void *, DWORD, DWORD, DWORD,
                                                    DWORD *, DWORD *, DWORD *, void **, void **, const void **);
        typedef LONG (WINAPI *pfn_WinVerifyTrust)(HWND, GUID *, void *);
        typedef void *(WINAPI *pfn_WTHelperProvData)(HANDLE);
        typedef void *(WINAPI *pfn_WTHelperGetSigner)(void *, DWORD, BOOL, DWORD);
        typedef void *(WINAPI *pfn_WTHelperGetCert)(void *, DWORD);
        typedef BOOL (WINAPI *pfn_CertCloseStore)(void *, DWORD);
        typedef BOOL (WINAPI *pfn_CryptMsgClose)(void *);
        pfn_CryptQueryObject  p_CQO = hCrypt ? (pfn_CryptQueryObject)(void *)GetProcAddress(hCrypt, "CryptQueryObject") : NULL;
        pfn_CertCloseStore    p_CCS = hCrypt ? (pfn_CertCloseStore)(void *)GetProcAddress(hCrypt, "CertCloseStore") : NULL;
        pfn_CryptMsgClose     p_CMC = hCrypt ? (pfn_CryptMsgClose)(void *)GetProcAddress(hCrypt, "CryptMsgClose") : NULL;
        pfn_WinVerifyTrust    p_WVT = hTrust ? (pfn_WinVerifyTrust)(void *)GetProcAddress(hTrust, "WinVerifyTrust") : NULL;
        pfn_WTHelperProvData  p_WTP = hTrust ? (pfn_WTHelperProvData)(void *)GetProcAddress(hTrust, "WTHelperProvDataFromStateData") : NULL;
        pfn_WTHelperGetSigner p_WTS = hTrust ? (pfn_WTHelperGetSigner)(void *)GetProcAddress(hTrust, "WTHelperGetProvSignerFromChain") : NULL;
        pfn_WTHelperGetCert   p_WTC = hTrust ? (pfn_WTHelperGetCert)(void *)GetProcAddress(hTrust, "WTHelperGetProvCertFromChain") : NULL;
        if (!nlen || !p_CQO || !p_WVT || !p_WTP || !p_WTS || !p_WTC) {
            fprintf(stderr, "[FAIL] NGX_TRUST_LOAD: nlen=%lu cqo=%p wvt=%p\n",
                    (unsigned long)nlen, (void *)p_CQO, (void *)p_WVT);
            return 1;
        }
        DWORD enc = 0, ctype = 0, ftype = 0;
        void *hStore = NULL, *hMsg = NULL;
        BOOL cqo_ok = p_CQO(1u /* CERT_QUERY_OBJECT_FILE */, ngx_path,
                            1024u /* CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBEDDED */,
                            2u /* CERT_QUERY_FORMAT_FLAG_BINARY */,
                            0u, &enc, &ctype, &ftype, &hStore, &hMsg, NULL);
        if (!cqo_ok) {
            fprintf(stderr, "[FAIL] NGX_AUTHENTICODE_CQO: err=0x%lx path=%ls\n",
                    (unsigned long)GetLastError(), ngx_path);
            return 1;
        }
        struct { DWORD cbStruct; const wchar_t *pcwszFilePath; HANDLE hFile; GUID *pgKnownSubject; } wfi;
        bs_mem_zero(NULL, &wfi, sizeof(wfi));
        wfi.cbStruct = sizeof(wfi);
        wfi.pcwszFilePath = ngx_path;
        struct {
            DWORD cbStruct; void *pPolicyCallbackData; void *pSIPClientData;
            DWORD dwUIChoice; DWORD fdwRevocationChecks; DWORD dwUnionChoice;
            void *pFile; DWORD dwStateAction; HANDLE hWVTStateData;
            wchar_t *pwszURLReference; DWORD dwProvFlags; DWORD dwUIContext; void *pSignatureSettings;
        } wtd;
        bs_mem_zero(NULL, &wtd, sizeof(wtd));
        wtd.cbStruct = sizeof(wtd);
        wtd.dwUIChoice = 2u; /* WTD_UI_NONE */
        wtd.fdwRevocationChecks = 0u; /* WTD_REVOKE_NONE */
        wtd.dwUnionChoice = 1u; /* WTD_CHOICE_FILE */
        wtd.pFile = &wfi;
        wtd.dwStateAction = 1u; /* WTD_STATEACTION_VERIFY */
        wtd.dwProvFlags = 0x1000u; /* WTD_CACHE_ONLY_URL_RETRIEVAL */
        GUID action = { 0x00AAC56Bu, 0xCD44u, 0x11D0u, { 0x8Cu, 0xC2u, 0x00u, 0xC0u, 0x4Fu, 0xC2u, 0x95u, 0xEEu } };
        LONG wvt_rc = p_WVT(NULL, &action, &wtd);
        void *prov_data = (wvt_rc == 0) ? p_WTP(wtd.hWVTStateData) : NULL;
        void *prov_sgn  = prov_data ? p_WTS(prov_data, 0u, FALSE, 0u) : NULL;
        void *prov_cert = prov_sgn ? p_WTC(prov_sgn, 0u) : NULL;
        wtd.dwStateAction = 2u; /* WTD_STATEACTION_CLOSE */
        p_WVT(NULL, &action, &wtd);
        if (hMsg && p_CMC) p_CMC(hMsg);
        if (hStore && p_CCS) p_CCS(hStore, 0u);
        if (wvt_rc != 0 || !prov_data || !prov_sgn || !prov_cert) {
            fprintf(stderr, "[FAIL] NGX_AUTHENTICODE_WVT: rc=0x%08lx prov=%p sgn=%p cert=%p path=%ls\n",
                    (unsigned long)wvt_rc, prov_data, prov_sgn, prov_cert, ngx_path);
            return 1;
        }
    }

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1u, &qprio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1u, &qci, 0, NULL, 0, NULL, NULL };
    VkDevice dev = VK_NULL_HANDLE; p_vkCreateDevice(phys, &dci, NULL, &dev);

    pfn_NGX_VK_Init p_NgxInit = (pfn_NGX_VK_Init)(void *)GetProcAddress(ngx, "NVSDK_NGX_VULKAN_Init");
    pfn_NGX_VK_Shutdown p_NgxShut = (pfn_NGX_VK_Shutdown)(void *)GetProcAddress(ngx, "NVSDK_NGX_VULKAN_Shutdown1");
    pfn_NGX_VK_GetCaps p_NgxCaps = (pfn_NGX_VK_GetCaps)(void *)GetProcAddress(ngx, "NVSDK_NGX_VULKAN_GetCapabilityParameters");
    pfn_NGX_VK_GetCaps p_NgxGetParams = (pfn_NGX_VK_GetCaps)(void *)GetProcAddress(ngx, "NVSDK_NGX_VULKAN_GetParameters");
    pfn_NGX_VK_AllocParams p_NgxAlloc = (pfn_NGX_VK_AllocParams)(void *)GetProcAddress(ngx, "NVSDK_NGX_VULKAN_AllocateParameters");
    pfn_NGX_VK_DestroyParams p_NgxFree = (pfn_NGX_VK_DestroyParams)(void *)GetProcAddress(ngx, "NVSDK_NGX_VULKAN_DestroyParameters");
    pfn_NGX_VK_CreateFeature p_NgxCreate = (pfn_NGX_VK_CreateFeature)(void *)GetProcAddress(ngx, "NVSDK_NGX_VULKAN_CreateFeature");
    pfn_NGX_VK_ReleaseFeature p_NgxRel = (pfn_NGX_VK_ReleaseFeature)(void *)GetProcAddress(ngx, "NVSDK_NGX_VULKAN_ReleaseFeature");
    pfn_NGX_VK_EvalFeature p_NgxEval = (pfn_NGX_VK_EvalFeature)(void *)GetProcAddress(ngx, "NVSDK_NGX_VULKAN_EvaluateFeature_C");
    pfn_NGX_Param_SetUI p_SetUI = (pfn_NGX_Param_SetUI)(void *)GetProcAddress(ngx, "NVSDK_NGX_Parameter_SetUI");
    pfn_NGX_Param_SetF p_SetF = (pfn_NGX_Param_SetF)(void *)GetProcAddress(ngx, "NVSDK_NGX_Parameter_SetF");
    pfn_NGX_Param_SetVoid p_SetV = (pfn_NGX_Param_SetVoid)(void *)GetProcAddress(ngx, "NVSDK_NGX_Parameter_SetVoidPointer");
    pfn_NGX_Param_GetUI p_GetUI = (pfn_NGX_Param_GetUI)(void *)GetProcAddress(ngx, "NVSDK_NGX_Parameter_GetUI");

    typedef uint32_t (*pfn_NGX_ReqExts)(unsigned int *, const char ***);
    typedef uint32_t (*pfn_NGX_DevExts)(VkInstance, VkPhysicalDevice, const void *, uint32_t *, VkExtensionProperties **);
    typedef uint32_t (*pfn_NGX_UpdateFeat)(const void *, uint32_t);
    typedef uint32_t (*pfn_NGX_OptCb)(void *);
    typedef uint32_t (*pfn_NGX_VGetI)(const void *, const char *, int32_t *);
    typedef uint32_t (*pfn_NGX_VGetUI)(const void *, const char *, uint32_t *);
    typedef uint32_t (*pfn_NGX_VGetVoid)(const void *, const char *, void **);
    typedef void     (*pfn_NGX_VSetUI)(void *, const char *, uint32_t);

    pfn_NGX_ReqExts p_ReqExts = (pfn_NGX_ReqExts)(void *)GetProcAddress(ngx, "NVSDK_NGX_VULKAN_RequiredExtensions");
    pfn_NGX_DevExts p_DevExts = (pfn_NGX_DevExts)(void *)GetProcAddress(ngx, "NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements");
    pfn_NGX_UpdateFeat p_UpdFeat = (pfn_NGX_UpdateFeat)(void *)GetProcAddress(ngx, "NVSDK_NGX_UpdateFeature");
    unsigned int req_ecnt = 0u; const char **req_exts = NULL;
    uint32_t dev_ecnt = 0u; VkExtensionProperties *dev_eprops = NULL;
    if (!p_ReqExts || !p_DevExts || !p_UpdFeat || !p_NgxGetParams || !p_NgxEval ||
        p_ReqExts(&req_ecnt, &req_exts) != 1u || req_ecnt < 2u || !req_exts ||
        p_DevExts(inst, phys, NULL, &dev_ecnt, &dev_eprops) != 1u || dev_ecnt < 2u || !dev_eprops ||
        p_UpdFeat(NULL, 1u) != 1u) {
        fprintf(stderr, "[FAIL] NGX_PreInitExts req=%u dev=%u\n", req_ecnt, dev_ecnt); return 1;
    }

    if (p_NgxInit(1ull, L".", inst, phys, dev, NULL, NULL, NULL, 0u) != 1u) {
        fprintf(stderr, "[FAIL] NGX_Init\n"); return 1;
    }
    void *caps_p = NULL;
    p_NgxCaps(&caps_p);
    /* Verify MSVC x64 C++ NVSDK_NGX_Parameter vtable dispatch (+0x58=GetI, +0x60=GetUI, +0x40=GetVoidPtr, +0x20=SetUI) */
    void **vtab = caps_p ? *(void ***)caps_p : NULL;
    if (!vtab) { fprintf(stderr, "[FAIL] NVSDK_NGX_Parameter vtable is NULL\n"); return 1; }
    int32_t dlss_avail_i = 0, init_res_i = 0, needs_drv_i = 99;
    uint32_t dlss_avail = 0u;
    void *opt_cb_ptr = NULL;
    ((pfn_NGX_VGetI)vtab[11])(caps_p, "SuperSampling.Available", &dlss_avail_i);
    ((pfn_NGX_VGetI)vtab[11])(caps_p, "SuperSampling.FeatureInitResult", &init_res_i);
    ((pfn_NGX_VGetI)vtab[11])(caps_p, "SuperSampling.NeedsUpdatedDriver", &needs_drv_i);
    ((pfn_NGX_VGetUI)vtab[12])(caps_p, "SuperSampling.Available", &dlss_avail);
    ((pfn_NGX_VGetVoid)vtab[8])(caps_p, "DLSSOptimalSettingsCallback", &opt_cb_ptr);
    if (!dlss_avail || !dlss_avail_i || init_res_i != 1 || needs_drv_i != 0 || !opt_cb_ptr) {
        fprintf(stderr, "[FAIL] NGX_VTableCaps avail=%u/%d init=%d drv=%d cb=%p\n",
                dlss_avail, dlss_avail_i, init_res_i, needs_drv_i, opt_cb_ptr);
        return 1;
    }
    /* Exercise DLSSOptimalSettingsCallback via vtable SetUI/GetUI (1080p Quality -> 1280x720) */
    ((pfn_NGX_VSetUI)vtab[4])(caps_p, "Width", 1920u);
    ((pfn_NGX_VSetUI)vtab[4])(caps_p, "Height", 1080u);
    ((pfn_NGX_VSetUI)vtab[4])(caps_p, "PerfQualityValue", 2u /* MaxQuality */);
    uint32_t opt_rw = 0u, opt_rh = 0u, dyn_max_w = 0u;
    if (((pfn_NGX_OptCb)opt_cb_ptr)(caps_p) != 1u ||
        p_GetUI(caps_p, "OutWidth", &opt_rw) != 1u ||
        p_GetUI(caps_p, "OutHeight", &opt_rh) != 1u ||
        p_GetUI(caps_p, "DLSS.Get.Dynamic.Max.Render.Width", &dyn_max_w) != 1u ||
        opt_rw != 1280u || opt_rh != 720u || dyn_max_w != 1920u) {
        fprintf(stderr, "[FAIL] DLSSOptimalSettingsCallback got %ux%u dynMaxW=%u\n", opt_rw, opt_rh, dyn_max_w);
        return 1;
    }
    p_NgxFree(caps_p);

    /* Create 4 images: 0=color(128), 1=depth(128), 2=mv(128), 3=out(256) */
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

    /* Part 1: NGX DLSS-SR */
    void *params = NULL;
    p_NgxAlloc(&params);
    p_SetUI(params, "Width", 128u); p_SetUI(params, "Height", 128u);
    p_SetUI(params, "OutWidth", 256u); p_SetUI(params, "OutHeight", 256u);
    p_SetUI(params, "PerfQualityValue", 0u);
    NVSDK_NGX_Handle *dlss_h = NULL;
    if (p_NgxCreate(cb, 1u /* SuperSampling */, params, &dlss_h) != 1u || !dlss_h) {
        fprintf(stderr, "[FAIL] NGX_CreateFeature\n"); return 1;
    }

    const float clrs[3][4] = {
        { 90.0f / 255.0f, 220.0f / 255.0f, 60.0f / 255.0f, 1.0f },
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

    NVSDK_NGX_Resource_VK r_col = {0}, r_dep = {0}, r_mv = {0}, r_out = {0};
    r_col.Resource.ImageViewInfo.Image = imgs[0]; r_col.Resource.ImageViewInfo.ImageView = views[0]; r_col.Resource.ImageViewInfo.Width = 128u; r_col.Resource.ImageViewInfo.Height = 128u;
    r_dep.Resource.ImageViewInfo.Image = imgs[1]; r_dep.Resource.ImageViewInfo.ImageView = views[1]; r_dep.Resource.ImageViewInfo.Width = 128u; r_dep.Resource.ImageViewInfo.Height = 128u;
    r_mv.Resource.ImageViewInfo.Image  = imgs[2]; r_mv.Resource.ImageViewInfo.ImageView  = views[2]; r_mv.Resource.ImageViewInfo.Width  = 128u; r_mv.Resource.ImageViewInfo.Height  = 128u;
    r_out.Resource.ImageViewInfo.Image = imgs[3]; r_out.Resource.ImageViewInfo.ImageView = views[3]; r_out.Resource.ImageViewInfo.Width = 256u; r_out.Resource.ImageViewInfo.Height = 256u;
    p_SetV(params, "Color", &r_col); p_SetV(params, "Depth", &r_dep);
    p_SetV(params, "MotionVectors", &r_mv); p_SetV(params, "Output", &r_out);
    p_SetF(params, "MV.Scale.X", 1.0f); p_SetF(params, "MV.Scale.Y", 1.0f);
    p_SetUI(params, "Reset", 1u);
    if (p_NgxEval(cb, dlss_h, params, NULL) != 1u) {
        fprintf(stderr, "[FAIL] NGX_EvaluateFeature\n"); return 1;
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
    int ngx_ok = (rb && abs((int)px[0] - 90) <= 8 && abs((int)px[1] - 220) <= 8 && abs((int)px[2] - 60) <= 8);

    /* Part 2: MIT Streamline sl.interposer.dll check */
    pfn_slInit p_slInit = (pfn_slInit)(void *)GetProcAddress(sl, "slInit");
    pfn_slShutdown p_slShut = (pfn_slShutdown)(void *)GetProcAddress(sl, "slShutdown");
    pfn_slIsFeatureSupported p_slSup = (pfn_slIsFeatureSupported)(void *)GetProcAddress(sl, "slIsFeatureSupported");
    int sl_ok = (p_slInit && p_slShut && p_slSup &&
                 p_slInit(NULL, 2u) == 0 &&
                 p_slSup(0u /* kFeatureDLSS */, NULL) == 0 &&
                 p_slSup(1004u /* kFeatureDLSS_RR */, NULL) == 0);
    if (p_slShut) p_slShut();

    p_NgxRel(dlss_h);
    p_NgxFree(params);
    p_NgxShut(dev);
    p_vkDestroyDevice(dev, NULL);
    p_vkDestroyInstance(inst, NULL);

    if (!ngx_ok || !sl_ok) {
        fprintf(stderr, "[FAIL] WINE_DLSS: ngx=%d(%u,%u,%u) sl=%d\n",
                ngx_ok, px[0], px[1], px[2], sl_ok);
        return 1;
    }
    printf("WINE_DLSS_PASS: FAKE_NV=0x10DE + _nvngx DLSS-SR 128->256=(%u,%u,%u) + sl.interposer OK\n",
           px[0], px[1], px[2]);
    return 0;
}
