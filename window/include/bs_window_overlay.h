/*
 * Blacksmith/window/include/bs_window_overlay.h
 * Sealed Pure-C11/C23 Window Overlay Surface & Profiler HUD Public API.
 *
 * Provides a generic z-ordered CoreAnimation overlay host attached to any bs_window_t:
 *   - BS_OVERLAY_KIND_METAL_LAYER : Transparent CAMetalLayer (Steam Overlay / Metal clients)
 *   - BS_OVERLAY_KIND_IOSURFACE   : Transparent zero-copy IOSurface CALayer (BlishHUD, WeMod, Win32 layered HWNDs)
 *   - BS_OVERLAY_KIND_HUD         : Outlined MSI Afterburner / RTSS-style telemetry HUD + frametime graph
 *
 * ZERO Metal, Objective-C, AppKit, Core, Forge, or Wine headers.
 */
#ifndef BS_WINDOW_OVERLAY_H
#define BS_WINDOW_OVERLAY_H

#include "bs_abi_hud_snapshot.h"
#include "bs_abi_window_types.h"
#include "bs_window.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Canonical HUD snapshot layout lives in abi/bs_abi_hud_snapshot.h.
 * Canonical overlay types live in abi/bs_abi_window_types.h. */
typedef bs_hud_snapshot_t bs_window_hud_snapshot_t;

bs_overlay_id_t bs_window_overlay_create(bs_window_t *win, const bs_overlay_desc_t *desc);
void            bs_window_overlay_destroy(bs_window_t *win, bs_overlay_id_t id);
void           *bs_window_overlay_get_metal_layer(const bs_window_t *win, bs_overlay_id_t id);
int             bs_window_overlay_present_iosurface(bs_window_t *win, bs_overlay_id_t id,
                                                    void *iosurface_ref, uint32_t w, uint32_t h);
int             bs_window_overlay_update_hud(bs_window_t *win, bs_overlay_id_t id,
                                             const bs_window_hud_snapshot_t *snap);
void            bs_window_overlay_set_visible(bs_window_t *win, bs_overlay_id_t id, uint32_t visible);
void            bs_window_overlay_set_anchor(bs_window_t *win, bs_overlay_id_t id, uint32_t anchor);
void            bs_window_overlay_set_custom_rect(bs_window_t *win, bs_overlay_id_t id,
                                                  float x, float y, float w, float h);
void            bs_window_overlay_set_opacity(bs_window_t *win, bs_overlay_id_t id, float opacity);
void            bs_window_overlay_set_interactive(bs_window_t *win, bs_overlay_id_t id, uint32_t interactive);
uint32_t        bs_window_overlay_any_interactive(const bs_window_t *win);
void            bs_window_get_picture_rect(const bs_window_t *win, bs_window_rect_t *out_rect);

#ifdef __cplusplus
}
#endif

#endif /* BS_WINDOW_OVERLAY_H */
