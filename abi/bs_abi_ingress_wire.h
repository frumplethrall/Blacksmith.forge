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
