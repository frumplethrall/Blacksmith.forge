/*
 * Blacksmith/wine/vk_pe/bs_vk_transport_win32.c
 * Win32 PE transport backend for bs_vk_ingress_client (loads bs_forge_ingress.dll).
 * ZERO mutable globals.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "bs_vk_ingress_client.h"
#include "bs_vk_os.h"
#include "bs_shopkeep_ingress.h"
#include "bs_wine_abi.h"
#include "bs_bellows_mem_ops.h"

#include <stdlib.h>
#include <string.h>

typedef int  (*pfn_bs_c2_start_t)(const bs_wine_start_args_t *args);
typedef int  (*pfn_bs_c2_dispatch_t)(uint32_t op, void *args);
typedef void (*pfn_bs_c2_stop_t)(void);

typedef struct bs_vk_win32_transport {
    HMODULE              h_bridge;
    pfn_bs_c2_start_t    p_start;
    pfn_bs_c2_dispatch_t p_dispatch;
    pfn_bs_c2_stop_t     p_stop;
    void                *ext_uma;
    uint64_t             ext_uma_bytes;
} bs_vk_win32_transport_t;

/* Attach guest-VA UMA pool if wineblacksmith.so lazily pre-started the runtime with uma=0.
 * Returns 1 on success (clearing *io_uma if an existing pool was already active), 0 on error. */
static int win32_attach_guest_uma(pfn_bs_c2_dispatch_t p_dispatch,
                                  void **io_uma, uint64_t *io_uma_bytes) {
    if (!io_uma || !*io_uma || !io_uma_bytes || *io_uma_bytes == 0ull) return 1;
    bs_ingress_uma_info_t ui;
    (void)bs_mem_zero(NULL, &ui, sizeof(ui));
    if (p_dispatch(BS_INGRESS_OP_CORE_GET_UMA, &ui) == BS_INGRESS_OK && ui.out_base_ptr != 0ull) {
        if (ui.out_base_ptr != (uint64_t)(uintptr_t)(*io_uma)) {
            bs_mem_host_vm_free(NULL, *io_uma, *io_uma_bytes);
            *io_uma       = NULL;
            *io_uma_bytes = 0ull;
        }
        return 1;
    }
    ui.out_base_ptr  = (uint64_t)(uintptr_t)(*io_uma);
    ui.out_byte_size = (uint32_t)(*io_uma_bytes);
    return (p_dispatch(BS_INGRESS_OP_CORE_SET_UMA, &ui) == BS_INGRESS_OK) ? 1 : 0;
}

static void *win32_transport_open(const bs_vk_client_cfg_t *cfg, uint32_t uma_bytes) {
    if (!cfg) return NULL;
    HMODULE hm = LoadLibraryA("bs_forge_ingress.dll");
    if (!hm) return NULL;
    pfn_bs_c2_start_t    p_start    = (pfn_bs_c2_start_t)(void *)GetProcAddress(hm, "bs_c2_start");
    pfn_bs_c2_dispatch_t p_dispatch = (pfn_bs_c2_dispatch_t)(void *)GetProcAddress(hm, "bs_c2_dispatch");
    pfn_bs_c2_stop_t     p_stop     = (pfn_bs_c2_stop_t)(void *)GetProcAddress(hm, "bs_c2_stop");
    if (!p_start || !p_dispatch || !p_stop) {
        FreeLibrary(hm);
        return NULL;
    }

    void    *ext_uma       = NULL;
    uint64_t ext_uma_bytes = 0ull;
    if (bs_vk_os_needs_guest_uma_backing() && uma_bytes > 0u) {
        ext_uma = bs_mem_host_vm_alloc(NULL, (uint64_t)uma_bytes, &ext_uma_bytes);
        if (!ext_uma) {
            FreeLibrary(hm);
            return NULL;
        }
    }

    bs_wine_start_args_t sa;
    (void)bs_mem_zero(NULL, &sa, sizeof(sa));
    sa.abi_version      = BS_INGRESS_ABI_VERSION;
    sa.windowed         = cfg->windowed ? 1u : 0u;
    sa.width            = cfg->width;
    sa.height           = cfg->height;
    sa.disable_vsync    = cfg->disable_vsync ? 1u : 0u;
    sa.async_workers    = cfg->async_workers;
    sa.enable_profile   = cfg->enable_profile ? 1u : 0u;
    sa.uma_pool_bytes   = ext_uma ? (uint32_t)ext_uma_bytes : uma_bytes;
    sa.external_uma_ptr = (uint64_t)(uintptr_t)ext_uma;
    if (cfg->window_title)       strncpy(sa.window_title,       cfg->window_title,       sizeof(sa.window_title) - 1u);
    if (cfg->display_state_path) strncpy(sa.display_state_path, cfg->display_state_path, sizeof(sa.display_state_path) - 1u);
    if (cfg->pso_cache_path)     strncpy(sa.pso_cache_path,     cfg->pso_cache_path,     sizeof(sa.pso_cache_path) - 1u);

    if (p_start(&sa) != 0) {
        if (ext_uma) bs_mem_host_vm_free(NULL, ext_uma, ext_uma_bytes);
        FreeLibrary(hm);
        return NULL;
    }
    if (!win32_attach_guest_uma(p_dispatch, &ext_uma, &ext_uma_bytes)) {
        p_stop();
        if (ext_uma) bs_mem_host_vm_free(NULL, ext_uma, ext_uma_bytes);
        FreeLibrary(hm);
        return NULL;
    }

    bs_vk_win32_transport_t *t = (bs_vk_win32_transport_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*t));
    if (!t) {
        if (ext_uma) {
            bs_ingress_uma_info_t detach = { 0ull, 0u, 0u };
            (void)p_dispatch(BS_INGRESS_OP_CORE_SET_UMA, &detach);
        }
        p_stop();
        if (ext_uma) bs_mem_host_vm_free(NULL, ext_uma, ext_uma_bytes);
        FreeLibrary(hm);
        return NULL;
    }
    t->h_bridge      = hm;
    t->p_start       = p_start;
    t->p_dispatch    = p_dispatch;
    t->p_stop        = p_stop;
    t->ext_uma       = ext_uma;
    t->ext_uma_bytes = ext_uma_bytes;
    return t;
}

static int win32_transport_dispatch(void *ctx, uint32_t op, void *args) {
    bs_vk_win32_transport_t *t = (bs_vk_win32_transport_t *)ctx;
    if (!t || !t->p_dispatch) return BS_INGRESS_ERR_INVALID;
    return t->p_dispatch(op, args);
}

static void win32_transport_close(void *ctx) {
    bs_vk_win32_transport_t *t = (bs_vk_win32_transport_t *)ctx;
    if (!t) return;
    if (t->ext_uma && t->p_dispatch) {
        bs_ingress_uma_info_t detach = { 0ull, 0u, 0u };
        (void)t->p_dispatch(BS_INGRESS_OP_CORE_SET_UMA, &detach);
    }
    if (t->p_stop) t->p_stop();
    if (t->ext_uma) {
        bs_mem_host_vm_free(NULL, t->ext_uma, t->ext_uma_bytes);
        t->ext_uma       = NULL;
        t->ext_uma_bytes = 0ull;
    }
    if (t->h_bridge) FreeLibrary(t->h_bridge);
    bs_mem_host_free(NULL, t);
}

static void win32_transport_shutdown_for_exit(void *ctx) {
    bs_vk_win32_transport_t *t = (bs_vk_win32_transport_t *)ctx;
    if (!t) return;
    if (t->p_stop) t->p_stop();
    /* Loader-lock-safe process-exit stop: never call FreeLibrary inside DllMain. */
}

static const bs_vk_transport_ops_t k_win32_transport_ops = {
    win32_transport_open,
    win32_transport_dispatch,
    win32_transport_close,
    win32_transport_shutdown_for_exit
};

const bs_vk_transport_ops_t *bs_vk_transport_default_ops(void) {
    return &k_win32_transport_ops;
}
