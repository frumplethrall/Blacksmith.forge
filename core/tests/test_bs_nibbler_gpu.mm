/*
 * Blacksmith/core/tests/test_bs_nibbler_gpu.mm
 * Real Metal 4 GPU TDD suite verifying BS_NIBBLER (M4_UNIFIED_M3E) Phase 1
 * over Option A Core Lane 1-6 contracts:
 *   - WRONG_TEX_DTYPE (uint <-> float) & 0-FP matching uint->uint
 *   - PASS_PSO_MISMATCH (format, MSAA, retroactive OFF->CAPTURE) & 0-FP MRT-superset/depth-optional
 *   - MALFORMED_STATE (NaN vp/blend, negative vp, OOB IB, 0-dim create, empty inline)
 *   - EMPTY_PASS (0-FP on clear-only), EMPTY_COMMIT, ALL_GUARD_DRAW, applied_state_mask, bytes_uploaded
 *   - UNINIT_RESOURCE (0-FP after render write + parent/view), STORAGE_MISUSE (memoryless), UNSYNCED_HAZARD (0-FP with barrier)
 *   - STATION_LAG (BS_NIBBLER_LAG_THRESH_MS=1), LEAK_GROWTH (5x60f monotonic), TEARDOWN_LEAK & 0-FP clean teardown
 */
#include "core_test_harness.h"
#include "bs_bellows_futex.h"
#include "bs_bellows_mem_ops.h"

#include <cmath>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(cond, fmt, ...) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FAIL] %s:%d: " fmt "\n", __FILE__, __LINE__, ##__VA_ARGS__); \
        return 1; \
    } \
} while (0)

struct nib_rec {
    uint64_t counts[BS_CORE_CONTRACT_COUNT];
    uint32_t last_det[BS_CORE_CONTRACT_COUNT];
    uint64_t blit_drops;
};

struct nib_pipes {
    bs_lib_id  lib;
    bs_pso_id  pso[4];
    bs_cpso_id cpso;
};

struct nib_env {
    core_test_ctx_t tc;
    nib_pipes       pipes;
    bs_buf_id       buf1;
    bs_tex_id       t1;
    bs_tex_id       t2;
    bs_tex_id       t3;
    bs_tex_id       t4;
    bs_tex_id       t5;
};

static void nib_cb(void *ctx, const bs_nibbler_event_t *ev) {
    nib_rec *r = (nib_rec *)ctx;
    if (!r || !ev) return;
    static constexpr uint32_t kBuiltinToCore[6] = {
        BS_CORE_CONTRACT_STATION_LAG,
        BS_CORE_CONTRACT_LEAK_GROWTH,
        BS_CORE_CONTRACT_RETIRE_STALL,
        BS_CORE_CONTRACT_PIPELINE_THRASH,
        BS_CORE_CONTRACT_CPU_SPIKE,
        BS_CORE_CONTRACT_TEARDOWN_LEAK
    };
    uint32_t code = ev->code;
    if (code >= BS_NIB_BUILTIN_STATION_LAG && code <= BS_NIB_BUILTIN_TEARDOWN_LEAK) {
        code = kBuiltinToCore[code - BS_NIB_BUILTIN_STATION_LAG];
    }
    if (ev->reason && (strcmp(ev->reason, "blit_b2b_drop") == 0 ||
                       strcmp(ev->reason, "blit_t2b_drop") == 0 ||
                       strcmp(ev->reason, "blit_b2t_drop") == 0 ||
                       strcmp(ev->reason, "blit_t2t_drop") == 0)) {
        __atomic_fetch_add(&r->blit_drops, ev->count, __ATOMIC_RELAXED);
    }
    if (code >= BS_CORE_CONTRACT_COUNT) return;
    __atomic_fetch_add(&r->counts[code], ev->count, __ATOMIC_RELAXED);
    __atomic_store_n(&r->last_det[code], ev->detail_u, __ATOMIC_RELAXED);
}

static uint64_t nib_cnt(const nib_rec *r, uint32_t code) {
    return __atomic_load_n(&r->counts[code], __ATOMIC_ACQUIRE);
}

static int nib_false_pred(void *p) { (void)p; return 0; }

extern "C" {
const uint8_t *test_core_nibbler_air_bytes(void);
uint32_t       test_core_nibbler_air_len(void);
}

static int nib_setup_pipelines(core_test_ctx_t *tc, nib_pipes *out) {
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    out->lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                  test_core_nibbler_air_bytes(),
                                  test_core_nibbler_air_len());
    CHECK(BS_LIB_ID_IS_VALID(out->lib), "nib lib");
    const uint32_t kFmtF16 = 115u; /* MTLPixelFormatRGBA16Float */
    struct { uint32_t fmt; uint32_t sc; const char *fs; } psos[4] = {
        { BS_CORE_FMT_RGBA8_UNORM, 1u, "fs_nib_f" },
        { BS_CORE_FMT_RGBA8_UNORM, 1u, "fs_nib_u" },
        { kFmtF16,                 1u, "fs_nib_f" },
        { BS_CORE_FMT_RGBA8_UNORM, 4u, "fs_nib_f" }
    };
    for (uint32_t i = 0u; i < 4u; i++) {
        bs_core_pso_desc_t pd;
        (void)bs_mem_zero(NULL, &pd, sizeof(pd));
        pd.color_format = psos[i].fmt;
        pd.sample_count = psos[i].sc;
        strncpy(pd.vs_entry, "vs_nib", sizeof(pd.vs_entry) - 1u);
        strncpy(pd.fs_entry, psos[i].fs, sizeof(pd.fs_entry) - 1u);
        out->pso[i] = tc->sv->submit_pso(tc->sh, &pd, out->lib, out->lib, NULL, 0u, NULL, 0u);
        CHECK(BS_PSO_ID_IS_VALID(out->pso[i]), "nib pso %u", i + 1u);
    }
    bs_core_compute_pso_desc_t cd;
    (void)bs_mem_zero(NULL, &cd, sizeof(cd));
    strncpy(cd.cs_entry, "cs_nib_f", sizeof(cd.cs_entry) - 1u);
    cd.wg_x = 1u; cd.wg_y = 1u; cd.wg_z = 1u;
    out->cpso = tc->sv->submit_cpso(tc->sh, &cd, out->lib, NULL, 0u);
    CHECK(BS_CPSO_ID_IS_VALID(out->cpso), "nib cpso");
    tc->sv->flush_compiles(tc->sh);
    for (uint32_t i = 0u; i < 4u; i++) {
        CHECK(tc->sv->is_pso_ready(tc->sh, out->pso[i]) == 1, "nib pso %u not ready", i + 1u);
    }
    CHECK(tc->sv->is_cpso_ready(tc->sh, out->cpso) == 1, "nib cpso not ready");
    return 0;
}

static int nib_test_dtype_and_pass_sig(nib_env *env, nib_rec *r) {
    core_test_ctx_t *tc = &env->tc;
    bs_tex_id no_tex = { 0ull };
    bs_core_pass_desc_t p8;
    (void)bs_mem_zero(NULL, &p8, sizeof(p8));
    p8.load_action = BS_CORE_LOAD_CLEAR; p8.store_action = BS_CORE_STORE_STORE;
    bs_core_draw_t dr = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };

    bs_core_cmd_enc_t *e = tc->cv->enc_create(tc->cmd, 0u);
    CHECK(e != NULL, "N1 enc create");
    tc->cv->enc_begin(e);
    core_test_enc_begin_pass_tex(tc, e, &p8, env->t1, no_tex);
    core_test_enc_set_pso(tc, e, env->pipes.pso[0]);
    core_test_enc_bind_tex(tc, e, 0u, env->t4);
    tc->cv->enc_draw(e, &dr); /* RGBA8Uint -> texture2d<float>: WRONG_TEX_DTYPE */
    core_test_enc_set_pso(tc, e, env->pipes.pso[1]);
    core_test_enc_bind_tex(tc, e, 0u, env->t5);
    tc->cv->enc_draw(e, &dr); /* RGBA8Unorm -> texture2d<uint>: WRONG_TEX_DTYPE */
    core_test_enc_set_pso(tc, e, env->pipes.pso[2]);
    tc->cv->enc_draw(e, &dr); /* RGBA16Float PSO in RGBA8Unorm pass: PASS_PSO_MISMATCH */
    core_test_enc_set_pso(tc, e, env->pipes.pso[3]);
    tc->cv->enc_draw(e, &dr); /* 4x PSO in 1x pass: PASS_PSO_MISMATCH */
    tc->cv->enc_end_pass(e);
    tc->cv->enc_end(e);
    tc->cv->enc_destroy(e);
    bs_core_flush_contracts(tc->core);

    CHECK(nib_cnt(r, BS_CORE_CONTRACT_WRONG_TEX_DTYPE) >= 2ull, "expected >=2 WRONG_TEX_DTYPE");
    CHECK(nib_cnt(r, BS_CORE_CONTRACT_PASS_PSO_MISMATCH) >= 2ull, "expected >=2 PASS_PSO_MISMATCH");

    /* Zero false positives: matching uint->uint + depth-optional pass (pass has depth, PSO has depth_format=0),
     * plus catching MRT attachment-1 mismatch before Metal 4 validation aborts! */
    uint64_t dt_pre = nib_cnt(r, BS_CORE_CONTRACT_WRONG_TEX_DTYPE);
    uint64_t ps_pre = nib_cnt(r, BS_CORE_CONTRACT_PASS_PSO_MISMATCH);
    bs_core_pass_desc_t p_dep = p8;
    p_dep.depth_load_action = BS_CORE_LOAD_CLEAR; p_dep.depth_store_action = BS_CORE_STORE_DONT_CARE;
    bs_core_pass_desc_t p_mrt = p_dep;
    p_mrt.extra_color_count = 1u;
    p_mrt.extra_colors[0].load_action = BS_CORE_LOAD_CLEAR;
    p_mrt.extra_colors[0].store_action = BS_CORE_STORE_STORE;

    bs_core_cmd_enc_t *e_ok = tc->cv->enc_create(tc->cmd, 0u);
    CHECK(e_ok != NULL, "N1 e_ok create");
    tc->cv->enc_begin(e_ok);
    core_test_enc_begin_pass_tex(tc, e_ok, &p_dep, env->t1, env->t3);
    core_test_enc_set_pso(tc, e_ok, env->pipes.pso[1]);
    core_test_enc_bind_tex(tc, e_ok, 0u, env->t4);
    tc->cv->enc_draw(e_ok, &dr);
    core_test_enc_set_pso(tc, e_ok, env->pipes.pso[0]);
    core_test_enc_bind_tex(tc, e_ok, 0u, env->t5);
    tc->cv->enc_draw(e_ok, &dr);
    tc->cv->enc_end_pass(e_ok);
    tc->cv->enc_end(e_ok);
    tc->dv->commit_encoders(tc->disp, &e_ok, 1u, 1ull);
    CHECK(tc->yv->wait_frame(tc->sync, 1ull, 5000u) == BS_CORE_OK, "nib depth-opt wait_frame");
    tc->cv->enc_destroy(e_ok);
    bs_core_flush_contracts(tc->core);
    CHECK(nib_cnt(r, BS_CORE_CONTRACT_WRONG_TEX_DTYPE) == dt_pre &&
          nib_cnt(r, BS_CORE_CONTRACT_PASS_PSO_MISMATCH) == ps_pre,
          "depth-optional / valid uint->uint must produce 0 false positives");

    /* Verify MRT color1 missing in PSO is caught cleanly by BS_NIBBLER before Metal 4 validation */
    bs_core_cmd_pass_ids_t mrt_ids;
    (void)bs_mem_zero(NULL, &mrt_ids, sizeof(mrt_ids));
    mrt_ids.color_id           = env->t1;
    mrt_ids.color_requested    = 1u;
    mrt_ids.depth_id           = env->t3;
    mrt_ids.depth_requested    = 1u;
    mrt_ids.extra_ids[0]       = env->t2;
    mrt_ids.extra_requested[0] = 1u;
    bs_core_cmd_enc_t *e_mrt = tc->cv->enc_create(tc->cmd, 0u);
    CHECK(e_mrt != NULL, "N1 e_mrt create");
    tc->cv->enc_begin(e_mrt);
    tc->cv->enc_begin_pass(e_mrt, &p_mrt, NULL, &mrt_ids);
    core_test_enc_set_pso(tc, e_mrt, env->pipes.pso[0]); /* color1=Invalid vs pass color1=RGBA8Unorm -> caught! */
    tc->cv->enc_draw(e_mrt, &dr);
    tc->cv->enc_end_pass(e_mrt);
    tc->cv->enc_end(e_mrt);
    tc->cv->enc_destroy(e_mrt);
    bs_core_flush_contracts(tc->core);
    CHECK(nib_cnt(r, BS_CORE_CONTRACT_PASS_PSO_MISMATCH) > ps_pre,
          "MRT color1 mismatch must be caught before Metal 4 setRenderPipelineState");

    /* Retroactive check: compile PSO while BS_NIBBLER_OFF, then toggle CAPTURE and draw mismatched */
    nib_rec r_ret;
    (void)bs_mem_zero(NULL, &r_ret, sizeof(r_ret));
    bs_core_create_info_t ci2;
    (void)bs_mem_zero(NULL, &ci2, sizeof(ci2));
    ci2.contract_cb = nib_cb; ci2.contract_ctx = &r_ret;
    core_test_ctx_t tc2;
    CHECK(core_test_init(&tc2, &ci2) == 1, "nib retro core create");
    bs_core_set_nibbler_mode(tc2.core, BS_NIBBLER_OFF);
    nib_pipes rp;
    CHECK(nib_setup_pipelines(&tc2, &rp) == 0, "nib retro pipelines");
    bs_core_texture_desc_t td1 = { 0u, 0u, 8u, 8u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u | 2u };
    bs_tex_id rt1 = tc2.mv->create_tex(tc2.res, &td1);
    CHECK(BS_TEX_ID_IS_VALID(rt1), "nib retro tex");
    bs_core_set_nibbler_mode(tc2.core, BS_NIBBLER_CAPTURE);
    bs_core_cmd_enc_t *e2 = tc2.cv->enc_create(tc2.cmd, 0u);
    CHECK(e2 != NULL, "N1 e2 create");
    tc2.cv->enc_begin(e2);
    core_test_enc_begin_pass_tex(&tc2, e2, &p8, rt1, no_tex);
    core_test_enc_set_pso(&tc2, e2, rp.pso[2]); /* Compiled while OFF -> pass_sig still catches mismatch live! */
    tc2.cv->enc_draw(e2, &dr);
    tc2.cv->enc_end_pass(e2);
    tc2.cv->enc_end(e2);
    tc2.cv->enc_destroy(e2);
    bs_core_flush_contracts(tc2.core);
    CHECK(nib_cnt(&r_ret, BS_CORE_CONTRACT_PASS_PSO_MISMATCH) >= 1ull,
          "retroactive PASS_PSO_MISMATCH failed after OFF -> CAPTURE toggle");
    core_test_destroy(&tc2);
    printf("[PASS] N1_DTYPE_PASS_SIG_AND_RETROACTIVE_GPU\n");
    return 0;
}

static int nib_test_malformed_empty_guard(nib_env *env, nib_rec *r) {
    core_test_ctx_t *tc = &env->tc;
    bs_tex_id no_tex = { 0ull };
    bs_core_texture_desc_t td0 = { 0u, 0u, 0u, 8u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u };
    CHECK(!BS_BUF_ID_IS_VALID(tc->mv->create_buf(tc->res, 0u, NULL, 0u)) &&
          !BS_TEX_ID_IS_VALID(tc->mv->create_tex(tc->res, &td0)), "0-dim create must fail");

    bs_core_pass_desc_t p_empty;
    (void)bs_mem_zero(NULL, &p_empty, sizeof(p_empty));
    p_empty.load_action = BS_CORE_LOAD_LOAD; p_empty.store_action = BS_CORE_STORE_STORE;
    bs_core_pass_desc_t p_clr = p_empty;
    p_clr.load_action = BS_CORE_LOAD_CLEAR;

    bs_core_cmd_enc_t *e = tc->cv->enc_create(tc->cmd, 0u);
    CHECK(e != NULL, "N2 enc create");
    tc->cv->enc_begin(e);
    tc->cv->enc_set_inline_bytes(e, 0u, NULL, 0u); /* MALFORMED_STATE */
    core_test_enc_begin_pass_tex(tc, e, &p_empty, env->t1, no_tex);
    tc->cv->enc_end_pass(e); /* EMPTY_PASS (0 draws, no clear/resolve) */

    bs_core_flush_contracts(tc->core);
    uint64_t ep_mid = nib_cnt(r, BS_CORE_CONTRACT_EMPTY_PASS);
    core_test_enc_begin_pass_tex(tc, e, &p_clr, env->t1, no_tex);
    tc->cv->enc_end_pass(e); /* Clear-only pass: must NOT trip EMPTY_PASS */

    core_test_enc_begin_pass_tex(tc, e, &p_clr, env->t1, no_tex);
    bs_core_viewport_scissor_t vs_bad = { 0.0f, 0.0f, NAN, 8.0f, 0.0f, 1.0f, 0u, 0u, 8u, 8u, 0u, 0u };
    tc->cv->enc_set_viewport_scissor(e, &vs_bad);
    vs_bad.vp_w = 8.0f; vs_bad.vp_h = -1.0f;
    tc->cv->enc_set_viewport_scissor(e, &vs_bad);
    bs_core_viewport_scissor_t vs_ok = { 0.0f, 0.0f, 8.0f, 8.0f, 0.0f, 1.0f, 0u, 0u, 8u, 8u, 1u, 0u };
    tc->cv->enc_set_viewport_scissor(e, &vs_ok);

    bs_core_raster_state_t rs_bad;
    (void)bs_mem_zero(NULL, &rs_bad, sizeof(rs_bad));
    rs_bad.mask = BS_CORE_RASTER_BLEND_COLOR_BIT; rs_bad.blend_rgba[0] = NAN;
    tc->cv->enc_set_raster_state(e, &rs_bad);
    rs_bad.blend_rgba[0] = 0.5f;
    tc->cv->enc_set_raster_state(e, &rs_bad);

    uint32_t inl[4] = { 1u, 2u, 3u, 4u };
    tc->cv->enc_set_inline_bytes(e, 1u, inl, sizeof(inl));

    bs_core_cmd_arg_ids_t tg0;
    (void)bs_mem_zero(NULL, &tg0, sizeof(tg0));
    tg0.arg_kind = BS_CORE_ARG_TEXTURE;
    tg0.binding_index = 0u;
    bs_core_draw_t dr = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };
    core_test_enc_set_pso(tc, e, env->pipes.pso[0]);
    tc->cv->enc_set_arg(e, &tg0);
    tc->cv->enc_draw(e, &dr); /* ALL_GUARD_DRAW */

    bs_core_draw_indexed_t dri = { BS_CORE_PRIM_TRIANGLE, 64u, BS_CORE_INDEX_U32, 0u, 0u, 0u, 1u, 0, 0u, 0u };
    tc->cv->enc_draw_indexed(e, env->buf1, &dri); /* OOB IB range (64*4=256 > 64B buf) -> MALFORMED_STATE */
    tc->cv->enc_end_pass(e);
    tc->cv->enc_end(e);

    bs_core_enc_receipts_t rcpt;
    tc->cv->enc_get_receipts(e, &rcpt);
    tc->cv->enc_destroy(e);

    /* Empty commit check */
    bs_core_cmd_enc_t *e_mt = tc->cv->enc_create(tc->cmd, 0u);
    CHECK(e_mt != NULL, "N2 e_mt create");
    tc->cv->enc_begin(e_mt);
    tc->cv->enc_end(e_mt);
    tc->dv->commit_encoders(tc->disp, &e_mt, 1u, 2ull);
    CHECK(tc->yv->wait_frame(tc->sync, 2ull, 5000u) == BS_CORE_OK, "nib empty commit wait");
    tc->cv->enc_destroy(e_mt);
    bs_core_flush_contracts(tc->core);

    CHECK(nib_cnt(r, BS_CORE_CONTRACT_MALFORMED_STATE) >= 7ull, "expected >=7 MALFORMED_STATE (got %llu)",
          (unsigned long long)nib_cnt(r, BS_CORE_CONTRACT_MALFORMED_STATE));
    CHECK(ep_mid == 1ull && nib_cnt(r, BS_CORE_CONTRACT_EMPTY_PASS) == 1ull && rcpt.empty_passes == 1ull,
          "expected exactly 1 EMPTY_PASS (0 on clear-only pass): ep_mid=%llu total=%llu",
          (unsigned long long)ep_mid, (unsigned long long)nib_cnt(r, BS_CORE_CONTRACT_EMPTY_PASS));
    CHECK(nib_cnt(r, BS_CORE_CONTRACT_EMPTY_COMMIT) >= 1ull, "expected EMPTY_COMMIT");
    CHECK(nib_cnt(r, BS_CORE_CONTRACT_ALL_GUARD_DRAW) >= 1ull, "expected ALL_GUARD_DRAW");
    uint32_t want_mask = BS_CORE_REC_STATE_VP | BS_CORE_REC_STATE_SCISSOR |
                         BS_CORE_REC_STATE_CULL | BS_CORE_REC_STATE_BLEND_COLOR;
    CHECK((rcpt.applied_state_mask & want_mask) == want_mask && rcpt.bytes_uploaded >= sizeof(inl),
          "receipts applied_state_mask=0x%x bytes_uploaded=%llu",
          rcpt.applied_state_mask, (unsigned long long)rcpt.bytes_uploaded);
    printf("[PASS] N2_MALFORMED_EMPTY_GUARD_AND_RECEIPTS_GPU\n");
    return 0;
}

static int nib_test_uninit_storage_hazard(nib_env *env, nib_rec *r) {
    core_test_ctx_t *tc = &env->tc;
    bs_tex_id no_tex = { 0ull };

    /* Private texture + view + memoryless texture */
    bs_core_texture_desc_t tp = { 0u, 0u, 8u, 8u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u | 2u | 16u };
    bs_core_texture_desc_t tm = { 0u, 0u, 8u, 8u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u | 2u | 32u };
    bs_tex_id priv_tex = tc->mv->create_tex(tc->res, &tp);
    bs_tex_id ml_tex   = tc->mv->create_tex(tc->res, &tm);
    CHECK(BS_TEX_ID_IS_VALID(priv_tex) && BS_TEX_ID_IS_VALID(ml_tex), "nib priv/ml create");
    bs_core_tex_view_desc_t tv;
    (void)bs_mem_zero(NULL, &tv, sizeof(tv));
    tv.pixel_format = BS_CORE_FMT_RGBA8_UNORM; tv.mip_count = 1u; tv.layer_count = 1u;
    bs_tex_id view_tex = tc->rv->create_tex_view(tc->res, priv_tex, &tv);
    CHECK(BS_TEX_ID_IS_VALID(view_tex), "nib view create");

    /* STORAGE_MISUSE: memoryless readback + blit + shader bind */
    uint8_t rb_tmp[8u * 8u * 4u];
    CHECK(tc->cv->readback_texture(tc->cmd, ml_tex, 0u, 0u, 0u, 8u, 8u, 32u,
                                   rb_tmp, sizeof(rb_tmp)) == BS_CORE_ERR_INVALID,
          "memoryless readback must fail");

    bs_core_cmd_enc_t *e = tc->cv->enc_create(tc->cmd, 0u);
    CHECK(e != NULL, "N3 enc create");
    tc->cv->enc_begin(e);
    core_test_enc_bind_tex(tc, e, 0u, priv_tex); /* UNINIT_RESOURCE */
    core_test_enc_bind_tex(tc, e, 0u, ml_tex);   /* STORAGE_MISUSE (memoryless_bind) */
    bs_core_blit_copy_t bc_ml;
    (void)bs_mem_zero(NULL, &bc_ml, sizeof(bc_ml));
    bc_ml.copy_kind = 3u; bc_ml.width = 8u; bc_ml.height = 8u;
    bs_core_cmd_blit_ids_t bids_ml;
    (void)bs_mem_zero(NULL, &bids_ml, sizeof(bids_ml));
    bids_ml.src_tex = ml_tex;
    bids_ml.dst_tex = env->t1;
    tc->cv->enc_blit_copy(e, &bids_ml, &bc_ml); /* STORAGE_MISUSE (memoryless_blit) */
    tc->cv->enc_end(e);
    tc->cv->enc_destroy(e);
    bs_core_flush_contracts(tc->core);

    CHECK(nib_cnt(r, BS_CORE_CONTRACT_UNINIT_RESOURCE) >= 1ull, "expected UNINIT_RESOURCE");
    CHECK(nib_cnt(r, BS_CORE_CONTRACT_STORAGE_MISUSE) >= 3ull, "expected >=3 STORAGE_MISUSE");

    /* Write tex_priv in render pass -> parent + view 0-FP UNINIT, plus UNSYNCED_HAZARD vs auto-barrier 0-FP */
    uint64_t ui_pre = nib_cnt(r, BS_CORE_CONTRACT_UNINIT_RESOURCE);
    bs_core_pass_desc_t p_wr;
    (void)bs_mem_zero(NULL, &p_wr, sizeof(p_wr));
    p_wr.load_action = BS_CORE_LOAD_CLEAR; p_wr.store_action = BS_CORE_STORE_STORE;
    bs_core_pass_desc_t p_nobar = p_wr;
    p_nobar.load_action = BS_CORE_LOAD_CLEAR | BS_CORE_LOAD_NO_AUTO_BARRIER;
    bs_core_pass_desc_t p_bar = p_wr;

    bs_core_cmd_enc_t *eh = tc->cv->enc_create(tc->cmd, 0u);
    CHECK(eh != NULL, "N3 eh create");
    tc->cv->enc_begin(eh);
    core_test_enc_begin_pass_tex(tc, eh, &p_wr, priv_tex, no_tex);
    tc->cv->enc_end_pass(eh);
    core_test_enc_begin_pass_tex(tc, eh, &p_nobar, env->t1, no_tex);
    core_test_enc_bind_tex(tc, eh, 0u, view_tex); /* View reads just-written parent without barrier -> UNSYNCED_HAZARD */
    tc->cv->enc_end_pass(eh);
    tc->cv->enc_end(eh);
    tc->cv->enc_destroy(eh);
    bs_core_flush_contracts(tc->core);
    CHECK(nib_cnt(r, BS_CORE_CONTRACT_UNINIT_RESOURCE) == ui_pre,
          "parent+view must have 0 UNINIT_RESOURCE false positives after render write");
    CHECK(nib_cnt(r, BS_CORE_CONTRACT_UNSYNCED_HAZARD) >= 1ull,
          "expected UNSYNCED_HAZARD on NO_AUTO_BARRIER read of just-written RT view");

    uint64_t hz_pre = nib_cnt(r, BS_CORE_CONTRACT_UNSYNCED_HAZARD);
    bs_core_cmd_enc_t *es = tc->cv->enc_create(tc->cmd, 0u);
    CHECK(es != NULL, "N3 es create");
    tc->cv->enc_begin(es);
    core_test_enc_begin_pass_tex(tc, es, &p_wr, priv_tex, no_tex);
    tc->cv->enc_end_pass(es);
    core_test_enc_begin_pass_tex(tc, es, &p_bar, env->t1, no_tex); /* Auto-barrier clears hazard! */
    core_test_enc_bind_tex(tc, es, 0u, priv_tex);
    tc->cv->enc_end_pass(es);
    tc->cv->enc_end(es);
    tc->dv->commit_encoders(tc->disp, &es, 1u, 3ull);
    CHECK(tc->yv->wait_frame(tc->sync, 3ull, 5000u) == BS_CORE_OK, "nib synced wait");
    tc->cv->enc_destroy(es);
    bs_core_flush_contracts(tc->core);
    CHECK(nib_cnt(r, BS_CORE_CONTRACT_UNSYNCED_HAZARD) == hz_pre,
          "synced auto-barrier read must produce 0 UNSYNCED_HAZARD false positives");
    printf("[PASS] N3_UNINIT_STORAGE_AND_HAZARD_GPU\n");
    return 0;
}

static int nib_test_station_leak_teardown(void) {
    setenv("BS_NIBBLER_LAG_THRESH_MS", "1", 1);
    nib_rec r;
    (void)bs_mem_zero(NULL, &r, sizeof(r));
    bs_core_create_info_t ci;
    (void)bs_mem_zero(NULL, &ci, sizeof(ci));
    ci.contract_cb = nib_cb; ci.contract_ctx = &r;
    core_test_ctx_t tc;
    int rc_init = core_test_init(&tc, &ci);
    unsetenv("BS_NIBBLER_LAG_THRESH_MS");
    CHECK(rc_init == 1, "nib watchdog core create");

    bs_tex_id no_tex = { 0ull };
    bs_core_texture_desc_t td = { 0u, 0u, 8u, 8u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u | 2u };
    bs_tex_id base_tex = tc.mv->create_tex(tc.res, &td);
    CHECK(BS_TEX_ID_IS_VALID(base_tex), "nib wd base tex");
    bs_core_pass_desc_t pd;
    (void)bs_mem_zero(NULL, &pd, sizeof(pd));
    pd.load_action = BS_CORE_LOAD_CLEAR; pd.store_action = BS_CORE_STORE_STORE;

    /* 1. Trigger STATION_LAG (cpu_pass_dwell > 1 ms via 3 ms bs_waitword_wait timeout) */
    bs_waitword_t ww = BS_WAITWORD_INIT;
    bs_core_cmd_enc_t *e = tc.cv->enc_create(tc.cmd, 0u);
    CHECK(e != NULL, "nib wd enc create");
    tc.cv->enc_begin(e);
    core_test_enc_begin_pass_tex(&tc, e, &pd, base_tex, no_tex);
    (void)bs_waitword_wait(&ww, nib_false_pred, NULL, 3u);
    tc.cv->enc_end_pass(e);
    tc.cv->enc_end(e);
    tc.dv->commit_encoders(tc.disp, &e, 1u, 1ull);
    CHECK(tc.yv->wait_frame(tc.sync, 1ull, 5000u) == BS_CORE_OK, "nib wd frame 1");

    /* 2. Default 1000 ms leak-window floor: rapid 305-frame streaming burst (<50 ms) must produce 0 FP LEAK_GROWTH */
    bs_tex_id burst_tex[8];
    uint32_t burst_n = 0u;
    for (uint64_t fn = 2ull; fn <= 305ull; fn++) {
        if (fn == 61ull || fn == 121ull || fn == 181ull || fn == 241ull || fn == 301ull) {
            bs_core_texture_desc_t tl = { 0u, 0u, 4u, 4u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u };
            burst_tex[burst_n] = tc.mv->create_tex(tc.res, &tl);
            CHECK(BS_TEX_ID_IS_VALID(burst_tex[burst_n]), "nib burst tex %u", burst_n);
            burst_n++;
        }
        tc.dv->commit_encoders(tc.disp, NULL, 0u, fn);
    }
    tc.cv->enc_destroy(e);
    bs_core_flush_contracts(tc.core);
    bs_core_stats_t st;
    bs_core_get_stats(tc.core, &st);
    CHECK(nib_cnt(&r, BS_CORE_CONTRACT_STATION_LAG) >= 1ull && st.contract_station_lag >= 1ull,
          "expected STATION_LAG (cnt=%llu stat=%llu)",
          (unsigned long long)nib_cnt(&r, BS_CORE_CONTRACT_STATION_LAG),
          (unsigned long long)st.contract_station_lag);
    CHECK(nib_cnt(&r, BS_CORE_CONTRACT_LEAK_GROWTH) == 0ull && st.contract_leaks == 0ull,
          "sub-second 500fps burst must NOT trip LEAK_GROWTH under 1000ms floor (cnt=%llu)",
          (unsigned long long)nib_cnt(&r, BS_CORE_CONTRACT_LEAK_GROWTH));

    /* 2b. DI-injected bs_nibbler_t with NO_FLOOR catches 5x60f monotonic texture leak deterministically */
    nib_rec r_lk;
    (void)bs_mem_zero(NULL, &r_lk, sizeof(r_lk));
    bs_nibbler_create_desc_t nd_lk;
    (void)bs_mem_zero(NULL, &nd_lk, sizeof(nd_lk));
    nd_lk.initial_mode       = BS_NIBBLER_OFF;
    nd_lk.disable_log        = 1u;
    nd_lk.leak_window_min_ms = BS_NIBBLER_LEAK_WINDOW_NO_FLOOR;
    nd_lk.cb                 = nib_cb;
    nd_lk.cb_ctx             = &r_lk;
    bs_nibbler_t *nib_lk = bs_nibbler_create(&nd_lk);
    CHECK(nib_lk != NULL, "nib DI create");
    bs_core_create_info_t ci_lk;
    (void)bs_mem_zero(NULL, &ci_lk, sizeof(ci_lk));
    ci_lk.nibbler      = nib_lk;
    ci_lk.nibbler_mode = BS_NIBBLER_CAPTURE;
    core_test_ctx_t tc_lk;
    CHECK(core_test_init(&tc_lk, &ci_lk) == 1, "nib DI core create");
    for (uint64_t fn = 1ull; fn <= 305ull; fn++) {
        if (fn == 1ull || fn == 61ull || fn == 121ull || fn == 181ull || fn == 241ull || fn == 301ull) {
            bs_core_texture_desc_t tl = { 0u, 0u, 4u, 4u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u };
            CHECK(BS_TEX_ID_IS_VALID(tc_lk.mv->create_tex(tc_lk.res, &tl)), "nib DI leak tex");
        }
        tc_lk.dv->commit_encoders(tc_lk.disp, NULL, 0u, fn);
    }
    bs_core_flush_contracts(tc_lk.core);
    bs_core_stats_t st_lk;
    bs_core_get_stats(tc_lk.core, &st_lk);
    CHECK(nib_cnt(&r_lk, BS_CORE_CONTRACT_LEAK_GROWTH) >= 1ull && st_lk.contract_leaks >= 1ull,
          "expected LEAK_GROWTH via DI nibbler (cnt=%llu stat=%llu)",
          (unsigned long long)nib_cnt(&r_lk, BS_CORE_CONTRACT_LEAK_GROWTH),
          (unsigned long long)st_lk.contract_leaks);
    core_test_destroy(&tc_lk);
    bs_nibbler_destroy(nib_lk);

    /* 3. Destroy all burst textures except base_tex, then destroy core -> TEARDOWN_LEAK (live=1) */
    for (uint32_t i = 0u; i < burst_n; i++) {
        tc.mv->destroy_tex(tc.res, burst_tex[i], 305ull);
    }
    core_test_destroy(&tc);
    CHECK(nib_cnt(&r, BS_CORE_CONTRACT_TEARDOWN_LEAK) >= 1ull &&
          (__atomic_load_n(&r.last_det[BS_CORE_CONTRACT_TEARDOWN_LEAK], __ATOMIC_ACQUIRE) & 0xFFFFFFu) == 1u,
          "expected TEARDOWN_LEAK live=1");

    /* 4. Clean teardown (destroy all caller resources before destroy) -> 0 TEARDOWN_LEAK */
    nib_rec r_cl;
    (void)bs_mem_zero(NULL, &r_cl, sizeof(r_cl));
    ci.contract_ctx = &r_cl;
    core_test_ctx_t tc_cl;
    CHECK(core_test_init(&tc_cl, &ci) == 1, "nib clean core create");
    bs_tex_id cl_tex = tc_cl.mv->create_tex(tc_cl.res, &td);
    bs_buf_id cl_buf = tc_cl.mv->create_buf(tc_cl.res, 64u, NULL, 0u);
    CHECK(BS_TEX_ID_IS_VALID(cl_tex) && BS_BUF_ID_IS_VALID(cl_buf), "nib clean res");
    tc_cl.mv->destroy_tex(tc_cl.res, cl_tex, 0ull);
    tc_cl.mv->destroy_buf(tc_cl.res, cl_buf, 0ull);
    core_test_destroy(&tc_cl);
    CHECK(nib_cnt(&r_cl, BS_CORE_CONTRACT_TEARDOWN_LEAK) == 0ull,
          "clean teardown must produce 0 TEARDOWN_LEAK false positives");
    printf("[PASS] N4_STATION_LAG_LEAK_WATCHDOG_AND_TEARDOWN_GPU\n");
    return 0;
}

static size_t nib_read_archive_log(const char *ar_path, char *buf, size_t cap) {
    (void)bs_mem_zero(NULL, buf, cap);
    if (!ar_path || !buf || cap == 0u) return 0u;
    bs_nibbler_archive_t *rd = bs_nibbler_archive_read_open(NULL, ar_path);
    if (!rd) return 0u;
    void *data = NULL;
    size_t len = 0u;
    size_t nr = 0u;
    if (bs_nibbler_archive_extract(rd, "nibble128.log", NULL, &data, &len) == 0 && data) {
        nr = (len < cap - 1u) ? len : (cap - 1u);
        (void)bs_mem_copy(NULL, buf, cap, data, nr);
        buf[nr] = '\0';
        bs_mem_host_free(NULL, data);
    }
    bs_nibbler_archive_read_close(rd);
    return nr;
}

static int nib_test_rich_engine_log_and_decoders(void) {
    char cap_dir[256];
    snprintf(cap_dir, sizeof(cap_dir), "/tmp/bs_nib_n5_%d", (int)getpid());
    (void)mkdir(cap_dir, 0755);
    char log_path[320];
    snprintf(log_path, sizeof(log_path), "%s/nibbler.nibble", cap_dir);
    unlink(log_path);

    setenv("BS_NIBBLER_DIR", cap_dir, 1);
    bs_core_create_info_t ci;
    (void)bs_mem_zero(NULL, &ci, sizeof(ci));
    core_test_ctx_t tc;
    int rc_init = core_test_init(&tc, &ci);
    unsetenv("BS_NIBBLER_DIR");
    CHECK(rc_init == 1 && bs_core_get_nibbler(tc.core) != NULL, "N5 core create");

    /* Create texture left alive on teardown -> slots=[sl..sl] */
    bs_tex_id no_tex = { 0ull };
    bs_core_texture_desc_t td = { 0u, 0u, 16u, 16u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u | 2u };
    bs_tex_id t = tc.mv->create_tex(tc.res, &td);
    CHECK(BS_TEX_ID_IS_VALID(t), "N5 tex create");
    uint32_t sl = (uint32_t)(t.raw & 0xFFFFFFFFull);
    char exp_slot[64];
    snprintf(exp_slot, sizeof(exp_slot), "tex        : live=1 slots=[%u..%u]", sl, sl);

    bs_core_pass_desc_t p_empty;
    (void)bs_mem_zero(NULL, &p_empty, sizeof(p_empty));
    p_empty.load_action = BS_CORE_LOAD_LOAD; p_empty.store_action = BS_CORE_STORE_STORE;
    bs_core_pass_desc_t p_clr = p_empty;
    p_clr.load_action = BS_CORE_LOAD_CLEAR;

    bs_core_cmd_enc_t *e = tc.cv->enc_create(tc.cmd, 0u);
    CHECK(e != NULL, "N5 enc create");
    tc.cv->enc_begin(e);
    core_test_enc_begin_pass_tex(&tc, e, &p_empty, t, no_tex);
    tc.cv->enc_end_pass(e); /* EMPTY_PASS with c0=load/store depth=none extra=0 */
    core_test_enc_begin_pass_tex(&tc, e, &p_clr, t, no_tex);
    bs_core_viewport_scissor_t vp_nan = { 0.0f, 0.0f, NAN, 16.0f, 0.0f, 1.0f, 0u, 0u, 16u, 16u, 0u, 0u };
    bs_core_viewport_scissor_t vp_neg = { 0.0f, 0.0f, 16.0f, -4.0f, 0.0f, 1.0f, 0u, 0u, 16u, 16u, 0u, 0u };
    bs_core_viewport_scissor_t vp_z   = { 0.0f, 0.0f, 16.0f, 16.0f, -0.25f, 1.50f, 0u, 0u, 16u, 16u, 0u, 0u };
    tc.cv->enc_set_viewport_scissor(e, &vp_nan);
    tc.cv->enc_set_viewport_scissor(e, &vp_neg);
    tc.cv->enc_set_viewport_scissor(e, &vp_z);
    tc.cv->enc_end_pass(e);
    tc.cv->enc_end(e);
    tc.dv->commit_encoders(tc.disp, &e, 1u, 1ull);
    CHECK(tc.yv->wait_frame(tc.sync, 1ull, 5000u) == BS_CORE_OK, "N5 wait frame");
    tc.cv->enc_destroy(e);
    core_test_destroy(&tc); /* Emits teardown slots=[sl..sl] + full summary */

    char buf[16384];
    size_t nr = nib_read_archive_log(log_path, buf, sizeof(buf));
    unlink(log_path);
    rmdir(cap_dir);

    CHECK(nr > 0u &&
          strstr(buf, "BS_NIBBLER CAPTURE SESSION STARTED") != NULL &&
          strstr(buf, "(Metal 4)") != NULL &&
          strstr(buf, "Limits   :") != NULL &&
          strstr(buf, "c0=load/store depth=none extra=0 (0 draws, no clear/resolve)") != NULL &&
          strstr(buf, "viewport(nan_inf)") != NULL &&
          strstr(buf, "viewport(h<=0 w=16 h=-4)") != NULL &&
          strstr(buf, "viewport(znear_oob zfar_oob z=[-0.25..1.50])") != NULL &&
          strstr(buf, "[HEALTH]") != NULL &&
          strstr(buf, "BS_NIBBLER CAPTURE SESSION SUMMARY (reason=teardown") != NULL &&
          strstr(buf, "Station Dwell Table:") != NULL &&
          strstr(buf, "Contract Violations") != NULL &&
          strstr(buf, "[fn: cmd_enc_close_render]") != NULL &&
          strstr(buf, "[fn: core_cmd_enc_set_viewport_scissor]") != NULL &&
          strstr(buf, exp_slot) != NULL,
          "N5 rich BS_NIBBLER log check failed (exp '%s'):\n%s", exp_slot, buf);
    printf("[PASS] N5_RICH_NIBBLER_ENGINE_LOG_AND_DECODERS_GPU\n");
    return 0;
}

static int nib_test_live_gpu_feedback(void) {
    bs_nibbler_create_desc_t nd;
    (void)bs_mem_zero(NULL, &nd, sizeof(nd));
    nd.initial_mode = BS_NIBBLER_OFF;
    nd.disable_log  = 1u;
    bs_nibbler_t *nib = bs_nibbler_create(&nd);
    CHECK(nib != NULL, "N6 nib create");

    bs_core_create_info_t ci;
    (void)bs_mem_zero(NULL, &ci, sizeof(ci));
    ci.nibbler      = nib;
    ci.nibbler_mode = BS_NIBBLER_OFF;
    core_test_ctx_t tc;
    CHECK(core_test_init(&tc, &ci) == 1, "N6 core create");

    bs_tex_id no_tex = { 0ull };
    bs_core_texture_desc_t td = { 0u, 0u, 64u, 64u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u | 2u };
    bs_tex_id tex = tc.mv->create_tex(tc.res, &td);
    CHECK(BS_TEX_ID_IS_VALID(tex), "N6 tex create");
    bs_core_pass_desc_t pd;
    (void)bs_mem_zero(NULL, &pd, sizeof(pd));
    pd.load_action = BS_CORE_LOAD_CLEAR; pd.store_action = BS_CORE_STORE_STORE;
    bs_core_cmd_enc_t *e = tc.cv->enc_create(tc.cmd, 0u);
    CHECK(e != NULL, "N6 enc create");

    /* 1. Commit 2 frames while OFF -> 0 GPU feedback samples & gpu_ms == 0 */
    uint64_t fn = 1ull;
    for (uint32_t i = 0u; i < 2u; i++, fn++) {
        tc.cv->enc_begin(e);
        core_test_enc_begin_pass_tex(&tc, e, &pd, tex, no_tex);
        tc.cv->enc_end_pass(e);
        tc.cv->enc_end(e);
        tc.dv->commit_encoders(tc.disp, &e, 1u, fn);
        CHECK(tc.yv->wait_frame(tc.sync, fn, 5000u) == BS_CORE_OK, "N6 off wait %llu", (unsigned long long)fn);
    }
    bs_nibbler_station_stats_t s_exec, s_q;
    bs_nibbler_get_station_stats(nib, "core.contract", "gpu_exec_dwell", &s_exec);
    bs_core_live_perf_t lp;
    tc.dv->get_live_perf(tc.disp, &lp);
    CHECK(s_exec.samples == 0ull && lp.gpu_ms == 0.0f,
          "N6 OFF mode must attach 0 GPU feedback (samples=%llu gpu_ms=%.3f)",
          (unsigned long long)s_exec.samples, (double)lp.gpu_ms);

    /* 2. Toggle CAPTURE live mid-session -> commit 5 frames -> ALL 5 must report GPU feedback + live gpu_ms > 0 */
    bs_core_set_nibbler_mode(tc.core, BS_NIBBLER_CAPTURE);
    for (uint32_t i = 0u; i < 5u; i++, fn++) {
        tc.cv->enc_begin(e);
        core_test_enc_begin_pass_tex(&tc, e, &pd, tex, no_tex);
        tc.cv->enc_end_pass(e);
        tc.cv->enc_end(e);
        tc.dv->commit_encoders(tc.disp, &e, 1u, fn);
        CHECK(tc.yv->wait_frame(tc.sync, fn, 5000u) == BS_CORE_OK, "N6 cap wait %llu", (unsigned long long)fn);
    }
    /* Wait briefly for async MTL4 feedback blocks to land, then flush E-core ring */
    tc.yv->wait_idle(tc.sync, 5000u);
    bs_waitword_t ww = BS_WAITWORD_INIT;
    for (uint32_t t = 0u; t < 20u; t++) {
        bs_core_flush_contracts(tc.core);
        bs_nibbler_get_station_stats(nib, "core.contract", "gpu_exec_dwell", &s_exec);
        if (s_exec.samples >= 5ull) break;
        (void)bs_waitword_wait(&ww, nib_false_pred, NULL, 10u);
    }
    bs_nibbler_get_station_stats(nib, "core.contract", "gpu_queue_wait", &s_q);
    tc.dv->get_live_perf(tc.disp, &lp);
    CHECK(s_exec.samples >= 5ull && s_q.samples >= 1ull && lp.gpu_ms > 0.0f,
          "N6 live CAPTURE multi-commit GPU feedback failed: exec_samples=%llu(exp >=5) q_samples=%llu(exp >=1) gpu_ms=%.4f",
          (unsigned long long)s_exec.samples, (unsigned long long)s_q.samples, (double)lp.gpu_ms);

    /* 3. Toggle OFF -> commit 2 more frames -> exec_samples must NOT increase */
    bs_core_set_nibbler_mode(tc.core, BS_NIBBLER_OFF);
    uint64_t exec_after_off = s_exec.samples;
    for (uint32_t i = 0u; i < 2u; i++, fn++) {
        tc.cv->enc_begin(e);
        core_test_enc_begin_pass_tex(&tc, e, &pd, tex, no_tex);
        tc.cv->enc_end_pass(e);
        tc.cv->enc_end(e);
        tc.dv->commit_encoders(tc.disp, &e, 1u, fn);
        CHECK(tc.yv->wait_frame(tc.sync, fn, 5000u) == BS_CORE_OK, "N6 post-off wait");
    }
    tc.yv->wait_idle(tc.sync, 5000u);
    bs_core_flush_contracts(tc.core);
    bs_nibbler_get_station_stats(nib, "core.contract", "gpu_exec_dwell", &s_exec);
    CHECK(s_exec.samples == exec_after_off,
          "N6 post-OFF commits must not emit GPU feedback (got=%llu exp=%llu)",
          (unsigned long long)s_exec.samples, (unsigned long long)exec_after_off);

    tc.cv->enc_destroy(e);
    core_test_destroy(&tc);
    bs_nibbler_destroy(nib);
    printf("[PASS] N6_LIVE_GPU_FEEDBACK_MULTI_COMMIT_GPU: exec=%llu q=%llu gpu_ms=%.3fms\n",
           (unsigned long long)s_exec.samples, (unsigned long long)s_q.samples, (double)lp.gpu_ms);
    return 0;
}

static int nib_test_output_nan_inf_zero_sanity(void) {
    char cap_dir[256];
    snprintf(cap_dir, sizeof(cap_dir), "/tmp/bs_nib_n7_%d", (int)getpid());
    (void)mkdir(cap_dir, 0755);
    char log_path[320];
    snprintf(log_path, sizeof(log_path), "%s/nibbler.nibble", cap_dir);
    unlink(log_path);

    nib_rec r;
    (void)bs_mem_zero(NULL, &r, sizeof(r));
    bs_nibbler_create_desc_t nd;
    (void)bs_mem_zero(NULL, &nd, sizeof(nd));
    nd.capture_dir  = cap_dir;
    nd.initial_mode = BS_NIBBLER_CAPTURE;
    nd.cb           = nib_cb;
    nd.cb_ctx       = &r;
    bs_nibbler_t *nib = bs_nibbler_create(&nd);
    CHECK(nib != NULL, "N7 nib create");

    bs_core_create_info_t ci;
    (void)bs_mem_zero(NULL, &ci, sizeof(ci));
    ci.nibbler      = nib;
    ci.nibbler_mode = BS_NIBBLER_CAPTURE;
    core_test_ctx_t tc;
    CHECK(core_test_init(&tc, &ci) == 1, "N7 core create");

    bs_lib_id lib = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                      test_core_nibbler_air_bytes(),
                                      test_core_nibbler_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "N7 lib");
    const char *entries[4] = { "cs_w_nan", "cs_w_inf", "cs_w_zero", "cs_w_ok" };
    const uint32_t kFmtF16 = 115u; /* MTLPixelFormatRGBA16Float */
    bs_cpso_id cpso[4];
    bs_tex_id  tex[4];
    for (uint32_t i = 0u; i < 4u; i++) {
        bs_core_compute_pso_desc_t cd;
        (void)bs_mem_zero(NULL, &cd, sizeof(cd));
        strncpy(cd.cs_entry, entries[i], sizeof(cd.cs_entry) - 1u);
        cd.wg_x = 8u; cd.wg_y = 8u; cd.wg_z = 1u;
        cpso[i] = tc.sv->submit_cpso(tc.sh, &cd, lib, NULL, 0u);
        CHECK(BS_CPSO_ID_IS_VALID(cpso[i]), "N7 cpso %u", i + 1u);
        bs_core_texture_desc_t td = { 0u, 0u, 16u, 16u, kFmtF16, 1u, 1u, 1u | 2u | 4u };
        tex[i] = tc.mv->create_tex(tc.res, &td);
        CHECK(BS_TEX_ID_IS_VALID(tex[i]), "N7 tex %u", i + 1u);
    }
    tc.sv->flush_compiles(tc.sh);
    for (uint32_t i = 0u; i < 4u; i++) {
        CHECK(tc.sv->is_cpso_ready(tc.sh, cpso[i]) == 1, "N7 cpso %u ready", i + 1u);
    }

    bs_core_cmd_enc_t *e = tc.cv->enc_create(tc.cmd, 0u);
    CHECK(e != NULL, "N7 enc create");
    tc.cv->enc_begin(e);
    for (uint32_t i = 0u; i < 4u; i++) {
        core_test_enc_bind_tex(&tc, e, 0u, tex[i]);
        core_test_enc_dispatch(&tc, e, cpso[i], 2u, 2u, 1u, 8u, 8u, 1u);
    }
    tc.cv->enc_end(e);
    tc.dv->commit_encoders(tc.disp, &e, 1u, 1ull);
    CHECK(tc.yv->wait_frame(tc.sync, 1ull, 5000u) == BS_CORE_OK, "N7 wait frame 1");

    /* Commit through 2 watchdog probe ticks (frames 60 & 120 -> 2 textures/tick covers all 4 slots). */
    for (uint64_t fn = 2ull; fn <= 120ull; fn++) {
        tc.dv->commit_encoders(tc.disp, NULL, 0u, fn);
    }
    tc.yv->wait_idle(tc.sync, 5000u);
    bs_core_flush_contracts(tc.core);

    char exp_nan[64], exp_inf[64], exp_zero[64], exp_ok[64];
    snprintf(exp_nan,  sizeof(exp_nan),  "output_nan (slot=%u gen=%u",
             (uint32_t)(tex[0].raw & 0xFFFFFFFFull), (uint32_t)(tex[0].raw >> 32));
    snprintf(exp_inf,  sizeof(exp_inf),  "output_inf (slot=%u gen=%u",
             (uint32_t)(tex[1].raw & 0xFFFFFFFFull), (uint32_t)(tex[1].raw >> 32));
    snprintf(exp_zero, sizeof(exp_zero), "output_all_zero (slot=%u gen=%u",
             (uint32_t)(tex[2].raw & 0xFFFFFFFFull), (uint32_t)(tex[2].raw >> 32));
    snprintf(exp_ok,   sizeof(exp_ok),   "(slot=%u gen=%u",
             (uint32_t)(tex[3].raw & 0xFFFFFFFFull), (uint32_t)(tex[3].raw >> 32));

    for (uint32_t i = 0u; i < 4u; i++) {
        tc.mv->destroy_tex(tc.res, tex[i], 0ull);
    }
    tc.cv->enc_destroy(e);
    core_test_destroy(&tc);
    bs_nibbler_destroy(nib);

    char buf[16384];
    size_t nr = nib_read_archive_log(log_path, buf, sizeof(buf));
    unlink(log_path);
    rmdir(cap_dir);

    CHECK(nib_cnt(&r, BS_CORE_CONTRACT_OUTPUT_NAN) >= 1ull &&
          nib_cnt(&r, BS_CORE_CONTRACT_OUTPUT_INF) >= 1ull &&
          nib_cnt(&r, BS_CORE_CONTRACT_OUTPUT_ALL_ZERO) >= 1ull,
          "N7 counts: nan=%llu inf=%llu zero=%llu",
          (unsigned long long)nib_cnt(&r, BS_CORE_CONTRACT_OUTPUT_NAN),
          (unsigned long long)nib_cnt(&r, BS_CORE_CONTRACT_OUTPUT_INF),
          (unsigned long long)nib_cnt(&r, BS_CORE_CONTRACT_OUTPUT_ALL_ZERO));
    CHECK(nr > 0u &&
          strstr(buf, exp_nan) != NULL &&
          strstr(buf, exp_inf) != NULL &&
          strstr(buf, exp_zero) != NULL &&
          strstr(buf, "core_disp_inspect_probe_written_tex:") != NULL &&
          strstr(buf, "[fn: core_disp_inspect_probe_written_tex]") != NULL &&
          strstr(buf, exp_ok) == NULL,
          "N7 log check failed:\n%s", buf);
    printf("[PASS] N7_OUTPUT_NAN_INF_ZERO_SANITY_GPU\n");
    return 0;
}

static void nib_n7b_clear_pass(core_test_ctx_t *tc, bs_core_cmd_enc_t *e, bs_tex_id tex,
                               float r, float g, float b, float a) {
    bs_tex_id no_tex = { 0ull };
    bs_core_pass_desc_t pd;
    (void)bs_mem_zero(NULL, &pd, sizeof(pd));
    pd.load_action = BS_CORE_LOAD_CLEAR; pd.store_action = BS_CORE_STORE_STORE;
    pd.clear_rgba[0] = r; pd.clear_rgba[1] = g; pd.clear_rgba[2] = b; pd.clear_rgba[3] = a;
    core_test_enc_begin_pass_tex(tc, e, &pd, tex, no_tex);
    tc->cv->enc_end_pass(e);
}

static void nib_n7b_present_only(core_test_ctx_t *tc, bs_core_cmd_enc_t *e,
                                 bs_tex_id present_tex, uint64_t frame_n) {
    tc->cv->enc_begin(e);
    tc->dv->present_copy(tc->disp, e, present_tex, frame_n);
    tc->cv->enc_end(e);
    tc->dv->commit_encoders(tc->disp, &e, 1u, frame_n);
}

static int nib_test_async_probe_zero_stall_and_filter(void) {
    char cap_dir[256];
    snprintf(cap_dir, sizeof(cap_dir), "/tmp/bs_nib_n7b_%d", (int)getpid());
    (void)mkdir(cap_dir, 0755);
    char log_path[320];
    snprintf(log_path, sizeof(log_path), "%s/nibbler.nibble", cap_dir);
    unlink(log_path);

    nib_rec r;
    (void)bs_mem_zero(NULL, &r, sizeof(r));
    bs_nibbler_create_desc_t nd;
    (void)bs_mem_zero(NULL, &nd, sizeof(nd));
    nd.capture_dir = cap_dir; nd.initial_mode = BS_NIBBLER_CAPTURE;
    nd.cb = nib_cb; nd.cb_ctx = &r;
    bs_nibbler_t *nib = bs_nibbler_create(&nd);
    CHECK(nib != NULL, "N7b nib create");

    bs_core_create_info_t ci;
    (void)bs_mem_zero(NULL, &ci, sizeof(ci));
    ci.nibbler = nib; ci.nibbler_mode = BS_NIBBLER_CAPTURE;
    core_test_ctx_t tc;
    CHECK(core_test_init(&tc, &ci) == 1, "N7b core create");

    const uint32_t fmts[4] = { 70u, 10u, 115u, 70u }; /* RGBA8, R8, RGBA16F, RGBA8(non-zero) */
    bs_tex_id tex[4];
    for (uint32_t i = 0u; i < 4u; i++) {
        bs_core_texture_desc_t td = { 0u, 0u, 16u, 16u, fmts[i], 1u, 1u, 1u | 2u };
        tex[i] = tc.mv->create_tex(tc.res, &td);
        CHECK(BS_TEX_ID_IS_VALID(tex[i]), "N7b tex %u", i + 1u);
    }
    bs_core_cmd_enc_t *e = tc.cv->enc_create(tc.cmd, 0u);
    CHECK(e != NULL, "N7b enc create");

    /* Frame 1 (tick 0, step=0): clear 0..2 to 0, 3 to non-zero, present black tex[0] ->
     * PRESENT streak=1 (suppressed), RGBA8/R8 skipped, dirty RGBA16F tex[2] emits #1. */
    tc.cv->enc_begin(e);
    nib_n7b_clear_pass(&tc, e, tex[0], 0.0f, 0.0f, 0.0f, 0.0f);
    nib_n7b_clear_pass(&tc, e, tex[1], 0.0f, 0.0f, 0.0f, 0.0f);
    nib_n7b_clear_pass(&tc, e, tex[2], 0.0f, 0.0f, 0.0f, 0.0f);
    nib_n7b_clear_pass(&tc, e, tex[3], 0.5f, 0.5f, 0.5f, 1.0f);
    tc.dv->present_copy(tc.disp, e, tex[0], 1ull);
    tc.cv->enc_end(e);
    tc.dv->commit_encoders(tc.disp, &e, 1u, 1ull);
    bs_core_flush_contracts(tc.core);
    CHECK(nib_cnt(&r, BS_CORE_CONTRACT_OUTPUT_ALL_ZERO) == 1ull,
          "N7b f=1 expected 1 (tex[2] only), got %llu",
          (unsigned long long)nib_cnt(&r, BS_CORE_CONTRACT_OUTPUT_ALL_ZERO));

    /* Switch PRESENT to non-zero tex[3] -> f=241 (step=4) resets streak=0; tex[2] NOT re-probed. */
    nib_n7b_present_only(&tc, e, tex[3], 2ull);
    for (uint64_t fn = 3ull; fn <= 241ull; fn++) tc.dv->commit_encoders(tc.disp, NULL, 0u, fn);
    bs_core_flush_contracts(tc.core);
    CHECK(nib_cnt(&r, BS_CORE_CONTRACT_OUTPUT_ALL_ZERO) == 1ull,
          "N7b f=241 expected still 1 (no repeat spam, non-zero present), got %llu",
          (unsigned long long)nib_cnt(&r, BS_CORE_CONTRACT_OUTPUT_ALL_ZERO));

    /* Switch PRESENT back to black tex[0] -> f=481 (step=8) streak=1 (suppressed). */
    nib_n7b_present_only(&tc, e, tex[0], 242ull);
    for (uint64_t fn = 243ull; fn <= 481ull; fn++) tc.dv->commit_encoders(tc.disp, NULL, 0u, fn);
    bs_core_flush_contracts(tc.core);
    CHECK(nib_cnt(&r, BS_CORE_CONTRACT_OUTPUT_ALL_ZERO) == 1ull,
          "N7b f=481 expected still 1 (streak=1 suppressed), got %llu",
          (unsigned long long)nib_cnt(&r, BS_CORE_CONTRACT_OUTPUT_ALL_ZERO));

    /* Keep PRESENT black -> f=721 (step=12) streak=2 -> MUST emit PRESENT output_all_zero (#2). */
    for (uint64_t fn = 482ull; fn <= 721ull; fn++) tc.dv->commit_encoders(tc.disp, NULL, 0u, fn);
    bs_core_flush_contracts(tc.core);
    bs_nibbler_station_stats_t gws;
    (void)bs_mem_zero(NULL, &gws, sizeof(gws));
    bs_nibbler_get_station_stats(nib, "core.contract", "gpu_wait_stall", &gws);
    CHECK(gws.samples == 0ull, "N7b expected 0 gpu_wait_stall samples during async probing, got %llu",
          (unsigned long long)gws.samples);
    CHECK(nib_cnt(&r, BS_CORE_CONTRACT_OUTPUT_ALL_ZERO) == 2ull,
          "N7b f=721 expected 2 (tex[2] + PRESENT streak=2), got %llu",
          (unsigned long long)nib_cnt(&r, BS_CORE_CONTRACT_OUTPUT_ALL_ZERO));

    char exp_t3[64], no_t1[64], no_t2[64];
    snprintf(exp_t3, sizeof(exp_t3), "output_all_zero (slot=%u gen=%u",
             (uint32_t)(tex[2].raw & 0xFFFFFFFFull), (uint32_t)(tex[2].raw >> 32));
    snprintf(no_t1,  sizeof(no_t1),  "(slot=%u gen=%u",
             (uint32_t)(tex[0].raw & 0xFFFFFFFFull), (uint32_t)(tex[0].raw >> 32));
    snprintf(no_t2,  sizeof(no_t2),  "(slot=%u gen=%u",
             (uint32_t)(tex[1].raw & 0xFFFFFFFFull), (uint32_t)(tex[1].raw >> 32));

    for (uint32_t i = 0u; i < 4u; i++) {
        tc.mv->destroy_tex(tc.res, tex[i], 0ull);
    }
    tc.cv->enc_destroy(e);
    core_test_destroy(&tc);
    bs_nibbler_destroy(nib);

    char buf[16384];
    size_t nr = nib_read_archive_log(log_path, buf, sizeof(buf));
    unlink(log_path);
    rmdir(cap_dir);

    CHECK(nib_cnt(&r, BS_CORE_CONTRACT_TEARDOWN_LEAK) == 0ull, "N7b expected 0 teardown_leak");
    CHECK(nr > 0u &&
          strstr(buf, exp_t3) != NULL &&
          strstr(buf, "output_all_zero: 2x total (+1x) (slot=0 gen=0") != NULL &&
          strstr(buf, "(PRESENT)") != NULL &&
          strstr(buf, no_t1) == NULL &&
          strstr(buf, no_t2) == NULL &&
          strstr(buf, "core_wait_rb_ev") == NULL,
          "N7b log check failed:\n%s", buf);
    printf("[PASS] N7b_ASYNC_PROBE_ZERO_STALL_AND_FILTER_GPU\n");
    return 0;
}

static int nib_test_async_probe_multizone_edge(void) {
    char cap_dir[256];
    snprintf(cap_dir, sizeof(cap_dir), "/tmp/bs_nib_n7c_%d", (int)getpid());
    (void)mkdir(cap_dir, 0755);
    char log_path[320];
    snprintf(log_path, sizeof(log_path), "%s/nibbler.nibble", cap_dir);
    unlink(log_path);

    nib_rec r;
    (void)bs_mem_zero(NULL, &r, sizeof(r));
    bs_nibbler_create_desc_t nd;
    (void)bs_mem_zero(NULL, &nd, sizeof(nd));
    nd.capture_dir = cap_dir; nd.initial_mode = BS_NIBBLER_CAPTURE;
    nd.cb = nib_cb; nd.cb_ctx = &r;
    bs_nibbler_t *nib = bs_nibbler_create(&nd);
    CHECK(nib != NULL, "N7c nib create");

    bs_core_create_info_t ci;
    (void)bs_mem_zero(NULL, &ci, sizeof(ci));
    ci.nibbler = nib; ci.nibbler_mode = BS_NIBBLER_CAPTURE;
    core_test_ctx_t tc;
    CHECK(core_test_init(&tc, &ci) == 1, "N7c core create");

    bs_lib_id lib = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                      test_core_nibbler_air_bytes(), test_core_nibbler_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "N7c lib");
    bs_core_compute_pso_desc_t cd;
    (void)bs_mem_zero(NULL, &cd, sizeof(cd));
    strncpy(cd.cs_entry, "cs_w_nan", sizeof(cd.cs_entry) - 1u);
    cd.wg_x = 8u; cd.wg_y = 8u; cd.wg_z = 1u;
    bs_cpso_id cpso = tc.sv->submit_cpso(tc.sh, &cd, lib, NULL, 0u);
    tc.sv->flush_compiles(tc.sh);
    CHECK(tc.sv->is_cpso_ready(tc.sh, cpso) == 1, "N7c cpso ready");

    /* 1024x1024 (>512 triggers grid sampling): clean center, NaN strictly in top-left 16x16 corner. */
    bs_core_texture_desc_t td = { 0u, 0u, 1024u, 1024u, 115u /* RGBA16Float */, 1u, 1u, 1u | 2u | 4u };
    bs_tex_id tex = tc.mv->create_tex(tc.res, &td);
    CHECK(BS_TEX_ID_IS_VALID(tex), "N7c 1024x1024 tex");

    bs_core_cmd_enc_t *e = tc.cv->enc_create(tc.cmd, 0u);
    CHECK(e != NULL, "N7c enc create");
    tc.cv->enc_begin(e);
    nib_n7b_clear_pass(&tc, e, tex, 0.25f, 0.5f, 0.75f, 1.0f);
    tc.cv->enc_barrier(e);
    core_test_enc_bind_tex(&tc, e, 0u, tex);
    core_test_enc_dispatch(&tc, e, cpso, 2u, 2u, 1u, 8u, 8u, 1u);
    tc.cv->enc_end(e);
    tc.dv->commit_encoders(tc.disp, &e, 1u, 1ull);
    for (uint64_t fn = 2ull; fn <= 60ull; fn++) tc.dv->commit_encoders(tc.disp, NULL, 0u, fn);
    bs_core_flush_contracts(tc.core);

    bs_nibbler_station_stats_t gws;
    (void)bs_mem_zero(NULL, &gws, sizeof(gws));
    bs_nibbler_get_station_stats(nib, "core.contract", "gpu_wait_stall", &gws);
    tc.mv->destroy_tex(tc.res, tex, 0ull);
    tc.sv->destroy_cpso(tc.sh, cpso, 0ull);
    tc.sv->destroy_lib(tc.sh, lib, 0ull);
    tc.cv->enc_destroy(e);
    core_test_destroy(&tc);
    bs_nibbler_destroy(nib);
    unlink(log_path);
    rmdir(cap_dir);

    CHECK(gws.samples == 0ull, "N7c expected 0 gpu_wait_stall, got %llu", (unsigned long long)gws.samples);
    CHECK(nib_cnt(&r, BS_CORE_CONTRACT_OUTPUT_NAN) >= 1ull,
          "N7c expected multi-zone probe to catch top-left corner NaN, got %llu",
          (unsigned long long)nib_cnt(&r, BS_CORE_CONTRACT_OUTPUT_NAN));
    printf("[PASS] N7c_ASYNC_PROBE_MULTIZONE_EDGE_GPU\n");
    return 0;
}

static int nib_test_depth_bounds_native_metal4_gpu(core_test_ctx_t *tc, nib_rec *r) {
    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_nibbler_air_bytes(),
                                       test_core_nibbler_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "N8: install lib");
    bs_core_pso_desc_t pd = {};
    pd.color_format = BS_CORE_FMT_RGBA8_UNORM; pd.depth_format = BS_CORE_FMT_D32_FLOAT;
    pd.sample_count = 1u; pd.color_write_mask = 0xFu;
    snprintf(pd.vs_entry, sizeof(pd.vs_entry), "vs_db");
    snprintf(pd.fs_entry, sizeof(pd.fs_entry), "fs_db");
    bs_pso_id pso = tc->sv->submit_pso(tc->sh, &pd, lib, lib, NULL, 0u, NULL, 0u);
    CHECK(BS_PSO_ID_IS_VALID(pso), "N8: install pso");
    bs_ds_id ds = core_test_create_ds(tc, 7u /* Always */, 0u);
    CHECK(BS_DS_ID_IS_VALID(ds), "N8: create ds");
    tc->sv->flush_compiles(tc->sh);
    CHECK(tc->sv->is_pso_ready(tc->sh, pso) == 1, "N8: pso ready");

    bs_core_texture_desc_t ctd = { 0u, 0u, 16u, 16u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 3u };
    bs_core_texture_desc_t dtd = { 0u, 0u, 16u, 16u, BS_CORE_FMT_D32_FLOAT,   1u, 1u, 2u };
    bs_tex_id col_tex = tc->mv->create_tex(tc->res, &ctd);
    bs_tex_id dep_tex = tc->mv->create_tex(tc->res, &dtd);
    core_test_buf_t rb_buf;
    CHECK(BS_TEX_ID_IS_VALID(col_tex), "N8: color tex");
    CHECK(BS_TEX_ID_IS_VALID(dep_tex), "N8: depth tex");
    CHECK(core_test_buf_create(tc, 16u * 16u * 4u, NULL, 0u, &rb_buf) == 1, "N8: readback buf");

    uint64_t malf0 = nib_cnt(r, BS_CORE_CONTRACT_MALFORMED_STATE);
    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);
    bs_core_pass_desc_t pass = {};
    pass.load_action = BS_CORE_LOAD_CLEAR; pass.store_action = BS_CORE_STORE_STORE;
    pass.depth_load_action = BS_CORE_LOAD_CLEAR; pass.depth_store_action = BS_CORE_STORE_STORE;
    pass.clear_rgba[3] = 1.0f; pass.clear_depth = 0.5f;
    core_test_enc_begin_pass_tex(tc, enc, &pass, col_tex, dep_tex);
    bs_core_viewport_scissor_t vs = {
        0.0f, 0.0f, 16.0f, 16.0f, 0.0f, 1.0f, 0u, 0u, 16u, 16u, BS_CORE_CULL_NONE, BS_CORE_WINDING_CW
    };
    bs_core_draw_t dr = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };
    core_test_enc_set_pso(tc, enc, pso);
    core_test_enc_set_ds(tc, enc, ds, 0u);
    tc->cv->enc_set_viewport_scissor(enc, &vs);

    bs_core_raster_state_t rs = {};
    rs.mask = BS_CORE_RASTER_DEPTH_BOUNDS_BIT; rs.depth_bounds_min = 0.6f; rs.depth_bounds_max = 0.9f;
    float red[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
    tc->cv->enc_set_raster_state(enc, &rs);
    tc->cv->enc_set_inline_bytes(enc, 0u, red, sizeof(red));
    tc->cv->enc_draw(enc, &dr);

    rs.depth_bounds_min = 0.4f; rs.depth_bounds_max = 0.6f;
    float green[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
    tc->cv->enc_set_raster_state(enc, &rs);
    tc->cv->enc_set_inline_bytes(enc, 0u, green, sizeof(green));
    tc->cv->enc_draw(enc, &dr);

    rs.depth_bounds_min = 0.0f; rs.depth_bounds_max = 0.3f;
    float blue[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
    tc->cv->enc_set_raster_state(enc, &rs);
    tc->cv->enc_set_inline_bytes(enc, 0u, blue, sizeof(blue));
    tc->cv->enc_draw(enc, &dr);

    rs.depth_bounds_min = 0.8f; rs.depth_bounds_max = 0.2f; /* invalid min > max */
    tc->cv->enc_set_raster_state(enc, &rs);

    bs_core_enc_receipts_t rec = {};
    tc->cv->enc_get_receipts(enc, &rec);
    tc->cv->enc_end_pass(enc);

    bs_core_blit_copy_t bl = {};
    bl.copy_kind = 1u;
    bl.width = 16u; bl.height = 16u; bl.bytes_per_row = 64u; bl.byte_size = 1024u;
    bs_core_cmd_blit_ids_t bids = {};
    bids.src_tex = col_tex;
    bids.dst_buf = rb_buf.buf_id;
    tc->cv->enc_blit_copy(enc, &bids, &bl);
    tc->cv->enc_end(enc);
    core_test_end_primary(tc, 86ull);
    tc->yv->wait_idle(tc->sync, 5000u);
    bs_core_flush_contracts(tc->core);

    uint8_t px[4] = {};
    CHECK(core_test_buf_read(&rb_buf, (8u * 16u + 8u) * 4u, px, 4u) == 1, "N8: read1");
    CHECK(px[0] == 0u && px[1] == 255u && px[2] == 0u && px[3] == 255u,
          "N8: expected GREEN (0,255,0,255), got (%u,%u,%u,%u)", px[0], px[1], px[2], px[3]);
    CHECK((rec.applied_state_mask & BS_CORE_REC_STATE_DEPTH_BOUNDS) != 0u, "N8: receipt bit missing");
    CHECK(nib_cnt(r, BS_CORE_CONTRACT_MALFORMED_STATE) > malf0, "N8: malformed min>max not caught");

    tc->cv->enc_begin(enc);
    pass.load_action = BS_CORE_LOAD_LOAD; pass.depth_load_action = BS_CORE_LOAD_LOAD;
    core_test_enc_begin_pass_tex(tc, enc, &pass, col_tex, dep_tex);
    core_test_enc_set_pso(tc, enc, pso);
    core_test_enc_set_ds(tc, enc, ds, 0u);
    tc->cv->enc_set_viewport_scissor(enc, &vs);
    rs.depth_bounds_min = 0.0f; rs.depth_bounds_max = 1.0f;
    tc->cv->enc_set_raster_state(enc, &rs);
    tc->cv->enc_set_inline_bytes(enc, 0u, blue, sizeof(blue));
    tc->cv->enc_draw(enc, &dr);
    tc->cv->enc_end_pass(enc);
    tc->cv->enc_blit_copy(enc, &bids, &bl);
    tc->cv->enc_end(enc);
    core_test_end_primary(tc, 87ull);
    tc->yv->wait_idle(tc->sync, 5000u);

    CHECK(core_test_buf_read(&rb_buf, (8u * 16u + 8u) * 4u, px, 4u) == 1, "N8: read2");
    CHECK(px[0] == 0u && px[1] == 0u && px[2] == 255u && px[3] == 255u,
          "N8: expected BLUE (0,0,255,255) after [0,1] disable, got (%u,%u,%u,%u)", px[0], px[1], px[2], px[3]);

    core_test_buf_destroy(tc, &rb_buf, 87ull);
    tc->mv->destroy_tex(tc->res, dep_tex, 87ull);
    tc->mv->destroy_tex(tc->res, col_tex, 87ull);
    tc->sv->destroy_pso(tc->sh, pso, 87ull);
    tc->sv->destroy_lib(tc->sh, lib, 87ull);
    tc->sv->destroy_ds(tc->sh, ds, 87ull);
    tc->yv->poll_done(tc->sync);
    printf("[PASS] N8_DEPTH_BOUNDS_NATIVE_METAL4_GPU\n");
    return 0;
}

static int nib_test_blit_silent_drop_taps(nib_env *env, nib_rec *r) {
    core_test_ctx_t *tc = &env->tc;
    uint64_t d0 = __atomic_load_n(&r->blit_drops, __ATOMIC_ACQUIRE);
    bs_core_cmd_enc_t *enc = tc->cv->enc_create(tc->cmd, 0u);
    CHECK(enc != NULL, "N9: enc_create");
    tc->cv->enc_begin(enc);

    bs_core_cmd_blit_ids_t ids = {};
    bs_core_blit_copy_t bc = {};
    ids.src_buf = env->buf1; ids.dst_buf = env->buf1;
    bc.copy_kind = 0u; bc.byte_size = 4096u; /* OOB b2b (> 64B) */
    tc->cv->enc_blit_copy(enc, &ids, &bc);

    (void)bs_mem_zero(NULL, &ids, sizeof(ids)); (void)bs_mem_zero(NULL, &bc, sizeof(bc));
    ids.src_tex = env->t1; ids.dst_buf = env->buf1;
    bc.copy_kind = 1u; bc.width = 8u; bc.height = 8u; bc.bytes_per_row = 32u; /* OOB t2b (256B > 64B) */
    tc->cv->enc_blit_copy(enc, &ids, &bc);

    (void)bs_mem_zero(NULL, &ids, sizeof(ids)); (void)bs_mem_zero(NULL, &bc, sizeof(bc));
    ids.src_buf = env->buf1; ids.dst_tex = env->t1;
    bc.copy_kind = 2u; bc.width = 99u; bc.height = 1u; bc.bytes_per_row = 396u; /* OOB b2t width > 8 */
    tc->cv->enc_blit_copy(enc, &ids, &bc);

    (void)bs_mem_zero(NULL, &ids, sizeof(ids)); (void)bs_mem_zero(NULL, &bc, sizeof(bc));
    ids.src_tex = env->t1; ids.dst_tex = env->t2;
    bc.copy_kind = 3u; bc.width = 4u; bc.height = 4u; bc.reserved = 5u; /* OOB t2t src mip 5 >= 1 */
    tc->cv->enc_blit_copy(enc, &ids, &bc);

    tc->cv->enc_end(enc);
    tc->cv->enc_destroy(enc);
    bs_core_flush_contracts(tc->core);
    uint64_t d1 = __atomic_load_n(&r->blit_drops, __ATOMIC_ACQUIRE);
    CHECK(d1 >= d0 + 4u, "N9: expected >=4 blit_*_drop warnings, got %llu", (unsigned long long)(d1 - d0));
    printf("[PASS] N9_BLIT_SILENT_DROP_NIBBLER_TAPS (drops=%llu)\n", (unsigned long long)(d1 - d0));
    return 0;
}

int main(void) {
    nib_rec r;
    (void)bs_mem_zero(NULL, &r, sizeof(r));
    bs_core_create_info_t ci;
    (void)bs_mem_zero(NULL, &ci, sizeof(ci));
    ci.contract_cb = nib_cb; ci.contract_ctx = &r;

    nib_env env;
    (void)bs_mem_zero(NULL, &env, sizeof(env));
    CHECK(core_test_init(&env.tc, &ci) == 1, "nib core create");
    if (nib_setup_pipelines(&env.tc, &env.pipes) != 0) {
        core_test_destroy(&env.tc);
        return 1;
    }

    uint32_t zb[16];
    (void)bs_mem_zero(NULL, zb, sizeof(zb));
    const uint32_t kFmtU8 = 73u; /* MTLPixelFormatRGBA8Uint */
    bs_core_texture_desc_t t1 = { 0u, 0u, 8u, 8u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u | 2u };
    bs_core_texture_desc_t t2 = { 0u, 0u, 8u, 8u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u | 2u };
    bs_core_texture_desc_t t3 = { 0u, 0u, 8u, 8u, BS_CORE_FMT_D32_FLOAT,   1u, 1u, 2u };
    bs_core_texture_desc_t t4 = { 0u, 0u, 4u, 4u, kFmtU8,                  1u, 1u, 1u | 2u | 8u };
    bs_core_texture_desc_t t5 = { 0u, 0u, 4u, 4u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u | 2u | 8u };
    env.buf1 = env.tc.mv->create_buf(env.tc.res, sizeof(zb), zb, sizeof(zb));
    env.t1   = env.tc.mv->create_tex(env.tc.res, &t1);
    env.t2   = env.tc.mv->create_tex(env.tc.res, &t2);
    env.t3   = env.tc.mv->create_tex(env.tc.res, &t3);
    env.t4   = env.tc.mv->create_tex(env.tc.res, &t4);
    env.t5   = env.tc.mv->create_tex(env.tc.res, &t5);
    CHECK(BS_BUF_ID_IS_VALID(env.buf1) && BS_TEX_ID_IS_VALID(env.t1) &&
          BS_TEX_ID_IS_VALID(env.t2)   && BS_TEX_ID_IS_VALID(env.t3) &&
          BS_TEX_ID_IS_VALID(env.t4)   && BS_TEX_ID_IS_VALID(env.t5), "nib base resources");

    int rc = 0;
    if (rc == 0) rc = nib_test_dtype_and_pass_sig(&env, &r);
    if (rc == 0) rc = nib_test_malformed_empty_guard(&env, &r);
    if (rc == 0) rc = nib_test_uninit_storage_hazard(&env, &r);
    if (rc == 0) rc = nib_test_depth_bounds_native_metal4_gpu(&env.tc, &r);
    if (rc == 0) rc = nib_test_blit_silent_drop_taps(&env, &r);
    core_test_destroy(&env.tc);
    if (rc == 0) rc = nib_test_station_leak_teardown();
    if (rc == 0) rc = nib_test_rich_engine_log_and_decoders();
    if (rc == 0) rc = nib_test_live_gpu_feedback();
    if (rc == 0) rc = nib_test_output_nan_inf_zero_sanity();
    if (rc == 0) rc = nib_test_async_probe_zero_stall_and_filter();
    if (rc == 0) rc = nib_test_async_probe_multizone_edge();
    if (rc == 0) {
        printf("BS_NIBBLER_GPU_SUMMARY: fails=0\n");
    }
    return rc;
}
