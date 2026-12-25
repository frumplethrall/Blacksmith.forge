/*
 * Blacksmith/wine/vk_pe/bs_vk_wsi.h
 * Sealed Pure-C11 WSI, platform instance lifecycle, and logging boundary
 * for the shared Blacksmith Vulkan 1.4 frontend.
 *
 * ZERO <windows.h>, ZERO static inline functions, opaque bs_vk_wsi_t.
 * Implemented by bs_vk_wsi_win32.c (Wine PE) and bs_vk_wsi_darwin.c (macOS ICD).
 */
#ifndef BS_VK_WSI_H
#define BS_VK_WSI_H

#include "bs_vk_ingress_client.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bs_vk_wsi bs_vk_wsi_t;

typedef void *(*bs_vk_wsi_create_inst_fn)(void);
typedef void  (*bs_vk_wsi_destroy_inst_fn)(void *inst);
typedef int   (*bs_vk_wsi_detach_inst_fn)(void *inst, int process_exit);

#define BS_VK_WSI_RELEASE_KEEP    0
#define BS_VK_WSI_RELEASE_DESTROY 1
#define BS_VK_WSI_RELEASE_IDLE    2

/* Per-instance opaque WSI/display controller */
bs_vk_wsi_t *bs_vk_wsi_create(bs_vk_client_t *cli, int force_headless);
void         bs_vk_wsi_destroy(bs_vk_wsi_t *wsi);
void         bs_vk_wsi_mark_stopped(bs_vk_wsi_t *wsi);
void         bs_vk_wsi_stop_input(bs_vk_wsi_t *wsi);
void         bs_vk_wsi_on_swapchain(bs_vk_wsi_t *wsi, uint32_t width, uint32_t height);
void         bs_vk_wsi_on_present(bs_vk_wsi_t *wsi);
void         bs_vk_wsi_attach_native_window(bs_vk_wsi_t *wsi, void *native_handle);
void         bs_vk_wsi_nudge(bs_vk_wsi_t *wsi);
int          bs_vk_wsi_query_extent(bs_vk_wsi_t *wsi, uint32_t *out_w, uint32_t *out_h);

/* Platform instance lifecycle (Win32 process-shared singleton vs Darwin isolated instances) */
void        *bs_vk_wsi_acquire_inst(bs_vk_wsi_create_inst_fn create_fn,
                                    bs_vk_wsi_destroy_inst_fn destroy_fn,
                                    bs_vk_wsi_detach_inst_fn detach_fn);
int          bs_vk_wsi_release_inst(void *inst, int keep_host);
void        *bs_vk_wsi_ensure_probe_inst(bs_vk_wsi_create_inst_fn create_fn,
                                         bs_vk_wsi_destroy_inst_fn destroy_fn,
                                         bs_vk_wsi_detach_inst_fn detach_fn);
void        *bs_vk_wsi_get_shared_inst(void);

/* Platform helpers */
int          bs_vk_wsi_default_headless(void);
void         bs_vk_wsi_pin_module(const void *symbol_addr);
int          bs_vk_wsi_allow_inst_ext(const char *ext_name);
uint32_t     bs_vk_wsi_platform_inst_exts(const char **out_names, uint32_t *out_vers, uint32_t cap);
int          bs_vk_wsi_allow_dev_ext(const char *ext_name);
int          bs_vk_wsi_extmem_supported(void);

/* Platform external-memory handle bridge (Win32 D3DKMT vs Darwin no-op) */
typedef struct bs_vk_wsi_extmem bs_vk_wsi_extmem_t;
typedef struct bs_vk_wsi_win32_mem_pnext {
    uint32_t        import_type;
    uint32_t        export_access;
    uint64_t        import_handle;
    const uint16_t *import_name;
    const uint16_t *export_name;
    const void     *export_sec_attr;
} bs_vk_wsi_win32_mem_pnext_t;

void                bs_vk_wsi_parse_win32_mem_pnext(const void *pNext,
                                                    bs_vk_wsi_win32_mem_pnext_t *out);
bs_vk_wsi_extmem_t *bs_vk_wsi_extmem_create(void);
void                bs_vk_wsi_extmem_destroy(bs_vk_wsi_extmem_t *em);
int                 bs_vk_wsi_extmem_alloc(bs_vk_wsi_extmem_t *em, uint64_t byte_size, int is_nt,
                                           const void *sec_attr, uint32_t access,
                                           const uint16_t *name, uint32_t *out_res,
                                           uint32_t *out_kmt, uint64_t *out_nt);
int                 bs_vk_wsi_extmem_dup_nt(uint64_t nt_handle, const void *sec_attr,
                                            uint32_t access, uint64_t *out_dup);
int                 bs_vk_wsi_extmem_same_nt(uint64_t a, uint64_t b);
void                bs_vk_wsi_extmem_close_nt(uint64_t nt_handle);
void                bs_vk_wsi_extmem_free(bs_vk_wsi_extmem_t *em, uint32_t res_handle);

/* Platform trace/diagnostic logging */
void         bs_vk_wsi_trace_init_once(void);
int          bs_vk_wsi_diag_enabled(void);
void         bs_vk_wsi_tracef(const char *fmt, ...);
void         bs_vk_wsi_diagf(const char *fmt, ...);

#ifdef __cplusplus
}
#endif

#endif /* BS_VK_WSI_H */
