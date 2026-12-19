/*
 * Blacksmith/wine/tests/test_bs_wine_dxvk_d3d11.c
 * Live Win32 E2E GPU smoke test: DXVK (d3d11.dll + d3d9.dll) ->
 * Blacksmith vulkan-1.dll -> patron_vk -> Metal 4 (under MTL_DEBUG_LAYER=1).
 *
 * Verifies real COM D3D11 device creation (FL 11_0), DXGI adapter query,
 * GPU render-target clear + CopyResource + staging CPU readback, GPU buffer
 * copy + staging readback, and D3D9 Direct3DCreate9 adapter enumeration.
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3d9.h>

#include "bs_bellows_mem_ops.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static int g_fails = 0;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        if (cond) {                                                            \
            printf("[PASS] ");                                                 \
            printf(__VA_ARGS__);                                               \
            printf("\n");                                                      \
            fflush(stdout);                                                    \
        } else {                                                               \
            fprintf(stderr, "[FAIL] ");                                        \
            fprintf(stderr, __VA_ARGS__);                                      \
            fprintf(stderr, "\n");                                             \
            fflush(stderr);                                                    \
            g_fails++;                                                         \
        }                                                                      \
    } while (0)

typedef HRESULT (WINAPI *PFN_D3D11CreateDevice_bs)(
    IDXGIAdapter *pAdapter,
    D3D_DRIVER_TYPE DriverType,
    HMODULE Software,
    UINT Flags,
    const D3D_FEATURE_LEVEL *pFeatureLevels,
    UINT FeatureLevels,
    UINT SDKVersion,
    ID3D11Device **ppDevice,
    D3D_FEATURE_LEVEL *pFeatureLevel,
    ID3D11DeviceContext **ppImmediateContext);

typedef IDirect3D9 *(WINAPI *PFN_Direct3DCreate9_bs)(UINT SDKVersion);

static int abs_diff_u8(uint8_t a, uint8_t b) {
    return (a >= b) ? (int)(a - b) : (int)(b - a);
}

static void run_d3d11_tests(void) {
    HMODULE h11 = LoadLibraryA("d3d11.dll");
    CHECK(h11 != NULL, "T1a LoadLibraryA(d3d11.dll) loaded (%p)", (void *)h11);
    if (!h11) return;

    PFN_D3D11CreateDevice_bs pCreate =
        (PFN_D3D11CreateDevice_bs)(void *)GetProcAddress(h11, "D3D11CreateDevice");
    CHECK(pCreate != NULL, "T1b GetProcAddress(D3D11CreateDevice) resolved");
    if (!pCreate) { FreeLibrary(h11); return; }

    D3D_FEATURE_LEVEL req[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1 };
    D3D_FEATURE_LEVEL got_fl = (D3D_FEATURE_LEVEL)0;
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    HRESULT hr = pCreate(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0u,
                         req, (UINT)(sizeof(req) / sizeof(req[0])),
                         D3D11_SDK_VERSION, &dev, &got_fl, &ctx);
    CHECK(SUCCEEDED(hr) && dev != NULL && ctx != NULL && got_fl >= D3D_FEATURE_LEVEL_11_0,
          "T1c D3D11CreateDevice(HARDWARE) hr=0x%08lx fl=0x%x",
          (unsigned long)hr, (unsigned)got_fl);
    if (FAILED(hr) || !dev || !ctx) {
        if (ctx) ID3D11DeviceContext_Release(ctx);
        if (dev) ID3D11Device_Release(dev);
        FreeLibrary(h11);
        return;
    }

    /* T2: Query DXGI adapter description via IDXGIDevice -> IDXGIAdapter. */
    IDXGIDevice *dxgi_dev = NULL;
    IDXGIAdapter *adapter = NULL;
    DXGI_ADAPTER_DESC adesc;
    (void)bs_mem_zero(NULL, &adesc, sizeof(adesc));
    hr = ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&dxgi_dev);
    if (SUCCEEDED(hr) && dxgi_dev) {
        hr = IDXGIDevice_GetAdapter(dxgi_dev, &adapter);
        if (SUCCEEDED(hr) && adapter) {
            hr = IDXGIAdapter_GetDesc(adapter, &adesc);
        }
    }
    char desc_ascii[128];
    (void)bs_mem_zero(NULL, desc_ascii, sizeof(desc_ascii));
    for (size_t i = 0u; i + 1u < sizeof(desc_ascii) && adesc.Description[i] != 0; i++) {
        WCHAR wc = adesc.Description[i];
        desc_ascii[i] = (wc >= 32 && wc < 127) ? (char)wc : '?';
    }
    CHECK(SUCCEEDED(hr) && desc_ascii[0] != '\0' && adesc.DedicatedVideoMemory > 0,
          "T2 DXGI adapter='%s' vram=%llu MiB ven=0x%04x dev=0x%04x",
          desc_ascii,
          (unsigned long long)(adesc.DedicatedVideoMemory / (1024ull * 1024ull)),
          (unsigned)adesc.VendorId, (unsigned)adesc.DeviceId);
    if (adapter) IDXGIAdapter_Release(adapter);
    if (dxgi_dev) IDXGIDevice_Release(dxgi_dev);

    /* T3: GPU 64x64 RGBA8 render-target clear -> CopyResource -> Staging CPU readback. */
    D3D11_TEXTURE2D_DESC td;
    (void)bs_mem_zero(NULL, &td, sizeof(td));
    td.Width              = 64u;
    td.Height             = 64u;
    td.MipLevels          = 1u;
    td.ArraySize          = 1u;
    td.Format             = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count   = 1u;
    td.Usage              = D3D11_USAGE_DEFAULT;
    td.BindFlags          = D3D11_BIND_RENDER_TARGET;

    ID3D11Texture2D *rt_tex = NULL;
    hr = ID3D11Device_CreateTexture2D(dev, &td, NULL, &rt_tex);
    ID3D11RenderTargetView *rtv = NULL;
    if (SUCCEEDED(hr) && rt_tex) {
        hr = ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)rt_tex, NULL, &rtv);
    }

    D3D11_TEXTURE2D_DESC sd = td;
    sd.Usage          = D3D11_USAGE_STAGING;
    sd.BindFlags      = 0u;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *stg_tex = NULL;
    if (SUCCEEDED(hr)) {
        hr = ID3D11Device_CreateTexture2D(dev, &sd, NULL, &stg_tex);
    }

    int px_ok = 0;
    uint8_t p0[4] = {0, 0, 0, 0};
    uint8_t p1[4] = {0, 0, 0, 0};
    if (SUCCEEDED(hr) && rtv && stg_tex) {
        const float clear_rgba[4] = { 0.25f, 0.50f, 0.75f, 1.0f };
        ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, clear_rgba);
        ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)stg_tex, (ID3D11Resource *)rt_tex);
        D3D11_MAPPED_SUBRESOURCE mapped;
        (void)bs_mem_zero(NULL, &mapped, sizeof(mapped));
        hr = ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)stg_tex, 0u, D3D11_MAP_READ, 0u, &mapped);
        if (SUCCEEDED(hr) && mapped.pData) {
            const uint8_t *base = (const uint8_t *)mapped.pData;
            const uint8_t *last = base + (size_t)63u * (size_t)mapped.RowPitch + (size_t)63u * 4u;
            for (int c = 0; c < 4; c++) { p0[c] = base[c]; p1[c] = last[c]; }
            px_ok = (abs_diff_u8(p0[0], 64) <= 2 && abs_diff_u8(p0[1], 128) <= 2 &&
                     abs_diff_u8(p0[2], 191) <= 2 && p0[3] == 255 &&
                     abs_diff_u8(p1[0], 64) <= 2 && abs_diff_u8(p1[1], 128) <= 2 &&
                     abs_diff_u8(p1[2], 191) <= 2 && p1[3] == 255) ? 1 : 0;
            ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)stg_tex, 0u);
        }
    }
    CHECK(SUCCEEDED(hr) && px_ok == 1,
          "T3 D3D11 GPU ClearRenderTargetView+CopyResource+Readback p0=(%u,%u,%u,%u) p1=(%u,%u,%u,%u)",
          p0[0], p0[1], p0[2], p0[3], p1[0], p1[1], p1[2], p1[3]);
    if (stg_tex) ID3D11Texture2D_Release(stg_tex);
    if (rtv)     ID3D11RenderTargetView_Release(rtv);
    if (rt_tex)  ID3D11Texture2D_Release(rt_tex);

    /* T4: Immutable GPU buffer -> CopyResource -> Staging CPU readback (bit-exact). */
    uint32_t src_words[64];
    for (uint32_t i = 0u; i < 64u; i++) src_words[i] = 0x11223300u + i;
    D3D11_BUFFER_DESC bd;
    (void)bs_mem_zero(NULL, &bd, sizeof(bd));
    bd.ByteWidth = (UINT)sizeof(src_words);
    bd.Usage     = D3D11_USAGE_IMMUTABLE;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA init_data;
    (void)bs_mem_zero(NULL, &init_data, sizeof(init_data));
    init_data.pSysMem = src_words;

    ID3D11Buffer *src_buf = NULL;
    hr = ID3D11Device_CreateBuffer(dev, &bd, &init_data, &src_buf);
    D3D11_BUFFER_DESC sbd = bd;
    sbd.Usage          = D3D11_USAGE_STAGING;
    sbd.BindFlags      = 0u;
    sbd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Buffer *stg_buf = NULL;
    if (SUCCEEDED(hr)) {
        hr = ID3D11Device_CreateBuffer(dev, &sbd, NULL, &stg_buf);
    }
    int buf_ok = 0;
    if (SUCCEEDED(hr) && src_buf && stg_buf) {
        ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)stg_buf, (ID3D11Resource *)src_buf);
        D3D11_MAPPED_SUBRESOURCE mb;
        (void)bs_mem_zero(NULL, &mb, sizeof(mb));
        hr = ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)stg_buf, 0u, D3D11_MAP_READ, 0u, &mb);
        if (SUCCEEDED(hr) && mb.pData) {
            const uint32_t *got = (const uint32_t *)mb.pData;
            buf_ok = 1;
            for (uint32_t i = 0u; i < 64u; i++) {
                if (got[i] != src_words[i]) { buf_ok = 0; break; }
            }
            ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)stg_buf, 0u);
        }
    }
    CHECK(SUCCEEDED(hr) && buf_ok == 1,
          "T4 D3D11 GPU Buffer CopyResource+Readback 64/64 u32 words bit-exact");
    if (stg_buf) ID3D11Buffer_Release(stg_buf);
    if (src_buf) ID3D11Buffer_Release(src_buf);

    ID3D11DeviceContext_Flush(ctx);
    ID3D11DeviceContext_Release(ctx);
    ID3D11Device_Release(dev);
    FreeLibrary(h11);
}

static void run_d3d9_test(void) {
    HMODULE h9 = LoadLibraryA("d3d9.dll");
    CHECK(h9 != NULL, "T5a LoadLibraryA(d3d9.dll) loaded (%p)", (void *)h9);
    if (!h9) return;

    PFN_Direct3DCreate9_bs pCreate9 =
        (PFN_Direct3DCreate9_bs)(void *)GetProcAddress(h9, "Direct3DCreate9");
    CHECK(pCreate9 != NULL, "T5b GetProcAddress(Direct3DCreate9) resolved");
    if (!pCreate9) { FreeLibrary(h9); return; }

    IDirect3D9 *d3d9 = pCreate9(D3D_SDK_VERSION);
    UINT count = d3d9 ? IDirect3D9_GetAdapterCount(d3d9) : 0u;
    D3DADAPTER_IDENTIFIER9 ident;
    (void)bs_mem_zero(NULL, &ident, sizeof(ident));
    HRESULT hr = (d3d9 && count >= 1u)
        ? IDirect3D9_GetAdapterIdentifier(d3d9, 0u, 0u, &ident)
        : E_FAIL;
    CHECK(d3d9 != NULL && count >= 1u && SUCCEEDED(hr) && ident.Description[0] != '\0',
          "T5c Direct3DCreate9 count=%u adapter='%s' dev='%s'",
          (unsigned)count, ident.Description, ident.DeviceName);
    if (d3d9) IDirect3D9_Release(d3d9);
    FreeLibrary(h9);
}

int main(void) {
    run_d3d11_tests();
    run_d3d9_test();
    printf("BS_WINE_DXVK_D3D11: fails=%d\n", g_fails);
    fflush(stdout);
    return (g_fails == 0) ? 0 : 1;
}
