/*
 * Blacksmith/window/src/bs_window_hud.h
 * Internal CoreGraphics/CoreText renderer for the MSI Afterburner / RTSS-style
 * Blacksmith Profiler HUD overlay, backed by a cached triple-buffered sRGB
 * IOSurfaceRef ring (zero CGImageRef, zero DeviceRGB vImage conversion on Thread 0).
 * ZERO <Metal/Metal.h>, ZERO mutable globals, ZERO static inline functions.
 */
#ifndef BS_WINDOW_HUD_H
#define BS_WINDOW_HUD_H

#include "bs_window_overlay.h"
#include <CoreGraphics/CoreGraphics.h>
#include <IOSurface/IOSurfaceRef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bs_window_hud_renderer bs_window_hud_renderer_t;

/* Create/destroy an opaque off-thread HUD renderer (cached sRGB colorspace, CTFonts,
 * CGColors, and 3-slot sRGB BGRA8 IOSurfaceRef ring; 100% bs_mem allocation). */
bs_window_hud_renderer_t *bs_window_hud_renderer_create(void);
void                      bs_window_hud_renderer_destroy(bs_window_hud_renderer_t *renderer);

/* Render the RTSS-style HUD + 128-frame frametime graph directly into the next
 * triple-buffered sRGB IOSurfaceRef. Caller owns a +1 CFRetain'd reference (must CFRelease).
 * Writes logical point dimensions into *out_pt_w / *out_pt_h when non-NULL. */
IOSurfaceRef bs_window_hud_renderer_draw(bs_window_hud_renderer_t *renderer,
                                         const bs_window_hud_snapshot_t *snap,
                                         CGFloat backing_scale,
                                         CGFloat *out_pt_w,
                                         CGFloat *out_pt_h);

#ifdef __cplusplus
}
#endif

#endif /* BS_WINDOW_HUD_H */
