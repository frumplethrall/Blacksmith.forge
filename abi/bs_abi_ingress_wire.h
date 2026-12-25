/*
 * Blacksmith/abi/bs_abi_ingress_wire.h
 * Pure-C23 Shared Ingress Wire Protocol & Payloads (abi/, Rev 25).
 *
 * Single source of truth for Shopkeep Ingress PE bridge symbols, status/window
 * enums, fixed-width startup/GDI/Display/Patron-RPC wire PODs crossing the
 * Wine/SDK/Patron boundary. Vendor upscalers own their own Guest RPC wire
 * contracts out of tree via "guest.rpc.<name>".
 *
 * ZERO functions, ZERO state, ZERO Metal/OS/Patron/Forge/Wine headers.
 * Includes ONLY C standard headers (<stdint.h>).
 */
#ifndef BS_ABI_INGRESS_WIRE_H
#define BS_ABI_INGRESS_WIRE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * Shared Ingress Wire Constants, PE Bridge Identity, Status & Startup ABI
 * ============================================================================ */
#define BS_INGRESS_ABI_VERSION          1u
#define BS_INGRESS_MAX_PATRON_CHANNELS  64u
#define BS_INGRESS_PATRON_CAP_MAX       48u

#define BS_INGRESS_PE_DLL_NAME          "bs_forge_ingress.dll"
#define BS_INGRESS_PE_SYM_START         "bs_ingress_pe_start"
#define BS_INGRESS_PE_SYM_DISPATCH      "bs_ingress_pe_dispatch"
#define BS_INGRESS_PE_SYM_STOP          "bs_ingress_pe_stop"

#define BS_INGRESS_UNIX_SO_NAME         "bs_forge_ingress.so"
#define BS_INGRESS_UNIX_SYM_DISPATCH    "bs_wine_unixlib_ensure_and_dispatch"
#define BS_INGRESS_UNIX_SYM_SET_SINK    "bs_wine_unixlib_set_hw_input_sink"
#define BS_INGRESS_UNIX_SYM_SET_WAKE    "bs_wine_unixlib_set_cmd_wake_cb"
#define BS_INGRESS_UNIX_SYM_HAS_WAITER  "bs_wine_unixlib_has_dedicated_waiter"

enum bs_ingress_status {
    BS_INGRESS_OK              =  0,
    BS_INGRESS_ERR_INVALID     = -40,
    BS_INGRESS_ERR_NOMEM       = -41,
    BS_INGRESS_ERR_FULL        = -42,
    BS_INGRESS_ERR_FAILED      = -43,
    BS_INGRESS_ERR_MISSING_CAP = -44,
};

enum bs_ingress_window_mode {
    BS_INGRESS_WINDOW_HEADLESS = 0u, /* Headless: no game NSWindow, no native GDI NSWindows */
    BS_INGRESS_WINDOW_FULL     = 1u, /* Game NSWindow + offscreen GDI backing */
    BS_INGRESS_WINDOW_GDI_ONLY = 2u, /* Native per-HWND GDI NSWindows only (no empty game window) */
};

typedef struct bs_ingress_pe_start_args {
    uint32_t abi_version;
    uint32_t windowed;
    uint32_t width;
    uint32_t height;
    uint32_t disable_vsync;
    uint32_t async_workers;
    uint32_t enable_profile;
    uint32_t uma_pool_bytes;
    char     window_title[128];
    char     display_state_path[256];
    char     pso_cache_path[512];
    uint64_t external_uma_ptr; /* Optional 16 KiB-aligned caller-owned UMA pool (0 = host-allocated) */
} bs_ingress_pe_start_args_t;

_Static_assert(sizeof(bs_ingress_pe_start_args_t) == 936u, "bs_ingress_pe_start_args_t ABI size");

typedef int  (*bs_ingress_pe_start_fn_t)(const bs_ingress_pe_start_args_t *args);
typedef int  (*bs_ingress_pe_dispatch_fn_t)(uint32_t op, void *args);
typedef void (*bs_ingress_pe_stop_fn_t)(void);
typedef int      (*bs_ingress_unix_dispatch_fn_t)(uint32_t op, void *args, uint32_t default_windowed);
typedef uint32_t (*bs_ingress_hw_input_sink_fn_t)(const void *cmds, uint32_t count);
typedef void     (*bs_ingress_set_hw_input_sink_fn_t)(bs_ingress_hw_input_sink_fn_t sink);
typedef void     (*bs_ingress_cmd_wake_fn_t)(void);
typedef void     (*bs_ingress_set_cmd_wake_cb_fn_t)(bs_ingress_cmd_wake_fn_t cb);
typedef int      (*bs_ingress_has_dedicated_waiter_fn_t)(void);

enum bs_ingress_op {
    BS_INGRESS_OP_DISP_SURFACE              = 20u,
    BS_INGRESS_OP_DISP_SWAPCHAIN            = 21u,
    BS_INGRESS_OP_DISP_PRESENT              = 22u,
    BS_INGRESS_OP_DISP_DRAIN_CMDS           = 23u,
    BS_INGRESS_OP_DISP_SET_CURSOR           = 24u,
    BS_INGRESS_OP_DISP_GET_CURSOR_DEBUG     = 25u,
    BS_INGRESS_OP_DISP_SET_CURSOR_CLIP      = 26u,
    BS_INGRESS_OP_DISP_WAIT_CMDS            = 27u,
    BS_INGRESS_OP_DISP_WAKE                 = 28u,
    BS_INGRESS_OP_DISP_INJECT_INPUT         = 29u,
    BS_INGRESS_OP_CORE_WAIT_IDLE            = 30u,
    BS_INGRESS_OP_CORE_GET_STATS            = 32u,
    BS_INGRESS_OP_CORE_GET_UMA              = 33u,
    BS_INGRESS_OP_CORE_DONE_FRAME           = 34u,
    BS_INGRESS_OP_CORE_WAIT_FRAME           = 35u,
    BS_INGRESS_OP_CORE_SET_UMA              = 36u,
    BS_INGRESS_OP_DISP_ATTACH_LAYER         = 37u,
    BS_INGRESS_OP_GDI_CREATE                = 40u,
    BS_INGRESS_OP_GDI_RESIZE                = 41u,
    BS_INGRESS_OP_GDI_FLUSH                 = 42u,
    BS_INGRESS_OP_GDI_BLIT                  = 43u,
    BS_INGRESS_OP_GDI_SET_TITLE             = 44u,
    BS_INGRESS_OP_GDI_SET_FRAME             = 45u,
    BS_INGRESS_OP_GDI_DESTROY               = 46u,
    BS_INGRESS_OP_GDI_GET_INFO              = 47u,
    BS_INGRESS_OP_POSTFX_REG_STAGE          = 80u,
    BS_INGRESS_OP_POSTFX_UNREG              = 81u,
    BS_INGRESS_OP_POSTFX_SET_EN             = 82u,
    BS_INGRESS_OP_POSTFX_UPD_PARAMS         = 83u,
    BS_INGRESS_OP_POSTFX_UPLOAD_LUT         = 84u,
    BS_INGRESS_OP_POSTFX_DESTROY_LUT        = 85u,
    BS_INGRESS_OP_POSTFX_REG_CUSTOM         = 86u,
    BS_INGRESS_OP_POSTFX_EXECUTE            = 87u,
    BS_INGRESS_OP_POSTFX_GET_STATS          = 88u,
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

#define BS_INGRESS_DISP_LAYER_FLAG_DETACH (1u << 0)

typedef struct bs_ingress_disp_attach_layer {
    uint64_t metal_layer_ptr; /* CAMetalLayer* (0 = query live pixel extent) */
    uint32_t disable_vsync;
    uint32_t flags;           /* BS_INGRESS_DISP_LAYER_FLAG_* */
    uint32_t out_width;
    uint32_t out_height;
} bs_ingress_disp_attach_layer_t;

_Static_assert(sizeof(bs_ingress_disp_surface_t) == 8u, "bs_ingress_disp_surface_t ABI size");
_Static_assert(sizeof(bs_ingress_disp_swapchain_t) == 8u, "bs_ingress_disp_swapchain_t ABI size");
_Static_assert(sizeof(bs_ingress_disp_present_t) == 8u, "bs_ingress_disp_present_t ABI size");
_Static_assert(sizeof(bs_ingress_disp_wait_t) == 24u, "bs_ingress_disp_wait_t ABI size");
_Static_assert(sizeof(bs_ingress_disp_input_t) == 16u, "bs_ingress_disp_input_t ABI size");
_Static_assert(sizeof(bs_ingress_disp_attach_layer_t) == 24u, "bs_ingress_disp_attach_layer_t ABI size");

typedef struct bs_ingress_handle_arg {
    uint32_t handle;
} bs_ingress_handle_arg_t;

typedef struct bs_ingress_disp_drain {
    uint64_t out_cmds_ptr;
    uint32_t max_cmds;
    uint32_t out_count;
} bs_ingress_disp_drain_t;

#define BS_INGRESS_CURSOR_MAX_DIM 128u

enum bs_ingress_cursor_mode {
    BS_INGRESS_CURSOR_MODE_HIDDEN = 0u,
    BS_INGRESS_CURSOR_MODE_CUSTOM = 1u,
    BS_INGRESS_CURSOR_MODE_SYSTEM = 2u,
};

enum bs_ingress_cursor_clip {
    BS_INGRESS_CURSOR_CLIP_NONE   = 0u,
    BS_INGRESS_CURSOR_CLIP_WINDOW = 1u,
    BS_INGRESS_CURSOR_CLIP_LOCK   = 2u,
};

typedef struct bs_ingress_disp_cursor {
    uint32_t mode;
    uint32_t width;
    uint32_t height;
    uint32_t hotspot_x;
    uint32_t hotspot_y;
    uint32_t reserved;
    uint64_t rgba_ptr;
} bs_ingress_disp_cursor_t;

typedef struct bs_ingress_disp_cursor_clip {
    uint32_t mode;
    uint32_t reserved;
} bs_ingress_disp_cursor_clip_t;

_Static_assert(sizeof(bs_ingress_handle_arg_t) == 4u, "bs_ingress_handle_arg_t ABI size");
_Static_assert(sizeof(bs_ingress_disp_drain_t) == 16u, "bs_ingress_disp_drain_t ABI size");
_Static_assert(sizeof(bs_ingress_disp_cursor_t) == 32u, "bs_ingress_disp_cursor_t ABI size");
_Static_assert(sizeof(bs_ingress_disp_cursor_clip_t) == 8u, "bs_ingress_disp_cursor_clip_t ABI size");

typedef struct bs_ingress_gdi_create {
    uint32_t hwnd;
    uint32_t width;
    uint32_t height;
    int32_t  x;
    int32_t  y;
    uint32_t visible;
    uint32_t native_window;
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
    uint32_t flags;
    uint32_t byte_len;
    uint64_t pixels_ptr;
} bs_ingress_gdi_flush_t;

_Static_assert(sizeof(bs_ingress_gdi_create_t) == 288u, "bs_ingress_gdi_create_t ABI size");
_Static_assert(sizeof(bs_ingress_gdi_resize_t) == 16u, "bs_ingress_gdi_resize_t ABI size");
_Static_assert(sizeof(bs_ingress_gdi_flush_t) == 48u, "bs_ingress_gdi_flush_t ABI size");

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

_Static_assert(sizeof(bs_ingress_gdi_title_t) == 264u, "bs_ingress_gdi_title_t ABI size");
_Static_assert(sizeof(bs_ingress_gdi_frame_t) == 24u, "bs_ingress_gdi_frame_t ABI size");
_Static_assert(sizeof(bs_ingress_gdi_destroy_t) == 8u, "bs_ingress_gdi_destroy_t ABI size");

#define BS_INGRESS_OVERLAY_KIND_CPU_BGRA 3u

typedef struct bs_ingress_overlay_create {
    uint32_t kind;
    uint32_t anchor;
    int32_t  z_order;
    uint32_t width;
    uint32_t height;
    uint32_t interactive;
    uint64_t name_ptr;
    uint32_t out_overlay_id;
    uint32_t reserved;
} bs_ingress_overlay_create_t;

typedef struct bs_ingress_overlay_flag {
    uint32_t overlay_id;
    uint32_t flag;
} bs_ingress_overlay_flag_t;

typedef struct bs_ingress_overlay_upload_bgra {
    uint32_t overlay_id;
    uint32_t width;
    uint32_t height;
    uint32_t src_pitch;
    uint32_t bottom_up;
    uint32_t reserved;
    uint64_t pixels_ptr;
} bs_ingress_overlay_upload_bgra_t;

typedef struct bs_ingress_overlay_rect {
    uint32_t overlay_id;
    uint32_t reserved;
    float    x;
    float    y;
    float    w;
    float    h;
} bs_ingress_overlay_rect_t;

_Static_assert(sizeof(bs_ingress_overlay_create_t) == 40u, "bs_ingress_overlay_create_t ABI size");
_Static_assert(sizeof(bs_ingress_overlay_flag_t) == 8u, "bs_ingress_overlay_flag_t ABI size");
_Static_assert(sizeof(bs_ingress_overlay_upload_bgra_t) == 32u, "bs_ingress_overlay_upload_bgra_t ABI size");
_Static_assert(sizeof(bs_ingress_overlay_rect_t) == 24u, "bs_ingress_overlay_rect_t ABI size");

typedef struct bs_ingress_uma_info {
    uint64_t out_base_ptr;
    uint32_t out_byte_size;
    uint32_t reserved;
} bs_ingress_uma_info_t;

#define BS_INGRESS_PTR_MASK_IN(q)  (1u << (uint32_t)(q))
#define BS_INGRESS_PTR_MASK_OUT(q) (1u << (16u + (uint32_t)(q)))

typedef struct bs_ingress_patron_bind {
    char     cap_name[BS_INGRESS_PATRON_CAP_MAX]; /* e.g. "guest.rpc.demo" or "demo" */
    uint32_t out_channel_id;                      /* 1..BS_INGRESS_MAX_PATRON_CHANNELS-1 */
    uint32_t out_abi_version;                     /* BS_GUEST_RPC_ABI_V1 */
    uint32_t out_has_batch;                       /* 1 if Patron provides exec_batch */
    uint32_t reserved;
} bs_ingress_patron_bind_t;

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

_Static_assert(sizeof(bs_ingress_uma_info_t) == 16u, "bs_ingress_uma_info_t ABI size");
_Static_assert(sizeof(bs_ingress_patron_bind_t) == 64u, "bs_ingress_patron_bind_t ABI size");
_Static_assert(sizeof(bs_ingress_patron_call_t) == 40u, "bs_ingress_patron_call_t ABI size");
_Static_assert(sizeof(bs_ingress_patron_batch_t) == 24u, "bs_ingress_patron_batch_t ABI size");

/* ============================================================================
 * GDI Flush & Blit Wire Flags / PODs
 * ============================================================================ */
#define P_GDI_FLUSH_BOTTOM_UP    (1u << 0) /* Win32 DIB rows stored bottom-to-top */
#define P_GDI_FLUSH_OPAQUE_ALPHA (1u << 1) /* Force alpha channel to 0xFF */
#define P_GDI_FLUSH_PRESENT      (1u << 2) /* Present surface after upload */

enum p_gdi_blit_mode {
    P_GDI_BLIT_SRCCOPY  = 0u, /* Direct BGRA copy */
    P_GDI_BLIT_SRCALPHA = 1u, /* Premultiplied/straight src-over alpha blend */
};

typedef struct p_gdi_rect {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
} p_gdi_rect_t;

typedef struct p_gdi_flush_desc {
    p_gdi_rect_t dirty;      /* Empty/zero rect => full surface */
    uint32_t     src_width;  /* Source bitmap width in pixels (0 => surface width) */
    uint32_t     src_height; /* Source bitmap height in pixels (0 => surface height) */
    uint32_t     src_pitch;  /* Source row stride in bytes (0 => src_width * 4) */
    uint32_t     flags;      /* P_GDI_FLUSH_* bitmask */
} p_gdi_flush_desc_t;

typedef struct p_gdi_blit_desc {
    int32_t  dst_x;
    int32_t  dst_y;
    int32_t  src_x;
    int32_t  src_y;
    uint32_t width;
    uint32_t height;
    uint32_t mode;        /* P_GDI_BLIT_* */
    uint8_t  const_alpha; /* 255 = full source alpha (used with SRCALPHA) */
    uint8_t  pad[3];
} p_gdi_blit_desc_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_ABI_INGRESS_WIRE_H */
