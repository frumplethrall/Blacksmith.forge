/*
 * Blacksmith/anvil/src/bs_anvil.c
 * Spine Box: Anvil — Shared Format Tables, P3b Texture Registry, Option A Placement Heap Pool,
 * TBDR Optimizer, and Direct Timeline Emitters (Rev 25 Kind 9).
 *
 * Pure C23 — ZERO Metal, ObjC, bs_core.h, bs_mem.h, bs_core_resource_contract.h, bs_core_shader_contract.h.
 * Zero per-frame recording state on bs_anvil_t [A4]; zero switches > 6 cases (table-driven formats).
 */
#include "bs_anvil_internal.h"

/* ---- Table-Driven O(1) Metal Pixel Format Facts (0 switches, 0 scans!) ---- */

typedef struct anvil_comp_info {
    uint8_t bytes;
    uint8_t bw;
    uint8_t bh;
} anvil_comp_info_t;

static constexpr anvil_comp_info_t kAnvilCompInfo[256] = {
    /* BC1..BC7 (4x4) */
    [130] = {  8u,  4u,  4u }, [131] = {  8u,  4u,  4u }, [140] = {  8u,  4u,  4u }, [141] = {  8u,  4u,  4u },
    [132] = { 16u,  4u,  4u }, [133] = { 16u,  4u,  4u }, [134] = { 16u,  4u,  4u }, [135] = { 16u,  4u,  4u },
    [142] = { 16u,  4u,  4u }, [143] = { 16u,  4u,  4u }, [150] = { 16u,  4u,  4u }, [151] = { 16u,  4u,  4u },
    [152] = { 16u,  4u,  4u }, [153] = { 16u,  4u,  4u },
    /* EAC / ETC2 (4x4) */
    [170] = {  8u,  4u,  4u }, [172] = {  8u,  4u,  4u }, [174] = { 16u,  4u,  4u }, [176] = { 16u,  4u,  4u },
    [178] = { 16u,  4u,  4u }, [179] = { 16u,  4u,  4u }, [180] = {  8u,  4u,  4u }, [181] = {  8u,  4u,  4u },
    [182] = {  8u,  4u,  4u }, [183] = {  8u,  4u,  4u },
    /* ASTC sRGB (186..200, skipping 191) */
    [186] = { 16u,  4u,  4u }, [187] = { 16u,  5u,  4u }, [188] = { 16u,  5u,  5u }, [189] = { 16u,  6u,  5u },
    [190] = { 16u,  6u,  6u }, [192] = { 16u,  8u,  5u }, [193] = { 16u,  8u,  6u }, [194] = { 16u,  8u,  8u },
    [195] = { 16u, 10u,  5u }, [196] = { 16u, 10u,  6u }, [197] = { 16u, 10u,  8u }, [198] = { 16u, 10u, 10u },
    [199] = { 16u, 12u, 10u }, [200] = { 16u, 12u, 12u },
    /* ASTC LDR (204..218, skipping 209) */
    [204] = { 16u,  4u,  4u }, [205] = { 16u,  5u,  4u }, [206] = { 16u,  5u,  5u }, [207] = { 16u,  6u,  5u },
    [208] = { 16u,  6u,  6u }, [210] = { 16u,  8u,  5u }, [211] = { 16u,  8u,  6u }, [212] = { 16u,  8u,  8u },
    [213] = { 16u, 10u,  5u }, [214] = { 16u, 10u,  6u }, [215] = { 16u, 10u,  8u }, [216] = { 16u, 10u, 10u },
    [217] = { 16u, 12u, 10u }, [218] = { 16u, 12u, 12u },
    /* ASTC HDR (222..236, skipping 227) */
    [222] = { 16u,  4u,  4u }, [223] = { 16u,  5u,  4u }, [224] = { 16u,  5u,  5u }, [225] = { 16u,  6u,  5u },
    [226] = { 16u,  6u,  6u }, [228] = { 16u,  8u,  5u }, [229] = { 16u,  8u,  6u }, [230] = { 16u,  8u,  8u },
    [231] = { 16u, 10u,  5u }, [232] = { 16u, 10u,  6u }, [233] = { 16u, 10u,  8u }, [234] = { 16u, 10u, 10u },
    [235] = { 16u, 12u, 10u }, [236] = { 16u, 12u, 12u },
};

/* O(1) uncompressed MTLPixelFormat byte-per-pixel table (replaces legacy 53-case switch). */
static constexpr uint8_t kAnvilFmtBpp[256] = {
    [1] = 1u,   [10] = 1u,  [11] = 1u,  [12] = 1u,  [13] = 1u,  [14] = 1u,
    [20] = 2u,  [22] = 2u,  [23] = 2u,  [24] = 2u,  [25] = 2u,
    [30] = 2u,  [31] = 2u,  [32] = 2u,  [33] = 2u,  [34] = 2u,
    [40] = 2u,  [41] = 2u,  [42] = 2u,  [43] = 2u,  [250] = 2u,
    [45] = 3u,  [46] = 3u,  [47] = 3u,  [48] = 3u,
    [53] = 4u,  [54] = 4u,  [55] = 4u,
    [60] = 4u,  [62] = 4u,  [63] = 4u,  [64] = 4u,  [65] = 4u,
    [70] = 4u,  [71] = 4u,  [72] = 4u,  [73] = 4u,  [74] = 4u,
    [80] = 4u,  [81] = 4u,  [90] = 4u,  [91] = 4u,  [92] = 4u,  [93] = 4u,  [94] = 4u,  [252] = 4u,
    [95] = 6u,  [96] = 6u,  [97] = 6u,  [98] = 6u,  [99] = 6u,
    [103] = 8u, [104] = 8u, [105] = 8u,
    [110] = 8u, [112] = 8u, [113] = 8u, [114] = 8u, [115] = 8u,
    [120] = 12u, [121] = 12u, [122] = 12u,
    [123] = 16u, [124] = 16u, [125] = 16u,
};

/* O(1) sRGB -> linear MTLPixelFormat mapping table (0 = unchanged). */
static constexpr uint8_t kAnvilStripSrgb[256] = {
    [11] = 10u,   [31] = 30u,   [71] = 70u,   [81] = 80u,
    [131] = 130u, [133] = 132u, [135] = 134u, [153] = 152u,
    [179] = 178u, [181] = 180u, [183] = 182u,
    [186] = 204u, [187] = 205u, [188] = 206u, [189] = 207u, [190] = 208u,
    [192] = 210u, [193] = 211u, [194] = 212u, [195] = 213u, [196] = 214u,
    [197] = 215u, [198] = 216u, [199] = 217u, [200] = 218u,
};

uint32_t bs_anvil_fmt_block_info(uint32_t mtl_fmt, uint32_t *out_bw, uint32_t *out_bh) {
    if (mtl_fmt < 256u && kAnvilCompInfo[mtl_fmt].bytes != 0u) {
        const anvil_comp_info_t c = kAnvilCompInfo[mtl_fmt];
        if (out_bw) *out_bw = c.bw;
        if (out_bh) *out_bh = c.bh;
        return c.bytes;
    }
    if (out_bw) *out_bw = 1u;
    if (out_bh) *out_bh = 1u;
    return 0u;
}

uint32_t bs_anvil_fmt_bpp(uint32_t mtl_fmt) {
    return (mtl_fmt < 256u) ? (uint32_t)kAnvilFmtBpp[mtl_fmt] : 0u;
}

uint32_t bs_anvil_fmt_strip_srgb(uint32_t mtl_fmt) {
    if (mtl_fmt < 256u && kAnvilStripSrgb[mtl_fmt] != 0u) {
        return (uint32_t)kAnvilStripSrgb[mtl_fmt];
    }
    return mtl_fmt;
}

int bs_anvil_pass_sig_can_fuse(const bs_pass_sig_t *a, const bs_pass_sig_t *b) {
    if (!a || !b || !a->valid || !b->valid) return 0;
    if (a->hash != 0ull && b->hash != 0ull && a->hash != b->hash) return 0;
    if (a->sample_count != b->sample_count || a->depth_fmt != b->depth_fmt ||
        a->stencil_fmt != b->stencil_fmt || a->no_rast != b->no_rast) {
        return 0;
    }
    for (uint32_t i = 0u; i < BS_ABI_MAX_COLOR_ATTS; i++) {
        if (a->color_fmts[i] != b->color_fmts[i]) return 0;
    }
    return 1;
}

static uint32_t anvil_color_bpp_per_sample(const bs_pass_sig_t *sig) {
    uint32_t bpp = 0u;
    for (uint32_t i = 0u; i < BS_ABI_MAX_COLOR_ATTS; i++) {
        if (sig->color_fmts[i] != 0u) {
            uint32_t fmt = (uint32_t)sig->color_fmts[i];
            /* Apple Silicon TBDR unpacks RGB10A2Uint (91) to 8 B/sample in on-chip tile SRAM. */
            uint32_t c = (fmt == 91u) ? 8u : bs_anvil_fmt_bpp(fmt);
            bpp += (c > 0u) ? c : 4u;
        }
    }
    return bpp;
}

uint32_t bs_anvil_imageblock_bpp(const bs_pass_sig_t *sig) {
    if (!sig || !sig->valid) return 0u;
    uint32_t samples = sig->sample_count ? (uint32_t)sig->sample_count : 1u;
    return anvil_color_bpp_per_sample(sig) * samples;
}

static int anvil_tile_budget_fits_limits(const bs_pass_sig_t *sig, uint32_t tg_mem_bytes,
                                         uint32_t max_tile_ib, uint32_t max_bpp,
                                         uint32_t *out_tile_bytes) {
    if (out_tile_bytes) *out_tile_bytes = 0u;
    if (!sig || !sig->valid) return 0;
    if (max_tile_ib == 0u) max_tile_ib = BS_ANVIL_MAX_TILE_IB;
    if (max_bpp == 0u)     max_bpp     = BS_ANVIL_MAX_COLOR_BPP_PER_SAMPLE;
    static constexpr uint32_t kAnvilTilePxSizes[3] = { 1024u, 512u, 256u };
    uint32_t samples        = sig->sample_count ? (uint32_t)sig->sample_count : 1u;
    uint32_t per_sample_bpp = anvil_color_bpp_per_sample(sig);
    uint64_t total_bpp      = (uint64_t)per_sample_bpp * (uint64_t)samples;
    uint64_t best_bytes     = (uint64_t)kAnvilTilePxSizes[2] * total_bpp + (uint64_t)tg_mem_bytes;
    int      fits_tile      = 0;
    for (uint32_t t = 0u; t < 3u; t++) {
        uint64_t tb = (uint64_t)kAnvilTilePxSizes[t] * total_bpp + (uint64_t)tg_mem_bytes;
        if (tb <= (uint64_t)max_tile_ib) {
            best_bytes = tb;
            fits_tile  = 1;
            break;
        }
    }
    if (out_tile_bytes) {
        *out_tile_bytes = (best_bytes > (uint64_t)UINT32_MAX) ? UINT32_MAX : (uint32_t)best_bytes;
    }
    if (per_sample_bpp > max_bpp) return 0;
    return fits_tile;
}

int bs_anvil_tile_budget_fits(const bs_pass_sig_t *sig, uint32_t tg_mem_bytes,
                              uint32_t *out_tile_bytes) {
    return anvil_tile_budget_fits_limits(sig, tg_mem_bytes,
                                         BS_ANVIL_MAX_TILE_IB, BS_ANVIL_MAX_COLOR_BPP_PER_SAMPLE,
                                         out_tile_bytes);
}

int bs_anvil_tile_budget_fits_for(const bs_anvil_t *a, const bs_pass_sig_t *sig,
                                  uint32_t tg_mem_bytes, uint32_t *out_tile_bytes) {
    uint32_t max_tile = (a && a->cfg.max_tile_mem_bytes)
                            ? a->cfg.max_tile_mem_bytes : BS_ANVIL_MAX_TILE_IB;
    uint32_t max_bpp  = (a && a->cfg.max_color_bpp_per_sample)
                            ? a->cfg.max_color_bpp_per_sample : BS_ANVIL_MAX_COLOR_BPP_PER_SAMPLE;
    return anvil_tile_budget_fits_limits(sig, tg_mem_bytes, max_tile, max_bpp, out_tile_bytes);
}

int bs_anvil_pass_sig_can_fuse_ex(const bs_pass_sig_t *a, const bs_pass_sig_t *b,
                                  uint32_t tg_mem_bytes) {
    return bs_anvil_pass_sig_can_fuse(a, b) && bs_anvil_tile_budget_fits(b, tg_mem_bytes, NULL);
}

uint32_t bs_anvil_hsr_bucket(int blend_enabled, int alpha_test_or_discard, int depth_write) {
    (void)depth_write;
    if (blend_enabled) return BS_ANVIL_HSR_TRANSPARENT;
    if (alpha_test_or_discard) return BS_ANVIL_HSR_ALPHA_TEST;
    return BS_ANVIL_HSR_OPAQUE;
}

uint32_t bs_anvil_pso_tbdr_lane(bs_pso_id pso_id) {
    return BS_PSO_ID_TBDR_LANE(pso_id);
}

/* ---- Shared P3b Texture Registry Helpers ---- */

static uint64_t anvil_map_load(const bs_anvil_t *a, uint32_t slot) {
    return __atomic_load_n(&a->slots[slot].map, __ATOMIC_ACQUIRE);
}

static void anvil_map_store(bs_anvil_t *a, uint32_t slot, uint32_t phys, uint32_t gen, bs_tex_id tid) {
    anvil_tex_slot_t *sl = &a->slots[slot];
    uint64_t v = (phys == 0u) ? 0ull : (((uint64_t)gen << 32) | (uint64_t)phys);
    uint64_t t = (phys == 0u) ? 0ull : tid.raw;
    uint32_t s = __atomic_load_n(&sl->seq, __ATOMIC_RELAXED);
    __atomic_store_n(&sl->seq, s + 1u, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n(&sl->tid, t, __ATOMIC_RELAXED);
    __atomic_store_n(&sl->map, v, __ATOMIC_RELAXED);
    __atomic_store_n(&sl->seq, s + 2u, __ATOMIC_RELEASE);
}

static void anvil_map_read_consistent(const bs_anvil_t *a, uint32_t slot, uint64_t *out_v, bs_tex_id *out_tid) {
    const anvil_tex_slot_t *sl = &a->slots[slot];
    for (;;) {
        uint32_t s0 = __atomic_load_n(&sl->seq, __ATOMIC_ACQUIRE);
        if (s0 & 1u) continue;
        uint64_t v = __atomic_load_n(&sl->map, __ATOMIC_RELAXED);
        uint64_t t = __atomic_load_n(&sl->tid, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t s1 = __atomic_load_n(&sl->seq, __ATOMIC_RELAXED);
        if (s0 == s1) {
            *out_v       = v;
            out_tid->raw = t;
            return;
        }
    }
}

static uint32_t anvil_map_phys(uint64_t v) { return (uint32_t)(v & 0xFFFFFFFFull); }
static uint32_t anvil_map_gen(uint64_t v)  { return (uint32_t)(v >> 32); }

static void anvil_heap_teardown_locked(bs_anvil_t *a, uint64_t retire_serial) {
    if (!a || !a->deps.res || !a->deps.mem_vt) return;
    for (uint32_t i = 0u; i < a->heap_res_cnt; i++) {
        const anvil_heap_res_t *r = &a->heap_res[i];
        if (r->handle_raw == 0ull) continue;
        if (r->is_tex && a->deps.mem_vt->destroy_tex) {
            bs_tex_id tid = { r->handle_raw };
            a->deps.mem_vt->destroy_tex(a->deps.res, tid, retire_serial);
        } else if (!r->is_tex && a->deps.mem_vt->destroy_buf) {
            bs_buf_id bid = { r->handle_raw };
            a->deps.mem_vt->destroy_buf(a->deps.res, bid, retire_serial);
        }
    }
    if (a->heap_ready && BS_HEAP_ID_IS_VALID(a->heap_id) && a->deps.mem_vt->destroy_heap) {
        a->deps.mem_vt->destroy_heap(a->deps.res, a->heap_id, retire_serial);
    }
    a->heap_res_cnt = 0u;
    a->heap_ready   = 0u;
    a->heap_id.raw  = 0ull;
}

static void anvil_heap_track_locked(bs_anvil_t *a, uint8_t is_tex, uint64_t handle_raw) {
    if (!a || handle_raw == 0ull) return;
    for (uint32_t i = 0u; i < a->heap_res_cnt; i++) {
        if (a->heap_res[i].handle_raw == handle_raw && a->heap_res[i].is_tex == is_tex) return;
    }
    if (a->heap_res_cnt >= a->heap_res_cap) {
        uint32_t ncap = a->heap_res_cap ? (a->heap_res_cap * 2u) : 16u;
        anvil_heap_res_t *nr = (anvil_heap_res_t *)bs_mem_host_realloc(
            a->host_mem, a->heap_res, (uint64_t)ncap * sizeof(*nr), 16u);
        if (!nr) return;
        a->heap_res     = nr;
        a->heap_res_cap = ncap;
    }
    a->heap_res[a->heap_res_cnt++] = (anvil_heap_res_t){ is_tex, { 0 }, handle_raw };
}

static void anvil_heap_untrack_locked(bs_anvil_t *a, uint8_t is_tex, uint64_t handle_raw) {
    if (!a || handle_raw == 0ull) return;
    for (uint32_t i = 0u; i < a->heap_res_cnt; i++) {
        if (a->heap_res[i].handle_raw == handle_raw && a->heap_res[i].is_tex == is_tex) {
            a->heap_res[i] = a->heap_res[--a->heap_res_cnt];
            return;
        }
    }
}

/* ---- Lifecycle & Stats ---- */

bs_anvil_t *bs_anvil_create(const bs_anvil_deps_t *deps, const bs_anvil_cfg_t *cfg) {
    if (!deps || !deps->res || !deps->mem_vt || !deps->cmd || !deps->cmd_vt) return NULL;
    if (deps->mem_vt->abi_version != BS_CORE_MEMORY_CONTRACT_ABI_V1 ||
        deps->cmd_vt->abi_version != BS_CORE_CMD_CONTRACT_ABI_V1) {
        return NULL;
    }
    if (deps->polish_vt && deps->polish_vt->abi_version != BS_CORE_POLISH_CONTRACT_ABI_V1) {
        return NULL;
    }
    bs_anvil_t *a = (bs_anvil_t *)bs_mem_host_calloc(deps->host_mem, 1u, sizeof(*a));
    if (!a) return NULL;
    a->deps         = *deps;
    a->host_mem     = deps->host_mem;
    a->cleared_lock = (bs_lock_t)BS_LOCK_INIT;
    a->heap_lock    = (bs_lock_t)BS_LOCK_INIT;
    a->frame_seq    = 1u;
    if (cfg) a->cfg = *cfg;
    if (a->cfg.max_tile_mem_bytes == 0u)       a->cfg.max_tile_mem_bytes       = BS_ANVIL_MAX_TILE_IB;
    if (a->cfg.max_color_bpp_per_sample == 0u) a->cfg.max_color_bpp_per_sample = BS_ANVIL_MAX_COLOR_BPP_PER_SAMPLE;
    return a;
}

void bs_anvil_destroy(bs_anvil_t *a, uint64_t retire_serial) {
    if (!a) return;
    bs_lock_lock(&a->heap_lock);
    anvil_heap_teardown_locked(a, retire_serial);
    bs_lock_unlock(&a->heap_lock);
    bs_mem_t *hm = a->host_mem;
    bs_mem_host_free(hm, a->heap_res);
    a->heap_res = NULL;
    bs_mem_host_free(hm, a);
}

static void anvil_flush_nibbler_counters(bs_anvil_t *a) {
    if (!a || !a->deps.nibbler || bs_nibbler_get_mode(a->deps.nibbler) != BS_NIBBLER_CAPTURE) return;
    static const char *const kNames[6] = {
        "rg_loads_elided", "rg_stores_elided", "rg_passes_fused",
        "rg_p3b_swaps", "rg_bounces", "rg_fusion_splits"
    };
    uint64_t cur[6] = {
        __atomic_load_n(&a->tbdr_loads_elided, __ATOMIC_RELAXED),
        __atomic_load_n(&a->tbdr_stores_elided, __ATOMIC_RELAXED),
        __atomic_load_n(&a->passes_fused, __ATOMIC_RELAXED),
        __atomic_load_n(&a->p3b_swaps, __ATOMIC_RELAXED),
        __atomic_load_n(&a->cross_fmt_bounces, __ATOMIC_RELAXED),
        __atomic_load_n(&a->fusion_splits_tbdr, __ATOMIC_RELAXED)
    };
    for (uint32_t i = 0u; i < 6u; i++) {
        if (cur[i] > a->nib_prev[i]) {
            bs_nibbler_add_counter(a->deps.nibbler, "engine.rg", kNames[i], cur[i] - a->nib_prev[i]);
            a->nib_prev[i] = cur[i];
        }
    }
}

void bs_anvil_end_frame(bs_anvil_t *a) {
    if (!a) return;
    __atomic_fetch_add(&a->frame_seq, 1u, __ATOMIC_RELAXED);
    anvil_flush_nibbler_counters(a);
    if (__atomic_load_n(&a->cleared_cnt, __ATOMIC_ACQUIRE) == 0u &&
        __atomic_load_n(&a->cleared_overflow, __ATOMIC_ACQUIRE) == 0u) {
        return;
    }
    bs_lock_lock(&a->cleared_lock);
    if (a->cleared_overflow) {
        uint32_t lim = (a->max_reg_slot < BS_ANVIL_MAX_SLOTS) ? (a->max_reg_slot + 1u) : BS_ANVIL_MAX_SLOTS;
        for (uint32_t ti = 1u; ti < lim; ti++) a->slots[ti].flags &= (uint8_t)~BS_ANVIL_TEX_CLEARED;
    } else {
        for (uint32_t i = 0u; i < a->cleared_cnt; i++) {
            uint32_t ti = a->cleared_slots[i];
            if (ti > 0u && ti < BS_ANVIL_MAX_SLOTS) a->slots[ti].flags &= (uint8_t)~BS_ANVIL_TEX_CLEARED;
        }
    }
    __atomic_store_n(&a->cleared_cnt, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&a->cleared_overflow, 0u, __ATOMIC_RELEASE);
    bs_lock_unlock(&a->cleared_lock);
}

void bs_anvil_get_stats(const bs_anvil_t *a, bs_anvil_stats_t *out) {
    if (!out) return;
    (void)bs_mem_zero(a ? a->host_mem : NULL, out, sizeof(*out));
    if (!a) return;
    out->frame_seq           = __atomic_load_n(&a->frame_seq, __ATOMIC_RELAXED);
    out->tbdr_loads_elided   = __atomic_load_n(&a->tbdr_loads_elided, __ATOMIC_RELAXED);
    out->tbdr_stores_elided  = __atomic_load_n(&a->tbdr_stores_elided, __ATOMIC_RELAXED);
    out->tbdr_memoryless_tex = __atomic_load_n(&a->tbdr_memoryless_tex, __ATOMIC_RELAXED);
    out->passes_fused        = __atomic_load_n(&a->passes_fused, __ATOMIC_RELAXED);
    out->polish_ops_executed = __atomic_load_n(&a->polish_ops_executed, __ATOMIC_RELAXED);
    out->streams_merged      = __atomic_load_n(&a->streams_merged, __ATOMIC_RELAXED);
    out->fusion_splits_tbdr  = __atomic_load_n(&a->fusion_splits_tbdr, __ATOMIC_RELAXED);
}

/* ---- Shared P3b Texture Registry & Copy ---- */

void bs_anvil_register_tex(bs_anvil_t *a, uint32_t slot, uint32_t gen, bs_tex_id tex_id,
                           uint32_t w, uint32_t h, uint32_t mtl_fmt,
                           uint32_t mips, uint32_t samples, uint8_t flags) {
    if (!a) return;
    if (slot == 0u || slot >= BS_ANVIL_MAX_SLOTS) {
        bs_nibbler_fault(a->deps.nibbler, "engine.rg", BS_NIB_LEVEL_WARN, "rg_invalid_slot",
                         __func__, slot, gen, BS_NIB_FMT_U32, "slot", slot);
        return;
    }
    anvil_tex_slot_t *sl = &a->slots[slot];
    int was_memless = ((sl->flags & (BS_ANVIL_TEX_VALID | BS_ANVIL_TEX_MEMORYLESS)) ==
                       (BS_ANVIL_TEX_VALID | BS_ANVIL_TEX_MEMORYLESS));
    int now_memless = ((flags & BS_ANVIL_TEX_MEMORYLESS) != 0u);
    anvil_map_store(a, slot, slot, gen, tex_id);
    sl->rev_slot = (uint16_t)slot;
    sl->w        = (uint16_t)w;
    sl->h        = (uint16_t)h;
    sl->fmt      = (uint16_t)mtl_fmt;
    sl->mips     = (uint8_t)(mips ? mips : 1u);
    sl->samples  = (uint8_t)(samples ? samples : 1u);
    sl->flags    = (uint8_t)(BS_ANVIL_TEX_VALID | flags);
    if (slot > a->max_reg_slot) a->max_reg_slot = slot;
    if (now_memless && !was_memless) {
        __atomic_fetch_add(&a->tbdr_memoryless_tex, 1u, __ATOMIC_RELAXED);
    } else if (!now_memless && was_memless && a->tbdr_memoryless_tex > 0u) {
        __atomic_fetch_sub(&a->tbdr_memoryless_tex, 1u, __ATOMIC_RELAXED);
    }
}

void bs_anvil_register_tex_view(bs_anvil_t *a, uint32_t view_slot, uint32_t view_gen,
                                bs_tex_id view_tex_id, uint32_t parent_slot,
                                uint32_t mtl_fmt, uint32_t mips) {
    if (!a) return;
    if (parent_slot > 0u && parent_slot < BS_ANVIL_MAX_SLOTS) {
        a->slots[parent_slot].flags |= BS_ANVIL_TEX_HAS_VIEWS;
    }
    if (view_slot == 0u || view_slot >= BS_ANVIL_MAX_SLOTS) return;
    anvil_tex_slot_t *vs = &a->slots[view_slot];
    anvil_map_store(a, view_slot, view_slot, view_gen, view_tex_id);
    vs->rev_slot = (uint16_t)view_slot;
    if (parent_slot > 0u && parent_slot < BS_ANVIL_MAX_SLOTS) {
        const anvil_tex_slot_t *ps = &a->slots[parent_slot];
        vs->w       = ps->w;
        vs->h       = ps->h;
        vs->fmt     = (uint16_t)(mtl_fmt ? mtl_fmt : ps->fmt);
        vs->samples = ps->samples;
    } else {
        vs->fmt     = (uint16_t)mtl_fmt;
        vs->samples = 1u;
    }
    vs->mips  = (uint8_t)(mips ? mips : 1u);
    vs->flags = (uint8_t)(BS_ANVIL_TEX_VALID | BS_ANVIL_TEX_IS_VIEW);
    if (view_slot > a->max_reg_slot) a->max_reg_slot = view_slot;
}

static uint32_t anvil_find_partner_slot(const bs_anvil_t *a, uint32_t slot) {
    uint32_t hint = a->slots[slot].rev_slot;
    if (hint > 0u && hint < BS_ANVIL_MAX_SLOTS && hint != slot &&
        anvil_map_phys(anvil_map_load(a, hint)) == slot) {
        return hint;
    }
    uint32_t lim = (a->max_reg_slot < BS_ANVIL_MAX_SLOTS) ? (a->max_reg_slot + 1u) : BS_ANVIL_MAX_SLOTS;
    for (uint32_t k = 1u; k < lim; k++) {
        if (k != slot && anvil_map_phys(anvil_map_load(a, k)) == slot) return k;
    }
    return 0u;
}

void bs_anvil_destroy_tex(bs_anvil_t *a, struct bs_core_cmd_enc *enc_or_null, uint32_t slot) {
    if (!a) return;
    if (slot == 0u || slot >= BS_ANVIL_MAX_SLOTS) {
        bs_nibbler_fault(a->deps.nibbler, "engine.rg", BS_NIB_LEVEL_WARN, "rg_invalid_slot",
                         __func__, slot, 0u, BS_NIB_FMT_U32, "slot", slot);
        return;
    }
    uint64_t cur = anvil_map_load(a, slot);
    bs_tex_id cur_tid = { __atomic_load_n(&a->slots[slot].tid, __ATOMIC_ACQUIRE) };
    if (anvil_map_phys(cur) != 0u && anvil_map_phys(cur) != slot) {
        uint32_t cur_phys = anvil_map_phys(cur);
        uint32_t cur_pgen = anvil_map_gen(cur);
        uint32_t k = anvil_find_partner_slot(a, slot);
        if (k != 0u) {
            uint64_t pk = anvil_map_load(a, k);
            bs_tex_id partner_tid = { __atomic_load_n(&a->slots[k].tid, __ATOMIC_ACQUIRE) };
            if (enc_or_null && a->deps.cmd_vt->enc_blit_copy) {
                bs_core_blit_copy_t bl;
                bs_core_cmd_blit_ids_t bids;
                (void)bs_mem_zero(a->host_mem, &bl, sizeof(bl));
                (void)bs_mem_zero(a->host_mem, &bids, sizeof(bids));
                bl.copy_kind = 3u;
                bl.src_slot  = slot;
                bl.src_gen   = anvil_map_gen(pk);
                bl.dst_slot  = cur_phys;
                bl.dst_gen   = cur_pgen;
                bids.src_tex = partner_tid;
                bids.dst_tex = cur_tid;
                a->deps.cmd_vt->enc_blit_copy(enc_or_null, &bids, &bl);
            }
            anvil_map_store(a, k, cur_phys, cur_pgen, cur_tid);
            if (cur_phys < BS_ANVIL_MAX_SLOTS) a->slots[cur_phys].rev_slot = (uint16_t)k;
            if (a->cfg.on_tex_remap) a->cfg.on_tex_remap(a->cfg.user_ctx, k, cur_phys);
        }
    }
    if ((a->slots[slot].flags & (BS_ANVIL_TEX_VALID | BS_ANVIL_TEX_MEMORYLESS)) ==
            (BS_ANVIL_TEX_VALID | BS_ANVIL_TEX_MEMORYLESS) &&
        a->tbdr_memoryless_tex > 0u) {
        __atomic_fetch_sub(&a->tbdr_memoryless_tex, 1u, __ATOMIC_RELAXED);
    }
    a->slots[slot].flags    = 0u;
    a->slots[slot].rev_slot = 0u;
    anvil_map_store(a, slot, 0u, 0u, (bs_tex_id){ 0ull });
}

void bs_anvil_mark_tex_cleared(bs_anvil_t *a, uint32_t slot) {
    if (!a || slot == 0u || slot >= BS_ANVIL_MAX_SLOTS) return;
    bs_lock_lock(&a->cleared_lock);
    if (!(a->slots[slot].flags & BS_ANVIL_TEX_CLEARED)) {
        if (a->cleared_cnt < 256u) {
            uint32_t idx = a->cleared_cnt;
            a->cleared_slots[idx] = slot;
            __atomic_store_n(&a->cleared_cnt, idx + 1u, __ATOMIC_RELEASE);
        } else {
            __atomic_store_n(&a->cleared_overflow, 1u, __ATOMIC_RELEASE);
        }
    }
    a->slots[slot].flags |= BS_ANVIL_TEX_CLEARED;
    bs_lock_unlock(&a->cleared_lock);
}

void bs_anvil_set_tex_pinned(bs_anvil_t *a, uint32_t slot, int pinned) {
    if (!a || slot == 0u || slot >= BS_ANVIL_MAX_SLOTS) return;
    if (pinned) a->slots[slot].flags |= BS_ANVIL_TEX_PINNED;
    else        a->slots[slot].flags &= (uint8_t)~BS_ANVIL_TEX_PINNED;
}

void bs_anvil_resolve_tex(const bs_anvil_t *a, uint32_t log_slot, uint32_t log_gen,
                          uint32_t *out_slot, uint32_t *out_gen, bs_tex_id *out_tex_id) {
    if (a && log_slot > 0u && log_slot < BS_ANVIL_MAX_SLOTS) {
        uint64_t v = 0ull;
        bs_tex_id tid = { 0ull };
        anvil_map_read_consistent(a, log_slot, &v, &tid);
        if (anvil_map_phys(v) != 0u) {
            if (out_slot)   *out_slot   = anvil_map_phys(v);
            if (out_gen)    *out_gen    = anvil_map_gen(v);
            if (out_tex_id) *out_tex_id = tid;
            return;
        }
    }
    if (out_slot)   *out_slot   = log_slot;
    if (out_gen)    *out_gen    = log_gen;
    if (out_tex_id) out_tex_id->raw = 0ull;
}

int bs_anvil_get_tex_info(const bs_anvil_t *a, uint32_t slot, bs_anvil_tex_info_t *out) {
    if (!out) return 0;
    (void)bs_mem_zero(a ? a->host_mem : NULL, out, sizeof(*out));
    if (!a || slot == 0u || slot >= BS_ANVIL_MAX_SLOTS) return 0;
    uint64_t v = 0ull;
    anvil_map_read_consistent(a, slot, &v, &out->phys_tex);
    const anvil_tex_slot_t *sl = &a->slots[slot];
    out->phys_slot = anvil_map_phys(v);
    out->width     = sl->w;
    out->height    = sl->h;
    out->fmt       = sl->fmt;
    out->mips      = sl->mips;
    out->samples   = sl->samples;
    out->flags     = sl->flags;
    return (out->flags & BS_ANVIL_TEX_VALID) ? 1 : 0;
}

int bs_anvil_tex_is_remapped(const bs_anvil_t *a, uint32_t slot) {
    if (!a || slot == 0u || slot >= BS_ANVIL_MAX_SLOTS) return 0;
    uint32_t ps = anvil_map_phys(anvil_map_load(a, slot));
    return (ps != 0u && ps != slot) ? 1 : 0;
}

int bs_anvil_tex_is_memoryless(const bs_anvil_t *a, uint32_t slot) {
    if (!a || slot == 0u || slot >= BS_ANVIL_MAX_SLOTS) return 0;
    return ((a->slots[slot].flags & (BS_ANVIL_TEX_VALID | BS_ANVIL_TEX_MEMORYLESS)) ==
            (BS_ANVIL_TEX_VALID | BS_ANVIL_TEX_MEMORYLESS)) ? 1 : 0;
}

static int anvil_try_cross_fmt_bounce(bs_anvil_t *a, struct bs_core_cmd_enc *enc,
                                      uint32_t src_slot, uint32_t src_gen, uint32_t src_xy,
                                      uint32_t dst_slot, uint32_t dst_gen, uint32_t dst_xy,
                                      uint32_t width, uint32_t height, uint32_t mip_slice_pack) {
    if (width == 0u || height == 0u || !a->deps.cmd_vt->enc_copy_tex_bounce) return 0;
    uint32_t s_fmt = (src_slot < BS_ANVIL_MAX_SLOTS) ? a->slots[src_slot].fmt : 0u;
    uint32_t d_fmt = (dst_slot < BS_ANVIL_MAX_SLOTS) ? a->slots[dst_slot].fmt : 0u;
    if (__builtin_expect(s_fmt == d_fmt, 1)) return 0;
    uint32_t s_bw = 1u, s_bh = 1u, d_bw = 1u, d_bh = 1u;
    uint32_t s_bc = bs_anvil_fmt_block_info(s_fmt, &s_bw, &s_bh);
    uint32_t d_bc = bs_anvil_fmt_block_info(d_fmt, &d_bw, &d_bh);
    uint32_t src_w = width, src_h = height, dst_w = width, dst_h = height;
    uint32_t bpr = 0u, bsz = 0u;
    if (s_bc == 0u && d_bc > 0u) {
        uint32_t bpp = bs_anvil_fmt_bpp(s_fmt);
        if (bpp != d_bc) return 0;
        dst_w = width * d_bw; dst_h = height * d_bh;
        bpr = ((width * bpp + 255u) & ~255u); bsz = bpr * height;
    } else if (s_bc > 0u && d_bc == 0u) {
        uint32_t bpp = bs_anvil_fmt_bpp(d_fmt);
        if (bpp != s_bc) return 0;
        dst_w = (width + s_bw - 1u) / s_bw; dst_h = (height + s_bh - 1u) / s_bh;
        bpr = ((dst_w * bpp + 255u) & ~255u); bsz = bpr * dst_h;
    } else if (s_bc == 0u && d_bc == 0u && s_fmt != 0u && d_fmt != 0u &&
               bs_anvil_fmt_strip_srgb(s_fmt) != bs_anvil_fmt_strip_srgb(d_fmt)) {
        uint32_t sb = bs_anvil_fmt_bpp(s_fmt), db = bs_anvil_fmt_bpp(d_fmt);
        if (sb == 0u || sb != db) return 0;
        bpr = ((width * sb + 255u) & ~255u); bsz = bpr * height;
    } else {
        return 0;
    }
    bs_core_tex_bounce_t tb;
    bs_tex_id stid = { 0ull }, dtid = { 0ull };
    (void)bs_mem_zero(a->host_mem, &tb, sizeof(tb));
    bs_anvil_resolve_tex(a, src_slot, src_gen, &tb.src_slot, &tb.src_gen, &stid);
    bs_anvil_resolve_tex(a, dst_slot, dst_gen, &tb.dst_slot, &tb.dst_gen, &dtid);
    tb.src_x = src_xy & 0xFFFFu; tb.src_y = (src_xy >> 16) & 0xFFFFu;
    tb.src_w = src_w; tb.src_h = src_h;
    tb.src_mip = BS_CORE_T2T_SRC_MIP(mip_slice_pack);
    tb.src_slice = BS_CORE_T2T_SRC_SLICE(mip_slice_pack);
    tb.dst_x = dst_xy & 0xFFFFu; tb.dst_y = (dst_xy >> 16) & 0xFFFFu;
    tb.dst_w = dst_w; tb.dst_h = dst_h;
    tb.dst_mip = BS_CORE_T2T_DST_MIP(mip_slice_pack);
    tb.dst_slice = BS_CORE_T2T_DST_SLICE(mip_slice_pack);
    tb.bytes_per_row = bpr; tb.byte_size = bsz;
    if (a->deps.cmd_vt->enc_copy_tex_bounce(enc, stid, dtid, &tb) == BS_CORE_OK) {
        __atomic_fetch_add(&a->cross_fmt_bounces, 1ull, __ATOMIC_RELAXED);
        return 1;
    }
    return 0;
}

static int anvil_try_p3b_swap(bs_anvil_t *a, uint32_t src_slot, uint32_t dst_slot,
                              uint32_t src_xy, uint32_t dst_xy, uint32_t width, uint32_t height,
                              uint32_t mip_slice_pack, int src_used_later) {
    if (src_used_later || src_slot == dst_slot || src_xy != 0u || dst_xy != 0u || mip_slice_pack != 0u) {
        return 0;
    }
    if (src_slot == 0u || src_slot >= BS_ANVIL_MAX_SLOTS || dst_slot == 0u || dst_slot >= BS_ANVIL_MAX_SLOTS) {
        return 0;
    }
    constexpr uint8_t kNoSwap = BS_ANVIL_TEX_IS_VIEW | BS_ANVIL_TEX_HAS_VIEWS | BS_ANVIL_TEX_PINNED;
    const anvil_tex_slot_t *ss = &a->slots[src_slot];
    const anvil_tex_slot_t *ds = &a->slots[dst_slot];
    if (!(ss->flags & BS_ANVIL_TEX_VALID) || !(ds->flags & BS_ANVIL_TEX_VALID)) return 0;
    if (!(ss->flags & BS_ANVIL_TEX_CLEARED)) return 0;
    if ((ss->flags & kNoSwap) || (ds->flags & kNoSwap)) return 0;
    if (ss->w != ds->w || ss->h != ds->h || ss->fmt != ds->fmt ||
        ss->mips != 1u || ds->mips != 1u || ss->samples != ds->samples) {
        return 0;
    }
    if ((width != 0u && width != ss->w) || (height != 0u && height != ss->h)) {
        return 0;
    }
    uint64_t vs = anvil_map_load(a, src_slot), vd = anvil_map_load(a, dst_slot);
    bs_tex_id ts = { __atomic_load_n(&ss->tid, __ATOMIC_ACQUIRE) };
    bs_tex_id td = { __atomic_load_n(&ds->tid, __ATOMIC_ACQUIRE) };
    uint32_t ps = anvil_map_phys(vs), pd = anvil_map_phys(vd);
    if (ps == 0u || pd == 0u) return 0;
    anvil_map_store(a, src_slot, pd, anvil_map_gen(vd), td);
    anvil_map_store(a, dst_slot, ps, anvil_map_gen(vs), ts);
    if (pd < BS_ANVIL_MAX_SLOTS) a->slots[pd].rev_slot = (uint16_t)src_slot;
    if (ps < BS_ANVIL_MAX_SLOTS) a->slots[ps].rev_slot = (uint16_t)dst_slot;
    if (a->cfg.on_tex_remap) {
        a->cfg.on_tex_remap(a->cfg.user_ctx, src_slot, pd);
        a->cfg.on_tex_remap(a->cfg.user_ctx, dst_slot, ps);
    }
    __atomic_fetch_add(&a->p3b_swaps, 1ull, __ATOMIC_RELAXED);
    return 1;
}

int bs_anvil_copy_tex(bs_anvil_t *a, struct bs_core_cmd_enc *enc,
                      uint32_t src_slot, uint32_t src_gen, uint32_t src_xy,
                      uint32_t dst_slot, uint32_t dst_gen, uint32_t dst_xy,
                      uint32_t width, uint32_t height, uint32_t mip_slice_pack,
                      int src_used_later) {
    if (!a || !enc) return 0;
    if (anvil_try_p3b_swap(a, src_slot, dst_slot, src_xy, dst_xy, width, height,
                           mip_slice_pack, src_used_later)) {
        return 1;
    }
    if (anvil_try_cross_fmt_bounce(a, enc, src_slot, src_gen, src_xy,
                                   dst_slot, dst_gen, dst_xy, width, height, mip_slice_pack)) {
        return 0;
    }
    if (!a->deps.cmd_vt->enc_blit_copy) return 0;
    bs_core_blit_copy_t bl;
    bs_core_cmd_blit_ids_t bids;
    (void)bs_mem_zero(a->host_mem, &bl, sizeof(bl));
    (void)bs_mem_zero(a->host_mem, &bids, sizeof(bids));
    bl.copy_kind = 3u;
    bs_anvil_resolve_tex(a, src_slot, src_gen, &bl.src_slot, &bl.src_gen, &bids.src_tex);
    bs_anvil_resolve_tex(a, dst_slot, dst_gen, &bl.dst_slot, &bl.dst_gen, &bids.dst_tex);
    bl.src_offset = src_xy;
    bl.dst_offset = dst_xy;
    bl.width      = width;
    bl.height     = height;
    bl.reserved   = mip_slice_pack;
    a->deps.cmd_vt->enc_blit_copy(enc, &bids, &bl);
    return 0;
}

/* ---- Option A Placement MTLHeap Pool (via core_memory_contract) ---- */

int bs_anvil_heap_pool_init(bs_anvil_t *a, uint64_t byte_size, uint32_t storage_mode) {
    if (!a || byte_size == 0ull || !a->deps.mem_vt->create_heap) {
        bs_nibbler_fault(a ? a->deps.nibbler : NULL, "engine.rg", BS_NIB_LEVEL_ERROR,
                         "rg_heap_fail", __func__, 0u, 0u, BS_NIB_FMT_U32, "heap_step", 1u);
        return BS_ANVIL_ERR_INVALID;
    }
    bs_core_heap_desc_t hd;
    (void)bs_mem_zero(a->host_mem, &hd, sizeof(hd));
    hd.byte_size    = byte_size;
    hd.storage_mode = storage_mode;
    hd.heap_type    = BS_CORE_HEAP_TYPE_PLACEMENT;
    bs_lock_lock(&a->heap_lock);
    if (a->heap_ready) anvil_heap_teardown_locked(a, 0ull);
    bs_heap_id hid = a->deps.mem_vt->create_heap(a->deps.res, &hd);
    if (!BS_HEAP_ID_IS_VALID(hid)) {
        bs_lock_unlock(&a->heap_lock);
        bs_nibbler_fault(a->deps.nibbler, "engine.rg", BS_NIB_LEVEL_ERROR, "rg_heap_fail",
                         __func__, 0u, 0u, BS_NIB_FMT_U32, "heap_step", 3u);
        return BS_ANVIL_ERR_INVALID;
    }
    a->heap_id           = hid;
    a->heap_storage_mode = storage_mode;
    a->heap_ready        = 1u;
    bs_lock_unlock(&a->heap_lock);
    return BS_ANVIL_OK;
}

int bs_anvil_heap_pool_alloc_buf(bs_anvil_t *a, uint64_t byte_size,
                                 const void *init_data, uint32_t init_len,
                                 bs_buf_id *out_buf, struct bs_core_heap_alloc *out_alloc) {
    if (!a || byte_size == 0ull || !out_buf || !out_alloc) return BS_ANVIL_ERR_INVALID;
    out_buf->raw = 0ull;
    const bs_core_memory_contract_v1_t *mv = a->deps.mem_vt;
    if (!mv->heap_buf_size_align || !mv->heap_alloc_range || !mv->create_buf_on_heap) {
        return BS_ANVIL_ERR_INVALID;
    }
    bs_lock_lock(&a->heap_lock);
    if (!a->heap_ready || !BS_HEAP_ID_IS_VALID(a->heap_id)) {
        bs_lock_unlock(&a->heap_lock);
        return BS_ANVIL_ERR_INVALID;
    }
    bs_core_size_align_t sa;
    bs_core_heap_alloc_t ha;
    (void)bs_mem_zero(a->host_mem, &sa, sizeof(sa));
    (void)bs_mem_zero(a->host_mem, &ha, sizeof(ha));
    if (mv->heap_buf_size_align(a->deps.res, byte_size, a->heap_storage_mode, &sa) != BS_CORE_OK ||
        mv->heap_alloc_range(a->deps.res, a->heap_id, sa.size, sa.align, &ha) != BS_CORE_OK) {
        bs_lock_unlock(&a->heap_lock);
        bs_nibbler_fault(a->deps.nibbler, "engine.rg", BS_NIB_LEVEL_ERROR, "rg_heap_fail",
                         __func__, 0u, 0u, BS_NIB_FMT_U32, "heap_step", 6u);
        return BS_ANVIL_ERR_FULL;
    }
    bs_buf_id bid = mv->create_buf_on_heap(a->deps.res, a->heap_id, ha.offset, byte_size,
                                           init_data, init_len);
    if (!BS_BUF_ID_IS_VALID(bid)) {
        if (mv->heap_free_range) (void)mv->heap_free_range(a->deps.res, a->heap_id, &ha);
        bs_lock_unlock(&a->heap_lock);
        bs_nibbler_fault(a->deps.nibbler, "engine.rg", BS_NIB_LEVEL_ERROR, "rg_heap_fail",
                         __func__, 0u, 0u, BS_NIB_FMT_U32, "heap_step", 7u);
        return BS_ANVIL_ERR_INVALID;
    }
    anvil_heap_track_locked(a, 0u, bid.raw);
    bs_lock_unlock(&a->heap_lock);
    *out_buf   = bid;
    *out_alloc = ha;
    return BS_ANVIL_OK;
}

int bs_anvil_heap_pool_alloc_tex(bs_anvil_t *a, const struct bs_core_texture_desc *desc,
                                 bs_tex_id *out_tex, struct bs_core_heap_alloc *out_alloc) {
    if (!a || !desc || !out_tex || !out_alloc) return BS_ANVIL_ERR_INVALID;
    out_tex->raw = 0ull;
    const bs_core_memory_contract_v1_t *mv = a->deps.mem_vt;
    if (!mv->heap_tex_size_align || !mv->heap_alloc_range || !mv->create_tex_on_heap) {
        return BS_ANVIL_ERR_INVALID;
    }
    bs_lock_lock(&a->heap_lock);
    if (!a->heap_ready || !BS_HEAP_ID_IS_VALID(a->heap_id)) {
        bs_lock_unlock(&a->heap_lock);
        return BS_ANVIL_ERR_INVALID;
    }
    bs_core_size_align_t sa;
    bs_core_heap_alloc_t ha;
    (void)bs_mem_zero(a->host_mem, &sa, sizeof(sa));
    (void)bs_mem_zero(a->host_mem, &ha, sizeof(ha));
    if (mv->heap_tex_size_align(a->deps.res, desc, a->heap_storage_mode, &sa) != BS_CORE_OK ||
        mv->heap_alloc_range(a->deps.res, a->heap_id, sa.size, sa.align, &ha) != BS_CORE_OK) {
        bs_lock_unlock(&a->heap_lock);
        bs_nibbler_fault(a->deps.nibbler, "engine.rg", BS_NIB_LEVEL_ERROR, "rg_heap_fail",
                         __func__, desc->slot, desc->gen, BS_NIB_FMT_U32, "heap_step", 10u);
        return BS_ANVIL_ERR_FULL;
    }
    bs_tex_id tid = mv->create_tex_on_heap(a->deps.res, a->heap_id, ha.offset, desc);
    if (!BS_TEX_ID_IS_VALID(tid)) {
        if (mv->heap_free_range) (void)mv->heap_free_range(a->deps.res, a->heap_id, &ha);
        bs_lock_unlock(&a->heap_lock);
        bs_nibbler_fault(a->deps.nibbler, "engine.rg", BS_NIB_LEVEL_ERROR, "rg_heap_fail",
                         __func__, desc->slot, desc->gen, BS_NIB_FMT_U32, "heap_step", 11u);
        return BS_ANVIL_ERR_INVALID;
    }
    anvil_heap_track_locked(a, 1u, tid.raw);
    bs_lock_unlock(&a->heap_lock);
    if (desc->slot > 0u && desc->slot < BS_ANVIL_MAX_SLOTS) {
        bs_anvil_register_tex(a, desc->slot, desc->gen, tid, desc->width, desc->height,
                              desc->pixel_format, desc->mip_levels, desc->sample_count, 0u);
    }
    *out_tex   = tid;
    *out_alloc = ha;
    return BS_ANVIL_OK;
}

int bs_anvil_heap_pool_release_buf(bs_anvil_t *a, bs_buf_id buf_id,
                                   const struct bs_core_heap_alloc *alloc) {
    if (!a || !BS_BUF_ID_IS_VALID(buf_id) || !alloc) return BS_ANVIL_ERR_INVALID;
    const bs_core_memory_contract_v1_t *mv = a->deps.mem_vt;
    if (!mv->make_buf_aliasable || !mv->heap_free_range) return BS_ANVIL_ERR_INVALID;
    bs_lock_lock(&a->heap_lock);
    int ok = (a->heap_ready &&
              mv->make_buf_aliasable(a->deps.res, buf_id) == BS_CORE_OK &&
              mv->heap_free_range(a->deps.res, a->heap_id, alloc) == BS_CORE_OK);
    if (ok) anvil_heap_untrack_locked(a, 0u, buf_id.raw);
    bs_lock_unlock(&a->heap_lock);
    if (ok && mv->destroy_buf) mv->destroy_buf(a->deps.res, buf_id, 0ull);
    return ok ? BS_ANVIL_OK : BS_ANVIL_ERR_INVALID;
}

int bs_anvil_heap_pool_release_tex(bs_anvil_t *a, bs_tex_id tex_id,
                                   const struct bs_core_heap_alloc *alloc) {
    if (!a || !BS_TEX_ID_IS_VALID(tex_id) || !alloc) return BS_ANVIL_ERR_INVALID;
    const bs_core_memory_contract_v1_t *mv = a->deps.mem_vt;
    if (!mv->make_tex_aliasable || !mv->heap_free_range) return BS_ANVIL_ERR_INVALID;
    bs_lock_lock(&a->heap_lock);
    int ok = (a->heap_ready &&
              mv->make_tex_aliasable(a->deps.res, tex_id) == BS_CORE_OK &&
              mv->heap_free_range(a->deps.res, a->heap_id, alloc) == BS_CORE_OK);
    if (ok) anvil_heap_untrack_locked(a, 1u, tex_id.raw);
    bs_lock_unlock(&a->heap_lock);
    if (ok && mv->destroy_tex) mv->destroy_tex(a->deps.res, tex_id, 0ull);
    return ok ? BS_ANVIL_OK : BS_ANVIL_ERR_INVALID;
}

int bs_anvil_heap_pool_stats(const bs_anvil_t *a, struct bs_core_heap_stats *out_stats) {
    if (!a || !out_stats || !a->heap_ready || !a->deps.mem_vt->heap_stats) {
        return BS_ANVIL_ERR_INVALID;
    }
    return (a->deps.mem_vt->heap_stats(a->deps.res, a->heap_id, out_stats) == BS_CORE_OK)
               ? BS_ANVIL_OK : BS_ANVIL_ERR_INVALID;
}

/* ---- Apple Silicon TBDR Load/Store & Memoryless Optimizer ---- */

void bs_anvil_optimize_pass_ops(bs_anvil_t *a, struct bs_core_pass_desc *bp,
                                uint32_t color0_log_slot, uint32_t depth_log_slot,
                                const uint32_t *extra_log_slots,
                                int color0_used_later, int depth_dead_after_pass,
                                int color0_dead_after_pass, uint32_t extra_dead_mask) {
    if (!a || !bp) return;
    uint32_t loads_elided = 0u, stores_elided = 0u;
    int color0_load_counted = 0, depth_load_counted = 0, depth_store_counted = 0;

    if (color0_log_slot != 0u && bs_anvil_tex_is_memoryless(a, color0_log_slot)) {
        if ((bp->load_action & 3u) == BS_CORE_LOAD_LOAD) {
            bp->load_action = (bp->load_action & ~3u) | BS_CORE_LOAD_DONT_CARE;
            loads_elided++; color0_load_counted = 1;
        }
        if (bp->store_action == BS_CORE_STORE_STORE) { bp->store_action = BS_CORE_STORE_DONT_CARE; stores_elided++; }
    }
    if (depth_log_slot != 0u && bs_anvil_tex_is_memoryless(a, depth_log_slot)) {
        if ((bp->depth_load_action & 3u) == BS_CORE_LOAD_LOAD) {
            bp->depth_load_action = (bp->depth_load_action & ~3u) | BS_CORE_LOAD_DONT_CARE;
            loads_elided++; depth_load_counted = 1;
        }
        if ((bp->depth_store_action & 3u) == BS_CORE_STORE_STORE) {
            bp->depth_store_action = (bp->depth_store_action & ~3u) | BS_CORE_STORE_DONT_CARE;
            if (bp->depth_store_action & 0x100u) {
                bp->depth_store_action = (bp->depth_store_action & ~(3u << 4)) | (BS_CORE_STORE_DONT_CARE << 4);
            }
            stores_elided++; depth_store_counted = 1;
        }
    }
    for (uint32_t ei = 0u; ei < bp->extra_color_count && ei < BS_CORE_MAX_COLOR_ATTS - 1u; ei++) {
        uint32_t es = extra_log_slots ? extra_log_slots[ei] : 0u;
        if (es != 0u && bs_anvil_tex_is_memoryless(a, es)) {
            if ((bp->extra_colors[ei].load_action & 3u) == BS_CORE_LOAD_LOAD) {
                bp->extra_colors[ei].load_action = (bp->extra_colors[ei].load_action & ~3u) | BS_CORE_LOAD_DONT_CARE;
                loads_elided++;
            }
            if (bp->extra_colors[ei].store_action == BS_CORE_STORE_STORE) { bp->extra_colors[ei].store_action = BS_CORE_STORE_DONT_CARE; stores_elided++; }
        } else {
            if ((bp->extra_colors[ei].load_action & 3u) == BS_CORE_LOAD_DONT_CARE) loads_elided++;
            if (bp->extra_colors[ei].store_action == BS_CORE_STORE_STORE && ((extra_dead_mask & (1u << ei)) != 0u)) {
                bp->extra_colors[ei].store_action = BS_CORE_STORE_DONT_CARE; stores_elided++;
            }
        }
    }
    if (bp->resolve_tex_slot != 0u && bp->store_action == BS_CORE_STORE_STORE && !color0_used_later) {
        bp->store_action = BS_CORE_STORE_DONT_CARE; stores_elided++;
    }
    if (bp->color_tex_slot != 0xFFFFFFFFu && bp->resolve_tex_slot == 0u &&
        bp->store_action == BS_CORE_STORE_STORE && color0_dead_after_pass) {
        bp->store_action = BS_CORE_STORE_DONT_CARE; stores_elided++;
    }
    if (bp->depth_tex_slot != 0u && (bp->depth_store_action & 3u) == BS_CORE_STORE_STORE && depth_dead_after_pass) {
        bp->depth_store_action = (bp->depth_store_action & ~3u) | BS_CORE_STORE_DONT_CARE;
        if (bp->depth_store_action & 0x100u) {
            bp->depth_store_action = (bp->depth_store_action & ~(3u << 4)) | (BS_CORE_STORE_DONT_CARE << 4);
        }
        stores_elided++; depth_store_counted = 1;
    }
    if (!color0_load_counted && (bp->load_action & 3u) == BS_CORE_LOAD_DONT_CARE && bp->color_tex_slot != 0xFFFFFFFFu) loads_elided++;
    if (!depth_load_counted && bp->depth_tex_slot != 0u && (bp->depth_load_action & 3u) == BS_CORE_LOAD_DONT_CARE) loads_elided++;
    if (!depth_store_counted && bp->depth_tex_slot != 0u && (bp->depth_store_action & 3u) == BS_CORE_STORE_DONT_CARE) stores_elided++;
    if (loads_elided > 0u)  __atomic_fetch_add(&a->tbdr_loads_elided, loads_elided, __ATOMIC_RELAXED);
    if (stores_elided > 0u) __atomic_fetch_add(&a->tbdr_stores_elided, stores_elided, __ATOMIC_RELAXED);
}

/* ---- Direct Immediate GPU Timeline Emitters (Anvil -> Core contract translation) ---- */

static void anvil_to_core_pass_ids(const bs_anvil_pass_ids_t *in, uint32_t extra_cnt,
                                   bs_core_cmd_pass_ids_t *out) {
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    out->color_id          = in->color_id;
    out->depth_id          = in->depth_id;
    out->resolve_id        = in->resolve_id;
    out->vis_buf_id        = in->vis_buf_id;
    out->rate_map_id       = in->rate_map_id;
    out->depth_resolve_id  = in->depth_resolve_id;
    out->color_is_drawable = in->color_is_drawable;
    out->color_requested   = in->color_requested;
    out->depth_requested   = in->depth_requested;
    out->resolve_requested = in->resolve_requested;
    uint32_t max_n = (BS_ABI_MAX_COLOR_ATTS < BS_CORE_MAX_COLOR_ATTS)
                         ? (BS_ABI_MAX_COLOR_ATTS - 1u) : (BS_CORE_MAX_COLOR_ATTS - 1u);
    uint32_t n = (extra_cnt < max_n) ? extra_cnt : max_n;
    for (uint32_t i = 0u; i < n; i++) {
        out->extra_ids[i]               = in->extra_ids[i];
        out->extra_requested[i]         = in->extra_requested[i];
        out->extra_resolve_ids[i]       = in->extra_resolve_ids[i];
        out->extra_resolve_requested[i] = in->extra_resolve_requested[i];
    }
}

static void anvil_to_core_blit_ids(const bs_anvil_blit_ids_t *in, bs_core_cmd_blit_ids_t *out) {
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    out->src_buf    = in->src_buf;
    out->dst_buf    = in->dst_buf;
    out->src_tex    = in->src_tex;
    out->dst_tex    = in->dst_tex;
    out->src_is_uma = in->src_is_uma;
    out->dst_is_uma = in->dst_is_uma;
}

static void anvil_to_core_polish_ids(const bs_anvil_polish_fx_ids_t *in, bs_core_polish_fx_ids_t *out) {
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    out->color_id           = in->color_id;
    out->output_id          = in->output_id;
    out->prev_color_id      = in->prev_color_id;
    out->depth_id           = in->depth_id;
    out->motion_id          = in->motion_id;
    out->diffuse_albedo_id  = in->diffuse_albedo_id;
    out->specular_albedo_id = in->specular_albedo_id;
    out->normal_id          = in->normal_id;
    out->roughness_id       = in->roughness_id;
}

static void anvil_to_core_polish_pfx_ids(const bs_anvil_polish_pfx_ids_t *in,
                                         bs_polish_pfx_ids_t *out) {
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    out->src_color_id = in->src_color_id;
    out->dst_color_id = in->dst_color_id;
    out->depth_id     = in->depth_id;
    out->motion_id    = in->motion_id;
}

static void anvil_to_core_polish_takeover_ids(const bs_anvil_polish_takeover_ids_t *in,
                                              bs_polish_takeover_ids_t *out) {
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    out->src_id    = in->src_id;
    out->dst_id    = in->dst_id;
    out->encode_id = in->encode_id;
}

int bs_anvil_emit_begin_pass(bs_anvil_t *a, struct bs_core_cmd_enc *enc,
                             const struct bs_core_pass_desc *desc,
                             const struct bs_core_pass_ext *ext_or_null,
                             const bs_anvil_pass_ids_t *ids) {
    if (!a || !enc || !desc || !ids || !a->deps.cmd_vt->enc_begin_pass) {
        bs_nibbler_fault(a ? a->deps.nibbler : NULL, "engine.rg", BS_NIB_LEVEL_ERROR,
                         "rg_invalid_op", __func__, 0u, 0u, BS_NIB_FMT_U32, "reason", 1u);
        return BS_ANVIL_ERR_INVALID;
    }
    bs_core_cmd_pass_ids_t cids;
    anvil_to_core_pass_ids(ids, desc->extra_color_count, &cids);
    a->deps.cmd_vt->enc_begin_pass(enc, desc, ext_or_null, &cids);
    return BS_ANVIL_OK;
}

int bs_anvil_emit_end_pass(bs_anvil_t *a, struct bs_core_cmd_enc *enc) {
    if (!a || !enc || !a->deps.cmd_vt->enc_end_pass) return BS_ANVIL_ERR_INVALID;
    a->deps.cmd_vt->enc_end_pass(enc);
    return BS_ANVIL_OK;
}

int bs_anvil_emit_barrier(bs_anvil_t *a, struct bs_core_cmd_enc *enc) {
    if (!a || !enc || !a->deps.cmd_vt->enc_barrier) return BS_ANVIL_ERR_INVALID;
    a->deps.cmd_vt->enc_barrier(enc);
    return BS_ANVIL_OK;
}

int bs_anvil_emit_stage_barrier(bs_anvil_t *a, struct bs_core_cmd_enc *enc,
                                uint32_t after_stages, uint32_t before_stages) {
    if (!a || !enc || !a->deps.cmd_vt->enc_stage_barrier) return BS_ANVIL_ERR_INVALID;
    bs_core_stage_barrier_t sb = { after_stages, before_stages };
    a->deps.cmd_vt->enc_stage_barrier(enc, &sb);
    return BS_ANVIL_OK;
}

int bs_anvil_emit_intrapass_barrier(bs_anvil_t *a, struct bs_core_cmd_enc *enc,
                                    uint32_t after_stages, uint32_t before_stages,
                                    uint32_t visibility_opts) {
    if (!a || !enc || !a->deps.cmd_vt->enc_intrapass_barrier) return BS_ANVIL_ERR_INVALID;
    a->deps.cmd_vt->enc_intrapass_barrier(enc, after_stages, before_stages, visibility_opts);
    return BS_ANVIL_OK;
}

int bs_anvil_emit_producer_barrier(bs_anvil_t *a, struct bs_core_cmd_enc *enc,
                                   uint32_t after_stages, uint32_t before_queue_stages,
                                   uint32_t visibility_opts) {
    if (!a || !enc) return BS_ANVIL_ERR_INVALID;
    if (a->deps.cmd_vt->enc_producer_barrier) {
        a->deps.cmd_vt->enc_producer_barrier(enc, after_stages, before_queue_stages, visibility_opts);
        return BS_ANVIL_OK;
    }
    return bs_anvil_emit_stage_barrier(a, enc, after_stages, before_queue_stages);
}

int bs_anvil_emit_blit_copy(bs_anvil_t *a, struct bs_core_cmd_enc *enc,
                            const bs_anvil_blit_ids_t *ids,
                            const struct bs_core_blit_copy *cp) {
    if (!a || !enc || !ids || !cp || !a->deps.cmd_vt->enc_blit_copy) return BS_ANVIL_ERR_INVALID;
    bs_core_cmd_blit_ids_t cids;
    anvil_to_core_blit_ids(ids, &cids);
    a->deps.cmd_vt->enc_blit_copy(enc, &cids, cp);
    return BS_ANVIL_OK;
}

int bs_anvil_emit_upload_buf(bs_anvil_t *a, struct bs_core_cmd_enc *enc,
                             bs_buf_id dst_buf, uint32_t dst_offset,
                             const void *src, uint32_t byte_size) {
    if (!a || !enc || !BS_BUF_ID_IS_VALID(dst_buf) || !src || byte_size == 0u ||
        !a->deps.cmd_vt->enc_upload_buffer) {
        return BS_ANVIL_ERR_INVALID;
    }
    return (a->deps.cmd_vt->enc_upload_buffer(enc, dst_buf, dst_offset, src, byte_size) == BS_CORE_OK)
               ? BS_ANVIL_OK : BS_ANVIL_ERR_INVALID;
}

int bs_anvil_emit_tile_dispatch(bs_anvil_t *a, struct bs_core_cmd_enc *enc,
                                bs_tile_pso_id tile_pso, uint32_t tg_mem_bytes,
                                uint32_t tg_mem_index, uint32_t threads_w, uint32_t threads_h) {
    if (!a || !enc || !BS_TILE_PSO_ID_IS_VALID(tile_pso) || threads_w == 0u || threads_h == 0u ||
        !a->deps.cmd_vt->enc_set_tile_pso || !a->deps.cmd_vt->enc_dispatch_tile) {
        return BS_ANVIL_ERR_INVALID;
    }
    a->deps.cmd_vt->enc_set_tile_pso(enc, tile_pso);
    if (tg_mem_bytes > 0u && a->deps.cmd_vt->enc_set_tile_threadgroup_mem) {
        a->deps.cmd_vt->enc_set_tile_threadgroup_mem(enc, tg_mem_bytes, 0u, tg_mem_index);
    }
    a->deps.cmd_vt->enc_dispatch_tile(enc, threads_w, threads_h);
    return BS_ANVIL_OK;
}

int bs_anvil_get_tile_size(const bs_anvil_t *a, struct bs_core_cmd_enc *enc,
                           uint32_t *out_tile_w, uint32_t *out_tile_h) {
    if (!a || !enc || !a->deps.cmd_vt->enc_get_tile_size) {
        if (out_tile_w) *out_tile_w = 0u;
        if (out_tile_h) *out_tile_h = 0u;
        return BS_ANVIL_ERR_INVALID;
    }
    return (a->deps.cmd_vt->enc_get_tile_size(enc, out_tile_w, out_tile_h) == BS_CORE_OK)
               ? BS_ANVIL_OK : BS_ANVIL_ERR_INVALID;
}

int bs_anvil_emit_polish_fx(bs_anvil_t *a, struct bs_core_cmd_enc *enc,
                            bs_fx_id fx_id, const bs_anvil_polish_fx_ids_t *tex_ids,
                            const struct bs_core_fx_encode *params) {
    if (!a || !enc || !BS_FX_ID_IS_VALID(fx_id) || !tex_ids || !params ||
        !a->deps.polish || !a->deps.polish_vt || !a->deps.polish_vt->fx_encode) {
        bs_nibbler_fault(a ? a->deps.nibbler : NULL, "engine.rg", BS_NIB_LEVEL_ERROR,
                         "rg_invalid_op", __func__, 0u, 0u, BS_NIB_FMT_U32, "reason", 10u);
        return BS_ANVIL_ERR_INVALID;
    }
    bs_core_polish_fx_ids_t cids;
    anvil_to_core_polish_ids(tex_ids, &cids);
    int rc = a->deps.polish_vt->fx_encode(a->deps.polish, enc, fx_id, &cids, params);
    if (rc != BS_CORE_OK) return BS_ANVIL_ERR_INVALID;
    __atomic_fetch_add(&a->polish_ops_executed, 1ull, __ATOMIC_RELAXED);
    return BS_ANVIL_OK;
}

int bs_anvil_emit_polish_postfx(bs_anvil_t *a, struct bs_core_cmd_enc *enc,
                                uint32_t phase, const bs_anvil_polish_pfx_ids_t *tex_ids,
                                const bs_polish_pfx_frame_desc_t *frame) {
    if (!a || !tex_ids || !frame || !a->deps.polish || !a->deps.polish_vt ||
        !a->deps.polish_vt->pfx_execute) {
        bs_nibbler_fault(a ? a->deps.nibbler : NULL, "engine.rg", BS_NIB_LEVEL_ERROR,
                         "rg_invalid_op", __func__, phase, 0u, BS_NIB_FMT_U32, "reason", 11u);
        return BS_ANVIL_ERR_INVALID;
    }
    bs_polish_pfx_ids_t cids;
    anvil_to_core_polish_pfx_ids(tex_ids, &cids);
    int rc = a->deps.polish_vt->pfx_execute(a->deps.polish, enc, phase, &cids, frame);
    if (rc != BS_CORE_OK) return BS_ANVIL_ERR_INVALID;
    __atomic_fetch_add(&a->polish_ops_executed, 1ull, __ATOMIC_RELAXED);
    return BS_ANVIL_OK;
}

int bs_anvil_emit_polish_takeover(bs_anvil_t *a, struct bs_core_cmd_enc *enc,
                                  const bs_anvil_polish_takeover_ids_t *tex_ids,
                                  const bs_polish_pfx_takeover_desc_t *desc) {
    if (!a || !enc || !tex_ids || !desc || !a->deps.polish || !a->deps.polish_vt ||
        !a->deps.polish_vt->pfx_execute_takeover) {
        bs_nibbler_fault(a ? a->deps.nibbler : NULL, "engine.rg", BS_NIB_LEVEL_ERROR,
                         "rg_invalid_op", __func__, desc ? desc->kind : 0u, 0u,
                         BS_NIB_FMT_U32, "reason", 12u);
        return BS_ANVIL_ERR_INVALID;
    }
    bs_polish_takeover_ids_t cids;
    anvil_to_core_polish_takeover_ids(tex_ids, &cids);
    int rc = a->deps.polish_vt->pfx_execute_takeover(a->deps.polish, enc, &cids, desc);
    if (rc != BS_CORE_OK) return BS_ANVIL_ERR_INVALID;
    __atomic_fetch_add(&a->polish_ops_executed, 1ull, __ATOMIC_RELAXED);
    return BS_ANVIL_OK;
}

int bs_anvil_emit_polish_alias_selftest(bs_anvil_t *a, struct bs_core_cmd_enc *enc,
                                        bs_tex_id out_a_id, bs_tex_id out_b_id,
                                        uint32_t width, uint32_t height) {
    if (!a || !enc || !BS_TEX_ID_IS_VALID(out_a_id) || !BS_TEX_ID_IS_VALID(out_b_id) ||
        width == 0u || height == 0u || !a->deps.polish || !a->deps.polish_vt ||
        !a->deps.polish_vt->pfx_run_alias_selftest) {
        bs_nibbler_fault(a ? a->deps.nibbler : NULL, "engine.rg", BS_NIB_LEVEL_ERROR,
                         "rg_invalid_op", __func__, width, height, BS_NIB_FMT_U32, "reason", 13u);
        return BS_ANVIL_ERR_INVALID;
    }
    int rc = a->deps.polish_vt->pfx_run_alias_selftest(a->deps.polish, enc,
                                                       out_a_id, out_b_id, width, height);
    if (rc != BS_CORE_OK) return BS_ANVIL_ERR_INVALID;
    __atomic_fetch_add(&a->polish_ops_executed, 1ull, __ATOMIC_RELAXED);
    return BS_ANVIL_OK;
}

/* ============================================================================
 * Rev 25 Kind 11: Anvil Cast Contract (bs_anvil_cast_contract.h)
 * ============================================================================ */

static bs_buf_id anvil_cast_alloc_buf(struct bs_anvil *a, uint64_t byte_size) {
    bs_buf_id inv = { 0ull };
    if (!a || byte_size == 0ull || !a->deps.res || !a->deps.mem_vt || !a->deps.mem_vt->create_buf) {
        return inv;
    }
    return a->deps.mem_vt->create_buf(a->deps.res, byte_size, NULL, 0u);
}

static void anvil_cast_destroy_buf(struct bs_anvil *a, bs_buf_id buf_id, uint64_t retire_serial) {
    if (!a || !BS_BUF_ID_IS_VALID(buf_id) || !a->deps.res || !a->deps.mem_vt ||
        !a->deps.mem_vt->destroy_buf) {
        return;
    }
    a->deps.mem_vt->destroy_buf(a->deps.res, buf_id, retire_serial);
}

static bs_tex_id anvil_cast_alloc_tex(struct bs_anvil *a, const bs_anvil_cast_tex_desc_t *desc) {
    bs_tex_id inv = { 0ull };
    if (!a || !desc || desc->width == 0u || desc->height == 0u || !a->deps.res ||
        !a->deps.mem_vt || !a->deps.mem_vt->create_tex) {
        return inv;
    }
    bs_core_texture_desc_t td;
    (void)bs_mem_zero(a->host_mem, &td, sizeof(td));
    td.width        = desc->width;
    td.height       = desc->height;
    td.pixel_format = desc->pixel_format;
    td.mip_levels   = desc->mip_levels ? desc->mip_levels : 1u;
    td.sample_count = 1u;
    uint32_t uf     = desc->usage_flags ? (desc->usage_flags & 0xFFu)
                                        : (BS_ANVIL_CAST_TEX_SHADER_READ |
                                           BS_ANVIL_CAST_TEX_SHADER_WRITE |
                                           BS_ANVIL_CAST_TEX_FORMAT_VIEW);
    if (desc->is_3d) {
        uint32_t d = desc->depth ? desc->depth : 1u;
        if (d > 2048u) d = 2048u;
        uf |= (3u << 8) | ((d & 0xFFFFu) << 16);
    } else if (desc->array_layers > 1u) {
        uint32_t lay = desc->array_layers;
        if (lay > 2048u) lay = 2048u;
        uf |= (1u << 8) | ((lay & 0xFFFFu) << 16);
    }
    td.usage_flags = uf;
    return a->deps.mem_vt->create_tex(a->deps.res, &td);
}

static void anvil_cast_destroy_tex(struct bs_anvil *a, bs_tex_id tex_id, uint64_t retire_serial) {
    if (!a || !BS_TEX_ID_IS_VALID(tex_id) || !a->deps.res || !a->deps.mem_vt ||
        !a->deps.mem_vt->destroy_tex) {
        return;
    }
    a->deps.mem_vt->destroy_tex(a->deps.res, tex_id, retire_serial);
}

static int anvil_cast_emit_copy(struct bs_anvil *a, struct bs_core_cmd_enc *enc,
                                const bs_anvil_cast_copy_t *cp) {
    if (!a || !enc || !cp ||
        (cp->copy_kind != BS_ANVIL_CAST_COPY_TEX_TO_BUF &&
         cp->copy_kind != BS_ANVIL_CAST_COPY_BUF_TO_TEX)) {
        return BS_ANVIL_ERR_INVALID;
    }
    bs_core_blit_copy_t bc;
    bs_anvil_blit_ids_t bids;
    (void)bs_mem_zero(a->host_mem, &bc, sizeof(bc));
    (void)bs_mem_zero(a->host_mem, &bids, sizeof(bids));
    bc.copy_kind     = cp->copy_kind;
    bc.src_offset    = cp->src_offset;
    bc.dst_offset    = cp->dst_offset;
    bc.byte_size     = cp->byte_size;
    bc.width         = cp->width;
    bc.height        = cp->height;
    bc.bytes_per_row = cp->bytes_per_row;
    bc.reserved      = (cp->mip & 0xFFFFu) | ((cp->slice & 0xFFFFu) << 16);
    bids.src_tex     = cp->src_tex;
    bids.dst_tex     = cp->dst_tex;
    bids.src_buf     = cp->src_buf;
    bids.dst_buf     = cp->dst_buf;
    return bs_anvil_emit_blit_copy(a, enc, &bids, &bc);
}

static const bs_anvil_cast_contract_v1_t kAnvilCastContractV1 = {
    .size           = (uint32_t)sizeof(bs_anvil_cast_contract_v1_t),
    .abi_version    = BS_ANVIL_CAST_CONTRACT_ABI_V1,
    .fmt_block_info = bs_anvil_fmt_block_info,
    .fmt_bpp        = bs_anvil_fmt_bpp,
    .alloc_buf      = anvil_cast_alloc_buf,
    .destroy_buf    = anvil_cast_destroy_buf,
    .alloc_tex      = anvil_cast_alloc_tex,
    .destroy_tex    = anvil_cast_destroy_tex,
    .emit_copy      = anvil_cast_emit_copy,
};

const bs_anvil_cast_contract_v1_t *bs_anvil_cast_get_contract_v1(void) {
    return &kAnvilCastContractV1;
}
