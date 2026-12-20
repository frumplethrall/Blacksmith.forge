/*
 * Blacksmith/abi/bs_abi_patron_services.h
 * Pure-C23 shared Patron capability service vtable and POD shapes.
 *
 * ZERO functions, ZERO state, ZERO Metal, ZERO ObjC, ZERO Forge/Core/Patron includes.
 * Allows Shopkeep ingress, peer Patrons (e.g. dxvk/vkd3d -> vk.v1, spotify -> overlay.v1),
 * and SDK hosts/plugins to speak versioned capability service vtables without ever
 * depending on another Patron's source tree or linking static Patron archives.
 */
#ifndef BS_ABI_PATRON_SERVICES_H
#define BS_ABI_PATRON_SERVICES_H

#include "bs_abi_display_cmd_wire.h"
#include "bs_abi_display_metrics.h"
#include "bs_abi_gpu_wire.h"
#include "bs_abi_handles.h"
#include "bs_abi_ingress_wire.h"
#include "bs_abi_window_types.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct bs_core_cmd_enc;

/* ============================================================================
 * Display Service Contract ("display.v1", capability "driver.display")
 * ============================================================================ */
#define P_DISPLAY_PATRON_ID        30u
#define P_DISPLAY_SERVICE_NAME     "display.v1"

typedef void (*p_display_cmd_cb_t)(void *sink_ctx, const bs_display_cmd_t *cmd);

typedef struct p_display_service_v1 {
    uint32_t size;
    uint32_t abi_version;
    void    *ctx;

    void (*set_cmd_sink)(void *ctx, p_display_cmd_cb_t cb, void *sink_ctx);
    void (*on_surface)(void *ctx, uint32_t hwnd, uint32_t facts);
    void (*on_swapchain)(void *ctx, uint32_t width, uint32_t height);
    void (*on_present)(void *ctx, uint32_t sdl_relative);
    void (*flush)(void *ctx);
} p_display_service_v1_t;

/* ============================================================================
 * Win32 GDI Service Contract ("gdi.v1", capability "driver.gdi")
 * ============================================================================ */
#define P_GDI_PATRON_ID        40u
#define P_GDI_SERVICE_NAME     "gdi.v1"
#define P_GDI_MAX_SURFACES     64u

enum p_gdi_status {
    P_GDI_OK          =  0,
    P_GDI_ERR_INVALID = -50,
    P_GDI_ERR_FULL    = -51,
    P_GDI_ERR_NOENT   = -52,
    P_GDI_ERR_NOMEM   = -53,
    P_GDI_ERR_CORE    = -54,
};

typedef struct p_gdi_surface_info {
    uint32_t  surface_id;
    uint32_t  hwnd;
    uint32_t  width;
    uint32_t  height;
    bs_tex_id tex_id;
    uint64_t  flush_count;
} p_gdi_surface_info_t;

typedef void (*p_gdi_present_cb_t)(void *sink_ctx, uint32_t surface_id, uint32_t hwnd,
                                   uint32_t width, uint32_t height, uint32_t pitch,
                                   const void *bgra_pixels);

typedef struct p_gdi_service_v1 {
    uint32_t size;
    uint32_t abi_version;
    void    *ctx;

    void (*set_present_sink)(void *ctx, p_gdi_present_cb_t cb, void *sink_ctx);
    int  (*surface_create)(void *ctx, uint32_t hwnd, uint32_t width, uint32_t height,
                           uint32_t *out_surface_id);
    int  (*surface_resize)(void *ctx, uint32_t surface_id, uint32_t width, uint32_t height);
    int  (*surface_flush)(void *ctx, uint32_t surface_id, const p_gdi_flush_desc_t *desc,
                          const void *bgra_pixels, uint32_t byte_len);
    int  (*surface_blit)(void *ctx, uint32_t dst_id, uint32_t src_id,
                         const p_gdi_blit_desc_t *desc);
    int  (*surface_destroy)(void *ctx, uint32_t surface_id);
    int  (*surface_get_info)(void *ctx, uint32_t surface_id, p_gdi_surface_info_t *out_info);
} p_gdi_service_v1_t;

/* ============================================================================
 * Vulkan 1.4 Driver Service Contract ("vk.v1", capability "driver.vk")
 * ============================================================================ */
#define P_VK_PATRON_ID             20u
#define P_VK_SERVICE_NAME          "vk.v1"
#define P_VK_KHRONOS_BRIDGE_ABI_V1 1u

typedef void (*p_vk_proc_fn_t)(void);
typedef p_vk_proc_fn_t (*p_vk_get_instance_proc_addr_fn_t)(void *vk_instance, const char *name);

typedef struct p_vk_khronos_bridge_v1 {
    uint32_t size;
    uint32_t abi_version; /* P_VK_KHRONOS_BRIDGE_ABI_V1 */

    p_vk_get_instance_proc_addr_fn_t get_instance_proc_addr;

    int (*create_borrowed_instance)(void *bridge_ctx,
                                    const void *vk_create_info_or_null,
                                    void **out_vk_instance);
    int (*create_host_surface)(void *bridge_ctx,
                               void *vk_instance,
                               void **out_vk_surface);

    void *bridge_ctx;
} p_vk_khronos_bridge_v1_t;

typedef struct p_vk_rec_ctx p_vk_rec_ctx_t;

typedef struct p_vk_shader_stats {
    uint32_t compiled_ok;
    uint32_t rejected;
    uint32_t noop_fallbacks;
    uint32_t metal_compile_failed;
    uint32_t silent_drops;
    uint32_t last_reject_code;
    uint32_t last_reject_line;
    char     last_reject_reason[48];
    char     last_reject_detail[128];
    uint32_t gameplay_mode_active;
    uint32_t urgent_boosts;
} p_vk_shader_stats_t;

typedef struct p_vk_rg_stats {
    uint32_t tbdr_memoryless_tex;
    uint32_t tbdr_loads_elided;
    uint32_t tbdr_stores_elided;
    uint32_t nobar_passes;
    uint32_t nobar_comp_dispatches;
    uint32_t dcopy_blits;
    uint32_t st_clears_folded;
    uint32_t pad_;
    uint64_t passes_begun;
    uint64_t deferred_coalesced;
    uint64_t deferred_break_barrier;
} p_vk_rg_stats_t;

typedef struct p_vk_service_v1 {
    uint32_t size;
    uint32_t abi_version;
    void    *ctx;

    int   (*exec_op)(void *ctx, uint32_t vk_kind,
                     const void *in_body, uint32_t in_len,
                     void *out_reply, uint32_t out_cap, uint32_t *out_len);

    int   (*exec_cmdbuf)(void *ctx, struct bs_core_cmd_enc *enc_or_null,
                         const uint8_t *cmd_bytes, uint32_t byte_len);

    p_vk_rec_ctx_t *(*rec_ctx_create)(void *ctx);
    void             (*rec_ctx_destroy)(void *ctx, p_vk_rec_ctx_t *rec);
    int              (*exec_cmdbuf_parallel)(void *ctx, p_vk_rec_ctx_t *rec,
                                             const uint8_t *cmd_bytes, uint32_t byte_len);
    int              (*commit_parallel)(void *ctx, p_vk_rec_ctx_t *const *recs,
                                        uint32_t rec_count, uint64_t frame_n);

    void *(*map_buffer_uma)(void *ctx, uint32_t vbuf_id, uint64_t *out_byte_size);
    void *(*map_mem_uma)(void *ctx, uint32_t mem_id, uint64_t *out_byte_size);

    int   (*resolve_tex_slot)(void *ctx, uint32_t vtex_id, uint32_t *out_slot, uint32_t *out_gen);

    void  (*bind_display_metrics)(void *ctx, const bs_display_metrics_t *metrics);
    void  (*set_uma_pool)(void *ctx, const uint8_t *base, uint32_t byte_len);
    void  (*flush_compiles)(void *ctx);
    void  (*get_shader_stats)(void *ctx, p_vk_shader_stats_t *out_stats);
    bs_tex_id (*resolve_tex_id)(void *ctx, uint32_t vtex_id);
    void  (*get_rg_stats)(void *ctx, p_vk_rg_stats_t *out_stats);
    int   (*get_khronos_bridge)(void *ctx, p_vk_khronos_bridge_v1_t *out_bridge);
    void  (*set_khronos_factory)(void *ctx, const void *factory_v1_or_null);
} p_vk_service_v1_t;

/* ============================================================================
 * Overlay Service Contract ("overlay.v1", capability "feature.overlay")
 * ============================================================================ */
#define P_OVERLAY_PATRON_ID            90u
#define P_OVERLAY_SERVICE_NAME         "overlay.v1"
#define P_OVERLAY_ABI_V1               1u
#define P_OVERLAY_PLUGIN_ABI_V1        1u
#define P_OVERLAY_PLUGIN_EXPORT_SYMBOL "p_overlay_plugin_get_abi_v1"

#define P_OVL_MAX_SURFACES             14u
#define P_OVL_MAX_HIT_RECTS            32u
#define P_OVL_MAX_PLUGINS              8u

enum p_overlay_status {
    P_OVL_OK          =  0,
    P_OVL_ERR_INVALID = -60,
    P_OVL_ERR_FULL    = -61,
    P_OVL_ERR_NOENT   = -62,
    P_OVL_ERR_NOMEM   = -63,
    P_OVL_ERR_IO      = -64,
    P_OVL_ERR_STATE   = -65,
};

enum p_overlay_surface_kind {
    P_OVL_SURFACE_CPU_BGRA      = 0u,
    P_OVL_SURFACE_GPU_TEX       = 1u,
    P_OVL_SURFACE_IOSURFACE_EXT = 2u,
    P_OVL_SURFACE_METAL_LAYER   = 3u,
};

enum p_overlay_input_mode {
    P_OVL_INPUT_PASSTHROUGH = 0u,
    P_OVL_INPUT_HITTEST     = 1u,
    P_OVL_INPUT_MODAL       = 2u,
};

enum p_overlay_input_kind {
    P_OVL_INP_HOST    = 0u,
    P_OVL_INP_GAMEPAD = 1u,
};

typedef struct p_ovl_rect {
    float x;
    float y;
    float w;
    float h;
} p_ovl_rect_t;

typedef struct p_overlay_viewport {
    float    pic_x;
    float    pic_y;
    float    pic_w;
    float    pic_h;
    float    scale;
    uint32_t view_w;
    uint32_t view_h;
} p_overlay_viewport_t;

typedef struct p_overlay_create_desc {
    uint32_t    size;
    uint32_t    surface_kind; /* enum p_overlay_surface_kind */
    uint32_t    anchor;       /* enum bs_overlay_anchor */
    int32_t     z_order;
    uint32_t    width;
    uint32_t    height;
    uint32_t    pixel_format; /* 0 -> BS_CORE_FMT_BGRA8_UNORM */
    uint32_t    input_mode;   /* enum p_overlay_input_mode */
    float       opacity;      /* 0.0 -> default 1.0; clamped [0, 1] */
    const char *name;
} p_overlay_create_desc_t;

typedef struct p_overlay_frame_map {
    void    *pixels;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t buffer_idx;
} p_overlay_frame_map_t;

typedef struct p_overlay_gpu_tex {
    bs_tex_id tex_id;
    uint32_t  width;
    uint32_t  height;
    uint32_t  pixel_format;
} p_overlay_gpu_tex_t;

typedef struct p_overlay_input {
    uint32_t           kind;    /* enum p_overlay_input_kind */
    float              pic_x;
    float              pic_y;
    bs_input_event_t   input;   /* Valid when kind == P_OVL_INP_HOST */
    bs_gamepad_event_t gamepad; /* Valid when kind == P_OVL_INP_GAMEPAD */
} p_overlay_input_t;

typedef struct p_overlay_stats {
    uint32_t active_overlays;
    uint32_t active_plugins;
    uint32_t active_ipc_clients;
    uint32_t reserved;
    uint64_t frames_presented;
    uint64_t events_consumed;
    uint64_t ipc_clients_reclaimed;
} p_overlay_stats_t;

typedef void (*p_overlay_input_cb_t)(void *user_ctx, uint32_t overlay_id,
                                     const p_overlay_input_t *ev);

typedef struct p_overlay_service_v1 p_overlay_service_v1_t;

typedef struct p_overlay_plugin_v1 {
    uint32_t    size;
    uint32_t    abi_version; /* P_OVERLAY_PLUGIN_ABI_V1 */
    const char *name;

    int  (*init)(const p_overlay_service_v1_t *ovl, void **out_ctx);
    void (*shutdown)(void *ctx);
    void (*on_window_resize)(void *ctx, const p_overlay_viewport_t *vp);
    void (*on_hotkey)(void *ctx, uint32_t hotkey_id);
} p_overlay_plugin_v1_t;

typedef const p_overlay_plugin_v1_t *(*p_overlay_plugin_entry_fn_t)(void);

struct p_overlay_service_v1 {
    uint32_t size;
    uint32_t abi_version; /* P_OVERLAY_ABI_V1 */
    void    *ctx;

    int   (*create_overlay)(void *ctx, const p_overlay_create_desc_t *desc,
                            p_overlay_input_cb_t on_input, void *input_ctx,
                            uint32_t *out_overlay_id);
    void  (*destroy_overlay)(void *ctx, uint32_t overlay_id);

    int   (*lock_cpu_frame)(void *ctx, uint32_t overlay_id, p_overlay_frame_map_t *out_map);
    int   (*present_cpu_frame)(void *ctx, uint32_t overlay_id);
    int   (*upload_bgra_frame)(void *ctx, uint32_t overlay_id, const void *src_pixels,
                               uint32_t width, uint32_t height, uint32_t src_pitch,
                               uint32_t bottom_up);

    int   (*get_gpu_texture)(void *ctx, uint32_t overlay_id, p_overlay_gpu_tex_t *out_tex);
    int   (*present_gpu_frame)(void *ctx, uint32_t overlay_id);

    int   (*present_external_iosurface)(void *ctx, uint32_t overlay_id,
                                        void *iosurface_ref, uint32_t w, uint32_t h);
    int   (*present_mach_port)(void *ctx, uint32_t overlay_id,
                               uint32_t mach_port, uint32_t w, uint32_t h);
    void *(*get_metal_layer)(void *ctx, uint32_t overlay_id);

    int   (*set_visible)(void *ctx, uint32_t overlay_id, uint32_t visible);
    int   (*set_opacity)(void *ctx, uint32_t overlay_id, float opacity);
    int   (*set_anchor)(void *ctx, uint32_t overlay_id, uint32_t anchor);
    int   (*set_custom_rect)(void *ctx, uint32_t overlay_id,
                             float x, float y, float w, float h);
    int   (*set_input_mode)(void *ctx, uint32_t overlay_id, uint32_t input_mode);
    int   (*set_hit_rects)(void *ctx, uint32_t overlay_id,
                           const p_ovl_rect_t *rects, uint32_t count);

    void  (*get_viewport)(const void *ctx, p_overlay_viewport_t *out_vp);
    int   (*register_plugin)(void *ctx, const p_overlay_plugin_v1_t *plugin);
    int   (*load_plugin)(void *ctx, const char *dylib_path);
    int   (*get_socket_path)(const void *ctx, char *out_buf, uint32_t cap);
    void  (*get_stats)(const void *ctx, p_overlay_stats_t *out_stats);
};

/* ============================================================================
 * Agnostic DXGI Service Contract ("dxgi.v1", capability "driver.dxgi")
 * ============================================================================ */
#define P_DXGI_SERVICE_NAME       "dxgi.v1"
#define P_DXGI_ABI_V1             1u
#define P_DXGI_MAX_SWAPCHAINS     16u
#define P_DXGI_MAX_BUFFERS        8u
#define P_DXGI_MAX_MODES          64u
#define P_DXGI_SC_FLAG_CPU_UPLOAD 1u
#define P_DXGI_PRESENT_NO_SCANOUT 0x80000000u

typedef struct p_dxgi_adapter_desc {
    char     description[128];
    uint32_t vendor_id, device_id, subsys_id, revision;
    uint32_t luid_low;
    int32_t  luid_high;
    uint32_t flags, is_discrete;
    uint64_t dedicated_vram, dedicated_sys_mem, shared_sys_mem;
    uint32_t win_driver_ver_hi, win_driver_ver_lo;
} p_dxgi_adapter_desc_t;

typedef struct p_dxgi_vmem_info {
    uint64_t budget, current_usage, available_for_reservation, current_reservation;
} p_dxgi_vmem_info_t;

typedef struct p_dxgi_output_desc {
    char     device_name[32];
    int32_t  left, top, right, bottom;
    uint32_t refresh_num, refresh_den, bits_per_color, color_space;
    uint32_t attached, hdr_capable;
    float    min_luminance, max_luminance, max_full_frame_luminance;
    uint32_t _pad;
} p_dxgi_output_desc_t;

typedef struct p_dxgi_mode_desc {
    uint32_t width, height, refresh_num, refresh_den;
    uint32_t dxgi_format, scanline_order, scaling, _pad;
} p_dxgi_mode_desc_t;

typedef struct p_dxgi_swapchain_desc {
    uint32_t width, height, buffer_count, dxgi_format;
    uint32_t swap_effect, flags, sample_count, hwnd;
} p_dxgi_swapchain_desc_t;

typedef struct p_dxgi_backbuffer {
    bs_tex_id tex_id;
    uint32_t  width, height, dxgi_format, core_pixel_format;
} p_dxgi_backbuffer_t;

typedef struct p_dxgi_frame_stats {
    uint64_t present_count, sync_refresh_count, qpc_time;
    uint32_t width, height, current_idx, color_space;
} p_dxgi_frame_stats_t;

typedef struct p_dxgi_service_v1 {
    uint32_t size, abi_version; /* P_DXGI_ABI_V1 */
    void    *ctx;
    int (*get_adapter_desc)(void *ctx, uint32_t adapter_idx, p_dxgi_adapter_desc_t *out);
    int (*query_video_memory)(void *ctx, uint32_t adapter_idx, p_dxgi_vmem_info_t *out);
    int (*get_output_desc)(void *ctx, uint32_t adapter_idx, uint32_t output_idx, p_dxgi_output_desc_t *out);
    int (*enum_modes)(void *ctx, uint32_t adapter_idx, uint32_t output_idx, uint32_t dxgi_fmt,
                      p_dxgi_mode_desc_t *out_modes, uint32_t max_modes, uint32_t *out_count);
    int (*swapchain_create)(void *ctx, const p_dxgi_swapchain_desc_t *desc, uint32_t *out_sc_id);
    int (*swapchain_destroy)(void *ctx, uint32_t sc_id);
    int (*swapchain_resize)(void *ctx, uint32_t sc_id, uint32_t w, uint32_t h, uint32_t buf_count, uint32_t dxgi_fmt);
    int (*swapchain_get_buffer)(void *ctx, uint32_t sc_id, uint32_t buf_idx, p_dxgi_backbuffer_t *out_bb);
    int (*swapchain_get_current_index)(void *ctx, uint32_t sc_id, uint32_t *out_idx);
    int (*swapchain_present)(void *ctx, uint32_t sc_id, uint32_t sync_interval, uint32_t flags);
    int (*swapchain_get_stats)(void *ctx, uint32_t sc_id, p_dxgi_frame_stats_t *out_stats);
    int (*swapchain_set_color_space)(void *ctx, uint32_t sc_id, uint32_t dxgi_cs);
    int (*swapchain_check_color_space)(void *ctx, uint32_t sc_id, uint32_t dxgi_cs, uint32_t *out_support);
} p_dxgi_service_v1_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_ABI_PATRON_SERVICES_H */
