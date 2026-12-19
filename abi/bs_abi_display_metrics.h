/*
 * Blacksmith/abi/bs_abi_display_metrics.h
 * Pure-C23 live host display & window metrics shared across window/, Core, Forge & Patrons (abi/, Rev 25).
 *
 * ZERO functions, ZERO state, ZERO Metal/OS/AppKit/Win32/Vulkan/Forge headers.
 * Includes ONLY C standard headers (<stdint.h>).
 */
#ifndef BS_ABI_DISPLAY_METRICS_H
#define BS_ABI_DISPLAY_METRICS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bs_display_metrics {
    uint32_t display_w;      /* Native main display pixel width  (e.g. 2560) */
    uint32_t display_h;      /* Native main display pixel height (e.g. 1440) */
    uint32_t refresh_hz;     /* Native main display refresh rate (e.g. 240)  */
    uint32_t window_w;       /* Live NSWindow content pixel width */
    uint32_t window_h;       /* Live NSWindow content pixel height */
    uint32_t max_surface_w;  /* Max 2D surface width (16384) */
    uint32_t max_surface_h;  /* Max 2D surface height (16384) */
    uint32_t vsync_disabled; /* 1 when vsync is disabled */
    uint32_t is_fullscreen;  /* 1 when NSWindow is in macOS fullscreen */
    uint32_t headless;       /* 1 when running headless */
    uint32_t explicit_size;  /* 1 when width/height were explicitly specified */
    uint32_t display_id;     /* Active CGDirectDisplayID of the screen the window is on */
} bs_display_metrics_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_ABI_DISPLAY_METRICS_H */
