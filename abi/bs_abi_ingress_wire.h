/*
 * Blacksmith/abi/bs_abi_ingress_wire.h
 * Pure-C23 Shared Ingress Wire Payloads for GDI (abi/, Rev 25).
 *
 * Single source of truth for fixed-width GDI flush/blit descriptor PODs and
 * constants crossing the Shopkeep Ingress boundary between Wine drivers and
 * optional Patrons. Vendor upscalers (XeSS, FSR, DLSS) own their own Guest RPC
 * wire contracts out of tree via "guest.rpc.<name>".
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
