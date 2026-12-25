/*
 * Blacksmith/anvil/src/bs_anvil_hsr.c
 * Layer-2a pure-C23 Anvil leaf module:
 *   - Active HSR draw bucketing (hoist independent OPAQUE draws ahead of DISCARD per hazard epoch)
 *   - 1:1 on-chip deferred subpass fusion planner (union Tile-SRAM color slots & memoryless mask)
 *
 * Strictly acyclic downward DAG: bs_anvil_hsr -> bs_anvil -> {policy, heap}.
 * Zero Metal, ObjC, Vulkan, or DirectX knowledge; 100% bs_mem_*; zero mutable globals.
 */
#include "bs_anvil_internal.h"
#include "bs_bellows_mem_ops.h"
#include "bs_core_abi.h"

#define ANVIL_HSR_HAZARD_MASK \
    (BS_ANVIL_HSR_DRAW_SIDE_EFFECT | BS_ANVIL_HSR_DRAW_STENCIL_WR | \
     BS_ANVIL_HSR_DRAW_QUERY_ACTIVE | BS_ANVIL_HSR_DRAW_DEPTH_BIAS | \
     BS_ANVIL_HSR_DRAW_PINNED)

static uint32_t hsr_resolve_lane(const bs_anvil_hsr_draw_t *d) {
    if (d->lane_override <= BS_PSO_TBDR_LANE_SPECIAL) return (uint32_t)d->lane_override;
    return bs_anvil_pso_tbdr_lane(d->pso_id);
}

static int hsr_draw_reorderable(const bs_anvil_hsr_draw_t *d, uint32_t lane) {
    if (lane != BS_PSO_TBDR_LANE_OPAQUE && lane != BS_PSO_TBDR_LANE_DISCARD) return 0;
    if ((d->flags & BS_ANVIL_HSR_DRAW_DEPTH_ORDERED) == 0u) return 0;
    if ((d->flags & ANVIL_HSR_HAZARD_MASK) != 0u) return 0;
    return 1;
}

static uint32_t hsr_reorder_epoch(const bs_anvil_hsr_draw_t *draws,
                                  uint32_t ep_start, uint32_t ep_end,
                                  uint32_t *out_order) {
    int seen_discard = 0;
    uint32_t hoisted = 0u;
    for (uint32_t j = ep_start; j < ep_end; j++) {
        uint32_t lane = hsr_resolve_lane(&draws[j]);
        if (lane == BS_PSO_TBDR_LANE_DISCARD) seen_discard = 1;
        else if (seen_discard) hoisted++;
    }
    if (hoisted == 0u) return 0u;
    uint32_t wr = ep_start;
    for (uint32_t j = ep_start; j < ep_end; j++) {
        if (hsr_resolve_lane(&draws[j]) == BS_PSO_TBDR_LANE_OPAQUE) out_order[wr++] = j;
    }
    for (uint32_t j = ep_start; j < ep_end; j++) {
        if (hsr_resolve_lane(&draws[j]) != BS_PSO_TBDR_LANE_OPAQUE) out_order[wr++] = j;
    }
    return hoisted;
}

int bs_anvil_plan_hsr_order(bs_anvil_t *anvil,
                            const bs_anvil_hsr_draw_t *draws,
                            uint32_t count,
                            uint32_t *out_order,
                            bs_anvil_hsr_plan_t *out_plan) {
    if (out_plan) (void)bs_mem_zero(NULL, out_plan, sizeof(*out_plan));
    if (count == 0u) return BS_ANVIL_OK;
    if (!draws || !out_order) return BS_ANVIL_ERR_INVALID;
    for (uint32_t i = 0u; i < count; i++) out_order[i] = i;

    bs_anvil_hsr_plan_t plan;
    (void)bs_mem_zero(NULL, &plan, sizeof(plan));
    uint32_t i = 0u;
    while (i < count) {
        uint32_t lane = hsr_resolve_lane(&draws[i]);
        if (!hsr_draw_reorderable(&draws[i], lane)) {
            plan.hazard_splits++;
            i++;
            continue;
        }
        uint32_t ep_start = i;
        while (i < count) {
            uint32_t cl = hsr_resolve_lane(&draws[i]);
            if (!hsr_draw_reorderable(&draws[i], cl)) break;
            i++;
        }
        plan.epochs++;
        uint32_t hoisted = hsr_reorder_epoch(draws, ep_start, i, out_order);
        if (hoisted > 0u) {
            plan.reordered = 1u;
            plan.opaque_hoisted += hoisted;
            if (anvil) {
                __atomic_fetch_add(&anvil->hsr_epochs_reordered, 1ull, __ATOMIC_RELAXED);
                __atomic_fetch_add(&anvil->hsr_opaque_hoisted, (uint64_t)hoisted, __ATOMIC_RELAXED);
            }
        }
    }
    if (anvil && plan.hazard_splits > 0u) {
        __atomic_fetch_add(&anvil->hsr_hazard_splits, (uint64_t)plan.hazard_splits, __ATOMIC_RELAXED);
    }
    if (out_plan) (void)bs_mem_copy(NULL, out_plan, sizeof(*out_plan), &plan, sizeof(plan));
    return BS_ANVIL_OK;
}

static int def_fmt_is_depth_stencil(uint16_t f) {
    return (f == 250u || f == 252u || f == 253u || f == 255u ||
            (f >= 260u && f <= 262u)) ? 1 : 0;
}

static void def_init_plan_empty(bs_anvil_deferred_plan_t *p) {
    (void)bs_mem_zero(NULL, p, sizeof(*p));
    for (uint32_t c = 0u; c < BS_ABI_MAX_COLOR_ATTS; c++) p->union_atts[c] = -1;
    for (uint32_t s = 0u; s < BS_ANVIL_DEF_MAX_SUBPASSES; s++) {
        for (uint32_t c = 0u; c < BS_ABI_MAX_COLOR_ATTS; c++) {
            p->out_slot[s][c] = -1;
            p->in_slot[s][c]  = -1;
        }
    }
}

static int def_find_or_add_union(bs_anvil_deferred_plan_t *p, int8_t att_idx) {
    for (uint32_t u = 0u; u < p->union_color_cnt; u++) {
        if (p->union_atts[u] == att_idx) return (int)u;
    }
    if (p->union_color_cnt >= BS_ABI_MAX_COLOR_ATTS) return -1;
    uint32_t idx = p->union_color_cnt++;
    p->union_atts[idx] = att_idx;
    return (int)idx;
}

static uint8_t def_validate_shape(const bs_anvil_rp_att_desc_t *atts, uint32_t att_cnt,
                                  const bs_anvil_subpass_desc_t *subs, uint32_t sub_cnt,
                                  int8_t *out_shared_depth) {
    int has_inputs = 0;
    int8_t shared_depth = -1;
    for (uint32_t s = 0u; s < sub_cnt; s++) {
        if (subs[s].flags & BS_ANVIL_DEF_SUB_MULTIVIEW) return BS_ANVIL_DEF_REJ_SHAPE;
        if (subs[s].color_count > BS_ABI_MAX_COLOR_ATTS ||
            subs[s].input_count > BS_ABI_MAX_COLOR_ATTS) return BS_ANVIL_DEF_REJ_ATT_CAP;
        if (subs[s].resolve_mask != 0u && s + 1u < sub_cnt) return BS_ANVIL_DEF_REJ_SHAPE;
        if (subs[s].input_count > 0u) has_inputs = 1;
        if (subs[s].depth_att >= 0) {
            if ((uint32_t)subs[s].depth_att >= att_cnt) return BS_ANVIL_DEF_REJ_SHAPE;
            if (atts[subs[s].depth_att].sample_count > 1u) return BS_ANVIL_DEF_REJ_SHAPE;
            if (shared_depth < 0) shared_depth = subs[s].depth_att;
            else if (shared_depth != subs[s].depth_att) return BS_ANVIL_DEF_REJ_SHAPE;
        }
    }
    if (!has_inputs) return BS_ANVIL_DEF_REJ_NO_INPUTS;
    *out_shared_depth = shared_depth;
    return BS_ANVIL_DEF_REJ_NONE;
}

static uint8_t def_collect_union_slots(const bs_anvil_rp_att_desc_t *atts, uint32_t att_cnt,
                                       const bs_anvil_subpass_desc_t *subs, uint32_t sub_cnt,
                                       int8_t shared_depth, bs_anvil_deferred_plan_t *p,
                                       uint32_t *out_written_mask, uint32_t *out_read_mask) {
    uint32_t written_mask = 0u, read_mask = 0u;
    for (uint32_t s = 0u; s < sub_cnt; s++) {
        for (uint32_t k = 0u; k < subs[s].color_count; k++) {
            int8_t ai = subs[s].color_atts[k];
            if (ai < 0) continue;
            if ((uint32_t)ai >= att_cnt) return BS_ANVIL_DEF_REJ_SHAPE;
            if (atts[ai].sample_count > 1u || atts[ai].mtl_fmt == 0u ||
                def_fmt_is_depth_stencil(atts[ai].mtl_fmt)) return BS_ANVIL_DEF_REJ_SHAPE;
            int u = def_find_or_add_union(p, ai);
            if (u < 0) return BS_ANVIL_DEF_REJ_ATT_CAP;
            p->out_slot[s][k] = (int8_t)u;
            written_mask |= (1u << (uint32_t)u);
        }
        for (uint32_t k = 0u; k < subs[s].input_count; k++) {
            int8_t ai = subs[s].input_atts[k];
            if (ai < 0) continue;
            if ((uint32_t)ai >= att_cnt) return BS_ANVIL_DEF_REJ_SHAPE;
            if (ai == shared_depth || atts[ai].mtl_fmt == 0u ||
                def_fmt_is_depth_stencil(atts[ai].mtl_fmt)) return BS_ANVIL_DEF_REJ_NON_COLOR_IN;
            if (atts[ai].sample_count > 1u) return BS_ANVIL_DEF_REJ_NON_COLOR_IN;
            int u = def_find_or_add_union(p, ai);
            if (u < 0) return BS_ANVIL_DEF_REJ_ATT_CAP;
            p->in_slot[s][k] = (int8_t)u;
            read_mask |= (1u << (uint32_t)u);
        }
    }
    if (p->union_color_cnt == 0u || read_mask == 0u) return BS_ANVIL_DEF_REJ_NO_INPUTS;
    *out_written_mask = written_mask;
    *out_read_mask    = read_mask;
    return BS_ANVIL_DEF_REJ_NONE;
}

int bs_anvil_plan_deferred_fusion(bs_anvil_t *anvil,
                                  const bs_anvil_rp_att_desc_t *atts,
                                  uint32_t att_cnt,
                                  const bs_anvil_subpass_desc_t *subs,
                                  uint32_t sub_cnt,
                                  bs_anvil_deferred_plan_t *out_plan) {
    if (!out_plan) return BS_ANVIL_ERR_INVALID;
    def_init_plan_empty(out_plan);
    if (!atts || !subs || att_cnt == 0u || att_cnt > 32u ||
        sub_cnt < 2u || sub_cnt > BS_ANVIL_DEF_MAX_SUBPASSES) {
        out_plan->reject_reason = BS_ANVIL_DEF_REJ_NO_INPUTS;
        return BS_ANVIL_OK;
    }

    int8_t shared_depth = -1;
    uint8_t rej = def_validate_shape(atts, att_cnt, subs, sub_cnt, &shared_depth);
    if (rej != BS_ANVIL_DEF_REJ_NONE) {
        out_plan->reject_reason = rej;
        return BS_ANVIL_OK;
    }

    uint32_t written_mask = 0u, read_mask = 0u;
    rej = def_collect_union_slots(atts, att_cnt, subs, sub_cnt, shared_depth,
                                  out_plan, &written_mask, &read_mask);
    if (rej != BS_ANVIL_DEF_REJ_NONE) {
        out_plan->reject_reason = rej;
        return BS_ANVIL_OK;
    }

    bs_pass_sig_t usig;
    (void)bs_mem_zero(NULL, &usig, sizeof(usig));
    usig.valid        = 1u;
    usig.sample_count = 1u;
    for (uint32_t u = 0u; u < out_plan->union_color_cnt; u++) {
        usig.color_fmts[u] = atts[out_plan->union_atts[u]].mtl_fmt;
    }
    if (shared_depth >= 0) usig.depth_fmt = atts[shared_depth].mtl_fmt;

    uint32_t ib_bytes = 0u;
    if (!bs_anvil_tile_budget_fits_for(anvil, &usig, 0u, &ib_bytes)) {
        out_plan->reject_reason = BS_ANVIL_DEF_REJ_TILE_SRAM;
        out_plan->tile_ib_bytes = ib_bytes;
        if (anvil) __atomic_fetch_add(&anvil->def_splits_tile_sram, 1ull, __ATOMIC_RELAXED);
        return BS_ANVIL_OK;
    }

    uint32_t memless_mask = 0u, memless_cnt = 0u;
    for (uint32_t u = 0u; u < out_plan->union_color_cnt; u++) {
        uint32_t bit = 1u << u;
        const bs_anvil_rp_att_desc_t *ad = &atts[out_plan->union_atts[u]];
        if ((written_mask & bit) != 0u && (read_mask & bit) != 0u &&
            ad->load_op != BS_CORE_LOAD_LOAD &&
            ad->store_op == BS_CORE_STORE_DONT_CARE && ad->ext_use == 0u) {
            memless_mask |= bit;
            memless_cnt++;
        }
    }

    out_plan->fused                 = 1u;
    out_plan->group_end_subpass     = (uint8_t)(sub_cnt - 1u);
    out_plan->reject_reason         = BS_ANVIL_DEF_REJ_NONE;
    out_plan->internal_memless_mask = memless_mask;
    out_plan->tile_ib_bytes         = ib_bytes;
    if (anvil) {
        __atomic_fetch_add(&anvil->def_passes_fused, 1ull, __ATOMIC_RELAXED);
        __atomic_fetch_add(&anvil->def_subpasses_merged, (uint64_t)(sub_cnt - 1u), __ATOMIC_RELAXED);
        if (memless_cnt > 0u) {
            __atomic_fetch_add(&anvil->def_memless_atts, (uint64_t)memless_cnt, __ATOMIC_RELAXED);
        }
    }
    return BS_ANVIL_OK;
}

void bs_anvil_get_hsr_deferred_stats(const bs_anvil_t *anvil,
                                     bs_anvil_hsr_deferred_stats_t *out_stats) {
    if (!out_stats) return;
    (void)bs_mem_zero(NULL, out_stats, sizeof(*out_stats));
    out_stats->size = (uint32_t)sizeof(*out_stats);
    if (!anvil) return;
    out_stats->hsr_epochs_reordered = __atomic_load_n(&anvil->hsr_epochs_reordered, __ATOMIC_RELAXED);
    out_stats->hsr_opaque_hoisted   = __atomic_load_n(&anvil->hsr_opaque_hoisted, __ATOMIC_RELAXED);
    out_stats->hsr_hazard_splits    = __atomic_load_n(&anvil->hsr_hazard_splits, __ATOMIC_RELAXED);
    out_stats->def_passes_fused     = __atomic_load_n(&anvil->def_passes_fused, __ATOMIC_RELAXED);
    out_stats->def_subpasses_merged = __atomic_load_n(&anvil->def_subpasses_merged, __ATOMIC_RELAXED);
    out_stats->def_memless_atts     = __atomic_load_n(&anvil->def_memless_atts, __ATOMIC_RELAXED);
    out_stats->def_splits_tile_sram = __atomic_load_n(&anvil->def_splits_tile_sram, __ATOMIC_RELAXED);
}
