/*
 * Blacksmith/window/src/bs_window_common.h
 * Internal shared AppKit / CFRunLoop primitives for libbs_window.a.
 *
 * Pure ObjC/C extern "C" header (zero C++ templates, zero Metal, zero Forge,
 * zero mutable globals, zero static inline functions) — imported by Swift via
 * window/src/module.modulemap.
 */
#ifndef BS_WINDOW_COMMON_H
#define BS_WINDOW_COMMON_H

#import <AppKit/AppKit.h>
#include "bs_abi_display_metrics.h"
#include "bs_abi_window_types.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Always enqueue block asynchronously onto Thread 0's CFRunLoop (common modes)
 * wrapped in @autoreleasepool, waking it via CFRunLoopWakeUp(). */
void bs_win_run_main_deferred(void (^block)(void));

/* Schedule a non-returning Thread-0 loop entry (such as [NSApp run]) outside
 * __CFRunLoopDoBlocks via a one-shot low-priority CFRunLoopTimer, so pending
 * CFRunLoopPerformBlock items on _blocks_head are never trapped behind it. */
void bs_win_run_main_loop_entry(void (^block)(void));

/* Execute block inside @autoreleasepool inline if already on Thread 0, else
 * enqueue asynchronously onto Thread 0's CFRunLoop via bs_win_run_main_deferred(). */
void bs_win_run_main_async(void (^block)(void));

/* Execute block inside @autoreleasepool inline if already on Thread 0, else
 * run synchronously on Thread 0's CFRunLoop using Bellows bs_waitword_t (never
 * dispatch_sync(dispatch_get_main_queue()) so raw CFRunLoop / Wine hosts never deadlock). */
void bs_win_run_main_sync(void (^block)(void));

/* Stop [NSApp run] and post an NSEventTypeApplicationDefined wake event at queue head. */
void bs_win_post_app_stop(void);

/* Promote NSApp to .regular activation policy on Thread 0 and apply any configured
 * game icon (BLACKSMITH_GAME_ICON_PATH or com.blacksmith.game.* bundle AppIcon.icns). */
void bs_win_activate_regular_app(void);

/* Convert an NSEvent window location to clamped (>= 0) top-left client coordinates. */
void bs_win_client_pos_from_event(NSView *view, NSEvent *event, int32_t *ox, int32_t *oy);

/* Create a standard titled/closable/miniaturizable/resizable buffered NSWindow
 * with setReleasedWhenClosed:NO and setAcceptsMouseMovedEvents:YES (+1 retained). */
NSWindow *bs_win_create_standard_nswindow(NSRect content_rect, NSString *title) NS_RETURNS_RETAINED;

/* Detach delegate/contentView, orderOut + close an NSWindow; caller releases its
 * strong reference inside @autoreleasepool, then calls bs_win_flush_windowserver(). */
void bs_win_detach_and_close_nswindow(NSWindow *window);
void bs_win_flush_windowserver(void);

/* Query CGDirectDisplayID, pixel dimensions, and refresh rate for an NSScreen. */
void bs_win_query_display_for_screen(NSScreen *sc, uint32_t *out_id,
                                     uint32_t *out_w, uint32_t *out_h, uint32_t *out_hz);

/* Atomically publish a BSDP display-state file using an explicit Temper GPU label
 * when non-NULL/non-empty (falling back to Bellows bs_os_cpu_brand otherwise). */
void bs_win_publish_display_state_labeled(const char *path,
                                          const bs_display_metrics_t *metrics,
                                          const char *gpu_label);

/* Opaque per-view custom RGBA NSCursor LRU cache (NSCalibratedRGBColorSpace, Bellows host memory). */
typedef struct bs_win_cursor_cache bs_win_cursor_cache_t;
bs_win_cursor_cache_t *bs_win_cursor_cache_create(void);
void                   bs_win_cursor_cache_destroy(bs_win_cursor_cache_t *cache);
NSCursor              *bs_win_cursor_cache_acquire(bs_win_cursor_cache_t *cache,
                                                   uint32_t w, uint32_t h,
                                                   uint32_t hot_x, uint32_t hot_y,
                                                   const uint8_t *rgba, size_t rgba_bytes,
                                                   uint32_t *out_nza) NS_RETURNS_RETAINED;

/* Dynamic Nibbler / HUD hotkey defaults, validated copy, modifier normalization, and exact matcher. */
void     bs_win_hotkeys_init_defaults(bs_window_hotkey_table_t *out);
void     bs_win_hotkeys_copy_validated(bs_window_hotkey_table_t *dst,
                                       const bs_window_hotkey_table_t *src);
uint16_t bs_win_mods_from_nsevent_flags(uintptr_t raw_flags);
uint32_t bs_win_hotkeys_match(const bs_window_hotkey_table_t *table,
                              uint16_t keycode, uint16_t mods);
void    *bs_win_patron_hotkeys_alloc(void);
void     bs_win_patron_hotkeys_free(void *table);
void     bs_win_patron_hotkeys_init(void *out);
void     bs_win_patron_hotkeys_copy_validated(void *dst, const void *src);
int      bs_win_patron_hotkeys_match(const void *table,
                                     uint16_t keycode, uint16_t mods,
                                     bs_patron_hotkey_event_t *out_ev);

#ifdef __cplusplus
}
#endif

#endif /* BS_WINDOW_COMMON_H */
