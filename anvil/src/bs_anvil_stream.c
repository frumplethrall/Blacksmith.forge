/*
 * Blacksmith/anvil/src/bs_anvil_stream.c
 * Spine Box: Anvil — Per-Recording-Stream Op-Packets [A1], Pass-Signature Fusion [A2],
 * Deferred Clear Folding, HSR / Imageblock Tracking, and Submission-Order Merge [A4].
 *
 * Pure C23 — ZERO shared recording state on bs_anvil_t; ZERO switches > 6 cases (table-driven op exec).
 */
#include "bs_anvil_internal.h"

_Static_assert(BS_PSO_TBDR_LANE_OPAQUE == BS_ANVIL_HSR_OPAQUE, "TBDR opaque lane must match HSR bucket 0");
_Static_assert(BS_PSO_TBDR_LANE_DISCARD == BS_ANVIL_HSR_ALPHA_TEST, "TBDR discard lane must match HSR bucket 1");
_Static_assert(BS_PSO_TBDR_LANE_BLENDED == BS_ANVIL_HSR_TRANSPARENT, "TBDR blended lane must match HSR bucket 2");

typedef struct anvil_pend_clr {
    uint32_t  slot;
    uint32_t  gen;
    bs_tex_id tex_id;
    float     rgba[4];
} anvil_pend_clr_t;

typedef struct anvil_op {
    uint32_t kind; /* bs_anvil_op_kind_t */
    union {
        struct {
            bs_pass_sig_t       sig;
            bs_core_pass_desc_t desc;
            bs_core_pass_ext_t  ext;
            bs_anvil_pass_ids_t ids;
            uint8_t             has_ext;
        } pass_begin;
        struct {
            uint32_t after_stages;
            uint32_t before_stages;
            uint32_t visibility_opts;
        } barrier;
        struct {
            bs_anvil_blit_ids_t ids;
            bs_core_blit_copy_t cp;
        } blit;
        struct {
            bs_buf_id dst_buf;
            uint32_t  dst_offset;
            uint32_t  arena_off;
            uint32_t  byte_size;
        } upload;
        struct {
            bs_tex_id            src_tex;
            bs_tex_id            dst_tex;
            bs_core_tex_bounce_t desc;
        } bounce;
        struct {
            bs_tile_pso_id tile_pso;
            uint32_t       tg_mem_bytes;
            uint32_t       tg_mem_index;
            uint32_t       threads_w;
            uint32_t       threads_h;
        } tile;
        struct {
            bs_fx_id                 fx_id;
            bs_anvil_polish_fx_ids_t tex_ids;
            bs_core_fx_encode_t      params;
        } polish;
        struct {
            uint32_t                  phase;
            bs_anvil_polish_pfx_ids_t tex_ids;
            bs_polish_pfx_frame_desc_t frame;
        } postfx;
        struct {
            bs_anvil_polish_takeover_ids_t tex_ids;
            bs_polish_pfx_takeover_desc_t  desc;
        } takeover;
        struct {
            uint8_t count;
            uint8_t l2p[BS_ABI_MAX_COLOR_ATTS];
        } color_map;
        struct {
            bs_tex_id tex_id;
        } gen_mips;
        struct {
            bs_cpso_id             unpack_cpso;
            bs_buf_id              src_buf;
            bs_buf_id              pal_buf;
            bs_tex_id              dst_tex;
            bs_anvil_unpack_desc_t desc;
        } unpack;
    } u;
} anvil_op_t;

struct bs_anvil_stream {
    bs_anvil_t             *anvil;
    bs_mem_t               *host_mem;
    anvil_op_t             *ops;
    uint32_t                op_cnt;
    uint32_t                op_cap;
    uint8_t                *arena;
    uint32_t                arena_used;
    uint32_t                arena_cap;

    /* Deferred zero-draw clear folding owned per stream [A4] */
    anvil_pend_clr_t        pend_clr[BS_ANVIL_MAX_PEND_CLR];
    uint32_t                pend_clr_cnt;
    uint32_t                pend_dclr_valid;
    uint32_t                pend_dclr_slot;
    uint32_t                pend_dclr_gen;
    bs_tex_id               pend_dclr_tex;
    float                   pend_dclr_depth;
    uint32_t                pend_dclr_stencil_pack;

    /* Pass-fusion state [A2] + active TBDR Tile-SRAM / TVB gate + stream telemetry */
    uint8_t                 has_open_pass;
    uint8_t                 prev_ended_valid;
    uint8_t                 open_seen_non_opaque;
    uint8_t                 prev_ended_seen_non_opaque;
    uint8_t                 open_had_color_map;
    uint8_t                 prev_ended_had_color_map;
    uint32_t                open_pass_op_idx;
    uint32_t                prev_ended_pass_op_idx;
    uint32_t                tvb_split_limit;
    uint32_t                open_tvb_weight;
    uint32_t                prev_ended_tvb_weight;
    uint32_t                open_tg_mem_bytes;
    uint32_t                prev_ended_tg_mem_bytes;
    bs_pass_sig_t           open_sig;
    bs_pass_sig_t           prev_ended_sig;
    bs_anvil_stream_stats_t stats;
};

/* ---- Stream Lifecycle ---- */

bs_anvil_stream_t *bs_anvil_stream_create(bs_anvil_t *anvil) {
    if (!anvil) return NULL;
    bs_anvil_stream_t *s = (bs_anvil_stream_t *)bs_mem_host_calloc(anvil->host_mem, 1u, sizeof(*s));
    if (!s) return NULL;
    s->anvil           = anvil;
    s->host_mem        = anvil->host_mem;
    s->tvb_split_limit = BS_ANVIL_TVB_SPLIT_WEIGHT_DEFAULT;
    return s;
}

void bs_anvil_stream_destroy(bs_anvil_stream_t *s) {
    if (!s) return;
    bs_mem_t *hm = s->host_mem;
    bs_mem_host_free(hm, s->ops);
    bs_mem_host_free(hm, s->arena);
    bs_mem_host_free(hm, s);
}

void bs_anvil_stream_reset(bs_anvil_stream_t *s) {
    if (!s) return;
    s->op_cnt                     = 0u;
    s->arena_used                 = 0u;
    s->pend_clr_cnt               = 0u;
    s->pend_dclr_valid            = 0u;
    s->has_open_pass              = 0u;
    s->prev_ended_valid           = 0u;
    s->open_seen_non_opaque       = 0u;
    s->prev_ended_seen_non_opaque = 0u;
    s->open_had_color_map         = 0u;
    s->prev_ended_had_color_map   = 0u;
    s->open_pass_op_idx           = UINT32_MAX;
    s->prev_ended_pass_op_idx     = UINT32_MAX;
    s->open_tvb_weight            = 0u;
    s->prev_ended_tvb_weight      = 0u;
    s->open_tg_mem_bytes          = 0u;
    s->prev_ended_tg_mem_bytes    = 0u;
    (void)bs_mem_zero(s->host_mem, &s->open_sig, sizeof(s->open_sig));
    (void)bs_mem_zero(s->host_mem, &s->prev_ended_sig, sizeof(s->prev_ended_sig));
    (void)bs_mem_zero(s->host_mem, &s->stats, sizeof(s->stats));
}

void bs_anvil_stream_get_stats(const bs_anvil_stream_t *s, bs_anvil_stream_stats_t *out) {
    if (!out) return;
    if (!s) {
        (void)bs_mem_zero(NULL, out, sizeof(*out));
        return;
    }
    (void)bs_mem_copy(s->host_mem, out, sizeof(*out), &s->stats, sizeof(s->stats));
}

/* ---- Per-Stream Op Buffer & Arena Helpers ---- */

static anvil_op_t *stream_push_op(bs_anvil_stream_t *s, bs_anvil_op_kind_t kind) {
    if (!s) return NULL;
    if (s->op_cnt >= s->op_cap) {
        uint32_t ncap = s->op_cap ? (s->op_cap * 2u) : 32u;
        anvil_op_t *no = (anvil_op_t *)bs_mem_host_realloc(
            s->host_mem, s->ops, (uint64_t)ncap * sizeof(*no), 16u);
        if (!no) return NULL;
        s->ops    = no;
        s->op_cap = ncap;
    }
    anvil_op_t *op = &s->ops[s->op_cnt++];
    op->kind = (uint32_t)kind;
    s->stats.ops_recorded++;
    return op;
}

static int stream_arena_append(bs_anvil_stream_t *s, const void *src, uint32_t len, uint32_t *out_off) {
    uint32_t aligned = (s->arena_used + 15u) & ~15u;
    if ((uint64_t)aligned + (uint64_t)len > (uint64_t)s->arena_cap) {
        uint64_t need = (uint64_t)aligned + (uint64_t)len;
        uint64_t ncap = s->arena_cap ? ((uint64_t)s->arena_cap * 2ull) : 4096ull;
        while (ncap < need) ncap *= 2ull;
        if (ncap > UINT32_MAX) return 0;
        uint8_t *na = (uint8_t *)bs_mem_host_realloc(s->host_mem, s->arena, ncap, 16u);
        if (!na) return 0;
        s->arena     = na;
        s->arena_cap = (uint32_t)ncap;
    }
    (void)bs_mem_copy(s->host_mem, s->arena + aligned, s->arena_cap - aligned, src, len);
    s->arena_used = aligned + len;
    *out_off      = aligned;
    return 1;
}

/* ---- Per-Stream Deferred Clear Folding ---- */

void bs_anvil_stream_flush_clears(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc) {
    if (!s || !s->anvil || !enc) return;
    if (s->pend_clr_cnt == 0u && s->pend_dclr_valid == 0u) return;
    bs_anvil_t *a = s->anvil;
    for (uint32_t i = 0u; i < s->pend_clr_cnt; i++) {
        const anvil_pend_clr_t *pc = &s->pend_clr[i];
        bs_core_pass_desc_t bp;
        bs_anvil_pass_ids_t pids;
        (void)bs_mem_zero(s->host_mem, &bp, sizeof(bp));
        (void)bs_mem_zero(s->host_mem, &pids, sizeof(pids));
        bs_anvil_resolve_tex(a, pc->slot, pc->gen, &bp.color_tex_slot, &bp.color_tex_gen, &pids.color_id);
        if (!BS_TEX_ID_IS_VALID(pids.color_id)) pids.color_id = pc->tex_id;
        pids.color_requested = 1u;
        bp.load_action       = BS_CORE_LOAD_CLEAR;
        bp.store_action      = BS_CORE_STORE_STORE;
        (void)bs_mem_copy(s->host_mem, bp.clear_rgba, sizeof(bp.clear_rgba), pc->rgba, sizeof(pc->rgba));
        (void)bs_anvil_emit_begin_pass(a, enc, &bp, NULL, &pids);
        (void)bs_anvil_emit_end_pass(a, enc);
        bs_anvil_mark_tex_cleared(a, pc->slot);
    }
    s->pend_clr_cnt = 0u;
    if (s->pend_dclr_valid != 0u) {
        bs_core_pass_desc_t bp;
        bs_anvil_pass_ids_t pids;
        (void)bs_mem_zero(s->host_mem, &bp, sizeof(bp));
        (void)bs_mem_zero(s->host_mem, &pids, sizeof(pids));
        bp.color_tex_slot = BS_CORE_NO_COLOR_SLOT;
        bs_anvil_resolve_tex(a, s->pend_dclr_slot, s->pend_dclr_gen,
                             &bp.depth_tex_slot, &bp.depth_tex_gen, &pids.depth_id);
        if (!BS_TEX_ID_IS_VALID(pids.depth_id)) pids.depth_id = s->pend_dclr_tex;
        pids.depth_requested = 1u;
        uint32_t st_load_pack = s->pend_dclr_stencil_pack & ~3u;
        bp.depth_load_action = (s->pend_dclr_valid == 2u)
                                   ? (BS_CORE_LOAD_LOAD | st_load_pack)
                                   : (BS_CORE_LOAD_CLEAR | st_load_pack);
        bp.depth_store_action = BS_CORE_STORE_STORE;
        if (s->pend_dclr_stencil_pack & BS_CORE_DS_LOAD_STENCIL_VALID) {
            bp.depth_store_action |= BS_CORE_DS_LOAD_STENCIL_VALID |
                                     ((s->pend_dclr_stencil_pack & 3u) << 4);
        }
        bp.clear_depth        = s->pend_dclr_depth;
        (void)bs_anvil_emit_begin_pass(a, enc, &bp, NULL, &pids);
        (void)bs_anvil_emit_end_pass(a, enc);
        bs_anvil_mark_tex_cleared(a, s->pend_dclr_slot);
        s->pend_dclr_valid = 0u;
    }
}

void bs_anvil_stream_defer_clear(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc,
                                 uint32_t slot, uint32_t gen, bs_tex_id tex_id,
                                 const float rgba[4]) {
    if (!s || !rgba || slot == 0u) return;
    for (uint32_t i = 0u; i < s->pend_clr_cnt; i++) {
        if (s->pend_clr[i].slot == slot) {
            s->pend_clr[i].gen    = gen;
            s->pend_clr[i].tex_id = tex_id;
            (void)bs_mem_copy(s->host_mem, s->pend_clr[i].rgba, sizeof(s->pend_clr[i].rgba), rgba, 16u);
            return;
        }
    }
    if (s->pend_clr_cnt >= BS_ANVIL_MAX_PEND_CLR) bs_anvil_stream_flush_clears(s, enc);
    if (s->pend_clr_cnt >= BS_ANVIL_MAX_PEND_CLR) {
        bs_nibbler_fault(s->anvil ? s->anvil->deps.nibbler : NULL, "engine.rg",
                         BS_NIB_LEVEL_ERROR, "rg_clear_queue_full", __func__,
                         slot, s->pend_clr_cnt, BS_NIB_FMT_U32, "max", BS_ANVIL_MAX_PEND_CLR);
        return;
    }
    anvil_pend_clr_t *pc = &s->pend_clr[s->pend_clr_cnt++];
    pc->slot   = slot;
    pc->gen    = gen;
    pc->tex_id = tex_id;
    (void)bs_mem_copy(s->host_mem, pc->rgba, sizeof(pc->rgba), rgba, 16u);
}

int bs_anvil_stream_consume_clear(bs_anvil_stream_t *s, uint32_t slot, float out_rgba[4]) {
    if (!s || slot == 0u) return 0;
    for (uint32_t i = 0u; i < s->pend_clr_cnt; i++) {
        if (s->pend_clr[i].slot == slot) {
            if (out_rgba) {
                (void)bs_mem_copy(s->host_mem, out_rgba, 16u, s->pend_clr[i].rgba, 16u);
            }
            uint32_t last = --s->pend_clr_cnt;
            if (i != last) {
                (void)bs_mem_copy(s->host_mem, &s->pend_clr[i], sizeof(s->pend_clr[i]),
                                  &s->pend_clr[last], sizeof(s->pend_clr[last]));
            }
            return 1;
        }
    }
    return 0;
}

void bs_anvil_stream_defer_depth_clear(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc,
                                       uint32_t slot, uint32_t gen, bs_tex_id tex_id,
                                       float depth, uint32_t stencil_pack) {
    if (!s || slot == 0u) return;
    if (s->pend_dclr_valid != 0u && s->pend_dclr_slot != slot) {
        bs_anvil_stream_flush_clears(s, enc);
        if (s->pend_dclr_valid != 0u && s->pend_dclr_slot != slot) {
            bs_nibbler_fault(s->anvil ? s->anvil->deps.nibbler : NULL, "engine.rg",
                             BS_NIB_LEVEL_ERROR, "rg_clear_queue_full", __func__,
                             slot, s->pend_dclr_slot, BS_NIB_FMT_U32, "pending_slot", s->pend_dclr_slot);
            return;
        }
    }
    s->pend_dclr_valid        = 1u;
    s->pend_dclr_slot         = slot;
    s->pend_dclr_gen          = gen;
    s->pend_dclr_tex          = tex_id;
    s->pend_dclr_depth        = depth;
    s->pend_dclr_stencil_pack = stencil_pack;
}

void bs_anvil_stream_defer_stencil_clear(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc,
                                         uint32_t slot, uint32_t gen, bs_tex_id tex_id,
                                         uint32_t stencil_pack) {
    if (!s || slot == 0u) return;
    if (s->pend_dclr_valid != 0u && s->pend_dclr_slot != slot) {
        bs_anvil_stream_flush_clears(s, enc);
        if (s->pend_dclr_valid != 0u && s->pend_dclr_slot != slot) {
            bs_nibbler_fault(s->anvil ? s->anvil->deps.nibbler : NULL, "engine.rg",
                             BS_NIB_LEVEL_ERROR, "rg_clear_queue_full", __func__,
                             slot, s->pend_dclr_slot, BS_NIB_FMT_U32, "pending_slot", s->pend_dclr_slot);
            return;
        }
    }
    if (s->pend_dclr_valid == 1u && s->pend_dclr_slot == slot) {
        s->pend_dclr_stencil_pack = stencil_pack;
        return;
    }
    s->pend_dclr_valid        = 2u;
    s->pend_dclr_slot         = slot;
    s->pend_dclr_gen          = gen;
    s->pend_dclr_tex          = tex_id;
    s->pend_dclr_depth        = 1.0f;
    s->pend_dclr_stencil_pack = stencil_pack;
}

int bs_anvil_stream_consume_depth_clear(bs_anvil_stream_t *s, uint32_t slot,
                                        float *out_depth, uint32_t *out_stencil_pack) {
    if (!s || s->pend_dclr_valid == 0u || s->pend_dclr_slot != slot) return 0;
    int kind = (int)s->pend_dclr_valid;
    if (out_depth)        *out_depth        = s->pend_dclr_depth;
    if (out_stencil_pack) *out_stencil_pack = s->pend_dclr_stencil_pack;
    s->pend_dclr_valid = 0u;
    return kind;
}

int bs_anvil_stream_has_pending_clears(const bs_anvil_stream_t *s) {
    return (s && (s->pend_clr_cnt > 0u || s->pend_dclr_valid != 0u)) ? 1 : 0;
}

int bs_anvil_stream_can_defer_clear(const bs_anvil_stream_t *s, uint32_t color_count,
                                    int want_ds, uint32_t depth_slot) {
    if (!s) return 0;
    if (s->pend_clr_cnt + color_count > BS_ANVIL_MAX_PEND_CLR) return 0;
    if (want_ds && s->pend_dclr_valid != 0u && s->pend_dclr_slot != depth_slot) return 0;
    return 1;
}

uint32_t bs_anvil_stream_pending_color_count(const bs_anvil_stream_t *s) {
    return s ? s->pend_clr_cnt : 0u;
}

uint32_t bs_anvil_stream_pending_color_slot(const bs_anvil_stream_t *s, uint32_t idx) {
    return (s && idx < s->pend_clr_cnt) ? s->pend_clr[idx].slot : 0u;
}

int bs_anvil_stream_pending_depth_info(const bs_anvil_stream_t *s, uint32_t *out_slot) {
    if (out_slot) *out_slot = 0u;
    if (!s || s->pend_dclr_valid == 0u) return 0;
    if (out_slot) *out_slot = s->pend_dclr_slot;
    return (int)s->pend_dclr_valid;
}

/* ---- Op-Packet Recording with Subset/Superset Pass Fusion [A1]/[A2] ---- */

int bs_anvil_stream_rec_color_attachment_map(bs_anvil_stream_t *s, uint32_t count,
                                             const uint8_t *logical_to_physical) {
    if (!s || count > BS_ABI_MAX_COLOR_ATTS || (count > 0u && !logical_to_physical)) {
        return BS_ANVIL_ERR_INVALID;
    }
    anvil_op_t *op = stream_push_op(s, BS_ANVIL_OP_COLOR_MAP);
    if (!op) return BS_ANVIL_ERR_NOMEM;
    op->u.color_map.count = (uint8_t)count;
    for (uint32_t i = 0u; i < BS_ABI_MAX_COLOR_ATTS; i++) {
        op->u.color_map.l2p[i] = (i < count) ? logical_to_physical[i] : BS_ANVIL_ATT_UNUSED;
    }
    if (s->has_open_pass) s->open_had_color_map = (count > 0u) ? 1u : 0u;
    return BS_ANVIL_OK;
}

static void stream_note_fuse_reject(bs_anvil_stream_t *s, uint8_t rej) {
    if (rej == BS_ANVIL_FUSE_REJ_TILE_SRAM) {
        s->stats.fusion_splits_tile_sram++;
        __atomic_fetch_add(&s->anvil->fusion_splits_tbdr, 1ull, __ATOMIC_RELAXED);
        __atomic_fetch_add(&s->anvil->fuse_split_tile_sram, 1ull, __ATOMIC_RELAXED);
    } else if (rej == BS_ANVIL_FUSE_REJ_CLEAR) {
        __atomic_fetch_add(&s->anvil->fuse_split_clear, 1ull, __ATOMIC_RELAXED);
    } else if (rej != BS_ANVIL_FUSE_REJ_NONE) {
        __atomic_fetch_add(&s->anvil->fuse_split_shape, 1ull, __ATOMIC_RELAXED);
    }
}

static int stream_try_fuse_prev(bs_anvil_stream_t *s, const bs_pass_sig_t *sig,
                                const struct bs_core_pass_desc *desc,
                                const struct bs_core_pass_ext *ext_or_null,
                                const bs_anvil_pass_ids_t *ids,
                                uint32_t fuse_flags, uint32_t req_tg,
                                bs_anvil_fusion_plan_t *plan) {
    if (!s->prev_ended_valid || s->op_cnt == 0u ||
        s->ops[s->op_cnt - 1u].kind != BS_ANVIL_OP_PASS_END ||
        s->prev_ended_pass_op_idx >= s->op_cnt) {
        return 0;
    }
    anvil_op_t *prev_op = &s->ops[s->prev_ended_pass_op_idx];
    if (prev_op->kind != BS_ANVIL_OP_PASS_BEGIN) return 0;

    bs_anvil_pass_spec_t open_sp = {
        &prev_op->u.pass_begin.sig, &prev_op->u.pass_begin.desc,
        prev_op->u.pass_begin.has_ext ? &prev_op->u.pass_begin.ext : NULL,
        &prev_op->u.pass_begin.ids
    };
    bs_anvil_pass_spec_t next_sp = { sig, desc, ext_or_null, ids };
    if (bs_anvil_plan_pass_fusion(s->anvil, &open_sp, &next_sp, fuse_flags, plan) == BS_ANVIL_FUSE_NONE) {
        stream_note_fuse_reject(s, plan->reject);
        return 0;
    }
    if (s->tvb_split_limit > 0u && s->prev_ended_tvb_weight >= s->tvb_split_limit) {
        plan->kind   = BS_ANVIL_FUSE_NONE;
        plan->reject = BS_ANVIL_FUSE_REJ_TVB;
        s->stats.fusion_splits_tvb++;
        __atomic_fetch_add(&s->anvil->fusion_splits_tbdr, 1ull, __ATOMIC_RELAXED);
        __atomic_fetch_add(&s->anvil->fuse_split_tvb, 1ull, __ATOMIC_RELAXED);
        return 0;
    }
    uint32_t merged_tg = (req_tg > s->prev_ended_tg_mem_bytes) ? req_tg : s->prev_ended_tg_mem_bytes;
    s->op_cnt--; /* Pop BS_ANVIL_OP_PASS_END */
    anvil_fusion_apply_plan(&prev_op->u.pass_begin.desc, &prev_op->u.pass_begin.ext,
                            &prev_op->u.pass_begin.ids, &prev_op->u.pass_begin.sig,
                            &prev_op->u.pass_begin.has_ext, desc, ids, merged_tg, plan);
    s->prev_ended_valid     = 0u;
    s->has_open_pass        = 1u;
    s->open_pass_op_idx     = s->prev_ended_pass_op_idx;
    s->open_tvb_weight      = s->prev_ended_tvb_weight;
    s->open_tg_mem_bytes    = merged_tg;
    s->open_seen_non_opaque = s->prev_ended_seen_non_opaque;
    s->open_had_color_map   = s->prev_ended_had_color_map;
    s->open_sig             = prev_op->u.pass_begin.sig;
    if (plan->needs_color_map) {
        (void)bs_anvil_stream_rec_color_attachment_map(s, plan->map_count, plan->logical_to_physical);
    } else if (s->prev_ended_had_color_map) {
        (void)bs_anvil_stream_rec_color_attachment_map(s, 0u, NULL);
    }
    s->stats.passes_fused++;
    __atomic_fetch_add(&s->anvil->passes_fused, 1ull, __ATOMIC_RELAXED);
    if (plan->kind == BS_ANVIL_FUSE_SUBSET) {
        __atomic_fetch_add(&s->anvil->fuse_subset_cnt, 1ull, __ATOMIC_RELAXED);
    } else if (plan->kind == BS_ANVIL_FUSE_UNION) {
        __atomic_fetch_add(&s->anvil->fuse_superset_cnt, 1ull, __ATOMIC_RELAXED);
    } else {
        __atomic_fetch_add(&s->anvil->fuse_exact_cnt, 1ull, __ATOMIC_RELAXED);
    }
    return 1;
}

int bs_anvil_stream_rec_pass_begin_ex(bs_anvil_stream_t *s, const bs_pass_sig_t *sig,
                                      const struct bs_core_pass_desc *desc,
                                      const struct bs_core_pass_ext *ext_or_null,
                                      const bs_anvil_pass_ids_t *ids,
                                      uint32_t fuse_flags,
                                      bs_anvil_fusion_plan_t *out_plan) {
    if (!s || !desc || !ids) return BS_ANVIL_ERR_INVALID;
    bs_anvil_fusion_plan_t local_plan;
    (void)bs_mem_zero(s->host_mem, &local_plan, sizeof(local_plan));
    for (uint32_t i = 0u; i < BS_ABI_MAX_COLOR_ATTS; i++) {
        local_plan.logical_to_physical[i] = BS_ANVIL_ATT_UNUSED;
    }
    uint32_t req_tg = ext_or_null ? ext_or_null->threadgroup_memory_length : 0u;
    if (sig && sig->valid) {
        uint32_t ib = bs_anvil_imageblock_bpp(sig);
        if (ib > s->stats.peak_imageblock_bpp) s->stats.peak_imageblock_bpp = ib;
        if (stream_try_fuse_prev(s, sig, desc, ext_or_null, ids, fuse_flags, req_tg, &local_plan)) {
            if (out_plan) *out_plan = local_plan;
            return BS_ANVIL_OK;
        }
    }
    if (out_plan) *out_plan = local_plan;
    uint32_t op_idx = s->op_cnt;
    anvil_op_t *op = stream_push_op(s, BS_ANVIL_OP_PASS_BEGIN);
    if (!op) return BS_ANVIL_ERR_NOMEM;
    (void)bs_mem_copy(s->host_mem, &op->u.pass_begin.desc, sizeof(op->u.pass_begin.desc), desc, sizeof(*desc));
    (void)bs_mem_copy(s->host_mem, &op->u.pass_begin.ids, sizeof(op->u.pass_begin.ids), ids, sizeof(*ids));
    op->u.pass_begin.has_ext = ext_or_null ? 1u : 0u;
    if (ext_or_null) {
        (void)bs_mem_copy(s->host_mem, &op->u.pass_begin.ext, sizeof(op->u.pass_begin.ext),
                          ext_or_null, sizeof(*ext_or_null));
    }
    if (sig) {
        (void)bs_mem_copy(s->host_mem, &op->u.pass_begin.sig, sizeof(op->u.pass_begin.sig), sig, sizeof(*sig));
        (void)bs_mem_copy(s->host_mem, &s->open_sig, sizeof(s->open_sig), sig, sizeof(*sig));
    } else {
        (void)bs_mem_zero(s->host_mem, &op->u.pass_begin.sig, sizeof(op->u.pass_begin.sig));
        (void)bs_mem_zero(s->host_mem, &s->open_sig, sizeof(s->open_sig));
    }
    s->has_open_pass        = 1u;
    s->prev_ended_valid     = 0u;
    s->open_pass_op_idx     = op_idx;
    s->open_had_color_map   = 0u;
    s->open_tvb_weight      = 0u;
    s->open_tg_mem_bytes    = req_tg;
    s->open_seen_non_opaque = 0u;
    return BS_ANVIL_OK;
}

int bs_anvil_stream_rec_pass_begin(bs_anvil_stream_t *s, const bs_pass_sig_t *sig,
                                   const struct bs_core_pass_desc *desc,
                                   const struct bs_core_pass_ext *ext_or_null,
                                   const bs_anvil_pass_ids_t *ids) {
    return bs_anvil_stream_rec_pass_begin_ex(s, sig, desc, ext_or_null, ids, 0u, NULL);
}

int bs_anvil_stream_rec_pass_end(bs_anvil_stream_t *s) {
    if (!s) return BS_ANVIL_ERR_INVALID;
    anvil_op_t *op = stream_push_op(s, BS_ANVIL_OP_PASS_END);
    if (!op) return BS_ANVIL_ERR_NOMEM;
    (void)bs_mem_copy(s->host_mem, &s->prev_ended_sig, sizeof(s->prev_ended_sig),
                      &s->open_sig, sizeof(s->open_sig));
    s->prev_ended_valid           = (s->has_open_pass && s->open_sig.valid) ? 1u : 0u;
    s->prev_ended_pass_op_idx     = s->open_pass_op_idx;
    s->prev_ended_had_color_map   = s->open_had_color_map;
    s->prev_ended_tvb_weight      = s->open_tvb_weight;
    s->prev_ended_tg_mem_bytes    = s->open_tg_mem_bytes;
    s->prev_ended_seen_non_opaque = s->open_seen_non_opaque;
    s->has_open_pass              = 0u;
    s->open_pass_op_idx           = UINT32_MAX;
    s->open_had_color_map         = 0u;
    s->open_tvb_weight            = 0u;
    s->open_tg_mem_bytes          = 0u;
    s->open_seen_non_opaque       = 0u;
    return BS_ANVIL_OK;
}

int bs_anvil_stream_rec_barrier(bs_anvil_stream_t *s) {
    if (!s) return BS_ANVIL_ERR_INVALID;
    s->prev_ended_valid = 0u;
    return stream_push_op(s, BS_ANVIL_OP_BARRIER) ? BS_ANVIL_OK : BS_ANVIL_ERR_NOMEM;
}

int bs_anvil_stream_rec_stage_barrier(bs_anvil_stream_t *s,
                                      uint32_t after_stages, uint32_t before_stages) {
    if (!s) return BS_ANVIL_ERR_INVALID;
    s->prev_ended_valid = 0u;
    anvil_op_t *op = stream_push_op(s, BS_ANVIL_OP_STAGE_BARRIER);
    if (!op) return BS_ANVIL_ERR_NOMEM;
    op->u.barrier.after_stages    = after_stages;
    op->u.barrier.before_stages   = before_stages;
    op->u.barrier.visibility_opts = 0u;
    return BS_ANVIL_OK;
}

int bs_anvil_stream_rec_intrapass_barrier(bs_anvil_stream_t *s,
                                          uint32_t after_stages, uint32_t before_stages,
                                          uint32_t visibility_opts) {
    if (!s) return BS_ANVIL_ERR_INVALID;
    anvil_op_t *op = stream_push_op(s, BS_ANVIL_OP_INTRAPASS_BARRIER);
    if (!op) return BS_ANVIL_ERR_NOMEM;
    op->u.barrier.after_stages    = after_stages;
    op->u.barrier.before_stages   = before_stages;
    op->u.barrier.visibility_opts = visibility_opts;
    return BS_ANVIL_OK;
}

int bs_anvil_stream_rec_producer_barrier(bs_anvil_stream_t *s,
                                         uint32_t after_stages, uint32_t before_queue_stages,
                                         uint32_t visibility_opts) {
    if (!s) return BS_ANVIL_ERR_INVALID;
    s->prev_ended_valid = 0u;
    anvil_op_t *op = stream_push_op(s, BS_ANVIL_OP_PRODUCER_BARRIER);
    if (!op) return BS_ANVIL_ERR_NOMEM;
    op->u.barrier.after_stages    = after_stages;
    op->u.barrier.before_stages   = before_queue_stages;
    op->u.barrier.visibility_opts = visibility_opts;
    return BS_ANVIL_OK;
}

int bs_anvil_stream_rec_blit_copy(bs_anvil_stream_t *s,
                                  const bs_anvil_blit_ids_t *ids,
                                  const struct bs_core_blit_copy *cp) {
    if (!s || !ids || !cp) return BS_ANVIL_ERR_INVALID;
    s->prev_ended_valid = 0u;
    anvil_op_t *op = stream_push_op(s, BS_ANVIL_OP_BLIT_COPY);
    if (!op) return BS_ANVIL_ERR_NOMEM;
    (void)bs_mem_copy(s->host_mem, &op->u.blit.ids, sizeof(op->u.blit.ids), ids, sizeof(*ids));
    (void)bs_mem_copy(s->host_mem, &op->u.blit.cp, sizeof(op->u.blit.cp), cp, sizeof(*cp));
    return BS_ANVIL_OK;
}

int bs_anvil_stream_rec_upload_buf(bs_anvil_stream_t *s, bs_buf_id dst_buf,
                                   uint32_t dst_offset, const void *src, uint32_t byte_size) {
    if (!s || !BS_BUF_ID_IS_VALID(dst_buf) || !src || byte_size == 0u) return BS_ANVIL_ERR_INVALID;
    uint32_t prev_arena = s->arena_used;
    uint32_t aoff = 0u;
    if (!stream_arena_append(s, src, byte_size, &aoff)) return BS_ANVIL_ERR_NOMEM;
    anvil_op_t *op = stream_push_op(s, BS_ANVIL_OP_UPLOAD_BUF);
    if (!op) {
        s->arena_used = prev_arena;
        return BS_ANVIL_ERR_NOMEM;
    }
    s->prev_ended_valid     = 0u;
    op->u.upload.dst_buf    = dst_buf;
    op->u.upload.dst_offset = dst_offset;
    op->u.upload.arena_off  = aoff;
    op->u.upload.byte_size  = byte_size;
    return BS_ANVIL_OK;
}

int bs_anvil_stream_rec_tex_bounce(bs_anvil_stream_t *s, bs_tex_id src_tex,
                                   bs_tex_id dst_tex, const struct bs_core_tex_bounce *desc) {
    if (!s || !BS_TEX_ID_IS_VALID(src_tex) || !BS_TEX_ID_IS_VALID(dst_tex) || !desc) {
        return BS_ANVIL_ERR_INVALID;
    }
    s->prev_ended_valid = 0u;
    anvil_op_t *op = stream_push_op(s, BS_ANVIL_OP_TEX_BOUNCE);
    if (!op) return BS_ANVIL_ERR_NOMEM;
    op->u.bounce.src_tex = src_tex;
    op->u.bounce.dst_tex = dst_tex;
    (void)bs_mem_copy(s->host_mem, &op->u.bounce.desc, sizeof(op->u.bounce.desc), desc, sizeof(*desc));
    return BS_ANVIL_OK;
}

int bs_anvil_stream_rec_tile_dispatch(bs_anvil_stream_t *s, bs_tile_pso_id tile_pso,
                                      uint32_t tg_mem_bytes, uint32_t tg_mem_index,
                                      uint32_t threads_w, uint32_t threads_h) {
    if (!s || !BS_TILE_PSO_ID_IS_VALID(tile_pso) || threads_w == 0u || threads_h == 0u) {
        return BS_ANVIL_ERR_INVALID;
    }
    anvil_op_t *op = stream_push_op(s, BS_ANVIL_OP_TILE_DISPATCH);
    if (!op) return BS_ANVIL_ERR_NOMEM;
    op->u.tile.tile_pso     = tile_pso;
    op->u.tile.tg_mem_bytes = tg_mem_bytes;
    op->u.tile.tg_mem_index = tg_mem_index;
    op->u.tile.threads_w    = threads_w;
    op->u.tile.threads_h    = threads_h;
    if (tg_mem_bytes > s->open_tg_mem_bytes) s->open_tg_mem_bytes = tg_mem_bytes;
    return BS_ANVIL_OK;
}

int bs_anvil_stream_rec_gen_mipmaps(bs_anvil_stream_t *s, bs_tex_id tex_id) {
    if (!s || !BS_TEX_ID_IS_VALID(tex_id)) return BS_ANVIL_ERR_INVALID;
    s->prev_ended_valid = 0u;
    anvil_op_t *op = stream_push_op(s, BS_ANVIL_OP_GEN_MIPMAPS);
    if (!op) return BS_ANVIL_ERR_NOMEM;
    op->u.gen_mips.tex_id = tex_id;
    return BS_ANVIL_OK;
}

int bs_anvil_stream_rec_unpack_tex(bs_anvil_stream_t *s, bs_cpso_id unpack_cpso,
                                   bs_buf_id src_buf, bs_buf_id pal_buf_or_null, bs_tex_id dst_tex,
                                   const bs_anvil_unpack_desc_t *desc) {
    if (!s || !desc || !BS_CPSO_ID_IS_VALID(unpack_cpso) || !BS_BUF_ID_IS_VALID(src_buf) ||
        !BS_TEX_ID_IS_VALID(dst_tex) || desc->width == 0u || desc->height == 0u || desc->fmt_kind >= 8u) {
        return BS_ANVIL_ERR_INVALID;
    }
    s->prev_ended_valid = 0u;
    anvil_op_t *op = stream_push_op(s, BS_ANVIL_OP_UNPACK_TEX);
    if (!op) return BS_ANVIL_ERR_NOMEM;
    op->u.unpack.unpack_cpso = unpack_cpso;
    op->u.unpack.src_buf     = src_buf;
    op->u.unpack.pal_buf     = pal_buf_or_null;
    op->u.unpack.dst_tex     = dst_tex;
    (void)bs_mem_copy(s->host_mem, &op->u.unpack.desc, sizeof(op->u.unpack.desc), desc, sizeof(*desc));
    return BS_ANVIL_OK;
}

int bs_anvil_stream_rec_polish_fx(bs_anvil_stream_t *s, bs_fx_id fx_id,
                                  const bs_anvil_polish_fx_ids_t *tex_ids,
                                  const struct bs_core_fx_encode *params) {
    if (!s || !BS_FX_ID_IS_VALID(fx_id) || !tex_ids || !params) return BS_ANVIL_ERR_INVALID;
    s->prev_ended_valid = 0u;
    anvil_op_t *op = stream_push_op(s, BS_ANVIL_OP_POLISH_FX);
    if (!op) return BS_ANVIL_ERR_NOMEM;
    op->u.polish.fx_id = fx_id;
    (void)bs_mem_copy(s->host_mem, &op->u.polish.tex_ids, sizeof(op->u.polish.tex_ids), tex_ids, sizeof(*tex_ids));
    (void)bs_mem_copy(s->host_mem, &op->u.polish.params, sizeof(op->u.polish.params), params, sizeof(*params));
    s->stats.polish_ops++;
    return BS_ANVIL_OK;
}

int bs_anvil_stream_rec_polish_postfx(bs_anvil_stream_t *s, uint32_t phase,
                                      const bs_anvil_polish_pfx_ids_t *tex_ids,
                                      const bs_polish_pfx_frame_desc_t *frame) {
    if (!s || !tex_ids || !frame) return BS_ANVIL_ERR_INVALID;
    s->prev_ended_valid = 0u;
    anvil_op_t *op = stream_push_op(s, BS_ANVIL_OP_POLISH_POSTFX);
    if (!op) return BS_ANVIL_ERR_NOMEM;
    op->u.postfx.phase = phase;
    (void)bs_mem_copy(s->host_mem, &op->u.postfx.tex_ids, sizeof(op->u.postfx.tex_ids), tex_ids, sizeof(*tex_ids));
    (void)bs_mem_copy(s->host_mem, &op->u.postfx.frame, sizeof(op->u.postfx.frame), frame, sizeof(*frame));
    s->stats.polish_ops++;
    return BS_ANVIL_OK;
}

int bs_anvil_stream_rec_polish_takeover(bs_anvil_stream_t *s,
                                        const bs_anvil_polish_takeover_ids_t *tex_ids,
                                        const bs_polish_pfx_takeover_desc_t *desc) {
    if (!s || !tex_ids || !desc) return BS_ANVIL_ERR_INVALID;
    s->prev_ended_valid = 0u;
    anvil_op_t *op = stream_push_op(s, BS_ANVIL_OP_POLISH_TAKEOVER);
    if (!op) return BS_ANVIL_ERR_NOMEM;
    (void)bs_mem_copy(s->host_mem, &op->u.takeover.tex_ids, sizeof(op->u.takeover.tex_ids), tex_ids, sizeof(*tex_ids));
    (void)bs_mem_copy(s->host_mem, &op->u.takeover.desc, sizeof(op->u.takeover.desc), desc, sizeof(*desc));
    s->stats.polish_ops++;
    return BS_ANVIL_OK;
}

void bs_anvil_stream_note_hsr_draw(bs_anvil_stream_t *s, uint32_t hsr_bucket) {
    if (s && hsr_bucket < 3u) s->stats.hsr_counts[hsr_bucket]++;
}

void bs_anvil_stream_set_tvb_limit(bs_anvil_stream_t *s, uint32_t max_prim_weight) {
    if (s) s->tvb_split_limit = max_prim_weight;
}

void bs_anvil_stream_note_pso_draw(bs_anvil_stream_t *s, bs_pso_id pso_id, uint32_t prim_weight) {
    if (!s) return;
    uint32_t lane = bs_anvil_pso_tbdr_lane(pso_id);
    if (lane == BS_PSO_TBDR_LANE_SPECIAL) {
        s->stats.special_draws++;
    } else {
        s->stats.hsr_counts[lane]++;
        if (lane == BS_PSO_TBDR_LANE_OPAQUE) {
            if (s->open_seen_non_opaque) s->stats.discard_interleaves++;
        } else {
            s->open_seen_non_opaque = 1u;
        }
    }
    uint32_t w = prim_weight ? prim_weight : 1u;
    uint32_t next_w = (UINT32_MAX - s->open_tvb_weight < w) ? UINT32_MAX : (s->open_tvb_weight + w);
    s->open_tvb_weight = next_w;
    if (next_w > s->stats.peak_tvb_weight) s->stats.peak_tvb_weight = next_w;
}

/* ---- Table-Driven Op-Packet Executor (0 switches!) & Submission-Order Merge [A4] ---- */

typedef int (*anvil_op_exec_fn_t)(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc,
                                  const anvil_op_t *op);

static int op_exec_pass_begin(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc, const anvil_op_t *op) {
    return bs_anvil_emit_begin_pass(s->anvil, enc, &op->u.pass_begin.desc,
                                    op->u.pass_begin.has_ext ? &op->u.pass_begin.ext : NULL,
                                    &op->u.pass_begin.ids);
}
static int op_exec_pass_end(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc, const anvil_op_t *op) {
    (void)op;
    return bs_anvil_emit_end_pass(s->anvil, enc);
}
static int op_exec_barrier(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc, const anvil_op_t *op) {
    (void)op;
    return bs_anvil_emit_barrier(s->anvil, enc);
}
static int op_exec_stage_barrier(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc, const anvil_op_t *op) {
    return bs_anvil_emit_stage_barrier(s->anvil, enc, op->u.barrier.after_stages, op->u.barrier.before_stages);
}
static int op_exec_intrapass_barrier(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc, const anvil_op_t *op) {
    return bs_anvil_emit_intrapass_barrier(s->anvil, enc, op->u.barrier.after_stages,
                                           op->u.barrier.before_stages, op->u.barrier.visibility_opts);
}
static int op_exec_producer_barrier(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc, const anvil_op_t *op) {
    return bs_anvil_emit_producer_barrier(s->anvil, enc, op->u.barrier.after_stages,
                                          op->u.barrier.before_stages, op->u.barrier.visibility_opts);
}
static int op_exec_blit_copy(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc, const anvil_op_t *op) {
    return bs_anvil_emit_blit_copy(s->anvil, enc, &op->u.blit.ids, &op->u.blit.cp);
}
static int op_exec_upload_buf(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc, const anvil_op_t *op) {
    if (!s->arena || (uint64_t)op->u.upload.arena_off + (uint64_t)op->u.upload.byte_size > (uint64_t)s->arena_used) {
        return BS_ANVIL_ERR_INVALID;
    }
    return bs_anvil_emit_upload_buf(s->anvil, enc, op->u.upload.dst_buf, op->u.upload.dst_offset,
                                    s->arena + op->u.upload.arena_off, op->u.upload.byte_size);
}
static int op_exec_tex_bounce(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc, const anvil_op_t *op) {
    if (!s->anvil->deps.cmd_vt->enc_copy_tex_bounce) return BS_ANVIL_ERR_INVALID;
    return (s->anvil->deps.cmd_vt->enc_copy_tex_bounce(enc, op->u.bounce.src_tex,
                                                       op->u.bounce.dst_tex,
                                                       &op->u.bounce.desc) == BS_CORE_OK)
               ? BS_ANVIL_OK : BS_ANVIL_ERR_INVALID;
}
static int op_exec_tile_dispatch(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc, const anvil_op_t *op) {
    return bs_anvil_emit_tile_dispatch(s->anvil, enc, op->u.tile.tile_pso, op->u.tile.tg_mem_bytes,
                                       op->u.tile.tg_mem_index, op->u.tile.threads_w, op->u.tile.threads_h);
}
static int op_exec_polish_fx(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc, const anvil_op_t *op) {
    return bs_anvil_emit_polish_fx(s->anvil, enc, op->u.polish.fx_id,
                                   &op->u.polish.tex_ids, &op->u.polish.params);
}
static int op_exec_polish_postfx(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc, const anvil_op_t *op) {
    return bs_anvil_emit_polish_postfx(s->anvil, enc, op->u.postfx.phase,
                                       &op->u.postfx.tex_ids, &op->u.postfx.frame);
}
static int op_exec_polish_takeover(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc, const anvil_op_t *op) {
    return bs_anvil_emit_polish_takeover(s->anvil, enc, &op->u.takeover.tex_ids, &op->u.takeover.desc);
}
static int op_exec_color_map(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc, const anvil_op_t *op) {
    return bs_anvil_emit_color_attachment_map(s->anvil, enc, op->u.color_map.count,
                                              op->u.color_map.count ? op->u.color_map.l2p : NULL);
}
static int op_exec_gen_mipmaps(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc, const anvil_op_t *op) {
    return bs_anvil_emit_gen_mipmaps(s->anvil, enc, op->u.gen_mips.tex_id);
}
static int op_exec_unpack_tex(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc, const anvil_op_t *op) {
    return bs_anvil_emit_unpack_tex(s->anvil, enc, op->u.unpack.unpack_cpso,
                                    op->u.unpack.src_buf, op->u.unpack.pal_buf,
                                    op->u.unpack.dst_tex, &op->u.unpack.desc);
}

static const anvil_op_exec_fn_t kAnvilOpExec[BS_ANVIL_OP_COUNT] = {
    [BS_ANVIL_OP_PASS_BEGIN]        = op_exec_pass_begin,
    [BS_ANVIL_OP_PASS_END]          = op_exec_pass_end,
    [BS_ANVIL_OP_BARRIER]           = op_exec_barrier,
    [BS_ANVIL_OP_STAGE_BARRIER]     = op_exec_stage_barrier,
    [BS_ANVIL_OP_INTRAPASS_BARRIER] = op_exec_intrapass_barrier,
    [BS_ANVIL_OP_PRODUCER_BARRIER]  = op_exec_producer_barrier,
    [BS_ANVIL_OP_BLIT_COPY]         = op_exec_blit_copy,
    [BS_ANVIL_OP_UPLOAD_BUF]        = op_exec_upload_buf,
    [BS_ANVIL_OP_TEX_BOUNCE]        = op_exec_tex_bounce,
    [BS_ANVIL_OP_TILE_DISPATCH]     = op_exec_tile_dispatch,
    [BS_ANVIL_OP_POLISH_FX]         = op_exec_polish_fx,
    [BS_ANVIL_OP_POLISH_POSTFX]     = op_exec_polish_postfx,
    [BS_ANVIL_OP_POLISH_TAKEOVER]   = op_exec_polish_takeover,
    [BS_ANVIL_OP_COLOR_MAP]         = op_exec_color_map,
    [BS_ANVIL_OP_GEN_MIPMAPS]       = op_exec_gen_mipmaps,
    [BS_ANVIL_OP_UNPACK_TEX]        = op_exec_unpack_tex,
};

int bs_anvil_stream_execute(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc) {
    if (!s || !s->anvil || !enc) return BS_ANVIL_ERR_INVALID;
    bs_anvil_stream_flush_clears(s, enc);
    for (uint32_t i = 0u; i < s->op_cnt; i++) {
        const anvil_op_t *op = &s->ops[i];
        if (op->kind >= BS_ANVIL_OP_COUNT || !kAnvilOpExec[op->kind]) return BS_ANVIL_ERR_INVALID;
        int rc = kAnvilOpExec[op->kind](s, enc, op);
        if (rc != BS_ANVIL_OK) return rc;
        s->stats.ops_executed++;
    }
    return BS_ANVIL_OK;
}

typedef struct anvil_merge_open {
    bs_core_pass_desc_t   desc;
    bs_core_pass_ext_t    ext;
    bs_anvil_pass_ids_t   ids;
    bs_pass_sig_t         sig;
    bs_anvil_fusion_plan_t next_plan;
    uint8_t               has_ext;
    uint8_t               open;
    uint8_t               map_non_id;
    uint8_t               skip_next_begin;
} anvil_merge_open_t;

static void stream_op_to_spec(const anvil_op_t *op, bs_anvil_pass_spec_t *out) {
    out->sig  = &op->u.pass_begin.sig;
    out->desc = &op->u.pass_begin.desc;
    out->ext  = op->u.pass_begin.has_ext ? &op->u.pass_begin.ext : NULL;
    out->ids  = &op->u.pass_begin.ids;
}

static uint32_t stream_trailing_pass_begin_idx(const bs_anvil_stream_t *s) {
    if (!s || s->op_cnt < 2u || s->ops[s->op_cnt - 1u].kind != BS_ANVIL_OP_PASS_END) {
        return UINT32_MAX;
    }
    for (uint32_t k = s->op_cnt - 1u; k > 0u; k--) {
        uint32_t kind = s->ops[k - 1u].kind;
        if (kind == BS_ANVIL_OP_PASS_BEGIN) return k - 1u;
        if (kind == BS_ANVIL_OP_PASS_END)   return UINT32_MAX;
    }
    return UINT32_MAX;
}

static void stream_premerge_lookahead(bs_anvil_t *anvil, bs_anvil_stream_t *const *streams,
                                      uint32_t stream_count, uint32_t cur_i,
                                      anvil_merge_open_t *st) {
    for (uint32_t k = cur_i + 1u; k < stream_count; k++) {
        const bs_anvil_stream_t *ns = streams[k];
        if (!ns || ns->op_cnt == 0u || bs_anvil_stream_has_pending_clears(ns) ||
            ns->ops[0].kind != BS_ANVIL_OP_PASS_BEGIN) {
            break;
        }
        bs_anvil_pass_spec_t cur_sp  = { &st->sig, &st->desc, st->has_ext ? &st->ext : NULL, &st->ids };
        bs_anvil_pass_spec_t next_sp;
        stream_op_to_spec(&ns->ops[0], &next_sp);
        bs_anvil_fusion_plan_t plan;
        int fk = bs_anvil_plan_pass_fusion(anvil, &cur_sp, &next_sp, BS_ANVIL_FUSE_ALLOW_UNION, &plan);
        if (fk == BS_ANVIL_FUSE_NONE) break;
        uint32_t tg = next_sp.ext ? next_sp.ext->threadgroup_memory_length : 0u;
        anvil_fusion_apply_plan(&st->desc, &st->ext, &st->ids, &st->sig, &st->has_ext,
                                next_sp.desc, next_sp.ids, tg, &plan);
        if (stream_trailing_pass_begin_idx(ns) != 0u) break;
    }
}

static int stream_merge_try_boundary(bs_anvil_t *anvil, const bs_anvil_stream_t *next_s,
                                     anvil_merge_open_t *st) {
    if (!st->open || !next_s || next_s->op_cnt == 0u ||
        bs_anvil_stream_has_pending_clears(next_s) ||
        next_s->ops[0].kind != BS_ANVIL_OP_PASS_BEGIN) {
        return 0;
    }
    bs_anvil_pass_spec_t cur_sp = { &st->sig, &st->desc, st->has_ext ? &st->ext : NULL, &st->ids };
    bs_anvil_pass_spec_t next_sp;
    stream_op_to_spec(&next_s->ops[0], &next_sp);
    bs_anvil_fusion_plan_t plan;
    int fk = bs_anvil_plan_pass_fusion(anvil, &cur_sp, &next_sp, BS_ANVIL_FUSE_LIVE_ENCODER, &plan);
    if (fk == BS_ANVIL_FUSE_NONE) return 0;
    st->skip_next_begin = 1u;
    (void)bs_mem_copy(anvil->host_mem, &st->next_plan, sizeof(st->next_plan), &plan, sizeof(plan));
    __atomic_fetch_add(&anvil->stitch_single_enc, 1ull, __ATOMIC_RELAXED);
    __atomic_fetch_add(&anvil->passes_fused, 1ull, __ATOMIC_RELAXED);
    if (fk == BS_ANVIL_FUSE_EXACT) __atomic_fetch_add(&anvil->fuse_exact_cnt, 1ull, __ATOMIC_RELAXED);
    else                           __atomic_fetch_add(&anvil->fuse_subset_cnt, 1ull, __ATOMIC_RELAXED);
    return 1;
}

static int stream_merge_exec_one(bs_anvil_t *anvil, bs_anvil_stream_t *const *streams,
                                 uint32_t stream_count, uint32_t idx,
                                 struct bs_core_cmd_enc *enc, anvil_merge_open_t *st) {
    bs_anvil_stream_t *s = streams[idx];
    if (!st->skip_next_begin) bs_anvil_stream_flush_clears(s, enc);
    uint32_t trail_b = stream_trailing_pass_begin_idx(s);
    for (uint32_t j = 0u; j < s->op_cnt; j++) {
        const anvil_op_t *op = &s->ops[j];
        if (op->kind >= BS_ANVIL_OP_COUNT || !kAnvilOpExec[op->kind]) return BS_ANVIL_ERR_INVALID;
        if (j == 0u && st->skip_next_begin && op->kind == BS_ANVIL_OP_PASS_BEGIN) {
            st->skip_next_begin = 0u;
            if (st->next_plan.needs_color_map) {
                int mrc = bs_anvil_emit_color_attachment_map(anvil, enc, st->next_plan.map_count,
                                                             st->next_plan.logical_to_physical);
                if (mrc != BS_ANVIL_OK) return mrc;
                st->map_non_id = 1u;
            } else if (st->map_non_id) {
                int mrc = bs_anvil_emit_color_attachment_map(anvil, enc, 0u, NULL);
                if (mrc != BS_ANVIL_OK) return mrc;
                st->map_non_id = 0u;
            }
            s->stats.ops_executed++;
            continue;
        }
        if (op->kind == BS_ANVIL_OP_PASS_BEGIN && j == trail_b && idx + 1u < stream_count) {
            (void)bs_mem_copy(anvil->host_mem, &st->desc, sizeof(st->desc), &op->u.pass_begin.desc, sizeof(st->desc));
            (void)bs_mem_copy(anvil->host_mem, &st->ext,  sizeof(st->ext),  &op->u.pass_begin.ext,  sizeof(st->ext));
            (void)bs_mem_copy(anvil->host_mem, &st->ids,  sizeof(st->ids),  &op->u.pass_begin.ids,  sizeof(st->ids));
            (void)bs_mem_copy(anvil->host_mem, &st->sig,  sizeof(st->sig),  &op->u.pass_begin.sig,  sizeof(st->sig));
            st->has_ext    = op->u.pass_begin.has_ext;
            st->open       = 1u;
            st->map_non_id = 0u;
            stream_premerge_lookahead(anvil, streams, stream_count, idx, st);
            int rc = bs_anvil_emit_begin_pass(anvil, enc, &st->desc,
                                              st->has_ext ? &st->ext : NULL, &st->ids);
            if (rc != BS_ANVIL_OK) return rc;
            s->stats.ops_executed++;
            continue;
        }
        if (op->kind == BS_ANVIL_OP_PASS_END && j + 1u == s->op_cnt &&
            idx + 1u < stream_count && stream_merge_try_boundary(anvil, streams[idx + 1u], st)) {
            s->stats.ops_executed++;
            continue;
        }
        int rc = kAnvilOpExec[op->kind](s, enc, op);
        if (rc != BS_ANVIL_OK) return rc;
        if (op->kind == BS_ANVIL_OP_PASS_END) { st->open = 0u; st->map_non_id = 0u; }
        else if (op->kind == BS_ANVIL_OP_COLOR_MAP) st->map_non_id = (op->u.color_map.count > 0u) ? 1u : 0u;
        s->stats.ops_executed++;
    }
    return BS_ANVIL_OK;
}

int bs_anvil_merge_streams(bs_anvil_t *anvil, bs_anvil_stream_t *const *streams,
                           uint32_t stream_count, struct bs_core_cmd_enc *enc) {
    if (!anvil || !enc || (!streams && stream_count > 0u)) return BS_ANVIL_ERR_INVALID;
    for (uint32_t i = 0u; i < stream_count; i++) {
        if (!streams[i] || streams[i]->anvil != anvil) return BS_ANVIL_ERR_INVALID;
    }
    anvil_merge_open_t st;
    (void)bs_mem_zero(anvil->host_mem, &st, sizeof(st));
    for (uint32_t i = 0u; i < stream_count; i++) {
        int rc = stream_merge_exec_one(anvil, streams, stream_count, i, enc, &st);
        if (rc != BS_ANVIL_OK) return rc;
        __atomic_fetch_add(&anvil->streams_merged, 1ull, __ATOMIC_RELAXED);
    }
    return BS_ANVIL_OK;
}

static int stream_op_is_non_render(uint32_t kind) {
    return (kind != BS_ANVIL_OP_PASS_BEGIN && kind != BS_ANVIL_OP_PASS_END &&
            kind != BS_ANVIL_OP_INTRAPASS_BARRIER && kind != BS_ANVIL_OP_TILE_DISPATCH &&
            kind != BS_ANVIL_OP_COLOR_MAP) ? 1 : 0;
}

static void stream_analyze_parallel(const bs_anvil_stream_t *s,
                                    bs_anvil_parallel_pass_info_t *out_info,
                                    uint32_t *out_first, uint32_t *out_last) {
    (void)bs_mem_zero(NULL, out_info, sizeof(*out_info));
    uint32_t first_b = UINT32_MAX, last_b = UINT32_MAX, last_e = UINT32_MAX, pass_cnt = 0u;
    if (bs_anvil_stream_has_pending_clears(s)) {
        out_info->seg_flags |= BS_ANVIL_PAR_SEG_HAS_PRIOR_NON_RENDER;
    }
    for (uint32_t j = 0u; j < s->op_cnt; j++) {
        uint32_t kind = s->ops[j].kind;
        if (kind == BS_ANVIL_OP_PASS_BEGIN) {
            if (first_b == UINT32_MAX) first_b = j;
            last_b = j;
            last_e = UINT32_MAX;
            pass_cnt++;
        } else if (kind == BS_ANVIL_OP_PASS_END) {
            last_e = j;
        } else if (stream_op_is_non_render(kind)) {
            if (first_b == UINT32_MAX) out_info->seg_flags |= BS_ANVIL_PAR_SEG_HAS_PRIOR_NON_RENDER;
            else if (last_e != UINT32_MAX) out_info->seg_flags |= BS_ANVIL_PAR_SEG_HAS_TRAIL_NON_RENDER;
        }
    }
    if (pass_cnt > 1u) out_info->seg_flags |= BS_ANVIL_PAR_SEG_MULTI_PASS;
    if (first_b != UINT32_MAX) stream_op_to_spec(&s->ops[first_b], &out_info->first_pass);
    if (last_b  != UINT32_MAX) stream_op_to_spec(&s->ops[last_b],  &out_info->last_pass);
    *out_first = first_b;
    *out_last  = last_b;
}

static void stream_build_chain_canon(bs_mem_t *hm,
                                     const anvil_op_t *start_op,
                                     const anvil_op_t *end_op,
                                     bs_core_pass_desc_t *out_desc,
                                     bs_core_pass_ext_t *out_ext,
                                     uint8_t *out_has_ext) {
    /* Metal 4 Commit Validation requires every CB in a Suspending->Resuming chain to pass
     * an equal MTL4RenderPassDescriptor: load/clear comes from chain start, final store from end. */
    (void)bs_mem_copy(hm, out_desc, sizeof(*out_desc), &start_op->u.pass_begin.desc, sizeof(*out_desc));
    out_desc->store_action       = end_op->u.pass_begin.desc.store_action;
    out_desc->depth_store_action = end_op->u.pass_begin.desc.depth_store_action;
    uint32_t ec = (out_desc->extra_color_count < BS_ABI_MAX_COLOR_ATTS)
                      ? out_desc->extra_color_count : (BS_ABI_MAX_COLOR_ATTS - 1u);
    for (uint32_t ei = 0u; ei < ec; ei++) {
        out_desc->extra_colors[ei].store_action = end_op->u.pass_begin.desc.extra_colors[ei].store_action;
    }
    if (start_op->u.pass_begin.has_ext) {
        (void)bs_mem_copy(hm, out_ext, sizeof(*out_ext), &start_op->u.pass_begin.ext, sizeof(*out_ext));
        *out_has_ext = 1u;
    } else {
        (void)bs_mem_zero(hm, out_ext, sizeof(*out_ext));
        *out_has_ext = 0u;
    }
}

static int stream_exec_parallel_one(bs_anvil_stream_t *s, struct bs_core_cmd_enc *enc,
                                    uint32_t first_b, uint32_t last_b, uint32_t enc_opts,
                                    const bs_core_pass_desc_t *canon_first_d,
                                    const bs_core_pass_ext_t *canon_first_x,
                                    const bs_core_pass_desc_t *canon_last_d,
                                    const bs_core_pass_ext_t *canon_last_x) {
    bs_anvil_stream_flush_clears(s, enc);
    for (uint32_t j = 0u; j < s->op_cnt; j++) {
        const anvil_op_t *op = &s->ops[j];
        if (op->kind >= BS_ANVIL_OP_COUNT || !kAnvilOpExec[op->kind]) return BS_ANVIL_ERR_INVALID;
        uint32_t pass_opt = 0u;
        if (j == first_b) pass_opt |= (enc_opts & BS_CORE_PASS_OPT_RESUMING);
        if (j == last_b)  pass_opt |= (enc_opts & BS_CORE_PASS_OPT_SUSPENDING);
        int rc;
        if (op->kind == BS_ANVIL_OP_PASS_BEGIN && pass_opt != 0u) {
            const bs_core_pass_desc_t *use_d =
                (j == first_b && canon_first_d) ? canon_first_d
                : ((j == last_b && canon_last_d) ? canon_last_d : &op->u.pass_begin.desc);
            const bs_core_pass_ext_t *use_x =
                (j == first_b && canon_first_x) ? canon_first_x
                : ((j == last_b && canon_last_x) ? canon_last_x
                   : (op->u.pass_begin.has_ext ? &op->u.pass_begin.ext : NULL));
            bs_core_pass_ext_t loc_ext;
            if (use_x) (void)bs_mem_copy(s->host_mem, &loc_ext, sizeof(loc_ext), use_x, sizeof(loc_ext));
            else       (void)bs_mem_zero(s->host_mem, &loc_ext, sizeof(loc_ext));
            loc_ext.render_encoder_options = pass_opt;
            rc = bs_anvil_emit_begin_pass(s->anvil, enc, use_d, &loc_ext, &op->u.pass_begin.ids);
        } else {
            rc = kAnvilOpExec[op->kind](s, enc, op);
        }
        if (rc != BS_ANVIL_OK) return rc;
        s->stats.ops_executed++;
    }
    return BS_ANVIL_OK;
}

static void stream_record_par_stats(bs_anvil_t *anvil, const bs_anvil_parallel_pass_info_t *infos,
                                    const uint32_t *opts, uint32_t count) {
    uint64_t chains = 0ull, cbs = 0ull, rej = 0ull;
    for (uint32_t i = 0u; i < count; i++) {
        if (opts[i] != 0u) cbs++;
        if ((opts[i] & BS_CORE_PASS_OPT_SUSPENDING) != 0u &&
            (opts[i] & BS_CORE_PASS_OPT_RESUMING) == 0u) {
            chains++;
        }
        if (i + 1u < count && infos[i].last_pass.sig && infos[i + 1u].first_pass.sig &&
            (opts[i] & BS_CORE_PASS_OPT_SUSPENDING) == 0u) {
            rej++;
        }
    }
    if (chains) __atomic_fetch_add(&anvil->stitch_par_chains, chains, __ATOMIC_RELAXED);
    if (cbs)    __atomic_fetch_add(&anvil->stitch_par_cbs, cbs, __ATOMIC_RELAXED);
    if (rej)    __atomic_fetch_add(&anvil->stitch_par_rejected, rej, __ATOMIC_RELAXED);
}

static int stream_run_parallel_batch(bs_anvil_t *anvil, bs_anvil_stream_t *const *streams,
                                     struct bs_core_cmd_enc *const *encs, uint32_t count,
                                     const uint32_t *first_b, const uint32_t *last_b,
                                     const uint32_t *opts) {
    bs_core_pass_desc_t chain_d;
    bs_core_pass_ext_t  chain_x;
    uint8_t chain_has_x = 0u, in_chain = 0u;
    for (uint32_t i = 0u; i < count; i++) {
        bs_core_pass_desc_t next_d;
        bs_core_pass_ext_t  next_x;
        uint8_t next_has_x = 0u;
        const bs_core_pass_desc_t *cf_d = NULL, *cl_d = NULL;
        const bs_core_pass_ext_t  *cf_x = NULL, *cl_x = NULL;
        if ((opts[i] & BS_CORE_PASS_OPT_RESUMING) != 0u && in_chain) {
            cf_d = &chain_d;
            cf_x = chain_has_x ? &chain_x : NULL;
            if ((opts[i] & BS_CORE_PASS_OPT_SUSPENDING) != 0u && first_b[i] == last_b[i]) {
                cl_d = cf_d; cl_x = cf_x;
            }
        }
        if ((opts[i] & BS_CORE_PASS_OPT_SUSPENDING) != 0u && cl_d == NULL) {
            uint32_t ce = i + 1u;
            while (ce + 1u < count && (opts[ce] & BS_CORE_PASS_OPT_SUSPENDING) != 0u &&
                   first_b[ce] == last_b[ce]) {
                ce++;
            }
            stream_build_chain_canon(anvil->host_mem, &streams[i]->ops[last_b[i]],
                                     &streams[ce]->ops[first_b[ce]], &next_d, &next_x, &next_has_x);
            cl_d = &next_d;
            cl_x = next_has_x ? &next_x : NULL;
            (void)bs_mem_copy(anvil->host_mem, &chain_d, sizeof(chain_d), &next_d, sizeof(next_d));
            (void)bs_mem_copy(anvil->host_mem, &chain_x, sizeof(chain_x), &next_x, sizeof(next_x));
            chain_has_x = next_has_x;
            in_chain    = 1u;
        } else if ((opts[i] & BS_CORE_PASS_OPT_SUSPENDING) == 0u) {
            in_chain = 0u;
        }
        int rc = stream_exec_parallel_one(streams[i], encs[i], first_b[i], last_b[i],
                                          opts[i], cf_d, cf_x, cl_d, cl_x);
        if (rc != BS_ANVIL_OK) return rc;
        __atomic_fetch_add(&anvil->streams_merged, 1ull, __ATOMIC_RELAXED);
    }
    return BS_ANVIL_OK;
}

int bs_anvil_merge_streams_parallel(bs_anvil_t *anvil, bs_anvil_stream_t *const *streams,
                                    struct bs_core_cmd_enc *const *encs, uint32_t count) {
    if (!anvil || (count > 0u && (!streams || !encs))) return BS_ANVIL_ERR_INVALID;
    if (count == 0u) return BS_ANVIL_OK;
    for (uint32_t i = 0u; i < count; i++) {
        if (!streams[i] || streams[i]->anvil != anvil || !encs[i]) return BS_ANVIL_ERR_INVALID;
    }
    if (count == 1u) {
        int rc = bs_anvil_stream_execute(streams[0], encs[0]);
        if (rc == BS_ANVIL_OK) __atomic_fetch_add(&anvil->streams_merged, 1ull, __ATOMIC_RELAXED);
        return rc;
    }
    bs_anvil_parallel_pass_info_t s_infos[64];
    uint32_t s_first[64], s_last[64], s_opts[64];
    bs_anvil_parallel_pass_info_t *infos = s_infos;
    uint32_t *first_b = s_first, *last_b = s_last, *opts = s_opts;
    if (count > 64u) {
        infos   = (bs_anvil_parallel_pass_info_t *)bs_mem_host_alloc(anvil->host_mem, (uint64_t)count * sizeof(*infos), 16u);
        first_b = (uint32_t *)bs_mem_host_alloc(anvil->host_mem, (uint64_t)count * sizeof(uint32_t), 16u);
        last_b  = (uint32_t *)bs_mem_host_alloc(anvil->host_mem, (uint64_t)count * sizeof(uint32_t), 16u);
        opts    = (uint32_t *)bs_mem_host_alloc(anvil->host_mem, (uint64_t)count * sizeof(uint32_t), 16u);
        if (!infos || !first_b || !last_b || !opts) {
            bs_mem_host_free(anvil->host_mem, infos);
            bs_mem_host_free(anvil->host_mem, first_b);
            bs_mem_host_free(anvil->host_mem, last_b);
            bs_mem_host_free(anvil->host_mem, opts);
            return BS_ANVIL_ERR_NOMEM;
        }
    }
    for (uint32_t i = 0u; i < count; i++) {
        stream_analyze_parallel(streams[i], &infos[i], &first_b[i], &last_b[i]);
    }
    (void)bs_anvil_plan_parallel_stitch(anvil, infos, count, opts);
    stream_record_par_stats(anvil, infos, opts, count);
    int rc = stream_run_parallel_batch(anvil, streams, encs, count, first_b, last_b, opts);
    if (count > 64u) {
        bs_mem_host_free(anvil->host_mem, infos);
        bs_mem_host_free(anvil->host_mem, first_b);
        bs_mem_host_free(anvil->host_mem, last_b);
        bs_mem_host_free(anvil->host_mem, opts);
    }
    return rc;
}
