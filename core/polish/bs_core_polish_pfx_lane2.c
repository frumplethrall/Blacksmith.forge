/*
 * Blacksmith/core/polish/bs_core_polish_pfx_lane2.c
 * Layer 1b (Core Lane 5): Pure-C23 Lane 2 multi-scale pyramids (SPD Bloom,
 * SMAA 1x Edge/Blend, Motion Blur TileMax/NeighborMax/Gather) over Option A handles.
 *
 * ZERO ObjC, ZERO Metal headers, ZERO bs_core_t, ZERO F-OS symbols, ZERO raw libc mem.
 */
#include "bs_core_polish_pfx_internal.h"

int core_polish_pfx_ensure_lane2_psos(core_polish_pfx_t *pfx) {
    if (BS_LIB_ID_IS_VALID(pfx->lib_lane2)) return BS_CORE_OK;
    pfx_compute_pso_spec_t specs[7] = {
        { 16u, 16u, "pfx_bloom_spd_down",    &pfx->cpso_bloom_spd  },
        {  8u,  8u, "pfx_bloom_tent_up",     &pfx->cpso_bloom_up   },
        {  8u,  8u, "pfx_smaa_edge",         &pfx->cpso_smaa_edge  },
        {  8u,  8u, "pfx_smaa_blend",        &pfx->cpso_smaa_blend },
        { 16u, 16u, "pfx_mblur_tilemax",     &pfx->cpso_mb_tilemax },
        {  8u,  8u, "pfx_mblur_neighbormax", &pfx->cpso_mb_nmax    },
        { 16u, 16u, "pfx_mblur_gather",      &pfx->cpso_mb_gather  }
    };
    return core_polish_pfx_install_compute_batch(pfx, core_polish_pfx_lane2_air_bytes(),
                                                 core_polish_pfx_lane2_air_len(),
                                                 &pfx->lib_lane2, specs, 7u);
}

static void pfx_destroy_disabled_lane2_textures(core_polish_pfx_t *pfx, uint32_t want_mask) {
    uint64_t retire = core_polish_pfx_next_retire_serial(pfx);
    if ((want_mask & 1u) == 0u) {
        core_polish_pfx_destroy_tex_list(pfx, pfx->l2_bloom, PFX_BLOOM_MAX_MIPS, retire);
    }
    if ((want_mask & 2u) == 0u) {
        bs_tex_id smaa_ids[2] = { pfx->l2_smaa_edge, pfx->l2_smaa_weight };
        core_polish_pfx_destroy_tex_list(pfx, smaa_ids, 2u, retire);
        pfx->l2_smaa_edge.raw   = 0ull;
        pfx->l2_smaa_weight.raw = 0ull;
    }
    if ((want_mask & 4u) == 0u) {
        bs_tex_id mb_ids[2] = { pfx->l2_mb_tilemax, pfx->l2_mb_nmax };
        core_polish_pfx_destroy_tex_list(pfx, mb_ids, 2u, retire);
        pfx->l2_mb_tilemax.raw = 0ull;
        pfx->l2_mb_nmax.raw    = 0ull;
    }
    if ((want_mask & 8u) == 0u && BS_TEX_ID_IS_VALID(pfx->l2_mb_gather)) {
        core_polish_pfx_destroy_tex_list(pfx, &pfx->l2_mb_gather, 1u, retire);
    }
}

int core_polish_pfx_ensure_lane2_textures(core_polish_pfx_t *pfx, uint32_t width, uint32_t height,
                                          const bs_polish_pfx_exec_plan_t *plan) {
    uint32_t want_mask = 0u;
    if (plan->active_stage_mask & (1u << BS_POLISH_PFX_STAGE_BLOOM)) want_mask |= 1u;
    if (plan->active_stage_mask & (1u << BS_POLISH_PFX_STAGE_SMAA))  want_mask |= 2u;
    if (plan->active_stage_mask & (1u << BS_POLISH_PFX_STAGE_MBLUR)) want_mask |= 4u;
    if (plan->mblur_in_lane2)                                        want_mask |= 8u;

    if (pfx->l2_heap_gen != 0u && pfx->l2_heap_gen == pfx->heap_gen &&
        pfx->l2_w == width && pfx->l2_h == height && pfx->l2_mask == want_mask) {
        return BS_CORE_OK;
    }

    pfx_destroy_disabled_lane2_textures(pfx, want_mask);
    if (want_mask == 0u) {
        pfx->l2_w = width; pfx->l2_h = height; pfx->l2_mask = 0u;
        pfx->l2_heap_gen = pfx->heap_gen; pfx->l2_mb_gather_aliased = 0u;
        return BS_CORE_OK;
    }

    pfx_tex_group_t grp;
    (void)bs_mem_zero(NULL, &grp, sizeof(grp));
    int rc = BS_CORE_OK;

    if (want_mask & 1u) {
        uint32_t mw = width, mh = height;
        for (uint32_t m = 0u; m < PFX_BLOOM_MAX_MIPS; m++) {
            mw = (mw > 1u) ? (mw / 2u) : 1u;
            mh = (mh > 1u) ? (mh / 2u) : 1u;
            pfx->bloom_w[m] = mw;
            pfx->bloom_h[m] = mh;
            rc = core_polish_pfx_tex_group_add(pfx, &grp, &pfx->l2_bloom[m],
                                               mw, mh, 115u /* RGBA16Float */,
                                               0u, (m == 0u) ? 5u : 1u);
            if (rc != BS_CORE_OK) return rc;
        }
    }
    if (want_mask & 2u) {
        rc = core_polish_pfx_tex_group_add(pfx, &grp, &pfx->l2_smaa_edge,
                                           width, height, BS_CORE_FMT_RGBA8_UNORM, 0u, 1u);
        if (rc != BS_CORE_OK) return rc;
        rc = core_polish_pfx_tex_group_add(pfx, &grp, &pfx->l2_smaa_weight,
                                           width, height, BS_CORE_FMT_RGBA8_UNORM, 0u, 5u);
        if (rc != BS_CORE_OK) return rc;
    }

    uint32_t mb_gather_idx = BS_POLISH_PFX_MAX_HEAP_REQS;
    if (want_mask & 4u) {
        pfx->mb_tiles_w = (width  + 15u) / 16u;
        pfx->mb_tiles_h = (height + 15u) / 16u;
        rc = core_polish_pfx_tex_group_add(pfx, &grp, &pfx->l2_mb_tilemax,
                                           pfx->mb_tiles_w, pfx->mb_tiles_h, 115u, 0u, 1u);
        if (rc != BS_CORE_OK) return rc;
        rc = core_polish_pfx_tex_group_add(pfx, &grp, &pfx->l2_mb_nmax,
                                           pfx->mb_tiles_w, pfx->mb_tiles_h, 115u, 0u, 5u);
        if (rc != BS_CORE_OK) return rc;
    }
    if (want_mask & 8u) {
        mb_gather_idx = grp.count;
        rc = core_polish_pfx_tex_group_add(pfx, &grp, &pfx->l2_mb_gather,
                                           width, height, 115u, 2u, 5u);
        if (rc != BS_CORE_OK) return rc;
    }

    bs_polish_pfx_heap_plan_t hplan;
    rc = core_polish_pfx_place_heap_group(pfx, &grp, &hplan);
    if (rc != BS_CORE_OK) return rc;

    pfx->l2_w                 = width;
    pfx->l2_h                 = height;
    pfx->l2_mask              = want_mask;
    pfx->l2_heap_gen          = pfx->heap_gen;
    pfx->l2_mb_gather_aliased = (mb_gather_idx < grp.count &&
                                 (hplan.alias_barrier_mask & (1u << mb_gather_idx)) != 0u) ? 1u : 0u;
    return BS_CORE_OK;
}

void core_polish_pfx_dispatch_bloom_spd(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                        bs_tex_id src_id, const bs_polish_pfx_frame_desc_t *frame,
                                        const pfx_stage_slot_t *st_bloom, uint32_t mips) {
    struct {
        uint32_t src_w, src_h, in_space, mip_count;
        float    threshold, soft_knee, pad0, pad1;
        uint32_t mw[4];
        uint32_t mh[4];
        uint32_t mw4, mh4, pad2, pad3;
    } sp;
    (void)bs_mem_zero(NULL, &sp, sizeof(sp));
    sp.src_w     = frame->width;
    sp.src_h     = frame->height;
    sp.in_space  = frame->input_color_space;
    sp.mip_count = mips;
    sp.threshold = st_bloom->params.bloom.threshold;
    sp.soft_knee = (st_bloom->params.bloom.soft_knee > 0.0f) ? st_bloom->params.bloom.soft_knee : 0.5f;
    for (uint32_t m = 0u; m < 4u; m++) {
        sp.mw[m] = pfx->bloom_w[m];
        sp.mh[m] = pfx->bloom_h[m];
    }
    sp.mw4 = pfx->bloom_w[4];
    sp.mh4 = pfx->bloom_h[4];

    core_polish_pfx_set_tex_arg(pfx, enc, 0u, src_id);
    for (uint32_t m = 0u; m < PFX_BLOOM_MAX_MIPS; m++) {
        core_polish_pfx_set_tex_arg(pfx, enc, 1u + m, pfx->l2_bloom[m]);
    }
    pfx->cmd_vt->enc_set_inline_bytes(enc, 0u, &sp, (uint32_t)sizeof(sp));
    core_polish_pfx_dispatch(pfx, enc, pfx->cpso_bloom_spd,
                             (pfx->bloom_w[0] + 15u) / 16u, (pfx->bloom_h[0] + 15u) / 16u,
                             16u, 16u);
    pfx->stats.lane2_dispatches++;
}

void core_polish_pfx_dispatch_bloom_up(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                       const pfx_stage_slot_t *st_bloom, uint32_t mips) {
    core_polish_pfx_set_smp_arg(pfx, enc, 0u, pfx->smp_linear);
    float scatter = (st_bloom->params.bloom.scatter > 0.0f) ? st_bloom->params.bloom.scatter : 0.7f;

    for (uint32_t k = mips - 1u; k >= 1u; k--) {
        if (k < mips - 1u) {
            pfx->cmd_vt->enc_intrapass_barrier(enc, BS_CORE_STAGE_DISPATCH_BIT,
                                               BS_CORE_STAGE_DISPATCH_BIT, BS_CORE_VIS_OPT_DEVICE);
        }
        uint32_t dw = pfx->bloom_w[k - 1u];
        uint32_t dh = pfx->bloom_h[k - 1u];
        struct {
            uint32_t dst_w, dst_h, src_w, src_h;
            float    inv_dst_w, inv_dst_h, scatter, pad0;
        } up = {
            dw, dh, pfx->bloom_w[k], pfx->bloom_h[k],
            1.0f / (float)dw, 1.0f / (float)dh, scatter, 0.0f
        };
        core_polish_pfx_set_tex_arg(pfx, enc, 0u, pfx->l2_bloom[k]);
        core_polish_pfx_set_tex_arg(pfx, enc, 1u, pfx->l2_bloom[k - 1u]);
        pfx->cmd_vt->enc_set_inline_bytes(enc, 0u, &up, (uint32_t)sizeof(up));
        core_polish_pfx_dispatch(pfx, enc, pfx->cpso_bloom_up,
                                 (dw + 7u) / 8u, (dh + 7u) / 8u, 8u, 8u);
        pfx->stats.lane2_dispatches++;
    }
}

void core_polish_pfx_dispatch_smaa(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                   bs_tex_id src_id, const bs_polish_pfx_frame_desc_t *frame,
                                   const pfx_stage_slot_t *st_smaa, uint32_t is_blend) {
    struct {
        uint32_t width, height, in_space, max_steps;
        float    threshold, pad0, pad1, pad2;
    } sp = {
        frame->width, frame->height, frame->input_color_space,
        st_smaa->params.smaa.max_search_steps ? st_smaa->params.smaa.max_search_steps : 16u,
        (st_smaa->params.smaa.edge_threshold > 0.0f) ? st_smaa->params.smaa.edge_threshold : 0.10f,
        0.0f, 0.0f, 0.0f
    };
    core_polish_pfx_set_tex_arg(pfx, enc, 0u, is_blend ? pfx->l2_smaa_edge : src_id);
    core_polish_pfx_set_tex_arg(pfx, enc, 1u, is_blend ? pfx->l2_smaa_weight : pfx->l2_smaa_edge);
    pfx->cmd_vt->enc_set_inline_bytes(enc, 0u, &sp, (uint32_t)sizeof(sp));
    core_polish_pfx_dispatch(pfx, enc, is_blend ? pfx->cpso_smaa_blend : pfx->cpso_smaa_edge,
                             (frame->width + 7u) / 8u, (frame->height + 7u) / 8u, 8u, 8u);
    pfx->stats.lane2_dispatches++;
}

void core_polish_pfx_dispatch_mblur(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                    const bs_polish_pfx_ids_t *ids,
                                    const bs_polish_pfx_frame_desc_t *frame,
                                    const pfx_stage_slot_t *st_mb, uint32_t pass_kind) {
    pfx_mblur_uniforms_t mp = {
        frame->width, frame->height, pfx->mb_tiles_w, pfx->mb_tiles_h,
        (st_mb->params.mblur.shutter_scale > 0.0f) ? st_mb->params.mblur.shutter_scale : 0.5f,
        (st_mb->params.mblur.max_radius_px > 0.0f) ? st_mb->params.mblur.max_radius_px : 24.0f,
        (st_mb->params.mblur.depth_soft_z  > 0.0f) ? st_mb->params.mblur.depth_soft_z  : 0.01f,
        (frame->motion_scale_x != 0.0f) ? frame->motion_scale_x : 1.0f,
        (frame->motion_scale_y != 0.0f) ? frame->motion_scale_y : 1.0f,
        st_mb->params.mblur.depth_reversed ? 1.0f : 0.0f,
        st_mb->params.mblur.sample_count ? st_mb->params.mblur.sample_count : 9u,
        0u, 0.5f, 0.03125f, 0.07142857f, 0.0f,
        0.0f, 0.0f, 1.0f, 1.0f
    };
    pfx->cmd_vt->enc_set_inline_bytes(enc, 0u, &mp, (uint32_t)sizeof(mp));
    if (pass_kind == 0u) {
        core_polish_pfx_set_tex_arg(pfx, enc, 0u, ids->motion_id);
        core_polish_pfx_set_tex_arg(pfx, enc, 1u, pfx->l2_mb_tilemax);
        core_polish_pfx_dispatch(pfx, enc, pfx->cpso_mb_tilemax,
                                 pfx->mb_tiles_w, pfx->mb_tiles_h, 16u, 16u);
    } else if (pass_kind == 1u) {
        core_polish_pfx_set_tex_arg(pfx, enc, 0u, pfx->l2_mb_tilemax);
        core_polish_pfx_set_tex_arg(pfx, enc, 1u, pfx->l2_mb_nmax);
        core_polish_pfx_dispatch(pfx, enc, pfx->cpso_mb_nmax,
                                 (pfx->mb_tiles_w + 7u) / 8u, (pfx->mb_tiles_h + 7u) / 8u, 8u, 8u);
    } else {
        core_polish_pfx_set_tex_arg(pfx, enc, 0u, ids->src_color_id);
        core_polish_pfx_set_tex_arg(pfx, enc, 1u, pfx->l2_mb_gather);
        core_polish_pfx_set_tex_arg(pfx, enc, 2u, pfx->l2_mb_nmax);
        core_polish_pfx_set_tex_arg(pfx, enc, 3u, ids->depth_id);
        core_polish_pfx_set_tex_arg(pfx, enc, 4u, ids->motion_id);
        core_polish_pfx_set_smp_arg(pfx, enc, 0u, pfx->smp_linear);
        core_polish_pfx_dispatch(pfx, enc, pfx->cpso_mb_gather,
                                 (frame->width + 15u) / 16u, (frame->height + 15u) / 16u, 16u, 16u);
    }
    pfx->stats.lane2_dispatches++;
}
