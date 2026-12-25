/*
 * Blacksmith/window/tests/test_bs_surface_window.c
 * Pure-C11 behavioral verification of the sealed bs_surface_window API.
 *
 * Compiled with -std=c11 -Wall -Wextra -Werror (proves zero ObjC/AppKit/Metal/
 * Forge/GDI/Wine leaks in bs_window_surface.h) and exercises exclusively the
 * opaque public API (zero internal NSWindow/CALayer inspection):
 *   T1: Create native desktop window with exact title (no game capture suffix)
 *   T2: Present tight + padded-stride BGRA8 bitmaps & reject invalid args
 *   T3: Dynamic title, frame move/resize, hide/show state transitions
 *   T4: Multi-instance isolation & closing one window fires CLOSE callback
 *       without affecting the sibling window
 */
#include "bs_window.h"
#include "bs_window_surface.h"

#include <CoreFoundation/CoreFoundation.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include "bs_bellows_mem_ops.h"
#include <string.h>

typedef struct bg_close_ctx {
    bs_surface_window_t *sw;
    int                  rc;
    int                  done;
} bg_close_ctx_t;

static void *bg_close_thread(void *arg) {
    bg_close_ctx_t *ctx = (bg_close_ctx_t *)arg;
    ctx->rc = bs_surface_window_request_close(ctx->sw);
    __atomic_store_n(&ctx->done, 1, __ATOMIC_RELEASE);
    CFRunLoopStop(CFRunLoopGetMain());
    return NULL;
}

typedef struct bg_present_ctx {
    bs_surface_window_t *sw;
    int                  all_ok;
    int                  done;
} bg_present_ctx_t;

static void *bg_present_thread(void *arg) {
    bg_present_ctx_t *ctx = (bg_present_ctx_t *)arg;
    uint8_t px[32u * 32u * 4u];
    bs_mem_fill(NULL, px, 0x77u, sizeof(px));
    int ok = 1;
    for (int i = 0; i < 8; i++) {
        if (bs_surface_window_present_bgra(ctx->sw, 32u, 32u, 128u, px) != BS_SURFACE_WIN_OK) ok = 0;
    }
    ctx->all_ok = ok;
    __atomic_store_n(&ctx->done, 1, __ATOMIC_RELEASE);
    CFRunLoopStop(CFRunLoopGetMain());
    return NULL;
}

typedef struct test_cb_ctx {
    uint32_t close_count;
    uint32_t resize_count;
    uint32_t last_w;
    uint32_t last_h;
} test_cb_ctx_t;

static void on_win_ev(void *user_ctx, const bs_surface_window_event_t *ev) {
    test_cb_ctx_t *ctx = (test_cb_ctx_t *)user_ctx;
    if (!ctx || !ev) return;
    if (ev->event_type == BS_SURFACE_WIN_EVENT_CLOSE) {
        ctx->close_count++;
    } else if (ev->event_type == BS_SURFACE_WIN_EVENT_RESIZE) {
        ctx->resize_count++;
        ctx->last_w = ev->width;
        ctx->last_h = ev->height;
    }
}

int main(void) {
    int fails = 0;

    /* T1: Create window with exact title and initial geometry */
    test_cb_ctx_t ctx1;
    bs_mem_zero(NULL, &ctx1, sizeof(ctx1));

    bs_surface_window_create_info_t ci;
    bs_mem_zero(NULL, &ci, sizeof(ci));
    ci.x               = 140;
    ci.y               = 120;
    ci.width           = 320u;
    ci.height          = 240u;
    ci.visible         = 0u; /* Offscreen/hidden for clean automated CI */
    ci.title           = "Test Launcher";
    ci.on_window_event = on_win_ev;
    ci.user_ctx        = &ctx1;

    bs_surface_window_t *w1 = bs_surface_window_create(&ci);
    if (!w1) {
        fprintf(stderr, "[FAIL] T1_CREATE: bs_surface_window_create returned NULL\n");
        return 1;
    }

    bs_surface_window_state_t st;
    bs_mem_zero(NULL, &st, sizeof(st));
    int rc = bs_surface_window_get_state(w1, &st);
    if (rc != BS_SURFACE_WIN_OK || st.width != 320u || st.height != 240u ||
        st.visible != 0u || st.closed != 0u || st.present_count != 0ull ||
        strcmp(st.title, "Test Launcher") != 0) {
        fprintf(stderr, "[FAIL] T1_STATE: rc=%d %ux%u vis=%u closed=%u title='%s'\n",
                rc, st.width, st.height, st.visible, st.closed, st.title);
        fails++;
    } else {
        printf("[PASS] T1_CREATE_AND_STATE: exact title='%s' %ux%u\n", st.title, st.width, st.height);
    }

    /* T2: Present tight + padded-stride BGRA8 frames and validate error paths */
    {
        uint8_t tight_px[64u * 32u * 4u];
        for (uint32_t i = 0u; i < 64u * 32u; i++) {
            tight_px[i * 4u + 0u] = 0x20u;
            tight_px[i * 4u + 1u] = 0x80u;
            tight_px[i * 4u + 2u] = 0xE0u;
            tight_px[i * 4u + 3u] = 0xFFu;
        }
        int rc_tight = bs_surface_window_present_bgra(w1, 64u, 32u, 64u * 4u, tight_px);

        /* Padded stride (width=40 -> row=160, stride=256) */
        uint8_t pad_px[256u * 20u];
        bs_mem_fill(NULL, pad_px, (uint8_t)(0xAA), sizeof(pad_px));
        int rc_pad = bs_surface_window_present_bgra(w1, 40u, 20u, 256u, pad_px);

        /* Invalid arguments must be rejected cleanly */
        int rc_bad_stride = bs_surface_window_present_bgra(w1, 40u, 20u, 80u, pad_px);
        int rc_bad_null   = bs_surface_window_present_bgra(w1, 40u, 20u, 160u, NULL);
        int rc_bad_zero   = bs_surface_window_present_bgra(w1, 0u, 20u, 160u, pad_px);

        bs_mem_zero(NULL, &st, sizeof(st));
        bs_surface_window_get_state(w1, &st);

        if (rc_tight != BS_SURFACE_WIN_OK || rc_pad != BS_SURFACE_WIN_OK ||
            rc_bad_stride != BS_SURFACE_WIN_ERR_INVALID ||
            rc_bad_null != BS_SURFACE_WIN_ERR_INVALID ||
            rc_bad_zero != BS_SURFACE_WIN_ERR_INVALID ||
            st.presented_width != 40u || st.presented_height != 20u ||
            st.present_count != 2ull) {
            fprintf(stderr, "[FAIL] T2_PRESENT_BGRA: tight=%d pad=%d bad=(%d,%d,%d) pres=%ux%u cnt=%llu\n",
                    rc_tight, rc_pad, rc_bad_stride, rc_bad_null, rc_bad_zero,
                    st.presented_width, st.presented_height, (unsigned long long)st.present_count);
            fails++;
        } else {
            printf("[PASS] T2_PRESENT_BGRA: tight+padded OK, bad args rejected, count=%llu\n",
                   (unsigned long long)st.present_count);
        }
    }

    /* T3: Update title and frame (move, resize, show, hide) */
    {
        int rc_t = bs_surface_window_set_title(w1, "Renamed Native Dialog");
        int rc_f1 = bs_surface_window_set_frame(w1, 200, 180, 480u, 300u, 1u);
        bs_surface_window_state_t st_shown;
        bs_mem_zero(NULL, &st_shown, sizeof(st_shown));
        bs_surface_window_get_state(w1, &st_shown);

        int rc_f2 = bs_surface_window_set_frame(w1, 200, 180, 480u, 300u, 0u);
        bs_surface_window_state_t st_hidden;
        bs_mem_zero(NULL, &st_hidden, sizeof(st_hidden));
        bs_surface_window_get_state(w1, &st_hidden);

        if (rc_t != BS_SURFACE_WIN_OK || rc_f1 != BS_SURFACE_WIN_OK || rc_f2 != BS_SURFACE_WIN_OK ||
            strcmp(st_shown.title, "Renamed Native Dialog") != 0 ||
            st_shown.width != 480u || st_shown.height != 300u || st_shown.visible != 1u ||
            st_hidden.visible != 0u) {
            fprintf(stderr, "[FAIL] T3_TITLE_FRAME: rc=(%d,%d,%d) title='%s' %ux%u vis=(%u->%u)\n",
                    rc_t, rc_f1, rc_f2, st_shown.title, st_shown.width, st_shown.height,
                    st_shown.visible, st_hidden.visible);
            fails++;
        } else {
            printf("[PASS] T3_TITLE_FRAME: title='%s' %ux%u show/hide verified\n",
                   st_shown.title, st_shown.width, st_shown.height);
        }
    }

    /* T4: Multi-instance isolation & closing w1 does not close or disturb w2 */
    {
        test_cb_ctx_t ctx2;
        bs_mem_zero(NULL, &ctx2, sizeof(ctx2));
        bs_surface_window_create_info_t ci2;
        bs_mem_zero(NULL, &ci2, sizeof(ci2));
        ci2.width           = 200u;
        ci2.height          = 150u;
        ci2.visible         = 0u;
        ci2.title           = "Sibling Window";
        ci2.on_window_event = on_win_ev;
        ci2.user_ctx        = &ctx2;

        bs_surface_window_t *w2 = bs_surface_window_create(&ci2);
        if (!w2) {
            fprintf(stderr, "[FAIL] T4_MULTI_CREATE: sibling returned NULL\n");
            fails++;
        } else {
            int rc_close = bs_surface_window_request_close(w1);

            bs_surface_window_state_t st1, st2;
            bs_mem_zero(NULL, &st1, sizeof(st1));
            bs_mem_zero(NULL, &st2, sizeof(st2));
            bs_surface_window_get_state(w1, &st1);
            bs_surface_window_get_state(w2, &st2);

            /* Presenting to a closed window must return BS_SURFACE_WIN_ERR_CLOSED */
            uint8_t px4[16u * 16u * 4u];
            bs_mem_fill(NULL, px4, (uint8_t)(0x55), sizeof(px4));
            int rc_pres_closed = bs_surface_window_present_bgra(w1, 16u, 16u, 64u, px4);
            int rc_pres_w2     = bs_surface_window_present_bgra(w2, 16u, 16u, 64u, px4);

            if (rc_close != BS_SURFACE_WIN_OK || st1.closed != 1u || ctx1.close_count != 1u ||
                rc_pres_closed != BS_SURFACE_WIN_ERR_CLOSED ||
                st2.closed != 0u || ctx2.close_count != 0u ||
                strcmp(st2.title, "Sibling Window") != 0 || rc_pres_w2 != BS_SURFACE_WIN_OK) {
                fprintf(stderr, "[FAIL] T4_CLOSE_ISOLATION: rc_c=%d st1.closed=%u cb1=%u "
                                "pres_c=%d st2.closed=%u cb2=%u pres_w2=%d title2='%s'\n",
                        rc_close, st1.closed, ctx1.close_count, rc_pres_closed,
                        st2.closed, ctx2.close_count, rc_pres_w2, st2.title);
                fails++;
            } else {
                printf("[PASS] T4_MULTI_CLOSE_ISOLATION: w1 closed cleanly (cb=1), w2 intact\n");
            }
            bs_surface_window_destroy(w2);
        }
    }

    bs_surface_window_destroy(w1);

    /* T5 (Wave B W3): Background-thread request_close marshals cleanly onto Thread-0 CFRunLoop */
    {
        bs_surface_window_create_info_t sci;
        bs_mem_zero(NULL, &sci, sizeof(sci));
        sci.width = 320u; sci.height = 240u; sci.title = "BgMarshalSurf"; sci.visible = 0u;
        bs_surface_window_t *sw = bs_surface_window_create(&sci);
        bg_close_ctx_t bctx = { sw, -99, 0 };
        pthread_t th;
        int trc = (sw != NULL && pthread_create(&th, NULL, bg_close_thread, &bctx) == 0) ? 0 : -1;
        if (trc == 0) {
            for (int i = 0; i < 50 && !__atomic_load_n(&bctx.done, __ATOMIC_ACQUIRE); i++) {
                CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, true);
            }
            pthread_join(th, NULL);
        }
        bs_surface_window_state_t bst;
        bs_mem_zero(NULL, &bst, sizeof(bst));
        if (sw) {
            bs_surface_window_get_state(sw, &bst);
            bs_surface_window_destroy(sw);
        }
        if (trc != 0 || bctx.rc != BS_SURFACE_WIN_OK || bst.closed != 1u) {
            fprintf(stderr, "[FAIL] T5_BG_SYNC_MARSHAL: trc=%d rc=%d closed=%u\n", trc, bctx.rc, bst.closed);
            fails++;
        } else {
            printf("[PASS] T5_BG_SYNC_MARSHAL: background request_close marshaled cleanly\n");
        }
    }

    /* T6 (Kind 3C): bs_surface_app_loop lifecycle + coalesced background presentBgra */
    {
        bs_surface_app_loop_t *lp = bs_surface_app_loop_create();
        bs_surface_app_loop_ensure(lp);
        bs_surface_app_loop_ensure(lp); /* deduplicated */
        bs_surface_app_loop_cancel_pending(lp);
        bs_surface_app_loop_destroy(lp);

        bs_surface_window_create_info_t sci;
        bs_mem_zero(NULL, &sci, sizeof(sci));
        sci.width = 256u; sci.height = 192u; sci.title = "CoalesceSurf"; sci.visible = 0u;
        bs_surface_window_t *sw = bs_surface_window_create(&sci);
        bg_present_ctx_t pctx = { sw, 0, 0 };
        pthread_t thp;
        int ok6 = (lp != NULL && sw != NULL && pthread_create(&thp, NULL, bg_present_thread, &pctx) == 0);
        if (ok6) {
            for (int i = 0; i < 50 && !__atomic_load_n(&pctx.done, __ATOMIC_ACQUIRE); i++) {
                CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, true);
            }
            pthread_join(thp, NULL);
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
        }
        bs_surface_window_state_t pst;
        bs_mem_zero(NULL, &pst, sizeof(pst));
        if (sw) {
            bs_surface_window_get_state(sw, &pst);
            bs_surface_window_destroy(sw);
        }
        if (!ok6 || !pctx.all_ok || pst.present_count < 1ull || pst.presented_width != 32u) {
            fprintf(stderr, "[FAIL] T6_KIND3C_APPLOOP_AND_COALESCE: ok=%d all=%d cnt=%llu w=%u\n",
                    ok6, pctx.all_ok, (unsigned long long)pst.present_count, pst.presented_width);
            fails++;
        } else {
            printf("[PASS] T6_KIND3C_APPLOOP_AND_COALESCE: app_loop dedup/cancel + coalesced bg present (cnt=%llu)\n",
                   (unsigned long long)pst.present_count);
        }
    }

    /* T7: bs_window_set_app_icon_path validates paths and loads valid Windows .ico */
    {
        int rc_null = bs_window_set_app_icon_path(NULL);
        int rc_miss = bs_window_set_app_icon_path("/tmp/bs_missing_dock_icon_xyz.ico");
        const char *ico_p = "/tmp/bs_test_surface_dock_icon.ico";
        const char *bad_p = "/tmp/bs_test_surface_dock_bad.ico";
        /* Minimal valid 16x16 32bpp Windows .ico (22 hdr + 40 DIB + 1024 XOR + 64 AND = 1150B) */
        uint8_t ico[1150];
        bs_mem_zero(NULL, ico, sizeof(ico));
        ico[2] = 1u; ico[4] = 1u;                                     /* ICONDIR: type=1, count=1 */
        ico[6] = 16u; ico[7] = 16u; ico[10] = 1u; ico[12] = 32u;      /* 16x16, 1 plane, 32bpp */
        ico[14] = (uint8_t)(1128u & 0xFFu); ico[15] = (uint8_t)(1128u >> 8u);
        ico[18] = 22u;                                                /* image offset = 22 */
        ico[22] = 40u; ico[26] = 16u; ico[30] = 32u;                  /* BITMAPINFOHEADER: 16x(16*2) */
        ico[34] = 1u; ico[36] = 32u;                                  /* planes=1, bitCount=32 */
        bs_mem_fill(NULL, ico + 62u, 0xFFu, 1024u);                   /* 16x16 opaque white BGRA */
        FILE *fp = fopen(ico_p, "wb");
        if (fp) { fwrite(ico, 1u, sizeof(ico), fp); fclose(fp); }
        FILE *fb = fopen(bad_p, "wb");
        if (fb) { fwrite("NOTANICO", 1u, 8u, fb); fclose(fb); }
        int rc_ok  = bs_window_set_app_icon_path(ico_p);
        int rc_bad = bs_window_set_app_icon_path(bad_p);
        remove(ico_p);
        remove(bad_p);
        if (rc_null != -1 || rc_miss != -1 || rc_bad != -1 || rc_ok != 0) {
            fprintf(stderr, "[FAIL] T7_APP_ICON: null=%d miss=%d bad=%d ok=%d\n",
                    rc_null, rc_miss, rc_bad, rc_ok);
            fails++;
        } else {
            printf("[PASS] T7_APP_ICON: bs_window_set_app_icon_path rejects invalid & loads .ico\n");
        }
    }

    printf("BS_SURFACE_WINDOW_SUMMARY: fails=%d\n", fails);
    return fails ? 1 : 0;
}
