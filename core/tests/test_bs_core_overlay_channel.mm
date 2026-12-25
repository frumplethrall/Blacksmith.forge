/*
 * Blacksmith/core/tests/test_bs_core_overlay_channel.mm
 * Metal 4 GPU contract test (Option A Core Lane contracts) for isolated IOSurface game scanout
 * + dedicated paced <=60 Hz transparent CAMetalLayer overlay channel.
 * Runs under MTL_DEBUG_LAYER=1 with zero private headers and 100% Option A handles.
 */
#include "core_test_harness.h"
#include "bs_window.h"
#include "bs_window_overlay.h"
#include "bs_bellows_mem_ops.h"

#include <stdint.h>
#include <stdio.h>

typedef struct test_ovl_ctx {
    bs_window_t *win;
    uint64_t     surface_presents;
    uint32_t     last_w;
    uint32_t     last_h;
    uint32_t     last_edr;
    int          overlay_active;
} test_ovl_ctx_t;

static void on_test_surface(void *user_ctx, void *iosurface_ref,
                            uint32_t w, uint32_t h, uint32_t is_edr) {
    test_ovl_ctx_t *ctx = (test_ovl_ctx_t *)user_ctx;
    if (!ctx || !iosurface_ref) return;
    __atomic_store_n(&ctx->last_w, w, __ATOMIC_RELEASE);
    __atomic_store_n(&ctx->last_h, h, __ATOMIC_RELEASE);
    __atomic_store_n(&ctx->last_edr, is_edr, __ATOMIC_RELEASE);
    __atomic_fetch_add(&ctx->surface_presents, 1ull, __ATOMIC_ACQ_REL);
    if (ctx->win) {
        bs_window_present_iosurface(ctx->win, iosurface_ref, w, h, is_edr);
    }
}

static int on_test_overlay_needs_present(void *user_ctx) {
    test_ovl_ctx_t *ctx = (test_ovl_ctx_t *)user_ctx;
    return ctx ? __atomic_load_n(&ctx->overlay_active, __ATOMIC_ACQUIRE) : 0;
}

static void render_and_present(core_test_ctx_t *tc, bs_tex_id tex_id,
                               uint64_t frame_n, float r) {
    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);
    bs_core_pass_desc_t pd;
    bs_mem_zero(NULL, &pd, sizeof(pd));
    pd.load_action   = BS_CORE_LOAD_CLEAR;
    pd.store_action  = BS_CORE_STORE_STORE;
    pd.clear_rgba[0] = r;
    pd.clear_rgba[1] = 0.25f;
    pd.clear_rgba[2] = 0.5f;
    pd.clear_rgba[3] = 1.0f;
    core_test_enc_begin_pass_tex(tc, enc, &pd, tex_id, (bs_tex_id){ 0ull });
    tc->cv->enc_end_pass(enc);

    tc->dv->present_copy(tc->disp, enc, tex_id, frame_n);
    tc->cv->enc_end(enc);
    bs_core_cmd_enc_t *encs[1] = { enc };
    tc->dv->commit_encoders(tc->disp, encs, 1u, frame_n);
}

int main(void) {
    int fails = 0;
    @autoreleasepool {
        bs_window_create_info_t wci;
        bs_mem_zero(NULL, &wci, sizeof(wci));
        wci.width             = 320u;
        wci.height            = 180u;
        wci.title             = "Blacksmith Core Overlay Channel Test";
        wci.disable_raw_mouse = 1u;
        bs_window_t *win = bs_window_create(&wci);
        if (!win) {
            fprintf(stderr, "[FAIL] bs_window_create failed\n");
            return 1;
        }

        bs_overlay_desc_t od;
        bs_mem_zero(NULL, &od, sizeof(od));
        od.kind    = BS_OVERLAY_KIND_METAL_LAYER;
        od.anchor  = BS_OVERLAY_ANCHOR_FULL_PICTURE;
        od.z_order = 100;
        od.name    = "steam_overlay";
        bs_overlay_id_t ovl_id = bs_window_overlay_create(win, &od);
        void *ovl_ml = bs_window_overlay_get_metal_layer(win, ovl_id);
        if (ovl_id == 0u || !ovl_ml) {
            fprintf(stderr, "[FAIL] overlay METAL_LAYER create failed\n");
            bs_window_destroy(win);
            return 1;
        }

        test_ovl_ctx_t ctx;
        bs_mem_zero(NULL, &ctx, sizeof(ctx));
        ctx.win            = win;
        ctx.overlay_active = 0;

        bs_core_create_info_t cci;
        bs_mem_zero(NULL, &cci, sizeof(cci));
        cci.metal_layer               = NULL; /* Strictly isolated from game CAMetalLayer */
        cci.disable_vsync             = 1u;
        cci.present_surface_cb        = on_test_surface;
        cci.present_surface_ctx       = &ctx;
        cci.overlay_metal_layer       = ovl_ml;
        cci.overlay_needs_present_cb  = on_test_overlay_needs_present;
        cci.overlay_needs_present_ctx = &ctx;
        cci.overlay_max_hz            = 60u;

        core_test_ctx_t tc;
        if (!core_test_init(&tc, &cci)) {
            fprintf(stderr, "[FAIL] core_test_init failed\n");
            bs_window_overlay_destroy(win, ovl_id);
            bs_window_destroy(win);
            return 1;
        }

        /* Create SDR 128x128 BGRA8Unorm swapchain RT */
        bs_core_texture_desc_t td;
        bs_mem_zero(NULL, &td, sizeof(td));
        td.width        = 128u;
        td.height       = 128u;
        td.pixel_format = BS_CORE_FMT_BGRA8_UNORM;
        td.mip_levels   = 1u;
        td.sample_count = 1u;
        td.usage_flags  = 3u; /* ShaderRead | RenderTarget */
        bs_tex_id sdr_tex = tc.mv->create_tex(tc.res, &td);
        if (!BS_TEX_ID_IS_VALID(sdr_tex)) {
            fprintf(stderr, "[FAIL] SDR RT create failed\n");
            fails++;
        }

        /* T1: 25 game frames with overlay idle -> IOSurface scanout works, overlay_presents == 0 */
        uint64_t fn = 1ull;
        for (uint32_t i = 0u; i < 25u; i++, fn++) {
            render_and_present(&tc, sdr_tex, fn, (float)i / 25.0f);
            (void)tc.yv->wait_frame(tc.sync, fn, 2000u);
        }
        (void)tc.yv->wait_idle(tc.sync, 2000u);
        tc.dv->drain_present(tc.disp);
        bs_core_stats_t st;
        bs_core_get_stats(tc.core, &st);
        uint64_t sp1 = __atomic_load_n(&ctx.surface_presents, __ATOMIC_ACQUIRE);
        uint32_t lw1 = __atomic_load_n(&ctx.last_w, __ATOMIC_ACQUIRE);
        uint32_t lh1 = __atomic_load_n(&ctx.last_h, __ATOMIC_ACQUIRE);
        uint32_t ed1 = __atomic_load_n(&ctx.last_edr, __ATOMIC_ACQUIRE);
        if (sp1 == 0ull || lw1 != 128u || lh1 != 128u || ed1 != 0u || st.overlay_presents != 0ull) {
            fprintf(stderr, "[FAIL] T1: sp=%llu wh=%ux%u edr=%u ovl=%llu\n",
                    (unsigned long long)sp1, lw1, lh1, ed1, (unsigned long long)st.overlay_presents);
            fails++;
        } else {
            printf("[PASS] T1_IOSURFACE_SCANOUT_ZERO_OVERLAY_IDLE: sp=%llu wh=%ux%u ovl=0\n",
                   (unsigned long long)sp1, lw1, lh1);
        }

        /* T2: Activate overlay -> paced <=60 Hz; deactivate -> exact 1 final clear frame, then 0 Hz idle */
        __atomic_store_n(&ctx.overlay_active, 1, __ATOMIC_RELEASE);
        for (uint32_t i = 0u; i < 30u; i++, fn++) {
            render_and_present(&tc, sdr_tex, fn, 0.8f);
            (void)tc.yv->wait_frame(tc.sync, fn, 2000u);
        }
        (void)tc.yv->wait_idle(tc.sync, 2000u);
        tc.dv->drain_present(tc.disp);
        bs_core_get_stats(tc.core, &st);
        uint64_t ovl_active = st.overlay_presents;

        __atomic_store_n(&ctx.overlay_active, 0, __ATOMIC_RELEASE);
        for (uint32_t i = 0u; i < 12u; i++, fn++) {
            render_and_present(&tc, sdr_tex, fn, 0.4f);
            (void)tc.yv->wait_frame(tc.sync, fn, 2000u);
        }
        (void)tc.yv->wait_idle(tc.sync, 2000u);
        tc.dv->drain_present(tc.disp);
        bs_core_get_stats(tc.core, &st);
        uint64_t ovl_after = st.overlay_presents;

        for (uint32_t i = 0u; i < 6u; i++, fn++) {
            render_and_present(&tc, sdr_tex, fn, 0.2f);
            (void)tc.yv->wait_frame(tc.sync, fn, 2000u);
        }
        (void)tc.yv->wait_idle(tc.sync, 2000u);
        tc.dv->drain_present(tc.disp);
        bs_core_get_stats(tc.core, &st);
        uint64_t ovl_idle = st.overlay_presents;
        if (ovl_active == 0ull || ovl_active > 15ull ||
            ovl_after != ovl_active + 1ull || ovl_idle != ovl_after) {
            fprintf(stderr, "[FAIL] T2: ovl_active=%llu ovl_after=%llu ovl_idle=%llu\n",
                    (unsigned long long)ovl_active, (unsigned long long)ovl_after,
                    (unsigned long long)ovl_idle);
            fails++;
        } else {
            printf("[PASS] T2_OVERLAY_ACTIVE_PACED_AND_DEACTIVATION_CLEAR: active=%llu after_clear=%llu idle=%llu\n",
                   (unsigned long long)ovl_active, (unsigned long long)ovl_after,
                   (unsigned long long)ovl_idle);
        }

        /* T3: Dynamic resize to 64x64 RGBA16Float (EDR) IOSurface */
        bs_core_texture_desc_t td_edr;
        bs_mem_zero(NULL, &td_edr, sizeof(td_edr));
        td_edr.width        = 64u;
        td_edr.height       = 64u;
        td_edr.pixel_format = 115u; /* MTLPixelFormatRGBA16Float */
        td_edr.mip_levels   = 1u;
        td_edr.sample_count = 1u;
        td_edr.usage_flags  = 3u;
        bs_tex_id edr_tex = tc.mv->create_tex(tc.res, &td_edr);
        if (!BS_TEX_ID_IS_VALID(edr_tex)) {
            fprintf(stderr, "[FAIL] EDR RT create failed\n");
            fails++;
        }
        for (uint32_t i = 0u; i < 6u; i++, fn++) {
            render_and_present(&tc, edr_tex, fn, 1.5f);
            (void)tc.yv->wait_frame(tc.sync, fn, 2000u);
        }
        (void)tc.yv->wait_idle(tc.sync, 2000u);
        tc.dv->drain_present(tc.disp);
        uint32_t lw3 = __atomic_load_n(&ctx.last_w, __ATOMIC_ACQUIRE);
        uint32_t lh3 = __atomic_load_n(&ctx.last_h, __ATOMIC_ACQUIRE);
        uint32_t ed3 = __atomic_load_n(&ctx.last_edr, __ATOMIC_ACQUIRE);
        if (lw3 != 64u || lh3 != 64u || ed3 != 1u) {
            fprintf(stderr, "[FAIL] T3: EDR resize wh=%ux%u edr=%u\n", lw3, lh3, ed3);
            fails++;
        } else {
            printf("[PASS] T3_EDR_RGBA16FLOAT_IOSURFACE_RESIZE: wh=%ux%u edr=1\n", lw3, lh3);
        }

        /* T4: Live perf telemetry snapshot (GPU name, FPS, 1% low, graph, reset) */
        bs_core_live_perf_t lp;
        tc.dv->get_live_perf(tc.disp, &lp);
        if (!lp.gpu_name[0] || lp.sample_count == 0u || lp.total_frames == 0ull ||
            lp.fps_active <= 0.0f || lp.fps_avg <= 0.0f || lp.fps_1pct_low <= 0.0f ||
            lp.fps_min <= 0.0f || lp.render_w != 64u || lp.render_h != 64u || lp.is_edr != 1u) {
            fprintf(stderr, "[FAIL] T4: live_perf invalid gpu='%s' cnt=%u tot=%llu fps=%.1f/%.1f/%.1f/%.1f wh=%ux%u edr=%u\n",
                    lp.gpu_name, lp.sample_count, (unsigned long long)lp.total_frames,
                    lp.fps_active, lp.fps_avg, lp.fps_1pct_low, lp.fps_min,
                    lp.render_w, lp.render_h, lp.is_edr);
            fails++;
        } else {
            tc.dv->reset_live_perf(tc.disp);
            bs_core_live_perf_t lp_rst;
            tc.dv->get_live_perf(tc.disp, &lp_rst);
            if (lp_rst.sample_count != 0u || lp_rst.total_frames != 0ull || lp_rst.fps_active != 0.0f) {
                fprintf(stderr, "[FAIL] T4: reset_live_perf did not clear counters\n");
                fails++;
            } else {
                printf("[PASS] T4_LIVE_PERF_RING_AND_RESET: gpu='%s' samples=%u fps_avg=%.1f vram_mb=%llu\n",
                       lp.gpu_name, lp.sample_count, lp.fps_avg,
                       (unsigned long long)(lp.gpu_allocated_bytes / (1024ull * 1024ull)));
            }
        }

        core_test_destroy(&tc);

        /* T5: Headless Core -> bs_core_attach_display(CAMetalLayer) + resize + RGBA8/BGRA8 mailbox + pump */
        {
            void *main_ml = bs_window_get_metal_layer(win);
            bs_core_create_info_t hci;
            bs_mem_zero(NULL, &hci, sizeof(hci));
            core_test_ctx_t htc;
            int ok5 = (main_ml != NULL && core_test_init(&htc, &hci));
            if (ok5) {
                bs_core_display_attach_t att;
                bs_mem_zero(NULL, &att, sizeof(att));
                att.metal_layer   = main_ml;
                att.disable_vsync = 1u;
                int rc_att  = bs_core_attach_display(htc.core, &att);
                int rc_dup  = bs_core_attach_display(htc.core, &att);
                htc.dv->resize_layer(htc.disp, 160u, 90u);

                bs_core_texture_desc_t rtd;
                bs_mem_zero(NULL, &rtd, sizeof(rtd));
                rtd.width = 64u; rtd.height = 64u; rtd.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
                rtd.mip_levels = 1u; rtd.sample_count = 1u; rtd.usage_flags = 3u;
                bs_tex_id rgba_tex = htc.mv->create_tex(htc.res, &rtd);
                rtd.pixel_format = BS_CORE_FMT_BGRA8_UNORM;
                bs_tex_id bgra_tex = htc.mv->create_tex(htc.res, &rtd);

                ok5 = (rc_att == BS_CORE_OK && rc_dup == BS_CORE_ERR_INVALID &&
                       BS_TEX_ID_IS_VALID(rgba_tex) && BS_TEX_ID_IS_VALID(bgra_tex));
                if (ok5) {
                    render_and_present(&htc, rgba_tex, 1ull, 0.9f);
                    (void)htc.yv->wait_frame(htc.sync, 1ull, 2000u);
                    render_and_present(&htc, bgra_tex, 2ull, 0.3f);
                    (void)htc.yv->wait_frame(htc.sync, 2ull, 2000u);
                    int rc_pump = htc.dv->pump_overlay_metal_layer(htc.disp, ovl_ml);
                    htc.dv->drain_probe(htc.disp);
                    htc.dv->drain_present(htc.disp);
                    ok5 = (rc_pump == BS_CORE_OK);
                }
                htc.mv->destroy_tex(htc.res, rgba_tex, 3ull);
                htc.mv->destroy_tex(htc.res, bgra_tex, 3ull);
                core_test_destroy(&htc);
            }
            if (!ok5) {
                fprintf(stderr, "[FAIL] T5_KIND3B_CAMETALLAYER_ATTACH_RESIZE_AND_PUMP\n");
                fails++;
            } else {
                printf("[PASS] T5_KIND3B_CAMETALLAYER_ATTACH_RESIZE_AND_PUMP: attach + resize + RGBA8/BGRA8 mailbox + pump + drain\n");
            }
        }

        bs_window_overlay_destroy(win, ovl_id);
        bs_window_destroy(win);
    }
    printf("BS_CORE_OVERLAY_CHANNEL_SUMMARY: fails=%d\n", fails);
    return (fails == 0) ? 0 : 1;
}
