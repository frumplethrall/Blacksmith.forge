/*
 * Blacksmith/core/tests/test_core_polish_gpu.c
 * Pure-C23 GPU test for Core Lane 5 (core_polish) + Option A Forge doorways
 * ("forge.polish.v1", "forge.resource.v1", "forge.frame.v1", "forge.display.v1", "forge.sync.v1")
 * + Anvil op-packet execution (emit_polish_{fx,postfx,takeover,alias_selftest}
 * and stream_rec_polish_{postfx,takeover} [A1]/[A4]).
 *
 * Exercises MetalFX (Spatial, Temporal, M5 FrameInterp) AND Two-Lane Post-FX
 * (placed-heap aliasing, Lane 1 compute + TBDR tile + .cube LUT + custom op + FrameGen split
 * + F9 bypass + multi-owner CAS arbitration, Lane 2 Bloom/SMAA/MBlur, Anvil stream recording,
 * and BLOOM_BLUR / REDUCE / MBLUR automatic takeovers) under MTL_DEBUG_LAYER=1.
 */
#include "bs_forge.h"
#include "bs_shopkeep_host.h"
#include "bs_bellows_mem_ops.h"
#include "bs_abi_polish_types.h"
#include "bs_forge_display_contract.h"
#include "bs_forge_frame_contract.h"
#include "bs_forge_polish_contract.h"
#include "bs_forge_resource_contract.h"
#include "bs_forge_sync_contract.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const uint8_t *test_core_polish_custom_air_bytes(void);
extern uint32_t       test_core_polish_custom_air_len(void);

typedef struct polish_test_ctx {
    const bs_forge_resource_service_v1_t *rs;
    const bs_forge_polish_service_v1_t   *ps;
    const bs_forge_frame_service_v1_t    *fs;
    const bs_forge_display_service_v1_t  *ds;
    const bs_forge_sync_service_v1_t     *ss;
    uint64_t                              frame_n;
} polish_test_ctx_t;

static uint16_t f32_to_fp16(float f) {
    uint32_t bits = 0u;
    (void)bs_mem_copy(NULL, &bits, 4u, &f, 4u);
    uint32_t s = (bits >> 16u) & 0x8000u;
    int32_t  e = (int32_t)((bits >> 23u) & 0xFFu) - 127 + 15;
    uint32_t m = bits & 0x7FFFFFu;
    if (e <= 0) return (uint16_t)s;
    if (e >= 31) return (uint16_t)(s | 0x7C00u);
    return (uint16_t)(s | ((uint32_t)e << 10u) | (m >> 13u));
}

static float fp16_to_f32(uint16_t h) {
    uint32_t s = ((uint32_t)(h >> 15u)) << 31u;
    uint32_t e = (h >> 10u) & 0x1Fu;
    uint32_t m = h & 0x3FFu;
    uint32_t bits = 0u;
    if (e == 0u) {
        if (m == 0u) bits = s;
        else {
            e = 127u - 14u;
            while ((m & 0x400u) == 0u) { m <<= 1u; e--; }
            m &= 0x3FFu;
            bits = s | (e << 23u) | (m << 13u);
        }
    } else if (e == 31u) {
        bits = s | 0x7F800000u | (m << 13u);
    } else {
        bits = s | ((e + (127u - 15u)) << 23u) | (m << 13u);
    }
    float f = 0.0f;
    (void)bs_mem_copy(NULL, &f, 4u, &bits, 4u);
    return f;
}

static bs_tex_id make_tex2d(const polish_test_ctx_t *t, uint32_t w, uint32_t h,
                            uint32_t fmt, uint32_t usage) {
    bs_core_texture_desc_t td;
    (void)bs_mem_zero(NULL, &td, sizeof(td));
    td.width        = w;
    td.height       = h;
    td.pixel_format = fmt;
    td.mip_levels   = 1u;
    td.sample_count = 1u;
    td.usage_flags  = usage;
    return t->rs->vt->create_tex(t->rs->res, &td);
}

static void clear_tex2d(const polish_test_ctx_t *t, struct bs_core_cmd_enc *cenc,
                        bs_tex_id tid, float r, float g, float b, float a) {
    bs_core_pass_desc_t p;
    (void)bs_mem_zero(NULL, &p, sizeof(p));
    p.load_action   = BS_CORE_LOAD_CLEAR;
    p.store_action  = BS_CORE_STORE_STORE;
    p.clear_rgba[0] = r; p.clear_rgba[1] = g; p.clear_rgba[2] = b; p.clear_rgba[3] = a;
    bs_anvil_pass_ids_t pids;
    (void)bs_mem_zero(NULL, &pids, sizeof(pids));
    pids.color_requested = 1u;
    pids.color_id        = tid;
    (void)t->fs->vt->emit_begin_pass(t->fs->anvil, cenc, &p, NULL, &pids);
    (void)t->fs->vt->emit_end_pass(t->fs->anvil, cenc);
}

static void commit_and_wait(polish_test_ctx_t *t, struct bs_core_cmd_enc *cenc) {
    struct bs_core_cmd_enc *encs[1] = { cenc };
    t->ds->vt->commit_encoders(t->ds->display, encs, 1u, ++t->frame_n);
    (void)t->ss->vt->wait_idle(t->ss->sync, 5000u);
}

static int readback_tex2d(const polish_test_ctx_t *t, bs_tex_id tid, uint32_t w, uint32_t h,
                          uint32_t bpr, void *dst, uint32_t byte_size) {
    return t->fs->vt->readback_texture(t->fs->cmd, tid, 0u, 0u, 0u, w, h, bpr, dst, byte_size);
}

static int check_px_rgba8(const uint8_t *px, uint8_t r, uint8_t g, uint8_t b, uint8_t a, int tol) {
    return abs((int)px[0] - (int)r) <= tol &&
           abs((int)px[1] - (int)g) <= tol &&
           abs((int)px[2] - (int)b) <= tol &&
           abs((int)px[3] - (int)a) <= tol;
}

/* T4: Placed-heap lifetime planner + GPU intra-encoder ResourceAlias selftest */
static int test_pfx_heap_and_alias(polish_test_ctx_t *t) {
    bs_polish_pfx_heap_req_t conc[3] = {
        { 65536ull, 4096ull, 0u, 2u },
        { 32768ull, 4096ull, 0u, 2u },
        { 16384ull, 4096ull, 0u, 2u }
    };
    bs_polish_pfx_heap_plan_t pc;
    int rc_c = t->ps->vt->pfx_plan_heap_lifetimes(conc, 3u, &pc);
    int conc_ok = (rc_c == BS_CORE_OK && pc.aliased_count == 0u &&
                   pc.alias_barrier_mask == 0u && pc.total_bytes >= 114688ull);

    bs_polish_pfx_heap_req_t seq[3] = {
        { 65536ull, 4096ull, 0u, 1u },
        { 32768ull, 4096ull, 1u, 3u },
        { 65536ull, 4096ull, 2u, 3u }
    };
    bs_polish_pfx_heap_plan_t pseq;
    int rc_s = t->ps->vt->pfx_plan_heap_lifetimes(seq, 3u, &pseq);
    int seq_ok = (rc_s == BS_CORE_OK && pseq.offsets[0] == 0ull && pseq.offsets[1] >= 65536ull &&
                  pseq.offsets[2] == 0ull && pseq.aliased_count == 1u &&
                  (pseq.alias_barrier_mask & (1u << 2)) != 0u && pseq.total_bytes <= 98304ull);

    bs_tex_id out_a = make_tex2d(t, 64u, 64u, BS_CORE_FMT_RGBA8_UNORM, 1u | 2u | 4u);
    bs_tex_id out_b = make_tex2d(t, 64u, 64u, BS_CORE_FMT_RGBA8_UNORM, 1u | 2u | 4u);
    struct bs_core_cmd_enc *cenc = t->fs->vt->enc_primary(t->fs->cmd);
    t->fs->vt->enc_begin(cenc);
    int rc_a = t->fs->vt->emit_polish_alias_selftest(t->fs->anvil, cenc, out_a, out_b, 64u, 64u);
    t->fs->vt->enc_end(cenc);
    commit_and_wait(t, cenc);

    uint8_t px_a[4] = { 0 }, px_b[4] = { 0 };
    uint8_t *rb = (uint8_t *)bs_mem_host_calloc(NULL, 64u * 64u, 4u);
    if (rb && readback_tex2d(t, out_a, 64u, 64u, 256u, rb, 64u * 64u * 4u) == BS_CORE_OK) {
        (void)bs_mem_copy(NULL, px_a, 4u, rb + (32u * 64u + 32u) * 4u, 4u);
    }
    if (rb && readback_tex2d(t, out_b, 64u, 64u, 256u, rb, 64u * 64u * 4u) == BS_CORE_OK) {
        (void)bs_mem_copy(NULL, px_b, 4u, rb + (32u * 64u + 32u) * 4u, 4u);
    }
    bs_mem_host_free(NULL, rb);
    t->rs->vt->destroy_tex(t->rs->res, out_a, t->frame_n);
    t->rs->vt->destroy_tex(t->rs->res, out_b, t->frame_n);

    bs_polish_pfx_stats_t st;
    t->ps->vt->pfx_get_stats(t->ps->polish, &st);
    int ok = conc_ok && seq_ok && rc_a == BS_ANVIL_OK &&
             check_px_rgba8(px_a, 255u, 0u, 0u, 255u, 2) &&
             check_px_rgba8(px_b, 0u, 200u, 255u, 255u, 2) &&
             st.resource_alias_barriers >= 1ull;
    if (!ok) {
        fprintf(stderr, "[FAIL] T4_PFX_HEAP_ALIAS: conc=%d seq=%d rc=%d A=(%u,%u,%u,%u) B=(%u,%u,%u,%u) bar=%llu\n",
                conc_ok, seq_ok, rc_a, px_a[0], px_a[1], px_a[2], px_a[3],
                px_b[0], px_b[1], px_b[2], px_b[3], (unsigned long long)st.resource_alias_barriers);
        return 1;
    }
    printf("[PASS] T4_PFX_HEAP_ALIAS: disjoint+alias plan + GPU selftest A=(%u,%u,%u,%u) B=(%u,%u,%u,%u) exact\n",
           px_a[0], px_a[1], px_a[2], px_a[3], px_b[0], px_b[1], px_b[2], px_b[3]);
    return 0;
}

/* T5: Lane 1 fused compute (.cube LUT + ACES + CAS + EDR + custom op), TBDR tile, FrameGen split, F9 bypass & CAS arbitration */
static int test_pfx_lane1_config_and_tile(polish_test_ctx_t *t) {
    /* 2x2x2 .cube LUT swapping R <-> B */
    static const char kSwapCube[] =
        "TITLE \"RB Swap\"\n"
        "LUT_3D_SIZE 2\n"
        "0.0 0.0 0.0\n"
        "0.0 0.0 1.0\n"
        "0.0 1.0 0.0\n"
        "0.0 1.0 1.0\n"
        "1.0 0.0 0.0\n"
        "1.0 0.0 1.0\n"
        "1.0 1.0 0.0\n"
        "1.0 1.0 1.0\n";
    int rc_lut = t->ps->vt->pfx_load_cube_lut_text(t->ps->polish, kSwapCube, (uint32_t)strlen(kSwapCube), 1.0f);

    /* Multi-owner CAS arbitration */
    int rc_c1 = t->ps->vt->pfx_set_owner_cas(t->ps->polish, 100u, 1u, 0.75f);
    uint32_t cas_en = 0u; float cas_sh = 0.0f;
    (void)t->ps->vt->pfx_get_cas_state(t->ps->polish, &cas_en, &cas_sh);
    int cas_ok1 = (rc_c1 == BS_CORE_OK && cas_en == 1u && fabsf(cas_sh - 0.75f) < 1e-3f);
    (void)t->ps->vt->pfx_set_owner_cas(t->ps->polish, 100u, 0u, 0.0f);
    (void)t->ps->vt->pfx_get_cas_state(t->ps->polish, &cas_en, &cas_sh);
    int cas_ok2 = (cas_en == 0u);

    /* Configure SDR->EDR + custom point op (adds +0.25 to green) */
    bs_polish_pfx_stage_params_t ep;
    (void)bs_mem_zero(NULL, &ep, sizeof(ep));
    ep.edr.edr_headroom = 2.0f;
    ep.edr.paper_white_nits = 200.0f;
    ep.edr.boost_knee = 0.75f;
    int rc_edr = t->ps->vt->pfx_configure_stage(t->ps->polish, BS_POLISH_PFX_STAGE_SDR_EDR, 1u, &ep);

    /* FrameGen PRE/POST phase split check (TONEMAP in PRE, LUT3D+SDR_EDR in POST) */
    bs_polish_pfx_stage_params_t tmp;
    (void)bs_mem_zero(NULL, &tmp, sizeof(tmp));
    tmp.tonemap.op = BS_POLISH_PFX_TONEMAP_ACES; tmp.tonemap.exposure = 1.0f;
    (void)t->ps->vt->pfx_configure_stage(t->ps->polish, BS_POLISH_PFX_STAGE_TONEMAP, 1u, &tmp);
    bs_polish_pfx_exec_plan_t p_pre, p_post;
    int rc_p1 = t->ps->vt->pfx_plan_frame(t->ps->polish, BS_POLISH_PFX_PHASE_PRE_FRAMEGEN,
                                          BS_POLISH_PFX_SPACE_LINEAR_HDR,
                                          BS_POLISH_PFX_SPACE_LINEAR_DISPLAY, &p_pre);
    int rc_p2 = t->ps->vt->pfx_plan_frame(t->ps->polish, BS_POLISH_PFX_PHASE_POST_FRAMEGEN,
                                          BS_POLISH_PFX_SPACE_LINEAR_DISPLAY,
                                          BS_POLISH_PFX_SPACE_LINEAR_DISPLAY, &p_post);
    (void)t->ps->vt->pfx_configure_stage(t->ps->polish, BS_POLISH_PFX_STAGE_TONEMAP, 0u, NULL);
    int fg_ok = (rc_p1 == BS_CORE_OK && rc_p2 == BS_CORE_OK &&
                 (p_pre.active_stage_mask & (1u << BS_POLISH_PFX_STAGE_TONEMAP)) != 0u &&
                 (p_pre.active_stage_mask & (1u << BS_POLISH_PFX_STAGE_LUT3D)) == 0u &&
                 (p_pre.active_stage_mask & (1u << BS_POLISH_PFX_STAGE_SDR_EDR)) == 0u &&
                 (p_post.active_stage_mask & (1u << BS_POLISH_PFX_STAGE_TONEMAP)) == 0u &&
                 (p_post.active_stage_mask & (1u << BS_POLISH_PFX_STAGE_LUT3D)) != 0u &&
                 (p_post.active_stage_mask & (1u << BS_POLISH_PFX_STAGE_SDR_EDR)) != 0u &&
                 p_post.tile_fast_path_ok == 1u);

    /* Execute Lane 1 fused compute on RGBA16F: input (0.8, 0.1, 0.0) -> R<->B swap -> EDR boost */
    bs_tex_id src = make_tex2d(t, 64u, 64u, 115u /* RGBA16Float */, 1u | 2u | 4u);
    bs_tex_id dst = make_tex2d(t, 64u, 64u, 115u /* RGBA16Float */, 1u | 2u | 4u);
    struct bs_core_cmd_enc *cenc = t->fs->vt->enc_primary(t->fs->cmd);

    bs_anvil_polish_pfx_ids_t pids;
    (void)bs_mem_zero(NULL, &pids, sizeof(pids));
    pids.src_color_id = src;
    pids.dst_color_id = dst;
    bs_polish_pfx_frame_desc_t fd;
    (void)bs_mem_zero(NULL, &fd, sizeof(fd));
    fd.width = 64u; fd.height = 64u;
    fd.src_mtl_fmt = 115u; fd.dst_mtl_fmt = 115u;
    fd.input_color_space = BS_POLISH_PFX_SPACE_SRGB_PERCEPTUAL;
    fd.output_color_space = BS_POLISH_PFX_SPACE_LINEAR_DISPLAY;

    /* Verify F9 user bypass with enc == NULL does 0 GPU work and increments bypass counter */
    bs_polish_pfx_stats_t sb0, sb1;
    t->ps->vt->pfx_set_user_bypass(t->ps->polish, 1u);
    t->ps->vt->pfx_get_stats(t->ps->polish, &sb0);
    int rc_byp = t->fs->vt->emit_polish_postfx(t->fs->anvil, NULL, BS_POLISH_PFX_PHASE_COMBINED, &pids, &fd);
    t->ps->vt->pfx_get_stats(t->ps->polish, &sb1);
    int byp_ok = (rc_byp == BS_ANVIL_OK && t->ps->vt->pfx_get_user_bypass(t->ps->polish) == 1u &&
                  sb1.user_bypassed == 1u && sb1.frames_bypassed == sb0.frames_bypassed + 1ull);
    t->ps->vt->pfx_set_user_bypass(t->ps->polish, 0u);

    /* Real GPU Lane 1 compute dispatch */
    t->fs->vt->enc_begin(cenc);
    clear_tex2d(t, cenc, src, 0.8f, 0.1f, 0.0f, 1.0f);
    int rc_l1 = t->fs->vt->emit_polish_postfx(t->fs->anvil, cenc, BS_POLISH_PFX_PHASE_COMBINED, &pids, &fd);
    t->fs->vt->enc_end(cenc);
    commit_and_wait(t, cenc);

    uint16_t *rb = (uint16_t *)bs_mem_host_calloc(NULL, 64u * 64u * 4u, sizeof(uint16_t));
    float cr = 0.0f, cg = 0.0f, cb = 0.0f;
    if (rb && readback_tex2d(t, dst, 64u, 64u, 64u * 8u, rb, 64u * 64u * 8u) == BS_CORE_OK) {
        uint32_t m = (32u * 64u + 32u) * 4u;
        cr = fp16_to_f32(rb[m + 0u]); cg = fp16_to_f32(rb[m + 1u]); cb = fp16_to_f32(rb[m + 2u]);
    }
    int l1_ok = (rc_l1 == BS_ANVIL_OK && cr < 0.05f && cb > 0.6f && cb > cr + 0.5f);

    /* Real GPU TBDR Tile fast path inside an open render pass (POST_FRAMEGEN SDR->EDR on dst) */
    bs_polish_pfx_stats_t st_pre, st_post;
    t->ps->vt->pfx_get_stats(t->ps->polish, &st_pre);
    t->fs->vt->enc_begin(cenc);
    bs_core_pass_desc_t p;
    (void)bs_mem_zero(NULL, &p, sizeof(p));
    p.load_action = BS_CORE_LOAD_CLEAR; p.store_action = BS_CORE_STORE_STORE;
    p.clear_rgba[0] = 0.9f; p.clear_rgba[1] = 0.2f; p.clear_rgba[2] = 0.1f; p.clear_rgba[3] = 1.0f;
    bs_core_pass_ext_t pext;
    (void)bs_mem_zero(NULL, &pext, sizeof(pext));
    pext.tile_width = 32u; pext.tile_height = 32u;
    bs_anvil_pass_ids_t rp_ids;
    (void)bs_mem_zero(NULL, &rp_ids, sizeof(rp_ids));
    rp_ids.color_id = dst;
    rp_ids.color_requested = 1u;
    (void)t->fs->vt->emit_begin_pass(t->fs->anvil, cenc, &p, &pext, &rp_ids);
    fd.in_open_render_pass = 1u;
    fd.input_color_space = BS_POLISH_PFX_SPACE_LINEAR_DISPLAY;
    pids.src_color_id = dst;
    pids.dst_color_id = dst;
    int rc_tile = t->fs->vt->emit_polish_postfx(t->fs->anvil, cenc, BS_POLISH_PFX_PHASE_POST_FRAMEGEN, &pids, &fd);
    (void)t->fs->vt->emit_end_pass(t->fs->anvil, cenc);
    t->fs->vt->enc_end(cenc);
    commit_and_wait(t, cenc);
    t->ps->vt->pfx_get_stats(t->ps->polish, &st_post);

    float tr = 0.0f, tb = 0.0f;
    if (rb && readback_tex2d(t, dst, 64u, 64u, 64u * 8u, rb, 64u * 64u * 8u) == BS_CORE_OK) {
        uint32_t m = (32u * 64u + 32u) * 4u;
        tr = fp16_to_f32(rb[m + 0u]);
        tb = fp16_to_f32(rb[m + 2u]);
    }
    bs_mem_host_free(NULL, rb);
    /* Both LUT3D (R<->B swap) and SDR->EDR run in-tile: input (0.9,0.2,0.1) -> R~0.1, B>0.95 */
    int tile_ok = (rc_tile == BS_ANVIL_OK && st_post.lane1_tile_dispatches == st_pre.lane1_tile_dispatches + 1ull &&
                   tr < 0.15f && tb > 0.95f && st_post.wants_edr == 1u);

    /* Disable LUT + EDR, then verify custom point-op registration/stage/execute/unregister */
    (void)t->ps->vt->pfx_set_lut_enabled(t->ps->polish, 0u, 0.0f);
    (void)t->ps->vt->pfx_configure_stage(t->ps->polish, BS_POLISH_PFX_STAGE_SDR_EDR, 0u, NULL);

    uint32_t cfn_id = 0u, cstg_id = 0u;
    static const char kNotAir[] = "not-a-metallib-msl-text";
    int rc_rej = t->ps->vt->pfx_register_custom_point_op(
        t->ps->polish, "test_green_boost", kNotAir, (uint32_t)sizeof(kNotAir), &cfn_id);
    int rc_cfn = (rc_rej == BS_CORE_ERR_INVALID)
        ? t->ps->vt->pfx_register_custom_point_op(
              t->ps->polish, "test_green_boost",
              test_core_polish_custom_air_bytes(), test_core_polish_custom_air_len(), &cfn_id)
        : -1;
    bs_polish_pfx_stage_desc_t csd;
    (void)bs_mem_zero(NULL, &csd, sizeof(csd));
    csd.kind = BS_POLISH_PFX_STAGE_CUSTOM;
    csd.enabled = 1u;
    csd.params.custom.custom_fn_id = cfn_id;
    csd.params.custom.p[0] = 0.5f;
    int rc_cstg = (rc_cfn == BS_CORE_OK) ? t->ps->vt->pfx_register_stage(t->ps->polish, &csd, &cstg_id) : -1;
    int rc_cup = (rc_cstg == BS_CORE_OK) ? t->ps->vt->pfx_update_stage_params(t->ps->polish, cstg_id, &csd.params) : -1;
    int rc_cen = (rc_cup == BS_CORE_OK) ? t->ps->vt->pfx_set_stage_enabled(t->ps->polish, cstg_id, 1u) : -1;
    t->fs->vt->enc_begin(cenc);
    clear_tex2d(t, cenc, src, 0.1f, 0.2f, 0.1f, 1.0f);
    fd.in_open_render_pass = 0u;
    fd.input_color_space = BS_POLISH_PFX_SPACE_LINEAR_DISPLAY;
    fd.output_color_space = BS_POLISH_PFX_SPACE_LINEAR_DISPLAY;
    pids.src_color_id = src;
    pids.dst_color_id = dst;
    int rc_cex = (rc_cen == BS_CORE_OK)
        ? t->fs->vt->emit_polish_postfx(t->fs->anvil, cenc, BS_POLISH_PFX_PHASE_COMBINED, &pids, &fd)
        : -1;
    t->fs->vt->enc_end(cenc);
    commit_and_wait(t, cenc);
    uint16_t *crb = (uint16_t *)bs_mem_host_calloc(NULL, 64u * 64u * 4u, sizeof(uint16_t));
    float custom_g = 0.0f;
    if (crb && readback_tex2d(t, dst, 64u, 64u, 64u * 8u, crb, 64u * 64u * 8u) == BS_CORE_OK) {
        custom_g = fp16_to_f32(crb[(32u * 64u + 32u) * 4u + 1u]);
    }
    bs_mem_host_free(NULL, crb);
    t->rs->vt->destroy_tex(t->rs->res, src, t->frame_n);
    t->rs->vt->destroy_tex(t->rs->res, dst, t->frame_n);
    if (rc_cstg == BS_CORE_OK) (void)t->ps->vt->pfx_unregister_stage(t->ps->polish, cstg_id);
    int custom_ok = (rc_cfn == BS_CORE_OK && rc_cstg == BS_CORE_OK && rc_cup == BS_CORE_OK &&
                     rc_cen == BS_CORE_OK && rc_cex == BS_ANVIL_OK && fabsf(custom_g - 0.7f) < 0.05f);

    int ok = (rc_lut == BS_CORE_OK && rc_edr == BS_CORE_OK && cas_ok1 && cas_ok2 &&
              fg_ok && byp_ok && l1_ok && tile_ok && custom_ok);
    if (!ok) {
        fprintf(stderr, "[FAIL] T5_PFX_LANE1_CONFIG_TILE: lut=%d edr=%d cas=%d/%d fg=%d byp=%d l1=%d(%.2f,%.2f,%.2f) tile=%d(r=%.2f,b=%.2f) cust=%d(g=%.2f)\n",
                rc_lut, rc_edr, cas_ok1, cas_ok2, fg_ok, byp_ok, l1_ok, cr, cg, cb, tile_ok, tr, tb, custom_ok, custom_g);
        return 1;
    }
    printf("[PASS] T5_PFX_LANE1_CONFIG_TILE: .cube LUT+EDR (%.2f,%.2f,%.2f), TBDR tile (r=%.2f,b=%.2f), custom op (g=%.2f), FG split, F9 bypass, CAS arb exact\n",
           cr, cg, cb, tr, tb, custom_g);
    return 0;
}

/* T6: Lane 2 Bloom + SMAA + MBlur + Anvil per-recording-stream op-packets [A1]/[A4] */
static int test_pfx_lane2_and_stream(polish_test_ctx_t *t) {
    bs_polish_pfx_stage_params_t bp, sp, mp, tp;
    (void)bs_mem_zero(NULL, &bp, sizeof(bp));
    (void)bs_mem_zero(NULL, &sp, sizeof(sp));
    (void)bs_mem_zero(NULL, &mp, sizeof(mp));
    (void)bs_mem_zero(NULL, &tp, sizeof(tp));
    bp.bloom.threshold = 1.0f; bp.bloom.soft_knee = 0.5f; bp.bloom.intensity = 0.6f; bp.bloom.scatter = 0.7f; bp.bloom.mip_count = 4u;
    sp.smaa.edge_threshold = 0.08f; sp.smaa.max_search_steps = 8u;
    mp.mblur.shutter_scale = 1.0f; mp.mblur.max_radius_px = 16.0f; mp.mblur.sample_count = 8u;
    tp.tonemap.op = BS_POLISH_PFX_TONEMAP_ACES; tp.tonemap.exposure = 1.0f;

    int rc = BS_CORE_OK;
    rc |= t->ps->vt->pfx_configure_stage(t->ps->polish, BS_POLISH_PFX_STAGE_BLOOM, 1u, &bp);
    rc |= t->ps->vt->pfx_configure_stage(t->ps->polish, BS_POLISH_PFX_STAGE_SMAA, 1u, &sp);
    rc |= t->ps->vt->pfx_configure_stage(t->ps->polish, BS_POLISH_PFX_STAGE_MBLUR, 1u, &mp);
    rc |= t->ps->vt->pfx_configure_stage(t->ps->polish, BS_POLISH_PFX_STAGE_TONEMAP, 1u, &tp);

    bs_tex_id src = make_tex2d(t, 64u, 64u, 115u, 1u | 2u | 4u);
    bs_tex_id dst = make_tex2d(t, 64u, 64u, BS_CORE_FMT_RGBA8_UNORM, 1u | 2u | 4u);
    bs_tex_id dep = make_tex2d(t, 64u, 64u, 55u /* R32Float */, 1u | 2u | 4u);
    bs_tex_id mot = make_tex2d(t, 64u, 64u, 65u /* RG16Float */, 1u | 2u | 4u);

    bs_anvil_stream_t *stream = t->fs->vt->stream_create(t->fs->anvil);
    bs_anvil_polish_pfx_ids_t pids = { src, dst, dep, mot };
    bs_polish_pfx_frame_desc_t fd;
    (void)bs_mem_zero(NULL, &fd, sizeof(fd));
    fd.width = 64u; fd.height = 64u;
    fd.src_mtl_fmt = 115u; fd.dst_mtl_fmt = BS_CORE_FMT_RGBA8_UNORM;
    fd.input_color_space = BS_POLISH_PFX_SPACE_LINEAR_HDR;
    fd.output_color_space = BS_POLISH_PFX_SPACE_SRGB_PERCEPTUAL;
    fd.motion_scale_x = 1.0f; fd.motion_scale_y = 1.0f;

    int rc_rec = stream ? t->fs->vt->stream_rec_polish_postfx(stream, BS_POLISH_PFX_PHASE_COMBINED, &pids, &fd) : -1;

    bs_polish_pfx_stats_t st0, st1;
    t->ps->vt->pfx_get_stats(t->ps->polish, &st0);
    struct bs_core_cmd_enc *cenc = t->fs->vt->enc_primary(t->fs->cmd);
    t->fs->vt->enc_begin(cenc);
    clear_tex2d(t, cenc, src, 3.0f, 1.5f, 0.5f, 1.0f);
    clear_tex2d(t, cenc, dep, 0.5f, 0.0f, 0.0f, 1.0f);
    clear_tex2d(t, cenc, mot, 0.0f, 0.0f, 0.0f, 1.0f);
    int rc_ex = stream ? t->fs->vt->stream_execute(stream, cenc) : -1;
    t->fs->vt->enc_end(cenc);
    commit_and_wait(t, cenc);
    t->ps->vt->pfx_get_stats(t->ps->polish, &st1);

    bs_anvil_stream_stats_t sstat;
    (void)bs_mem_zero(NULL, &sstat, sizeof(sstat));
    if (stream) {
        t->fs->vt->stream_get_stats(stream, &sstat);
        t->fs->vt->stream_destroy(stream);
    }

    uint8_t px[4] = { 0 };
    uint8_t *rb = (uint8_t *)bs_mem_host_calloc(NULL, 64u * 64u, 4u);
    if (rb && readback_tex2d(t, dst, 64u, 64u, 256u, rb, 64u * 64u * 4u) == BS_CORE_OK) {
        (void)bs_mem_copy(NULL, px, 4u, rb + (32u * 64u + 32u) * 4u, 4u);
    }
    bs_mem_host_free(NULL, rb);
    t->rs->vt->destroy_tex(t->rs->res, src, t->frame_n);
    t->rs->vt->destroy_tex(t->rs->res, dst, t->frame_n);
    t->rs->vt->destroy_tex(t->rs->res, dep, t->frame_n);
    t->rs->vt->destroy_tex(t->rs->res, mot, t->frame_n);

    (void)t->ps->vt->pfx_configure_stage(t->ps->polish, BS_POLISH_PFX_STAGE_BLOOM, 0u, NULL);
    (void)t->ps->vt->pfx_configure_stage(t->ps->polish, BS_POLISH_PFX_STAGE_SMAA, 0u, NULL);
    (void)t->ps->vt->pfx_configure_stage(t->ps->polish, BS_POLISH_PFX_STAGE_MBLUR, 0u, NULL);
    (void)t->ps->vt->pfx_configure_stage(t->ps->polish, BS_POLISH_PFX_STAGE_TONEMAP, 0u, NULL);

    int ok = (rc == BS_CORE_OK && rc_rec == BS_ANVIL_OK && rc_ex == BS_ANVIL_OK &&
              sstat.polish_ops == 1u && sstat.ops_executed == 1u &&
              st1.lane2_dispatches > st0.lane2_dispatches &&
              st1.lane1_compute_dispatches == st0.lane1_compute_dispatches + 1ull &&
              px[0] > px[1] && px[1] > px[2] && px[0] > 180u);
    if (!ok) {
        fprintf(stderr, "[FAIL] T6_PFX_LANE2_STREAM: rc=%d rec=%d ex=%d l2=%llu->%llu px=(%u,%u,%u,%u)\n",
                rc, rc_rec, rc_ex, (unsigned long long)st0.lane2_dispatches,
                (unsigned long long)st1.lane2_dispatches, px[0], px[1], px[2], px[3]);
        return 1;
    }
    printf("[PASS] T6_PFX_LANE2_STREAM: Bloom+SMAA+MBlur+ACES via Anvil stream op-packet px=(%u,%u,%u,%u) l2_disp=+%llu\n",
           px[0], px[1], px[2], px[3], (unsigned long long)(st1.lane2_dispatches - st0.lane2_dispatches));
    return 0;
}

/* T7: Automatic takeovers (BLOOM_BLUR in-place, REDUCE 128x128->2x2, MBLUR out-of-place & in-place) */
static int test_pfx_takeovers(polish_test_ctx_t *t) {
    static const float kW[8] = {
        0.027062858f, 0.088897429f, 0.189415962f, 0.261922926f,
        0.235102504f, 0.136973053f, 0.051778302f, 0.008846952f
    };
    static const float kO[8] = {
        -6.3269038f, -4.3775406f, -2.4309988f, -0.4861147f,
         1.4584296f,  3.4039848f,  5.3518057f,  7.0f
    };

    /* 7a: BLOOM_BLUR in-place without ShaderWrite on target, via Anvil stream op-packet */
    const uint32_t BW = 160u, BH = 90u;
    bs_tex_id btex = make_tex2d(t, BW, BH, 115u, 1u | 2u);
    uint16_t *img = (uint16_t *)bs_mem_host_calloc(NULL, (size_t)BW * BH * 4u, sizeof(uint16_t));
    uint16_t hr = f32_to_fp16(16.0f), hg = f32_to_fp16(8.0f), hb = f32_to_fp16(2.0f), h16 = f32_to_fp16(1.0f);
    for (uint32_t y = 43u; y < 47u; y++) {
        for (uint32_t x = 78u; x < 82u; x++) {
            uint32_t i = (y * BW + x) * 4u;
            img[i + 0u] = hr; img[i + 1u] = hg; img[i + 2u] = hb; img[i + 3u] = h16;
        }
    }
    struct bs_core_cmd_enc *cenc = t->fs->vt->enc_primary(t->fs->cmd);
    bs_anvil_stream_t *stream = t->fs->vt->stream_create(t->fs->anvil);

    bs_polish_pfx_takeover_desc_t tk_b;
    (void)bs_mem_zero(NULL, &tk_b, sizeof(tk_b));
    tk_b.kind = BS_POLISH_PFX_TAKEOVER_BLOOM_BLUR;
    tk_b.u.pyr.src_width = BW; tk_b.u.pyr.src_height = BH;
    tk_b.u.pyr.dst_width = BW; tk_b.u.pyr.dst_height = BH;
    tk_b.u.pyr.mtl_fmt = 115u; tk_b.u.pyr.mip_count = 4u; tk_b.u.pyr.tap_count = 8u;
    for (uint32_t i = 0u; i < 8u; i++) { tk_b.u.pyr.weights[i] = kW[i]; tk_b.u.pyr.offsets[i] = kO[i]; }
    for (uint32_t m = 0u; m < 4u; m++) { tk_b.u.pyr.scale_h[m] = 1.0f; tk_b.u.pyr.scale_v[m] = 1.0f; }
    bs_anvil_polish_takeover_ids_t bids_b = { btex, btex, { 0ull } };
    int rc_rec = stream ? t->fs->vt->stream_rec_polish_takeover(stream, &bids_b, &tk_b) : -1;

    t->fs->vt->enc_begin(cenc);
    bs_core_upload_tex_desc_t ud = { 0u, 0u, BW, BH, BW * 8u, 0u };
    (void)t->fs->vt->upload_texture(t->fs->cmd, cenc, btex, &ud, img, BW * BH * 8u);
    bs_mem_host_free(NULL, img);
    int rc_b = stream ? t->fs->vt->stream_execute(stream, cenc) : -1;
    if (stream) t->fs->vt->stream_destroy(stream);

    /* 7b: REDUCE 128x128 -> 2x2 R16Float (4 distinct quadrants: 0.25, 0.50, 0.75, 1.00) */
    bs_tex_id rsrc = make_tex2d(t, 128u, 128u, 25u /* R16Float */, 1u | 2u);
    bs_tex_id rdst = make_tex2d(t, 2u, 2u, 25u, 1u | 2u);
    uint16_t *rimg = (uint16_t *)bs_mem_host_calloc(NULL, 128u * 128u, sizeof(uint16_t));
    for (uint32_t y = 0u; y < 128u; y++) {
        for (uint32_t x = 0u; x < 128u; x++) {
            float v = (y < 64u) ? ((x < 64u) ? 0.25f : 0.50f) : ((x < 64u) ? 0.75f : 1.00f);
            rimg[y * 128u + x] = f32_to_fp16(v);
        }
    }
    bs_core_upload_tex_desc_t ur = { 0u, 0u, 128u, 128u, 128u * 2u, 0u };
    (void)t->fs->vt->upload_texture(t->fs->cmd, cenc, rsrc, &ur, rimg, 128u * 128u * 2u);
    bs_mem_host_free(NULL, rimg);
    bs_polish_pfx_takeover_desc_t tk_r;
    (void)bs_mem_zero(NULL, &tk_r, sizeof(tk_r));
    tk_r.kind = BS_POLISH_PFX_TAKEOVER_REDUCE;
    tk_r.u.pyr.src_width = 128u; tk_r.u.pyr.src_height = 128u;
    tk_r.u.pyr.dst_width = 2u;   tk_r.u.pyr.dst_height = 2u;
    tk_r.u.pyr.mtl_fmt = 25u;    tk_r.u.pyr.mip_count = 6u;
    bs_anvil_polish_takeover_ids_t bids_r = { rsrc, rdst, { 0ull } };
    int rc_r = t->fs->vt->emit_polish_takeover(t->fs->anvil, cenc, &bids_r, &tk_r);

    /* 7c: MBLUR out-of-place TBDR fragment + in-place compute on BGRA8_sRGB (81) */
    bs_tex_id msrc = make_tex2d(t, 64u, 64u, 81u, 1u | 2u);
    bs_tex_id mdst = make_tex2d(t, 64u, 64u, 81u, 1u | 2u);
    bs_tex_id menc = make_tex2d(t, 64u, 64u, BS_CORE_FMT_RGBA8_UNORM, 1u | 2u);
    clear_tex2d(t, cenc, msrc, 0.25f, 0.50f, 0.75f, 1.0f);
    clear_tex2d(t, cenc, menc, 0.5f, 0.5f, 0.0f, 0.5f);

    bs_polish_pfx_takeover_desc_t tk_m;
    (void)bs_mem_zero(NULL, &tk_m, sizeof(tk_m));
    tk_m.kind = BS_POLISH_PFX_TAKEOVER_MBLUR;
    tk_m.u.mblur.width = 64u; tk_m.u.mblur.height = 64u;
    tk_m.u.mblur.tile_cols = 4u; tk_m.u.mblur.tile_rows = 4u;
    tk_m.u.mblur.dst_mtl_fmt = 81u;
    tk_m.u.mblur.pair_count = 6u;
    bs_anvil_polish_takeover_ids_t bids_m1 = { msrc, mdst, menc };
    bs_anvil_polish_takeover_ids_t bids_m2 = { msrc, msrc, menc };
    int rc_m1 = t->fs->vt->emit_polish_takeover(t->fs->anvil, cenc, &bids_m1, &tk_m);
    int rc_m2 = t->fs->vt->emit_polish_takeover(t->fs->anvil, cenc, &bids_m2, &tk_m);

    t->fs->vt->enc_end(cenc);
    commit_and_wait(t, cenc);

    uint16_t *brb = (uint16_t *)bs_mem_host_calloc(NULL, (size_t)BW * BH * 4u, sizeof(uint16_t));
    int ok_b = 0;
    if (brb && readback_tex2d(t, btex, BW, BH, BW * 8u, brb, BW * BH * 8u) == BS_CORE_OK) {
        float c_r = fp16_to_f32(brb[(45u * BW + 80u) * 4u]);
        float n_r = fp16_to_f32(brb[(45u * BW + 88u) * 4u]);
        ok_b = (c_r > 0.5f && n_r > 0.05f && n_r < c_r);
    }
    bs_mem_host_free(NULL, brb);

    uint16_t rrb[4] = { 0 };
    int ok_r = (readback_tex2d(t, rdst, 2u, 2u, 4u, rrb, 8u) == BS_CORE_OK &&
                fabsf(fp16_to_f32(rrb[0]) - 0.25f) < 0.02f &&
                fabsf(fp16_to_f32(rrb[1]) - 0.50f) < 0.02f &&
                fabsf(fp16_to_f32(rrb[2]) - 0.75f) < 0.02f &&
                fabsf(fp16_to_f32(rrb[3]) - 1.00f) < 0.02f);

    t->rs->vt->destroy_tex(t->rs->res, btex, t->frame_n);
    t->rs->vt->destroy_tex(t->rs->res, rsrc, t->frame_n);
    t->rs->vt->destroy_tex(t->rs->res, rdst, t->frame_n);
    t->rs->vt->destroy_tex(t->rs->res, msrc, t->frame_n);
    t->rs->vt->destroy_tex(t->rs->res, mdst, t->frame_n);
    t->rs->vt->destroy_tex(t->rs->res, menc, t->frame_n);

    bs_polish_pfx_stats_t st;
    t->ps->vt->pfx_get_stats(t->ps->polish, &st);
    int ok = (rc_rec == BS_ANVIL_OK && rc_b == BS_ANVIL_OK && rc_r == BS_ANVIL_OK &&
              rc_m1 == BS_ANVIL_OK && rc_m2 == BS_ANVIL_OK && ok_b && ok_r &&
              st.auto_bloom_pyramids == 1ull && st.auto_reduce_pyramids == 1ull &&
              st.auto_mblur_runs == 2ull);
    if (!ok) {
        fprintf(stderr, "[FAIL] T7_PFX_TAKEOVERS: rec=%d b=%d/%d r=%d/%d m=%d/%d stats=(%llu,%llu,%llu)\n",
                rc_rec, rc_b, ok_b, rc_r, ok_r, rc_m1, rc_m2,
                (unsigned long long)st.auto_bloom_pyramids,
                (unsigned long long)st.auto_reduce_pyramids,
                (unsigned long long)st.auto_mblur_runs);
        return 1;
    }
    printf("[PASS] T7_PFX_TAKEOVERS: BLOOM_BLUR(in-place), REDUCE(2x2 exact), MBLUR(out+in-place sRGB) verified\n");
    return 0;
}

static int test_pfx_kind3b_hardening(polish_test_ctx_t *t) {
    int fails = 0;
    uint32_t rw = 0u, rh = 0u;
    int rc_badq = t->ps->vt->calc_render_size(1920u, 1080u, 99u, &rw, &rh);

    /* .cube parser safety: EOF keyword, LUT_1D_SIZE, and trailing garbage rejected */
    const char *eof_cube = "LUT_3D_SIZE";
    const char *bad_cube =
        "LUT_1D_SIZE 4\nLUT_3D_SIZE 2\n"
        "0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\nGARBAGE\n";
    int rc_eof = t->ps->vt->pfx_load_cube_lut_text(t->ps->polish, eof_cube, 11u, 1.0f);
    int rc_bad = t->ps->vt->pfx_load_cube_lut_text(t->ps->polish, bad_cube, (uint32_t)strlen(bad_cube), 1.0f);

    /* CAS sharpness update must apply to GPU output, and NaN clamps to 0 */
    bs_tex_id src = make_tex2d(t, 16u, 16u, BS_CORE_FMT_RGBA8_UNORM, 1u | 2u | 4u);
    bs_tex_id dst_lo = make_tex2d(t, 16u, 16u, BS_CORE_FMT_RGBA8_UNORM, 1u | 2u | 4u);
    bs_tex_id dst_hi = make_tex2d(t, 16u, 16u, BS_CORE_FMT_RGBA8_UNORM, 1u | 2u | 4u);
    bs_tex_id hdr_src = make_tex2d(t, 16u, 16u, 115u /* RGBA16Float */, 1u | 2u | 4u);
    bs_tex_id pq_dst  = make_tex2d(t, 16u, 16u, 115u /* RGBA16Float */, 1u | 2u | 4u);
    uint8_t chk[16u * 16u * 4u];
    for (uint32_t y = 0u; y < 16u; y++) {
        for (uint32_t x = 0u; x < 16u; x++) {
            uint8_t v = ((x + y) & 1u) ? 140u : 110u;
            uint32_t o = (y * 16u + x) * 4u;
            chk[o] = v; chk[o + 1u] = v; chk[o + 2u] = v; chk[o + 3u] = 255u;
        }
    }
    struct bs_core_cmd_enc *cenc = t->fs->vt->enc_primary(t->fs->cmd);
    bs_core_upload_tex_desc_t ud = { 0u, 0u, 16u, 16u, 16u * 4u, 0u };
    t->fs->vt->enc_begin(cenc);
    (void)t->fs->vt->upload_texture(t->fs->cmd, cenc, src, &ud, chk, (uint32_t)sizeof(chk));
    clear_tex2d(t, cenc, hdr_src, 1.0f, 1.0f, 1.0f, 1.0f);

    bs_polish_pfx_stage_params_t cp;
    (void)bs_mem_zero(NULL, &cp, sizeof(cp));
    cp.cas.sharpness = 0.05f;
    (void)t->ps->vt->pfx_configure_stage(t->ps->polish, BS_POLISH_PFX_STAGE_CAS, 1u, &cp);
    bs_polish_pfx_frame_desc_t fd;
    (void)bs_mem_zero(NULL, &fd, sizeof(fd));
    fd.width = 16u; fd.height = 16u; fd.dst_mtl_fmt = BS_CORE_FMT_RGBA8_UNORM;
    fd.input_color_space = BS_POLISH_PFX_SPACE_SRGB_PERCEPTUAL;
    fd.output_color_space = BS_POLISH_PFX_SPACE_SRGB_PERCEPTUAL;
    bs_anvil_polish_pfx_ids_t pids;
    (void)bs_mem_zero(NULL, &pids, sizeof(pids));
    pids.src_color_id = src; pids.dst_color_id = dst_lo;
    (void)t->fs->vt->emit_polish_postfx(t->fs->anvil, cenc, BS_POLISH_PFX_PHASE_PRE_FRAMEGEN, &pids, &fd);

    cp.cas.sharpness = 1.0f;
    (void)t->ps->vt->pfx_configure_stage(t->ps->polish, BS_POLISH_PFX_STAGE_CAS, 1u, &cp);
    pids.dst_color_id = dst_hi;
    (void)t->fs->vt->emit_polish_postfx(t->fs->anvil, cenc, BS_POLISH_PFX_PHASE_PRE_FRAMEGEN, &pids, &fd);

    /* Disable CAS and verify HDR10_PQ encode maps linear 1.0 (203 nits) -> ~0.58 PQ */
    cp.cas.sharpness = NAN;
    (void)t->ps->vt->pfx_configure_stage(t->ps->polish, BS_POLISH_PFX_STAGE_CAS, 0u, &cp);
    uint32_t cas_en = 99u; float cas_sh = 99.0f;
    (void)t->ps->vt->pfx_get_cas_state(t->ps->polish, &cas_en, &cas_sh);
    fd.input_color_space  = BS_POLISH_PFX_SPACE_LINEAR_DISPLAY;
    fd.output_color_space = BS_POLISH_PFX_SPACE_HDR10_PQ;
    fd.dst_mtl_fmt        = 115u;
    pids.src_color_id = hdr_src; pids.dst_color_id = pq_dst;
    int rc_pq = t->fs->vt->emit_polish_postfx(t->fs->anvil, cenc, BS_POLISH_PFX_PHASE_POST_FRAMEGEN, &pids, &fd);
    t->fs->vt->enc_end(cenc);
    commit_and_wait(t, cenc);

    uint8_t out_lo[16u * 16u * 4u], out_hi[16u * 16u * 4u];
    uint16_t pq_px[16u * 16u * 4u];
    (void)bs_mem_zero(NULL, out_lo, sizeof(out_lo));
    (void)bs_mem_zero(NULL, out_hi, sizeof(out_hi));
    (void)bs_mem_zero(NULL, pq_px, sizeof(pq_px));
    (void)readback_tex2d(t, dst_lo, 16u, 16u, 64u, out_lo, (uint32_t)sizeof(out_lo));
    (void)readback_tex2d(t, dst_hi, 16u, 16u, 64u, out_hi, (uint32_t)sizeof(out_hi));
    (void)readback_tex2d(t, pq_dst, 16u, 16u, 128u, pq_px, (uint32_t)sizeof(pq_px));
    uint8_t px_lo = out_lo[(8u * 16u + 9u) * 4u];
    uint8_t px_hi = out_hi[(8u * 16u + 9u) * 4u];
    float pq_r = fp16_to_f32(pq_px[(8u * 16u + 8u) * 4u]);

    /* Custom stage excludes tile fast path; bloom takeover rejects dst > src */
    bs_polish_pfx_stage_desc_t csd;
    (void)bs_mem_zero(NULL, &csd, sizeof(csd));
    csd.kind = BS_POLISH_PFX_STAGE_CUSTOM; csd.enabled = 1u; csd.priority = 50u;
    uint32_t csid = 0u;
    (void)t->ps->vt->pfx_register_stage(t->ps->polish, &csd, &csid);
    bs_polish_pfx_exec_plan_t cplan;
    (void)bs_mem_zero(NULL, &cplan, sizeof(cplan));
    (void)t->ps->vt->pfx_plan_frame(t->ps->polish, BS_POLISH_PFX_PHASE_POST_FRAMEGEN,
                                    BS_POLISH_PFX_SPACE_SRGB_PERCEPTUAL,
                                    BS_POLISH_PFX_SPACE_SRGB_PERCEPTUAL, &cplan);
    (void)t->ps->vt->pfx_unregister_stage(t->ps->polish, csid);

    bs_polish_pfx_takeover_desc_t btk;
    (void)bs_mem_zero(NULL, &btk, sizeof(btk));
    btk.kind = BS_POLISH_PFX_TAKEOVER_BLOOM_BLUR;
    btk.u.pyr.src_width = 16u; btk.u.pyr.src_height = 16u;
    btk.u.pyr.dst_width = 32u; btk.u.pyr.dst_height = 32u;
    btk.u.pyr.mtl_fmt = 115u; btk.u.pyr.mip_count = 2u; btk.u.pyr.tap_count = 1u;
    bs_anvil_polish_takeover_ids_t tkids = { src, { 0ull }, dst_hi };
    int rc_btk = t->fs->vt->emit_polish_takeover(t->fs->anvil, cenc, &tkids, &btk);

    int ok = (rc_badq == BS_CORE_ERR_INVALID && rc_eof == BS_CORE_ERR_INVALID &&
              rc_bad == BS_CORE_ERR_INVALID && px_hi > px_lo + 20u &&
              cas_en == 0u && rc_pq == BS_CORE_OK && pq_r > 0.50f && pq_r < 0.66f &&
              cplan.tile_fast_path_ok == 0u && rc_btk == BS_ANVIL_ERR_INVALID);
    t->rs->vt->destroy_tex(t->rs->res, src, t->frame_n);
    t->rs->vt->destroy_tex(t->rs->res, dst_lo, t->frame_n);
    t->rs->vt->destroy_tex(t->rs->res, dst_hi, t->frame_n);
    t->rs->vt->destroy_tex(t->rs->res, hdr_src, t->frame_n);
    t->rs->vt->destroy_tex(t->rs->res, pq_dst, t->frame_n);
    if (!ok) {
        fprintf(stderr, "[FAIL] T8_KIND3B_POLISH_HARDENING: badq=%d eof=%d bad=%d cas=(%u->%u) pq=%.3f tile=%u btk=%d\n",
                rc_badq, rc_eof, rc_bad, px_lo, px_hi, pq_r, cplan.tile_fast_path_ok, rc_btk);
        fails++;
    } else {
        printf("[PASS] T8_KIND3B_POLISH_HARDENING: CAS update(%u->%u) + .cube bounds + HDR10_PQ(%.3f) + custom/bloom guards\n",
               px_lo, px_hi, pq_r);
    }
    return fails;
}

int main(void) {
    int fails = 0;

    bs_host_create_info_t hci;
    (void)bs_mem_zero(NULL, &hci, sizeof(hci));
    hci.size          = (uint32_t)sizeof(hci);
    hci.abi_version   = BS_HOST_ABI_VERSION;
    hci.window_mode   = BS_HOST_WINDOW_HEADLESS;
    hci.async_workers = 1u;
    bs_host_t *host = bs_host_create(&hci);

    polish_test_ctx_t t;
    (void)bs_mem_zero(NULL, &t, sizeof(t));
    if (host) {
        t.rs = (const bs_forge_resource_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_RESOURCE_V1);
        t.ps = (const bs_forge_polish_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_POLISH_V1);
        t.fs = (const bs_forge_frame_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_FRAME_V1);
        t.ds = (const bs_forge_display_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_DISPLAY_V1);
        t.ss = (const bs_forge_sync_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_SYNC_V1);
    }
    int ready = (t.rs && t.ps && t.fs && t.fs->cmd && t.ds && t.ss);

    /* T1: Quality presets, Halton(2,3) jitter & mip bias via forge_polish direct doorway */
    {
        uint32_t rw = 0u, rh = 0u;
        int rc_q = t.ps ? t.ps->vt->calc_render_size(1920u, 1080u, BS_POLISH_QUAL_QUALITY, &rw, &rh) : -1;
        uint32_t ph = t.ps ? t.ps->vt->jitter_phase_count(rw, 1920u) : 0u;
        float jx = 0.0f, jy = 0.0f;
        if (t.ps) t.ps->vt->halton_jitter(0u, ph, &jx, &jy);
        float bias = t.ps ? t.ps->vt->mip_bias(rw, 1920u) : 0.0f;
        if (!t.ps || rc_q != BS_CORE_OK || rw != 1280u || rh != 720u || ph < 16u ||
            fabsf(jx) > 0.5f || fabsf(jy) > 0.5f || bias >= -0.4f) {
            fprintf(stderr, "[FAIL] T1_MATH: rc=%d %ux%u ph=%u j=(%.3f,%.3f) bias=%.3f\n",
                    rc_q, rw, rh, ph, jx, jy, bias);
            fails++;
        } else {
            printf("[PASS] T1_MATH: Quality 1080p->%ux%u phases=%u j0=(%.3f,%.3f) bias=%.2f\n",
                   rw, rh, ph, jx, jy, bias);
        }
    }

    /* T2: Normalization + Spatial + Temporal + M5 Frame Interp via forge_polish + Anvil [A1] */
    {
        int sp_ok = 0, tmp_ok = 0, fi_ok = 0, norm_ok = 0;
        if (ready) {
            uint32_t caps = t.ps->vt->fx_get_caps(t.ps->polish);
            const uint32_t tw[9]   = { 128, 256, 128, 128, 256, 256, 256, 256, 256 };
            const uint32_t tfmt[9] = { BS_CORE_FMT_RGBA8_UNORM, BS_CORE_FMT_RGBA8_UNORM, 55u, 65u,
                                       BS_CORE_FMT_RGBA8_UNORM, BS_CORE_FMT_RGBA8_UNORM, 55u, 65u,
                                       BS_CORE_FMT_RGBA8_UNORM };
            bs_tex_id tids_arr[9];
            for (uint32_t i = 0u; i < 9u; i++) {
                tids_arr[i] = make_tex2d(&t, tw[i], tw[i], tfmt[i], 1u | 2u | 4u);
            }

            bs_core_fx_desc_t sd;
            (void)bs_mem_zero(NULL, &sd, sizeof(sd));
            sd.kind = BS_CORE_FX_SPATIAL;
            sd.input_w = 128u; sd.input_h = 128u; sd.output_w = 256u; sd.output_h = 256u;
            sd.color_format = BS_CORE_FMT_RGBA8_UNORM; sd.output_format = BS_CORE_FMT_RGBA8_UNORM;
            sd.sync_init = 1u;
            bs_fx_id sp_id = t.ps->vt->fx_create(t.ps->polish, &sd);

            bs_core_fx_desc_t td2 = sd;
            td2.kind = BS_CORE_FX_TEMPORAL;
            td2.depth_format = 55u; td2.motion_format = 65u;
            bs_fx_id tmp_id = t.ps->vt->fx_create(t.ps->polish, &td2);

            bs_core_polish_norm_t norm = {
                128u, 128u, 256u, 256u,
                BS_POLISH_FLAG_MV_NDC | BS_POLISH_FLAG_MV_FLIP_Y |
                BS_POLISH_FLAG_JITTER_FLIP_Y | BS_POLISH_FLAG_DEPTH_REVERSED,
                0u
            };
            bs_core_fx_encode_t fxp;
            (void)bs_mem_zero(NULL, &fxp, sizeof(fxp));
            fxp.jitter_x = 0.25f; fxp.jitter_y = 0.5f;
            fxp.motion_scale_x = 1.0f; fxp.motion_scale_y = 1.0f;
            fxp.reset_history = 1u;
            if (t.ps->vt->normalize_fx_encode(&norm, &fxp) == BS_CORE_OK &&
                fabsf(fxp.motion_scale_x - 128.0f) < 1e-3f &&
                fabsf(fxp.motion_scale_y + 128.0f) < 1e-3f &&
                fabsf(fxp.jitter_x - 0.25f) < 1e-3f &&
                fabsf(fxp.jitter_y + 0.5f) < 1e-3f &&
                fxp.depth_reversed == 1u) {
                norm_ok = 1;
            }

            bs_anvil_polish_fx_ids_t p_ids;
            (void)bs_mem_zero(NULL, &p_ids, sizeof(p_ids));
            p_ids.color_id  = tids_arr[0]; p_ids.output_id = tids_arr[1];
            p_ids.depth_id  = tids_arr[2]; p_ids.motion_id = tids_arr[3];

            struct bs_core_cmd_enc *cenc = t.fs->vt->enc_primary(t.fs->cmd);
            t.fs->vt->enc_begin(cenc);
            clear_tex2d(&t, cenc, tids_arr[0], 200.0f / 255.0f, 100.0f / 255.0f, 50.0f / 255.0f, 1.0f);
            clear_tex2d(&t, cenc, tids_arr[2], 0.5f, 0.0f, 0.0f, 1.0f);
            clear_tex2d(&t, cenc, tids_arr[3], 0.0f, 0.0f, 0.0f, 1.0f);
            (void)t.fs->vt->emit_polish_fx(t.fs->anvil, cenc, sp_id, &p_ids, &fxp);
            t.fs->vt->enc_end(cenc);
            commit_and_wait(&t, cenc);

            uint8_t *px = (uint8_t *)bs_mem_host_calloc(NULL, 1u, 256u * 256u * 4u);
            uint32_t mid = (128u * 256u + 128u) * 4u;
            if (px && readback_tex2d(&t, tids_arr[1], 256u, 256u, 1024u, px, 256u * 256u * 4u) == BS_CORE_OK &&
                abs((int)px[mid] - 200) <= 6 && abs((int)px[mid + 1] - 100) <= 6 && abs((int)px[mid + 2] - 50) <= 6) {
                sp_ok = 1;
            }

            t.fs->vt->enc_begin(cenc);
            clear_tex2d(&t, cenc, tids_arr[0], 40.0f / 255.0f, 220.0f / 255.0f, 140.0f / 255.0f, 1.0f);
            (void)t.fs->vt->emit_polish_fx(t.fs->anvil, cenc, tmp_id, &p_ids, &fxp);
            t.fs->vt->enc_end(cenc);
            commit_and_wait(&t, cenc);
            if (px && readback_tex2d(&t, tids_arr[1], 256u, 256u, 1024u, px, 256u * 256u * 4u) == BS_CORE_OK &&
                abs((int)px[mid] - 40) <= 8 && abs((int)px[mid + 1] - 220) <= 8 && abs((int)px[mid + 2] - 140) <= 8) {
                tmp_ok = 1;
            }

            if ((caps & BS_CORE_CAP_METALFX_FRAME_INTERP) == 0u) {
                fi_ok = 1;
            } else {
                bs_core_fx_desc_t fd;
                (void)bs_mem_zero(NULL, &fd, sizeof(fd));
                fd.kind = BS_CORE_FX_FRAME_INTERP;
                fd.input_w = 256u; fd.input_h = 256u; fd.output_w = 256u; fd.output_h = 256u;
                fd.color_format = BS_CORE_FMT_RGBA8_UNORM; fd.output_format = BS_CORE_FMT_RGBA8_UNORM;
                fd.depth_format = 55u; fd.motion_format = 65u; fd.sync_init = 1u;
                bs_fx_id fi_id = t.ps->vt->fx_create(t.ps->polish, &fd);

                t.fs->vt->enc_begin(cenc);
                clear_tex2d(&t, cenc, tids_arr[4], 0.8f, 0.2f, 0.2f, 1.0f);
                clear_tex2d(&t, cenc, tids_arr[5], 0.2f, 0.8f, 0.2f, 1.0f);
                clear_tex2d(&t, cenc, tids_arr[6], 0.5f, 0.0f, 0.0f, 1.0f);
                clear_tex2d(&t, cenc, tids_arr[7], 0.0f, 0.0f, 0.0f, 1.0f);

                bs_anvil_polish_fx_ids_t fi_ids;
                (void)bs_mem_zero(NULL, &fi_ids, sizeof(fi_ids));
                fi_ids.prev_color_id = tids_arr[4]; fi_ids.color_id = tids_arr[5];
                fi_ids.depth_id      = tids_arr[6]; fi_ids.motion_id = tids_arr[7];
                fi_ids.output_id     = tids_arr[8];

                bs_core_fx_encode_t fe;
                (void)bs_mem_zero(NULL, &fe, sizeof(fe));
                fe.motion_scale_x = 1.0f; fe.motion_scale_y = 1.0f;
                fe.delta_time = 1.0f / 60.0f; fe.near_plane = 0.1f; fe.far_plane = 100.0f;
                fe.fov_rad = 1.0472f; fe.aspect_ratio = 1.0f; fe.reset_history = 1u;
                (void)t.fs->vt->emit_polish_fx(t.fs->anvil, cenc, fi_id, &fi_ids, &fe);
                fe.reset_history = 0u;
                (void)t.fs->vt->emit_polish_fx(t.fs->anvil, cenc, fi_id, &fi_ids, &fe);
                t.fs->vt->enc_end(cenc);
                commit_and_wait(&t, cenc);

                if (px && readback_tex2d(&t, tids_arr[8], 256u, 256u, 1024u, px, 256u * 256u * 4u) == BS_CORE_OK &&
                    (px[mid] > 20u || px[mid + 1] > 20u)) {
                    fi_ok = 1;
                }
                t.ps->vt->fx_destroy(t.ps->polish, fi_id, t.frame_n);
            }
            t.ps->vt->fx_destroy(t.ps->polish, sp_id, t.frame_n);
            t.ps->vt->fx_destroy(t.ps->polish, tmp_id, t.frame_n);
            for (uint32_t i = 0u; i < 9u; i++) {
                t.rs->vt->destroy_tex(t.rs->res, tids_arr[i], t.frame_n);
            }
            bs_mem_host_free(NULL, px);
        }
        if (!norm_ok || !sp_ok || !tmp_ok || !fi_ok) {
            fprintf(stderr, "[FAIL] T2_GPU: norm=%d sp=%d tmp=%d fi=%d\n", norm_ok, sp_ok, tmp_ok, fi_ok);
            fails++;
        } else {
            printf("[PASS] T2_GPU: norm + Spatial + Temporal + M5 FrameInterp exact via forge_polish + Anvil\n");
        }
    }

    /* T3: Defensive contract validation */
    {
        bs_core_fx_desc_t bad_d;
        (void)bs_mem_zero(NULL, &bad_d, sizeof(bad_d));
        bs_fx_id id_zero = t.ps ? t.ps->vt->fx_create(t.ps->polish, &bad_d) : (bs_fx_id){ 1ull };
        bad_d.kind = 99u; bad_d.input_w = 64u; bad_d.input_h = 64u; bad_d.output_w = 128u; bad_d.output_h = 128u;
        bs_fx_id id_kind = t.ps ? t.ps->vt->fx_create(t.ps->polish, &bad_d) : (bs_fx_id){ 1ull };
        if (t.ps) t.ps->vt->fx_destroy(t.ps->polish, (bs_fx_id){ 0ull }, 0ull);
        int ok3 = (bs_forge_polish_resolve_v1(NULL) == BS_FORGE_ERR_INVALID &&
                   !BS_FX_ID_IS_VALID(id_zero) && !BS_FX_ID_IS_VALID(id_kind));
        if (!ok3) {
            fprintf(stderr, "[FAIL] T3_CONTRACT_VALIDATION\n");
            fails++;
        } else {
            printf("[PASS] T3_CONTRACT_VALIDATION: NULL resolve & bad descriptors cleanly rejected\n");
        }
    }

    if (ready) {
        fails += test_pfx_heap_and_alias(&t);
        fails += test_pfx_lane1_config_and_tile(&t);
        fails += test_pfx_lane2_and_stream(&t);
        fails += test_pfx_takeovers(&t);
        fails += test_pfx_kind3b_hardening(&t);
    } else {
        fails++;
    }

    bs_host_destroy(host);
    printf("CORE_POLISH_GPU_SUMMARY: fails=%d\n", fails);
    return (fails == 0) ? 0 : 1;
}
