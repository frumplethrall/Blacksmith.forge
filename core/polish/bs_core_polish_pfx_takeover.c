/*
 * Blacksmith/core/polish/bs_core_polish_pfx_takeover.c
 * Layer 2b (Core Lane 5): Pure-C23 Automatic Post-FX Takeover pipelines
 * (BLOOM_BLUR, REDUCE, and MBLUR) over Option A handles and Core Lane 2-4 contracts.
 *
 * All functions strictly <= 100L (Gate A23). ZERO ObjC, ZERO Metal headers,
 * ZERO bs_core_t, ZERO bs_anvil.h, ZERO F-OS symbols, ZERO raw libc mem.
 */
#include "bs_core_polish_pfx_internal.h"

#include <stdio.h>

static int pfx_ensure_pyr_psos(core_polish_pfx_t *pfx) {
    if (BS_LIB_ID_IS_VALID(pfx->lib_pyr)) return BS_CORE_OK;
    pfx_compute_pso_spec_t specs[3] = {
        { 16u, 16u, "pfx_pyr_spd_down",   &pfx->cpso_pyr_down   },
        {  8u,  8u, "pfx_pyr_sep_blur",   &pfx->cpso_pyr_blur   },
        { 16u, 16u, "pfx_pyr_spd_reduce", &pfx->cpso_pyr_reduce }
    };
    return core_polish_pfx_install_compute_batch(pfx, core_polish_pfx_pyr_air_bytes(),
                                                 core_polish_pfx_pyr_air_len(),
                                                 &pfx->lib_pyr, specs, 3u);
}

static int pfx_ensure_pyr_bloom_textures(core_polish_pfx_t *pfx,
                                         uint32_t width, uint32_t height,
                                         uint32_t mtl_fmt, uint32_t mips) {
    if (pfx->pyr_b_heap_gen != 0u && pfx->pyr_b_heap_gen == pfx->heap_gen &&
        pfx->pyr_b_w == width && pfx->pyr_b_h == height &&
        pfx->pyr_b_fmt == mtl_fmt && pfx->pyr_b_mips == mips) {
        return BS_CORE_OK;
    }
    uint32_t store_fmt = pfx->mem_vt->fmt_strip_srgb(mtl_fmt);
    pfx_tex_group_t grp;
    (void)bs_mem_zero(NULL, &grp, sizeof(grp));

    uint32_t mw = width, mh = height;
    for (uint32_t m = 0u; m < BS_POLISH_PFX_PYR_MAX_MIPS; m++) {
        pfx->pyr_mw[m] = mw;
        pfx->pyr_mh[m] = mh;
        int rc = core_polish_pfx_tex_group_add(pfx, &grp, &pfx->pyr_mip[m],
                                               mw, mh, store_fmt, 0u, 2u);
        if (rc != BS_CORE_OK) return rc;
        mw = (mw > 1u) ? (mw / 2u) : 1u;
        mh = (mh > 1u) ? (mh / 2u) : 1u;
    }
    int rc = core_polish_pfx_tex_group_add(pfx, &grp, &pfx->pyr_htmp,
                                           width, height, store_fmt, 0u, 2u);
    if (rc != BS_CORE_OK) return rc;
    rc = core_polish_pfx_place_heap_group(pfx, &grp, NULL);
    if (rc != BS_CORE_OK) return rc;

    pfx->pyr_b_heap_gen = pfx->heap_gen;
    pfx->pyr_b_w        = width;
    pfx->pyr_b_h        = height;
    pfx->pyr_b_fmt      = mtl_fmt;
    pfx->pyr_b_mips     = mips;
    return BS_CORE_OK;
}

static int pfx_ensure_pyr_reduce_tex(core_polish_pfx_t *pfx,
                                     uint32_t dw, uint32_t dh, uint32_t mtl_fmt) {
    if (pfx->pyr_r_heap_gen != 0u && pfx->pyr_r_heap_gen == pfx->heap_gen &&
        pfx->pyr_r_w == dw && pfx->pyr_r_h == dh && pfx->pyr_r_fmt == mtl_fmt) {
        return BS_CORE_OK;
    }
    pfx_tex_group_t grp;
    (void)bs_mem_zero(NULL, &grp, sizeof(grp));
    int rc = core_polish_pfx_tex_group_add(pfx, &grp, &pfx->pyr_reduce,
                                           dw, dh, mtl_fmt, 0u, 1u);
    if (rc != BS_CORE_OK) return rc;
    rc = core_polish_pfx_place_heap_group(pfx, &grp, NULL);
    if (rc != BS_CORE_OK) return rc;

    pfx->pyr_r_heap_gen = pfx->heap_gen;
    pfx->pyr_r_w        = dw;
    pfx->pyr_r_h        = dh;
    pfx->pyr_r_fmt      = mtl_fmt;
    return BS_CORE_OK;
}

static int pfx_ensure_mb_gather_rpso(core_polish_pfx_t *pfx, uint32_t mtl_fmt,
                                     bs_pso_id *out_rpso) {
    for (uint32_t i = 0u; i < PFX_RPSO_MBLUR_CAP; i++) {
        if (pfx->mb_rpso[i].mtl_fmt == mtl_fmt && BS_PSO_ID_IS_VALID(pfx->mb_rpso[i].rpso_id)) {
            *out_rpso = pfx->mb_rpso[i].rpso_id;
            return BS_CORE_OK;
        }
    }
    uint32_t idx = pfx->mb_rpso_next % PFX_RPSO_MBLUR_CAP;
    pfx->mb_rpso_next++;

    bs_core_pso_desc_t pd;
    (void)bs_mem_zero(NULL, &pd, sizeof(pd));
    pd.color_format     = mtl_fmt;
    pd.depth_format     = 0u;
    pd.sample_count     = 1u;
    pd.blend_enable     = 0u;
    pd.color_write_mask = 0xFu;
    snprintf(pd.vs_entry, sizeof(pd.vs_entry), "pfx_mblur_vs");
    snprintf(pd.fs_entry, sizeof(pd.fs_entry), "pfx_mblur_gather_fs");

    bs_pso_id pid = pfx->sh_vt->submit_pso(pfx->shader, &pd, pfx->lib_lane2, pfx->lib_lane2,
                                           NULL, 0u, NULL, 0u);
    if (!BS_PSO_ID_IS_VALID(pid)) {
        bs_nibbler_fault(pfx->nibbler, "core.polish", BS_NIB_LEVEL_ERROR, "pfx_core_fail", __func__,
                         mtl_fmt, idx, BS_NIB_FMT_U32, "step", 5u);
        return BS_CORE_ERR_DEVICE;
    }
    pfx->sh_vt->flush_compiles(pfx->shader);
    int was_valid = BS_PSO_ID_IS_VALID(pfx->mb_rpso[idx].rpso_id);
    if (was_valid) {
        pfx->sh_vt->destroy_pso(pfx->shader, pfx->mb_rpso[idx].rpso_id,
                                core_polish_pfx_next_retire_serial(pfx));
    }
    pfx->mb_rpso[idx].mtl_fmt = mtl_fmt;
    pfx->mb_rpso[idx].rpso_id = pid;
    if (!was_valid) pfx->stats.cached_psos++;
    *out_rpso = pid;
    return BS_CORE_OK;
}

static int pfx_ensure_mb_takeover_textures(core_polish_pfx_t *pfx,
                                           uint32_t tcols, uint32_t trows,
                                           int need_out, uint32_t w, uint32_t h, uint32_t out_fmt) {
    uint32_t want_w   = need_out ? w : 0u;
    uint32_t want_h   = need_out ? h : 0u;
    uint32_t want_fmt = need_out ? out_fmt : 0u;
    if (pfx->mb_tk_heap_gen != 0u && pfx->mb_tk_heap_gen == pfx->heap_gen &&
        pfx->mb_tk_tcols == tcols && pfx->mb_tk_trows == trows &&
        (!need_out || (pfx->mb_tk_out_w == want_w && pfx->mb_tk_out_h == want_h &&
                       pfx->mb_tk_out_fmt == want_fmt))) {
        return BS_CORE_OK;
    }
    pfx_tex_group_t grp;
    (void)bs_mem_zero(NULL, &grp, sizeof(grp));
    int rc = core_polish_pfx_tex_group_add(pfx, &grp, &pfx->mb_tk_tile,
                                           tcols, trows, BS_CORE_FMT_RGBA8_UNORM, 0u, 1u);
    if (rc != BS_CORE_OK) return rc;
    rc = core_polish_pfx_tex_group_add(pfx, &grp, &pfx->mb_tk_nmax,
                                       tcols, trows, BS_CORE_FMT_RGBA8_UNORM, 0u, 2u);
    if (rc != BS_CORE_OK) return rc;
    if (need_out) {
        rc = core_polish_pfx_tex_group_add(pfx, &grp, &pfx->mb_tk_out,
                                           w, h, out_fmt, 1u, 2u);
        if (rc != BS_CORE_OK) return rc;
    }
    rc = core_polish_pfx_place_heap_group(pfx, &grp, NULL);
    if (rc != BS_CORE_OK) return rc;

    pfx->mb_tk_heap_gen = pfx->heap_gen;
    pfx->mb_tk_tcols    = tcols;
    pfx->mb_tk_trows    = trows;
    pfx->mb_tk_out_w    = want_w;
    pfx->mb_tk_out_h    = want_h;
    pfx->mb_tk_out_fmt  = want_fmt;
    return BS_CORE_OK;
}

static void pfx_emit_disp_barrier(const core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc) {
    pfx->cmd_vt->enc_intrapass_barrier(enc, BS_CORE_STAGE_DISPATCH_BIT,
                                       BS_CORE_STAGE_DISPATCH_BIT, BS_CORE_VIS_OPT_DEVICE);
}

static void pfx_tk_bloom_spd_down(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                  bs_tex_id src_id, const bs_polish_pfx_pyramid_desc_t *pyr,
                                  uint32_t mips) {
    struct {
        uint32_t src_w, src_h, mip_count, pad0;
        uint32_t mw[4];
        uint32_t mh[4];
        uint32_t mw4, mh4, mw5, mh5;
    } dp;
    (void)bs_mem_zero(NULL, &dp, sizeof(dp));
    dp.src_w     = pyr->src_width;
    dp.src_h     = pyr->src_height;
    dp.mip_count = mips;
    for (uint32_t k = 0u; k < 4u; k++) {
        dp.mw[k] = pfx->pyr_mw[1u + k];
        dp.mh[k] = pfx->pyr_mh[1u + k];
    }
    dp.mw4 = pfx->pyr_mw[5];
    dp.mh4 = pfx->pyr_mh[5];

    core_polish_pfx_set_tex_arg(pfx, enc, 0u, src_id);
    for (uint32_t k = 0u; k < 5u; k++) {
        core_polish_pfx_set_tex_arg(pfx, enc, 1u + k, pfx->pyr_mip[1u + k]);
    }
    pfx->cmd_vt->enc_set_inline_bytes(enc, 0u, &dp, (uint32_t)sizeof(dp));
    core_polish_pfx_dispatch(pfx, enc, pfx->cpso_pyr_down,
                             (pfx->pyr_mw[1] + 15u) / 16u, (pfx->pyr_mh[1] + 15u) / 16u,
                             16u, 16u);
    pfx->stats.lane2_dispatches++;
}

typedef struct pfx_pyr_blur_uniforms {
    uint32_t dst_w, dst_h, tap_count, has_accum;
    float    src_inv_w, src_inv_h, step_x, step_y;
    float    uv_min_x, uv_min_y, uv_max_x, uv_max_y;
    float    acc_inv_w, acc_inv_h, scale, pad0;
    float    weights[16];
    float    offsets[16];
} pfx_pyr_blur_uniforms_t;

static void pfx_tk_bloom_sep_blur_mip(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                      bs_tex_id src_id, const bs_polish_pfx_pyramid_desc_t *pyr,
                                      pfx_pyr_blur_uniforms_t *bp, uint32_t m, uint32_t mips) {
    uint32_t mw = pfx->pyr_mw[m];
    uint32_t mh = pfx->pyr_mh[m];
    bs_tex_id cur_id = (m == 0u) ? src_id : pfx->pyr_mip[m];
    bs_tex_id out_id = pfx->pyr_mip[m];
    bs_tex_id acc_id = (m + 1u < mips) ? pfx->pyr_mip[m + 1u] : out_id;

    pfx_emit_disp_barrier(pfx, enc);
    bp->dst_w     = mw;
    bp->dst_h     = mh;
    bp->has_accum = 0u;
    bp->src_inv_w = 1.0f / (float)mw;
    bp->src_inv_h = 1.0f / (float)mh;
    bp->step_x    = 1.0f;
    bp->step_y    = 0.0f;
    bp->uv_min_x  = 0.5f * bp->src_inv_w;
    bp->uv_min_y  = 0.5f * bp->src_inv_h;
    bp->uv_max_x  = 1.0f - 0.5f * bp->src_inv_w;
    bp->uv_max_y  = 1.0f - 0.5f * bp->src_inv_h;
    bp->acc_inv_w = bp->src_inv_w;
    bp->acc_inv_h = bp->src_inv_h;
    bp->scale     = (pyr->scale_h[m] > 0.0f) ? pyr->scale_h[m] : 1.0f;

    core_polish_pfx_set_tex_arg(pfx, enc, 0u, cur_id);
    core_polish_pfx_set_tex_arg(pfx, enc, 1u, acc_id);
    core_polish_pfx_set_tex_arg(pfx, enc, 2u, pfx->pyr_htmp);
    pfx->cmd_vt->enc_set_inline_bytes(enc, 0u, bp, (uint32_t)sizeof(*bp));
    core_polish_pfx_dispatch(pfx, enc, pfx->cpso_pyr_blur,
                             (mw + 7u) / 8u, (mh + 7u) / 8u, 8u, 8u);
    pfx->stats.lane2_dispatches++;

    pfx_emit_disp_barrier(pfx, enc);
    bp->has_accum = (m + 1u < mips) ? 1u : 0u;
    bp->src_inv_w = 1.0f / (float)pyr->src_width;
    bp->src_inv_h = 1.0f / (float)pyr->src_height;
    bp->step_x    = 0.0f;
    bp->step_y    = 1.0f;
    bp->uv_min_x  = 0.5f * bp->src_inv_w;
    bp->uv_min_y  = 0.5f * bp->src_inv_h;
    bp->uv_max_x  = ((float)mw - 0.5f) * bp->src_inv_w;
    bp->uv_max_y  = ((float)mh - 0.5f) * bp->src_inv_h;
    bp->acc_inv_w = 1.0f / (float)mw;
    bp->acc_inv_h = 1.0f / (float)mh;
    bp->scale     = (pyr->scale_v[m] > 0.0f) ? pyr->scale_v[m] : 1.0f;

    core_polish_pfx_set_tex_arg(pfx, enc, 0u, pfx->pyr_htmp);
    core_polish_pfx_set_tex_arg(pfx, enc, 1u, acc_id);
    core_polish_pfx_set_tex_arg(pfx, enc, 2u, out_id);
    pfx->cmd_vt->enc_set_inline_bytes(enc, 0u, bp, (uint32_t)sizeof(*bp));
    core_polish_pfx_dispatch(pfx, enc, pfx->cpso_pyr_blur,
                             (mw + 7u) / 8u, (mh + 7u) / 8u, 8u, 8u);
    pfx->stats.lane2_dispatches++;
}

static int pfx_takeover_bloom(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                              const bs_polish_takeover_ids_t *ids,
                              const bs_polish_pfx_pyramid_desc_t *pyr) {
    if (!BS_TEX_ID_IS_VALID(ids->src_id) || !BS_TEX_ID_IS_VALID(ids->dst_id) ||
        pyr->src_width == 0u || pyr->src_height == 0u ||
        pyr->dst_width == 0u || pyr->dst_height == 0u ||
        pyr->dst_width > pyr->src_width || pyr->dst_height > pyr->src_height ||
        pyr->mtl_fmt == 0u) {
        return BS_CORE_ERR_INVALID;
    }
    uint32_t mips = pyr->mip_count;
    if (mips < 2u) mips = 2u;
    if (mips > BS_POLISH_PFX_PYR_MAX_MIPS) mips = BS_POLISH_PFX_PYR_MAX_MIPS;
    uint32_t taps = pyr->tap_count;
    if (taps == 0u || taps > BS_POLISH_PFX_PYR_MAX_TAPS) return BS_CORE_ERR_INVALID;

    int rc = pfx_ensure_pyr_psos(pfx);
    if (rc != BS_CORE_OK) return rc;
    rc = pfx_ensure_pyr_bloom_textures(pfx, pyr->src_width, pyr->src_height, pyr->mtl_fmt, mips);
    if (rc != BS_CORE_OK) return rc;
    core_polish_pfx_switch_heap_owner(pfx, enc, 2u);
    core_polish_pfx_set_smp_arg(pfx, enc, 0u, pfx->smp_linear);

    pfx_tk_bloom_spd_down(pfx, enc, ids->src_id, pyr, mips);

    pfx_pyr_blur_uniforms_t bp;
    (void)bs_mem_zero(NULL, &bp, sizeof(bp));
    bp.tap_count = taps;
    (void)bs_mem_copy(NULL, bp.weights, sizeof(bp.weights), pyr->weights, taps * sizeof(float));
    (void)bs_mem_copy(NULL, bp.offsets, sizeof(bp.offsets), pyr->offsets, taps * sizeof(float));
    for (int m = (int)mips - 1; m >= 0; m--) {
        pfx_tk_bloom_sep_blur_mip(pfx, enc, ids->src_id, pyr, &bp, (uint32_t)m, mips);
    }
    core_polish_pfx_blit_tex2d(pfx, enc, pfx->pyr_mip[0], ids->dst_id,
                               pyr->dst_width, pyr->dst_height);
    pfx->stats.auto_bloom_pyramids++;
    return BS_CORE_OK;
}

static int pfx_takeover_reduce(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                               const bs_polish_takeover_ids_t *ids,
                               const bs_polish_pfx_pyramid_desc_t *pyr) {
    if (!BS_TEX_ID_IS_VALID(ids->src_id) || !BS_TEX_ID_IS_VALID(ids->dst_id) ||
        pyr->src_width == 0u || pyr->src_height == 0u ||
        pyr->dst_width == 0u || pyr->dst_height == 0u ||
        pyr->dst_width > pyr->src_width || pyr->dst_height > pyr->src_height ||
        pyr->mtl_fmt == 0u) {
        return BS_CORE_ERR_INVALID;
    }
    int rc = pfx_ensure_pyr_psos(pfx);
    if (rc != BS_CORE_OK) return rc;
    rc = pfx_ensure_pyr_reduce_tex(pfx, pyr->dst_width, pyr->dst_height, pyr->mtl_fmt);
    if (rc != BS_CORE_OK) return rc;
    core_polish_pfx_switch_heap_owner(pfx, enc, 3u);

    struct { uint32_t src_w, src_h, dst_w, dst_h; } rp = {
        pyr->src_width, pyr->src_height, pyr->dst_width, pyr->dst_height
    };
    core_polish_pfx_set_tex_arg(pfx, enc, 0u, ids->src_id);
    core_polish_pfx_set_tex_arg(pfx, enc, 1u, pfx->pyr_reduce);
    pfx->cmd_vt->enc_set_inline_bytes(enc, 0u, &rp, (uint32_t)sizeof(rp));
    core_polish_pfx_dispatch(pfx, enc, pfx->cpso_pyr_reduce,
                             pyr->dst_width, pyr->dst_height, 16u, 16u);
    pfx->stats.lane2_dispatches++;

    core_polish_pfx_blit_tex2d(pfx, enc, pfx->pyr_reduce, ids->dst_id,
                               pyr->dst_width, pyr->dst_height);
    pfx->stats.auto_reduce_pyramids++;
    return BS_CORE_OK;
}

static void pfx_tk_mblur_tile_nmax(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                   bs_tex_id encode_id, const bs_polish_pfx_mblur_takeover_desc_t *mb,
                                   const pfx_mblur_uniforms_t *mp) {
    core_polish_pfx_set_tex_arg(pfx, enc, 0u, encode_id);
    core_polish_pfx_set_tex_arg(pfx, enc, 1u, pfx->mb_tk_tile);
    pfx->cmd_vt->enc_set_inline_bytes(enc, 0u, mp, (uint32_t)sizeof(*mp));
    core_polish_pfx_dispatch(pfx, enc, pfx->cpso_mb_tilemax,
                             mb->tile_cols, mb->tile_rows, 16u, 16u);
    pfx->stats.lane2_dispatches++;

    pfx_emit_disp_barrier(pfx, enc);
    core_polish_pfx_set_tex_arg(pfx, enc, 0u, pfx->mb_tk_tile);
    core_polish_pfx_set_tex_arg(pfx, enc, 1u, pfx->mb_tk_nmax);
    pfx->cmd_vt->enc_set_inline_bytes(enc, 0u, mp, (uint32_t)sizeof(*mp));
    core_polish_pfx_dispatch(pfx, enc, pfx->cpso_mb_nmax,
                             (mb->tile_cols + 7u) / 8u, (mb->tile_rows + 7u) / 8u, 8u, 8u);
    pfx->stats.lane2_dispatches++;
}

static int pfx_tk_mblur_gather_render(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                      const bs_polish_takeover_ids_t *ids,
                                      const bs_polish_pfx_mblur_takeover_desc_t *mb,
                                      const pfx_mblur_uniforms_t *mp) {
    bs_pso_id rpso = { 0ull };
    int rc = pfx_ensure_mb_gather_rpso(pfx, mb->dst_mtl_fmt, &rpso);
    if (rc != BS_CORE_OK) return rc;

    bs_core_stage_barrier_t sb = { BS_CORE_STAGE_DISPATCH_BIT, BS_CORE_STAGE_FRAGMENT_BIT };
    pfx->cmd_vt->enc_stage_barrier(enc, &sb);

    bs_core_pass_desc_t rpd;
    bs_core_cmd_pass_ids_t pids;
    (void)bs_mem_zero(NULL, &rpd, sizeof(rpd));
    (void)bs_mem_zero(NULL, &pids, sizeof(pids));
    rpd.color_tex_slot   = (uint32_t)(ids->dst_id.raw & 0xFFFFFFFFull);
    rpd.color_tex_gen    = (uint32_t)(ids->dst_id.raw >> 32);
    rpd.load_action      = BS_CORE_LOAD_DONT_CARE | BS_CORE_LOAD_NO_AUTO_BARRIER;
    rpd.store_action     = BS_CORE_STORE_STORE;
    pids.color_requested = 1u;
    pids.color_id        = ids->dst_id;
    pfx->cmd_vt->enc_begin_pass(enc, &rpd, NULL, &pids);

    bs_core_cmd_set_pso_ids_t sp;
    (void)bs_mem_zero(NULL, &sp, sizeof(sp));
    sp.pso_id    = rpso;
    sp.diag_slot = (uint32_t)(rpso.raw & 0xFFFFFFFFull);
    sp.diag_gen  = (uint32_t)(rpso.raw >> 32);
    pfx->cmd_vt->enc_set_pso(enc, &sp);

    bs_core_viewport_scissor_t vs;
    (void)bs_mem_zero(NULL, &vs, sizeof(vs));
    vs.vp_w = (float)mb->width; vs.vp_h = (float)mb->height; vs.vp_zfar = 1.0f;
    vs.sc_w = mb->width;        vs.sc_h = mb->height;        vs.cull_mode = 0u;
    pfx->cmd_vt->enc_set_viewport_scissor(enc, &vs);

    core_polish_pfx_set_tex_arg(pfx, enc, 0u, ids->src_id);
    core_polish_pfx_set_tex_arg(pfx, enc, 1u, ids->encode_id);
    core_polish_pfx_set_tex_arg(pfx, enc, 2u, pfx->mb_tk_nmax);
    core_polish_pfx_set_smp_arg(pfx, enc, 0u, pfx->smp_linear);
    pfx->cmd_vt->enc_set_inline_bytes(enc, 0u, mp, (uint32_t)sizeof(*mp));

    bs_core_draw_t dr;
    (void)bs_mem_zero(NULL, &dr, sizeof(dr));
    dr.prim_type = BS_CORE_PRIM_TRIANGLE; dr.vertex_count = 3u; dr.instance_count = 1u;
    pfx->cmd_vt->enc_draw(enc, &dr);
    pfx->cmd_vt->enc_end_pass(enc);
    return BS_CORE_OK;
}

static void pfx_tk_mblur_gather_compute(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                        const bs_polish_takeover_ids_t *ids,
                                        const bs_polish_pfx_mblur_takeover_desc_t *mb,
                                        const pfx_mblur_uniforms_t *mp) {
    pfx_emit_disp_barrier(pfx, enc);
    core_polish_pfx_set_tex_arg(pfx, enc, 0u, ids->src_id);
    core_polish_pfx_set_tex_arg(pfx, enc, 1u, pfx->mb_tk_out);
    core_polish_pfx_set_tex_arg(pfx, enc, 2u, pfx->mb_tk_nmax);
    core_polish_pfx_set_tex_arg(pfx, enc, 3u, ids->encode_id);
    core_polish_pfx_set_tex_arg(pfx, enc, 4u, ids->encode_id);
    core_polish_pfx_set_smp_arg(pfx, enc, 0u, pfx->smp_linear);
    pfx->cmd_vt->enc_set_inline_bytes(enc, 0u, mp, (uint32_t)sizeof(*mp));
    core_polish_pfx_dispatch(pfx, enc, pfx->cpso_mb_gather,
                             (mb->width + 15u) / 16u, (mb->height + 15u) / 16u, 16u, 16u);
    pfx->stats.lane2_dispatches++;
    core_polish_pfx_blit_tex2d(pfx, enc, pfx->mb_tk_out, ids->dst_id, mb->width, mb->height);
}

static int pfx_takeover_mblur(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                              const bs_polish_takeover_ids_t *ids,
                              const bs_polish_pfx_mblur_takeover_desc_t *mb) {
    if (!BS_TEX_ID_IS_VALID(ids->src_id) || !BS_TEX_ID_IS_VALID(ids->encode_id) ||
        !BS_TEX_ID_IS_VALID(ids->dst_id) || mb->width == 0u || mb->height == 0u ||
        mb->tile_cols == 0u || mb->tile_rows == 0u || mb->dst_mtl_fmt == 0u) {
        return BS_CORE_ERR_INVALID;
    }
    int in_place = (ids->src_id.raw == ids->dst_id.raw) ? 1 : 0;
    int rc = core_polish_pfx_ensure_lane2_psos(pfx);
    if (rc != BS_CORE_OK) return rc;
    rc = pfx_ensure_mb_takeover_textures(pfx, mb->tile_cols, mb->tile_rows,
                                         in_place, mb->width, mb->height, mb->dst_mtl_fmt);
    if (rc != BS_CORE_OK) return rc;
    core_polish_pfx_switch_heap_owner(pfx, enc, 4u);

    float    half_bias  = (mb->half_bias > 0.0f) ? mb->half_bias : 0.4980392158f;
    float    spd_scale  = (mb->speed_scale > 0.0f) ? mb->speed_scale : 0.03125f;
    uint32_t pairs      = (mb->pair_count >= 2u && mb->pair_count <= 16u) ? mb->pair_count : 6u;
    float    step_scale = (mb->step_scale > 0.0f) ? mb->step_scale : (1.0f / (float)(2u * pairs + 2u));
    float    uv_max_x   = (mb->uv_max_x > mb->uv_min_x) ? mb->uv_max_x : 1.0f;
    float    uv_max_y   = (mb->uv_max_y > mb->uv_min_y) ? mb->uv_max_y : 1.0f;

    pfx_mblur_uniforms_t mp = {
        mb->width, mb->height, mb->tile_cols, mb->tile_rows,
        1.0f, 1.0f, 0.01f, 1.0f, 1.0f, 0.0f,
        pairs, 1u, half_bias, spd_scale, step_scale, 0.0f,
        mb->uv_min_x, mb->uv_min_y, uv_max_x, uv_max_y
    };
    pfx_tk_mblur_tile_nmax(pfx, enc, ids->encode_id, mb, &mp);
    if (!in_place) {
        rc = pfx_tk_mblur_gather_render(pfx, enc, ids, mb, &mp);
        if (rc != BS_CORE_OK) return rc;
    } else {
        pfx_tk_mblur_gather_compute(pfx, enc, ids, mb, &mp);
    }
    pfx->stats.auto_mblur_runs++;
    return BS_CORE_OK;
}

int core_polish_pfx_execute_takeover(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                     const bs_polish_takeover_ids_t *tex_ids,
                                     const bs_polish_pfx_takeover_desc_t *desc) {
    if (!pfx || !enc || !tex_ids || !desc) {
        bs_nibbler_fault(pfx ? pfx->nibbler : NULL, "core.polish", BS_NIB_LEVEL_WARN,
                         "pfx_invalid_arg", __func__, desc ? desc->kind : 0u, 0u,
                         BS_NIB_FMT_U32, "code", 1u);
        return BS_CORE_ERR_INVALID;
    }
    uint64_t t0 = bs_nibbler_station_begin(pfx->nibbler);
    bs_lock_lock(&pfx->lock);
    int rc = core_polish_pfx_ensure_linear_sampler(pfx);
    if (rc == BS_CORE_OK) {
        switch (desc->kind) {
            case BS_POLISH_PFX_TAKEOVER_BLOOM_BLUR:
                rc = pfx_takeover_bloom(pfx, enc, tex_ids, &desc->u.pyr);
                break;
            case BS_POLISH_PFX_TAKEOVER_REDUCE:
                rc = pfx_takeover_reduce(pfx, enc, tex_ids, &desc->u.pyr);
                break;
            case BS_POLISH_PFX_TAKEOVER_MBLUR:
                rc = pfx_takeover_mblur(pfx, enc, tex_ids, &desc->u.mblur);
                break;
            default:
                rc = BS_CORE_ERR_INVALID;
                break;
        }
    }
    bs_lock_unlock(&pfx->lock);
    if (rc == BS_CORE_ERR_INVALID) {
        bs_nibbler_fault(pfx->nibbler, "core.polish", BS_NIB_LEVEL_WARN, "pfx_invalid_arg",
                         __func__, desc->kind, 0u, BS_NIB_FMT_I32, "rc", (uint32_t)rc);
    }
    bs_nibbler_station_end(pfx->nibbler, "core.polish", "postfx_exec", 3000u, t0,
                           desc->kind, 0u, __func__);
    return rc;
}
