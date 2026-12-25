/*
 * Blacksmith/wine/vk_icd/bs_vk_wsi_darwin.c
 * Native macOS Khronos ICD implementation of bs_vk_wsi.h.
 * Bridges external CAMetalLayer handles through Shopkeep Ingress into Core Display,
 * filters Win32-only extensions, and maintains ZERO mutable globals.
 */
#include "bs_vk_wsi.h"
#include "bs_abi_ingress_wire.h"
#include "bs_bellows_mem_ops.h"

#include <stddef.h>
#include <string.h>

struct bs_vk_wsi {
    bs_vk_client_t *cli;
    void           *metal_layer;
};

bs_vk_wsi_t *bs_vk_wsi_create(bs_vk_client_t *cli, int force_headless) {
    (void)force_headless;
    if (!cli) return NULL;
    bs_vk_wsi_t *wsi = (bs_vk_wsi_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*wsi));
    if (!wsi) return NULL;
    wsi->cli = cli;
    return wsi;
}

void bs_vk_wsi_destroy(bs_vk_wsi_t *wsi) {
    if (!wsi) return;
    if (wsi->metal_layer && wsi->cli) {
        (void)bs_vk_client_disp_attach_layer(wsi->cli, 0ull, 0u,
                                             BS_INGRESS_DISP_LAYER_FLAG_DETACH, NULL, NULL);
        wsi->metal_layer = NULL;
    }
    bs_mem_host_free(NULL, wsi);
}

void bs_vk_wsi_mark_stopped(bs_vk_wsi_t *wsi) {
    (void)wsi;
}

void bs_vk_wsi_stop_input(bs_vk_wsi_t *wsi) {
    (void)wsi;
}

void bs_vk_wsi_on_swapchain(bs_vk_wsi_t *wsi, uint32_t width, uint32_t height) {
    (void)wsi;
    (void)width;
    (void)height;
}

void bs_vk_wsi_on_present(bs_vk_wsi_t *wsi) {
    (void)wsi;
}

void bs_vk_wsi_attach_native_window(bs_vk_wsi_t *wsi, void *native_handle) {
    if (!wsi || !wsi->cli) return;
    if (native_handle) {
        if (bs_vk_client_disp_attach_layer(wsi->cli, (uint64_t)(uintptr_t)native_handle,
                                           0u, 0u, NULL, NULL) == BS_VK_CLI_OK) {
            wsi->metal_layer = native_handle;
        }
    } else if (wsi->metal_layer) {
        (void)bs_vk_client_disp_attach_layer(wsi->cli, 0ull, 0u,
                                             BS_INGRESS_DISP_LAYER_FLAG_DETACH, NULL, NULL);
        wsi->metal_layer = NULL;
    }
}

void bs_vk_wsi_nudge(bs_vk_wsi_t *wsi) {
    (void)wsi;
}

int bs_vk_wsi_query_extent(bs_vk_wsi_t *wsi, uint32_t *out_w, uint32_t *out_h) {
    if (!wsi || !wsi->cli || !wsi->metal_layer || !out_w || !out_h) return 0;
    uint32_t w = 0u, h = 0u;
    if (bs_vk_client_disp_attach_layer(wsi->cli, 0ull, 0u, 0u, &w, &h) != BS_VK_CLI_OK) {
        return 0;
    }
    if (w == 0u || h == 0u) return 0;
    *out_w = w;
    *out_h = h;
    return 1;
}

void *bs_vk_wsi_acquire_inst(bs_vk_wsi_create_inst_fn create_fn,
                             bs_vk_wsi_destroy_inst_fn destroy_fn,
                             bs_vk_wsi_detach_inst_fn detach_fn) {
    (void)destroy_fn;
    (void)detach_fn;
    return create_fn ? create_fn() : NULL;
}

int bs_vk_wsi_release_inst(void *inst, int keep_host) {
    (void)inst;
    (void)keep_host;
    return BS_VK_WSI_RELEASE_DESTROY;
}

void *bs_vk_wsi_ensure_probe_inst(bs_vk_wsi_create_inst_fn create_fn,
                                  bs_vk_wsi_destroy_inst_fn destroy_fn,
                                  bs_vk_wsi_detach_inst_fn detach_fn) {
    (void)create_fn;
    (void)destroy_fn;
    (void)detach_fn;
    return NULL;
}

void *bs_vk_wsi_get_shared_inst(void) {
    return NULL;
}

int bs_vk_wsi_default_headless(void) {
    return 1;
}

void bs_vk_wsi_pin_module(const void *symbol_addr) {
    (void)symbol_addr;
}

int bs_vk_wsi_allow_inst_ext(const char *ext_name) {
    if (!ext_name) return 0;
    if (strcmp(ext_name, "VK_KHR_win32_surface") == 0) return 0;
    if (strcmp(ext_name, "VK_EXT_metal_surface") == 0) return 2;
    return 1;
}

uint32_t bs_vk_wsi_platform_inst_exts(const char **out_names, uint32_t *out_vers, uint32_t cap) {
    if (out_names && out_vers && cap >= 1u) {
        out_names[0] = "VK_EXT_metal_surface";
        out_vers[0]  = 1u;
        return 1u;
    }
    return 0u;
}

int bs_vk_wsi_allow_dev_ext(const char *ext_name) {
    if (!ext_name) return 0;
    if (strcmp(ext_name, "VK_KHR_external_memory_win32") == 0) return 0;
    return 1;
}

int bs_vk_wsi_extmem_supported(void) {
    return 0;
}

void bs_vk_wsi_parse_win32_mem_pnext(const void *pNext, bs_vk_wsi_win32_mem_pnext_t *out) {
    (void)pNext;
    if (out) {
        out->import_type     = 0u;
        out->export_access   = 0u;
        out->import_handle   = 0ull;
        out->import_name     = NULL;
        out->export_name     = NULL;
        out->export_sec_attr = NULL;
    }
}

bs_vk_wsi_extmem_t *bs_vk_wsi_extmem_create(void) { return NULL; }
void bs_vk_wsi_extmem_destroy(bs_vk_wsi_extmem_t *em) { (void)em; }
int bs_vk_wsi_extmem_alloc(bs_vk_wsi_extmem_t *em, uint64_t byte_size, int is_nt,
                           const void *sec_attr, uint32_t access, const uint16_t *name,
                           uint32_t *out_res, uint32_t *out_kmt, uint64_t *out_nt) {
    (void)em; (void)byte_size; (void)is_nt; (void)sec_attr; (void)access; (void)name;
    if (out_res) *out_res = 0u;
    if (out_kmt) *out_kmt = 0u;
    if (out_nt)  *out_nt  = 0ull;
    return 0;
}
int bs_vk_wsi_extmem_dup_nt(uint64_t nt_handle, const void *sec_attr, uint32_t access, uint64_t *out_dup) {
    (void)nt_handle; (void)sec_attr; (void)access;
    if (out_dup) *out_dup = 0ull;
    return 0;
}
int bs_vk_wsi_extmem_same_nt(uint64_t a, uint64_t b) { (void)a; (void)b; return 0; }
void bs_vk_wsi_extmem_close_nt(uint64_t nt_handle) { (void)nt_handle; }
void bs_vk_wsi_extmem_free(bs_vk_wsi_extmem_t *em, uint32_t res_handle) { (void)em; (void)res_handle; }

bs_vk_pfn_t bs_vk_fe_platform_lookup_inst_proc(const char *name) {
    (void)name;
    return NULL;
}

bs_vk_pfn_t bs_vk_fe_platform_lookup_phys_dev_proc(const char *name) {
    (void)name;
    return NULL;
}

bs_vk_pfn_t bs_vk_fe_platform_lookup_dev_proc(const char *name, const char **out_req_ext) {
    (void)name;
    if (out_req_ext) *out_req_ext = NULL;
    return NULL;
}

void bs_vk_wsi_trace_init_once(void) {}

int bs_vk_wsi_diag_enabled(void) {
    return 0;
}

void bs_vk_wsi_tracef(const char *fmt, ...) {
    (void)fmt;
}

void bs_vk_wsi_diagf(const char *fmt, ...) {
    (void)fmt;
}
