/*
 * Blacksmith/window/tests/test_bs_window_overlay.mm
 * Public-API contract test for bs_window_overlay.h + bs_window_present_iosurface
 * + MSI Afterburner HUD rendering (zero private includes, 100% bs_mem).
 */
#include "bs_window.h"
#include "bs_window_overlay.h"
#include "bs_bellows_mem_ops.h"

#import <AppKit/AppKit.h>
#import <CoreFoundation/CoreFoundation.h>
#import <IOSurface/IOSurface.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CATransaction.h>
#include <pthread.h>
#include <stdio.h>

static int run_overlay_contract(void) {
    int fails = 0;
    @autoreleasepool {
        bs_window_create_info_t wci;
        bs_mem_zero(NULL, &wci, sizeof(wci));
        wci.width             = 640u;
        wci.height            = 360u;
        wci.title             = "Blacksmith Overlay Contract Test";
        wci.disable_raw_mouse = 1u;

        bs_window_t *win = bs_window_create(&wci);
        if (!win) {
            fprintf(stderr, "[FAIL] bs_window_create returned NULL\n");
            return 1;
        }

        /* 1. Metal layer overlay (Steam Overlay channel) */
        bs_overlay_desc_t md;
        bs_mem_zero(NULL, &md, sizeof(md));
        md.kind    = BS_OVERLAY_KIND_METAL_LAYER;
        md.anchor  = BS_OVERLAY_ANCHOR_FULL_PICTURE;
        md.z_order = 100;
        md.name    = "steam_overlay";
        bs_overlay_id_t mid = bs_window_overlay_create(win, &md);
        void *ml = bs_window_overlay_get_metal_layer(win, mid);
        if (mid == 0u || !ml || ml == bs_window_get_metal_layer(win)) {
            fprintf(stderr, "[FAIL] METAL_LAYER overlay create failed (id=%u ml=%p)\n", mid, ml);
            fails++;
        } else {
            CAMetalLayer *cml = (__bridge CAMetalLayer *)ml;
            if (cml.opaque) {
                fprintf(stderr, "[FAIL] METAL_LAYER overlay must be transparent (opaque=NO)\n");
                fails++;
            }
        }

        /* 2. IOSurface overlay (BlishHUD / WeMod / Win32 layered HWND channel) + game IOSurface */
        NSDictionary *surf_props = @{
            (NSString *)kIOSurfaceWidth:           @(64),
            (NSString *)kIOSurfaceHeight:          @(64),
            (NSString *)kIOSurfaceBytesPerElement: @(4),
            (NSString *)kIOSurfacePixelFormat:     @(kCVPixelFormatType_32BGRA),
        };
        IOSurfaceRef surf = IOSurfaceCreate((__bridge CFDictionaryRef)surf_props);
        if (!surf) {
            fprintf(stderr, "[FAIL] IOSurfaceCreate failed\n");
            fails++;
        } else {
            bs_window_present_iosurface(win, surf, 64u, 64u, 0u);

            bs_overlay_desc_t idesc;
            bs_mem_zero(NULL, &idesc, sizeof(idesc));
            idesc.kind    = BS_OVERLAY_KIND_IOSURFACE;
            idesc.anchor  = BS_OVERLAY_ANCHOR_TOP_RIGHT;
            idesc.z_order = 150;
            idesc.width   = 64u;
            idesc.height  = 64u;
            idesc.name    = "external_iosurface";
            bs_overlay_id_t iid = bs_window_overlay_create(win, &idesc);
            if (iid == 0u || bs_window_overlay_present_iosurface(win, iid, surf, 64u, 64u) != BS_WINDOW_OK) {
                fprintf(stderr, "[FAIL] IOSURFACE overlay present failed (id=%u)\n", iid);
                fails++;
            }
            bs_window_overlay_destroy(win, iid);
            CFRelease(surf);
        }

        /* 3. Native MSI Afterburner HUD overlay + 128-sample frametime graph */
        bs_overlay_desc_t hdesc;
        bs_mem_zero(NULL, &hdesc, sizeof(hdesc));
        hdesc.kind    = BS_OVERLAY_KIND_HUD;
        hdesc.anchor  = BS_OVERLAY_ANCHOR_TOP_LEFT;
        hdesc.z_order = 200;
        hdesc.name    = "blacksmith_hud";
        bs_overlay_id_t hid = bs_window_overlay_create(win, &hdesc);
        if (hid == 0u) {
            fprintf(stderr, "[FAIL] HUD overlay create failed\n");
            fails++;
        } else {
            bs_window_hud_snapshot_t snap;
            bs_mem_zero(NULL, &snap, sizeof(snap));
            snprintf(snap.gpu_name, sizeof(snap.gpu_name), "Apple M4 Max");
            snprintf(snap.cpu_name, sizeof(snap.cpu_name), "Apple M4 Max");
            snprintf(snap.renderer_tag, sizeof(snap.renderer_tag), "VK->MTL4");
            snprintf(snap.driver_tag, sizeof(snap.driver_tag), "Blacksmith C4 · macOS 27");
            snprintf(snap.temper_tag, sizeof(snap.temper_tag),
                     "Apple M4 Max (Mac16,5) · Apple9 · 12P+4E · 36GB");
            snap.temper_overridden = 0u;
            snprintf(snap.upscaler_tag, sizeof(snap.upscaler_tag), "Native");
            snap.render_w     = 2560u;
            snap.render_h     = 1440u;
            snap.fps_active   = 240.0f;
            snap.fps_avg      = 239.4f;
            snap.fps_1pct_low = 201.8f;
            snap.fps_min      = 176.2f;
            snap.frame_ms     = 4.17f;
            snap.gpu_ms       = 2.05f;
            snap.cpu_pct      = 34.0f;
            snap.vram_mb      = 1480u;
            snap.ram_mb       = 1920u;
            snap.graph_count  = BS_HUD_GRAPH_SAMPLES;
            for (uint32_t i = 0u; i < BS_HUD_GRAPH_SAMPLES; i++) {
                snap.graph_ms[i] = 4.0f + (float)(i % 16u) * 0.25f;
            }
            if (bs_window_overlay_update_hud(win, hid, &snap) != BS_WINDOW_OK) {
                fprintf(stderr, "[FAIL] bs_window_overlay_update_hud failed\n");
                fails++;
            }
            /* Also exercise overridden Temper HUD badge rendering path */
            snprintf(snap.temper_tag, sizeof(snap.temper_tag),
                     "Apple M1 [TEMPER] · Apple7 · 4P+4E · 8GB");
            snap.temper_overridden = 1u;
            if (bs_window_overlay_update_hud(win, hid, &snap) != BS_WINDOW_OK) {
                fprintf(stderr, "[FAIL] bs_window_overlay_update_hud (override) failed\n");
                fails++;
            }
            bs_window_overlay_set_anchor(win, hid, BS_OVERLAY_ANCHOR_TOP_CENTER);
            bs_window_overlay_set_anchor(win, hid, BS_OVERLAY_ANCHOR_CENTER_RIGHT);
            bs_window_overlay_set_anchor(win, hid, BS_OVERLAY_ANCHOR_BOTTOM_RIGHT);
            bs_window_overlay_set_anchor(win, hid, BS_OVERLAY_ANCHOR_BOTTOM_LEFT);
            bs_window_overlay_set_visible(win, hid, 0u);
            bs_window_overlay_set_visible(win, hid, 1u);
            bs_window_overlay_destroy(win, hid);
        }

        /* 4. Interactive arbitration & cleanup */
        if (bs_window_overlay_any_interactive(win) != 0u) {
            fprintf(stderr, "[FAIL] expected any_interactive=0 initially\n");
            fails++;
        }
        bs_window_overlay_set_interactive(win, mid, 1u);
        if (bs_window_overlay_any_interactive(win) != 1u) {
            fprintf(stderr, "[FAIL] expected any_interactive=1 after set_interactive(1)\n");
            fails++;
        }
        bs_window_overlay_set_visible(win, mid, 0u);
        if (bs_window_overlay_any_interactive(win) != 0u) {
            fprintf(stderr, "[FAIL] hidden overlay must not report interactive=1\n");
            fails++;
        }
        bs_window_overlay_set_visible(win, mid, 1u);
        bs_window_overlay_destroy(win, mid);
        if (bs_window_overlay_any_interactive(win) != 0u) {
            fprintf(stderr, "[FAIL] destroyed overlay must clear interactive=0\n");
            fails++;
        }

        bs_window_destroy(win);
    }
    return fails;
}

typedef struct test_hotkey_state {
    uint32_t mask;
    uint32_t total_hits;
    uint32_t cap_hits;
} test_hotkey_state_t;

static void on_test_hotkey(void *ctx, uint32_t hotkey_id) {
    test_hotkey_state_t *st = (test_hotkey_state_t *)ctx;
    if (!st) return;
    if (hotkey_id < 32u) st->mask |= (1u << hotkey_id);
    st->total_hits++;
    if (hotkey_id == BS_WINDOW_HOTKEY_FRAME_CAPTURE) st->cap_hits++;
}

static int run_focus_and_overlay_arbitration_test(void) {
    int fails = 0;
    @autoreleasepool {
        bs_window_create_info_t wci;
        bs_mem_zero(NULL, &wci, sizeof(wci));
        wci.width             = 640u;
        wci.height            = 360u;
        wci.title             = "Blacksmith Focus Arbitration Test";
        wci.disable_raw_mouse = 1u;

        bs_window_t *win = bs_window_create(&wci);
        if (!win) return 1;

        test_hotkey_state_t hk_st = { 0u, 0u, 0u };
        bs_window_set_hotkey_cb(win, on_test_hotkey, &hk_st);

        bs_overlay_desc_t md;
        bs_mem_zero(NULL, &md, sizeof(md));
        md.kind    = BS_OVERLAY_KIND_METAL_LAYER;
        md.anchor  = BS_OVERLAY_ANCHOR_FULL_PICTURE;
        md.z_order = 100;
        md.name    = "steam_overlay";
        bs_overlay_id_t mid = bs_window_overlay_create(win, &md);

        bs_window_set_cursor_clip(win, BS_CURSOR_CLIP_LOCK);
        NSWindow *nsw = [[NSApp windows] lastObject];
        NSView *view  = nsw ? [nsw contentView] : nil;
        if (!nsw || !view) {
            fprintf(stderr, "[FAIL] T2: missing NSWindow/contentView\n");
            view = nil;
            nsw  = nil;
            bs_window_destroy(win);
            return 1;
        }

        /* Simulate initial click-in-content to acquire game focus + FPS lock */
        NSEvent *mdown = [NSEvent mouseEventWithType:NSEventTypeLeftMouseDown
                                            location:NSMakePoint(100, 100)
                                       modifierFlags:0
                                           timestamp:1.0
                                        windowNumber:nsw.windowNumber
                                             context:nil
                                         eventNumber:1
                                          clickCount:1
                                            pressure:1.0f];
        [view mouseDown:mdown];

        bs_cursor_debug_state_t dbg;
        bs_window_get_cursor_debug_state(win, &dbg);
        if (dbg.mouse_captured != 1u) {
            fprintf(stderr, "[FAIL] T2: expected initial mouse_captured=1 (got %u)\n", dbg.mouse_captured);
            fails++;
        }

        /* 1. Interactive overlay open -> releases capture; close -> restores capture */
        bs_window_overlay_set_interactive(win, mid, 1u);
        bs_window_get_cursor_debug_state(win, &dbg);
        if (dbg.mouse_captured != 0u) {
            fprintf(stderr, "[FAIL] T2: interactive overlay did not release capture (got %u)\n", dbg.mouse_captured);
            fails++;
        }
        bs_window_overlay_set_interactive(win, mid, 0u);
        bs_window_get_cursor_debug_state(win, &dbg);
        if (dbg.mouse_captured != 1u) {
            fprintf(stderr, "[FAIL] T2: closing interactive overlay did not restore capture (got %u)\n", dbg.mouse_captured);
            fails++;
        }

        /* 2. Transient side popup: windowDidResignKey -> windowDidBecomeKey must auto-restore capture */
        id<NSWindowDelegate> del = nsw.delegate;
        NSNotification *n = [NSNotification notificationWithName:NSWindowDidResignKeyNotification object:nsw];
        [del windowDidResignKey:n];
        bs_window_get_cursor_debug_state(win, &dbg);
        if (dbg.mouse_captured != 0u) {
            fprintf(stderr, "[FAIL] T2: resignKey did not release capture\n");
            fails++;
        }
        [del windowDidBecomeKey:[NSNotification notificationWithName:NSWindowDidBecomeKeyNotification object:nsw]];
        bs_window_get_cursor_debug_state(win, &dbg);
        if (dbg.mouse_captured != 1u) {
            fprintf(stderr, "[FAIL] T2: becomeKey after side popup did not auto-restore capture (got %u)\n",
                    dbg.mouse_captured);
            fails++;
        }

        /* 2b. Alt+Tab (Option+Tab) releases capture and does NOT auto-restore until click-in */
        NSEvent *alt_tab = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                            location:NSZeroPoint
                                       modifierFlags:NSEventModifierFlagOption
                                           timestamp:1.5
                                        windowNumber:nsw.windowNumber
                                             context:nil
                                          characters:@"\t"
                         charactersIgnoringModifiers:@"\t"
                                           isARepeat:NO
                                             keyCode:48];
        [view keyDown:alt_tab];
        bs_window_get_cursor_debug_state(win, &dbg);
        if (dbg.mouse_captured != 0u) {
            fprintf(stderr, "[FAIL] T2: Alt+Tab did not release capture\n");
            fails++;
        }
        [del windowDidBecomeKey:[NSNotification notificationWithName:NSWindowDidBecomeKeyNotification object:nsw]];
        bs_window_get_cursor_debug_state(win, &dbg);
        if (dbg.mouse_captured != 0u) {
            fprintf(stderr, "[FAIL] T2: Alt+Tab must stay released until click-in\n");
            fails++;
        }
        [view mouseDown:mdown];

        /* 2c. Cmd+Tab / app switch (NSApplicationWillResignActiveNotification) stays released until click-in */
        [[NSNotificationCenter defaultCenter] postNotificationName:NSApplicationWillResignActiveNotification
                                                            object:NSApp];
        [del windowDidResignKey:n];
        [del windowDidBecomeKey:[NSNotification notificationWithName:NSWindowDidBecomeKeyNotification object:nsw]];
        bs_window_get_cursor_debug_state(win, &dbg);
        if (dbg.mouse_captured != 0u) {
            fprintf(stderr, "[FAIL] T2: Cmd+Tab / app switch must stay released until click-in (got %u)\n",
                    dbg.mouse_captured);
            fails++;
        }
        [view mouseDown:mdown];

        /* 3. Unmatched Shift+Tab keyUp (swallowed keyDown by Steam Overlay) toggles capture */
        NSEvent *st_up = [NSEvent keyEventWithType:NSEventTypeKeyUp
                                          location:NSZeroPoint
                                     modifierFlags:NSEventModifierFlagShift
                                         timestamp:2.0
                                      windowNumber:nsw.windowNumber
                                           context:nil
                                        characters:@"\t"
                       charactersIgnoringModifiers:@"\t"
                                         isARepeat:NO
                                           keyCode:48];
        [view keyUp:st_up];
        bs_window_get_cursor_debug_state(win, &dbg);
        if (bs_window_overlay_any_interactive(win) != 1u || dbg.mouse_captured != 0u) {
            fprintf(stderr, "[FAIL] T2: 1st Shift+Tab did not release capture (inter=%u cap=%u)\n",
                    bs_window_overlay_any_interactive(win), dbg.mouse_captured);
            fails++;
        }
        [view keyUp:st_up];
        bs_window_get_cursor_debug_state(win, &dbg);
        if (bs_window_overlay_any_interactive(win) != 0u || dbg.mouse_captured != 1u) {
            fprintf(stderr, "[FAIL] T2: 2nd Shift+Tab did not restore capture (inter=%u cap=%u)\n",
                    bs_window_overlay_any_interactive(win), dbg.mouse_captured);
            fails++;
        }

        /* 4. Ctrl+Cmd+H (HUD toggle) and Ctrl+Cmd+Shift+H (HUD reset) fire hotkey callback */
        NSEvent *hk_tog = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                           location:NSZeroPoint
                                      modifierFlags:(NSEventModifierFlagCommand | NSEventModifierFlagControl)
                                          timestamp:3.0
                                       windowNumber:nsw.windowNumber
                                            context:nil
                                         characters:@"h"
                        charactersIgnoringModifiers:@"h"
                                          isARepeat:NO
                                            keyCode:4];
        NSEvent *hk_rst = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                           location:NSZeroPoint
                                      modifierFlags:(NSEventModifierFlagCommand | NSEventModifierFlagControl | NSEventModifierFlagShift)
                                          timestamp:3.1
                                       windowNumber:nsw.windowNumber
                                            context:nil
                                         characters:@"H"
                        charactersIgnoringModifiers:@"H"
                                          isARepeat:NO
                                            keyCode:4];
        NSEvent *hk_pos = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                           location:NSZeroPoint
                                      modifierFlags:(NSEventModifierFlagCommand | NSEventModifierFlagControl)
                                          timestamp:3.2
                                       windowNumber:nsw.windowNumber
                                            context:nil
                                         characters:@"p"
                        charactersIgnoringModifiers:@"p"
                                          isARepeat:NO
                                            keyCode:35];
        NSEvent *hk_nib = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                           location:NSZeroPoint
                                      modifierFlags:(NSEventModifierFlagCommand | NSEventModifierFlagControl)
                                          timestamp:3.3
                                       windowNumber:nsw.windowNumber
                                            context:nil
                                         characters:@"l"
                        charactersIgnoringModifiers:@"l"
                                          isARepeat:NO
                                            keyCode:37];
        NSEvent *hk_cap = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                           location:NSZeroPoint
                                      modifierFlags:(NSEventModifierFlagCommand | NSEventModifierFlagControl)
                                          timestamp:3.4
                                       windowNumber:nsw.windowNumber
                                            context:nil
                                         characters:@"k"
                        charactersIgnoringModifiers:@"k"
                                          isARepeat:NO
                                            keyCode:40];
        NSEvent *hk_unbound = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                               location:NSZeroPoint
                                          modifierFlags:NSEventModifierFlagCommand
                                              timestamp:3.5
                                           windowNumber:nsw.windowNumber
                                                context:nil
                                             characters:@"x"
                            charactersIgnoringModifiers:@"x"
                                              isARepeat:NO
                                                keyCode:7];
        /* 4a. AppKit performKeyEquivalent: must claim all 5 Blacksmith hotkeys and ignore unbound Cmd+X */
        BOOL eq_ok = [nsw performKeyEquivalent:hk_tog] && [nsw performKeyEquivalent:hk_rst] &&
                     [nsw performKeyEquivalent:hk_pos] && [nsw performKeyEquivalent:hk_nib] &&
                     [nsw performKeyEquivalent:hk_cap] && ![nsw performKeyEquivalent:hk_unbound];
        uint32_t want_hk = (1u << BS_WINDOW_HOTKEY_HUD_TOGGLE)      |
                           (1u << BS_WINDOW_HOTKEY_HUD_RESET)       |
                           (1u << BS_WINDOW_HOTKEY_HUD_CYCLE_POS)   |
                           (1u << BS_WINDOW_HOTKEY_NIBBLER_CAPTURE) |
                           (1u << BS_WINDOW_HOTKEY_FRAME_CAPTURE);
        if (!eq_ok || (hk_st.mask & want_hk) != want_hk || hk_st.total_hits != 5u) {
            fprintf(stderr, "[FAIL] T2: performKeyEquivalent hotkeys failed (eq=%d mask=0x%x want=0x%x hits=%u)\n",
                    (int)eq_ok, hk_st.mask, want_hk, hk_st.total_hits);
            fails++;
        }
        /* 4b. Full NSWindow sendEvent: must deliver Ctrl+Cmd+K exactly once (no performKeyEquivalent+keyDown double-fire) */
        hk_st.cap_hits = 0u;
        [nsw sendEvent:hk_cap];
        if (hk_st.cap_hits != 1u) {
            fprintf(stderr, "[FAIL] T2: sendEvent Ctrl+Cmd+K expected 1 delivery (got %u)\n", hk_st.cap_hits);
            fails++;
        }
        /* 4c. Direct keyDown fallback still delivers hotkeys */
        hk_st.mask = 0u;
        [view keyDown:hk_tog];
        [view keyDown:hk_rst];
        [view keyDown:hk_pos];
        [view keyDown:hk_nib];
        [view keyDown:hk_cap];
        if ((hk_st.mask & want_hk) != want_hk) {
            fprintf(stderr, "[FAIL] T2: keyDown HUD hotkeys not delivered (mask=0x%x want=0x%x)\n", hk_st.mask, want_hk);
            fails++;
        }

        del  = nil;
        view = nil;
        nsw  = nil;
        bs_window_destroy(win);
    }
    return fails;
}

typedef struct ovl_worker_job {
    bs_window_t                   *win;
    bs_overlay_id_t                io_slot;
    bs_overlay_id_t                hud_slot;
    IOSurfaceRef                   surf;
    const bs_window_hud_snapshot_t *snap;
    bs_display_metrics_t          *metrics;
    int                            do_game_io;
    int                            do_slot_io;
    int                            do_hud;
    int                            do_bind_metrics;
} ovl_worker_job_t;

static void *ovl_worker_thread_fn(void *arg) {
    ovl_worker_job_t *j = (ovl_worker_job_t *)arg;
    if (!j || !j->win) return NULL;
    if (j->do_game_io && j->surf) {
        bs_window_present_iosurface(j->win, j->surf, 64u, 64u, 0u);
    }
    if (j->do_slot_io && j->io_slot != 0u && j->surf) {
        (void)bs_window_overlay_present_iosurface(j->win, j->io_slot, j->surf, 64u, 64u);
    }
    if (j->do_hud && j->hud_slot != 0u && j->snap) {
        (void)bs_window_overlay_update_hud(j->win, j->hud_slot, j->snap);
    }
    if (j->do_bind_metrics && j->metrics) {
        bs_window_bind_display_metrics(j->win, j->metrics);
    }
    return NULL;
}

static void run_worker_job_sync(ovl_worker_job_t *job) {
    pthread_t th;
    if (pthread_create(&th, NULL, ovl_worker_thread_fn, job) == 0) {
        pthread_join(th, NULL);
    }
}

static void pump_main_runloop_brief(void) {
    @autoreleasepool {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
        [CATransaction flush];
    }
}

static void fill_test_hud_snap(bs_window_hud_snapshot_t *snap) {
    bs_mem_zero(NULL, snap, sizeof(*snap));
    snprintf(snap->gpu_name, sizeof(snap->gpu_name), "Apple M4 Max");
    snprintf(snap->cpu_name, sizeof(snap->cpu_name), "Apple M4 Max");
    snprintf(snap->renderer_tag, sizeof(snap->renderer_tag), "VK->MTL4");
    snprintf(snap->driver_tag, sizeof(snap->driver_tag), "Blacksmith C4");
    snprintf(snap->temper_tag, sizeof(snap->temper_tag),
             "Apple M4 Max (Mac16,5) · Apple9 · 12P+4E · 36GB");
    snprintf(snap->upscaler_tag, sizeof(snap->upscaler_tag), "Native");
    snap->render_w = 1920u;
    snap->render_h = 1080u;
    snap->fps_active = 120.0f;
    snap->frame_ms = 8.33f;
    snap->graph_count = 4u;
    snap->graph_ms[0] = 8.0f;
    snap->graph_ms[1] = 8.2f;
    snap->graph_ms[2] = 8.4f;
    snap->graph_ms[3] = 8.3f;
}

static int run_overlay_bounds_leak_and_race_test(void) {
    int fails = 0;
    NSDictionary *surf_props = @{
        (NSString *)kIOSurfaceWidth:           @(64),
        (NSString *)kIOSurfaceHeight:          @(64),
        (NSString *)kIOSurfaceBytesPerElement: @(4),
        (NSString *)kIOSurfacePixelFormat:     @(kCVPixelFormatType_32BGRA),
    };
    IOSurfaceRef surf = IOSurfaceCreate((__bridge CFDictionaryRef)surf_props);
    if (!surf) {
        fprintf(stderr, "[FAIL] T3: IOSurfaceCreate failed\n");
        return 1;
    }
    CFIndex rc_init = CFGetRetainCount(surf);

    bs_window_hud_snapshot_t snap;
    fill_test_hud_snap(&snap);

    /* 3A. Out-of-bounds kind and invalid slot IDs rejected safely */
    @autoreleasepool {
        bs_window_create_info_t wci;
        bs_mem_zero(NULL, &wci, sizeof(wci));
        wci.width = 640u; wci.height = 360u;
        wci.title = "Blacksmith Bounds Test";
        wci.disable_raw_mouse = 1u;
        bs_window_t *win = bs_window_create(&wci);
        if (!win) {
            CFRelease(surf);
            return 1;
        }
        bs_overlay_desc_t bad;
        bs_mem_zero(NULL, &bad, sizeof(bad));
        bad.kind = BS_OVERLAY_KIND_COUNT;
        if (bs_window_overlay_create(win, &bad) != 0u) {
            fprintf(stderr, "[FAIL] T3A: BS_OVERLAY_KIND_COUNT accepted\n");
            fails++;
        }
        bad.kind = 99u;
        if (bs_window_overlay_create(win, &bad) != 0u) {
            fprintf(stderr, "[FAIL] T3A: kind=99u accepted\n");
            fails++;
        }
        if (bs_window_overlay_present_iosurface(win, 0u, surf, 64u, 64u) != BS_WINDOW_ERR_INVALID ||
            bs_window_overlay_present_iosurface(win, 99u, surf, 64u, 64u) != BS_WINDOW_ERR_INVALID ||
            bs_window_overlay_update_hud(win, 0u, &snap) != BS_WINDOW_ERR_INVALID ||
            bs_window_overlay_update_hud(win, 99u, &snap) != BS_WINDOW_ERR_INVALID ||
            bs_window_overlay_get_metal_layer(win, 99u) != NULL) {
            fprintf(stderr, "[FAIL] T3A: invalid overlay slot IDs not rejected\n");
            fails++;
        }
        bs_window_overlay_set_visible(win, 99u, 1u);
        bs_window_overlay_set_anchor(win, 99u, BS_OVERLAY_ANCHOR_TOP_LEFT);
        bs_window_overlay_set_interactive(win, 99u, 1u);
        bs_window_overlay_destroy(win, 99u);
        bs_window_destroy(win);
    }

    /* 3B. Queued worker present_iosurface + update_hud followed IMMEDIATELY by bs_window_destroy() */
    @autoreleasepool {
        bs_window_create_info_t wci;
        bs_mem_zero(NULL, &wci, sizeof(wci));
        wci.width = 640u; wci.height = 360u;
        wci.title = "Blacksmith Immediate Destroy Leak Test";
        wci.disable_raw_mouse = 1u;
        bs_window_t *win = bs_window_create(&wci);
        if (!win) {
            CFRelease(surf);
            return 1;
        }
        bs_overlay_desc_t idesc;
        bs_mem_zero(NULL, &idesc, sizeof(idesc));
        idesc.kind = BS_OVERLAY_KIND_IOSURFACE;
        idesc.anchor = BS_OVERLAY_ANCHOR_TOP_RIGHT;
        idesc.width = 64u; idesc.height = 64u;
        bs_overlay_id_t iid = bs_window_overlay_create(win, &idesc);

        bs_overlay_desc_t hdesc;
        bs_mem_zero(NULL, &hdesc, sizeof(hdesc));
        hdesc.kind = BS_OVERLAY_KIND_HUD;
        hdesc.anchor = BS_OVERLAY_ANCHOR_TOP_LEFT;
        bs_overlay_id_t hid = bs_window_overlay_create(win, &hdesc);

        ovl_worker_job_t job;
        bs_mem_zero(NULL, &job, sizeof(job));
        job.win = win;
        job.io_slot = iid;
        job.hud_slot = hid;
        job.surf = surf;
        job.snap = &snap;
        job.do_game_io = 1;
        job.do_slot_io = 1;
        job.do_hud = 1;
        run_worker_job_sync(&job);

        /* Destroy IMMEDIATELY before Thread 0 pumps the queued CFRunLoopPerformBlocks! */
        bs_window_destroy(win);
        pump_main_runloop_brief();
    }
    CFIndex rc_after_worker_destroy = CFGetRetainCount(surf);
    if (rc_after_worker_destroy != rc_init) {
        fprintf(stderr, "[FAIL] T3B: IOSurfaceRef leaked on immediate destroy (rc=%ld want=%ld)\n",
                (long)rc_after_worker_destroy, (long)rc_init);
        fails++;
    }

    /* 3B2. Thread-0 present_iosurface + update_hud followed IMMEDIATELY by bs_window_destroy() */
    @autoreleasepool {
        bs_window_create_info_t wci;
        bs_mem_zero(NULL, &wci, sizeof(wci));
        wci.width = 640u; wci.height = 360u;
        wci.title = "Blacksmith Sync Destroy Leak Test";
        wci.disable_raw_mouse = 1u;
        bs_window_t *win = bs_window_create(&wci);
        if (win) {
            bs_overlay_desc_t idesc;
            bs_mem_zero(NULL, &idesc, sizeof(idesc));
            idesc.kind = BS_OVERLAY_KIND_IOSURFACE;
            idesc.anchor = BS_OVERLAY_ANCHOR_TOP_RIGHT;
            idesc.width = 64u; idesc.height = 64u;
            bs_overlay_id_t iid = bs_window_overlay_create(win, &idesc);
            bs_window_present_iosurface(win, surf, 64u, 64u, 0u);
            (void)bs_window_overlay_present_iosurface(win, iid, surf, 64u, 64u);
            bs_window_destroy(win);
            pump_main_runloop_brief();
        }
    }
    CFIndex rc_after_sync_destroy = CFGetRetainCount(surf);
    if (rc_after_sync_destroy != rc_after_worker_destroy) {
        fprintf(stderr, "[FAIL] T3B2: IOSurfaceRef retained after sync destroy (rc=%ld prev=%ld)\n",
                (long)rc_after_sync_destroy, (long)rc_after_worker_destroy);
        fails++;
    }

    /* 3C. Rapid destroy + recreate slot with different kind while async Thread-0 blocks are queued */
    @autoreleasepool {
        bs_window_create_info_t wci;
        bs_mem_zero(NULL, &wci, sizeof(wci));
        wci.width = 640u; wci.height = 360u;
        wci.title = "Blacksmith Slot Gen Guard Test";
        wci.disable_raw_mouse = 1u;
        bs_window_t *win = bs_window_create(&wci);
        if (!win) {
            CFRelease(surf);
            return fails + 1;
        }

        /* 3C1: IOSURFACE -> destroy -> recreate as METAL_LAYER in same slot */
        bs_overlay_desc_t idesc;
        bs_mem_zero(NULL, &idesc, sizeof(idesc));
        idesc.kind = BS_OVERLAY_KIND_IOSURFACE;
        idesc.anchor = BS_OVERLAY_ANCHOR_TOP_RIGHT;
        idesc.width = 64u; idesc.height = 64u;
        bs_overlay_id_t iid = bs_window_overlay_create(win, &idesc);

        ovl_worker_job_t j_io;
        bs_mem_zero(NULL, &j_io, sizeof(j_io));
        j_io.win = win; j_io.io_slot = iid; j_io.surf = surf; j_io.do_slot_io = 1;
        run_worker_job_sync(&j_io);

        bs_window_overlay_destroy(win, iid);
        bs_overlay_desc_t mdesc;
        bs_mem_zero(NULL, &mdesc, sizeof(mdesc));
        mdesc.kind = BS_OVERLAY_KIND_METAL_LAYER;
        mdesc.anchor = BS_OVERLAY_ANCHOR_FULL_PICTURE;
        bs_overlay_id_t mid = bs_window_overlay_create(win, &mdesc);
        if (mid != iid) {
            fprintf(stderr, "[FAIL] T3C1: expected slot reuse mid=%u == iid=%u\n", mid, iid);
            fails++;
        }
        CALayer *ml = (__bridge CALayer *)bs_window_overlay_get_metal_layer(win, mid);
        id ml_before = ml ? ml.contents : nil;
        pump_main_runloop_brief();
        if (!ml || ml.contents != ml_before || ml.contents == (__bridge id)surf) {
            fprintf(stderr, "[FAIL] T3C1: stale IOSurface block corrupted reused METAL_LAYER contents (before=%p after=%p surf=%p)\n",
                    (__bridge void *)ml_before, (__bridge void *)ml.contents, (void *)surf);
            fails++;
        }
        ml = nil;
        bs_window_overlay_destroy(win, mid);

        /* 3C2: HUD -> destroy -> recreate as METAL_LAYER in same slot */
        bs_overlay_desc_t hdesc;
        bs_mem_zero(NULL, &hdesc, sizeof(hdesc));
        hdesc.kind = BS_OVERLAY_KIND_HUD;
        hdesc.anchor = BS_OVERLAY_ANCHOR_TOP_LEFT;
        bs_overlay_id_t hid = bs_window_overlay_create(win, &hdesc);

        ovl_worker_job_t j_hud;
        bs_mem_zero(NULL, &j_hud, sizeof(j_hud));
        j_hud.win = win; j_hud.hud_slot = hid; j_hud.snap = &snap; j_hud.do_hud = 1;
        run_worker_job_sync(&j_hud);

        bs_window_overlay_destroy(win, hid);
        bs_overlay_id_t mid2 = bs_window_overlay_create(win, &mdesc);
        if (mid2 != hid) {
            fprintf(stderr, "[FAIL] T3C2: expected slot reuse mid2=%u == hid=%u\n", mid2, hid);
            fails++;
        }
        CALayer *ml2 = (__bridge CALayer *)bs_window_overlay_get_metal_layer(win, mid2);
        id ml2_before = ml2 ? ml2.contents : nil;
        pump_main_runloop_brief();
        if (!ml2 || ml2.contents != ml2_before ||
            (ml2.contents && (CFGetTypeID((__bridge CFTypeRef)ml2.contents) == CGImageGetTypeID() ||
                              CFGetTypeID((__bridge CFTypeRef)ml2.contents) == IOSurfaceGetTypeID()))) {
            fprintf(stderr, "[FAIL] T3C2: stale HUD block corrupted reused METAL_LAYER contents (before=%p after=%p)\n",
                    (__bridge void *)ml2_before, (__bridge void *)ml2.contents);
            fails++;
        }
        ml2 = nil;
        bs_window_overlay_destroy(win, mid2);

        /* 3C3: IOSURFACE (gen N) -> destroy -> recreate as IOSURFACE (gen N+2) in same slot */
        bs_overlay_id_t iid_old = bs_window_overlay_create(win, &idesc);
        ovl_worker_job_t j_io2;
        bs_mem_zero(NULL, &j_io2, sizeof(j_io2));
        j_io2.win = win; j_io2.io_slot = iid_old; j_io2.surf = surf; j_io2.do_slot_io = 1;
        run_worker_job_sync(&j_io2);

        bs_window_overlay_destroy(win, iid_old);
        bs_overlay_id_t iid_new = bs_window_overlay_create(win, &idesc);
        if (iid_new != iid_old) {
            fprintf(stderr, "[FAIL] T3C3: expected slot reuse iid_new=%u == iid_old=%u\n", iid_new, iid_old);
            fails++;
        }
        pump_main_runloop_brief();
        if (CFGetRetainCount(surf) != rc_init) {
            fprintf(stderr, "[FAIL] T3C3: stale gen IOSurface block attached to recreated IOSURFACE slot (rc=%ld want=%ld)\n",
                    (long)CFGetRetainCount(surf), (long)rc_init);
            fails++;
        }
        bs_window_overlay_destroy(win, iid_new);
        bs_window_destroy(win);
    }

    /* 3D. Worker bs_window_bind_display_metrics + raw_mouse teardown safety */
    @autoreleasepool {
        bs_window_create_info_t wci;
        bs_mem_zero(NULL, &wci, sizeof(wci));
        wci.width = 640u; wci.height = 360u;
        wci.title = "Blacksmith BindMetrics & RawMouse Teardown Test";
        wci.disable_raw_mouse = 0u;
        bs_window_t *win = bs_window_create(&wci);
        if (!win) {
            CFRelease(surf);
            return fails + 1;
        }
        bs_display_metrics_t metrics;
        bs_mem_zero(NULL, &metrics, sizeof(metrics));
        ovl_worker_job_t j_dm;
        bs_mem_zero(NULL, &j_dm, sizeof(j_dm));
        j_dm.win = win; j_dm.metrics = &metrics; j_dm.do_bind_metrics = 1;
        run_worker_job_sync(&j_dm);
        if (__atomic_load_n(&metrics.window_w, __ATOMIC_ACQUIRE) != 0u) {
            fprintf(stderr, "[FAIL] T3D: worker bs_window_bind_display_metrics touched AppKit off Thread 0 (w=%u before pump)\n",
                    __atomic_load_n(&metrics.window_w, __ATOMIC_ACQUIRE));
            fails++;
        }
        pump_main_runloop_brief();
        if (__atomic_load_n(&metrics.window_w, __ATOMIC_ACQUIRE) == 0u ||
            __atomic_load_n(&metrics.window_h, __ATOMIC_ACQUIRE) == 0u) {
            fprintf(stderr, "[FAIL] T3D: worker bs_window_bind_display_metrics did not populate metrics on Thread 0\n");
            fails++;
        }
        /* Verify GCMouse is NOT attached while capture_active==0 (zero overhead in cursor mode). */
        bs_cursor_debug_state_t rm_dbg;
        bs_window_get_cursor_debug_state(win, &rm_dbg);
        if (rm_dbg.mouse_captured != 0u || rm_dbg.raw_mouse_devices != 0u) {
            fprintf(stderr, "[FAIL] T3D: GCMouse attached while not captured (cap=%u devs=%u)\n",
                    rm_dbg.mouse_captured, rm_dbg.raw_mouse_devices);
            fails++;
        }
        /* Queue another bind_display_metrics + toggle capture + post GC notifications across destroy -> zero UAF */
        bs_window_set_cursor_clip(win, BS_CURSOR_CLIP_LOCK);
        bs_window_set_cursor_clip(win, BS_CURSOR_CLIP_NONE);
        run_worker_job_sync(&j_dm);
        [[NSNotificationCenter defaultCenter] postNotificationName:@"GCMouseDidConnectNotification" object:nil];
        [[NSNotificationCenter defaultCenter] postNotificationName:@"GCMouseDidDisconnectNotification" object:nil];
        [[NSNotificationCenter defaultCenter] postNotificationName:@"GCKeyboardDidConnectNotification" object:nil];
        [[NSNotificationCenter defaultCenter] postNotificationName:@"GCKeyboardDidDisconnectNotification" object:nil];
        bs_window_destroy(win);
        pump_main_runloop_brief();
    }

    CFIndex rc_final = CFGetRetainCount(surf);
    if (rc_final != rc_init) {
        fprintf(stderr, "[FAIL] T3: final IOSurfaceRef retain count=%ld want=%ld\n",
                (long)rc_final, (long)rc_init);
        fails++;
    }
    CFRelease(surf);
    return fails;
}

struct hud_bench_arg_t {
    bs_window_t                   *win;
    bs_overlay_id_t                slot_id;
    const bs_window_hud_snapshot_t *snap;
    uint32_t                       iters;
    double                         total_ms;
    double                         max_ms;
    int                            rc_fails;
};

static void *hud_bench_worker(void *arg) {
    hud_bench_arg_t *a = (hud_bench_arg_t *)arg;
    for (uint32_t i = 0u; i < a->iters; i++) {
        uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        int rc = bs_window_overlay_update_hud(a->win, a->slot_id, a->snap);
        uint64_t t1 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (rc != BS_WINDOW_OK) a->rc_fails++;
        double ms = (double)(t1 - t0) / 1e6;
        a->total_ms += ms;
        if (ms > a->max_ms) a->max_ms = ms;
    }
    return NULL;
}

static int run_hud_nonblocking_and_mouse_coalesce_test(void) {
    int fails = 0;
    @autoreleasepool {
        bs_window_create_info_t wci;
        bs_mem_zero(NULL, &wci, sizeof(wci));
        wci.width             = 640u;
        wci.height            = 360u;
        wci.title             = "Blacksmith Non-Blocking HUD & Mouse Coalesce Test";
        wci.disable_raw_mouse = 1u;

        bs_window_t *win = bs_window_create(&wci);
        if (!win) return 1;

        /* 4A. Absolute pointer mode must keep AppKit mouse coalescing ENABLED (prevents 1,000 Hz storms) */
        if (![NSEvent isMouseCoalescingEnabled]) {
            fprintf(stderr, "[FAIL] T4A: AppKit mouse coalescing disabled in absolute pointer mode\n");
            fails++;
        }

        /* 4B. bs_window_overlay_update_hud from render/present worker must NOT synchronously rasterize CG */
        bs_overlay_desc_t hdesc;
        bs_mem_zero(NULL, &hdesc, sizeof(hdesc));
        hdesc.kind    = BS_OVERLAY_KIND_HUD;
        hdesc.anchor  = BS_OVERLAY_ANCHOR_TOP_LEFT;
        hdesc.z_order = 200;
        hdesc.name    = "blacksmith_hud_async";
        bs_overlay_id_t hid = bs_window_overlay_create(win, &hdesc);
        if (hid == 0u) {
            fprintf(stderr, "[FAIL] T4B: HUD slot create failed\n");
            bs_window_destroy(win);
            return fails + 1;
        }

        bs_window_hud_snapshot_t snap;
        bs_mem_zero(NULL, &snap, sizeof(snap));
        snprintf(snap.gpu_name, sizeof(snap.gpu_name), "Apple M4 Max");
        snprintf(snap.cpu_name, sizeof(snap.cpu_name), "Apple M4 Max");
        snprintf(snap.renderer_tag, sizeof(snap.renderer_tag), "VK->MTL4");
        snprintf(snap.driver_tag, sizeof(snap.driver_tag), "Blacksmith C4 · macOS 27");
        snprintf(snap.temper_tag, sizeof(snap.temper_tag),
                 "Apple M4 Max (Mac16,5) · Apple9 · 12P+4E · 36GB");
        snprintf(snap.upscaler_tag, sizeof(snap.upscaler_tag), "Native");
        snap.render_w     = 2560u;
        snap.render_h     = 1440u;
        snap.fps_active   = 240.0f;
        snap.fps_avg      = 239.0f;
        snap.fps_1pct_low = 210.0f;
        snap.fps_min      = 190.0f;
        snap.frame_ms     = 4.17f;
        snap.gpu_ms       = 1.85f;
        snap.cpu_pct      = 28.0f;
        snap.vram_mb      = 1480u;
        snap.ram_mb       = 2100u;
        snap.graph_count  = BS_HUD_GRAPH_SAMPLES;
        for (uint32_t i = 0u; i < BS_HUD_GRAPH_SAMPLES; i++) {
            snap.graph_ms[i] = 4.0f + (float)(i % 12u) * 0.35f;
        }

        hud_bench_arg_t ba = { win, hid, &snap, 20u, 0.0, 0.0, 0 };
        pthread_t th;
        pthread_create(&th, NULL, hud_bench_worker, &ba);
        pthread_join(th, NULL);

        double avg_ms = ba.total_ms / (double)ba.iters;
        if (ba.rc_fails != 0 || avg_ms >= 0.5 || ba.total_ms >= 10.0) {
            fprintf(stderr, "[FAIL] T4B: HUD update blocked caller thread (avg=%.3fms max=%.3fms total=%.3fms fails=%d)\n",
                    avg_ms, ba.max_ms, ba.total_ms, ba.rc_fails);
            fails++;
        }

        /* Pump main runloop until off-thread HUD worker commits an sRGB IOSurfaceRef onto CALayer */
        IOSurfaceRef committed_hud = NULL;
        CALayer *game_ml = (__bridge CALayer *)bs_window_get_metal_layer(win);
        CALayer *root_l = game_ml ? game_ml.superlayer : nil;
        for (int tries = 0; tries < 40 && !committed_hud; tries++) {
            pump_main_runloop_brief();
            for (CALayer *sub in root_l.sublayers) {
                if (sub != game_ml && sub.contents != nil &&
                    CFGetTypeID((__bridge CFTypeRef)sub.contents) == IOSurfaceGetTypeID()) {
                    committed_hud = (__bridge IOSurfaceRef)sub.contents;
                    break;
                }
            }
        }
        if (!committed_hud) {
            fprintf(stderr, "[FAIL] T4C: HUD overlay did not commit an IOSurfaceRef onto CALayer\n");
            fails++;
        } else {
            CFTypeRef cs_val = IOSurfaceCopyValue(committed_hud, kIOSurfaceColorSpace);
            if (!cs_val || !CFEqual(cs_val, kCGColorSpaceSRGB)) {
                fprintf(stderr, "[FAIL] T4C: HUD IOSurface missing sRGB colorspace tag\n");
                fails++;
            }
            if (cs_val) CFRelease(cs_val);

            /* Verify right-side-up pixel layout: non-transparent pixels in top header & bottom graph */
            size_t hw = IOSurfaceGetWidth(committed_hud);
            size_t hh = IOSurfaceGetHeight(committed_hud);
            size_t hbpr = IOSurfaceGetBytesPerRow(committed_hud);
            if (IOSurfaceLock(committed_hud, kIOSurfaceLockReadOnly, NULL) == kIOReturnSuccess) {
                const uint8_t *px = (const uint8_t *)IOSurfaceGetBaseAddress(committed_hud);
                uint32_t top_nza = 0u, bot_nza = 0u;
                for (size_t y = 0u; y < hh / 4u; y++) {
                    const uint8_t *row = px + y * hbpr;
                    for (size_t x = 0u; x < hw; x++) {
                        if (row[x * 4u + 3u] > 200u) top_nza++;
                    }
                }
                for (size_t y = (hh * 3u) / 4u; y < hh; y++) {
                    const uint8_t *row = px + y * hbpr;
                    for (size_t x = 0u; x < hw; x++) {
                        if (row[x * 4u + 3u] > 200u) bot_nza++;
                    }
                }
                (void)IOSurfaceUnlock(committed_hud, kIOSurfaceLockReadOnly, NULL);
                if (top_nza == 0u || bot_nza == 0u) {
                    fprintf(stderr, "[FAIL] T4C: HUD IOSurface missing top/bottom pixels (top=%u bot=%u %zux%zu)\n",
                            top_nza, bot_nza, hw, hh);
                    fails++;
                }
            } else {
                fprintf(stderr, "[FAIL] T4C: IOSurfaceLock(ReadOnly) failed on HUD surface\n");
                fails++;
            }
        }
        bs_window_overlay_destroy(win, hid);
        bs_window_destroy(win);
        pump_main_runloop_brief();
    }
    return fails;
}

static int run_overlay_16slots_rect_opacity_test(void) {
    int fails = 0;
    @autoreleasepool {
        bs_window_create_info_t wci;
        bs_mem_zero(NULL, &wci, sizeof(wci));
        wci.width             = 640u;
        wci.height            = 360u;
        wci.title             = "Blacksmith 16-Slot CustomRect Opacity Test";
        wci.disable_raw_mouse = 1u;

        bs_window_t *win = bs_window_create(&wci);
        if (!win) return 1;

        bs_window_rect_t pr;
        bs_mem_zero(NULL, &pr, sizeof(pr));
        bs_window_get_picture_rect(win, &pr);
        if (pr.w <= 0.0f || pr.h <= 0.0f || pr.view_w != 640u || pr.view_h != 360u ||
            pr.backing_scale < 1.0f) {
            fprintf(stderr, "[FAIL] T5: get_picture_rect invalid (%.1f,%.1f %.1fx%.1f view=%ux%u scale=%.2f)\n",
                    pr.x, pr.y, pr.w, pr.h, pr.view_w, pr.view_h, pr.backing_scale);
            fails++;
        }

        bs_overlay_id_t ids[BS_WINDOW_MAX_OVERLAYS];
        bs_mem_zero(NULL, ids, sizeof(ids));
        for (uint32_t i = 0u; i < BS_WINDOW_MAX_OVERLAYS; i++) {
            bs_overlay_desc_t od;
            bs_mem_zero(NULL, &od, sizeof(od));
            od.kind    = BS_OVERLAY_KIND_IOSURFACE;
            od.anchor  = BS_OVERLAY_ANCHOR_CUSTOM_RECT;
            od.z_order = (int32_t)(10u + i);
            od.width   = 64u;
            od.height  = 64u;
            od.name    = "slot_test";
            ids[i] = bs_window_overlay_create(win, &od);
            if (ids[i] == 0u) {
                fprintf(stderr, "[FAIL] T5: failed to create overlay slot %u/%u\n",
                        i + 1u, BS_WINDOW_MAX_OVERLAYS);
                fails++;
            }
        }
        bs_overlay_desc_t extra;
        bs_mem_zero(NULL, &extra, sizeof(extra));
        extra.kind   = BS_OVERLAY_KIND_IOSURFACE;
        extra.anchor = BS_OVERLAY_ANCHOR_FULL_PICTURE;
        if (bs_window_overlay_create(win, &extra) != 0u) {
            fprintf(stderr, "[FAIL] T5: 17th overlay slot unexpectedly succeeded\n");
            fails++;
        }

        NSWindow *nsw5 = [[NSApp windows] lastObject];
        CALayer *root5 = nsw5 ? nsw5.contentView.layer : nil;
        CALayer *slot0_layer = nil;
        if (root5) {
            for (CALayer *sub in root5.sublayers) {
                if (fabs(sub.zPosition - 12.0) < 0.01) { slot0_layer = sub; break; }
            }
        }

        bs_window_overlay_set_custom_rect(win, ids[0], 16.0f, 24.0f, 180.0f, 96.0f);
        bs_window_overlay_set_custom_rect(win, ids[0], __builtin_nanf(""), 12.0f, 80.0f, 40.0f); /* ignored */
        bs_window_overlay_set_opacity(win, ids[0], __builtin_nanf("")); /* clamps to 1.0 */
        pump_main_runloop_brief();
        float nan_op = slot0_layer ? slot0_layer.opacity : -1.0f;
        bs_window_overlay_set_opacity(win, ids[0], 2.5f);   /* clamps to 1.0 */
        bs_window_overlay_set_opacity(win, ids[0], -1.0f);  /* clamps to 0.0 */
        bs_window_overlay_set_opacity(win, ids[0], 0.85f);
        pump_main_runloop_brief();

        int name_ok = (slot0_layer != nil && slot0_layer.name != nil &&
                       [slot0_layer.name isEqualToString:@"slot_test"]);
        int rect_ok = (slot0_layer != nil &&
                       fabs(slot0_layer.frame.origin.x - 16.0) < 1.5 &&
                       fabs(slot0_layer.frame.size.width - 180.0) < 1.5 &&
                       fabs(slot0_layer.frame.size.height - 96.0) < 1.5);
        int op_ok   = (slot0_layer != nil && !__builtin_isnan(nan_op) && fabs(nan_op - 1.0f) < 0.01f &&
                       fabs(slot0_layer.opacity - 0.85f) < 0.01f);
        if (!name_ok || !rect_ok || !op_ok) {
            fprintf(stderr, "[FAIL] T5_KIND3C_LAYER_CHECKS: name=%d rect=%d op=%d nan_op=%.2f\n",
                    name_ok, rect_ok, op_ok, nan_op);
            fails++;
        }

        /* Kind 3C: Verify is_edr=1 enables macOS 26+ EDR range on game IOSurface layer & resets on is_edr=0 */
        NSDictionary *edr_props = @{
            (NSString *)kIOSurfaceWidth:           @(64),
            (NSString *)kIOSurfaceHeight:          @(64),
            (NSString *)kIOSurfaceBytesPerElement: @(8),
            (NSString *)kIOSurfacePixelFormat:     @((uint32_t)'RGhA'),
        };
        IOSurfaceRef edr_surf = IOSurfaceCreate((__bridge CFDictionaryRef)edr_props);
        if (edr_surf) {
            bs_window_present_iosurface(win, edr_surf, 64u, 64u, 1u);
            pump_main_runloop_brief();
            CALayer *gio = nil;
            for (CALayer *sub in root5.sublayers) {
                if (fabs(sub.zPosition - 1.0) < 0.01) { gio = sub; break; }
            }
            int edr_ok = 1;
            if (@available(macOS 26.0, *)) {
                edr_ok = (gio != nil && [gio.preferredDynamicRange isEqualToString:CADynamicRangeHigh] &&
                          gio.contentsHeadroom >= 1.5);
                bs_window_present_iosurface(win, edr_surf, 64u, 64u, 0u);
                pump_main_runloop_brief();
                edr_ok = edr_ok && [gio.preferredDynamicRange isEqualToString:CADynamicRangeStandard] &&
                         gio.contentsHeadroom == 0.0;
            }
            if (!edr_ok) {
                fprintf(stderr, "[FAIL] T5_KIND3C_EDR_SCANOUT: layer EDR range did not toggle\n");
                fails++;
            }
            CFRelease(edr_surf);
        }

        /* Kind 3C: Huge finite float + NaN/Inf graph samples in HUD do not trap */
        bs_window_overlay_destroy(win, ids[15]);
        ids[15] = 0u;
        bs_overlay_desc_t hdesc;
        bs_mem_zero(NULL, &hdesc, sizeof(hdesc));
        hdesc.kind = BS_OVERLAY_KIND_HUD;
        hdesc.anchor = BS_OVERLAY_ANCHOR_TOP_LEFT;
        ids[15] = bs_window_overlay_create(win, &hdesc);
        bs_window_hud_snapshot_t hsnap;
        fill_test_hud_snap(&hsnap);
        hsnap.fps_active = 1e30f;
        hsnap.frame_ms   = 1e30f;
        hsnap.graph_count = 4u;
        hsnap.graph_ms[0] = __builtin_nanf("");
        hsnap.graph_ms[1] = 16.0f;
        hsnap.graph_ms[2] = __builtin_inff();
        hsnap.graph_ms[3] = 8.0f;
        if (ids[15] == 0u || bs_window_overlay_update_hud(win, ids[15], &hsnap) != BS_WINDOW_OK) {
            fprintf(stderr, "[FAIL] T5_KIND3C_HUD_EXTREME_FLOATS: update_hud failed\n");
            fails++;
        }
        pump_main_runloop_brief();

        slot0_layer = nil;
        root5 = nil;
        nsw5 = nil;
        for (uint32_t i = 0u; i < BS_WINDOW_MAX_OVERLAYS; i++) {
            if (ids[i] != 0u) bs_window_overlay_destroy(win, ids[i]);
        }
        bs_window_destroy(win);
    }
    return fails;
}

int main(void) {
    int fails = run_overlay_contract();
    if (fails == 0) {
        printf("[PASS] T1_WINDOW_OVERLAY_CONTRACT: METAL_LAYER + IOSURFACE + RTSS HUD + interactive exact\n");
    }
    int f2 = run_focus_and_overlay_arbitration_test();
    if (f2 == 0) {
        printf("[PASS] T2_FOCUS_SIDE_POPUP_AND_OVERLAY_INTERACTIVE: Shift+Tab + side-popup restore + HUD hotkeys exact\n");
    }
    fails += f2;
    int f3 = run_overlay_bounds_leak_and_race_test();
    if (f3 == 0) {
        printf("[PASS] T3_OVERLAY_BOUNDS_LEAK_GEN_GUARD_AND_TEARDOWN: OOB rejected + 0 IOSurface/CGImage leaks + gen/kind guard + safe teardown\n");
    }
    fails += f3;
    int f4 = run_hud_nonblocking_and_mouse_coalesce_test();
    if (f4 == 0) {
        printf("[PASS] T4_HUD_NONBLOCKING_AND_MOUSE_COALESCE: AppKit mouse coalescing ON + off-thread HUD <0.5ms/call\n");
    }
    fails += f4;
    int f5 = run_overlay_16slots_rect_opacity_test();
    if (f5 == 0) {
        printf("[PASS] T5_OVERLAY_16SLOTS_CUSTOM_RECT_OPACITY: 16 slots + 17th rejected + custom_rect + opacity + picture_rect exact\n");
    }
    fails += f5;
    printf("BS_WINDOW_OVERLAY_TEST_SUMMARY: fails=%d\n", fails);
    return (fails == 0) ? 0 : 1;
}
