/*
 * Blacksmith/window/include/bs_window.h
 * Sealed Pure-C11 Thread-0 AppKit / NSWindow / CAMetalLayer Public API.
 *
 * ZERO Metal, Objective-C, AppKit, Forge, Vulkan, Direct3D, Wine, or ring-transport
 * headers. Thread-0 wakeups use CFRunLoopPerformBlock(CFRunLoopGetMain(), ...) +
 * CFRunLoopWakeUp() so Wine macdrv / raw CFRunLoop hosts never deadlock on GCD main queue.
 */
#ifndef BS_WINDOW_H
#define BS_WINDOW_H

#include "bs_abi_display_metrics.h"
#include "bs_abi_window_types.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bs_window bs_window_t;

typedef int      (*bs_window_event_cb_t)(void *user_ctx, const bs_window_event_t *ev);
typedef int      (*bs_input_event_cb_t)(void *user_ctx, const bs_input_event_t *ev);
typedef void     (*bs_window_close_cb_t)(void *user_ctx);
typedef void     (*bs_window_hotkey_cb_t)(void *user_ctx, uint32_t hotkey_id);
typedef void     (*bs_window_patron_hotkey_cb_t)(void *user_ctx, const bs_patron_hotkey_event_t *ev);
typedef int      (*bs_gamepad_event_cb_t)(void *user_ctx, const bs_gamepad_event_t *ev);

typedef struct bs_window_create_info {
    uint32_t             width;
    uint32_t             height;
    const char          *title;
    const char          *display_state_path; /* Optional display-state file path */
    bs_window_event_cb_t on_window_event;
    bs_input_event_cb_t  on_input_event;
    bs_window_close_cb_t on_close_requested;
    void                *user_ctx;
    uint32_t              start_fullscreen;   /* 1 = auto-enter native macOS Full Screen on first present */
    uint32_t              disable_raw_mouse;  /* 1 = disable GCMouse raw hardware capture (BS_RAW_MOUSE=0) */
    bs_gamepad_event_cb_t on_gamepad_event;   /* Optional hardware GCController event callback */
    uint32_t              target_display;     /* 0 = main display; 1..N = 1-based macOS NSScreen index */
} bs_window_create_info_t;

void         bs_window_query_main_display(uint32_t *out_w, uint32_t *out_h, uint32_t *out_hz);
bs_window_t *bs_window_create(const bs_window_create_info_t *info);
void         bs_window_destroy(bs_window_t *win);

void         bs_window_set_display_state_path(bs_window_t *win, const char *path);
void         bs_window_set_gpu_label(bs_window_t *win, const char *gpu_label);
void         bs_window_set_cursor(bs_window_t *win, const bs_cursor_snapshot_t *snap);
void         bs_window_set_cursor_clip(bs_window_t *win, uint32_t clip_mode);
void         bs_window_set_relative_hint(bs_window_t *win, int active);
void         bs_window_get_cursor_debug_state(bs_window_t *win, bs_cursor_debug_state_t *out);
void         bs_window_bind_display_metrics(bs_window_t *win, bs_display_metrics_t *metrics);
void         bs_window_publish_display_state(bs_window_t *win, const bs_display_metrics_t *metrics);
void         bs_window_publish_display_state_to_path(const char *path, const bs_display_metrics_t *metrics);

void        *bs_window_get_metal_layer(bs_window_t *win);
void         bs_window_present_iosurface(bs_window_t *win, void *iosurface_ref,
                                         uint32_t w, uint32_t h, uint32_t is_edr);
void         bs_window_set_hotkey_cb(bs_window_t *win, bs_window_hotkey_cb_t cb, void *ctx);
void         bs_window_set_hotkeys(bs_window_t *win, const bs_window_hotkey_table_t *table);
void         bs_window_get_hotkeys(const bs_window_t *win, bs_window_hotkey_table_t *out_table);
void         bs_window_set_patron_hotkey_cb(bs_window_t *win, bs_window_patron_hotkey_cb_t cb, void *ctx);
void         bs_window_set_patron_hotkeys(bs_window_t *win, const bs_window_patron_hotkey_table_t *table);
void         bs_window_get_patron_hotkeys(const bs_window_t *win, bs_window_patron_hotkey_table_t *out_table);
void         bs_window_notify_present(bs_window_t *win, uint64_t flip_count);
void         bs_window_set_fullscreen(bs_window_t *win, uint32_t enable);
void         bs_window_set_title(bs_window_t *win, const char *utf8_title);
int          bs_window_set_app_icon_path(const char *icon_path);
void         bs_window_ensure_app_loop(bs_window_t *win);
void         bs_window_run_loop(bs_window_t *win);
void         bs_window_post_quit(bs_window_t *win);
int          bs_window_get_gamepad_state(const bs_window_t *win, uint32_t player_index,
                                         bs_gamepad_state_t *out_state);
int          bs_window_set_gamepad_rumble(bs_window_t *win, uint32_t player_index,
                                          float low_freq, float high_freq, uint32_t duration_ms);

#ifdef __cplusplus
}
#endif

#endif /* BS_WINDOW_H */
