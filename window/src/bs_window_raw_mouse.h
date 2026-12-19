/*
 * Blacksmith/window/src/bs_window_raw_mouse.h
 * Sealed Pure-C23 opaque hardware raw-mouse module (GameController / GCMouse)
 * internal to libbs_window.a.
 *
 * Hidden secret: macOS GCMouse device enumeration, hot-plug notifications,
 * high-QoS off-main-thread serial dispatch queue, Cartesian Y-up -> Win32 Y-down
 * normalization, fractional remainder accumulation, and NSEvent fallback dedup.
 *
 * ZERO ObjC, GameController, Metal, Forge, or Wine types in this header.
 */
#ifndef BS_WINDOW_RAW_MOUSE_H
#define BS_WINDOW_RAW_MOUSE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bs_raw_mouse bs_raw_mouse_t;

typedef void (*bs_raw_mouse_delta_cb_t)(void *ctx, int32_t dx, int32_t dy);
typedef void (*bs_raw_mouse_overlay_hotkey_cb_t)(void *ctx);

typedef struct bs_raw_mouse_deps {
    bs_raw_mouse_delta_cb_t          on_delta;
    void                            *ctx;
    bs_raw_mouse_overlay_hotkey_cb_t on_overlay_hotkey; /* Optional hardware GCKeyboard Shift+Tab hook */
} bs_raw_mouse_deps_t;

typedef struct bs_raw_mouse_stats {
    uint32_t connected_devices;
    uint32_t capture_active;
    uint64_t packets_received;
    uint64_t packets_emitted;
} bs_raw_mouse_stats_t;

bs_raw_mouse_t *bs_raw_mouse_create(const bs_raw_mouse_deps_t *deps);
void            bs_raw_mouse_destroy(bs_raw_mouse_t *rm);
void            bs_raw_mouse_set_capture(bs_raw_mouse_t *rm, int active);
int             bs_raw_mouse_is_streaming(const bs_raw_mouse_t *rm);
void            bs_raw_mouse_get_stats(const bs_raw_mouse_t *rm, bs_raw_mouse_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* BS_WINDOW_RAW_MOUSE_H */
