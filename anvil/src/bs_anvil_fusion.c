/*
 * Blacksmith/anvil/src/bs_anvil_fusion.c
 * Spine Box: Anvil — Subset, Superset & Permutation TBDR Pass Fusion Planner.
 *
 * Pure C23 — strictly acyclic DAG (stream -> fusion -> anvil -> {policy, heap}),
 * ZERO Metal/ObjC/guest-API headers, ZERO mutable globals, ZERO switches > 6 cases.
 */
#include "bs_anvil_internal.h"

typedef struct anvil_col_att {
    bs_tex_id tex_id;
    bs_tex_id resolve_id;
    uint32_t  level;
    uint32_t  slice;
    uint32_t  resolve_mip_slice;
    uint16_t  fmt;
    uint8_t   load_op;
    uint8_t   store_op;
    uint8_t   is_drawable;
    uint8_t   active;
} anvil_col_att_t;

typedef struct anvil_norm_pass {
    anvil_col_att_t col[BS_ABI_MAX_COLOR_ATTS];
    uint8_t         active_mask;
    uint8_t         has_any_id;
    uint8_t         color_hi;
    uint8_t         ds_omit;
    uint8_t         d_load;
    uint8_t         d_store;
    uint8_t         s_valid;
    uint8_t         s_load;
    uint8_t         s_store;
    bs_tex_id       depth_id;
    uint32_t        depth_lvl_slc;
    uint32_t        tg_mem;
} anvil_norm_pass_t;

static int anvil_fuse_reject(bs_anvil_fusion_plan_t *out, uint8_t rej) {
    out->kind   = BS_ANVIL_FUSE_NONE;
    out->reject = rej;
    return BS_ANVIL_FUSE_NONE;
}

static uint8_t anvil_stencil_store(const bs_core_pass_desc_t *d) {
    return (uint8_t)((d->depth_store_action & BS_CORE_DS_LOAD_STENCIL_VALID)
                         ? ((d->depth_store_action >> 4) & 3u)
                         : (d->depth_store_action & 3u));
}

static int anvil_ext_non_coalescable(const bs_core_pass_ext_t *ext,
                                     const bs_anvil_pass_ids_t *ids) {
    if (BS_TEX_ID_IS_VALID(ids->depth_resolve_id) || BS_BUF_ID_IS_VALID(ids->vis_buf_id)) {
        return 1;
    }
    if (!ext) return 0;
    return (ext->sample_pos_count > 0u || ext->depth_resolve_tex_slot > 0u ||
            ext->visibility_buf_slot > 0u) ? 1 : 0;
}

static int anvil_ext_compatible(const bs_anvil_pass_spec_t *a, const bs_anvil_pass_spec_t *b) {
    if (anvil_ext_non_coalescable(a->ext, a->ids) || anvil_ext_non_coalescable(b->ext, b->ids)) {
        return 0;
    }
    uint64_t a_rm  = a->ids->rate_map_id.raw;
    uint64_t b_rm  = b->ids->rate_map_id.raw;
    uint32_t a_vt  = a->ext ? a->ext->visibility_type             : 0u;
    uint32_t b_vt  = b->ext ? b->ext->visibility_type             : 0u;
    uint32_t a_al  = a->ext ? a->ext->render_target_array_length  : 0u;
    uint32_t b_al  = b->ext ? b->ext->render_target_array_length  : 0u;
    uint32_t a_rw  = a->ext ? a->ext->render_target_width         : 0u;
    uint32_t b_rw  = b->ext ? b->ext->render_target_width         : 0u;
    uint32_t a_rh  = a->ext ? a->ext->render_target_height        : 0u;
    uint32_t b_rh  = b->ext ? b->ext->render_target_height        : 0u;
    uint32_t a_dsc = a->ext ? a->ext->default_raster_sample_count : 0u;
    uint32_t b_dsc = b->ext ? b->ext->default_raster_sample_count : 0u;
    uint32_t a_tw  = a->ext ? a->ext->tile_width                  : 0u;
    uint32_t b_tw  = b->ext ? b->ext->tile_width                  : 0u;
    uint32_t a_th  = a->ext ? a->ext->tile_height                 : 0u;
    uint32_t b_th  = b->ext ? b->ext->tile_height                 : 0u;
    uint32_t a_ib  = a->ext ? a->ext->imageblock_sample_length    : 0u;
    uint32_t b_ib  = b->ext ? b->ext->imageblock_sample_length    : 0u;
    return (a_rm == b_rm && a_vt == b_vt && a_al == b_al &&
            a_rw == b_rw && a_rh == b_rh && a_dsc == b_dsc &&
            a_tw == b_tw && a_th == b_th && a_ib == b_ib) ? 1 : 0;
}

static void anvil_extract_pass(const bs_anvil_pass_spec_t *sp, anvil_norm_pass_t *out) {
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    const bs_core_pass_desc_t *d = sp->desc;
    const bs_anvil_pass_ids_t *id = sp->ids;
    const bs_pass_sig_t *sg = sp->sig;

    out->depth_id      = id->depth_id;
    out->depth_lvl_slc = (d->flags >> 16) & 0xFFFFu;
    out->ds_omit       = (uint8_t)((d->depth_load_action >> 9) & 3u);
    out->d_load        = (uint8_t)(d->depth_load_action & 3u);
    out->d_store       = (uint8_t)(d->depth_store_action & 3u);
    out->s_valid       = (uint8_t)((d->depth_load_action & BS_CORE_DS_LOAD_STENCIL_VALID) ? 1u : 0u);
    out->s_load        = out->s_valid ? (uint8_t)((d->depth_load_action >> 4) & 3u) : out->d_load;
    out->s_store       = anvil_stencil_store(d);
    out->tg_mem        = sp->ext ? sp->ext->threadgroup_memory_length : 0u;

    int c0_id = (id->color_is_drawable != 0u || BS_TEX_ID_IS_VALID(id->color_id));
    if (c0_id) {
        anvil_col_att_t *c = &out->col[0];
        c->tex_id            = id->color_id;
        c->resolve_id        = id->resolve_id;
        c->level             = d->flags & 0xFu;
        c->slice             = (d->flags >> 4) & 0xFFFu;
        c->resolve_mip_slice = d->resolve_mip_slice;
        c->fmt               = sg->color_fmts[0];
        c->load_op           = (uint8_t)(d->load_action & 3u);
        c->store_op          = (uint8_t)(d->store_action & 3u);
        c->is_drawable       = id->color_is_drawable ? 1u : 0u;
        c->active            = 1u;
        out->active_mask    |= 1u;
        out->has_any_id      = 1u;
        out->color_hi        = 1u;
    }
    uint32_t ec = d->extra_color_count;
    if (ec > BS_ABI_MAX_COLOR_ATTS - 1u) ec = BS_ABI_MAX_COLOR_ATTS - 1u;
    for (uint32_t ei = 0u; ei < ec; ei++) {
        if (!BS_TEX_ID_IS_VALID(id->extra_ids[ei])) continue;
        anvil_col_att_t *c = &out->col[ei + 1u];
        c->tex_id            = id->extra_ids[ei];
        c->resolve_id        = id->extra_resolve_ids[ei];
        c->level             = d->extra_colors[ei].level;
        c->slice             = d->extra_colors[ei].slice;
        c->resolve_mip_slice = d->extra_colors[ei].resolve_mip_slice;
        c->fmt               = sg->color_fmts[ei + 1u];
        c->load_op           = (uint8_t)(d->extra_colors[ei].load_action & 3u);
        c->store_op          = (uint8_t)(d->extra_colors[ei].store_action & 3u);
        c->active            = 1u;
        out->active_mask    |= (uint8_t)(1u << (ei + 1u));
        out->has_any_id      = 1u;
        out->color_hi        = (uint8_t)(ei + 2u);
    }
}

static int anvil_store_compat(uint8_t a_store, uint8_t b_store, int live_enc) {
    if (b_store == BS_CORE_STORE_DONT_CARE || a_store == b_store) return 1;
    if (!live_enc && a_store == BS_CORE_STORE_DONT_CARE && b_store == BS_CORE_STORE_STORE) return 1;
    return 0;
}

static int anvil_depth_check(const bs_pass_sig_t *sa, const bs_pass_sig_t *sb,
                             const anvil_norm_pass_t *na, const anvil_norm_pass_t *nb,
                             int live_enc) {
    if (sa->sample_count != sb->sample_count || sa->no_rast != sb->no_rast ||
        sa->depth_fmt != sb->depth_fmt || sa->stencil_fmt != sb->stencil_fmt ||
        na->depth_id.raw != nb->depth_id.raw) {
        return BS_ANVIL_FUSE_REJ_SHAPE;
    }
    int has_ds = (BS_TEX_ID_IS_VALID(nb->depth_id) || sb->depth_fmt != 0u || sb->stencil_fmt != 0u);
    if (!has_ds) return BS_ANVIL_FUSE_REJ_NONE;
    if (na->depth_lvl_slc != nb->depth_lvl_slc || na->ds_omit != nb->ds_omit) {
        return BS_ANVIL_FUSE_REJ_SHAPE;
    }
    if (nb->d_load == BS_CORE_LOAD_CLEAR || (nb->s_valid && nb->s_load == BS_CORE_LOAD_CLEAR)) {
        return BS_ANVIL_FUSE_REJ_CLEAR;
    }
    if (!anvil_store_compat(na->d_store, nb->d_store, live_enc) ||
        !anvil_store_compat(na->s_store, nb->s_store, live_enc)) {
        return BS_ANVIL_FUSE_REJ_SHAPE;
    }
    return BS_ANVIL_FUSE_REJ_NONE;
}

static int anvil_col_same_target(const anvil_col_att_t *a, const anvil_col_att_t *b) {
    if (!a->active || !b->active) return 0;
    if (a->is_drawable != b->is_drawable) return 0;
    if (!a->is_drawable && a->tex_id.raw != b->tex_id.raw) return 0;
    if (a->level != b->level || a->slice != b->slice || a->fmt != b->fmt) return 0;
    if (a->resolve_id.raw != b->resolve_id.raw || a->resolve_mip_slice != b->resolve_mip_slice) {
        return 0;
    }
    return 1;
}

static int anvil_plan_sig_only(const bs_anvil_t *anvil, const bs_anvil_pass_spec_t *open_p,
                               const bs_anvil_pass_spec_t *next_p, uint32_t merged_tg,
                               bs_anvil_fusion_plan_t *out) {
    if ((next_p->desc->load_action & 3u) == BS_CORE_LOAD_CLEAR) {
        return anvil_fuse_reject(out, BS_ANVIL_FUSE_REJ_CLEAR);
    }
    if (!bs_anvil_pass_sig_can_fuse(open_p->sig, next_p->sig)) {
        return anvil_fuse_reject(out, BS_ANVIL_FUSE_REJ_SHAPE);
    }
    if (!bs_anvil_tile_budget_fits_for(anvil, next_p->sig, merged_tg, NULL)) {
        return anvil_fuse_reject(out, BS_ANVIL_FUSE_REJ_TILE_SRAM);
    }
    out->kind      = BS_ANVIL_FUSE_EXACT;
    out->union_sig = *next_p->sig;
    for (uint32_t i = 0u; i < BS_ABI_MAX_COLOR_ATTS; i++) {
        if (next_p->sig->color_fmts[i] != 0u) {
            out->logical_to_physical[i] = (uint8_t)i;
            out->map_count              = (uint8_t)(i + 1u);
            out->union_color_count      = (uint8_t)(i + 1u);
        }
    }
    return BS_ANVIL_FUSE_EXACT;
}

static int anvil_match_colors(const anvil_norm_pass_t *na, const anvil_norm_pass_t *nb,
                              const bs_pass_sig_t *sa, uint32_t fuse_flags,
                              bs_anvil_fusion_plan_t *out, int *out_all_id) {
    int live_enc    = (fuse_flags & BS_ANVIL_FUSE_LIVE_ENCODER) != 0u;
    int allow_union = ((fuse_flags & BS_ANVIL_FUSE_ALLOW_UNION) != 0u && !live_enc);
    uint8_t used_phys = na->active_mask;
    uint8_t matched_b = 0u;
    int all_id = 1;
    out->union_sig      = *sa;
    out->union_sig.hash = 0ull;
    out->union_color_count = na->color_hi;

    for (uint32_t l = 0u; l < BS_ABI_MAX_COLOR_ATTS; l++) {
        if (!nb->col[l].active) continue;
        int found = -1;
        for (uint32_t p = 0u; p < BS_ABI_MAX_COLOR_ATTS; p++) {
            if (anvil_col_same_target(&na->col[p], &nb->col[l])) {
                found = (int)p;
                break;
            }
        }
        if (found >= 0) {
            uint8_t pbit = (uint8_t)(1u << (uint32_t)found);
            if ((matched_b & pbit) != 0u) return BS_ANVIL_FUSE_REJ_SHAPE;
            if (nb->col[l].load_op == BS_CORE_LOAD_CLEAR) return BS_ANVIL_FUSE_REJ_CLEAR;
            if (!anvil_store_compat(na->col[found].store_op, nb->col[l].store_op, live_enc)) {
                return BS_ANVIL_FUSE_REJ_SHAPE;
            }
            matched_b |= pbit;
            out->logical_to_physical[l] = (uint8_t)found;
            if ((uint32_t)found != l) all_id = 0;
        } else {
            if (!allow_union || nb->col[l].fmt == 0u) return BS_ANVIL_FUSE_REJ_SHAPE;
            int free_p = -1;
            for (uint32_t p = 0u; p < BS_ABI_MAX_COLOR_ATTS; p++) {
                if ((used_phys & (uint8_t)(1u << p)) == 0u) {
                    free_p = (int)p;
                    break;
                }
            }
            if (free_p < 0) return BS_ANVIL_FUSE_REJ_ATT_CAP;
            used_phys |= (uint8_t)(1u << (uint32_t)free_p);
            out->add_mask |= (uint8_t)(1u << l);
            out->logical_to_physical[l] = (uint8_t)free_p;
            out->union_sig.color_fmts[free_p] = nb->col[l].fmt;
            if ((uint8_t)(free_p + 1) > out->union_color_count) {
                out->union_color_count = (uint8_t)(free_p + 1);
            }
            if ((uint32_t)free_p != l) all_id = 0;
        }
        out->map_count = (uint8_t)(l + 1u);
    }
    *out_all_id = all_id;
    return BS_ANVIL_FUSE_REJ_NONE;
}

int bs_anvil_plan_pass_fusion(const bs_anvil_t *anvil,
                              const bs_anvil_pass_spec_t *open_pass,
                              const bs_anvil_pass_spec_t *next_pass,
                              uint32_t fuse_flags,
                              bs_anvil_fusion_plan_t *out_plan) {
    if (!out_plan) return BS_ANVIL_FUSE_NONE;
    (void)bs_mem_zero(NULL, out_plan, sizeof(*out_plan));
    for (uint32_t i = 0u; i < BS_ABI_MAX_COLOR_ATTS; i++) {
        out_plan->logical_to_physical[i] = BS_ANVIL_ATT_UNUSED;
    }
    if (!open_pass || !next_pass || !open_pass->sig || !next_pass->sig ||
        !open_pass->sig->valid || !next_pass->sig->valid ||
        !open_pass->desc || !next_pass->desc || !open_pass->ids || !next_pass->ids) {
        return anvil_fuse_reject(out_plan, BS_ANVIL_FUSE_REJ_SHAPE);
    }
    if (!anvil_ext_compatible(open_pass, next_pass)) {
        return anvil_fuse_reject(out_plan, BS_ANVIL_FUSE_REJ_EXT);
    }
    anvil_norm_pass_t na, nb;
    anvil_extract_pass(open_pass, &na);
    anvil_extract_pass(next_pass, &nb);
    int live_enc = (fuse_flags & BS_ANVIL_FUSE_LIVE_ENCODER) != 0u;
    int ds_rej   = anvil_depth_check(open_pass->sig, next_pass->sig, &na, &nb, live_enc);
    if (ds_rej != BS_ANVIL_FUSE_REJ_NONE) {
        return anvil_fuse_reject(out_plan, (uint8_t)ds_rej);
    }
    uint32_t merged_tg = (nb.tg_mem > na.tg_mem) ? nb.tg_mem : na.tg_mem;
    if (!na.has_any_id && !nb.has_any_id) {
        return anvil_plan_sig_only(anvil, open_pass, next_pass, merged_tg, out_plan);
    }
    if (na.has_any_id != nb.has_any_id) {
        return anvil_fuse_reject(out_plan, BS_ANVIL_FUSE_REJ_SHAPE);
    }
    int all_id = 1;
    int crej = anvil_match_colors(&na, &nb, open_pass->sig, fuse_flags, out_plan, &all_id);
    if (crej != BS_ANVIL_FUSE_REJ_NONE) {
        return anvil_fuse_reject(out_plan, (uint8_t)crej);
    }
    if (!bs_anvil_tile_budget_fits_for(anvil, &out_plan->union_sig, merged_tg, NULL)) {
        return anvil_fuse_reject(out_plan, BS_ANVIL_FUSE_REJ_TILE_SRAM);
    }
    if (out_plan->add_mask != 0u) {
        out_plan->kind            = BS_ANVIL_FUSE_UNION;
        out_plan->needs_color_map = 1u;
        return BS_ANVIL_FUSE_UNION;
    }
    if (nb.active_mask == na.active_mask && all_id) {
        out_plan->kind            = BS_ANVIL_FUSE_EXACT;
        out_plan->needs_color_map = 0u;
        return BS_ANVIL_FUSE_EXACT;
    }
    if (live_enc && (!open_pass->ext || open_pass->ext->support_color_attachment_map == 0u)) {
        return anvil_fuse_reject(out_plan, BS_ANVIL_FUSE_REJ_EXT);
    }
    out_plan->kind            = BS_ANVIL_FUSE_SUBSET;
    out_plan->needs_color_map = 1u;
    return BS_ANVIL_FUSE_SUBSET;
}

static void anvil_copy_col_into_slot(bs_core_pass_desc_t *dst_d, bs_anvil_pass_ids_t *dst_ids,
                                     uint32_t phys_idx, const bs_core_pass_desc_t *src_d,
                                     const bs_anvil_pass_ids_t *src_ids, uint32_t log_idx) {
    bs_core_extra_color_att_t tmp;
    (void)bs_mem_zero(NULL, &tmp, sizeof(tmp));
    bs_tex_id tid, rid;
    uint8_t req = 0u, rreq = 0u, is_dr = 0u;
    if (log_idx == 0u) {
        tmp.tex_slot          = src_d->color_tex_slot;
        tmp.tex_gen           = src_d->color_tex_gen;
        tmp.load_action       = src_d->load_action & 3u;
        tmp.store_action      = src_d->store_action & 3u;
        tmp.level             = src_d->flags & 0xFu;
        tmp.slice             = (src_d->flags >> 4) & 0xFFFu;
        tmp.resolve_tex_slot  = src_d->resolve_tex_slot;
        tmp.resolve_tex_gen   = src_d->resolve_tex_gen;
        tmp.resolve_mip_slice = src_d->resolve_mip_slice;
        (void)bs_mem_copy(NULL, tmp.clear_rgba, sizeof(tmp.clear_rgba),
                          src_d->clear_rgba, sizeof(src_d->clear_rgba));
        tid = src_ids->color_id; rid = src_ids->resolve_id;
        req = src_ids->color_requested; rreq = src_ids->resolve_requested;
        is_dr = src_ids->color_is_drawable;
    } else {
        uint32_t se = log_idx - 1u;
        tmp  = src_d->extra_colors[se];
        tid  = src_ids->extra_ids[se];
        rid  = src_ids->extra_resolve_ids[se];
        req  = src_ids->extra_requested[se];
        rreq = src_ids->extra_resolve_requested[se];
    }
    if (phys_idx == 0u) {
        dst_d->color_tex_slot    = tmp.tex_slot;
        dst_d->color_tex_gen     = tmp.tex_gen;
        dst_d->load_action       = (dst_d->load_action & ~3u) | (tmp.load_action & 3u);
        dst_d->store_action      = tmp.store_action & 3u;
        dst_d->flags             = (dst_d->flags & ~0xFFFFu) | (tmp.level & 0xFu) | ((tmp.slice & 0xFFFu) << 4);
        dst_d->resolve_tex_slot  = tmp.resolve_tex_slot;
        dst_d->resolve_tex_gen   = tmp.resolve_tex_gen;
        dst_d->resolve_mip_slice = tmp.resolve_mip_slice;
        (void)bs_mem_copy(NULL, dst_d->clear_rgba, sizeof(dst_d->clear_rgba),
                          tmp.clear_rgba, sizeof(tmp.clear_rgba));
        dst_ids->color_id          = tid;
        dst_ids->resolve_id        = rid;
        dst_ids->color_is_drawable = is_dr;
        dst_ids->color_requested   = req;
        dst_ids->resolve_requested = rreq;
    } else {
        uint32_t de = phys_idx - 1u;
        dst_d->extra_colors[de]          = tmp;
        dst_ids->extra_ids[de]           = tid;
        dst_ids->extra_resolve_ids[de]   = rid;
        dst_ids->extra_requested[de]     = req;
        dst_ids->extra_resolve_requested[de] = rreq;
        if (dst_d->extra_color_count < phys_idx) dst_d->extra_color_count = phys_idx;
    }
}

static void anvil_upgrade_shared_stores(bs_core_pass_desc_t *io_desc,
                                        const bs_core_pass_desc_t *next_desc,
                                        const bs_anvil_fusion_plan_t *plan) {
    if ((io_desc->depth_store_action & 3u) == BS_CORE_STORE_DONT_CARE &&
        (next_desc->depth_store_action & 3u) == BS_CORE_STORE_STORE) {
        io_desc->depth_store_action = (io_desc->depth_store_action & ~3u) | BS_CORE_STORE_STORE;
    }
    if (anvil_stencil_store(io_desc) == BS_CORE_STORE_DONT_CARE &&
        anvil_stencil_store(next_desc) == BS_CORE_STORE_STORE) {
        io_desc->depth_store_action = (io_desc->depth_store_action & ~(3u << 4)) |
                                      BS_CORE_DS_LOAD_STENCIL_VALID | (BS_CORE_STORE_STORE << 4);
    }
    for (uint32_t l = 0u; l < plan->map_count && l < BS_ABI_MAX_COLOR_ATTS; l++) {
        uint8_t p = plan->logical_to_physical[l];
        if (p >= BS_ABI_MAX_COLOR_ATTS || (plan->add_mask & (uint8_t)(1u << l)) != 0u) continue;
        uint8_t nst = (l == 0u) ? (uint8_t)(next_desc->store_action & 3u)
                                : (uint8_t)(next_desc->extra_colors[l - 1u].store_action & 3u);
        if (nst != BS_CORE_STORE_STORE) continue;
        if (p == 0u && (io_desc->store_action & 3u) == BS_CORE_STORE_DONT_CARE) {
            io_desc->store_action = BS_CORE_STORE_STORE;
        } else if (p > 0u && (io_desc->extra_colors[p - 1u].store_action & 3u) == BS_CORE_STORE_DONT_CARE) {
            io_desc->extra_colors[p - 1u].store_action = BS_CORE_STORE_STORE;
        }
    }
}

void anvil_fusion_apply_plan(bs_core_pass_desc_t *io_desc, bs_core_pass_ext_t *io_ext,
                             bs_anvil_pass_ids_t *io_ids, bs_pass_sig_t *io_sig,
                             uint8_t *io_has_ext, const bs_core_pass_desc_t *next_desc,
                             const bs_anvil_pass_ids_t *next_ids, uint32_t merged_tg_mem,
                             const bs_anvil_fusion_plan_t *plan) {
    if (!io_desc || !io_ext || !io_ids || !io_sig || !io_has_ext ||
        !next_desc || !next_ids || !plan || plan->kind == BS_ANVIL_FUSE_NONE) {
        return;
    }
    if (merged_tg_mem > io_ext->threadgroup_memory_length) {
        io_ext->threadgroup_memory_length = merged_tg_mem;
        *io_has_ext = 1u;
    }
    if (plan->needs_color_map) {
        io_ext->support_color_attachment_map = 1u;
        *io_has_ext = 1u;
    }
    anvil_upgrade_shared_stores(io_desc, next_desc, plan);
    if (plan->kind == BS_ANVIL_FUSE_UNION) {
        for (uint32_t l = 0u; l < plan->map_count && l < BS_ABI_MAX_COLOR_ATTS; l++) {
            if ((plan->add_mask & (uint8_t)(1u << l)) == 0u) continue;
            uint8_t p = plan->logical_to_physical[l];
            if (p < BS_ABI_MAX_COLOR_ATTS) {
                anvil_copy_col_into_slot(io_desc, io_ids, (uint32_t)p, next_desc, next_ids, l);
            }
        }
        *io_sig = plan->union_sig;
    }
}

void bs_anvil_get_fusion_stats(const bs_anvil_t *a, bs_anvil_fusion_stats_t *out) {
    if (!out) return;
    (void)bs_mem_zero(a ? a->host_mem : NULL, out, sizeof(*out));
    out->size = (uint32_t)sizeof(*out);
    if (!a) return;
    out->exact_fused        = __atomic_load_n(&a->fuse_exact_cnt, __ATOMIC_RELAXED);
    out->subset_fused       = __atomic_load_n(&a->fuse_subset_cnt, __ATOMIC_RELAXED);
    out->superset_fused     = __atomic_load_n(&a->fuse_superset_cnt, __ATOMIC_RELAXED);
    out->color_maps_emitted = __atomic_load_n(&a->fuse_color_maps_emitted, __ATOMIC_RELAXED);
    out->split_shape        = __atomic_load_n(&a->fuse_split_shape, __ATOMIC_RELAXED);
    out->split_clear        = __atomic_load_n(&a->fuse_split_clear, __ATOMIC_RELAXED);
    out->split_tile_sram    = __atomic_load_n(&a->fuse_split_tile_sram, __ATOMIC_RELAXED);
    out->split_tvb          = __atomic_load_n(&a->fuse_split_tvb, __ATOMIC_RELAXED);
}

static int anvil_par_spec_valid(const bs_anvil_pass_spec_t *sp) {
    return (sp && sp->sig && sp->sig->valid && sp->desc && sp->ids) ? 1 : 0;
}

static int anvil_par_can_link(const bs_anvil_t *anvil,
                              const bs_anvil_parallel_pass_info_t *a,
                              const bs_anvil_parallel_pass_info_t *b,
                              uint32_t prev_a_opts) {
    if (!anvil_par_spec_valid(&a->last_pass) || !anvil_par_spec_valid(&b->first_pass)) {
        return 0;
    }
    /* Metal 4 Rule 5: no compute/blit/AS/ML encoders intermixed between stitched passes. */
    if ((a->seg_flags & BS_ANVIL_PAR_SEG_HAS_TRAIL_NON_RENDER) != 0u ||
        (b->seg_flags & BS_ANVIL_PAR_SEG_HAS_PRIOR_NON_RENDER) != 0u) {
        return 0;
    }
    /* Metal 4 Rule 6: a CB with a Resuming pass may only also suspend that same single pass. */
    if ((prev_a_opts & BS_CORE_PASS_OPT_RESUMING) != 0u &&
        (a->seg_flags & BS_ANVIL_PAR_SEG_MULTI_PASS) != 0u) {
        return 0;
    }
    /* Honor explicit Vulkan Suspending/Resuming pairing hints when present on either side. */
    int a_expl = (a->seg_flags & BS_ANVIL_PAR_SEG_EXPLICIT_SUSPEND) != 0u;
    int b_expl = (b->seg_flags & BS_ANVIL_PAR_SEG_EXPLICIT_RESUME)  != 0u;
    if (a_expl != b_expl) return 0;

    bs_anvil_fusion_plan_t plan;
    if (a_expl && b_expl) {
        /* Explicit Vulkan/Metal 4 suspend/resume passes repeat identical VkRenderingInfo
         * (including loadOp = CLEAR); normalize b's load actions when checking exact match. */
        bs_core_pass_desc_t bd;
        (void)bs_mem_copy(NULL, &bd, sizeof(bd), b->first_pass.desc, sizeof(bd));
        if ((bd.load_action & 3u) == BS_CORE_LOAD_CLEAR) {
            bd.load_action = (bd.load_action & ~3u) | BS_CORE_LOAD_LOAD;
        }
        if ((bd.depth_load_action & 3u) == BS_CORE_LOAD_CLEAR) {
            bd.depth_load_action = (bd.depth_load_action & ~3u) | BS_CORE_LOAD_LOAD;
        }
        if ((bd.depth_load_action & BS_CORE_DS_LOAD_STENCIL_VALID) &&
            (((bd.depth_load_action >> 4) & 3u) == BS_CORE_LOAD_CLEAR)) {
            bd.depth_load_action = (bd.depth_load_action & ~(3u << 4)) | (BS_CORE_LOAD_LOAD << 4);
        }
        uint32_t ec = (bd.extra_color_count < BS_ABI_MAX_COLOR_ATTS)
                          ? bd.extra_color_count : (BS_ABI_MAX_COLOR_ATTS - 1u);
        for (uint32_t ei = 0u; ei < ec; ei++) {
            if ((bd.extra_colors[ei].load_action & 3u) == BS_CORE_LOAD_CLEAR) {
                bd.extra_colors[ei].load_action = BS_CORE_LOAD_LOAD;
            }
        }
        bs_anvil_pass_spec_t b_norm = { b->first_pass.sig, &bd, b->first_pass.ext, b->first_pass.ids };
        return (bs_anvil_plan_pass_fusion(anvil, &a->last_pass, &b_norm, 0u, &plan) ==
                BS_ANVIL_FUSE_EXACT) ? 1 : 0;
    }
    return (bs_anvil_plan_pass_fusion(anvil, &a->last_pass, &b->first_pass, 0u, &plan) ==
            BS_ANVIL_FUSE_EXACT) ? 1 : 0;
}

int bs_anvil_plan_parallel_stitch(const bs_anvil_t *anvil,
                                  const bs_anvil_parallel_pass_info_t *segments,
                                  uint32_t seg_count,
                                  uint32_t *out_encoder_opts) {
    if (seg_count == 0u) return BS_ANVIL_OK;
    if (!segments || !out_encoder_opts) return BS_ANVIL_ERR_INVALID;
    for (uint32_t i = 0u; i < seg_count; i++) out_encoder_opts[i] = 0u;
    if (seg_count < 2u) return BS_ANVIL_OK;
    for (uint32_t i = 0u; i + 1u < seg_count; i++) {
        if (anvil_par_can_link(anvil, &segments[i], &segments[i + 1u], out_encoder_opts[i])) {
            out_encoder_opts[i]      |= BS_CORE_PASS_OPT_SUSPENDING;
            out_encoder_opts[i + 1u] |= BS_CORE_PASS_OPT_RESUMING;
        }
    }
    return BS_ANVIL_OK;
}

void bs_anvil_get_stitch_stats(const bs_anvil_t *a, bs_anvil_stitch_stats_t *out) {
    if (!out) return;
    (void)bs_mem_zero(a ? a->host_mem : NULL, out, sizeof(*out));
    out->size = (uint32_t)sizeof(*out);
    if (!a) return;
    out->single_enc_stitched = __atomic_load_n(&a->stitch_single_enc, __ATOMIC_RELAXED);
    out->parallel_chains     = __atomic_load_n(&a->stitch_par_chains, __ATOMIC_RELAXED);
    out->parallel_cbs        = __atomic_load_n(&a->stitch_par_cbs, __ATOMIC_RELAXED);
    out->parallel_rejected   = __atomic_load_n(&a->stitch_par_rejected, __ATOMIC_RELAXED);
}
