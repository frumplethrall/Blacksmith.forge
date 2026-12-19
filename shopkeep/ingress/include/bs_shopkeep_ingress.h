/*
 * Blacksmith/shopkeep/ingress/include/bs_shopkeep_ingress.h
 * Sealed Pure-C11 API for the Blacksmith C2 Forge Runtime & Composition Root (Ingress).
 *
 * Architectural role: Forge Composition Root / Runtime Host sitting ABOVE bs_forge and
 * Tier-1 Subsystems (NOT a Tier-1 Subsystem itself). Boots bs_core + bs_window + bs_forge,
 * registers all Tier-1 Subsystems, and exposes the direct in-process call ABI for Wine/FEX.
 *
 * All argument structs use fixed-width 64-bit-clean fields so x86_64/ARM64EC PE
 * thunks and native ARM64 callers share the exact same direct in-process call ABI
 * with ZERO legacy Ring A/B, Port, Store, or bs_m*.bin transport.
 */
#ifndef BS_SHOPKEEP_INGRESS_H
#define BS_SHOPKEEP_INGRESS_H

#include "bs_abi_ingress_wire.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_INGRESS_ABI_VERSION          1u
#define BS_INGRESS_MAX_PATRON_CHANNELS  64u
#define BS_INGRESS_PATRON_CAP_MAX       48u

enum bs_ingress_status {
    BS_INGRESS_OK              =  0,
    BS_INGRESS_ERR_INVALID     = -40,
    BS_INGRESS_ERR_NOMEM       = -41,
    BS_INGRESS_ERR_FULL        = -42,
    BS_INGRESS_ERR_FAILED      = -43,
    BS_INGRESS_ERR_MISSING_CAP = -44,
};

enum bs_ingress_op {
    BS_INGRESS_OP_DISP_SURFACE          = 20u,
    BS_INGRESS_OP_DISP_SWAPCHAIN        = 21u,
    BS_INGRESS_OP_DISP_PRESENT          = 22u,
    BS_INGRESS_OP_DISP_DRAIN_CMDS       = 23u,
    BS_INGRESS_OP_DISP_SET_CURSOR       = 24u,
    BS_INGRESS_OP_DISP_GET_CURSOR_DEBUG = 25u,
    BS_INGRESS_OP_DISP_SET_CURSOR_CLIP  = 26u,
    BS_INGRESS_OP_DISP_WAIT_CMDS        = 27u,
    BS_INGRESS_OP_DISP_WAKE             = 28u,
    BS_INGRESS_OP_DISP_INJECT_INPUT     = 29u,
    BS_INGRESS_OP_CORE_WAIT_IDLE    = 30u,
    BS_INGRESS_OP_CORE_GET_STATS    = 32u,
    BS_INGRESS_OP_CORE_GET_UMA      = 33u,
    BS_INGRESS_OP_CORE_DONE_FRAME   = 34u,
    BS_INGRESS_OP_CORE_WAIT_FRAME   = 35u,
    BS_INGRESS_OP_CORE_SET_UMA      = 36u,
    BS_INGRESS_OP_GDI_CREATE        = 40u,
    BS_INGRESS_OP_GDI_RESIZE        = 41u,
    BS_INGRESS_OP_GDI_FLUSH         = 42u,
    BS_INGRESS_OP_GDI_BLIT          = 43u,
    BS_INGRESS_OP_GDI_SET_TITLE     = 44u,
    BS_INGRESS_OP_GDI_SET_FRAME     = 45u,
    BS_INGRESS_OP_GDI_DESTROY       = 46u,
    BS_INGRESS_OP_GDI_GET_INFO      = 47u,
    BS_INGRESS_OP_POSTFX_REG_STAGE  = 80u,
    BS_INGRESS_OP_POSTFX_UNREG      = 81u,
    BS_INGRESS_OP_POSTFX_SET_EN     = 82u,
    BS_INGRESS_OP_POSTFX_UPD_PARAMS = 83u,
    BS_INGRESS_OP_POSTFX_UPLOAD_LUT = 84u,
    BS_INGRESS_OP_POSTFX_DESTROY_LUT= 85u,
    BS_INGRESS_OP_POSTFX_REG_CUSTOM = 86u,
    BS_INGRESS_OP_POSTFX_EXECUTE    = 87u,
    BS_INGRESS_OP_POSTFX_GET_STATS  = 88u,
    BS_INGRESS_OP_OVERLAY_CREATE            = 90u,
    BS_INGRESS_OP_OVERLAY_PRESENT_IOSURFACE = 91u,
    BS_INGRESS_OP_OVERLAY_SET_INTERACTIVE   = 92u,
    BS_INGRESS_OP_OVERLAY_DESTROY           = 93u,
    BS_INGRESS_OP_OVERLAY_SET_VISIBLE       = 94u,
    BS_INGRESS_OP_OVERLAY_UPLOAD_BGRA       = 95u,
    BS_INGRESS_OP_OVERLAY_SET_RECT          = 96u,
    BS_INGRESS_OP_PATRON_BIND               = 100u,
    BS_INGRESS_OP_PATRON_CALL               = 101u,
    BS_INGRESS_OP_PATRON_BATCH              = 102u,
};

typedef struct bs_ingress_rt bs_ingress_rt_t;

enum bs_ingress_window_mode {
    BS_INGRESS_WINDOW_HEADLESS = 0u, /* Headless: no game NSWindow, no native GDI NSWindows */
    BS_INGRESS_WINDOW_FULL     = 1u, /* Vulkan game NSWindow + offscreen GDI backing (no duplicate GDI NSWindows) */
    BS_INGRESS_WINDOW_GDI_ONLY = 2u, /* Native per-HWND GDI NSWindows only (no empty game window) */
};

typedef struct bs_ingress_create_info {
    uint32_t    abi_version;        /* BS_INGRESS_ABI_VERSION */
    uint32_t    windowed;           /* enum bs_ingress_window_mode (0/1/2) */
    uint32_t    width;
    uint32_t    height;
    uint32_t    disable_vsync;
    uint32_t    async_workers;      /* 0 -> default 2 P-core workers */
    uint32_t    enable_profile;
    uint32_t    uma_pool_bytes;     /* Optional scratch UMA pool bytes (0 = none) */
    const char *window_title;
    const char *display_state_path;
    const char *pso_cache_path;
    uint32_t    start_fullscreen;   /* 1 = auto-enter native macOS Full Screen on first present */
    void       *external_uma_pool;  /* Optional 16 KiB-aligned caller-owned UMA pool */
} bs_ingress_create_info_t;

typedef struct bs_ingress_handle_arg {
    uint32_t handle;
} bs_ingress_handle_arg_t;

typedef struct bs_ingress_disp_surface {
    uint32_t hwnd;
    uint32_t facts;
} bs_ingress_disp_surface_t;

typedef struct bs_ingress_disp_swapchain {
    uint32_t width;
    uint32_t height;
} bs_ingress_disp_swapchain_t;

typedef struct bs_ingress_disp_present {
    uint32_t sdl_relative;
    uint32_t reserved;
} bs_ingress_disp_present_t;

typedef struct bs_ingress_disp_drain {
    uint64_t out_cmds_ptr;
    uint32_t max_cmds;
    uint32_t out_count;
} bs_ingress_disp_drain_t;

typedef struct bs_ingress_disp_wait {
    uint64_t out_cmds_ptr;
    uint32_t max_cmds;
    uint32_t timeout_ms;
    uint32_t out_count;
    uint32_t reserved;
} bs_ingress_disp_wait_t;

typedef struct bs_ingress_disp_input {
    uint32_t event_type; /* enum bs_input_event_type */
    uint32_t code;
    int32_t  x;
    int32_t  y;
} bs_ingress_disp_input_t;

#define BS_INGRESS_CURSOR_MAX_DIM 128u

enum bs_ingress_cursor_mode {
    BS_INGRESS_CURSOR_MODE_HIDDEN = 0u, /* Cursor hidden (e.g., FPS mouse look) */
    BS_INGRESS_CURSOR_MODE_CUSTOM = 1u, /* Custom straight-RGBA8888 bitmap cursor */
    BS_INGRESS_CURSOR_MODE_SYSTEM = 2u, /* macOS system arrow cursor */
};

enum bs_ingress_cursor_clip {
    BS_INGRESS_CURSOR_CLIP_NONE   = 0u, /* No Win32 ClipCursor active */
    BS_INGRESS_CURSOR_CLIP_WINDOW = 1u, /* Win32 ClipCursor active (confined to window) */
    BS_INGRESS_CURSOR_CLIP_LOCK   = 2u, /* Win32 ClipCursor <=2x2 single-point lock */
};

typedef struct bs_ingress_disp_cursor {
    uint32_t mode;      /* enum bs_ingress_cursor_mode */
    uint32_t width;     /* 1..BS_INGRESS_CURSOR_MAX_DIM when mode == CUSTOM */
    uint32_t height;    /* 1..BS_INGRESS_CURSOR_MAX_DIM when mode == CUSTOM */
    uint32_t hotspot_x;
    uint32_t hotspot_y;
    uint32_t reserved;
    uint64_t rgba_ptr;  /* Pointer to straight RGBA8888 (width * height * 4 bytes) */
} bs_ingress_disp_cursor_t;

typedef struct bs_ingress_disp_cursor_clip {
    uint32_t mode; /* enum bs_ingress_cursor_clip */
    uint32_t reserved;
} bs_ingress_disp_cursor_clip_t;

typedef struct bs_ingress_disp_cursor_debug {
    uint32_t effective_mode;
    uint32_t width;
    uint32_t height;
    uint32_t hotspot_x;
    uint32_t hotspot_y;
    uint32_t mouse_captured;
    uint32_t os_cursor_hidden;
    uint32_t non_zero_alpha_pixels;
    uint32_t cursor_clip_mode;
    uint32_t cursor_warped_center;
    uint32_t raw_mouse_active;
    uint32_t raw_mouse_devices;
} bs_ingress_disp_cursor_debug_t;

typedef struct bs_ingress_wait_idle {
    uint32_t timeout_ms;
} bs_ingress_wait_idle_t;

typedef struct bs_ingress_uma_info {
    uint64_t out_base_ptr;
    uint32_t out_byte_size;
    uint32_t reserved;
} bs_ingress_uma_info_t;

#define BS_INGRESS_WAIT_FLAG_GPU_SUBMITTED (1u << 0) /* GPU queue has submitted target_frame_n */
#define BS_INGRESS_WAIT_FLAG_PROGRESS      (1u << 1) /* done_frame advanced during wait */

typedef struct bs_ingress_frame_arg {
    uint64_t frame_n;
    uint32_t timeout_ms;
    uint32_t reserved; /* out: BS_INGRESS_WAIT_FLAG_* on BS_INGRESS_OP_CORE_WAIT_FRAME */
} bs_ingress_frame_arg_t;

typedef struct bs_ingress_gdi_create {
    uint32_t hwnd;
    uint32_t width;
    uint32_t height;
    int32_t  x;
    int32_t  y;
    uint32_t visible;        /* 1 = show native window immediately, 0 = start hidden */
    uint32_t native_window;  /* 1 = attach native macOS surface window (when windowed=1) */
    uint32_t out_surface_id;
    char     title[256];
} bs_ingress_gdi_create_t;

typedef struct bs_ingress_gdi_resize {
    uint32_t surface_id;
    uint32_t width;
    uint32_t height;
    uint32_t reserved;
} bs_ingress_gdi_resize_t;

typedef struct bs_ingress_gdi_flush {
    uint32_t surface_id;
    int32_t  dirty_left;
    int32_t  dirty_top;
    int32_t  dirty_right;
    int32_t  dirty_bottom;
    uint32_t src_width;
    uint32_t src_height;
    uint32_t src_pitch;
    uint32_t flags;          /* P_GDI_FLUSH_* */
    uint32_t byte_len;
    uint64_t pixels_ptr;     /* Pointer to BGRA8 source pixels */
} bs_ingress_gdi_flush_t;

typedef struct bs_ingress_gdi_blit {
    uint32_t dst_surface_id;
    uint32_t src_surface_id;
    int32_t  dst_x;
    int32_t  dst_y;
    int32_t  src_x;
    int32_t  src_y;
    uint32_t width;
    uint32_t height;
    uint32_t mode;           /* P_GDI_BLIT_* */
    uint32_t const_alpha;    /* 0..255 */
} bs_ingress_gdi_blit_t;

typedef struct bs_ingress_gdi_title {
    uint32_t surface_id;
    uint32_t reserved;
    char     title[256];
} bs_ingress_gdi_title_t;

typedef struct bs_ingress_gdi_frame {
    uint32_t surface_id;
    int32_t  x;
    int32_t  y;
    uint32_t width;
    uint32_t height;
    uint32_t visible;
} bs_ingress_gdi_frame_t;

typedef struct bs_ingress_gdi_destroy {
    uint32_t surface_id;
    uint32_t reserved;
} bs_ingress_gdi_destroy_t;

typedef struct bs_ingress_gdi_info {
    uint32_t surface_id;
    uint32_t out_hwnd;
    uint32_t out_width;
    uint32_t out_height;
    uint64_t out_tex_id;
    uint64_t out_flush_count;
} bs_ingress_gdi_info_t;

/* Shot 113: Two-Lane Post-Processing ("forge.polish.v1" + "forge.frame.v1") fixed-width ingress payloads */
typedef struct bs_ingress_postfx_reg_stage {
    uint64_t desc_ptr;          /* const bs_polish_pfx_stage_desc_t* */
    uint32_t out_stage_id;
    uint32_t reserved;
} bs_ingress_postfx_reg_stage_t;

typedef struct bs_ingress_postfx_set_en {
    uint32_t stage_id;
    uint32_t enabled;
} bs_ingress_postfx_set_en_t;

typedef struct bs_ingress_postfx_upd_params {
    uint32_t stage_id;
    uint32_t reserved;
    uint64_t params_ptr;        /* const bs_polish_pfx_stage_params_t* */
} bs_ingress_postfx_upd_params_t;

typedef struct bs_ingress_postfx_upload_lut {
    uint32_t dim;
    uint32_t is_rgba;
    uint64_t data_ptr;          /* const float* */
    uint32_t out_lut_id;
    uint32_t reserved;
} bs_ingress_postfx_upload_lut_t;

typedef struct bs_ingress_postfx_destroy_lut {
    uint32_t lut_id;
    uint32_t reserved;
    uint64_t retire_frame;
} bs_ingress_postfx_destroy_lut_t;

typedef struct bs_ingress_postfx_reg_custom {
    uint64_t func_name_ptr;     /* const char* ([[visible]] AIR entry name) */
    uint64_t air_bytes_ptr;     /* const void* (Apple AIR .metallib bytes) */
    uint32_t air_len;           /* Byte length of air_bytes_ptr */
    uint32_t out_custom_fn_id;
} bs_ingress_postfx_reg_custom_t;

typedef struct bs_ingress_postfx_execute {
    uint32_t phase;
    uint32_t reserved;
    uint64_t ids_ptr;           /* const bs_anvil_polish_pfx_ids_t* */
    uint64_t frame_ptr;         /* const bs_polish_pfx_frame_desc_t* */
} bs_ingress_postfx_execute_t;

typedef struct bs_ingress_postfx_stats {
    uint64_t out_stats_ptr;     /* bs_polish_pfx_stats_t* */
} bs_ingress_postfx_stats_t;

typedef struct bs_ingress_overlay_create {
    uint32_t kind;              /* enum bs_overlay_kind */
    uint32_t anchor;            /* enum bs_overlay_anchor */
    int32_t  z_order;
    uint32_t width;
    uint32_t height;
    uint32_t interactive;
    uint64_t name_ptr;          /* Optional const char* */
    uint32_t out_overlay_id;
    uint32_t reserved;
} bs_ingress_overlay_create_t;

typedef struct bs_ingress_overlay_present_iosurf {
    uint32_t overlay_id;
    uint32_t width;
    uint32_t height;
    uint32_t reserved;
    uint64_t iosurface_ref;     /* IOSurfaceRef */
} bs_ingress_overlay_present_iosurf_t;

#define BS_INGRESS_OVERLAY_KIND_CPU_BGRA 3u

typedef struct bs_ingress_overlay_flag {
    uint32_t overlay_id;
    uint32_t flag;              /* interactive or visible (0/1) */
} bs_ingress_overlay_flag_t;

typedef struct bs_ingress_overlay_upload_bgra {
    uint32_t overlay_id;
    uint32_t width;
    uint32_t height;
    uint32_t src_pitch;
    uint32_t bottom_up;
    uint32_t reserved;
    uint64_t pixels_ptr;        /* const void* BGRA8 */
} bs_ingress_overlay_upload_bgra_t;

typedef struct bs_ingress_overlay_rect {
    uint32_t overlay_id;
    uint32_t reserved;
    float    x;
    float    y;
    float    w;
    float    h;
} bs_ingress_overlay_rect_t;

/* Generic out-of-tree Patron Guest RPC transport (bind once -> lock-free O(1) call/batch) */
typedef struct bs_ingress_patron_bind {
    char     cap_name[BS_INGRESS_PATRON_CAP_MAX]; /* e.g. "guest.rpc.demo" or "demo" */
    uint32_t out_channel_id;                      /* 1..BS_INGRESS_MAX_PATRON_CHANNELS-1 */
    uint32_t out_abi_version;                     /* BS_GUEST_RPC_ABI_V1 */
    uint32_t out_has_batch;                       /* 1 if Patron provides exec_batch */
    uint32_t reserved;
} bs_ingress_patron_bind_t;

/* WoW64 embedded-pointer translation bitmasks on bs_ingress_patron_call_t::ptr_mask:
 *   bits  0..15 (IN):  qword q (offset q*8) inside in_ptr is guest32 -> host64 ptr.
 *   bits 16..31 (OUT): qword q (offset q*8) inside out_ptr is host64 -> guest32 ptr
 *                      (fail-closed: returns BS_INGRESS_ERR_FAILED and zeroes out_ptr
 *                      if the host pointer lies outside the 32-bit guest aperture). */
#define BS_INGRESS_PTR_MASK_IN(q)  (1u << (uint32_t)(q))
#define BS_INGRESS_PTR_MASK_OUT(q) (1u << (16u + (uint32_t)(q)))

typedef struct bs_ingress_patron_call {
    uint32_t channel_id;
    uint32_t sub_op;
    uint32_t in_len;
    uint32_t out_cap;
    uint64_t in_ptr;
    uint64_t out_ptr;
    uint32_t out_len;
    uint32_t ptr_mask; /* BS_INGRESS_PTR_MASK_IN(q) | BS_INGRESS_PTR_MASK_OUT(q) */
} bs_ingress_patron_call_t;

typedef struct bs_ingress_patron_batch {
    uint32_t channel_id;
    uint32_t stream_bytes;
    uint64_t stream_ptr;
    uint32_t flags;
    uint32_t reserved;
} bs_ingress_patron_batch_t;

bs_ingress_rt_t *bs_ingress_rt_create(const bs_ingress_create_info_t *info);
int              bs_ingress_rt_upgrade(bs_ingress_rt_t *rt, const bs_ingress_create_info_t *info);
void             bs_ingress_rt_destroy(bs_ingress_rt_t *rt);
void             bs_ingress_rt_shutdown_non_appkit(bs_ingress_rt_t *rt);
int              bs_ingress_dispatch(bs_ingress_rt_t *rt, uint32_t op, void *args);

#ifdef __cplusplus
}
#endif

#endif /* BS_SHOPKEEP_INGRESS_H */
