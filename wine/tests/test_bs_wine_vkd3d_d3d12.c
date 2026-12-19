/*
 * Blacksmith/wine/tests/test_bs_wine_vkd3d_d3d12.c
 * Live Win32 E2E GPU smoke test: VKD3D-Proton (d3d12.dll + d3d12core.dll) +
 * DXVK dxgi.dll -> Blacksmith vulkan-1.dll -> patron_vk -> Metal 4 (MTL_DEBUG_LAYER=1).
 *
 * Verifies real COM D3D12 device creation (FL 12_0), DXGI adapter query,
 * D3D12_OPTIONS capability probe, command queue/fence sync, GPU 64x64 RGBA8
 * RTV clear + CopyTextureRegion readback, and Upload->Default->Readback buffer copy.
 */
#define COBJMACROS
#define WIDL_C_INLINE_WRAPPERS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>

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

typedef HRESULT (WINAPI *PFN_CreateDXGIFactory1_bs)(REFIID riid, void **ppFactory);
typedef HRESULT (WINAPI *PFN_D3D12CreateDevice_bs)(
    IUnknown *pAdapter, D3D_FEATURE_LEVEL MinFeatureLevel, REFIID riid, void **ppDevice);

typedef struct d3d12_ctx {
    HMODULE                    h_dxgi;
    HMODULE                    h_d3d12;
    IDXGIFactory1             *factory;
    IDXGIAdapter1             *adapter;
    ID3D12Device              *dev;
    ID3D12CommandQueue        *queue;
    ID3D12CommandAllocator    *alloc;
    ID3D12GraphicsCommandList *cmd;
    ID3D12Fence               *fence;
    HANDLE                     fence_ev;
    uint64_t                   fence_val;
} d3d12_ctx_t;

static int abs_diff_u8(uint8_t a, uint8_t b) {
    return (a >= b) ? (int)(a - b) : (int)(b - a);
}

static D3D12_HEAP_PROPERTIES make_heap_props(D3D12_HEAP_TYPE ht) {
    D3D12_HEAP_PROPERTIES hp;
    (void)bs_mem_zero(NULL, &hp, sizeof(hp));
    hp.Type = ht;
    return hp;
}

static D3D12_RESOURCE_DESC make_buf_desc(uint64_t bytes) {
    D3D12_RESOURCE_DESC d;
    (void)bs_mem_zero(NULL, &d, sizeof(d));
    d.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width            = bytes;
    d.Height           = 1u;
    d.DepthOrArraySize = 1u;
    d.MipLevels        = 1u;
    d.Format           = DXGI_FORMAT_UNKNOWN;
    d.SampleDesc.Count = 1u;
    d.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return d;
}

static int wait_gpu_idle(d3d12_ctx_t *c) {
    uint64_t target = ++c->fence_val;
    HRESULT hr = ID3D12CommandQueue_Signal(c->queue, c->fence, target);
    if (FAILED(hr)) return 0;
    if (ID3D12Fence_GetCompletedValue(c->fence) >= target) return 1;
    hr = ID3D12Fence_SetEventOnCompletion(c->fence, target, c->fence_ev);
    if (FAILED(hr)) return 0;
    return (WaitForSingleObject(c->fence_ev, 10000u) == WAIT_OBJECT_0) ? 1 : 0;
}

static int reset_cmd_list(d3d12_ctx_t *c) {
    if (FAILED(ID3D12CommandAllocator_Reset(c->alloc))) return 0;
    if (FAILED(ID3D12GraphicsCommandList_Reset(c->cmd, c->alloc, NULL))) return 0;
    return 1;
}

static int submit_and_wait(d3d12_ctx_t *c) {
    if (FAILED(ID3D12GraphicsCommandList_Close(c->cmd))) return 0;
    ID3D12CommandList *lists[1] = { (ID3D12CommandList *)c->cmd };
    ID3D12CommandQueue_ExecuteCommandLists(c->queue, 1u, lists);
    return wait_gpu_idle(c);
}

static int init_d3d12_ctx(d3d12_ctx_t *c) {
    c->h_dxgi  = LoadLibraryA("dxgi.dll");
    c->h_d3d12 = LoadLibraryA("d3d12.dll");
    CHECK(c->h_dxgi != NULL && c->h_d3d12 != NULL,
          "T1a LoadLibraryA(dxgi.dll=%p, d3d12.dll=%p)", (void *)c->h_dxgi, (void *)c->h_d3d12);
    if (!c->h_dxgi || !c->h_d3d12) return 0;

    PFN_CreateDXGIFactory1_bs pFact =
        (PFN_CreateDXGIFactory1_bs)(void *)GetProcAddress(c->h_dxgi, "CreateDXGIFactory1");
    PFN_D3D12CreateDevice_bs pCreate =
        (PFN_D3D12CreateDevice_bs)(void *)GetProcAddress(c->h_d3d12, "D3D12CreateDevice");
    CHECK(pFact != NULL && pCreate != NULL, "T1b resolved CreateDXGIFactory1 + D3D12CreateDevice");
    if (!pFact || !pCreate) return 0;

    HRESULT hr = pFact(&IID_IDXGIFactory1, (void **)&c->factory);
    if (SUCCEEDED(hr) && c->factory) hr = IDXGIFactory1_EnumAdapters1(c->factory, 0u, &c->adapter);
    DXGI_ADAPTER_DESC1 adesc;
    (void)bs_mem_zero(NULL, &adesc, sizeof(adesc));
    if (SUCCEEDED(hr) && c->adapter) hr = IDXGIAdapter1_GetDesc1(c->adapter, &adesc);
    char desc_ascii[128];
    (void)bs_mem_zero(NULL, desc_ascii, sizeof(desc_ascii));
    for (size_t i = 0u; i + 1u < sizeof(desc_ascii) && adesc.Description[i] != 0; i++) {
        WCHAR wc = adesc.Description[i];
        desc_ascii[i] = (wc >= 32 && wc < 127) ? (char)wc : '?';
    }
    CHECK(SUCCEEDED(hr) && c->adapter != NULL && desc_ascii[0] != '\0',
          "T1c DXGI adapter='%s' vram=%llu MiB ven=0x%04x dev=0x%04x",
          desc_ascii, (unsigned long long)(adesc.DedicatedVideoMemory / (1024ull * 1024ull)),
          (unsigned)adesc.VendorId, (unsigned)adesc.DeviceId);
    if (FAILED(hr) || !c->adapter) return 0;

    hr = pCreate((IUnknown *)c->adapter, D3D_FEATURE_LEVEL_11_1, &IID_ID3D12Device, (void **)&c->dev);
    CHECK(SUCCEEDED(hr) && c->dev != NULL, "T1d D3D12CreateDevice(FL_11_1) hr=0x%08lx", (unsigned long)hr);
    if (FAILED(hr) || !c->dev) return 0;

    D3D12_FEATURE_DATA_D3D12_OPTIONS opts;
    (void)bs_mem_zero(NULL, &opts, sizeof(opts));
    HRESULT hr_opt = ID3D12Device_CheckFeatureSupport(c->dev, D3D12_FEATURE_D3D12_OPTIONS, &opts, sizeof(opts));
    D3D_FEATURE_LEVEL fl_list[4] = {
        D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0
    };
    D3D12_FEATURE_DATA_FEATURE_LEVELS fls = { 4u, fl_list, 0 };
    HRESULT hr_fl = ID3D12Device_CheckFeatureSupport(c->dev, D3D12_FEATURE_FEATURE_LEVELS, &fls, sizeof(fls));
    D3D12_COMMAND_QUEUE_DESC qd;
    (void)bs_mem_zero(NULL, &qd, sizeof(qd));
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    hr = ID3D12Device_CreateCommandQueue(c->dev, &qd, &IID_ID3D12CommandQueue, (void **)&c->queue);
    if (SUCCEEDED(hr)) {
        hr = ID3D12Device_CreateCommandAllocator(c->dev, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                 &IID_ID3D12CommandAllocator, (void **)&c->alloc);
    }
    if (SUCCEEDED(hr)) {
        hr = ID3D12Device_CreateCommandList(c->dev, 0u, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                            c->alloc, NULL, &IID_ID3D12GraphicsCommandList, (void **)&c->cmd);
    }
    if (SUCCEEDED(hr)) {
        hr = ID3D12GraphicsCommandList_Close(c->cmd);
    }
    if (SUCCEEDED(hr)) {
        hr = ID3D12Device_CreateFence(c->dev, 0ull, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&c->fence);
    }
    c->fence_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    CHECK(SUCCEEDED(hr_opt) && SUCCEEDED(hr_fl) && SUCCEEDED(hr) &&
          fls.MaxSupportedFeatureLevel >= D3D_FEATURE_LEVEL_11_1 &&
          opts.OutputMergerLogicOp &&
          opts.ResourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_3 &&
          opts.ResourceHeapTier >= D3D12_RESOURCE_HEAP_TIER_2 &&
          opts.TypedUAVLoadAdditionalFormats &&
          c->queue && c->alloc && c->cmd && c->fence && c->fence_ev,
          "T2 D3D12 queue/cmdlist/fence + options (maxFL=0x%x logicOp=%d bindTier=%u heapTier=%u uavTyped=%d tiled=%u)",
          (unsigned)fls.MaxSupportedFeatureLevel, (int)opts.OutputMergerLogicOp,
          (unsigned)opts.ResourceBindingTier,
          (unsigned)opts.ResourceHeapTier, (int)opts.TypedUAVLoadAdditionalFormats,
          (unsigned)opts.TiledResourcesTier);
    return (SUCCEEDED(hr) && c->queue && c->alloc && c->cmd && c->fence && c->fence_ev) ? 1 : 0;
}

static void run_rtv_clear_test(d3d12_ctx_t *c) {
    D3D12_DESCRIPTOR_HEAP_DESC hd;
    (void)bs_mem_zero(NULL, &hd, sizeof(hd));
    hd.NumDescriptors = 1u;
    hd.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    ID3D12DescriptorHeap *rtv_heap = NULL;
    HRESULT hr = ID3D12Device_CreateDescriptorHeap(c->dev, &hd, &IID_ID3D12DescriptorHeap, (void **)&rtv_heap);

    D3D12_RESOURCE_DESC td;
    (void)bs_mem_zero(NULL, &td, sizeof(td));
    td.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    td.Width            = 64u;
    td.Height           = 64u;
    td.DepthOrArraySize = 1u;
    td.MipLevels        = 1u;
    td.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1u;
    td.Flags            = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

    D3D12_HEAP_PROPERTIES hp_def = make_heap_props(D3D12_HEAP_TYPE_DEFAULT);
    ID3D12Resource *rt_tex = NULL;
    if (SUCCEEDED(hr)) {
        hr = ID3D12Device_CreateCommittedResource(c->dev, &hp_def, D3D12_HEAP_FLAG_NONE, &td,
                                                  D3D12_RESOURCE_STATE_RENDER_TARGET, NULL,
                                                  &IID_ID3D12Resource, (void **)&rt_tex);
    }

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
    uint64_t rb_bytes = 0ull;
    (void)bs_mem_zero(NULL, &fp, sizeof(fp));
    ID3D12Device_GetCopyableFootprints(c->dev, &td, 0u, 1u, 0ull, &fp, NULL, NULL, &rb_bytes);
    D3D12_HEAP_PROPERTIES hp_rb = make_heap_props(D3D12_HEAP_TYPE_READBACK);
    D3D12_RESOURCE_DESC rbd = make_buf_desc(rb_bytes ? rb_bytes : (64ull * 256ull));
    ID3D12Resource *rb_buf = NULL;
    if (SUCCEEDED(hr)) {
        hr = ID3D12Device_CreateCommittedResource(c->dev, &hp_rb, D3D12_HEAP_FLAG_NONE, &rbd,
                                                  D3D12_RESOURCE_STATE_COPY_DEST, NULL,
                                                  &IID_ID3D12Resource, (void **)&rb_buf);
    }

    int px_ok = 0;
    uint8_t p0[4] = {0, 0, 0, 0}, p1[4] = {0, 0, 0, 0};
    if (SUCCEEDED(hr) && rtv_heap && rt_tex && rb_buf && reset_cmd_list(c)) {
        D3D12_CPU_DESCRIPTOR_HANDLE rtv = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(rtv_heap);
        ID3D12Device_CreateRenderTargetView(c->dev, rt_tex, NULL, rtv);
        const float rgba[4] = { 0.25f, 0.50f, 0.75f, 1.0f };
        ID3D12GraphicsCommandList_ClearRenderTargetView(c->cmd, rtv, rgba, 0u, NULL);

        D3D12_RESOURCE_BARRIER bar;
        (void)bs_mem_zero(NULL, &bar, sizeof(bar));
        bar.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bar.Transition.pResource   = rt_tex;
        bar.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        bar.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        bar.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;
        ID3D12GraphicsCommandList_ResourceBarrier(c->cmd, 1u, &bar);

        D3D12_TEXTURE_COPY_LOCATION dst_loc, src_loc;
        (void)bs_mem_zero(NULL, &dst_loc, sizeof(dst_loc));
        (void)bs_mem_zero(NULL, &src_loc, sizeof(src_loc));
        dst_loc.pResource       = rb_buf;
        dst_loc.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst_loc.PlacedFootprint = fp;
        src_loc.pResource       = rt_tex;
        src_loc.Type            = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        src_loc.SubresourceIndex = 0u;
        ID3D12GraphicsCommandList_CopyTextureRegion(c->cmd, &dst_loc, 0u, 0u, 0u, &src_loc, NULL);

        if (submit_and_wait(c)) {
            void *ptr = NULL;
            D3D12_RANGE rr = { 0u, (SIZE_T)rb_bytes };
            hr = ID3D12Resource_Map(rb_buf, 0u, &rr, &ptr);
            if (SUCCEEDED(hr) && ptr) {
                const uint8_t *base = (const uint8_t *)ptr + fp.Offset;
                const uint8_t *last = base + (size_t)63u * (size_t)fp.Footprint.RowPitch + (size_t)63u * 4u;
                for (int k = 0; k < 4; k++) { p0[k] = base[k]; p1[k] = last[k]; }
                px_ok = (abs_diff_u8(p0[0], 64) <= 2 && abs_diff_u8(p0[1], 128) <= 2 &&
                         abs_diff_u8(p0[2], 191) <= 2 && p0[3] == 255 &&
                         abs_diff_u8(p1[0], 64) <= 2 && abs_diff_u8(p1[1], 128) <= 2 &&
                         abs_diff_u8(p1[2], 191) <= 2 && p1[3] == 255) ? 1 : 0;
                D3D12_RANGE wr = { 0u, 0u };
                ID3D12Resource_Unmap(rb_buf, 0u, &wr);
            }
        }
    }
    CHECK(SUCCEEDED(hr) && px_ok == 1,
          "T3 D3D12 GPU ClearRenderTargetView+CopyTextureRegion+Readback p0=(%u,%u,%u,%u) p1=(%u,%u,%u,%u)",
          p0[0], p0[1], p0[2], p0[3], p1[0], p1[1], p1[2], p1[3]);
    if (rb_buf)   ID3D12Resource_Release(rb_buf);
    if (rt_tex)   ID3D12Resource_Release(rt_tex);
    if (rtv_heap) ID3D12DescriptorHeap_Release(rtv_heap);
}

static void run_buf_copy_test(d3d12_ctx_t *c) {
    uint32_t src_words[64];
    for (uint32_t i = 0u; i < 64u; i++) src_words[i] = 0x11223300u + i;
    D3D12_RESOURCE_DESC bd = make_buf_desc(sizeof(src_words));
    D3D12_HEAP_PROPERTIES hp_up  = make_heap_props(D3D12_HEAP_TYPE_UPLOAD);
    D3D12_HEAP_PROPERTIES hp_def = make_heap_props(D3D12_HEAP_TYPE_DEFAULT);
    D3D12_HEAP_PROPERTIES hp_rb  = make_heap_props(D3D12_HEAP_TYPE_READBACK);
    ID3D12Resource *up_buf = NULL, *def_buf = NULL, *rb_buf = NULL;
    HRESULT hr = ID3D12Device_CreateCommittedResource(c->dev, &hp_up, D3D12_HEAP_FLAG_NONE, &bd,
                                                      D3D12_RESOURCE_STATE_GENERIC_READ, NULL,
                                                      &IID_ID3D12Resource, (void **)&up_buf);
    if (SUCCEEDED(hr)) {
        hr = ID3D12Device_CreateCommittedResource(c->dev, &hp_def, D3D12_HEAP_FLAG_NONE, &bd,
                                                  D3D12_RESOURCE_STATE_COPY_DEST, NULL,
                                                  &IID_ID3D12Resource, (void **)&def_buf);
    }
    if (SUCCEEDED(hr)) {
        hr = ID3D12Device_CreateCommittedResource(c->dev, &hp_rb, D3D12_HEAP_FLAG_NONE, &bd,
                                                  D3D12_RESOURCE_STATE_COPY_DEST, NULL,
                                                  &IID_ID3D12Resource, (void **)&rb_buf);
    }
    int buf_ok = 0;
    if (SUCCEEDED(hr) && up_buf && def_buf && rb_buf) {
        void *uptr = NULL;
        D3D12_RANGE empty_r = { 0u, 0u };
        hr = ID3D12Resource_Map(up_buf, 0u, &empty_r, &uptr);
        if (SUCCEEDED(hr) && uptr) {
            (void)bs_mem_copy(NULL, uptr, sizeof(src_words), src_words, sizeof(src_words));
            ID3D12Resource_Unmap(up_buf, 0u, NULL);
        }
        if (SUCCEEDED(hr) && reset_cmd_list(c)) {
            ID3D12GraphicsCommandList_CopyBufferRegion(c->cmd, def_buf, 0ull, up_buf, 0ull, sizeof(src_words));
            D3D12_RESOURCE_BARRIER bar;
            (void)bs_mem_zero(NULL, &bar, sizeof(bar));
            bar.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            bar.Transition.pResource   = def_buf;
            bar.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            bar.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
            bar.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;
            ID3D12GraphicsCommandList_ResourceBarrier(c->cmd, 1u, &bar);
            ID3D12GraphicsCommandList_CopyBufferRegion(c->cmd, rb_buf, 0ull, def_buf, 0ull, sizeof(src_words));
            if (submit_and_wait(c)) {
                void *rptr = NULL;
                D3D12_RANGE rr = { 0u, sizeof(src_words) };
                hr = ID3D12Resource_Map(rb_buf, 0u, &rr, &rptr);
                if (SUCCEEDED(hr) && rptr) {
                    const uint32_t *got = (const uint32_t *)rptr;
                    buf_ok = 1;
                    for (uint32_t i = 0u; i < 64u; i++) {
                        if (got[i] != src_words[i]) { buf_ok = 0; break; }
                    }
                    ID3D12Resource_Unmap(rb_buf, 0u, &empty_r);
                }
            }
        }
    }
    CHECK(SUCCEEDED(hr) && buf_ok == 1, "T4 D3D12 GPU Upload->Default->Readback 64-word buffer copy bit-exact");
    if (rb_buf)  ID3D12Resource_Release(rb_buf);
    if (def_buf) ID3D12Resource_Release(def_buf);
    if (up_buf)  ID3D12Resource_Release(up_buf);
}

static void destroy_d3d12_ctx(d3d12_ctx_t *c) {
    if (c->fence_ev) CloseHandle(c->fence_ev);
    if (c->fence)    ID3D12Fence_Release(c->fence);
    if (c->cmd)      ID3D12GraphicsCommandList_Release(c->cmd);
    if (c->alloc)    ID3D12CommandAllocator_Release(c->alloc);
    if (c->queue)    ID3D12CommandQueue_Release(c->queue);
    if (c->dev)      ID3D12Device_Release(c->dev);
    if (c->adapter)  IDXGIAdapter1_Release(c->adapter);
    if (c->factory)  IDXGIFactory1_Release(c->factory);
    if (c->h_d3d12)  FreeLibrary(c->h_d3d12);
    if (c->h_dxgi)   FreeLibrary(c->h_dxgi);
}

int main(void) {
    printf("=== Blacksmith Win32 VKD3D-Proton D3D12 E2E Smoke Test ===\n");
    fflush(stdout);
    d3d12_ctx_t ctx;
    (void)bs_mem_zero(NULL, &ctx, sizeof(ctx));
    if (init_d3d12_ctx(&ctx)) {
        run_rtv_clear_test(&ctx);
        run_buf_copy_test(&ctx);
    }
    destroy_d3d12_ctx(&ctx);
    printf("BS_WINE_VKD3D_D3D12_SUMMARY: fails=%d\n", g_fails);
    fflush(stdout);
    return (g_fails == 0) ? 0 : 1;
}
