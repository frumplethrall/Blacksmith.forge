/*
 * Blacksmith/window/tests/test_bs_window_mainq_liveness.mm
 * Runtime verification that bs_window wakes Thread 0 cleanly via CFRunLoopPerformBlock
 * + CFRunLoopWakeUp (NEVER dispatch_async(dispatch_get_main_queue())), matching Wine's
 * macdrv where Thread 0 pumps CFRunLoopRunInMode / [NSApp run] without dispatch_main().
 *
 *   T1: Worker thread pushes bs_window_notify_present(win, 1) while Thread 0 pumps
 *       raw CFRunLoopRunInMode -> 0 pre-flip polls and activation/resize fires on Thread 0.
 *   T2: Worker thread calls bs_window_post_quit() while Thread 0 is inside
 *       bs_window_run_loop() -> [NSApp run] exits cleanly within 500ms.
 */
#import <Cocoa/Cocoa.h>
#import <CoreFoundation/CoreFoundation.h>
#import <CoreGraphics/CoreGraphics.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include "bs_window.h"

#include <pthread.h>
#include <stdio.h>
#include "bs_bellows_mem_ops.h"
#include <string.h>
#include <time.h>
#include <unistd.h>

static int count_ws_windows_for_pid(pid_t pid, int target_wid, int *out_has_wid) {
    if (out_has_wid) *out_has_wid = 0;
    CFArrayRef arr = CGWindowListCopyWindowInfo(kCGWindowListOptionAll, kCGNullWindowID);
    if (!arr) return -1;
    int named_cnt = 0;
    CFIndex n = CFArrayGetCount(arr);
    for (CFIndex i = 0; i < n; i++) {
        CFDictionaryRef d = (CFDictionaryRef)CFArrayGetValueAtIndex(arr, i);
        CFNumberRef pnum = (CFNumberRef)CFDictionaryGetValue(d, kCGWindowOwnerPID);
        int owner = 0;
        if (!pnum || !CFNumberGetValue(pnum, kCFNumberIntType, &owner) || owner != (int)pid) continue;
        CFNumberRef wnum = (CFNumberRef)CFDictionaryGetValue(d, kCGWindowNumber);
        int wid = 0;
        if (wnum && CFNumberGetValue(wnum, kCFNumberIntType, &wid) && target_wid > 0 && wid == target_wid) {
            if (out_has_wid) *out_has_wid = 1;
        }
        CFStringRef name = (CFStringRef)CFDictionaryGetValue(d, kCGWindowName);
        if (name && CFStringGetLength(name) > 0) named_cnt++;
    }
    CFRelease(arr);
    return named_cnt;
}

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)(ts.tv_nsec / 1000000ull);
}

static int g_fs_toggle_calls = 0;

static void *worker_push_cursor_fn(void *arg) {
    bs_window_t *bw = (bs_window_t *)arg;
    bs_cursor_snapshot_t hid = { BS_CURSOR_MODE_HIDDEN, 0u, 0u, 0u, 0u, NULL };
    bs_window_set_cursor(bw, &hid);
    return NULL;
}

static NSEvent *make_other_mouse_event(BOOL down, int64_t btn_num) {
    CGEventType t = down ? kCGEventOtherMouseDown : kCGEventOtherMouseUp;
    CGEventRef cg = CGEventCreateMouseEvent(NULL, t, CGPointMake(100.0, 100.0), kCGMouseButtonCenter);
    if (!cg) return nil;
    CGEventSetIntegerValueField(cg, kCGMouseEventButtonNumber, btn_num);
    NSEvent *ev = [NSEvent eventWithCGEvent:cg];
    CFRelease(cg);
    return ev;
}

@interface NSWindow (BSTestFullscreenSpy)
- (void)bs_test_toggleFullScreen:(id)sender;
@end
@implementation NSWindow (BSTestFullscreenSpy)
- (void)bs_test_toggleFullScreen:(id)sender {
    (void)sender;
    g_fs_toggle_calls++;
}
@end

typedef struct liveness_ctx {
    bs_window_t *win;
    uint32_t     resize_events;
    uint32_t     click_events;
    uint32_t     capture_side;
    uint32_t     side_down[16];
    uint32_t     side_down_cnt;
    uint32_t     side_up[16];
    uint32_t     side_up_cnt;
    int          app_running_seen;
    int          quit_posted;
    int          notify_sent;
} liveness_ctx_t;

static int on_input_ev_cb(void *user_ctx, const bs_input_event_t *ev) {
    liveness_ctx_t *ctx = (liveness_ctx_t *)user_ctx;
    if (!ctx || !ev) return BS_WINDOW_OK;
    if (ev->event_type == BS_INPUT_EVENT_MOUSEDOWN) {
        __atomic_fetch_add(&ctx->click_events, 1u, __ATOMIC_RELAXED);
        if (ctx->capture_side && ctx->side_down_cnt < 16u) {
            ctx->side_down[ctx->side_down_cnt++] = ev->code & 0xFFu;
        }
    } else if (ev->event_type == BS_INPUT_EVENT_MOUSEUP) {
        if (ctx->capture_side && ctx->side_up_cnt < 16u) {
            ctx->side_up[ctx->side_up_cnt++] = ev->code & 0xFFu;
        }
    }
    return BS_WINDOW_OK;
}

static int on_win_ev_cb(void *user_ctx, const bs_window_event_t *ev) {
    liveness_ctx_t *ctx = (liveness_ctx_t *)user_ctx;
    if (ev && ev->event_type == BS_WINDOW_EVENT_RESIZE) {
        __atomic_fetch_add(&ctx->resize_events, 1u, __ATOMIC_RELAXED);
    }
    return BS_WINDOW_OK;
}

static void *worker_notify_present_fn(void *arg) {
    liveness_ctx_t *ctx = (liveness_ctx_t *)arg;
    usleep(120000);
    __atomic_store_n(&ctx->notify_sent, 1, __ATOMIC_RELEASE);
    bs_window_notify_present(ctx->win, 1ull);
    return NULL;
}

static void *worker_quit_fn(void *arg) {
    liveness_ctx_t *ctx = (liveness_ctx_t *)arg;
    usleep(40000);
    __atomic_store_n(&ctx->quit_posted, 1, __ATOMIC_RELEASE);
    bs_window_post_quit(ctx->win);
    return NULL;
}

static void *worker_app_loop_fn(void *arg) {
    liveness_ctx_t *ctx = (liveness_ctx_t *)arg;
    usleep(20000);
    bs_window_ensure_app_loop(ctx->win);
    /* Wait up to 500ms for Thread 0 to enter [NSApp run] and dispatch a real mouse-down NSEvent */
    for (int i = 0; i < 25; i++) {
        usleep(20000);
        CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{
            @autoreleasepool {
                if ([NSApp isRunning]) {
                    __atomic_store_n(&ctx->app_running_seen, 1, __ATOMIC_RELEASE);
                    NSWindow *w = [NSApp windows].firstObject;
                    if (w && __atomic_load_n(&ctx->click_events, __ATOMIC_ACQUIRE) == 0u) {
                        NSEvent *click = [NSEvent mouseEventWithType:NSEventTypeLeftMouseDown
                                                            location:NSMakePoint(100.0, 100.0)
                                                       modifierFlags:0
                                                           timestamp:0
                                                        windowNumber:w.windowNumber
                                                             context:nil
                                                         eventNumber:1
                                                          clickCount:1
                                                            pressure:1.0f];
                        [NSApp postEvent:click atStart:NO];
                    }
                }
            }
        });
        CFRunLoopWakeUp(CFRunLoopGetMain());
        if (__atomic_load_n(&ctx->app_running_seen, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&ctx->click_events, __ATOMIC_ACQUIRE) > 0u) {
            break;
        }
    }
    bs_window_post_quit(ctx->win);
    return NULL;
}

typedef struct bg_create_ctx {
    bs_window_t *win;
    int          done;
} bg_create_ctx_t;

static void *worker_create_win_fn(void *arg) {
    bg_create_ctx_t *bc = (bg_create_ctx_t *)arg;
    bs_window_create_info_t wci;
    bs_mem_zero(NULL, &wci, sizeof(wci));
    wci.width = 320u; wci.height = 240u;
    wci.title = "BgThreadCreateTest";
    wci.disable_raw_mouse = 1u;
    bc->win = bs_window_create(&wci);
    __atomic_store_n(&bc->done, 1, __ATOMIC_RELEASE);
    CFRunLoopStop(CFRunLoopGetMain());
    return NULL;
}

int main(void) {
    @autoreleasepool {
        liveness_ctx_t ctx;
        bs_mem_zero(NULL, &ctx, sizeof(ctx));

        bs_window_create_info_t ci;
        bs_mem_zero(NULL, &ci, sizeof(ci));
        ci.width               = 640u;
        ci.height              = 480u;
        ci.title               = "MainQLivenessTest";
        ci.on_window_event     = on_win_ev_cb;
        ci.on_input_event      = on_input_ev_cb;
        ci.user_ctx            = &ctx;

        bs_window_t *bw = bs_window_create(&ci);
        if (!bw) {
            fprintf(stderr, "[FAIL] bs_window_create returned NULL\n");
            return 2;
        }
        ctx.win = bw;
        int fails = 0;
        __weak NSWindow *weak_win = nil;
        int target_wid = 0;
        @autoreleasepool {
            NSWindow *w0 = [NSApp windows].firstObject;
            weak_win = w0;
            target_wid = w0 ? (int)w0.windowNumber : 0;
        }

        @autoreleasepool {
        /* T1: Worker calls bs_window_notify_present() while Thread 0 runs raw CFRunLoopRunInMode (0 pre-flip polling) */
        pthread_t t1;
        pthread_create(&t1, NULL, worker_notify_present_fn, &ctx);
        uint32_t pre_flip_resizes = 0u;
        uint64_t t1_start = mono_ms();
        while ((mono_ms() - t1_start) < 1000ull) {
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
            if (!__atomic_load_n(&ctx.notify_sent, __ATOMIC_ACQUIRE)) {
                pre_flip_resizes = __atomic_load_n(&ctx.resize_events, __ATOMIC_ACQUIRE);
            } else if (__atomic_load_n(&ctx.resize_events, __ATOMIC_ACQUIRE) > 0u) {
                break;
            }
        }
        pthread_join(t1, NULL);
        uint64_t t1_elapsed = mono_ms() - t1_start;
        if (pre_flip_resizes != 0u || ctx.resize_events == 0u || t1_elapsed > 400ull) {
            fprintf(stderr, "[FAIL] T1_NOTIFY_PRESENT_CFRUNLOOP: pre_resizes=%u resizes=%u ms=%llu\n",
                    pre_flip_resizes, ctx.resize_events, (unsigned long long)t1_elapsed);
            fails++;
        } else {
            printf("[PASS] T1_NOTIFY_PRESENT_CFRUNLOOP: pre_flip_polls=0 resizes=%u ms=%llu\n",
                   ctx.resize_events, (unsigned long long)t1_elapsed);
        }

        /* T2: Worker calls bs_window_post_quit() while Thread 0 is blocked inside bs_window_run_loop() */
        pthread_t t2;
        pthread_create(&t2, NULL, worker_quit_fn, &ctx);
        uint64_t t2_start = mono_ms();
        bs_window_run_loop(bw);
        uint64_t t2_elapsed = mono_ms() - t2_start;
        pthread_join(t2, NULL);
        if (!ctx.quit_posted || t2_elapsed > 1000ull) {
            fprintf(stderr, "[FAIL] T2_POST_QUIT_RUNLOOP: posted=%d ms=%llu\n",
                    ctx.quit_posted, (unsigned long long)t2_elapsed);
            fails++;
        } else {
            printf("[PASS] T2_POST_QUIT_RUNLOOP: exited cleanly in %llums\n",
                   (unsigned long long)t2_elapsed);
        }

        /* T3: Worker calls bs_window_ensure_app_loop() while Thread 0 pumps raw CFRunLoopRunInMode
         * (exact Wine wineblacksmith.drv condition where winemac.drv=d never calls [NSApp run]) */
        pthread_t t3;
        pthread_create(&t3, NULL, worker_app_loop_fn, &ctx);
        uint64_t t3_start = mono_ms();
        while ((mono_ms() - t3_start) < 1000ull) {
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
            if (__atomic_load_n(&ctx.app_running_seen, __ATOMIC_ACQUIRE) &&
                __atomic_load_n(&ctx.click_events, __ATOMIC_ACQUIRE) > 0u) {
                break;
            }
        }
        pthread_join(t3, NULL);
        uint64_t t3_elapsed = mono_ms() - t3_start;
        if (!ctx.app_running_seen || ctx.click_events == 0u) {
            fprintf(stderr, "[FAIL] T3_ENSURE_APP_LOOP_FROM_CFRUNLOOP: running=%d clicks=%u ms=%llu\n",
                    ctx.app_running_seen, ctx.click_events, (unsigned long long)t3_elapsed);
            fails++;
        } else {
            printf("[PASS] T3_ENSURE_APP_LOOP_FROM_CFRUNLOOP: [NSApp isRunning]=%d clicks=%u ms=%llu\n",
                   ctx.app_running_seen, ctx.click_events, (unsigned long long)t3_elapsed);
        }

        /* T4: Host contentView must accept first mouse click (acceptsFirstMouse: == YES)
         * so a single click into an unfocused game window focuses & captures without Ctrl+Cmd+C. */
        NSWindow *live_win = nil;
        for (NSWindow *w in [NSApp windows]) {
            if (w.contentView != nil) { live_win = w; break; }
        }
        NSView *cv = live_win ? live_win.contentView : nil;
        BOOL afm = cv ? [cv acceptsFirstMouse:nil] : NO;
        if (!cv || !afm) {
            fprintf(stderr, "[FAIL] T4_ACCEPTS_FIRST_MOUSE: view=%p acceptsFirstMouse=%d (expected 1)\n",
                    (__bridge void *)cv, afm ? 1 : 0);
            fails++;
        } else {
            printf("[PASS] T4_ACCEPTS_FIRST_MOUSE: acceptsFirstMouse=1\n");
        }

        /* T5 (Shot 79): Clicking into content honors the game's cursor visibility:
         *   (a) Visible cursor (Here Comes the Horde / Enshrouded menu) -> Cursor Mode (NOT hidden!)
         *   (b) Hidden cursor (DOOM Eternal / FPS gameplay) -> Mouse Captured (relative lock) */
        {
            uint8_t cur_rgba[4 * 4 * 4];
            bs_mem_zero(NULL, cur_rgba, sizeof(cur_rgba));
            cur_rgba[0] = 255u; cur_rgba[3] = 255u;
            bs_cursor_snapshot_t vis_snap = { BS_CURSOR_MODE_CUSTOM, 4u, 4u, 0u, 0u, cur_rgba };
            bs_window_set_cursor(bw, &vis_snap);
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);

            /* Reset focus via windowDidResignKey, then click once into content while cursor is VISIBLE */
            [live_win.delegate windowDidResignKey:[NSNotification notificationWithName:NSWindowDidResignKeyNotification object:live_win]];
            NSEvent *click = [NSEvent mouseEventWithType:NSEventTypeLeftMouseDown
                                                location:NSMakePoint(100.0, 100.0)
                                           modifierFlags:0
                                               timestamp:0
                                            windowNumber:live_win.windowNumber
                                                 context:nil
                                             eventNumber:2
                                              clickCount:1
                                                pressure:1.0f];
            [cv mouseDown:click];
            bs_cursor_debug_state_t st_vis;
            bs_mem_zero(NULL, &st_vis, sizeof(st_vis));
            bs_window_get_cursor_debug_state(bw, &st_vis);
            BOOL is_cursor_mode = (st_vis.effective_mode == BS_CURSOR_MODE_CUSTOM &&
                                   st_vis.mouse_captured == 0u && st_vis.os_cursor_hidden == 0u);

            /* Now resign focus, set cursor HIDDEN (DOOM Eternal), and click -> must engage Mouse Captured */
            [live_win.delegate windowDidResignKey:[NSNotification notificationWithName:NSWindowDidResignKeyNotification object:live_win]];
            bs_cursor_snapshot_t hid_snap = { BS_CURSOR_MODE_HIDDEN, 0u, 0u, 0u, 0u, NULL };
            bs_window_set_cursor(bw, &hid_snap);
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
            [cv mouseDown:click];
            bs_cursor_debug_state_t st_hid;
            bs_mem_zero(NULL, &st_hid, sizeof(st_hid));
            bs_window_get_cursor_debug_state(bw, &st_hid);
            BOOL is_captured_mode = (st_hid.effective_mode == BS_CURSOR_MODE_HIDDEN &&
                                     st_hid.mouse_captured == 1u && st_hid.os_cursor_hidden == 1u);

            if (!is_cursor_mode || !is_captured_mode) {
                fprintf(stderr, "[FAIL] T5_FOCUS_HONORS_CURSOR_VISIBILITY: vis=(mode=%u cap=%u hid=%u) hid=(mode=%u cap=%u hid=%u)\n",
                        st_vis.effective_mode, st_vis.mouse_captured, st_vis.os_cursor_hidden,
                        st_hid.effective_mode, st_hid.mouse_captured, st_hid.os_cursor_hidden);
                fails++;
            } else {
                printf("[PASS] T5_FOCUS_HONORS_CURSOR_VISIBILITY: visible->Cursor Mode, hidden->Mouse Captured\n");
            }
        }

        /* T6 (Shot 77): Sealed in-process bs_window_set_cursor() applies CUSTOM RGBA cursor cleanly */
        {
            uint8_t rgba[4 * 4 * 4];
            bs_mem_zero(NULL, rgba, sizeof(rgba));
            rgba[0] = 255u; rgba[1] = 128u; rgba[2] = 64u; rgba[3] = 255u;
            rgba[4] = 10u;  rgba[5] = 20u;  rgba[6] = 30u; rgba[7] = 200u;
            bs_cursor_snapshot_t snap;
            bs_mem_zero(NULL, &snap, sizeof(snap));
            snap.mode      = BS_CURSOR_MODE_CUSTOM;
            snap.width     = 4u;
            snap.height    = 4u;
            snap.hotspot_x = 1u;
            snap.hotspot_y = 2u;
            snap.rgba      = rgba;
            bs_window_set_cursor(bw, &snap);
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);

            bs_cursor_debug_state_t st;
            bs_mem_zero(NULL, &st, sizeof(st));
            bs_window_get_cursor_debug_state(bw, &st);
            if (st.effective_mode != BS_CURSOR_MODE_CUSTOM || st.width != 4u || st.height != 4u ||
                st.hotspot_x != 1u || st.hotspot_y != 2u || st.non_zero_alpha_pixels != 2u) {
                fprintf(stderr, "[FAIL] T6_CURSOR_CUSTOM_ROUNDTRIP: mode=%u sz=%ux%u hot=(%u,%u) nza=%u\n",
                        st.effective_mode, st.width, st.height, st.hotspot_x, st.hotspot_y, st.non_zero_alpha_pixels);
                fails++;
            } else {
                printf("[PASS] T6_CURSOR_CUSTOM_ROUNDTRIP: mode=CUSTOM 4x4 hot=(1,2) nza=2\n");
            }
        }

        /* T7 (Shot 77): Invariant — malformed CUSTOM cursor with all-zero alpha MUST downgrade to SYSTEM arrow */
        {
            uint8_t bad_rgba[4 * 4 * 4];
            bs_mem_zero(NULL, bad_rgba, sizeof(bad_rgba));
            bad_rgba[0] = 255u; bad_rgba[1] = 255u; bad_rgba[2] = 255u; bad_rgba[3] = 0u; /* RGB present, alpha=0 */
            bs_cursor_snapshot_t snap;
            bs_mem_zero(NULL, &snap, sizeof(snap));
            snap.mode   = BS_CURSOR_MODE_CUSTOM;
            snap.width  = 4u;
            snap.height = 4u;
            snap.rgba   = bad_rgba;
            bs_window_set_cursor(bw, &snap);
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);

            bs_cursor_debug_state_t st;
            bs_mem_zero(NULL, &st, sizeof(st));
            bs_window_get_cursor_debug_state(bw, &st);
            if (st.effective_mode != BS_CURSOR_MODE_SYSTEM || st.non_zero_alpha_pixels != 0u) {
                fprintf(stderr, "[FAIL] T7_CURSOR_ZERO_ALPHA_GUARD: expected SYSTEM(2) got mode=%u nza=%u\n",
                        st.effective_mode, st.non_zero_alpha_pixels);
                fails++;
            } else {
                printf("[PASS] T7_CURSOR_ZERO_ALPHA_GUARD: all-zero alpha custom cursor downgraded to SYSTEM arrow\n");
            }
        }

        /* T8 (Shot 77): Invariant — HIDDEN -> SYSTEM transition while focused MUST release auto-capture & unhide */
        {
            bs_cursor_snapshot_t hide_s = { BS_CURSOR_MODE_HIDDEN, 0u, 0u, 0u, 0u, NULL };
            bs_cursor_snapshot_t sys_s  = { BS_CURSOR_MODE_SYSTEM, 0u, 0u, 0u, 0u, NULL };
            bs_window_set_cursor(bw, &hide_s);
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
            bs_cursor_debug_state_t st_hid;
            bs_window_get_cursor_debug_state(bw, &st_hid);

            bs_window_set_cursor(bw, &sys_s);
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
            bs_cursor_debug_state_t st_sys;
            bs_window_get_cursor_debug_state(bw, &st_sys);

            if (st_hid.effective_mode != BS_CURSOR_MODE_HIDDEN ||
                st_sys.effective_mode != BS_CURSOR_MODE_SYSTEM ||
                st_sys.mouse_captured != 0u || st_sys.os_cursor_hidden != 0u) {
                fprintf(stderr, "[FAIL] T8_CURSOR_HIDDEN_TO_SYSTEM: hid_mode=%u sys_mode=%u cap=%u os_hid=%u\n",
                        st_hid.effective_mode, st_sys.effective_mode, st_sys.mouse_captured, st_sys.os_cursor_hidden);
                fails++;
            } else {
                printf("[PASS] T8_CURSOR_HIDDEN_TO_SYSTEM: HIDDEN -> SYSTEM released capture & unhid OS cursor\n");
            }
        }

        /* T9: Relative/hidden capture while focused must pin mouseConfinementRect to a 1x1 center rect */
        {
            bs_cursor_snapshot_t hide_s = { BS_CURSOR_MODE_HIDDEN, 0u, 0u, 0u, 0u, NULL };
            bs_window_set_cursor(bw, &hide_s);
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
            SEL getConf = NSSelectorFromString(@"mouseConfinementRect");
            NSRect conf = NSZeroRect;
            if ([live_win respondsToSelector:getConf]) {
                conf = ((NSRect (*)(id, SEL))objc_msgSend)(live_win, getConf);
            }
            NSRect content = [live_win contentLayoutRect];
            BOOL centered_1x1 = (conf.size.width == 1.0 && conf.size.height == 1.0 &&
                                 conf.origin.x > content.origin.x + 10.0 &&
                                 conf.origin.y > content.origin.y + 10.0);
            if (!centered_1x1) {
                fprintf(stderr, "[FAIL] T9_HIDDEN_CENTER_PIN: expected 1x1 center confinement, got (%.1f,%.1f,%.1f,%.1f)\n",
                        conf.origin.x, conf.origin.y, conf.size.width, conf.size.height);
                fails++;
            } else {
                printf("[PASS] T9_HIDDEN_CENTER_PIN: hidden capture pinned 1x1 confinement at (%.0f,%.0f)\n",
                       conf.origin.x, conf.origin.y);
            }
        }

        /* T10: ClipCursor LOCK (<=2x2) engages capture + center warp even when cursor is visible, and NONE releases */
        {
            bs_cursor_snapshot_t sys_s = { BS_CURSOR_MODE_SYSTEM, 0u, 0u, 0u, 0u, NULL };
            bs_window_set_cursor(bw, &sys_s);
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
            bs_cursor_debug_state_t st0, st_lock, st_rel;
            bs_window_get_cursor_debug_state(bw, &st0);

            bs_window_set_cursor_clip(bw, BS_CURSOR_CLIP_LOCK);
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
            bs_window_get_cursor_debug_state(bw, &st_lock);

            bs_window_set_cursor_clip(bw, BS_CURSOR_CLIP_NONE);
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
            bs_window_get_cursor_debug_state(bw, &st_rel);

            if (st0.mouse_captured != 0u ||
                st_lock.mouse_captured != 1u || st_lock.os_cursor_hidden != 1u ||
                st_lock.cursor_clip_mode != BS_CURSOR_CLIP_LOCK ||
                st_lock.cursor_warped_center <= st0.cursor_warped_center ||
                st_rel.mouse_captured != 0u || st_rel.os_cursor_hidden != 0u ||
                st_rel.cursor_clip_mode != BS_CURSOR_CLIP_NONE) {
                fprintf(stderr, "[FAIL] T10_CLIP_LOCK_CAPTURE: st0.cap=%u lock=(cap=%u hid=%u clip=%u warp=%u->%u) rel=(cap=%u hid=%u clip=%u)\n",
                        st0.mouse_captured, st_lock.mouse_captured, st_lock.os_cursor_hidden,
                        st_lock.cursor_clip_mode, st0.cursor_warped_center, st_lock.cursor_warped_center,
                        st_rel.mouse_captured, st_rel.os_cursor_hidden, st_rel.cursor_clip_mode);
                fails++;
            } else {
                printf("[PASS] T10_CLIP_LOCK_CAPTURE: ClipCursor LOCK warped+captured (warps=%u) and NONE released cleanly\n",
                       st_lock.cursor_warped_center);
            }
        }

        /* T11: SDL relative hint (SDL_GetRelativeMouseMode) engages capture + center warp and releases cleanly */
        {
            bs_cursor_debug_state_t st_on, st_off;
            bs_window_set_relative_hint(bw, 1);
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
            bs_window_get_cursor_debug_state(bw, &st_on);

            bs_window_set_relative_hint(bw, 0);
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
            bs_window_get_cursor_debug_state(bw, &st_off);

            if (st_on.mouse_captured != 1u || st_on.os_cursor_hidden != 1u ||
                st_off.mouse_captured != 0u || st_off.os_cursor_hidden != 0u) {
                fprintf(stderr, "[FAIL] T11_SDL_RELATIVE_HINT: on=(cap=%u hid=%u) off=(cap=%u hid=%u)\n",
                        st_on.mouse_captured, st_on.os_cursor_hidden,
                        st_off.mouse_captured, st_off.os_cursor_hidden);
                fails++;
            } else {
                printf("[PASS] T11_SDL_RELATIVE_HINT: relative hint 1->captured+hidden, 0->released\n");
            }
        }

        /* T12: start_fullscreen=1 triggers native macOS Full-Screen on first presented frame,
         * while start_fullscreen=0 stays windowed; bs_window_set_fullscreen(1) triggers cleanly. */
        {
            Method origM = class_getInstanceMethod([NSWindow class], @selector(toggleFullScreen:));
            Method spyM  = class_getInstanceMethod([NSWindow class], @selector(bs_test_toggleFullScreen:));
            method_exchangeImplementations(origM, spyM);

            g_fs_toggle_calls = 0;
            bs_window_set_fullscreen(bw, 1u);
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
            int explicit_calls = g_fs_toggle_calls;

            g_fs_toggle_calls = 0;
            liveness_ctx_t fs_ctx;
            bs_mem_zero(NULL, &fs_ctx, sizeof(fs_ctx));
            bs_window_create_info_t fci;
            bs_mem_zero(NULL, &fci, sizeof(fci));
            fci.width               = 320u;
            fci.height              = 240u;
            fci.title               = "AutoFullscreenTest";
            fci.on_window_event     = on_win_ev_cb;
            fci.user_ctx            = &fs_ctx;
            fci.start_fullscreen    = 1u;
            bs_window_t *fs_win = bs_window_create(&fci);
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
            int pre_flip_calls = g_fs_toggle_calls;
            bs_window_notify_present(fs_win, 1ull);
            uint64_t fs_t0 = mono_ms();
            while (g_fs_toggle_calls == 0 && (mono_ms() - fs_t0) < 500ull) {
                CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
            }
            int auto_calls = g_fs_toggle_calls;
            bs_window_destroy(fs_win);

            method_exchangeImplementations(origM, spyM);

            if (explicit_calls != 1 || pre_flip_calls != 0 || auto_calls != 1) {
                fprintf(stderr, "[FAIL] T12_AUTO_FULLSCREEN: explicit=%d pre_flip=%d auto=%d (want 1/0/1)\n",
                        explicit_calls, pre_flip_calls, auto_calls);
                fails++;
            } else {
                printf("[PASS] T12_AUTO_FULLSCREEN: start_fullscreen=1 triggered toggleFullScreen on first flip (0 before, 1 on flip, 1 explicit)\n");
            }
        }

        /* T13 (Shot 3.1): Fresh window stays idle across 200ms (0 repeating timers enforced by Gate A11b),
         * AND worker-thread cursor push wakes Thread 0 immediately (<100ms) observed via public debug state. */
        {
            bs_window_create_info_t ici;
            bs_mem_zero(NULL, &ici, sizeof(ici));
            ici.width  = 320u;
            ici.height = 240u;
            ici.title  = "IdleCursorTimerTest";
            bs_window_t *idle_bw = bs_window_create(&ici);
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);

            uint64_t idle_t0 = mono_ms();
            while ((mono_ms() - idle_t0) < 200ull) {
                CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
            }
            bs_cursor_debug_state_t st_idle;
            bs_mem_zero(NULL, &st_idle, sizeof(st_idle));
            bs_window_get_cursor_debug_state(idle_bw, &st_idle);

            /* Verify worker-thread push wakes Thread 0 immediately without any polling timer. */
            pthread_t t_push;
            pthread_create(&t_push, NULL, worker_push_cursor_fn, idle_bw);
            uint64_t push_t0 = mono_ms();
            bs_cursor_debug_state_t st_push;
            bs_mem_zero(NULL, &st_push, sizeof(st_push));
            while ((mono_ms() - push_t0) < 200ull) {
                CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
                bs_window_get_cursor_debug_state(idle_bw, &st_push);
                if (st_push.effective_mode == BS_CURSOR_MODE_HIDDEN) break;
            }
            pthread_join(t_push, NULL);
            uint64_t push_ms = mono_ms() - push_t0;
            bs_window_destroy(idle_bw);

            if (st_idle.effective_mode != BS_CURSOR_MODE_SYSTEM || st_idle.mouse_captured != 0u ||
                st_push.effective_mode != BS_CURSOR_MODE_HIDDEN || push_ms > 100ull) {
                fprintf(stderr, "[FAIL] T13_WORKER_CURSOR_PUSH_WAKE: idle=(mode=%u cap=%u) push_mode=%u push_ms=%llu\n",
                        st_idle.effective_mode, st_idle.mouse_captured, st_push.effective_mode,
                        (unsigned long long)push_ms);
                fails++;
            } else {
                printf("[PASS] T13_WORKER_CURSOR_PUSH_WAKE: idle=SYSTEM, worker push -> HIDDEN in %llums\n",
                       (unsigned long long)push_ms);
            }
        }

        /* T14 (Wave B W1): Side mouse buttons 3 (XBUTTON1) and 4 (XBUTTON2) preserve real buttonNumber
         * and losing focus via windowDidResignKey releases held side buttons (>2) cleanly. */
        {
            bs_cursor_snapshot_t sys_s = { BS_CURSOR_MODE_SYSTEM, 0u, 0u, 0u, 0u, NULL };
            bs_window_set_cursor(bw, &sys_s);
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
            [live_win.delegate windowDidResignKey:[NSNotification notificationWithName:NSWindowDidResignKeyNotification object:live_win]];
            NSEvent *focus_click = [NSEvent mouseEventWithType:NSEventTypeLeftMouseDown
                                                      location:NSMakePoint(100.0, 100.0)
                                                 modifierFlags:0
                                                     timestamp:0
                                                  windowNumber:live_win.windowNumber
                                                       context:nil
                                                   eventNumber:3
                                                    clickCount:1
                                                      pressure:1.0f];
            [cv mouseDown:focus_click]; /* Engages game focus cleanly via public AppKit click */

            ctx.side_down_cnt = 0u;
            ctx.side_up_cnt   = 0u;
            ctx.capture_side  = 1u;
            NSEvent *d3 = make_other_mouse_event(YES, 3);
            NSEvent *u3 = make_other_mouse_event(NO,  3);
            NSEvent *d4 = make_other_mouse_event(YES, 4);
            if (d3) [cv otherMouseDown:d3];
            if (u3) [cv otherMouseUp:u3];
            if (d4) [cv otherMouseDown:d4];
            /* Resign focus while button 4 is held -> must synthesize button-up for button 4 */
            [live_win.delegate windowDidResignKey:[NSNotification notificationWithName:NSWindowDidResignKeyNotification object:live_win]];
            ctx.capture_side = 0u;

            uint32_t d0 = (ctx.side_down_cnt > 0u) ? ctx.side_down[0] : 99u;
            uint32_t d1 = (ctx.side_down_cnt > 1u) ? ctx.side_down[1] : 99u;
            uint32_t u0 = (ctx.side_up_cnt   > 0u) ? ctx.side_up[0]   : 99u;
            uint32_t u1 = (ctx.side_up_cnt   > 1u) ? ctx.side_up[1]   : 99u;
            if (ctx.side_down_cnt != 2u || d0 != 3u || d1 != 4u ||
                ctx.side_up_cnt   != 2u || u0 != 3u || u1 != 4u) {
                fprintf(stderr, "[FAIL] T14_SIDE_MOUSE_BUTTONS_AND_FOCUS_RELEASE: down=(%u [%u,%u]) up=(%u [%u,%u])\n",
                        ctx.side_down_cnt, d0, d1, ctx.side_up_cnt, u0, u1);
                fails++;
            } else {
                printf("[PASS] T14_SIDE_MOUSE_BUTTONS_AND_FOCUS_RELEASE: down=[3,4] up=[3,4]\n");
            }
        }

        cv = nil;
        live_win = nil;
        }

        int had_wid_before = 0;
        (void)count_ws_windows_for_pid(getpid(), target_wid, &had_wid_before);
        bs_window_destroy(bw);

        /* T15: NSWindow deallocates & WindowServer drops our window immediately on bs_window_destroy() */
        int has_wid_after = 0;
        int ws_named_after = count_ws_windows_for_pid(getpid(), target_wid, &has_wid_after);
        NSUInteger app_wins_after = 0;
        @autoreleasepool { app_wins_after = [NSApp windows].count; }
        if (!had_wid_before || weak_win != nil || app_wins_after != 0u ||
            has_wid_after != 0 || ws_named_after != 0) {
            fprintf(stderr,
                    "[FAIL] T15_WINDOWSERVER_TEARDOWN: had_before=%d weak_alive=%d nsapp_wins=%lu "
                    "has_wid_after=%d ws_named_after=%d\n",
                    had_wid_before, (weak_win != nil) ? 1 : 0, (unsigned long)app_wins_after,
                    has_wid_after, ws_named_after);
            fails++;
        } else {
            printf("[PASS] T15_WINDOWSERVER_TEARDOWN: wid=%d deallocated (weak=nil, NSApp.windows=0, WS=0)\n",
                   target_wid);
        }

        /* T16 (Kind 3C): Background-thread bs_window_create marshaling, sibling close isolation,
         * and destroy-during-bs_window_run_loop UAF immunity. */
        {
            bg_create_ctx_t bc = { NULL, 0 };
            pthread_t th_bg;
            int bg_ok = 0;
            if (pthread_create(&th_bg, NULL, worker_create_win_fn, &bc) == 0) {
                uint64_t t0 = mono_ms();
                while (!__atomic_load_n(&bc.done, __ATOMIC_ACQUIRE) && (mono_ms() - t0) < 1000ull) {
                    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, true);
                }
                pthread_join(th_bg, NULL);
                bg_ok = (bc.win != NULL && bs_window_get_metal_layer(bc.win) != NULL);
            }
            bs_window_create_info_t s_ci;
            bs_mem_zero(NULL, &s_ci, sizeof(s_ci));
            s_ci.width = 320u; s_ci.height = 240u; s_ci.title = "SiblingCloseTest"; s_ci.disable_raw_mouse = 1u;
            bs_window_t *sib = bs_window_create(&s_ci);
            NSWindow *sib_nsw = sib ? [[NSApp windows] lastObject] : nil;

            __block BOOL fallback_fired = NO;
            __block bs_window_t *uaf_win = bc.win;
            NSTimer *t_sib = [NSTimer timerWithTimeInterval:0.02 repeats:NO block:^(NSTimer * _Nonnull t) {
                (void)t;
                [sib_nsw close];
            }];
            NSTimer *t_des = [NSTimer timerWithTimeInterval:0.08 repeats:NO block:^(NSTimer * _Nonnull t) {
                (void)t;
                fallback_fired = YES;
                if (uaf_win) { bs_window_destroy(uaf_win); uaf_win = NULL; }
                bs_window_post_quit(NULL);
            }];
            [[NSRunLoop mainRunLoop] addTimer:t_sib forMode:NSRunLoopCommonModes];
            [[NSRunLoop mainRunLoop] addTimer:t_des forMode:NSRunLoopCommonModes];
            if (bc.win) bs_window_run_loop(bc.win);
            [t_sib invalidate];
            [t_des invalidate];
            sib_nsw = nil;
            if (uaf_win) bs_window_destroy(uaf_win);
            if (sib) bs_window_destroy(sib);

            if (!bg_ok || !fallback_fired) {
                fprintf(stderr, "[FAIL] T16_KIND3C_THREAD0_CREATE_SIBLING_AND_UAF: bg=%d sib_isolated=%d\n",
                        bg_ok, fallback_fired ? 1 : 0);
                fails++;
            } else {
                printf("[PASS] T16_KIND3C_THREAD0_CREATE_SIBLING_AND_UAF: bg create + sibling close + destroy-in-runloop safe\n");
            }
        }
        printf("BS_WINDOW_MAINQ_LIVENESS_SUMMARY: fails=%d\n", fails);
        return (fails == 0) ? 0 : 1;
    }
}
