/*
 * Blacksmith/shopkeep/ingress/tests/test_bs_gdi_window_host.mm
 * Public-API verification of Forge Ingress GDI native macOS window hosting
 * (bs_shopkeep_ingress.h BS_INGRESS_WINDOW_GDI_ONLY + real Metal 4 GPU + AppKit NSWindow):
 *   T1: BS_INGRESS_OP_GDI_CREATE (native_window=1) -> live native macOS NSWindow attached
 *   T2: BS_INGRESS_OP_GDI_FLUSH (P_GDI_FLUSH_PRESENT) -> BGRA8 CGImage presented on CALayer
 *   T3: SET_TITLE + SET_FRAME + RESIZE propagate cleanly to native NSWindow & GPU surface
 *   T4: Offscreen surface (native_window=0) creates no NSWindow + clean destroy teardown
 *   T5: Native NSWindow close -> Forge event bus -> display.v1 -> DISP_DRAIN_CMDS (WM_CLOSE)
 *   T6: Vulkan surface claim (DISP_SURFACE) destroys + suppresses GDI NSWindow on that HWND
 */
#include "bs_shopkeep_ingress.h"
#include "bs_abi_vk_wire.h"
#include "bs_abi_patron_services.h"

#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <QuartzCore/QuartzCore.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <pthread.h>
#include "bs_bellows_futex.h"
#include "bs_bellows_lock.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"
#include <cstring>

typedef struct t7_worker_ctx {
    bs_ingress_rt_t *rt;
    uint32_t         sid;
    int              create_rc;
    int              app_running_seen;
    int              done;
} t7_worker_ctx_t;

static void *t7_gdi_loop_worker(void *arg) {
    t7_worker_ctx_t *ctx = (t7_worker_ctx_t *)arg;
    bs_ingress_gdi_create_t cr;
    bs_mem_zero(NULL, &cr, sizeof(cr));
    cr.hwnd          = 0x77001u;
    cr.width         = 240u;
    cr.height        = 160u;
    cr.visible       = 1u;
    cr.native_window = 1u;
    snprintf(cr.title, sizeof(cr.title), "GdiOnlyAppLoopProbe");

    ctx->create_rc = bs_ingress_dispatch(ctx->rt, BS_INGRESS_OP_GDI_CREATE, &cr);
    ctx->sid       = cr.out_surface_id;

    uint64_t t0 = bs_os_uptime_ms();
    while ((bs_os_uptime_ms() - t0) < 1000ull) {
        t7_worker_ctx_t *wptr = ctx;
        CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{
            if ([NSApp isRunning]) {
                __atomic_store_n(&wptr->app_running_seen, 1, __ATOMIC_RELEASE);
            }
        });
        CFRunLoopWakeUp(CFRunLoopGetMain());
        for (int s = 0; s < 50; s++) bs_os_thread_yield();
        if (__atomic_load_n(&ctx->app_running_seen, __ATOMIC_ACQUIRE)) {
            break;
        }
    }

    bs_ingress_rt_destroy(ctx->rt);
    ctx->rt = NULL;
    __atomic_store_n(&ctx->done, 1, __ATOMIC_RELEASE);
    CFRunLoopStop(CFRunLoopGetMain());
    return NULL;
}

static NSWindow *find_live_nswindow(const char *utf8_title);
static NSWindow *find_live_nswindow_prefix(const char *utf8_prefix);

typedef struct t8_upgrade_ctx {
    bs_ingress_rt_t *rt;
    uint32_t         gdi_sid;
    int              gdi_rc;
    int              had_uma_before;
    int              had_gdi_win_before;
    int              upgrade_rc;
    int              gdi_win_gone_after;
    int              game_win_present_after;
    int              app_running_after;
    int              uma_rc;
    uint64_t         uma_ptr;
    uint32_t         uma_bytes;
    int              vk_rc;
    uint32_t         vk_vendor;
    int              gdi_info_rc;
    int              done;
} t8_upgrade_ctx_t;

typedef struct t8_sync_node {
    bs_lock_t     lk;
    bs_waitword_t ww;
    int           done;
} t8_sync_node_t;

static int t8_sync_pred(void *p) {
    t8_sync_node_t *n = (t8_sync_node_t *)p;
    bs_lock_lock(&n->lk);
    int v = n->done;
    bs_lock_unlock(&n->lk);
    return v;
}

static void t8_run_on_main_sync(void (^fn)(void)) {
    t8_sync_node_t node;
    node.lk   = (bs_lock_t)BS_LOCK_INIT;
    node.ww   = (bs_waitword_t)BS_WAITWORD_INIT;
    node.done = 0;
    t8_sync_node_t *np = &node;
    CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{
        fn();
        bs_lock_lock(&np->lk);
        np->done = 1;
        bs_waitword_wake_one(&np->ww);
        bs_lock_unlock(&np->lk);
    });
    CFRunLoopWakeUp(CFRunLoopGetMain());
    (void)bs_waitword_wait(&node.ww, t8_sync_pred, &node, BS_FUTEX_INFINITE);
    bs_lock_lock(&node.lk);
    bs_lock_unlock(&node.lk);
}

static void *t8_gdi_to_full_worker(void *arg) {
    t8_upgrade_ctx_t *ctx = (t8_upgrade_ctx_t *)arg;

    bs_ingress_gdi_create_t cr;
    bs_mem_zero(NULL, &cr, sizeof(cr));
    cr.hwnd          = 0x88001u;
    cr.width         = 240u;
    cr.height        = 160u;
    cr.visible       = 1u;
    cr.native_window = 1u;
    snprintf(cr.title, sizeof(cr.title), "GdiPrePromoteWindow");
    ctx->gdi_rc  = bs_ingress_dispatch(ctx->rt, BS_INGRESS_OP_GDI_CREATE, &cr);
    ctx->gdi_sid = cr.out_surface_id;

    bs_ingress_uma_info_t ui_before;
    bs_mem_zero(NULL, &ui_before, sizeof(ui_before));
    int u0 = bs_ingress_dispatch(ctx->rt, BS_INGRESS_OP_CORE_GET_UMA, &ui_before);
    ctx->had_uma_before = (u0 == BS_INGRESS_OK && ui_before.out_base_ptr != 0ull) ? 1 : 0;

    t8_run_on_main_sync(^{
        ctx->had_gdi_win_before = (find_live_nswindow("GdiPrePromoteWindow") != nil) ? 1 : 0;
        bs_ingress_create_info_t uci;
        bs_mem_zero(NULL, &uci, sizeof(uci));
        uci.abi_version    = BS_INGRESS_ABI_VERSION;
        uci.windowed       = BS_INGRESS_WINDOW_FULL;
        uci.width          = 320u;
        uci.height         = 200u;
        uci.uma_pool_bytes = 4u * 1024u * 1024u;
        uci.window_title   = "PromotedGameWindow";
        ctx->upgrade_rc = bs_ingress_rt_upgrade(ctx->rt, &uci);
        ctx->gdi_win_gone_after     = (find_live_nswindow("GdiPrePromoteWindow") == nil) ? 1 : 0;
        ctx->game_win_present_after = (find_live_nswindow_prefix("PromotedGameWindow") != nil) ? 1 : 0;
    });

    uint64_t t0 = bs_os_uptime_ms();
    while ((bs_os_uptime_ms() - t0) < 1000ull) {
        t8_run_on_main_sync(^{
            if ([NSApp isRunning]) {
                __atomic_store_n(&ctx->app_running_after, 1, __ATOMIC_RELEASE);
            }
        });
        if (__atomic_load_n(&ctx->app_running_after, __ATOMIC_ACQUIRE)) break;
        bs_os_thread_yield();
    }

    bs_ingress_uma_info_t ui_after;
    bs_mem_zero(NULL, &ui_after, sizeof(ui_after));
    ctx->uma_rc    = bs_ingress_dispatch(ctx->rt, BS_INGRESS_OP_CORE_GET_UMA, &ui_after);
    ctx->uma_ptr   = ui_after.out_base_ptr;
    ctx->uma_bytes = ui_after.out_byte_size;

    vk_ask_pkt_t ask;
    vk_ans_props_pkt_t ans;
    bs_mem_zero(NULL, &ask, sizeof(ask));
    bs_mem_zero(NULL, &ans, sizeof(ans));
    ask.qid = 8u;
    ask.query_type = VK_ASK_PROPS;
    bs_ingress_patron_bind_t vkb;
    bs_mem_zero(NULL, &vkb, sizeof(vkb));
    snprintf(vkb.cap_name, sizeof(vkb.cap_name), "%s", VK_RPC_CAP_NAME);
    int brc = bs_ingress_dispatch(ctx->rt, BS_INGRESS_OP_PATRON_BIND, &vkb);
    bs_ingress_patron_call_t ve;
    bs_mem_zero(NULL, &ve, sizeof(ve));
    ve.channel_id = vkb.out_channel_id;
    ve.sub_op     = VK_KIND_ASK;
    ve.in_ptr     = (uint64_t)(uintptr_t)&ask;
    ve.in_len     = (uint32_t)sizeof(ask);
    ve.out_ptr    = (uint64_t)(uintptr_t)&ans;
    ve.out_cap    = (uint32_t)sizeof(ans);
    ctx->vk_rc     = (brc == BS_INGRESS_OK)
                         ? bs_ingress_dispatch(ctx->rt, BS_INGRESS_OP_PATRON_CALL, &ve)
                         : brc;
    ctx->vk_vendor = ans.vendor_id;

    bs_ingress_gdi_info_t ginf;
    bs_mem_zero(NULL, &ginf, sizeof(ginf));
    ginf.surface_id = ctx->gdi_sid;
    ctx->gdi_info_rc = bs_ingress_dispatch(ctx->rt, BS_INGRESS_OP_GDI_GET_INFO, &ginf);

    t8_run_on_main_sync(^{
        bs_ingress_rt_destroy(ctx->rt);
        ctx->rt = NULL;
    });
    __atomic_store_n(&ctx->done, 1, __ATOMIC_RELEASE);
    CFRunLoopStop(CFRunLoopGetMain());
    return NULL;
}

typedef struct t9_headless_gdi_ctx {
    bs_ingress_rt_t *rt;
    int              upg_gdi_rc, gdi_rc, gdi_win_seen, app_running_seen;
    int              upg_full_rc, downgrade_rc, dup_gdi_win_seen, done;
    uint32_t         gdi_sid;
} t9_headless_gdi_ctx_t;

static void *t9_headless_to_gdi_worker(void *arg) {
    t9_headless_gdi_ctx_t *ctx = (t9_headless_gdi_ctx_t *)arg;
    bs_ingress_create_info_t uci = { .abi_version = BS_INGRESS_ABI_VERSION, .windowed = BS_INGRESS_WINDOW_GDI_ONLY };
    ctx->upg_gdi_rc = bs_ingress_rt_upgrade(ctx->rt, &uci);

    bs_ingress_gdi_create_t cr;
    bs_mem_zero(NULL, &cr, sizeof(cr));
    cr.hwnd = 0x99001u; cr.width = 240u; cr.height = 160u; cr.visible = 1u; cr.native_window = 1u;
    snprintf(cr.title, sizeof(cr.title), "HeadlessPromotedGdiWindow");
    ctx->gdi_rc  = bs_ingress_dispatch(ctx->rt, BS_INGRESS_OP_GDI_CREATE, &cr);
    ctx->gdi_sid = cr.out_surface_id;

    uint64_t t0 = bs_os_uptime_ms();
    while ((bs_os_uptime_ms() - t0) < 1000ull) {
        t8_run_on_main_sync(^{
            if (find_live_nswindow("HeadlessPromotedGdiWindow") != nil) ctx->gdi_win_seen = 1;
            if ([NSApp isRunning]) ctx->app_running_seen = 1;
        });
        if (ctx->gdi_win_seen && ctx->app_running_seen) break;
        bs_os_thread_yield();
    }

    t8_run_on_main_sync(^{
        bs_ingress_create_info_t fci = {
            .abi_version = BS_INGRESS_ABI_VERSION, .windowed = BS_INGRESS_WINDOW_FULL,
            .width = 320u, .height = 200u, .window_title = "T9FullWindow",
        };
        ctx->upg_full_rc  = bs_ingress_rt_upgrade(ctx->rt, &fci);
        ctx->downgrade_rc = bs_ingress_rt_upgrade(ctx->rt, &uci);
    });
    bs_ingress_gdi_create_t cr2;
    bs_mem_zero(NULL, &cr2, sizeof(cr2));
    cr2.hwnd = 0x99002u; cr2.width = 160u; cr2.height = 120u; cr2.visible = 1u; cr2.native_window = 1u;
    snprintf(cr2.title, sizeof(cr2.title), "T9NoDowngradeDup");
    (void)bs_ingress_dispatch(ctx->rt, BS_INGRESS_OP_GDI_CREATE, &cr2);
    t8_run_on_main_sync(^{
        ctx->dup_gdi_win_seen = (find_live_nswindow("T9NoDowngradeDup") != nil) ? 1 : 0;
        bs_ingress_rt_destroy(ctx->rt);
        ctx->rt = NULL;
    });
    __atomic_store_n(&ctx->done, 1, __ATOMIC_RELEASE);
    CFRunLoopStop(CFRunLoopGetMain());
    return NULL;
}

static void t5_cmd_wake_cb(void *ctx) {
    __atomic_fetch_add((uint32_t *)ctx, 1u, __ATOMIC_RELEASE);
}

static NSWindow *find_live_nswindow(const char *utf8_title) {
    NSString *want = [NSString stringWithUTF8String:utf8_title];
    if (!want) return nil;
    for (NSWindow *w in [NSApp windows]) {
        if (w.contentView != nil && [w.title isEqualToString:want]) {
            return w;
        }
    }
    return nil;
}

static NSWindow *find_live_nswindow_prefix(const char *utf8_prefix) {
    NSString *want = [NSString stringWithUTF8String:utf8_prefix];
    if (!want) return nil;
    for (NSWindow *w in [NSApp windows]) {
        if (w.contentView != nil && [w.title hasPrefix:want]) {
            return w;
        }
    }
    return nil;
}

static uint32_t count_live_nswindows(void) {
    uint32_t n = 0u;
    for (NSWindow *w in [NSApp windows]) {
        if (w.contentView != nil) n++;
    }
    return n;
}

static void get_nswindow_content_dims(NSWindow *w, uint32_t *out_w, uint32_t *out_h) {
    NSRect content = [w contentRectForFrameRect:w.frame];
    *out_w = (content.size.width  > 0.0) ? (uint32_t)llround(content.size.width)  : 0u;
    *out_h = (content.size.height > 0.0) ? (uint32_t)llround(content.size.height) : 0u;
}

int main(void) {
    @autoreleasepool {
        int fails = 0;
        [NSApplication sharedApplication];
        uint32_t baseline_windows = count_live_nswindows();

        bs_ingress_create_info_t ci;
        bs_mem_zero(NULL, &ci, sizeof(ci));
        ci.abi_version = BS_INGRESS_ABI_VERSION;
        ci.windowed    = BS_INGRESS_WINDOW_GDI_ONLY;
        bs_ingress_rt_t *rt = bs_ingress_rt_create(&ci);
        if (!rt) {
            fprintf(stderr, "[FAIL] T1_HOST_CREATE: bs_ingress_rt_create(GDI_ONLY) returned NULL\n");
            return 1;
        }

        /* T1: Create windowed GDI surface (start hidden so automated CI does not pop focus) */
        bs_ingress_gdi_create_t cr;
        bs_mem_zero(NULL, &cr, sizeof(cr));
        cr.hwnd          = 0x1234u;
        cr.width         = 320u;
        cr.height        = 200u;
        cr.x             = 120;
        cr.y             = 100;
        cr.visible       = 0u;
        cr.native_window = 1u;
        snprintf(cr.title, sizeof(cr.title), "Blacksmith Native GDI Window");

        int rc = bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_CREATE, &cr);
        NSWindow *w1 = find_live_nswindow("Blacksmith Native GDI Window");
        uint32_t cw1 = 0u, ch1 = 0u;
        if (w1) get_nswindow_content_dims(w1, &cw1, &ch1);

        bs_ingress_gdi_info_t info;
        bs_mem_zero(NULL, &info, sizeof(info));
        info.surface_id = cr.out_surface_id;
        int irc = bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_GET_INFO, &info);

        if (rc != BS_INGRESS_OK || cr.out_surface_id == 0u || irc != BS_INGRESS_OK ||
            !w1 || cw1 != 320u || ch1 != 200u ||
            info.out_width != 320u || info.out_height != 200u || info.out_flush_count != 0ull ||
            w1.contentView.layer.contents != nil) {
            fprintf(stderr, "[FAIL] T1_WINDOWED_CREATE: rc=%d id=%u irc=%d win=%p %ux%u gpu=%ux%u\n",
                    rc, cr.out_surface_id, irc, (__bridge void *)w1, cw1, ch1,
                    info.out_width, info.out_height);
            fails++;
        } else {
            printf("[PASS] T1_WINDOWED_CREATE: id=%u attached native macOS NSWindow '%s' (%ux%u)\n",
                   cr.out_surface_id, cr.title, cw1, ch1);
        }

        /* T2: Flush with P_GDI_FLUSH_PRESENT pushes BGRA8 frame to native NSWindow CALayer */
        {
            uint32_t nbytes = 320u * 200u * 4u;
            uint8_t *px = (uint8_t *)bs_mem_host_alloc(NULL, nbytes, 16u);
            for (uint32_t i = 0u; i < 320u * 200u; i++) {
                px[i * 4u + 0u] = 0x10u;
                px[i * 4u + 1u] = 0x90u;
                px[i * 4u + 2u] = 0xF0u;
                px[i * 4u + 3u] = 0x00u; /* Force opaque alpha */
            }

            bs_ingress_gdi_flush_t fl;
            bs_mem_zero(NULL, &fl, sizeof(fl));
            fl.surface_id = cr.out_surface_id;
            fl.src_width  = 320u;
            fl.src_height = 200u;
            fl.src_pitch  = 320u * 4u;
            fl.flags      = P_GDI_FLUSH_OPAQUE_ALPHA | P_GDI_FLUSH_PRESENT;
            fl.byte_len   = nbytes;
            fl.pixels_ptr = (uint64_t)(uintptr_t)px;

            int frc = bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_FLUSH, &fl);
            bs_mem_host_free(NULL, px);

            bs_mem_zero(NULL, &info, sizeof(info));
            info.surface_id = cr.out_surface_id;
            bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_GET_INFO, &info);

            id contents = w1 ? w1.contentView.layer.contents : nil;
            size_t img_w = 0u, img_h = 0u;
            if (contents && CFGetTypeID((__bridge CFTypeRef)contents) == CGImageGetTypeID()) {
                CGImageRef cg = (__bridge CGImageRef)contents;
                img_w = CGImageGetWidth(cg);
                img_h = CGImageGetHeight(cg);
            }

            if (frc != BS_INGRESS_OK || img_w != 320u || img_h != 200u ||
                info.out_flush_count != 1ull) {
                fprintf(stderr, "[FAIL] T2_FLUSH_PRESENT: frc=%d img=%zux%zu flush=%llu\n",
                        frc, img_w, img_h, (unsigned long long)info.out_flush_count);
                fails++;
            } else {
                printf("[PASS] T2_FLUSH_PRESENT: gdi.v1 -> present_sink -> native NSWindow CALayer (%zux%zu, flush=1)\n",
                       img_w, img_h);
            }
        }

        /* T3: Dynamic title, frame, and GPU surface resize */
        {
            bs_ingress_gdi_title_t tl;
            bs_mem_zero(NULL, &tl, sizeof(tl));
            tl.surface_id = cr.out_surface_id;
            snprintf(tl.title, sizeof(tl.title), "Updated Launcher Title");
            int trc = bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_SET_TITLE, &tl);

            bs_ingress_gdi_frame_t fr = { cr.out_surface_id, 220, 160, 480u, 300u, 0u };
            int mrc = bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_SET_FRAME, &fr);

            bs_ingress_gdi_resize_t rs = { cr.out_surface_id, 480u, 300u, 0u };
            int rrc = bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_RESIZE, &rs);

            NSWindow *w3 = find_live_nswindow("Updated Launcher Title");
            uint32_t cw3 = 0u, ch3 = 0u;
            if (w3) get_nswindow_content_dims(w3, &cw3, &ch3);

            bs_mem_zero(NULL, &info, sizeof(info));
            info.surface_id = cr.out_surface_id;
            bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_GET_INFO, &info);

            if (trc != BS_INGRESS_OK || mrc != BS_INGRESS_OK || rrc != BS_INGRESS_OK ||
                !w3 || cw3 != 480u || ch3 != 300u ||
                info.out_width != 480u || info.out_height != 300u) {
                fprintf(stderr, "[FAIL] T3_TITLE_FRAME_RESIZE: rc=(%d,%d,%d) win=%p %ux%u gpu=%ux%u\n",
                        trc, mrc, rrc, (__bridge void *)w3, cw3, ch3,
                        info.out_width, info.out_height);
                fails++;
            } else {
                printf("[PASS] T3_TITLE_FRAME_RESIZE: title='Updated Launcher Title' win=%ux%u gpu=%ux%u\n",
                       cw3, ch3, info.out_width, info.out_height);
            }
        }

        /* T4: Offscreen surface (native_window=0) creates no NSWindow + destroy tears down cleanly */
        {
            uint32_t before_off = count_live_nswindows();
            bs_ingress_gdi_create_t off;
            bs_mem_zero(NULL, &off, sizeof(off));
            off.hwnd          = 0u;
            off.width         = 64u;
            off.height        = 64u;
            off.native_window = 0u;
            int orc = bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_CREATE, &off);
            uint32_t after_off = count_live_nswindows();

            bs_ingress_gdi_destroy_t ds = { cr.out_surface_id, 0u };
            int drc = bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_DESTROY, &ds);
            NSWindow *after_win = find_live_nswindow("Updated Launcher Title");

            bs_mem_zero(NULL, &info, sizeof(info));
            info.surface_id = cr.out_surface_id;
            int after_info = bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_GET_INFO, &info);

            bs_ingress_gdi_destroy_t doff = { off.out_surface_id, 0u };
            bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_DESTROY, &doff);

            if (orc != BS_INGRESS_OK || off.out_surface_id == 0u ||
                after_off != before_off || drc != BS_INGRESS_OK ||
                after_win != nil || after_info == BS_INGRESS_OK) {
                fprintf(stderr, "[FAIL] T4_OFFSCREEN_AND_DESTROY: orc=%d wins=%u->%u drc=%d win=%p info=%d\n",
                        orc, before_off, after_off, drc, (__bridge void *)after_win, after_info);
                fails++;
            } else {
                printf("[PASS] T4_OFFSCREEN_AND_DESTROY: offscreen has no NSWindow, windowed surface destroyed cleanly\n");
            }
        }

        /* T5: Native macOS NSWindow close routes through Forge event bus -> display.v1 -> WM_CLOSE */
        {
            bs_display_cmd_t cmds[64];
            bs_ingress_disp_drain_t dr;
            bs_mem_zero(NULL, &dr, sizeof(dr));
            dr.out_cmds_ptr = (uint64_t)(uintptr_t)cmds;
            dr.max_cmds     = 64u;
            bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_DRAIN_CMDS, &dr); /* clear stale */

            bs_ingress_gdi_create_t cr5;
            bs_mem_zero(NULL, &cr5, sizeof(cr5));
            cr5.hwnd          = 0x7788u;
            cr5.width         = 240u;
            cr5.height        = 160u;
            cr5.visible       = 0u;
            cr5.native_window = 1u;
            snprintf(cr5.title, sizeof(cr5.title), "Forge Input Bus Window");

            uint32_t wake_hits = 0u;
            bs_ingress_rt_set_cmd_wake_cb(rt, t5_cmd_wake_cb, &wake_hits);
            int c5 = bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_CREATE, &cr5);
            NSWindow *w5 = find_live_nswindow("Forge Input Bus Window");
            if (w5) {
                [w5 close]; /* Standard AppKit NSWindow close triggers delegate windowWillClose: */
            }
            bs_ingress_rt_set_cmd_wake_cb(rt, NULL, NULL);

            dr.out_count = 0u;
            bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_DRAIN_CMDS, &dr);

            int saw_attach = 0, saw_sc_close = 0, saw_wm_close = 0;
            for (uint32_t i = 0u; i < dr.out_count; i++) {
                if (cmds[i].op == BS_DISPLAY_OP_ATTACH && cmds[i].a == 0x7788u) saw_attach = 1;
                if (cmds[i].op == BS_DISPLAY_OP_POST_TOP && cmds[i].a == 0x0112u && cmds[i].b == 0xF060u) saw_sc_close = 1;
                if (cmds[i].op == BS_DISPLAY_OP_POST_TOP && cmds[i].a == 0x0010u) saw_wm_close = 1;
            }
            bs_ingress_gdi_destroy_t d5 = { cr5.out_surface_id, 0u };
            bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_DESTROY, &d5);

            if (c5 != BS_INGRESS_OK || !w5 || !saw_attach || !saw_sc_close || !saw_wm_close ||
                __atomic_load_n(&wake_hits, __ATOMIC_ACQUIRE) == 0u) {
                fprintf(stderr, "[FAIL] T5_FORGE_INPUT_BUS: c5=%d w5=%p attach=%d sc=%d wm=%d wakes=%u cmds=%u\n",
                        c5, (__bridge void *)w5, saw_attach, saw_sc_close, saw_wm_close, wake_hits, dr.out_count);
                fails++;
            } else {
                printf("[PASS] T5_FORGE_INPUT_BUS: native NSWindow close -> Forge bus -> DISP_DRAIN_CMDS + cmd_wake_cb=%u\n",
                       wake_hits);
            }
        }

        /* T6: Claiming a Win32 HWND for Vulkan via BS_INGRESS_OP_DISP_SURFACE tears down its
         * duplicate native macOS GDI window and suppresses future native GDI windows on that
         * HWND, while non-Vulkan HWNDs continue to receive native GDI windows normally. */
        {
            bs_ingress_gdi_create_t cr6;
            bs_mem_zero(NULL, &cr6, sizeof(cr6));
            cr6.hwnd          = 0x1007Au;
            cr6.width         = 320u;
            cr6.height        = 200u;
            cr6.visible       = 0u;
            cr6.native_window = 1u;
            snprintf(cr6.title, sizeof(cr6.title), "DOOMEternal Duplicate");

            int c6 = bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_CREATE, &cr6);
            int had_before = (find_live_nswindow("DOOMEternal Duplicate") != nil);

            bs_ingress_disp_surface_t vk_claim = { 0x1007Au, 0u }; /* facts=0 (non-GDI) -> Vulkan claim */
            int vrc = bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_SURFACE, &vk_claim);
            int has_after = (find_live_nswindow("DOOMEternal Duplicate") != nil);

            bs_ingress_gdi_destroy_t d6a = { cr6.out_surface_id, 0u };
            bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_DESTROY, &d6a);

            bs_ingress_gdi_create_t cr6b;
            bs_mem_zero(NULL, &cr6b, sizeof(cr6b));
            cr6b.hwnd          = 0x1007Au;
            cr6b.width         = 320u;
            cr6b.height        = 200u;
            cr6b.visible       = 0u;
            cr6b.native_window = 1u;
            snprintf(cr6b.title, sizeof(cr6b.title), "DOOMEternal Recreated");
            int c6b = bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_CREATE, &cr6b);
            int has_recreate = (find_live_nswindow("DOOMEternal Recreated") != nil);
            bs_ingress_gdi_destroy_t d6b = { cr6b.out_surface_id, 0u };
            bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_DESTROY, &d6b);

            bs_ingress_gdi_create_t cr6c;
            bs_mem_zero(NULL, &cr6c, sizeof(cr6c));
            cr6c.hwnd          = 0x20001u;
            cr6c.width         = 200u;
            cr6c.height        = 120u;
            cr6c.visible       = 0u;
            cr6c.native_window = 1u;
            snprintf(cr6c.title, sizeof(cr6c.title), "Unclaimed Launcher");
            int c6c = bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_CREATE, &cr6c);
            int has_other = (find_live_nswindow("Unclaimed Launcher") != nil);
            bs_ingress_gdi_destroy_t d6c = { cr6c.out_surface_id, 0u };
            bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_DESTROY, &d6c);

            if (c6 != BS_INGRESS_OK || vrc != BS_INGRESS_OK || !had_before ||
                has_after || c6b != BS_INGRESS_OK || has_recreate ||
                c6c != BS_INGRESS_OK || !has_other) {
                fprintf(stderr, "[FAIL] T6_VK_CLAIM_SUPPRESSES_GDI_WINDOW: c6=%d vrc=%d before=%d after=%d c6b=%d rec=%d c6c=%d other=%d\n",
                        c6, vrc, had_before, has_after, c6b, has_recreate, c6c, has_other);
                fails++;
            } else {
                printf("[PASS] T6_VK_CLAIM_SUPPRESSES_GDI_WINDOW: DISP_SURFACE claim destroyed + suppressed GDI NSWindow on 0x1007A, kept 0x20001\n");
            }
        }

        bs_ingress_rt_destroy(rt);
        uint32_t final_windows = count_live_nswindows();
        if (final_windows != baseline_windows) {
            fprintf(stderr, "[FAIL] TEARDOWN_WINDOW_LEAK: baseline=%u final=%u\n",
                    baseline_windows, final_windows);
            fails++;
        }

        /* T7: Background worker creating a visible GDI_ONLY surface while Thread 0 pumps
         * raw CFRunLoopRunInMode (exact Wine wineblacksmith.drv condition) must start
         * [NSApp run] and stop it cleanly on bs_ingress_rt_destroy(). */
        {
            bs_ingress_create_info_t ci7;
            bs_mem_zero(NULL, &ci7, sizeof(ci7));
            ci7.abi_version = BS_INGRESS_ABI_VERSION;
            ci7.windowed    = BS_INGRESS_WINDOW_GDI_ONLY;
            bs_ingress_rt_t *rt7 = bs_ingress_rt_create(&ci7);
            if (!rt7) {
                fprintf(stderr, "[FAIL] T7_GDI_ONLY_APP_LOOP: rt_create failed\n");
                fails++;
            } else {
                t7_worker_ctx_t wctx;
                bs_mem_zero(NULL, &wctx, sizeof(wctx));
                wctx.rt = rt7;
                pthread_t th;
                pthread_create(&th, NULL, t7_gdi_loop_worker, &wctx);
                uint64_t t0 = bs_os_uptime_ms();
                while (!__atomic_load_n(&wctx.done, __ATOMIC_ACQUIRE) &&
                       (bs_os_uptime_ms() - t0) < 2500ull) {
                    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
                }
                pthread_join(th, NULL);
                uint32_t after7 = count_live_nswindows();
                if (wctx.create_rc != BS_INGRESS_OK || wctx.sid == 0u ||
                    !wctx.app_running_seen || [NSApp isRunning] ||
                    after7 != baseline_windows) {
                    fprintf(stderr, "[FAIL] T7_GDI_ONLY_APP_LOOP: rc=%d sid=%u seen=%d still_running=%d wins=%u/%u\n",
                            wctx.create_rc, wctx.sid, wctx.app_running_seen,
                            [NSApp isRunning] ? 1 : 0, after7, baseline_windows);
                    fails++;
                } else {
                    printf("[PASS] T7_GDI_ONLY_APP_LOOP: GDI_ONLY visible window promoted CFRunLoop -> NSApp.run() and stopped cleanly\n");
                }
            }
        }

        /* T8: In-place GDI_ONLY (uma=0) -> FULL + 4 MiB Bellows VM UMA promotion */
        {
            bs_ingress_create_info_t ci8;
            bs_mem_zero(NULL, &ci8, sizeof(ci8));
            ci8.abi_version = BS_INGRESS_ABI_VERSION;
            ci8.windowed    = BS_INGRESS_WINDOW_GDI_ONLY;
            bs_ingress_rt_t *rt8 = bs_ingress_rt_create(&ci8);
            if (!rt8) {
                fprintf(stderr, "[FAIL] T8_GDI_TO_FULL_UPGRADE: rt_create failed\n");
                fails++;
            } else {
                t8_upgrade_ctx_t uctx;
                bs_mem_zero(NULL, &uctx, sizeof(uctx));
                uctx.rt = rt8;
                pthread_t th;
                pthread_create(&th, NULL, t8_gdi_to_full_worker, &uctx);
                uint64_t t0 = bs_os_uptime_ms();
                while (!__atomic_load_n(&uctx.done, __ATOMIC_ACQUIRE) &&
                       (bs_os_uptime_ms() - t0) < 3500ull) {
                    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
                }
                pthread_join(th, NULL);
                uint32_t after8 = count_live_nswindows();
                int uma_ok = (uctx.uma_rc == BS_INGRESS_OK && uctx.uma_ptr != 0ull &&
                              (uctx.uma_ptr & 16383ull) == 0ull &&
                              uctx.uma_bytes >= 4u * 1024u * 1024u);
                if (uctx.gdi_rc != BS_INGRESS_OK || uctx.gdi_sid == 0u ||
                    uctx.had_uma_before != 0 || !uctx.had_gdi_win_before ||
                    uctx.upgrade_rc != BS_INGRESS_OK || !uctx.gdi_win_gone_after ||
                    !uctx.game_win_present_after || !uctx.app_running_after ||
                    !uma_ok || uctx.vk_rc != BS_INGRESS_OK || uctx.vk_vendor != 0x10DEu ||
                    uctx.gdi_info_rc != BS_INGRESS_OK || [NSApp isRunning] ||
                    after8 != baseline_windows) {
                    fprintf(stderr,
                            "[FAIL] T8_GDI_TO_FULL_UPGRADE: gdi=%d sid=%u pre_uma=%d pre_win=%d "
                            "upg=%d gdi_gone=%d game_win=%d app=%d uma=(%d,0x%llx,%u) "
                            "vk=(%d,0x%x) ginf=%d run=%d wins=%u/%u\n",
                            uctx.gdi_rc, uctx.gdi_sid, uctx.had_uma_before, uctx.had_gdi_win_before,
                            uctx.upgrade_rc, uctx.gdi_win_gone_after, uctx.game_win_present_after,
                            uctx.app_running_after, uctx.uma_rc, (unsigned long long)uctx.uma_ptr,
                            uctx.uma_bytes, uctx.vk_rc, uctx.vk_vendor, uctx.gdi_info_rc,
                            [NSApp isRunning] ? 1 : 0, after8, baseline_windows);
                    fails++;
                } else {
                    printf("[PASS] T8_GDI_TO_FULL_UPGRADE: in-place GDI_ONLY -> FULL + 4 MiB Bellows VM UMA + VK_ASK_PROPS + clean stop\n");
                }
            }
        }

        /* T9: In-place HEADLESS -> GDI_ONLY promotion + no FULL -> GDI_ONLY downgrade */
        {
            bs_ingress_create_info_t ci9 = { .abi_version = BS_INGRESS_ABI_VERSION, .windowed = BS_INGRESS_WINDOW_HEADLESS };
            bs_ingress_rt_t *rt9 = bs_ingress_rt_create(&ci9);
            if (!rt9) {
                fprintf(stderr, "[FAIL] T9_HEADLESS_TO_GDI_UPGRADE: rt_create failed\n");
                fails++;
            } else {
                t9_headless_gdi_ctx_t ctx9;
                bs_mem_zero(NULL, &ctx9, sizeof(ctx9));
                ctx9.rt = rt9;
                pthread_t th;
                pthread_create(&th, NULL, t9_headless_to_gdi_worker, &ctx9);
                uint64_t t0 = bs_os_uptime_ms();
                while (!__atomic_load_n(&ctx9.done, __ATOMIC_ACQUIRE) && (bs_os_uptime_ms() - t0) < 3500ull) {
                    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
                }
                pthread_join(th, NULL);
                uint32_t after9 = count_live_nswindows();
                if (ctx9.upg_gdi_rc != BS_INGRESS_OK || ctx9.gdi_rc != BS_INGRESS_OK ||
                    ctx9.gdi_sid == 0u || !ctx9.gdi_win_seen || !ctx9.app_running_seen ||
                    ctx9.upg_full_rc != BS_INGRESS_OK || ctx9.downgrade_rc != BS_INGRESS_OK ||
                    ctx9.dup_gdi_win_seen || [NSApp isRunning] || after9 != baseline_windows) {
                    fprintf(stderr, "[FAIL] T9_HEADLESS_TO_GDI_UPGRADE: upg=%d gdi=%d sid=%u win=%d app=%d full=%d dng=%d dup=%d run=%d wins=%u/%u\n",
                            ctx9.upg_gdi_rc, ctx9.gdi_rc, ctx9.gdi_sid, ctx9.gdi_win_seen, ctx9.app_running_seen,
                            ctx9.upg_full_rc, ctx9.downgrade_rc, ctx9.dup_gdi_win_seen,
                            [NSApp isRunning] ? 1 : 0, after9, baseline_windows);
                    fails++;
                } else {
                    printf("[PASS] T9_HEADLESS_TO_GDI_UPGRADE: HEADLESS -> GDI_ONLY created NSWindow + NSApp.run(), and FULL rejected downgrade\n");
                }
            }
        }

        printf("P_GDI_WINDOW_HOST_SUMMARY: fails=%d\n", fails);
        return fails ? 1 : 0;
    }
}
