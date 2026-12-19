/*
 * Blacksmith/window/tests/test_bs_window_gravity.mm
 * Runtime AppKit test for standalone bs_window:
 *   T1: Initial CAMetalLayer.contentsGravity == kCAGravityResizeAspect
 *   T2: Preserves kCAGravityResizeAspect across window resize
 *   T3: Pillarbox explicit sublayer frame matches exact 16:9 aspect-fit geometry
 *   T4: Letterbox explicit sublayer frame matches exact 16:9 aspect-fit geometry
 *   T5: Pure-C callback delivery (on_window_event) on resize
 *   T6: Multi-window zero-global isolation (per-instance display_state_path)
 */
#import <Cocoa/Cocoa.h>
#import <QuartzCore/CAMetalLayer.h>
#include "bs_window.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "bs_bellows_mem_ops.h"
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct test_cb_state {
    uint32_t resize_count;
    uint32_t last_w;
    uint32_t last_h;
    uint32_t hk_count;
    uint32_t last_hk;
} test_cb_state_t;

static void on_win_hotkey(void *user_ctx, uint32_t hk_id) {
    test_cb_state_t *st = (test_cb_state_t *)user_ctx;
    if (st) {
        st->hk_count++;
        st->last_hk = hk_id;
    }
}

static int on_win_event(void *user_ctx, const bs_window_event_t *ev) {
    test_cb_state_t *st = (test_cb_state_t *)user_ctx;
    if (st && ev && ev->event_type == BS_WINDOW_EVENT_RESIZE) {
        st->resize_count++;
        st->last_w = ev->w;
        st->last_h = ev->h;
    }
    return BS_WINDOW_OK;
}

int main(void) {
    @autoreleasepool {
        test_cb_state_t cb_st;
        bs_mem_zero(NULL, &cb_st, sizeof(cb_st));

        char pathA[256], pathB[256];
        snprintf(pathA, sizeof(pathA), "/tmp/bs_win_disp_A_%d.bin", (int)getpid());
        snprintf(pathB, sizeof(pathB), "/tmp/bs_win_disp_B_%d.bin", (int)getpid());
        unlink(pathA);
        unlink(pathB);

        bs_window_create_info_t ci;
        bs_mem_zero(NULL, &ci, sizeof(ci));
        ci.width              = 2560u;
        ci.height             = 1440u;
        ci.title              = "GravityTestA";
        ci.display_state_path = pathA;
        ci.on_window_event    = on_win_event;
        ci.user_ctx           = &cb_st;

        bs_window_t *bw = bs_window_create(&ci);
        if (!bw) {
            fprintf(stderr, "[FAIL] bs_window_create returned NULL\n");
            return 2;
        }
        CAMetalLayer *ml = (__bridge CAMetalLayer *)bs_window_get_metal_layer(bw);
        if (!ml) {
            fprintf(stderr, "[FAIL] bs_window_get_metal_layer returned NULL\n");
            bs_window_destroy(bw);
            return 2;
        }
        int fails = 0;

        NSString *g0 = ml.contentsGravity;
        if (![g0 isEqualToString:kCAGravityResizeAspect]) {
            fprintf(stderr, "[FAIL] T1_INITIAL_GRAVITY: actual=%s\n", g0 ? g0.UTF8String : "(null)");
            fails++;
        } else {
            printf("[PASS] T1_INITIAL_GRAVITY: contentsGravity=%s\n", g0.UTF8String);
        }

        NSWindow *win = [NSApp windows].firstObject;
        if (win) {
            [win setContentSize:NSMakeSize(1920.0, 1000.0)];
            [win layoutIfNeeded];
        }
        NSString *g1 = ml.contentsGravity;
        if (![g1 isEqualToString:kCAGravityResizeAspect]) {
            fprintf(stderr, "[FAIL] T2_RESIZE_GRAVITY: actual=%s\n", g1 ? g1.UTF8String : "(null)");
            fails++;
        } else {
            printf("[PASS] T2_RESIZE_GRAVITY: contentsGravity=%s\n", g1.UTF8String);
        }

        ml.drawableSize = CGSizeMake(2560.0, 1440.0);
        if (win) {
            [win.contentView setNeedsLayout:YES];
            [win layoutIfNeeded];
        }
        CGRect f_pil = ml.frame;
        double exp_pw = 1000.0 * (2560.0 / 1440.0);
        double exp_px = (1920.0 - exp_pw) * 0.5;
        if (fabs(f_pil.origin.x - exp_px) > 1.5 || fabs(f_pil.origin.y) > 1.5 ||
            fabs(f_pil.size.width - exp_pw) > 1.5 || fabs(f_pil.size.height - 1000.0) > 1.5) {
            fprintf(stderr, "[FAIL] T3_PILLARBOX_EXPLICIT_FRAME: actual=(%.2f,%.2f,%.2f,%.2f)\n",
                    f_pil.origin.x, f_pil.origin.y, f_pil.size.width, f_pil.size.height);
            fails++;
        } else {
            printf("[PASS] T3_PILLARBOX_EXPLICIT_FRAME: frame=(%.2f,%.2f,%.2f,%.2f)\n",
                   f_pil.origin.x, f_pil.origin.y, f_pil.size.width, f_pil.size.height);
        }

        if (win) {
            [win setContentSize:NSMakeSize(1280.0, 1000.0)];
            [win layoutIfNeeded];
        }
        CGRect f_let = ml.frame;
        if (fabs(f_let.origin.x) > 1.5 || fabs(f_let.origin.y - 140.0) > 1.5 ||
            fabs(f_let.size.width - 1280.0) > 1.5 || fabs(f_let.size.height - 720.0) > 1.5) {
            fprintf(stderr, "[FAIL] T4_LETTERBOX_EXPLICIT_FRAME: actual=(%.2f,%.2f,%.2f,%.2f)\n",
                    f_let.origin.x, f_let.origin.y, f_let.size.width, f_let.size.height);
            fails++;
        } else {
            printf("[PASS] T4_LETTERBOX_EXPLICIT_FRAME: frame=(%.2f,%.2f,%.2f,%.2f)\n",
                   f_let.origin.x, f_let.origin.y, f_let.size.width, f_let.size.height);
        }

        if (cb_st.resize_count == 0u || cb_st.last_w != 1280u || cb_st.last_h != 1000u) {
            fprintf(stderr, "[FAIL] T5_RESIZE_CALLBACK: count=%u last=%ux%u\n",
                    cb_st.resize_count, cb_st.last_w, cb_st.last_h);
            fails++;
        } else {
            printf("[PASS] T5_RESIZE_CALLBACK: count=%u last=%ux%u\n",
                   cb_st.resize_count, cb_st.last_w, cb_st.last_h);
        }

        /* T6: Second independent bs_window_t with its own display_state_path (proves 0 globals) */
        bs_window_create_info_t ciB;
        bs_mem_zero(NULL, &ciB, sizeof(ciB));
        ciB.width              = 640u;
        ciB.height             = 480u;
        ciB.title              = "GravityTestB";
        ciB.display_state_path = pathB;
        bs_window_t *bwB = bs_window_create(&ciB);
        bs_display_metrics_t mA, mB;
        bs_mem_zero(NULL, &mA, sizeof(mA));
        bs_mem_zero(NULL, &mB, sizeof(mB));
        bs_window_bind_display_metrics(bw, &mA);
        bs_window_bind_display_metrics(bwB, &mB);
        struct stat stA, stB;
        if (!bwB || stat(pathA, &stA) != 0 || stat(pathB, &stB) != 0 || stA.st_size == 0 || stB.st_size == 0) {
            fprintf(stderr, "[FAIL] T6_MULTI_WINDOW_ISOLATION\n");
            fails++;
        } else {
            printf("[PASS] T6_MULTI_WINDOW_ISOLATION: pathA=%lldB pathB=%lldB\n",
                   (long long)stA.st_size, (long long)stB.st_size);
        }

        /* T8: Dynamic Nibbler / HUD hotkeys (get/set, F-key with Function flag, unbound, reset) */
        {
            bs_window_set_hotkey_cb(bw, on_win_hotkey, &cb_st);
            bs_window_hotkey_table_t def_hk, cur_hk;
            bs_window_get_hotkeys(bw, &def_hk);
            bs_window_hotkey_table_t cust = def_hk;
            cust.bindings[0].keycode   = 0x6Du; /* F10 */
            cust.bindings[0].modifiers = BS_WINDOW_MOD_NONE;
            cust.bindings[3].keycode   = 0x65u; /* Opt+F9 */
            cust.bindings[3].modifiers = BS_WINDOW_MOD_OPT;
            cust.bindings[4].keycode   = BS_WINDOW_KEYCODE_UNBOUND;
            cust.bindings[4].modifiers = BS_WINDOW_MOD_NONE;
            bs_window_set_hotkeys(bw, &cust);
            bs_window_get_hotkeys(bw, &cur_hk);

            NSView *cv = [win contentView];
            NSEvent *evF10 = [NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint
                modifierFlags:NSEventModifierFlagFunction timestamp:0 windowNumber:[win windowNumber]
                context:nil characters:@"" charactersIgnoringModifiers:@"" isARepeat:NO keyCode:0x6D];
            NSEvent *evOldH = [NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint
                modifierFlags:(NSEventModifierFlagControl | NSEventModifierFlagCommand) timestamp:0
                windowNumber:[win windowNumber] context:nil characters:@"h" charactersIgnoringModifiers:@"h"
                isARepeat:NO keyCode:0x04];
            NSEvent *evOptF9 = [NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint
                modifierFlags:(NSEventModifierFlagOption | NSEventModifierFlagFunction) timestamp:0
                windowNumber:[win windowNumber] context:nil characters:@"" charactersIgnoringModifiers:@""
                isARepeat:NO keyCode:0x65];
            NSEvent *evUnbK = [NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint
                modifierFlags:(NSEventModifierFlagControl | NSEventModifierFlagCommand) timestamp:0
                windowNumber:[win windowNumber] context:nil characters:@"k" charactersIgnoringModifiers:@"k"
                isARepeat:NO keyCode:0x28];

            cb_st.hk_count = 0u; cb_st.last_hk = 0u;
            [cv keyDown:evF10];
            int ok_f10 = (cb_st.hk_count == 1u && cb_st.last_hk == BS_WINDOW_HOTKEY_HUD_TOGGLE);
            BOOL old_h_handled = [cv performKeyEquivalent:evOldH];
            int ok_old_h = (!old_h_handled && cb_st.hk_count == 1u);
            [cv keyDown:evOptF9];
            int ok_opt_f9 = (cb_st.hk_count == 2u && cb_st.last_hk == BS_WINDOW_HOTKEY_NIBBLER_CAPTURE);
            BOOL unb_k_handled = [cv performKeyEquivalent:evUnbK];
            int ok_unb_k = (!unb_k_handled && cb_st.hk_count == 2u);
            bs_window_set_hotkeys(bw, NULL);
            BOOL reset_h = [cv performKeyEquivalent:evOldH];
            int ok_reset = (reset_h && cb_st.hk_count == 3u && cb_st.last_hk == BS_WINDOW_HOTKEY_HUD_TOGGLE);

            if (cur_hk.bindings[0].keycode != 0x6Du || !ok_f10 || !ok_old_h ||
                !ok_opt_f9 || !ok_unb_k || !ok_reset) {
                fprintf(stderr, "[FAIL] T8_DYNAMIC_HOTKEYS: f10=%d oldH=%d optF9=%d unbK=%d reset=%d cnt=%u last=%u\n",
                        ok_f10, ok_old_h, ok_opt_f9, ok_unb_k, ok_reset, cb_st.hk_count, cb_st.last_hk);
                fails++;
            } else {
                printf("[PASS] T8_DYNAMIC_HOTKEYS: F10, Opt+F9, unbound K, and NULL default reset verified\n");
            }
            bs_window_set_hotkey_cb(bw, NULL, NULL);
        }

        win = nil;
        ml  = nil;
        bs_window_destroy(bwB);
        bs_window_destroy(bw);

        /* T7 (Shot 75): Lower scaled current desktop mode must still expose full native hardware ceiling */
        {
            CGDirectDisplayID did = CGMainDisplayID();
            uint32_t hw_max_w = 1280u, hw_max_h = 800u;
            CFArrayRef all = CGDisplayCopyAllDisplayModes(did, NULL);
            if (all) {
                CFIndex n = CFArrayGetCount(all);
                for (CFIndex i = 0; i < n; i++) {
                    CGDisplayModeRef dm = (CGDisplayModeRef)CFArrayGetValueAtIndex(all, i);
                    if (!dm) continue;
                    uint32_t pw = (uint32_t)CGDisplayModeGetPixelWidth(dm);
                    uint32_t ph = (uint32_t)CGDisplayModeGetPixelHeight(dm);
                    if (pw > hw_max_w) hw_max_w = pw;
                    if (ph > hw_max_h) hw_max_h = ph;
                }
                CFRelease(all);
            }

            char path75[256];
            snprintf(path75, sizeof(path75), "/tmp/test_bs_shot75_%d.display", (int)getpid());
            bs_display_metrics_t m75;
            bs_mem_zero(NULL, &m75, sizeof(m75));
            m75.display_id = (uint32_t)did;
            m75.display_w  = 1280u;
            m75.display_h  = 800u;
            m75.refresh_hz = 60u;
            m75.window_w   = 1280u;
            m75.window_h   = 800u;
            bs_window_publish_display_state_to_path(path75, &m75);

            FILE *fp = fopen(path75, "rb");
            uint32_t pub_max_w = 0u, pub_max_h = 0u, pub_cnt = 0u;
            uint32_t std169_mask = 0u;
            if (fp) {
                uint8_t buf[4096];
                size_t got = fread(buf, 1u, sizeof(buf), fp);
                fclose(fp);
                if (got >= 172u) {
                    bs_mem_copy(NULL, &pub_cnt, 4u, buf + 168u, 4u);
                    for (uint32_t i = 0u; i < pub_cnt && (172u + (i + 1u) * 12u) <= got; i++) {
                        uint32_t mw = 0u, mh = 0u;
                        bs_mem_copy(NULL, &mw, 4u, buf + 172u + i * 12u, 4u);
                        bs_mem_copy(NULL, &mh, 4u, buf + 172u + i * 12u + 4u, 4u);
                        if (mw > pub_max_w) pub_max_w = mw;
                        if (mh > pub_max_h) pub_max_h = mh;
                        if (mw == 1280u && mh == 720u)  std169_mask |= (1u << 0);
                        if (mw == 1366u && mh == 768u)  std169_mask |= (1u << 1);
                        if (mw == 1600u && mh == 900u)  std169_mask |= (1u << 2);
                        if (mw == 1920u && mh == 1080u) std169_mask |= (1u << 3);
                        if (mw == 2560u && mh == 1440u) std169_mask |= (1u << 4);
                        if (mw == 3840u && mh == 2160u) std169_mask |= (1u << 5);
                    }
                }
            }
            unlink(path75);
            if (pub_max_w < hw_max_w || pub_max_h < hw_max_h || std169_mask != 0x3Fu) {
                fprintf(stderr, "[FAIL] T7_NATIVE_HARDWARE_CEILING: pub_max=%ux%u hw_max=%ux%u std169=0x%x modes=%u\n",
                        pub_max_w, pub_max_h, hw_max_w, hw_max_h, std169_mask, pub_cnt);
                fails++;
            } else {
                printf("[PASS] T7_NATIVE_HARDWARE_CEILING: cur=1280x800 pub_max=%ux%u hw_max=%ux%u std169=0x%x modes=%u\n",
                       pub_max_w, pub_max_h, hw_max_w, hw_max_h, std169_mask, pub_cnt);
            }
        }

        unlink(pathA);
        unlink(pathB);
        printf("BS_WINDOW_GRAVITY_SUMMARY: fails=%d\n", fails);
        return (fails == 0) ? 0 : 1;
    }
}
