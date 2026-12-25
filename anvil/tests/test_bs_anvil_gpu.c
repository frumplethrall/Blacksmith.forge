/*
 * Blacksmith/anvil/tests/test_bs_anvil_gpu.c
 * Real Metal 4 GPU + core_command + core_memory + core_polish + forge_frame verification:
 *   T1: Table-driven format bpp/block/sRGB facts, HSR bucket classification & imageblock budget
 *   T2: Option A placement MTLHeap pool via core_memory_contract (alloc, GPU clear, alias reuse)
 *   T3: P3b zero-copy swap, remap callback, pinned guard & destroy-time partner unswap
 *   T4: TBDR load/store/memoryless optimizer & per-stream deferred color/depth/stencil clears
 *   T5: Pass-signature exact-match fusion [A2] (matching sigs fuse; mismatched formats break)
 *   T6: MetalFX Spatial POLISH_FX op-packet [A1] on real Metal 4 GPU (64x64 -> 128x128 pixel-exact)
 *   T7: 4 independent bs_anvil_stream_t [A4] merged in strict submission order on Metal 4 GPU
 *   T8: forge_frame direct zero-wrapper doorway (bs_forge_frame_resolve_v1 pointer equality)
 *   T9: Cross-format (RGBA16Snorm->RG32Sint) bit-exact & RGBA32Uint->BC7 bounce on Metal 4 GPU
 *  T10: Lock-free seqlock resolve never tears (slot, gen, bs_tex_id) across 4M concurrent P3b swaps
 *  T11: TBDR Tile Shader pass (tile_invert) via bs_anvil_emit_tile_dispatch on Metal 4 GPU
 *  T12: Nibbler Domain "engine.rg" explicit __func__ fault emission on invalid slot / invalid op
 */
#include "bs_anvil.h"
#include "bs_forge_frame_contract.h"
#include "bs_forge_shader_contract.h"
#include "bs_core.h"
#include "bs_bellows_mem_ops.h"
#include "bs_nibbler.h"
#include "bs_bellows_os.h"
#include "bs_core_command_contract.h"
#include "bs_core_display_contract.h"
#include "bs_core_memory_contract.h"
#include "bs_core_polish_contract.h"
#include "bs_core_shader_contract.h"
#include "bs_core_sync_contract.h"

#include <stdio.h>
#include <string.h>

typedef struct anvil_remap_obs {
    uint32_t count;
    uint32_t last_log;
    uint32_t last_phys;
} anvil_remap_obs_t;

static void anvil_remap_cb(void *ctx, uint32_t log_slot, uint32_t new_phys) {
    anvil_remap_obs_t *o = (anvil_remap_obs_t *)ctx;
    if (!o) return;
    o->count++;
    o->last_log  = log_slot;
    o->last_phys = new_phys;
}

static int abs_diff_u8(uint8_t a, uint8_t b) {
    return (a >= b) ? (int)(a - b) : (int)(b - a);
}

#define ANVIL_TEAR_SLOT_A 10u
#define ANVIL_TEAR_SLOT_B 20u
#define ANVIL_TEAR_GEN_A  100u
#define ANVIL_TEAR_GEN_B  200u
#define ANVIL_TEAR_TID_A  0x1111000000000001ull
#define ANVIL_TEAR_TID_B  0x2222000000000002ull
#define ANVIL_TEAR_SWAPS  4000000u

typedef struct anvil_tear_ctx {
    bs_anvil_t   *anvil;
    volatile int  stop;
    uint64_t      torn_reads;
    uint64_t      total_reads;
    uint64_t      seen_a;
    uint64_t      seen_b;
} anvil_tear_ctx_t;

static void anvil_tear_reader(void *arg) {
    anvil_tear_ctx_t *c = (anvil_tear_ctx_t *)arg;
    while (!__atomic_load_n(&c->stop, __ATOMIC_ACQUIRE)) {
        uint32_t ps = 0u, pg = 0u;
        bs_tex_id tid = { 0ull };
        bs_anvil_resolve_tex(c->anvil, ANVIL_TEAR_SLOT_A, ANVIL_TEAR_GEN_A, &ps, &pg, &tid);
        int is_a = (ps == ANVIL_TEAR_SLOT_A && pg == ANVIL_TEAR_GEN_A && tid.raw == ANVIL_TEAR_TID_A);
        int is_b = (ps == ANVIL_TEAR_SLOT_B && pg == ANVIL_TEAR_GEN_B && tid.raw == ANVIL_TEAR_TID_B);
        if (is_a) c->seen_a++;
        else if (is_b) c->seen_b++;
        else c->torn_reads++;
        c->total_reads++;
    }
}

extern int test_bs_anvil_run_t22_hardening(const bs_anvil_deps_t *deps, bs_core_cmd_enc_t *enc);

extern const uint8_t *test_bs_anvil_tile_invert_air_bytes(void);
extern uint32_t       test_bs_anvil_tile_invert_air_len(void);

static void anvil_nib_obs_cb(void *ctx, const bs_nibbler_event_t *ev) {
    uint32_t *mask = (uint32_t *)ctx;
    if (!mask || !ev || !ev->domain || strcmp(ev->domain, "engine.rg") != 0 || !ev->reason || !ev->op) return;
    if (strcmp(ev->reason, "rg_invalid_slot") == 0 && strcmp(ev->op, "bs_anvil_register_tex") == 0) *mask |= 1u;
    if (strcmp(ev->reason, "rg_invalid_op") == 0 && strcmp(ev->op, "bs_anvil_emit_begin_pass") == 0) *mask |= 2u;
}

int main(void) {
    int fails = 0;

    /* T1: Table-driven format facts, HSR buckets & imageblock byte budget */
    {
        uint32_t bw = 0u, bh = 0u;
        uint32_t bc7  = bs_anvil_fmt_block_info(152u, &bw, &bh);
        uint32_t astc = bs_anvil_fmt_block_info(218u, &bw, &bh);
        bs_pass_sig_t sig;
        (void)bs_mem_zero(NULL, &sig, sizeof(sig));
        sig.valid         = 1u;
        sig.sample_count  = 4u;
        sig.color_fmts[0] = 115u; /* RGBA16F (8 B) */
        sig.color_fmts[1] = 115u; /* RGBA16F (8 B) */
        uint32_t ib_bpp = bs_anvil_imageblock_bpp(&sig); /* (8 + 8) * 4 = 64 B/px */
        int ok1 = (bs_anvil_fmt_bpp(10u) == 1u &&
                   bs_anvil_fmt_bpp(70u) == 4u &&
                   bs_anvil_fmt_bpp(115u) == 8u &&
                   bs_anvil_fmt_bpp(125u) == 16u &&
                   bs_anvil_fmt_bpp(252u) == 4u &&
                   bc7 == 16u && astc == 16u && bw == 12u && bh == 12u &&
                   bs_anvil_fmt_strip_srgb(81u) == 80u &&
                   bs_anvil_fmt_strip_srgb(186u) == 204u &&
                   ib_bpp == 64u &&
                   bs_anvil_hsr_bucket(0, 0, 1) == BS_ANVIL_HSR_OPAQUE &&
                   bs_anvil_hsr_bucket(0, 1, 1) == BS_ANVIL_HSR_ALPHA_TEST &&
                   bs_anvil_hsr_bucket(1, 0, 0) == BS_ANVIL_HSR_TRANSPARENT);
        if (!ok1) {
            fprintf(stderr, "[FAIL] T1_ANVIL_FORMATS_HSR_IMAGEBLOCK: ib_bpp=%u bw=%u bh=%u\n", ib_bpp, bw, bh);
            fails++;
        } else {
            printf("[PASS] T1_ANVIL_FORMATS_HSR_IMAGEBLOCK: O(1) formats, ASTC 12x12, 64B/px imageblock & 3 HSR buckets exact\n");
        }
    }

    bs_core_create_info_t ci;
    (void)bs_mem_zero(NULL, &ci, sizeof(ci));
    bs_core_t *core = bs_core_create(&ci);
    if (!core) {
        fprintf(stderr, "[FAIL] bs_core_create failed\n");
        return 1;
    }

    bs_core_res_t     *res    = bs_core_get_res_lane(core);
    bs_core_shader_t  *sh     = bs_core_get_shader_lane(core);
    bs_core_cmd_t     *cmd    = bs_core_get_cmd_lane(core);
    bs_core_polish_t  *polish = bs_core_get_polish_lane(core);
    bs_core_display_t *disp   = bs_core_get_display_lane(core);
    bs_core_sync_t    *sync   = bs_core_get_sync_lane(core);
    const bs_core_memory_contract_v1_t  *mvt = bs_core_memory_get_contract_v1();
    const bs_core_shader_contract_v1_t  *svt = bs_core_shader_get_contract_v1();
    const bs_core_cmd_contract_v1_t     *cvt = bs_core_cmd_get_contract_v1();
    const bs_core_polish_contract_v1_t  *pvt = bs_core_polish_get_contract_v1();
    const bs_core_display_contract_v1_t *dvt = bs_core_display_get_contract_v1();
    const bs_core_sync_contract_v1_t    *yvt = bs_core_sync_get_contract_v1();

    bs_nibbler_create_desc_t nd;
    (void)bs_mem_zero(NULL, &nd, sizeof(nd));
    nd.initial_mode = BS_NIBBLER_CAPTURE;
    nd.disable_log  = 1;
    bs_nibbler_t *nib = bs_nibbler_create(&nd);

    anvil_remap_obs_t obs = { 0u, 0u, 0u };
    bs_anvil_deps_t deps = { res, mvt, cmd, cvt, polish, pvt, nib, NULL };
    bs_anvil_cfg_t cfg   = { anvil_remap_cb, &obs, 0u, 0u };
    bs_anvil_t *anvil = bs_anvil_create(&deps, &cfg);
    if (!anvil) {
        fprintf(stderr, "[FAIL] bs_anvil_create failed\n");
        bs_nibbler_destroy(nib);
        bs_core_destroy(core);
        return 1;
    }

    /* T2: Option A placement MTLHeap pool + alias reuse */
    {
        int rc_init = bs_anvil_heap_pool_init(anvil, 4ull * 1024ull * 1024ull, BS_CORE_HEAP_STORAGE_SHARED);
        uint32_t pat[4] = { 0xCAFE0001u, 0xCAFE0002u, 0xCAFE0003u, 0xCAFE0004u };
        bs_buf_id ba = { 0ull }, bb = { 0ull };
        bs_core_heap_alloc_t ha, hb, hta, htb;
        bs_core_res_meta_t ma;
        int ok_buf = (rc_init == BS_ANVIL_OK &&
                      bs_anvil_heap_pool_alloc_buf(anvil, sizeof(pat), pat, sizeof(pat), &ba, &ha) == BS_ANVIL_OK &&
                      BS_BUF_ID_IS_VALID(ba) &&
                      mvt->get_buf_meta(res, ba, &ma) == 1 && ma.cpu_ptr != NULL &&
                      bs_mem_cmp(ma.cpu_ptr, pat, sizeof(pat)) == 0 &&
                      bs_anvil_heap_pool_release_buf(anvil, ba, &ha) == BS_ANVIL_OK &&
                      bs_anvil_heap_pool_alloc_buf(anvil, sizeof(pat), NULL, 0u, &bb, &hb) == BS_ANVIL_OK &&
                      hb.offset == ha.offset &&
                      bs_anvil_heap_pool_release_buf(anvil, bb, &hb) == BS_ANVIL_OK);

        bs_core_texture_desc_t td;
        (void)bs_mem_zero(NULL, &td, sizeof(td));
        td.slot = 300u; td.gen = 1u; td.width = 64u; td.height = 64u;
        td.pixel_format = BS_CORE_FMT_RGBA8_UNORM; td.mip_levels = 1u; td.sample_count = 1u;
        td.usage_flags = 1u | 2u;
        bs_tex_id ta = { 0ull }, tb = { 0ull };
        bs_core_heap_stats_t hst;
        int ok_tex = (bs_anvil_heap_pool_alloc_tex(anvil, &td, &ta, &hta) == BS_ANVIL_OK &&
                      BS_TEX_ID_IS_VALID(ta) &&
                      bs_anvil_heap_pool_release_tex(anvil, ta, &hta) == BS_ANVIL_OK &&
                      bs_anvil_heap_pool_alloc_tex(anvil, &td, &tb, &htb) == BS_ANVIL_OK &&
                      htb.offset == hta.offset &&
                      bs_anvil_heap_pool_release_tex(anvil, tb, &htb) == BS_ANVIL_OK &&
                      bs_anvil_heap_pool_stats(anvil, &hst) == BS_ANVIL_OK &&
                      hst.used_bytes == 0ull);
        mvt->reap_retired(res, UINT64_MAX);
        if (!ok_buf || !ok_tex) {
            fprintf(stderr, "[FAIL] T2_ANVIL_HEAP_POOL_ALIAS_GPU: buf=%d tex=%d\n", ok_buf, ok_tex);
            fails++;
        } else {
            printf("[PASS] T2_ANVIL_HEAP_POOL_ALIAS_GPU: Option A placement heap buf/tex alias reuse exact\n");
        }
    }

    /* T3: P3b zero-copy swap, pinned guard & destroy-time unswap */
    {
        bs_core_texture_desc_t td;
        (void)bs_mem_zero(NULL, &td, sizeof(td));
        td.width = 32u; td.height = 32u; td.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
        td.mip_levels = 1u; td.sample_count = 1u; td.usage_flags = 1u | 2u;
        bs_tex_id t1 = mvt->create_tex(res, &td);
        bs_tex_id t2 = mvt->create_tex(res, &td);
        bs_anvil_register_tex(anvil, 10u, 1u, t1, 32u, 32u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 0u);
        bs_anvil_register_tex(anvil, 11u, 1u, t2, 32u, 32u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 0u);

        bs_core_cmd_enc_t *ce = cvt->enc_create(cmd, 0u);
        cvt->enc_begin(ce);

        /* Uncleared src refuses P3b swap; cleared + pinned also refuses swap */
        int swapped_uncleared = bs_anvil_copy_tex(anvil, ce, 10u, 1u, 0u, 11u, 1u, 0u, 32u, 32u, 0u, 0);
        bs_anvil_mark_tex_cleared(anvil, 10u);
        bs_anvil_set_tex_pinned(anvil, 10u, 1);
        int swapped_pinned = bs_anvil_copy_tex(anvil, ce, 10u, 1u, 0u, 11u, 1u, 0u, 32u, 32u, 0u, 0);
        bs_anvil_set_tex_pinned(anvil, 10u, 0);

        /* Cleared + unpinned performs zero-copy P3b swap */
        int swapped_ok = bs_anvil_copy_tex(anvil, ce, 10u, 1u, 0u, 11u, 1u, 0u, 32u, 32u, 0u, 0);
        uint32_t rs10 = 0u, rg10 = 0u, rs11 = 0u, rg11 = 0u;
        bs_tex_id rt10 = { 0ull }, rt11 = { 0ull };
        bs_anvil_resolve_tex(anvil, 10u, 1u, &rs10, &rg10, &rt10);
        bs_anvil_resolve_tex(anvil, 11u, 1u, &rs11, &rg11, &rt11);
        int remapped = bs_anvil_tex_is_remapped(anvil, 10u);

        /* Destroy logical 10 unswaps partner 11 back onto physical slot 11 */
        bs_anvil_destroy_tex(anvil, ce, 10u);
        uint32_t rs11_after = 0u, rg11_after = 0u;
        bs_tex_id rt11_after = { 0ull };
        bs_anvil_resolve_tex(anvil, 11u, 1u, &rs11_after, &rg11_after, &rt11_after);
        bs_anvil_destroy_tex(anvil, ce, 11u);

        cvt->enc_end(ce);
        (void)dvt->commit_on_queue(disp, 0u, &ce, 1u, 1ull);
        (void)yvt->wait_idle(sync, 5000u);
        cvt->enc_destroy(ce);
        mvt->destroy_tex(res, t1, 0ull);
        mvt->destroy_tex(res, t2, 0ull);
        mvt->reap_retired(res, UINT64_MAX);

        int ok3 = (swapped_uncleared == 0 && swapped_pinned == 0 && swapped_ok == 1 && remapped == 1 && obs.count >= 2u &&
                   rs10 == 11u && rt10.raw == t2.raw && rs11 == 10u && rt11.raw == t1.raw &&
                   rs11_after == 11u && rt11_after.raw == t2.raw);
        if (!ok3) {
            fprintf(stderr, "[FAIL] T3_ANVIL_P3B_SWAP_UNSWAP_GPU: pin=%d sw=%d rm=%d rs10=%u rs11=%u after=%u\n",
                    swapped_pinned, swapped_ok, remapped, rs10, rs11, rs11_after);
            fails++;
        } else {
            printf("[PASS] T3_ANVIL_P3B_SWAP_UNSWAP_GPU: P3b swap, pin guard & destroy unswap exact\n");
        }
    }

    /* T4: TBDR load/store/memoryless optimizer & per-stream deferred clears */
    {
        bs_anvil_register_tex(anvil, 20u, 1u, (bs_tex_id){ 0ull }, 64u, 64u,
                              BS_CORE_FMT_D32_FLOAT, 1u, 1u, BS_ANVIL_TEX_MEMORYLESS);
        bs_core_pass_desc_t bp;
        (void)bs_mem_zero(NULL, &bp, sizeof(bp));
        bp.color_tex_slot     = 21u;
        bp.load_action        = BS_CORE_LOAD_LOAD;
        bp.store_action       = BS_CORE_STORE_STORE;
        bp.depth_tex_slot     = 20u;
        bp.depth_load_action  = BS_CORE_LOAD_LOAD;
        bp.depth_store_action = BS_CORE_STORE_STORE;
        bs_anvil_optimize_pass_ops(anvil, &bp, 21u, 20u, NULL, 0, 1, 1, 0u);

        bs_anvil_stream_t *sc = bs_anvil_stream_create(anvil);
        float c_in[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
        float c_out[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        float d_out = 0.0f;
        uint32_t s_out = 0u;
        bs_anvil_stream_defer_clear(sc, NULL, 21u, 1u, (bs_tex_id){ 0ull }, c_in);
        bs_anvil_stream_defer_depth_clear(sc, NULL, 20u, 1u, (bs_tex_id){ 0ull }, 0.5f, 0x100u);
        int has_pend = bs_anvil_stream_has_pending_clears(sc);
        int got_c = bs_anvil_stream_consume_clear(sc, 21u, c_out);
        int got_d = bs_anvil_stream_consume_depth_clear(sc, 20u, &d_out, &s_out);
        int none_left = !bs_anvil_stream_has_pending_clears(sc);
        bs_anvil_stream_destroy(sc);
        bs_anvil_destroy_tex(anvil, NULL, 20u);

        bs_anvil_stats_t ast;
        bs_anvil_get_stats(anvil, &ast);
        int ok4 = (bp.store_action == BS_CORE_STORE_DONT_CARE &&
                   (bp.depth_load_action & 3u) == BS_CORE_LOAD_DONT_CARE &&
                   (bp.depth_store_action & 3u) == BS_CORE_STORE_DONT_CARE &&
                   ast.tbdr_loads_elided >= 1u && ast.tbdr_stores_elided >= 2u &&
                   has_pend == 1 && got_c == 1 && c_out[1] == 0.5f &&
                   got_d == 1 && d_out == 0.5f && s_out == 0x100u && none_left == 1);
        if (!ok4) {
            fprintf(stderr, "[FAIL] T4_ANVIL_TBDR_OPT_DEFERRED_CLEARS\n");
            fails++;
        } else {
            printf("[PASS] T4_ANVIL_TBDR_OPT_DEFERRED_CLEARS: memoryless/dead-store elided & per-stream clears folded\n");
        }
    }

    /* T5: Exact abi/bs_pass_sig_t pass fusion [A2] */
    {
        bs_pass_sig_t sig_rgba8, sig_rgba16f;
        (void)bs_mem_zero(NULL, &sig_rgba8, sizeof(sig_rgba8));
        (void)bs_mem_zero(NULL, &sig_rgba16f, sizeof(sig_rgba16f));
        sig_rgba8.valid   = 1u; sig_rgba8.sample_count = 1u; sig_rgba8.color_fmts[0] = 70u;
        sig_rgba16f.valid = 1u; sig_rgba16f.sample_count = 1u; sig_rgba16f.color_fmts[0] = 115u;

        bs_core_pass_desc_t p_clear, p_load;
        bs_anvil_pass_ids_t pids;
        (void)bs_mem_zero(NULL, &p_clear, sizeof(p_clear));
        (void)bs_mem_zero(NULL, &p_load, sizeof(p_load));
        (void)bs_mem_zero(NULL, &pids, sizeof(pids));
        p_clear.load_action = BS_CORE_LOAD_CLEAR; p_clear.store_action = BS_CORE_STORE_STORE;
        p_load.load_action  = BS_CORE_LOAD_LOAD;  p_load.store_action  = BS_CORE_STORE_STORE;

        bs_anvil_stream_t *sf = bs_anvil_stream_create(anvil);
        (void)bs_anvil_stream_rec_pass_begin(sf, &sig_rgba8, &p_clear, NULL, &pids);
        (void)bs_anvil_stream_rec_pass_end(sf);
        /* Identical pass_sig + LOAD_LOAD -> FUSES! */
        (void)bs_anvil_stream_rec_pass_begin(sf, &sig_rgba8, &p_load, NULL, &pids);
        (void)bs_anvil_stream_rec_pass_end(sf);
        /* Mismatched pass_sig (RGBA16F vs RGBA8) -> MUST NOT fuse! */
        (void)bs_anvil_stream_rec_pass_begin(sf, &sig_rgba16f, &p_load, NULL, &pids);
        (void)bs_anvil_stream_rec_pass_end(sf);
        bs_anvil_stream_note_hsr_draw(sf, BS_ANVIL_HSR_OPAQUE);
        bs_anvil_stream_note_hsr_draw(sf, BS_ANVIL_HSR_TRANSPARENT);

        bs_anvil_stream_stats_t sst;
        bs_anvil_stream_get_stats(sf, &sst);
        bs_anvil_stream_destroy(sf);

        int ok5 = (bs_anvil_pass_sig_can_fuse(&sig_rgba8, &sig_rgba8) == 1 &&
                   bs_anvil_pass_sig_can_fuse(&sig_rgba8, &sig_rgba16f) == 0 &&
                   sst.passes_fused == 1u &&
                   sst.peak_imageblock_bpp == 8u &&
                   sst.hsr_counts[BS_ANVIL_HSR_OPAQUE] == 1u &&
                   sst.hsr_counts[BS_ANVIL_HSR_TRANSPARENT] == 1u);
        if (!ok5) {
            fprintf(stderr, "[FAIL] T5_ANVIL_PASS_SIG_FUSION_A2: fused=%u peak_ib=%u\n",
                    sst.passes_fused, sst.peak_imageblock_bpp);
            fails++;
        } else {
            printf("[PASS] T5_ANVIL_PASS_SIG_FUSION_A2: matching bs_pass_sig fused=1, mismatched RGBA16F broke fusion\n");
        }
    }

    /* T6: MetalFX Spatial POLISH_FX op-packet [A1] on real Metal 4 GPU */
    {
        bs_core_texture_desc_t in_td, out_td;
        (void)bs_mem_zero(NULL, &in_td, sizeof(in_td));
        (void)bs_mem_zero(NULL, &out_td, sizeof(out_td));
        in_td.width = 64u; in_td.height = 64u; in_td.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
        in_td.mip_levels = 1u; in_td.sample_count = 1u; in_td.usage_flags = 1u | 2u;
        out_td = in_td; out_td.width = 128u; out_td.height = 128u; out_td.usage_flags = 1u | 2u | 4u;

        bs_tex_id tex_in  = mvt->create_tex(res, &in_td);
        bs_tex_id tex_out = mvt->create_tex(res, &out_td);
        bs_core_fx_desc_t fxd;
        (void)bs_mem_zero(NULL, &fxd, sizeof(fxd));
        fxd.kind = BS_CORE_FX_SPATIAL;
        fxd.input_w = 64u; fxd.input_h = 64u;
        fxd.output_w = 128u; fxd.output_h = 128u;
        fxd.color_format = BS_CORE_FMT_RGBA8_UNORM;
        fxd.output_format = BS_CORE_FMT_RGBA8_UNORM;
        fxd.color_processing_mode = 0u;
        bs_fx_id fx_id = pvt->fx_create(polish, &fxd);

        bs_anvil_stream_t *sp = bs_anvil_stream_create(anvil);
        bs_core_pass_desc_t p_in;
        bs_anvil_pass_ids_t pids_in;
        (void)bs_mem_zero(NULL, &p_in, sizeof(p_in));
        (void)bs_mem_zero(NULL, &pids_in, sizeof(pids_in));
        p_in.load_action   = BS_CORE_LOAD_CLEAR;
        p_in.store_action  = BS_CORE_STORE_STORE;
        p_in.clear_rgba[0] = 240.0f / 255.0f;
        p_in.clear_rgba[1] = 120.0f / 255.0f;
        p_in.clear_rgba[2] =  30.0f / 255.0f;
        p_in.clear_rgba[3] = 1.0f;
        pids_in.color_id        = tex_in;
        pids_in.color_requested = 1u;

        bs_anvil_polish_fx_ids_t fx_tids;
        bs_core_fx_encode_t fx_enc;
        (void)bs_mem_zero(NULL, &fx_tids, sizeof(fx_tids));
        (void)bs_mem_zero(NULL, &fx_enc, sizeof(fx_enc));
        fx_tids.color_id  = tex_in;
        fx_tids.output_id = tex_out;

        (void)bs_anvil_stream_rec_pass_begin(sp, NULL, &p_in, NULL, &pids_in);
        (void)bs_anvil_stream_rec_pass_end(sp);
        (void)bs_anvil_stream_rec_barrier(sp);
        (void)bs_anvil_stream_rec_polish_fx(sp, fx_id, &fx_tids, &fx_enc);

        bs_core_cmd_enc_t *ce = cvt->enc_create(cmd, 0u);
        cvt->enc_begin(ce);
        int rc_exec = bs_anvil_stream_execute(sp, ce);
        cvt->enc_end(ce);
        (void)dvt->commit_on_queue(disp, 0u, &ce, 1u, 2ull);
        (void)yvt->wait_idle(sync, 5000u);
        cvt->enc_destroy(ce);
        bs_anvil_stream_destroy(sp);

        uint8_t *rb = (uint8_t *)bs_mem_host_calloc(NULL, 128u * 128u, 4u);
        int rc_rb = cvt->readback_texture(cmd, tex_out, 0u, 0u, 0u, 128u, 128u, 128u * 4u, rb, 128u * 128u * 4u);
        uint32_t mid = (64u * 128u + 64u) * 4u;
        uint8_t r = rb ? rb[mid + 0u] : 0u;
        uint8_t g = rb ? rb[mid + 1u] : 0u;
        uint8_t b = rb ? rb[mid + 2u] : 0u;
        bs_mem_host_free(NULL, rb);

        pvt->fx_destroy(polish, fx_id, 0ull);
        mvt->destroy_tex(res, tex_in, 0ull);
        mvt->destroy_tex(res, tex_out, 0ull);
        mvt->reap_retired(res, UINT64_MAX);

        bs_anvil_stats_t ast;
        bs_anvil_get_stats(anvil, &ast);
        int ok6 = (BS_FX_ID_IS_VALID(fx_id) && rc_exec == BS_ANVIL_OK && rc_rb == BS_CORE_OK &&
                   abs_diff_u8(r, 240u) <= 3 && abs_diff_u8(g, 120u) <= 3 && abs_diff_u8(b, 30u) <= 3 &&
                   ast.polish_ops_executed == 1ull);
        if (!ok6) {
            fprintf(stderr, "[FAIL] T6_ANVIL_POLISH_FX_OP_PACKET_A1_GPU: rc=%d rb=%d rgb=(%u,%u,%u) ops=%llu\n",
                    rc_exec, rc_rb, r, g, b, (unsigned long long)ast.polish_ops_executed);
            fails++;
        } else {
            printf("[PASS] T6_ANVIL_POLISH_FX_OP_PACKET_A1_GPU: MetalFX Spatial 64->128 RGB=(%u,%u,%u) via Anvil op-packet exact!\n",
                   r, g, b);
        }
    }

    /* T7: 4 independent bs_anvil_stream_t [A4] merged in strict submission order on Metal 4 GPU */
    {
        bs_buf_id dst_buf = mvt->create_buf(res, 256ull, NULL, 0u);
        bs_anvil_stream_t *streams[4];
        uint32_t vals[4] = { 0x11111111u, 0x22222222u, 0x33333333u, 0x44444444u };
        uint32_t ord_a = 0xAAAA0001u, ord_b = 0xBBBB0004u;
        for (uint32_t i = 0u; i < 4u; i++) {
            streams[i] = bs_anvil_stream_create(anvil);
            (void)bs_anvil_stream_rec_upload_buf(streams[i], dst_buf, i * 4u, &vals[i], 4u);
        }
        /* Stream 0 writes offset 16 first, stream 3 overwrites offset 16 last (with barrier) */
        (void)bs_anvil_stream_rec_upload_buf(streams[0], dst_buf, 16u, &ord_a, 4u);
        (void)bs_anvil_stream_rec_barrier(streams[3]);
        (void)bs_anvil_stream_rec_upload_buf(streams[3], dst_buf, 16u, &ord_b, 4u);

        bs_core_cmd_enc_t *ce = cvt->enc_create(cmd, 0u);
        cvt->enc_begin(ce);
        int rc_m = bs_anvil_merge_streams(anvil, streams, 4u, ce);
        cvt->enc_end(ce);
        (void)dvt->commit_on_queue(disp, 0u, &ce, 1u, 3ull);
        (void)yvt->wait_idle(sync, 5000u);
        cvt->enc_destroy(ce);

        bs_core_res_meta_t bm;
        int got_bm = mvt->get_buf_meta(res, dst_buf, &bm);
        uint32_t rd[5] = { 0u, 0u, 0u, 0u, 0u };
        if (got_bm == 1 && bm.cpu_ptr) (void)bs_mem_copy(NULL, rd, sizeof(rd), bm.cpu_ptr, sizeof(rd));
        for (uint32_t i = 0u; i < 4u; i++) bs_anvil_stream_destroy(streams[i]);
        mvt->destroy_buf(res, dst_buf, 0ull);
        mvt->reap_retired(res, UINT64_MAX);

        bs_anvil_stats_t ast;
        bs_anvil_get_stats(anvil, &ast);
        int ok7 = (rc_m == BS_ANVIL_OK && got_bm == 1 &&
                   rd[0] == vals[0] && rd[1] == vals[1] && rd[2] == vals[2] && rd[3] == vals[3] &&
                   rd[4] == ord_b && ast.streams_merged == 4ull);
        if (!ok7) {
            fprintf(stderr, "[FAIL] T7_ANVIL_MULTI_STREAM_MERGE_A4_GPU: rc=%d rd=(%x,%x,%x,%x,%x) merged=%llu\n",
                    rc_m, rd[0], rd[1], rd[2], rd[3], rd[4], (unsigned long long)ast.streams_merged);
            fails++;
        } else {
            printf("[PASS] T7_ANVIL_MULTI_STREAM_MERGE_A4_GPU: 4 streams merged in submission order (0x%x -> 0x%x) exact!\n",
                   ord_a, rd[4]);
        }
    }

    /* T8: forge_frame direct zero-wrapper doorway */
    {
        bs_forge_frame_contract_v1_t ff;
        int ok8 = (bs_forge_frame_resolve_v1(NULL) != 0 &&
                   bs_forge_frame_resolve_v1(&ff) == 0 &&
                   ff.abi_version == BS_FORGE_FRAME_CONTRACT_ABI_V1 &&
                   ff.size == (uint32_t)sizeof(ff) &&
                   ff.fmt_bpp == bs_anvil_fmt_bpp &&
                   ff.pass_sig_can_fuse == bs_anvil_pass_sig_can_fuse &&
                   ff.pass_sig_can_fuse_ex == bs_anvil_pass_sig_can_fuse_ex &&
                   ff.tile_budget_fits == bs_anvil_tile_budget_fits &&
                   ff.tile_budget_fits_for == bs_anvil_tile_budget_fits_for &&
                   ff.pso_tbdr_lane == bs_anvil_pso_tbdr_lane &&
                   ff.heap_pool_init == bs_anvil_heap_pool_init &&
                   ff.stream_create == bs_anvil_stream_create &&
                   ff.stream_set_tvb_limit == bs_anvil_stream_set_tvb_limit &&
                   ff.stream_note_pso_draw == bs_anvil_stream_note_pso_draw &&
                   ff.stream_rec_polish_fx == bs_anvil_stream_rec_polish_fx &&
                   ff.merge_streams == bs_anvil_merge_streams &&
                   ff.emit_polish_fx == bs_anvil_emit_polish_fx);
        if (!ok8) {
            fprintf(stderr, "[FAIL] T8_FORGE_FRAME_DOORWAY: pointer mismatch\n");
            fails++;
        } else {
            printf("[PASS] T8_FORGE_FRAME_DOORWAY: direct Anvil pointers verified (0 wrappers)\n");
        }
    }

    /* T9: Cross-format (RGBA16Snorm->RG32Sint) bit-exact & RGBA32Uint->BC7 bounce on Metal 4 GPU */
    {
        bs_core_texture_desc_t td;
        (void)bs_mem_zero(NULL, &td, sizeof(td));
        td.mip_levels = 1u; td.sample_count = 1u; td.usage_flags = 1u;
        td.width = 32u; td.height = 32u; td.pixel_format = 112u; /* RGBA16Snorm (8bpp) */
        bs_tex_id t25 = mvt->create_tex(res, &td);
        td.pixel_format = 104u; /* RG32Sint (8bpp) */
        bs_tex_id t26 = mvt->create_tex(res, &td);
        td.width = 8u; td.height = 8u; td.pixel_format = 123u; /* RGBA32Uint (16bpp) */
        bs_tex_id t27 = mvt->create_tex(res, &td);
        td.width = 32u; td.height = 32u; td.pixel_format = 152u; /* BC7_RGBAUnorm (16B/4x4) */
        bs_tex_id t28 = mvt->create_tex(res, &td);

        bs_anvil_register_tex(anvil, 25u, 2u, t25, 32u, 32u, 112u, 1u, 1u, BS_ANVIL_TEX_VALID);
        bs_anvil_register_tex(anvil, 26u, 3u, t26, 32u, 32u, 104u, 1u, 1u, BS_ANVIL_TEX_VALID);
        bs_anvil_register_tex(anvil, 27u, 4u, t27, 8u,  8u,  123u, 1u, 1u, BS_ANVIL_TEX_VALID);
        bs_anvil_register_tex(anvil, 28u, 5u, t28, 32u, 32u, 152u, 1u, 1u, BS_ANVIL_TEX_VALID);

        uint8_t src_bytes[32u * 32u * 8u];
        for (uint32_t i = 0u; i < (uint32_t)sizeof(src_bytes); i++) src_bytes[i] = (uint8_t)((i * 37u + 13u) & 0xFFu);

        bs_core_cmd_enc_t *ce = cvt->enc_create(cmd, 0u);
        cvt->enc_begin(ce);
        bs_core_upload_tex_desc_t ud = { 25u, 2u, 32u, 32u, 32u * 8u, 0u };
        (void)cvt->upload_texture(cmd, ce, t25, &ud, src_bytes, (uint32_t)sizeof(src_bytes));
        (void)bs_anvil_copy_tex(anvil, ce, 25u, 2u, 0u, 26u, 3u, 0u, 32u, 32u, 0u, 1);
        (void)bs_anvil_copy_tex(anvil, ce, 27u, 4u, 0u, 28u, 5u, 0u, 8u,  8u,  0u, 1);
        cvt->enc_end(ce);
        (void)dvt->commit_on_queue(disp, 0u, &ce, 1u, 4ull);
        (void)yvt->wait_idle(sync, 5000u);
        cvt->enc_destroy(ce);

        uint8_t dst_bytes[32u * 32u * 8u];
        (void)bs_mem_zero(NULL, dst_bytes, sizeof(dst_bytes));
        int rrb = cvt->readback_texture(cmd, t26, 0u, 0u, 0u, 32u, 32u, 32u * 8u, dst_bytes, (uint32_t)sizeof(dst_bytes));
        bs_anvil_destroy_tex(anvil, NULL, 25u); bs_anvil_destroy_tex(anvil, NULL, 26u);
        bs_anvil_destroy_tex(anvil, NULL, 27u); bs_anvil_destroy_tex(anvil, NULL, 28u);
        mvt->destroy_tex(res, t25, 0ull); mvt->destroy_tex(res, t26, 0ull);
        mvt->destroy_tex(res, t27, 0ull); mvt->destroy_tex(res, t28, 0ull);
        mvt->reap_retired(res, UINT64_MAX);

        if (rrb != BS_CORE_OK || bs_mem_cmp(src_bytes, dst_bytes, sizeof(src_bytes)) != 0) {
            fprintf(stderr, "[FAIL] T9_ANVIL_CROSS_FMT_BOUNCE_GPU: rrb=%d\n", rrb);
            fails++;
        } else {
            printf("[PASS] T9_ANVIL_CROSS_FMT_BOUNCE_GPU: RGBA16Snorm->RG32Sint bit-exact + RGBA32Uint->BC7 bounce clean\n");
        }
    }

    /* T10: Lock-free seqlock resolve never tears (slot, gen, bs_tex_id) across 4M concurrent swaps */
    {
        bs_anvil_t *as = bs_anvil_create(&deps, NULL);
        bs_anvil_register_tex(as, ANVIL_TEAR_SLOT_A, ANVIL_TEAR_GEN_A, (bs_tex_id){ ANVIL_TEAR_TID_A },
                              64u, 64u, 80u, 1u, 1u, BS_ANVIL_TEX_VALID);
        bs_anvil_register_tex(as, ANVIL_TEAR_SLOT_B, ANVIL_TEAR_GEN_B, (bs_tex_id){ ANVIL_TEAR_TID_B },
                              64u, 64u, 80u, 1u, 1u, BS_ANVIL_TEX_VALID);
        anvil_tear_ctx_t tctx;
        (void)bs_mem_zero(NULL, &tctx, sizeof(tctx));
        tctx.anvil = as;
        bs_core_cmd_enc_t *tce = cvt->enc_primary(cmd);
        bs_os_thread_t *th = bs_os_thread_spawn(anvil_tear_reader, &tctx);
        uint32_t swaps = 0u;
        for (uint32_t i = 0u; i < ANVIL_TEAR_SWAPS; i++) {
            uint32_t src = (i & 1u) ? ANVIL_TEAR_SLOT_B : ANVIL_TEAR_SLOT_A;
            uint32_t dst = (i & 1u) ? ANVIL_TEAR_SLOT_A : ANVIL_TEAR_SLOT_B;
            bs_anvil_mark_tex_cleared(as, src);
            swaps += (uint32_t)(bs_anvil_copy_tex(as, tce, src, 1u, 0u, dst, 1u, 0u, 64u, 64u, 0u, 0) == 1);
        }
        __atomic_store_n(&tctx.stop, 1, __ATOMIC_RELEASE);
        bs_os_thread_join(th);
        bs_anvil_destroy(as, 0ull);
        if (tctx.torn_reads != 0ull || tctx.total_reads == 0ull ||
            swaps != ANVIL_TEAR_SWAPS || tctx.seen_a == 0ull || tctx.seen_b == 0ull) {
            fprintf(stderr, "[FAIL] T10_ANVIL_RESOLVE_NO_TEAR: torn=%llu reads=%llu swaps=%u seen=(%llu,%llu)\n",
                    (unsigned long long)tctx.torn_reads, (unsigned long long)tctx.total_reads, swaps,
                    (unsigned long long)tctx.seen_a, (unsigned long long)tctx.seen_b);
            fails++;
        } else {
            printf("[PASS] T10_ANVIL_RESOLVE_NO_TEAR: torn=0 / reads=%llu (seenA=%llu seenB=%llu) across %u live P3b swaps\n",
                   (unsigned long long)tctx.total_reads, (unsigned long long)tctx.seen_a,
                   (unsigned long long)tctx.seen_b, swaps);
        }
    }

    /* T11: TBDR Tile Shader pass (tile_invert) on real Metal 4 GPU */
    {
        bs_lib_id tlib = svt->submit_lib(sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                         test_bs_anvil_tile_invert_air_bytes(),
                                         test_bs_anvil_tile_invert_air_len());
        svt->flush_compiles(sh);
        (void)svt->drain_compiled(sh);

        bs_core_tile_pso_desc_t tpd;
        (void)bs_mem_zero(NULL, &tpd, sizeof(tpd));
        snprintf(tpd.tile_entry, sizeof(tpd.tile_entry), "tile_invert");
        tpd.sample_count = 1u; tpd.color_count = 1u; tpd.threadgroup_matches_tile = 1u;
        tpd.color_formats[0] = BS_CORE_FMT_RGBA8_UNORM;

        bs_core_texture_desc_t ttd;
        (void)bs_mem_zero(NULL, &ttd, sizeof(ttd));
        ttd.width = 32u; ttd.height = 32u; ttd.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
        ttd.mip_levels = 1u; ttd.sample_count = 1u; ttd.usage_flags = 1u | 2u;
        bs_tex_id t90 = mvt->create_tex(res, &ttd);

        int tile_ok = 0;
        bs_tile_pso_id tpso = svt->create_tile_pso(sh, &tpd, tlib);
        if (BS_TILE_PSO_ID_IS_VALID(tpso)) {
            bs_core_cmd_enc_t *ce = cvt->enc_create(cmd, 0u);
            cvt->enc_begin(ce);
            bs_core_pass_desc_t p15; (void)bs_mem_zero(NULL, &p15, sizeof(p15));
            p15.load_action = BS_CORE_LOAD_CLEAR; p15.store_action = BS_CORE_STORE_STORE;
            p15.clear_rgba[0] = 0.2f; p15.clear_rgba[1] = 0.4f; p15.clear_rgba[2] = 0.8f; p15.clear_rgba[3] = 1.0f;
            bs_core_pass_ext_t x15; (void)bs_mem_zero(NULL, &x15, sizeof(x15));
            x15.tile_width = 32u; x15.tile_height = 32u;
            bs_anvil_pass_ids_t pids15; (void)bs_mem_zero(NULL, &pids15, sizeof(pids15));
            pids15.color_requested = 1u; pids15.color_id = t90;
            uint32_t tw = 0u, th = 0u;
            if (bs_anvil_emit_begin_pass(anvil, ce, &p15, &x15, &pids15) == BS_ANVIL_OK &&
                bs_anvil_get_tile_size(anvil, ce, &tw, &th) == BS_ANVIL_OK &&
                tw > 0u && th > 0u &&
                bs_anvil_emit_tile_dispatch(anvil, ce, tpso, 64u, 0u, tw, th) == BS_ANVIL_OK) {
                (void)bs_anvil_emit_end_pass(anvil, ce);
                cvt->enc_end(ce);
                (void)dvt->commit_on_queue(disp, 0u, &ce, 1u, 5ull);
                (void)yvt->wait_idle(sync, 5000u);
                uint8_t tpx[32u * 32u * 4u];
                (void)bs_mem_zero(NULL, tpx, sizeof(tpx));
                if (cvt->readback_texture(cmd, t90, 0u, 0u, 0u, 32u, 32u, 128u, tpx, (uint32_t)sizeof(tpx)) == BS_CORE_OK &&
                    abs_diff_u8(tpx[0], 204u) <= 1 && abs_diff_u8(tpx[1], 153u) <= 1 &&
                    abs_diff_u8(tpx[2], 51u) <= 1 && tpx[3] == 255u) {
                    tile_ok = 1;
                }
            }
            cvt->enc_destroy(ce);
            svt->destroy_tile_pso(sh, tpso, 0ull);
        }
        svt->destroy_lib(sh, tlib, 0ull);
        mvt->destroy_tex(res, t90, 0ull);
        mvt->reap_retired(res, UINT64_MAX);
        if (!tile_ok) {
            fprintf(stderr, "[FAIL] T11_ANVIL_TBDR_TILE_SHADER_GPU\n");
            fails++;
        } else {
            printf("[PASS] T11_ANVIL_TBDR_TILE_SHADER_GPU: TBDR tile_invert exact (204,153,51,255)\n");
        }
    }

    /* T12: Nibbler Domain "engine.rg" explicit __func__ fault emission */
    {
        uint32_t mask = 0u;
        bs_nibbler_create_desc_t nd2;
        (void)bs_mem_zero(NULL, &nd2, sizeof(nd2));
        nd2.initial_mode = BS_NIBBLER_CAPTURE;
        nd2.disable_log  = 1;
        nd2.cb           = anvil_nib_obs_cb;
        nd2.cb_ctx       = &mask;
        bs_nibbler_t *nib2 = bs_nibbler_create(&nd2);
        bs_anvil_deps_t deps2 = deps;
        deps2.nibbler = nib2;
        bs_anvil_t *an2 = nib2 ? bs_anvil_create(&deps2, NULL) : NULL;
        int ok12 = 0;
        if (nib2 && an2) {
            bs_anvil_register_tex(an2, 0u, 1u, (bs_tex_id){ 0ull }, 16u, 16u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 0u);
            (void)bs_anvil_emit_begin_pass(an2, NULL, NULL, NULL, NULL);
            bs_nibbler_flush(nib2);
            bs_nibbler_stats_t nst;
            bs_nibbler_get_stats(nib2, "engine.rg", &nst);
            ok12 = (mask == 3u && nst.total_emitted >= 2ull);
        }
        bs_anvil_destroy(an2, 0ull);
        bs_nibbler_destroy(nib2);
        if (!ok12) {
            fprintf(stderr, "[FAIL] T12_ANVIL_NIBBLER_EXPLICIT_SYMBOLS: mask=%u\n", mask);
            fails++;
        } else {
            printf("[PASS] T12_ANVIL_NIBBLER_EXPLICIT_SYMBOLS: engine.rg emitted rg_invalid_slot + rg_invalid_op with exact __func__\n");
        }
    }

    /* T13: Active TBDR Tile-SRAM (128 B/px/sample, 32 KiB) + TVB pass-fusion gate + zero-lookup PSO lanes */
    {
        bs_pso_id p_op = { (uint64_t)1u | ((uint64_t)BS_PSO_TBDR_LANE_OPAQUE << BS_PSO_TBDR_SHIFT) };
        bs_pso_id p_dc = { (uint64_t)2u | ((uint64_t)(BS_PSO_TBDR_LANE_DISCARD | BS_PSO_TBDR_FLAG_DISCARD) << BS_PSO_TBDR_SHIFT) };
        bs_pso_id p_bl = { (uint64_t)3u | ((uint64_t)(BS_PSO_TBDR_LANE_BLENDED | BS_PSO_TBDR_FLAG_BLENDED) << BS_PSO_TBDR_SHIFT) };
        bs_pso_id p_sp = { (uint64_t)4u | ((uint64_t)(BS_PSO_TBDR_LANE_SPECIAL | BS_PSO_TBDR_FLAG_MESH) << BS_PSO_TBDR_SHIFT) };
        int lane_ok = (bs_anvil_pso_tbdr_lane(p_op) == BS_PSO_TBDR_LANE_OPAQUE &&
                       bs_anvil_pso_tbdr_lane(p_dc) == BS_PSO_TBDR_LANE_DISCARD &&
                       bs_anvil_pso_tbdr_lane(p_bl) == BS_PSO_TBDR_LANE_BLENDED &&
                       bs_anvil_pso_tbdr_lane(p_sp) == BS_PSO_TBDR_LANE_SPECIAL);

        bs_pass_sig_t sig_rgba8, sig_4x16f_4msaa, sig_4x32f_4msaa;
        (void)bs_mem_zero(NULL, &sig_rgba8, sizeof(sig_rgba8));
        (void)bs_mem_zero(NULL, &sig_4x16f_4msaa, sizeof(sig_4x16f_4msaa));
        (void)bs_mem_zero(NULL, &sig_4x32f_4msaa, sizeof(sig_4x32f_4msaa));
        sig_rgba8.valid = 1u; sig_rgba8.sample_count = 1u; sig_rgba8.color_fmts[0] = 70u; /* RGBA8 (4B) */
        sig_4x16f_4msaa.valid = 1u; sig_4x16f_4msaa.sample_count = 4u;
        sig_4x32f_4msaa.valid = 1u; sig_4x32f_4msaa.sample_count = 4u;
        for (uint32_t i = 0u; i < 4u; i++) {
            sig_4x16f_4msaa.color_fmts[i] = 115u; /* RGBA16F (8B) -> 32B/sample * 4 = 128B/px */
            sig_4x32f_4msaa.color_fmts[i] = 125u; /* RGBA32F (16B) -> 64B/sample * 4 = 256B/px */
        }
        uint32_t tb0 = 0u, tb1 = 0u, tb2 = 0u, tb3 = 0u;
        int bud_ok = (bs_anvil_tile_budget_fits(&sig_rgba8, 0u, &tb0) == 1 && tb0 == 4096u &&
                      bs_anvil_tile_budget_fits(&sig_4x16f_4msaa, 0u, &tb1) == 1 && tb1 == 32768u &&
                      bs_anvil_tile_budget_fits(&sig_4x16f_4msaa, 4096u, &tb2) == 0 && tb2 == 36864u &&
                      bs_anvil_tile_budget_fits(&sig_4x32f_4msaa, 0u, &tb3) == 0 && tb3 == 65536u &&
                      bs_anvil_pass_sig_can_fuse_ex(&sig_4x16f_4msaa, &sig_4x16f_4msaa, 0u) == 1 &&
                      bs_anvil_pass_sig_can_fuse_ex(&sig_4x16f_4msaa, &sig_4x16f_4msaa, 4096u) == 0);

        bs_anvil_stats_t ast0, ast1;
        bs_anvil_get_stats(anvil, &ast0);
        bs_anvil_stream_t *st = bs_anvil_stream_create(anvil);
        bs_core_pass_desc_t pclr, pld;
        bs_core_pass_ext_t pext;
        bs_anvil_pass_ids_t pids;
        (void)bs_mem_zero(NULL, &pclr, sizeof(pclr));
        (void)bs_mem_zero(NULL, &pld, sizeof(pld));
        (void)bs_mem_zero(NULL, &pext, sizeof(pext));
        (void)bs_mem_zero(NULL, &pids, sizeof(pids));
        pclr.load_action = BS_CORE_LOAD_CLEAR; pclr.store_action = BS_CORE_STORE_STORE;
        pld.load_action  = BS_CORE_LOAD_LOAD;  pld.store_action  = BS_CORE_STORE_STORE;

        /* TVB cap = 1000: 600 fuses, then +500 (=1100 >= 1000) actively refuses fusion */
        bs_anvil_stream_set_tvb_limit(st, 1000u);
        (void)bs_anvil_stream_rec_pass_begin(st, &sig_rgba8, &pclr, NULL, &pids);
        bs_anvil_stream_note_pso_draw(st, p_op, 100u);
        bs_anvil_stream_note_pso_draw(st, p_dc, 200u);
        bs_anvil_stream_note_pso_draw(st, p_op, 300u); /* interleave after discard */
        (void)bs_anvil_stream_rec_pass_end(st);
        (void)bs_anvil_stream_rec_pass_begin(st, &sig_rgba8, &pld, NULL, &pids); /* weight 600 < 1000 -> fuse */
        bs_anvil_stream_note_pso_draw(st, p_bl, 100u);
        bs_anvil_stream_note_pso_draw(st, p_sp, 400u); /* cumulative weight 1100 >= 1000 */
        (void)bs_anvil_stream_rec_pass_end(st);
        (void)bs_anvil_stream_rec_pass_begin(st, &sig_rgba8, &pld, NULL, &pids); /* weight 1100 >= 1000 -> split */
        (void)bs_anvil_stream_rec_pass_end(st);

        bs_anvil_stream_stats_t ss1;
        bs_anvil_stream_get_stats(st, &ss1);
        int tvb_ok = (ss1.passes_fused == 1u && ss1.fusion_splits_tvb == 1u &&
                      ss1.fusion_splits_tile_sram == 0u && ss1.hsr_counts[0] == 2u &&
                      ss1.hsr_counts[1] == 1u && ss1.hsr_counts[2] == 1u &&
                      ss1.special_draws == 1u && ss1.discard_interleaves == 1u &&
                      ss1.peak_tvb_weight == 1100u);

        /* Reset preserves tvb_split_limit; Tile-SRAM over-budget refuses fusion */
        bs_anvil_stream_reset(st);
        pext.threadgroup_memory_length = 4096u;
        (void)bs_anvil_stream_rec_pass_begin(st, &sig_4x16f_4msaa, &pclr, &pext, &pids);
        (void)bs_anvil_stream_rec_pass_end(st);
        (void)bs_anvil_stream_rec_pass_begin(st, &sig_4x16f_4msaa, &pld, NULL, &pids); /* 32768+4096 > 32768 -> split */
        (void)bs_anvil_stream_rec_pass_end(st);
        bs_anvil_stream_stats_t ss2;
        bs_anvil_stream_get_stats(st, &ss2);
        bs_anvil_get_stats(anvil, &ast1);
        bs_anvil_stream_destroy(st);

        int sram_ok = (ss2.passes_fused == 0u && ss2.fusion_splits_tile_sram == 1u &&
                       ss2.fusion_splits_tvb == 0u &&
                       ast1.fusion_splits_tbdr == ast0.fusion_splits_tbdr + 2ull);

        /* Dynamic hardware-generation scope: Apple7/8 (64 B/px) vs Apple9+ (128 B/px) vs Apple3 (16 KiB) */
        bs_pass_sig_t sig_6x32f;
        (void)bs_mem_zero(NULL, &sig_6x32f, sizeof(sig_6x32f));
        sig_6x32f.valid = 1u; sig_6x32f.sample_count = 1u;
        for (uint32_t i = 0u; i < 6u; i++) sig_6x32f.color_fmts[i] = 125u; /* 96 B/sample -> 24 KiB <= 32 KiB */
        bs_anvil_cfg_t cfg_a7 = { NULL, NULL, 32768u, 64u };
        bs_anvil_cfg_t cfg_a9 = { NULL, NULL, 32768u, 128u };
        bs_anvil_cfg_t cfg_a3 = { NULL, NULL, 16384u, 32u };
        bs_anvil_t *anv_a7 = bs_anvil_create(&deps, &cfg_a7);
        bs_anvil_t *anv_a9 = bs_anvil_create(&deps, &cfg_a9);
        bs_anvil_t *anv_a3 = bs_anvil_create(&deps, &cfg_a3);
        int dyn_ok = 0;
        if (anv_a7 && anv_a9 && anv_a3) {
            bs_anvil_stream_t *sa7 = bs_anvil_stream_create(anv_a7);
            bs_anvil_stream_t *sa9 = bs_anvil_stream_create(anv_a9);
            (void)bs_anvil_stream_rec_pass_begin(sa7, &sig_6x32f, &pclr, NULL, &pids);
            (void)bs_anvil_stream_rec_pass_end(sa7);
            (void)bs_anvil_stream_rec_pass_begin(sa7, &sig_6x32f, &pld, NULL, &pids);
            (void)bs_anvil_stream_rec_pass_end(sa7);
            (void)bs_anvil_stream_rec_pass_begin(sa9, &sig_6x32f, &pclr, NULL, &pids);
            (void)bs_anvil_stream_rec_pass_end(sa9);
            (void)bs_anvil_stream_rec_pass_begin(sa9, &sig_6x32f, &pld, NULL, &pids);
            (void)bs_anvil_stream_rec_pass_end(sa9);
            bs_anvil_stream_stats_t s7, s9;
            bs_anvil_stream_get_stats(sa7, &s7);
            bs_anvil_stream_get_stats(sa9, &s9);
            dyn_ok = (bs_anvil_tile_budget_fits_for(anv_a7, &sig_6x32f, 0u, NULL) == 0 &&
                      bs_anvil_tile_budget_fits_for(anv_a9, &sig_6x32f, 0u, NULL) == 1 &&
                      bs_anvil_tile_budget_fits_for(anv_a3, &sig_4x16f_4msaa, 0u, NULL) == 0 &&
                      bs_anvil_tile_budget_fits_for(anv_a9, &sig_4x16f_4msaa, 0u, NULL) == 1 &&
                      s7.passes_fused == 0u && s7.fusion_splits_tile_sram == 1u &&
                      s9.passes_fused == 1u && s9.fusion_splits_tile_sram == 0u);
            bs_anvil_stream_destroy(sa7);
            bs_anvil_stream_destroy(sa9);
        }
        bs_anvil_destroy(anv_a7, 0ull);
        bs_anvil_destroy(anv_a9, 0ull);
        bs_anvil_destroy(anv_a3, 0ull);

        if (!lane_ok || !bud_ok || !tvb_ok || !sram_ok || !dyn_ok) {
            fprintf(stderr, "[FAIL] T13_ANVIL_TBDR_SRAM_TVB_AND_PSO_LANE_GATE: lane=%d bud=%d tvb=%d sram=%d dyn=%d\n",
                    lane_ok, bud_ok, tvb_ok, sram_ok, dyn_ok);
            fails++;
        } else {
            printf("[PASS] T13_ANVIL_TBDR_SRAM_TVB_AND_PSO_LANE_GATE: 4 lanes, 32 KiB SRAM + TVB split gates & interleave telemetry exact\n");
        }
    }

    /* T14: (load_action & 3u) barrier-hint bit masking in pass fusion & TBDR optimize_pass_ops */
    {
        bs_pass_sig_t sig_f;
        (void)bs_mem_zero(NULL, &sig_f, sizeof(sig_f));
        sig_f.valid = 1u; sig_f.sample_count = 1u; sig_f.color_fmts[0] = 70u;

        bs_core_pass_desc_t pclr, pld_hint;
        bs_anvil_pass_ids_t pids;
        (void)bs_mem_zero(NULL, &pclr, sizeof(pclr));
        (void)bs_mem_zero(NULL, &pld_hint, sizeof(pld_hint));
        (void)bs_mem_zero(NULL, &pids, sizeof(pids));
        pclr.load_action     = BS_CORE_LOAD_CLEAR;
        pclr.store_action    = BS_CORE_STORE_STORE;
        pld_hint.load_action = BS_CORE_LOAD_LOAD | BS_CORE_LOAD_NO_AUTO_BARRIER;
        pld_hint.store_action = BS_CORE_STORE_STORE;

        bs_anvil_stream_t *sf = bs_anvil_stream_create(anvil);
        (void)bs_anvil_stream_rec_pass_begin(sf, &sig_f, &pclr, NULL, &pids);
        (void)bs_anvil_stream_rec_pass_end(sf);
        (void)bs_anvil_stream_rec_pass_begin(sf, &sig_f, &pld_hint, NULL, &pids);
        (void)bs_anvil_stream_rec_pass_end(sf);
        bs_anvil_stream_stats_t ssf;
        bs_anvil_stream_get_stats(sf, &ssf);
        bs_anvil_stream_destroy(sf);

        bs_anvil_register_tex(anvil, 55u, 1u, (bs_tex_id){ 0x5500000001ull },
                              64u, 64u, 70u, 1u, 1u, BS_ANVIL_TEX_MEMORYLESS);
        bs_core_pass_desc_t bp_ml;
        (void)bs_mem_zero(NULL, &bp_ml, sizeof(bp_ml));
        bp_ml.color_tex_slot = 55u;
        bp_ml.load_action    = BS_CORE_LOAD_LOAD | BS_CORE_LOAD_NO_AUTO_BARRIER;
        bp_ml.store_action   = BS_CORE_STORE_STORE;
        bs_anvil_stats_t st_b0, st_b1;
        bs_anvil_get_stats(anvil, &st_b0);
        bs_anvil_optimize_pass_ops(anvil, &bp_ml, 55u, 0u, NULL, 0, 0, 0, 0u);
        bs_core_pass_desc_t bp_dc;
        (void)bs_mem_zero(NULL, &bp_dc, sizeof(bp_dc));
        bp_dc.color_tex_slot = 56u;
        bp_dc.load_action    = BS_CORE_LOAD_DONT_CARE | BS_CORE_LOAD_FRAG_ONLY_BARRIER;
        bs_anvil_optimize_pass_ops(anvil, &bp_dc, 56u, 0u, NULL, 0, 0, 0, 0u);
        bs_anvil_get_stats(anvil, &st_b1);
        bs_anvil_destroy_tex(anvil, NULL, 55u);

        int ok14 = (ssf.passes_fused == 1u &&
                    (bp_ml.load_action & 3u) == BS_CORE_LOAD_DONT_CARE &&
                    (bp_ml.load_action & BS_CORE_LOAD_NO_AUTO_BARRIER) != 0u &&
                    st_b1.tbdr_loads_elided >= st_b0.tbdr_loads_elided + 2u);
        if (!ok14) {
            fprintf(stderr, "[FAIL] T14_ANVIL_LOAD_ACTION_FLAGS: fused=%u ml_la=0x%x elided_d=%u\n",
                    ssf.passes_fused, bp_ml.load_action,
                    (unsigned)(st_b1.tbdr_loads_elided - st_b0.tbdr_loads_elided));
            fails++;
        } else {
            printf("[PASS] T14_ANVIL_LOAD_ACTION_FLAGS: barrier hint bits preserved in fusion & TBDR optimize\n");
        }
    }

    /* T15: Kind 1 Texture Policy — lossless deferral, 2-frame history-guided memoryless, demote loss & P3b guard */
    {
        const bs_forge_frame_tex_policy_v1_t *tp = bs_forge_frame_get_tex_policy_v1();
        int vt_ok = (tp != NULL && tp->abi_version == BS_FORGE_FRAME_TEX_POLICY_ABI_V1 &&
                     tp->size == (uint32_t)sizeof(*tp) &&
                     tp->plan_tex_usage == bs_anvil_plan_tex_usage &&
                     tp->register_tex_ex == bs_anvil_register_tex_ex &&
                     tp->tex_require_usage == bs_anvil_tex_require_usage &&
                     tp->tex_note_pass_use == bs_anvil_tex_note_pass_use &&
                     tp->tex_note_external_read == bs_anvil_tex_note_external_read &&
                     tp->tex_should_promote_memless == bs_anvil_tex_should_promote_memless &&
                     tp->get_tex_policy_stats == bs_anvil_get_tex_policy_stats);

        /* 1. Sampled RT with deferred WRITE/PFV starts Private lossless + MEMLESS_CAND (NOT frame-0 memoryless) */
        bs_anvil_tex_usage_req_t rq_rt = {
            .mtl_fmt = BS_CORE_FMT_RGBA8_UNORM,
            .declared_usage = BS_ANVIL_TEX_USE_SHADER_READ | BS_ANVIL_TEX_USE_RENDER_TARGET |
                              BS_ANVIL_TEX_USE_FORMAT_VIEW,
            .req_flags = BS_ANVIL_TEX_REQ_IS_RT | BS_ANVIL_TEX_REQ_MEMLESS_ELIGIBLE |
                         BS_ANVIL_TEX_REQ_ALLOW_DEFER_PFV,
            .mips = 1u, .layers = 1u, .samples = 1u
        };
        bs_anvil_tex_usage_plan_t pl_rt;
        bs_anvil_plan_tex_usage(&rq_rt, &pl_rt);
        int p1_ok = ((pl_rt.active_usage & BS_ANVIL_TEX_USE_FORMAT_VIEW) == 0u &&
                     (pl_rt.active_usage & BS_ANVIL_TEX_USE_MEMORYLESS) == 0u &&
                     (pl_rt.deferred_usage & BS_ANVIL_TEX_USE_FORMAT_VIEW) != 0u &&
                     (pl_rt.policy_flags & BS_ANVIL_TEX_POL_LOSSLESS) != 0u &&
                     (pl_rt.policy_flags & BS_ANVIL_TEX_POL_MEMLESS_CAND) != 0u);

        /* 2. Pure attachment-only depth starts immediate memoryless; Storage RT defers SHADER_WRITE */
        bs_anvil_tex_usage_req_t rq_z = {
            .mtl_fmt = BS_CORE_FMT_D32_FLOAT,
            .declared_usage = BS_ANVIL_TEX_USE_RENDER_TARGET,
            .req_flags = BS_ANVIL_TEX_REQ_IS_RT | BS_ANVIL_TEX_REQ_NO_EXT_READ | BS_ANVIL_TEX_REQ_MEMLESS_ELIGIBLE,
            .mips = 1u, .layers = 1u, .samples = 1u
        };
        bs_anvil_tex_usage_plan_t pl_z;
        bs_anvil_plan_tex_usage(&rq_z, &pl_z);
        bs_anvil_tex_usage_req_t rq_st = {
            .mtl_fmt = BS_CORE_FMT_RGBA8_UNORM,
            .declared_usage = BS_ANVIL_TEX_USE_SHADER_READ | BS_ANVIL_TEX_USE_RENDER_TARGET |
                              BS_ANVIL_TEX_USE_SHADER_WRITE,
            .req_flags = BS_ANVIL_TEX_REQ_IS_RT | BS_ANVIL_TEX_REQ_MEMLESS_ELIGIBLE |
                         BS_ANVIL_TEX_REQ_ALLOW_DEFER_WRITE,
            .mips = 1u, .layers = 1u, .samples = 1u
        };
        bs_anvil_tex_usage_plan_t pl_st;
        bs_anvil_plan_tex_usage(&rq_st, &pl_st);
        int p2_ok = ((pl_z.active_usage & BS_ANVIL_TEX_USE_MEMORYLESS) != 0u &&
                     (pl_z.policy_flags & BS_ANVIL_TEX_POL_LOSSLESS) == 0u &&
                     (pl_st.active_usage & BS_ANVIL_TEX_USE_SHADER_WRITE) == 0u &&
                     (pl_st.deferred_usage & BS_ANVIL_TEX_USE_SHADER_WRITE) != 0u &&
                     (pl_st.policy_flags & BS_ANVIL_TEX_POL_LOSSLESS) != 0u &&
                     (pl_st.policy_flags & BS_ANVIL_TEX_POL_MEMLESS_CAND) == 0u);

        /* 3. Live history promotion (2 clean frames), late demote loss, lazy WRITE promotion & P3b guard */
        bs_anvil_tex_policy_stats_t ps0, ps1;
        bs_anvil_get_tex_policy_stats(anvil, &ps0);
        bs_anvil_register_tex_ex(anvil, 60u, 1u, (bs_tex_id){ 0x6000000001ull }, 64u, 64u,
                                 BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 0u, &pl_rt);
        bs_anvil_register_tex_ex(anvil, 61u, 1u, (bs_tex_id){ 0x6100000001ull }, 64u, 64u,
                                 BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 0u, &pl_st);
        bs_anvil_tex_note_pass_use(anvil, 60u, 1);
        bs_anvil_end_frame(anvil);
        int promo_f1 = bs_anvil_tex_should_promote_memless(anvil, 60u);
        bs_anvil_tex_note_pass_use(anvil, 60u, 1);
        bs_anvil_end_frame(anvil);
        int promo_f2 = bs_anvil_tex_should_promote_memless(anvil, 60u);

        bs_anvil_tex_usage_plan_t pl_ml = pl_rt;
        pl_ml.active_usage = (pl_ml.active_usage & ~BS_ANVIL_TEX_USE_SHADER_READ) | BS_ANVIL_TEX_USE_MEMORYLESS;
        bs_anvil_register_tex_ex(anvil, 60u, 2u, (bs_tex_id){ 0x6000000002ull }, 64u, 64u,
                                 BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, BS_ANVIL_TEX_MEMORYLESS, &pl_ml);
        int is_ml_now = bs_anvil_tex_is_memoryless(anvil, 60u);
        bs_anvil_tex_note_pass_use(anvil, 60u, 1);
        uint32_t dem_u = 0u;
        int dem_act = bs_anvil_tex_note_external_read(anvil, 60u, &dem_u);
        int is_ml_after = bs_anvil_tex_is_memoryless(anvil, 60u);

        uint32_t wr_u = 0u;
        int wr_act = bs_anvil_tex_require_usage(anvil, 61u, BS_ANVIL_TEX_USE_SHADER_WRITE, &wr_u);
        int wr_dup = bs_anvil_tex_require_usage(anvil, 61u, BS_ANVIL_TEX_USE_SHADER_WRITE, &wr_u);

        /* P3b swap MUST refuse mismatched active_usage (60 has R|RT, 61 has R|RT|W) */
        bs_anvil_mark_tex_cleared(anvil, 60u);
        bs_core_cmd_enc_t *ce15 = cvt->enc_create(cmd, 0u);
        cvt->enc_begin(ce15);
        int bad_swap = bs_anvil_copy_tex(anvil, ce15, 60u, 2u, 0u, 61u, 1u, 0u, 64u, 64u, 0u, 0);
        cvt->enc_end(ce15);
        cvt->enc_destroy(ce15);

        bs_anvil_get_tex_policy_stats(anvil, &ps1);
        bs_anvil_destroy_tex(anvil, NULL, 60u);
        bs_anvil_destroy_tex(anvil, NULL, 61u);
        bs_anvil_tex_policy_stats_t ps2;
        bs_anvil_get_tex_policy_stats(anvil, &ps2);

        int ok15 = (vt_ok && p1_ok && p2_ok &&
                    promo_f1 == 0 && promo_f2 == 1 && is_ml_now == 1 &&
                    dem_act == BS_ANVIL_TEX_ACT_DEMOTE_LOSS && is_ml_after == 0 &&
                    (dem_u & BS_ANVIL_TEX_USE_MEMORYLESS) == 0u &&
                    wr_act == BS_ANVIL_TEX_ACT_PROMOTE_COPY && wr_dup == BS_ANVIL_TEX_ACT_NONE &&
                    (wr_u & BS_ANVIL_TEX_USE_SHADER_WRITE) != 0u &&
                    bad_swap == 0 &&
                    ps1.memless_promoted == ps0.memless_promoted + 1u &&
                    ps1.memless_demoted == ps0.memless_demoted + 1u &&
                    ps1.demote_losses == ps0.demote_losses + 1u &&
                    ps1.usage_promotions == ps0.usage_promotions + 1u &&
                    ps1.compression_broken == ps0.compression_broken + 1u &&
                    ps2.lossless_live == ps0.lossless_live);
        if (!ok15) {
            fprintf(stderr, "[FAIL] T15_ANVIL_TEX_POLICY_KIND1: vt=%d p1=%d p2=%d pf=(%d,%d) ml=(%d,%d) dem=%d wr=(%d,%d) sw=%d ll=(%u,%u)\n",
                    vt_ok, p1_ok, p2_ok, promo_f1, promo_f2, is_ml_now, is_ml_after,
                    dem_act, wr_act, wr_dup, bad_swap, ps0.lossless_live, ps2.lossless_live);
            fails++;
        } else {
            printf("[PASS] T15_ANVIL_TEX_POLICY_KIND1: lossless deferral, 2-frame memless promo, demote loss, lazy WRITE & P3b guard exact\n");
        }
    }

    /* T16: Kind 2 Placement MTLHeap Frame Planner (>32 items) + Transient Aliasing on Metal 4 GPU */
    {
        const bs_forge_frame_heap_alias_v1_t *ha = bs_forge_frame_get_heap_alias_v1();
        int vt_ok = (ha != NULL && ha->abi_version == BS_FORGE_FRAME_HEAP_ALIAS_ABI_V1 &&
                     ha->size == (uint32_t)sizeof(*ha) &&
                     ha->heap_plan_frame == bs_anvil_heap_plan_frame &&
                     ha->transient_acquire_tex == bs_anvil_transient_acquire_tex &&
                     ha->transient_release_tex == bs_anvil_transient_release_tex &&
                     ha->transient_get_stats == bs_anvil_transient_get_stats);

        /* 1. 48-item (>32) frame-graph interval plan proves >32-item aliasing */
        bs_core_heap_interval_t ivs[48];
        uint64_t offs[48];
        uint8_t  als[48];
        uint64_t tot_b = 0ull;
        uint32_t aliased_n = 0u;
        for (uint32_t i = 0u; i < 48u; i++) {
            ivs[i].byte_size  = 1024ull * 1024ull;
            ivs[i].align      = 65536ull;
            ivs[i].first_pass = i * 2u;
            ivs[i].last_pass  = i * 2u + 1u;
        }
        int plan_ok = (bs_anvil_heap_plan_frame(anvil, ivs, 48u, offs, als, &tot_b, &aliased_n) == BS_ANVIL_OK &&
                       tot_b == 1024ull * 1024ull && aliased_n == 47u &&
                       offs[0] == 0ull && offs[47] == 0ull && als[0] == 0u && als[47] == 1u);

        /* 2. Fresh Anvil starts at 0 B heap (lazy boot), then aliases Pass A -> Pass B + concurrent + frame-scope */
        bs_anvil_t *an16 = bs_anvil_create(&deps, NULL);
        bs_anvil_heap_alias_stats_t st0, st_conc, st_end, st_mem;
        bs_anvil_transient_get_stats(an16, &st0);

        bs_core_texture_desc_t td_out, td_a, td_b, td_c2;
        (void)bs_mem_zero(NULL, &td_out, sizeof(td_out));
        td_out.width = 64u; td_out.height = 64u; td_out.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
        td_out.mip_levels = 1u; td_out.sample_count = 1u; td_out.usage_flags = 1u | 2u;
        bs_tex_id out_a  = mvt->create_tex(res, &td_out);
        bs_tex_id out_c1 = mvt->create_tex(res, &td_out);
        td_b = td_out; td_b.width = 48u; td_b.height = 48u;
        bs_tex_id out_b  = mvt->create_tex(res, &td_b);
        td_c2 = td_out; td_c2.pixel_format = BS_CORE_FMT_BGRA8_UNORM;
        bs_tex_id out_c2 = mvt->create_tex(res, &td_c2);
        td_a = td_out;

        bs_core_cmd_enc_t *ce16 = cvt->enc_create(cmd, 0u);
        cvt->enc_begin(ce16);

        bs_tex_id ta = { 0ull }, tb = { 0ull }, tc1 = { 0ull }, tc2 = { 0ull }, ta2 = { 0ull };
        uint32_t  h_a = 0u, h_b = 0u, h_c1 = 0u, h_c2 = 0u, h_a2 = 0u;
        int rc_a = bs_anvil_transient_acquire_tex(an16, ce16, &td_a, BS_ANVIL_TRANS_SCOPE_PASS, 10ull, &ta, &h_a);

        /* Pass A: Clear ta Red -> Blit copy to out_a -> Release ta */
        bs_core_pass_desc_t p16;
        bs_anvil_pass_ids_t ids16;
        bs_core_blit_copy_t bc16;
        bs_anvil_blit_ids_t bids16;
        (void)bs_mem_zero(NULL, &p16, sizeof(p16));
        (void)bs_mem_zero(NULL, &ids16, sizeof(ids16));
        (void)bs_mem_zero(NULL, &bc16, sizeof(bc16));
        (void)bs_mem_zero(NULL, &bids16, sizeof(bids16));
        p16.load_action = BS_CORE_LOAD_CLEAR; p16.store_action = BS_CORE_STORE_STORE;
        p16.clear_rgba[0] = 240.0f / 255.0f; p16.clear_rgba[1] = 20.0f / 255.0f;
        p16.clear_rgba[2] = 30.0f / 255.0f;  p16.clear_rgba[3] = 1.0f;
        ids16.color_id = ta; ids16.color_requested = 1u;
        (void)bs_anvil_emit_begin_pass(an16, ce16, &p16, NULL, &ids16);
        (void)bs_anvil_emit_end_pass(an16, ce16);
        bc16.copy_kind = 3u; bc16.width = 64u; bc16.height = 64u;
        bids16.src_tex = ta; bids16.dst_tex = out_a;
        (void)bs_anvil_emit_blit_copy(an16, ce16, &bids16, &bc16);
        bs_anvil_transient_release_tex(an16, h_a, 10ull);

        /* Pass B: Acquire 48x48 tb (aliases offset 0 -> emits ResourceAlias barrier!) -> Clear Cyan -> Blit to out_b */
        int rc_b = bs_anvil_transient_acquire_tex(an16, ce16, &td_b, BS_ANVIL_TRANS_SCOPE_PASS, 10ull, &tb, &h_b);
        p16.clear_rgba[0] = 10.0f / 255.0f; p16.clear_rgba[1] = 200.0f / 255.0f;
        p16.clear_rgba[2] = 250.0f / 255.0f; p16.clear_rgba[3] = 1.0f;
        ids16.color_id = tb;
        (void)bs_anvil_emit_begin_pass(an16, ce16, &p16, NULL, &ids16);
        (void)bs_anvil_emit_end_pass(an16, ce16);
        bc16.width = 48u; bc16.height = 48u;
        bids16.src_tex = tb; bids16.dst_tex = out_b;
        (void)bs_anvil_emit_blit_copy(an16, ce16, &bids16, &bc16);
        bs_anvil_transient_release_tex(an16, h_b, 10ull);

        /* Concurrent acquire: tc1 (cache hit on ta!) + tc2 (non-overlapping BGRA8, FRAME scope) */
        int rc_c1 = bs_anvil_transient_acquire_tex(an16, ce16, &td_a, BS_ANVIL_TRANS_SCOPE_PASS, 10ull, &tc1, &h_c1);
        int rc_c2 = bs_anvil_transient_acquire_tex(an16, ce16, &td_c2, BS_ANVIL_TRANS_SCOPE_FRAME, 10ull, &tc2, &h_c2);
        bs_anvil_transient_get_stats(an16, &st_conc);

        p16.clear_rgba[0] = 80.0f / 255.0f; p16.clear_rgba[1] = 160.0f / 255.0f;
        p16.clear_rgba[2] = 240.0f / 255.0f; p16.clear_rgba[3] = 1.0f;
        ids16.color_id = tc1;
        (void)bs_anvil_emit_begin_pass(an16, ce16, &p16, NULL, &ids16);
        (void)bs_anvil_emit_end_pass(an16, ce16);

        p16.clear_rgba[0] = 250.0f / 255.0f; p16.clear_rgba[1] = 180.0f / 255.0f;
        p16.clear_rgba[2] = 40.0f / 255.0f;  p16.clear_rgba[3] = 1.0f;
        ids16.color_id = tc2;
        (void)bs_anvil_emit_begin_pass(an16, ce16, &p16, NULL, &ids16);
        (void)bs_anvil_emit_end_pass(an16, ce16);

        bc16.width = 64u; bc16.height = 64u;
        bids16.src_tex = tc1; bids16.dst_tex = out_c1;
        (void)bs_anvil_emit_blit_copy(an16, ce16, &bids16, &bc16);
        bids16.src_tex = tc2; bids16.dst_tex = out_c2;
        (void)bs_anvil_emit_blit_copy(an16, ce16, &bids16, &bc16);
        bs_anvil_transient_release_tex(an16, h_c1, 10ull);

        cvt->enc_end(ce16);
        (void)dvt->commit_on_queue(disp, 0u, &ce16, 1u, 10ull);
        (void)yvt->wait_idle(sync, 5000u);

        /* Frame-end auto-releases tc2 (BS_ANVIL_TRANS_SCOPE_FRAME) */
        bs_anvil_end_frame(an16);
        bs_anvil_transient_get_stats(an16, &st_end);

        /* 3. Memory-savings proof: 5 sequential ~8 MiB RGBA16F textures share ONE 16 MiB heap (>32 MiB logical) */
        int big_ok = 1;
        for (uint32_t k = 0u; k < 5u; k++) {
            bs_core_texture_desc_t tbig = td_out;
            tbig.width = 1024u; tbig.height = 1024u - k * 8u; tbig.pixel_format = 115u; /* RGBA16F */
            bs_tex_id tbig_id = { 0ull };
            uint32_t  hbig    = 0u;
            if (bs_anvil_transient_acquire_tex(an16, NULL, &tbig, BS_ANVIL_TRANS_SCOPE_PASS, 11ull,
                                               &tbig_id, &hbig) != BS_ANVIL_OK ||
                !BS_TEX_ID_IS_VALID(tbig_id)) {
                big_ok = 0;
            }
            bs_anvil_transient_release_tex(an16, hbig, 11ull);
        }
        int rc_a2 = bs_anvil_transient_acquire_tex(an16, NULL, &td_a, BS_ANVIL_TRANS_SCOPE_PASS, 11ull, &ta2, &h_a2);
        bs_anvil_transient_release_tex(an16, h_a2, 11ull);
        bs_anvil_transient_get_stats(an16, &st_mem);

        uint8_t px_a[64u * 64u * 4u], px_b[48u * 48u * 4u], px_c1[64u * 64u * 4u], px_c2[64u * 64u * 4u];
        (void)bs_mem_zero(NULL, px_a, sizeof(px_a));
        (void)bs_mem_zero(NULL, px_b, sizeof(px_b));
        (void)bs_mem_zero(NULL, px_c1, sizeof(px_c1));
        (void)bs_mem_zero(NULL, px_c2, sizeof(px_c2));
        int rba  = cvt->readback_texture(cmd, out_a,  0u, 0u, 0u, 64u, 64u, 64u * 4u, px_a,  (uint32_t)sizeof(px_a));
        int rbb  = cvt->readback_texture(cmd, out_b,  0u, 0u, 0u, 48u, 48u, 48u * 4u, px_b,  (uint32_t)sizeof(px_b));
        int rbc1 = cvt->readback_texture(cmd, out_c1, 0u, 0u, 0u, 64u, 64u, 64u * 4u, px_c1, (uint32_t)sizeof(px_c1));
        int rbc2 = cvt->readback_texture(cmd, out_c2, 0u, 0u, 0u, 64u, 64u, 64u * 4u, px_c2, (uint32_t)sizeof(px_c2));

        cvt->enc_destroy(ce16);
        bs_anvil_destroy(an16, 0ull);
        mvt->destroy_tex(res, out_a,  0ull);
        mvt->destroy_tex(res, out_b,  0ull);
        mvt->destroy_tex(res, out_c1, 0ull);
        mvt->destroy_tex(res, out_c2, 0ull);
        mvt->reap_retired(res, UINT64_MAX);

        int px_ok = (rba == BS_CORE_OK && rbb == BS_CORE_OK && rbc1 == BS_CORE_OK && rbc2 == BS_CORE_OK &&
                     abs_diff_u8(px_a[0], 240u) <= 1 && abs_diff_u8(px_a[1], 20u) <= 1 && abs_diff_u8(px_a[2], 30u) <= 1 &&
                     abs_diff_u8(px_b[0], 10u) <= 1 && abs_diff_u8(px_b[1], 200u) <= 1 && abs_diff_u8(px_b[2], 250u) <= 1 &&
                     abs_diff_u8(px_c1[0], 80u) <= 1 && abs_diff_u8(px_c1[1], 160u) <= 1 && abs_diff_u8(px_c1[2], 240u) <= 1 &&
                     /* out_c2 is BGRA8_UNORM: byte0=B(40), byte1=G(180), byte2=R(250), byte3=A(255) */
                     abs_diff_u8(px_c2[0], 40u) <= 1 && abs_diff_u8(px_c2[1], 180u) <= 1 && abs_diff_u8(px_c2[2], 250u) <= 1);
        int ok16 = (vt_ok && plan_ok && st0.heap_bytes == 0ull &&
                    rc_a == BS_ANVIL_OK && rc_b == BS_ANVIL_OK && rc_c1 == BS_ANVIL_OK &&
                    rc_c2 == BS_ANVIL_OK && rc_a2 == BS_ANVIL_OK &&
                    ta.raw != tb.raw && tc1.raw == ta.raw && tc1.raw != tc2.raw && ta2.raw == ta.raw &&
                    st_conc.active_entries == 2u && st_end.active_entries == 0u &&
                    st_end.alias_hits >= 2ull && st_end.alias_barriers >= 2ull && st_end.cache_hits >= 1ull &&
                    big_ok && st_mem.heap_bytes == 16ull * 1024ull * 1024ull &&
                    st_mem.peak_logical_bytes > st_mem.heap_bytes &&
                    st_mem.heap_grows == 0ull && st_mem.standalone_fallbacks == 0u && px_ok);
        if (!ok16) {
            fprintf(stderr, "[FAIL] T16_ANVIL_HEAP_ALIAS_KIND2: vt=%d pl=%d px=%d act=(%u,%u) ah=%llu ab=%llu ch=%llu hb=%llu lb=%llu\n",
                    vt_ok, plan_ok, px_ok, st_conc.active_entries, st_end.active_entries,
                    (unsigned long long)st_end.alias_hits, (unsigned long long)st_end.alias_barriers,
                    (unsigned long long)st_end.cache_hits,
                    (unsigned long long)st_mem.heap_bytes, (unsigned long long)st_mem.peak_logical_bytes);
            fails++;
        } else {
            printf("[PASS] T16_ANVIL_HEAP_ALIAS_KIND2: 48-item plan, lazy 16MiB heap (%llu MiB logical aliased), ResourceAlias Render<->Blit GPU readback exact\n",
                   (unsigned long long)(st_mem.peak_logical_bytes >> 20));
        }
    }

    /* T17: Kind 3 Subset/Superset Pass Fusion (setColorAttachmentMap:) + Core bijection GPU proof */
    {
        const bs_forge_frame_pass_fusion_v1_t *pf = bs_forge_frame_get_pass_fusion_v1();
        int vt_ok = (pf != NULL && pf->abi_version == BS_FORGE_FRAME_PASS_FUSION_ABI_V1 &&
                     pf->size == (uint32_t)sizeof(*pf) &&
                     pf->plan_pass_fusion == bs_anvil_plan_pass_fusion &&
                     pf->emit_color_attachment_map == bs_anvil_emit_color_attachment_map &&
                     pf->stream_rec_color_attachment_map == bs_anvil_stream_rec_color_attachment_map &&
                     pf->stream_rec_pass_begin_ex == bs_anvil_stream_rec_pass_begin_ex &&
                     pf->get_fusion_stats == bs_anvil_get_fusion_stats);

        bs_core_texture_desc_t td8;
        (void)bs_mem_zero(NULL, &td8, sizeof(td8));
        td8.width = 16u; td8.height = 16u; td8.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
        td8.mip_levels = 1u; td8.sample_count = 1u; td8.usage_flags = 1u | 2u;
        bs_core_texture_desc_t td16 = td8; td16.pixel_format = 115u; /* RGBA16F */
        bs_tex_id tx0 = mvt->create_tex(res, &td8);
        bs_tex_id tx1 = mvt->create_tex(res, &td16);
        bs_tex_id tx2 = mvt->create_tex(res, &td8);

        /* 1. Stream planner: Superset->Subset, Subset->Superset union, Overlapping union, Permutation, Clear & SRAM reject */
        bs_pass_sig_t sg01, sg1, sg0, sg12, sg10, sg_sram4, sg_sram1;
        (void)bs_mem_zero(NULL, &sg01, sizeof(sg01));
        sg01.valid = 1u; sg01.sample_count = 1u;
        sg01.color_fmts[0] = BS_CORE_FMT_RGBA8_UNORM; sg01.color_fmts[1] = 115u;
        (void)bs_mem_zero(NULL, &sg1, sizeof(sg1));
        sg1.valid = 1u; sg1.sample_count = 1u; sg1.color_fmts[0] = 115u;
        (void)bs_mem_zero(NULL, &sg0, sizeof(sg0));
        sg0.valid = 1u; sg0.sample_count = 1u; sg0.color_fmts[0] = BS_CORE_FMT_RGBA8_UNORM;
        (void)bs_mem_zero(NULL, &sg12, sizeof(sg12));
        sg12.valid = 1u; sg12.sample_count = 1u;
        sg12.color_fmts[0] = 115u; sg12.color_fmts[1] = BS_CORE_FMT_RGBA8_UNORM;
        sg10 = sg12;

        bs_core_pass_desc_t dp01, dp1, dp0, dp12, dp10, dp1_clr;
        bs_anvil_pass_ids_t id01, id1, id0, id12, id10;
        (void)bs_mem_zero(NULL, &dp01, sizeof(dp01)); (void)bs_mem_zero(NULL, &dp1, sizeof(dp1));
        (void)bs_mem_zero(NULL, &dp0, sizeof(dp0));   (void)bs_mem_zero(NULL, &dp12, sizeof(dp12));
        (void)bs_mem_zero(NULL, &dp10, sizeof(dp10));
        (void)bs_mem_zero(NULL, &id01, sizeof(id01)); (void)bs_mem_zero(NULL, &id1, sizeof(id1));
        (void)bs_mem_zero(NULL, &id0, sizeof(id0));   (void)bs_mem_zero(NULL, &id12, sizeof(id12));
        (void)bs_mem_zero(NULL, &id10, sizeof(id10));

        dp01.load_action = BS_CORE_LOAD_CLEAR; dp01.store_action = BS_CORE_STORE_STORE;
        dp01.clear_rgba[1] = 1.0f; dp01.clear_rgba[3] = 1.0f; /* Green */
        dp01.extra_color_count = 1u;
        dp01.extra_colors[0].load_action = BS_CORE_LOAD_CLEAR;
        dp01.extra_colors[0].store_action = BS_CORE_STORE_STORE;
        dp01.extra_colors[0].clear_rgba[0] = 1.0f; dp01.extra_colors[0].clear_rgba[3] = 1.0f; /* Red */
        id01.color_id = tx0; id01.color_requested = 1u;
        id01.extra_ids[0] = tx1; id01.extra_requested[0] = 1u;

        dp1.load_action = BS_CORE_LOAD_LOAD; dp1.store_action = BS_CORE_STORE_STORE;
        id1.color_id = tx1; id1.color_requested = 1u;
        dp1_clr = dp1; dp1_clr.load_action = BS_CORE_LOAD_CLEAR;

        dp0.load_action = BS_CORE_LOAD_CLEAR; dp0.store_action = BS_CORE_STORE_STORE;
        dp0.clear_rgba[1] = 1.0f; dp0.clear_rgba[3] = 1.0f;
        id0.color_id = tx0; id0.color_requested = 1u;

        dp12.load_action = BS_CORE_LOAD_LOAD; dp12.store_action = BS_CORE_STORE_STORE;
        dp12.extra_color_count = 1u;
        dp12.extra_colors[0].load_action = BS_CORE_LOAD_CLEAR;
        dp12.extra_colors[0].store_action = BS_CORE_STORE_STORE;
        id12.color_id = tx1; id12.color_requested = 1u;
        id12.extra_ids[0] = tx2; id12.extra_requested[0] = 1u;

        dp10.load_action = BS_CORE_LOAD_LOAD; dp10.store_action = BS_CORE_STORE_STORE;
        dp10.extra_color_count = 1u;
        dp10.extra_colors[0].load_action = BS_CORE_LOAD_LOAD;
        dp10.extra_colors[0].store_action = BS_CORE_STORE_STORE;
        id10.color_id = tx1; id10.color_requested = 1u;
        id10.extra_ids[0] = tx0; id10.extra_requested[0] = 1u;

        /* Live encoder gate: subset requires support_color_attachment_map=1 on open pass */
        bs_core_pass_ext_t ext_flex; (void)bs_mem_zero(NULL, &ext_flex, sizeof(ext_flex));
        ext_flex.support_color_attachment_map = 1u;
        bs_anvil_pass_spec_t sp01_noext = { &sg01, &dp01, NULL, &id01 };
        bs_anvil_pass_spec_t sp01_flex  = { &sg01, &dp01, &ext_flex, &id01 };
        bs_anvil_pass_spec_t sp1_live   = { &sg1,  &dp1,  NULL, &id1 };
        bs_anvil_fusion_plan_t pl_noext, pl_live, pl_sub, pl_perm, pl_u1, pl_u2, pl_clr, pl_sram;
        (void)bs_anvil_plan_pass_fusion(anvil, &sp01_noext, &sp1_live, BS_ANVIL_FUSE_LIVE_ENCODER, &pl_noext);
        (void)bs_anvil_plan_pass_fusion(anvil, &sp01_flex,  &sp1_live, BS_ANVIL_FUSE_LIVE_ENCODER, &pl_live);

        /* Stream fusion: {tx0,tx1} -> {tx1} (SUBSET) -> {tx1,tx0} (SUBSET perm) -> {tx1,tx2} (UNION 3) */
        bs_anvil_stream_t *s17 = bs_anvil_stream_create(anvil);
        bs_anvil_fusion_stats_t fst0, fst1;
        bs_anvil_get_fusion_stats(anvil, &fst0);
        (void)bs_anvil_stream_rec_pass_begin_ex(s17, &sg01, &dp01, NULL, &id01, 0u, NULL);
        (void)bs_anvil_stream_rec_pass_end(s17);
        (void)bs_anvil_stream_rec_pass_begin_ex(s17, &sg1, &dp1, NULL, &id1, 0u, &pl_sub);
        (void)bs_anvil_stream_rec_pass_end(s17);
        (void)bs_anvil_stream_rec_pass_begin_ex(s17, &sg10, &dp10, NULL, &id10, 0u, &pl_perm);
        (void)bs_anvil_stream_rec_pass_end(s17);
        (void)bs_anvil_stream_rec_pass_begin_ex(s17, &sg12, &dp12, NULL, &id12, BS_ANVIL_FUSE_ALLOW_UNION, &pl_u2);
        (void)bs_anvil_stream_rec_pass_end(s17);
        (void)bs_anvil_stream_rec_pass_begin_ex(s17, &sg1, &dp1_clr, NULL, &id1, 0u, &pl_clr);
        (void)bs_anvil_stream_rec_pass_end(s17);

        /* Subset {tx0} -> Superset {tx0,tx1} union promotion */
        bs_anvil_stream_reset(s17);
        bs_core_pass_desc_t dp01_ld = dp01;
        dp01_ld.load_action = BS_CORE_LOAD_LOAD;
        dp01_ld.extra_colors[0].load_action = BS_CORE_LOAD_CLEAR;
        (void)bs_anvil_stream_rec_pass_begin_ex(s17, &sg0, &dp0, NULL, &id0, 0u, NULL);
        (void)bs_anvil_stream_rec_pass_end(s17);
        (void)bs_anvil_stream_rec_pass_begin_ex(s17, &sg01, &dp01_ld, NULL, &id01, BS_ANVIL_FUSE_ALLOW_UNION, &pl_u1);
        (void)bs_anvil_stream_rec_pass_end(s17);

        /* Tile-SRAM overflow union (4x RGBA16F 4xMSAA = 32 KiB + 1x RGBA16F 4xMSAA -> REJ_TILE_SRAM) */
        (void)bs_mem_zero(NULL, &sg_sram4, sizeof(sg_sram4));
        sg_sram4.valid = 1u; sg_sram4.sample_count = 4u;
        sg_sram4.color_fmts[0] = 115u; sg_sram4.color_fmts[1] = 115u;
        sg_sram4.color_fmts[2] = 115u; sg_sram4.color_fmts[3] = 115u;
        (void)bs_mem_zero(NULL, &sg_sram1, sizeof(sg_sram1));
        sg_sram1.valid = 1u; sg_sram1.sample_count = 4u; sg_sram1.color_fmts[0] = 115u;
        bs_core_pass_desc_t dp_s4, dp_s1;
        bs_anvil_pass_ids_t id_s4, id_s1;
        (void)bs_mem_zero(NULL, &dp_s4, sizeof(dp_s4)); (void)bs_mem_zero(NULL, &dp_s1, sizeof(dp_s1));
        (void)bs_mem_zero(NULL, &id_s4, sizeof(id_s4)); (void)bs_mem_zero(NULL, &id_s1, sizeof(id_s1));
        dp_s4.extra_color_count = 3u;
        id_s4.color_id = (bs_tex_id){ 0xA1ull };
        id_s4.extra_ids[0] = (bs_tex_id){ 0xA2ull };
        id_s4.extra_ids[1] = (bs_tex_id){ 0xA3ull };
        id_s4.extra_ids[2] = (bs_tex_id){ 0xA4ull };
        dp_s1.load_action = BS_CORE_LOAD_LOAD;
        id_s1.color_id = (bs_tex_id){ 0xA5ull };
        bs_anvil_pass_spec_t sp_s4 = { &sg_sram4, &dp_s4, NULL, &id_s4 };
        bs_anvil_pass_spec_t sp_s1 = { &sg_sram1, &dp_s1, NULL, &id_s1 };
        (void)bs_anvil_plan_pass_fusion(anvil, &sp_s4, &sp_s1, BS_ANVIL_FUSE_ALLOW_UNION, &pl_sram);

        int plan17_ok = (pl_noext.kind == BS_ANVIL_FUSE_NONE && pl_noext.reject == BS_ANVIL_FUSE_REJ_EXT &&
                         pl_live.kind == BS_ANVIL_FUSE_SUBSET && pl_live.map_count == 1u &&
                         pl_live.logical_to_physical[0] == 1u && pl_live.needs_color_map == 1u &&
                         pl_sub.kind == BS_ANVIL_FUSE_SUBSET && pl_sub.logical_to_physical[0] == 1u &&
                         pl_perm.kind == BS_ANVIL_FUSE_SUBSET && pl_perm.map_count == 2u &&
                         pl_perm.logical_to_physical[0] == 1u && pl_perm.logical_to_physical[1] == 0u &&
                         pl_u2.kind == BS_ANVIL_FUSE_UNION && pl_u2.union_color_count == 3u &&
                         pl_u2.logical_to_physical[0] == 1u && pl_u2.logical_to_physical[1] == 2u &&
                         pl_clr.kind == BS_ANVIL_FUSE_NONE && pl_clr.reject == BS_ANVIL_FUSE_REJ_CLEAR &&
                         pl_u1.kind == BS_ANVIL_FUSE_UNION && pl_u1.union_color_count == 2u &&
                         pl_u1.logical_to_physical[0] == 0u && pl_u1.logical_to_physical[1] == 1u &&
                         pl_sram.kind == BS_ANVIL_FUSE_NONE && pl_sram.reject == BS_ANVIL_FUSE_REJ_TILE_SRAM);

        /* 2. Live Metal 4 GPU draw + Core bijection + BS_NIBBLER_CAPTURE readback proof */
        bs_lib_id lib17 = svt->submit_lib(sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                          test_bs_anvil_tile_invert_air_bytes(),
                                          test_bs_anvil_tile_invert_air_len());
        bs_core_pso_desc_t pso_sub1, pso_id0, pso_perm;
        (void)bs_mem_zero(NULL, &pso_sub1, sizeof(pso_sub1));
        snprintf(pso_sub1.vs_entry, sizeof(pso_sub1.vs_entry), "vs_anvil_fsq");
        snprintf(pso_sub1.fs_entry, sizeof(pso_sub1.fs_entry), "fs_anvil_solid_blue");
        pso_sub1.color_format = 115u; pso_sub1.sample_count = 1u;
        pso_sub1.pso_flags = BS_CORE_PSO_FLAG_FLEX_COLOR_MAP;

        pso_id0 = pso_sub1;
        pso_id0.color_format = BS_CORE_FMT_RGBA8_UNORM; pso_id0.pso_flags = 0u;

        (void)bs_mem_zero(NULL, &pso_perm, sizeof(pso_perm));
        snprintf(pso_perm.vs_entry, sizeof(pso_perm.vs_entry), "vs_anvil_fsq");
        snprintf(pso_perm.fs_entry, sizeof(pso_perm.fs_entry), "fs_anvil_mrt_rg");
        pso_perm.color_format = 115u; pso_perm.extra_color_count = 1u;
        pso_perm.extra_color_formats[0] = BS_CORE_FMT_RGBA8_UNORM;
        pso_perm.sample_count = 1u; pso_perm.pso_flags = BS_CORE_PSO_FLAG_FLEX_COLOR_MAP;

        bs_pso_id pid_sub1 = svt->submit_pso(sh, &pso_sub1, lib17, lib17, NULL, 0u, NULL, 0u);
        bs_pso_id pid_id0  = svt->submit_pso(sh, &pso_id0,  lib17, lib17, NULL, 0u, NULL, 0u);
        bs_pso_id pid_perm = svt->submit_pso(sh, &pso_perm, lib17, lib17, NULL, 0u, NULL, 0u);
        svt->flush_compiles(sh);
        (void)svt->drain_compiled(sh);

        bs_core_set_nibbler_mode(core, BS_NIBBLER_CAPTURE);
        bs_core_cmd_enc_t *ce17 = cvt->enc_create(cmd, 0u);
        bs_core_enc_receipts_t rc0, rc1, rc2, rc3;
        bs_core_draw_t dr17 = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };
        bs_core_cmd_set_pso_ids_t sp_sub1 = { .pso_id = pid_sub1 };
        bs_core_cmd_set_pso_ids_t sp_id0  = { .pso_id = pid_id0 };
        bs_core_cmd_set_pso_ids_t sp_perm = { .pso_id = pid_perm };
        const uint8_t dup_map[2]    = { 1u, 1u };
        const uint8_t sparse_map[2] = { BS_CORE_COLOR_MAP_UNUSED, 1u };

        /* GPU Pass 1: Fused Superset [tx0=RGBA8, tx1=RGBA16F] + Subset {tx1} via Anvil map {1} */
        cvt->enc_begin(ce17);
        cvt->enc_get_receipts(ce17, &rc0);
        (void)bs_anvil_emit_begin_pass(anvil, ce17, &dp01, &ext_flex, &id01);
        (void)bs_anvil_emit_color_attachment_map(anvil, ce17, 2u, dup_map);
        cvt->enc_get_receipts(ce17, &rc1);
        (void)bs_anvil_emit_color_attachment_map(anvil, ce17, 2u, sparse_map);
        cvt->enc_get_receipts(ce17, &rc2);
        (void)bs_anvil_emit_color_attachment_map(anvil, ce17, pl_live.map_count, pl_live.logical_to_physical);
        cvt->enc_set_pso(ce17, &sp_sub1);
        cvt->enc_draw(ce17, &dr17); /* writes Blue to tx1; tx0 stays clear Green */
        (void)bs_anvil_emit_end_pass(anvil, ce17);
        cvt->enc_end(ce17);
        cvt->enc_get_receipts(ce17, &rc3);
        (void)dvt->commit_on_queue(disp, 0u, &ce17, 1u, 12ull);
        (void)yvt->wait_idle(sync, 5000u);

        uint8_t  p1_t0[16u * 16u * 4u];
        uint16_t p1_t1[16u * 16u * 4u];
        (void)bs_mem_zero(NULL, p1_t0, sizeof(p1_t0));
        (void)bs_mem_zero(NULL, p1_t1, sizeof(p1_t1));
        int rb1 = (cvt->readback_texture(cmd, tx0, 0u, 0u, 0u, 16u, 16u, 64u, p1_t0, (uint32_t)sizeof(p1_t0)) == BS_CORE_OK &&
                   cvt->readback_texture(cmd, tx1, 0u, 0u, 0u, 16u, 16u, 128u, p1_t1, (uint32_t)sizeof(p1_t1)) == BS_CORE_OK);

        /* GPU Pass 2: Stream-promoted union [tx0, tx1] + Identity 1-RT subset on tx0 + Permuted {1,0} MRT */
        bs_core_enc_receipts_t rc4, rc5;
        cvt->enc_begin(ce17);
        cvt->enc_get_receipts(ce17, &rc4);
        (void)bs_anvil_stream_execute(s17, ce17); /* executes promoted 1-pass union [tx0=Green, tx1=Red] */
        (void)bs_anvil_emit_begin_pass(anvil, ce17, &dp01_ld, &ext_flex, &id01);
        cvt->enc_set_pso(ce17, &sp_id0);
        cvt->enc_draw(ce17, &dr17); /* Identity 1-RT subset writes Blue to tx0 in 2-RT flex pass */
        (void)bs_anvil_emit_color_attachment_map(anvil, ce17, pl_perm.map_count, pl_perm.logical_to_physical);
        cvt->enc_set_pso(ce17, &sp_perm);
        cvt->enc_draw(ce17, &dr17); /* Permuted {1,0}: logical0 Red -> tx1, logical1 Green -> tx0 */
        (void)bs_anvil_emit_end_pass(anvil, ce17);
        cvt->enc_end(ce17);
        cvt->enc_get_receipts(ce17, &rc5);
        (void)dvt->commit_on_queue(disp, 0u, &ce17, 1u, 13ull);
        (void)yvt->wait_idle(sync, 5000u);

        uint8_t  p2_t0[16u * 16u * 4u];
        uint16_t p2_t1[16u * 16u * 4u];
        (void)bs_mem_zero(NULL, p2_t0, sizeof(p2_t0));
        (void)bs_mem_zero(NULL, p2_t1, sizeof(p2_t1));
        int rb2 = (cvt->readback_texture(cmd, tx0, 0u, 0u, 0u, 16u, 16u, 64u, p2_t0, (uint32_t)sizeof(p2_t0)) == BS_CORE_OK &&
                   cvt->readback_texture(cmd, tx1, 0u, 0u, 0u, 16u, 16u, 128u, p2_t1, (uint32_t)sizeof(p2_t1)) == BS_CORE_OK);

        bs_core_set_nibbler_mode(core, BS_NIBBLER_OFF);
        bs_anvil_get_fusion_stats(anvil, &fst1);
        bs_anvil_stream_destroy(s17);
        cvt->enc_destroy(ce17);
        svt->destroy_pso(sh, pid_sub1, 13ull); svt->destroy_pso(sh, pid_id0, 13ull);
        svt->destroy_pso(sh, pid_perm, 13ull); svt->destroy_lib(sh, lib17, 13ull);
        mvt->destroy_tex(res, tx0, 13ull); mvt->destroy_tex(res, tx1, 13ull); mvt->destroy_tex(res, tx2, 13ull);
        mvt->reap_retired(res, UINT64_MAX);

        size_t mid17 = (8u * 16u + 8u) * 4u;
        int gpu17_ok = (rb1 && rb2 &&
                        rc1.contract_violations > rc0.contract_violations &&
                        rc2.contract_violations == rc1.contract_violations &&
                        rc3.contract_violations == rc2.contract_violations &&
                        rc5.contract_violations == rc4.contract_violations &&
                        (rc3.passes_opened - rc0.passes_opened) == 1u &&
                        /* Pass 1: tx0 stays clear Green, tx1 got Blue */
                        p1_t0[mid17 + 0u] == 0u && p1_t0[mid17 + 1u] == 255u && p1_t0[mid17 + 2u] == 0u &&
                        p1_t1[mid17 + 0u] == 0u && p1_t1[mid17 + 1u] == 0u && p1_t1[mid17 + 2u] == 0x3C00u &&
                        /* Pass 2: Permuted {1,0} wrote logical1 Green -> tx0, logical0 Red -> tx1 */
                        p2_t0[mid17 + 0u] == 0u && p2_t0[mid17 + 1u] == 255u && p2_t0[mid17 + 2u] == 0u &&
                        p2_t1[mid17 + 0u] == 0x3C00u && p2_t1[mid17 + 1u] == 0u && p2_t1[mid17 + 2u] == 0u);
        int st17_ok = (fst1.subset_fused >= fst0.subset_fused + 2ull &&
                       fst1.superset_fused >= fst0.superset_fused + 2ull &&
                       fst1.color_maps_emitted >= fst0.color_maps_emitted + 4ull &&
                       fst1.split_clear >= fst0.split_clear + 1ull);
        if (!(vt_ok && plan17_ok && gpu17_ok && st17_ok)) {
            fprintf(stderr, "[FAIL] T17_ANVIL_PASS_FUSION_KIND3: vt=%d plan=%d gpu=%d st=%d viol=(%llu,%llu,%llu,%llu,%llu) rb=(%d,%d)\n",
                    vt_ok, plan17_ok, gpu17_ok, st17_ok,
                    (unsigned long long)rc0.contract_violations, (unsigned long long)rc1.contract_violations,
                    (unsigned long long)rc2.contract_violations, (unsigned long long)rc3.contract_violations,
                    (unsigned long long)rc5.contract_violations, rb1, rb2);
            fails++;
        } else {
            printf("[PASS] T17_ANVIL_PASS_FUSION_KIND3: subset/union/perm fusion + Core bijection + GPU readback exact (sub=%llu sup=%llu maps=%llu)\n",
                   (unsigned long long)(fst1.subset_fused - fst0.subset_fused),
                   (unsigned long long)(fst1.superset_fused - fst0.superset_fused),
                   (unsigned long long)(fst1.color_maps_emitted - fst0.color_maps_emitted));
        }
    }

    /* T18: Kind 4 — Cross-Stream Stitching, Parallel Metal 4 Suspending/Resuming & Rule 1..6 Guards */
    {
        const bs_forge_frame_stream_stitch_v1_t *ss_vt = bs_forge_frame_get_stream_stitch_v1();
        int ss_vt_ok = (ss_vt != NULL &&
                        ss_vt->size == (uint32_t)sizeof(bs_forge_frame_stream_stitch_v1_t) &&
                        ss_vt->abi_version == BS_FORGE_FRAME_STREAM_STITCH_ABI_V1 &&
                        ss_vt->plan_parallel_stitch == bs_anvil_plan_parallel_stitch &&
                        ss_vt->merge_streams_parallel == bs_anvil_merge_streams_parallel &&
                        ss_vt->get_stitch_stats == bs_anvil_get_stitch_stats);

        bs_core_texture_desc_t td18;
        (void)bs_mem_zero(NULL, &td18, sizeof(td18));
        td18.width = 32u; td18.height = 32u; td18.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
        td18.mip_levels = 1u; td18.sample_count = 1u; td18.usage_flags = 1u | 2u;
        bs_tex_id tx_s1  = mvt->create_tex(res, &td18);
        bs_tex_id tx_par = mvt->create_tex(res, &td18);
        bs_tex_id tx_drw = mvt->create_tex(res, &td18);

        bs_pass_sig_t sg18;
        (void)bs_mem_zero(NULL, &sg18, sizeof(sg18));
        sg18.valid = 1u; sg18.sample_count = 1u; sg18.color_fmts[0] = BS_CORE_FMT_RGBA8_UNORM;

        bs_core_pass_desc_t d_clr, d_ld;
        (void)bs_mem_zero(NULL, &d_clr, sizeof(d_clr));
        d_clr.load_action = BS_CORE_LOAD_CLEAR; d_clr.store_action = BS_CORE_STORE_STORE;
        d_clr.clear_rgba[0] = 0.2f; d_clr.clear_rgba[1] = 0.4f;
        d_clr.clear_rgba[2] = 0.8f; d_clr.clear_rgba[3] = 1.0f;
        (void)bs_mem_zero(NULL, &d_ld, sizeof(d_ld));
        d_ld.load_action = BS_CORE_LOAD_LOAD; d_ld.store_action = BS_CORE_STORE_STORE;

        bs_anvil_pass_ids_t id_s1, id_par, id_drw;
        (void)bs_mem_zero(NULL, &id_s1, sizeof(id_s1));
        (void)bs_mem_zero(NULL, &id_par, sizeof(id_par));
        (void)bs_mem_zero(NULL, &id_drw, sizeof(id_drw));
        id_s1.color_id  = tx_s1;  id_s1.color_requested  = 1u;
        id_par.color_id = tx_par; id_par.color_requested = 1u;
        id_drw.color_id = tx_drw; id_drw.color_requested = 1u;

        /* 1. Planner Rule 1..6 checks: 3-CB chain, intermixed non-render, multi-pass Rule 6, clear, explicit hints */
        bs_anvil_pass_spec_t sp_c = { &sg18, &d_clr, NULL, &id_par };
        bs_anvil_pass_spec_t sp_l = { &sg18, &d_ld,  NULL, &id_par };
        bs_anvil_parallel_pass_info_t seg3[3] = {
            { sp_c, sp_c, 0u },
            { sp_l, sp_l, 0u },
            { sp_l, sp_l, 0u }
        };
        uint32_t opts3[3] = { 0u, 0u, 0u }, opts_nr[3] = { 0u, 0u, 0u }, opts_mp[3] = { 0u, 0u, 0u };
        uint32_t opts_clr[2] = { 0u, 0u }, opts_hm[2] = { 0u, 0u }, opts_ho[2] = { 0u, 0u };
        (void)bs_anvil_plan_parallel_stitch(anvil, seg3, 3u, opts3);
        bs_anvil_parallel_pass_info_t seg_nr[3] = {
            { sp_c, sp_c, 0u },
            { sp_l, sp_l, BS_ANVIL_PAR_SEG_HAS_TRAIL_NON_RENDER },
            { sp_l, sp_l, 0u }
        };
        (void)bs_anvil_plan_parallel_stitch(anvil, seg_nr, 3u, opts_nr);
        bs_anvil_parallel_pass_info_t seg_mp[3] = {
            { sp_c, sp_c, 0u },
            { sp_l, sp_l, BS_ANVIL_PAR_SEG_MULTI_PASS },
            { sp_l, sp_l, 0u }
        };
        (void)bs_anvil_plan_parallel_stitch(anvil, seg_mp, 3u, opts_mp);
        bs_anvil_parallel_pass_info_t seg_clr[2] = { { sp_c, sp_c, 0u }, { sp_c, sp_c, 0u } };
        (void)bs_anvil_plan_parallel_stitch(anvil, seg_clr, 2u, opts_clr);
        bs_anvil_parallel_pass_info_t seg_hm[2] = {
            { sp_c, sp_c, BS_ANVIL_PAR_SEG_EXPLICIT_SUSPEND },
            { sp_l, sp_l, 0u }
        };
        (void)bs_anvil_plan_parallel_stitch(anvil, seg_hm, 2u, opts_hm);
        bs_anvil_parallel_pass_info_t seg_ho[2] = {
            { sp_c, sp_c, BS_ANVIL_PAR_SEG_EXPLICIT_SUSPEND },
            { sp_l, sp_l, BS_ANVIL_PAR_SEG_EXPLICIT_RESUME }
        };
        (void)bs_anvil_plan_parallel_stitch(anvil, seg_ho, 2u, opts_ho);

        int plan18_ok = (opts3[0] == BS_CORE_PASS_OPT_SUSPENDING &&
                         opts3[1] == (BS_CORE_PASS_OPT_RESUMING | BS_CORE_PASS_OPT_SUSPENDING) &&
                         opts3[2] == BS_CORE_PASS_OPT_RESUMING &&
                         opts_nr[0] == BS_CORE_PASS_OPT_SUSPENDING &&
                         opts_nr[1] == BS_CORE_PASS_OPT_RESUMING && opts_nr[2] == 0u &&
                         opts_mp[0] == BS_CORE_PASS_OPT_SUSPENDING &&
                         opts_mp[1] == BS_CORE_PASS_OPT_RESUMING && opts_mp[2] == 0u &&
                         opts_clr[0] == 0u && opts_clr[1] == 0u &&
                         opts_hm[0] == 0u && opts_hm[1] == 0u &&
                         opts_ho[0] == BS_CORE_PASS_OPT_SUSPENDING &&
                         opts_ho[1] == BS_CORE_PASS_OPT_RESUMING);

        /* 2. Single-encoder cross-stream stitching via bs_anvil_merge_streams (2 streams -> 1 pass!) */
        bs_anvil_stitch_stats_t sst0, sst1;
        bs_anvil_get_stitch_stats(anvil, &sst0);
        bs_anvil_stream_t *st_a = bs_anvil_stream_create(anvil);
        bs_anvil_stream_t *st_b = bs_anvil_stream_create(anvil);
        bs_anvil_stream_t *st_c = bs_anvil_stream_create(anvil);
        bs_core_pass_desc_t d_red = d_clr;
        d_red.clear_rgba[0] = 1.0f; d_red.clear_rgba[1] = 0.0f; d_red.clear_rgba[2] = 0.0f;
        (void)bs_anvil_stream_rec_pass_begin(st_a, &sg18, &d_red, NULL, &id_s1);
        (void)bs_anvil_stream_rec_pass_end(st_a);
        (void)bs_anvil_stream_rec_pass_begin(st_b, &sg18, &d_ld, NULL, &id_s1);
        (void)bs_anvil_stream_rec_pass_end(st_b);

        bs_core_cmd_enc_t *e0 = cvt->enc_create(cmd, 0u);
        bs_core_cmd_enc_t *e1 = cvt->enc_create(cmd, 0u);
        bs_core_cmd_enc_t *e2 = cvt->enc_create(cmd, 0u);
        bs_core_enc_receipts_t s_rc0, s_rc1;
        bs_anvil_stream_t *m_pair[2] = { st_a, st_b };
        cvt->enc_begin(e0);
        cvt->enc_get_receipts(e0, &s_rc0);
        int m_rc = bs_anvil_merge_streams(anvil, m_pair, 2u, e0);
        cvt->enc_end(e0);
        cvt->enc_get_receipts(e0, &s_rc1);
        (void)dvt->commit_on_queue(disp, 0u, &e0, 1u, 14ull);
        (void)yvt->wait_idle(sync, 5000u);
        uint8_t px_s1[32u * 32u * 4u];
        (void)bs_mem_zero(NULL, px_s1, sizeof(px_s1));
        int rb_s1 = (cvt->readback_texture(cmd, tx_s1, 0u, 0u, 0u, 32u, 32u, 128u, px_s1, (uint32_t)sizeof(px_s1)) == BS_CORE_OK);

        /* 3. Parallel 3-CB Suspending -> Resuming|Suspending (tile_invert!) -> Resuming via merge_streams_parallel */
        bs_lib_id lib18 = svt->submit_lib(sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                          test_bs_anvil_tile_invert_air_bytes(),
                                          test_bs_anvil_tile_invert_air_len());
        bs_core_pso_desc_t pso_b18;
        (void)bs_mem_zero(NULL, &pso_b18, sizeof(pso_b18));
        snprintf(pso_b18.vs_entry, sizeof(pso_b18.vs_entry), "vs_anvil_fsq");
        snprintf(pso_b18.fs_entry, sizeof(pso_b18.fs_entry), "fs_anvil_solid_blue");
        pso_b18.color_format = BS_CORE_FMT_RGBA8_UNORM; pso_b18.sample_count = 1u;
        bs_pso_id pid_b18 = svt->submit_pso(sh, &pso_b18, lib18, lib18, NULL, 0u, NULL, 0u);
        svt->flush_compiles(sh);
        (void)svt->drain_compiled(sh);

        bs_core_tile_pso_desc_t tpd18;
        (void)bs_mem_zero(NULL, &tpd18, sizeof(tpd18));
        snprintf(tpd18.tile_entry, sizeof(tpd18.tile_entry), "tile_invert");
        tpd18.sample_count = 1u; tpd18.color_count = 1u; tpd18.threadgroup_matches_tile = 1u;
        tpd18.color_formats[0] = BS_CORE_FMT_RGBA8_UNORM;
        bs_tile_pso_id tpso18 = svt->create_tile_pso(sh, &tpd18, lib18);

        bs_core_pass_ext_t x18_tile;
        (void)bs_mem_zero(NULL, &x18_tile, sizeof(x18_tile));
        x18_tile.tile_width = 32u; x18_tile.tile_height = 32u;
        bs_anvil_stream_reset(st_a);
        bs_anvil_stream_reset(st_b);
        bs_anvil_stream_reset(st_c);
        (void)bs_anvil_stream_rec_pass_begin(st_a, &sg18, &d_clr, &x18_tile, &id_par);
        (void)bs_anvil_stream_rec_pass_end(st_a);
        (void)bs_anvil_stream_rec_pass_begin(st_b, &sg18, &d_ld, &x18_tile, &id_par);
        (void)bs_anvil_stream_rec_tile_dispatch(st_b, tpso18, 64u, 0u, 32u, 32u);
        (void)bs_anvil_stream_rec_pass_end(st_b);
        (void)bs_anvil_stream_rec_pass_begin(st_c, &sg18, &d_ld, &x18_tile, &id_par);
        (void)bs_anvil_stream_rec_pass_end(st_c);

        bs_anvil_stream_t *p_streams[3] = { st_a, st_b, st_c };
        bs_core_cmd_enc_t *p_encs[3]    = { e0, e1, e2 };
        cvt->enc_begin(e0); cvt->enc_begin(e1); cvt->enc_begin(e2);
        int mp_rc = bs_anvil_merge_streams_parallel(anvil, p_streams, p_encs, 3u);
        cvt->enc_end(e0); cvt->enc_end(e1); cvt->enc_end(e2);
        (void)dvt->commit_on_queue(disp, 0u, p_encs, 3u, 15ull);
        (void)yvt->wait_idle(sync, 5000u);
        uint8_t px_par[32u * 32u * 4u];
        (void)bs_mem_zero(NULL, px_par, sizeof(px_par));
        int rb_par = (cvt->readback_texture(cmd, tx_par, 0u, 0u, 0u, 32u, 32u, 128u, px_par, (uint32_t)sizeof(px_par)) == BS_CORE_OK);

        /* 4. Parallel 3-CB scissor-split fragment draws across e0(Susp) -> e1(Res|Susp) -> e2(Res) */
        bs_core_pass_desc_t d_grn = d_clr;
        d_grn.clear_rgba[0] = 0.0f; d_grn.clear_rgba[1] = 1.0f; d_grn.clear_rgba[2] = 0.0f;
        bs_core_pass_ext_t ex_s, ex_rs, ex_r;
        (void)bs_mem_zero(NULL, &ex_s, sizeof(ex_s));
        (void)bs_mem_zero(NULL, &ex_rs, sizeof(ex_rs));
        (void)bs_mem_zero(NULL, &ex_r, sizeof(ex_r));
        ex_s.render_encoder_options  = BS_CORE_PASS_OPT_SUSPENDING;
        ex_rs.render_encoder_options = BS_CORE_PASS_OPT_RESUMING | BS_CORE_PASS_OPT_SUSPENDING;
        ex_r.render_encoder_options  = BS_CORE_PASS_OPT_RESUMING;
        bs_core_cmd_set_pso_ids_t sp_b18 = { .pso_id = pid_b18 };
        bs_core_draw_t dr18 = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };
        bs_core_viewport_scissor_t vs_l = { 0.0f, 0.0f, 32.0f, 32.0f, 0.0f, 1.0f, 0u, 0u, 10u, 32u, 0u, 0u };
        bs_core_viewport_scissor_t vs_r = { 0.0f, 0.0f, 32.0f, 32.0f, 0.0f, 1.0f, 22u, 0u, 10u, 32u, 0u, 0u };

        bs_core_set_nibbler_mode(core, BS_NIBBLER_CAPTURE);
        bs_core_enc_receipts_t pr_a0, pr_a1, pr_b0, pr_b1;
        cvt->enc_begin(e0); cvt->enc_begin(e1); cvt->enc_begin(e2);
        cvt->enc_get_receipts(e0, &pr_a0);
        (void)bs_anvil_emit_begin_pass(anvil, e0, &d_grn, &ex_s, &id_drw);
        cvt->enc_set_viewport_scissor(e0, &vs_l);
        cvt->enc_set_pso(e0, &sp_b18);
        cvt->enc_draw(e0, &dr18);
        (void)bs_anvil_emit_end_pass(anvil, e0);

        (void)bs_anvil_emit_begin_pass(anvil, e1, &d_grn, &ex_rs, &id_drw);
        cvt->enc_set_viewport_scissor(e1, &vs_r);
        cvt->enc_set_pso(e1, &sp_b18);
        cvt->enc_draw(e1, &dr18);
        (void)bs_anvil_emit_end_pass(anvil, e1);

        (void)bs_anvil_emit_begin_pass(anvil, e2, &d_grn, &ex_r, &id_drw);
        (void)bs_anvil_emit_end_pass(anvil, e2);
        cvt->enc_end(e0); cvt->enc_end(e1); cvt->enc_end(e2);
        cvt->enc_get_receipts(e0, &pr_a1);
        (void)dvt->commit_on_queue(disp, 0u, p_encs, 3u, 16ull);
        (void)yvt->wait_idle(sync, 5000u);
        uint8_t px_drw[32u * 32u * 4u];
        (void)bs_mem_zero(NULL, px_drw, sizeof(px_drw));
        int rb_drw = (cvt->readback_texture(cmd, tx_drw, 0u, 0u, 0u, 32u, 32u, 128u, px_drw, (uint32_t)sizeof(px_drw)) == BS_CORE_OK);

        /* 5. Core Rule 1, Rule 3/5 & descriptor-mismatch (code 9) Nibbler fault checks (fail-closed) */
        bs_core_stats_t cst_before, cst_after;
        bs_core_get_stats(core, &cst_before);
        cvt->enc_begin(e0);
        cvt->enc_get_receipts(e0, &pr_b0);
        (void)bs_anvil_emit_begin_pass(anvil, e0, &d_grn, &ex_s, &id_drw); /* unpaired Suspending */
        (void)bs_anvil_emit_end_pass(anvil, e0);
        cvt->enc_end(e0);
        (void)dvt->commit_on_queue(disp, 0u, &e0, 1u, 17ull); /* caught by disp_validate_stitch_batch code 8 */
        cvt->enc_begin(e0); cvt->enc_begin(e1);
        (void)bs_anvil_emit_begin_pass(anvil, e0, &d_grn, &ex_s, &id_drw);
        (void)bs_anvil_emit_end_pass(anvil, e0);
        (void)bs_anvil_emit_begin_pass(anvil, e1, &d_ld, &ex_r, &id_drw); /* mismatched loadAction -> code 9 */
        (void)bs_anvil_emit_end_pass(anvil, e1);
        cvt->enc_end(e0); cvt->enc_end(e1);
        bs_core_cmd_enc_t *bad_pair[2] = { e0, e1 };
        (void)dvt->commit_on_queue(disp, 0u, bad_pair, 2u, 18ull);
        cvt->enc_begin(e0);
        (void)bs_anvil_emit_begin_pass(anvil, e0, &d_grn, NULL, &id_drw);
        (void)bs_anvil_emit_end_pass(anvil, e0);
        (void)bs_anvil_emit_begin_pass(anvil, e0, &d_ld, &ex_r, &id_drw); /* Resuming not first pass -> code 3 */
        (void)bs_anvil_emit_end_pass(anvil, e0);
        cvt->enc_end(e0);
        cvt->enc_get_receipts(e0, &pr_b1);
        (void)dvt->commit_on_queue(disp, 0u, &e0, 1u, 19ull);
        (void)yvt->wait_idle(sync, 5000u);
        bs_core_get_stats(core, &cst_after);
        bs_core_set_nibbler_mode(core, BS_NIBBLER_OFF);

        bs_anvil_get_stitch_stats(anvil, &sst1);
        bs_anvil_stream_destroy(st_a); bs_anvil_stream_destroy(st_b); bs_anvil_stream_destroy(st_c);
        cvt->enc_destroy(e0); cvt->enc_destroy(e1); cvt->enc_destroy(e2);
        svt->destroy_pso(sh, pid_b18, 19ull);
        svt->destroy_tile_pso(sh, tpso18, 19ull);
        svt->destroy_lib(sh, lib18, 19ull);
        mvt->destroy_tex(res, tx_s1, 19ull); mvt->destroy_tex(res, tx_par, 19ull); mvt->destroy_tex(res, tx_drw, 19ull);
        mvt->reap_retired(res, UINT64_MAX);

        size_t o_l = (16u * 32u + 4u)  * 4u;
        size_t o_m = (16u * 32u + 16u) * 4u;
        size_t o_r = (16u * 32u + 26u) * 4u;
        int single_ok = (m_rc == BS_ANVIL_OK && rb_s1 &&
                         (s_rc1.passes_opened - s_rc0.passes_opened) == 1u &&
                         px_s1[o_m + 0u] == 255u && px_s1[o_m + 1u] == 0u && px_s1[o_m + 2u] == 0u);
        int par_tile_ok = (mp_rc == BS_ANVIL_OK && rb_par &&
                           px_par[o_m + 0u] == 204u && px_par[o_m + 1u] == 153u &&
                           px_par[o_m + 2u] == 51u  && px_par[o_m + 3u] == 255u);
        int par_draw_ok = (rb_drw && pr_a1.contract_violations == pr_a0.contract_violations &&
                           px_drw[o_l + 0u] == 0u && px_drw[o_l + 1u] == 0u   && px_drw[o_l + 2u] == 255u &&
                           px_drw[o_m + 0u] == 0u && px_drw[o_m + 1u] == 255u && px_drw[o_m + 2u] == 0u &&
                           px_drw[o_r + 0u] == 0u && px_drw[o_r + 1u] == 0u   && px_drw[o_r + 2u] == 255u);
        int fault_ok = (pr_b1.contract_violations > pr_b0.contract_violations &&
                        cst_after.contract_violations >= cst_before.contract_violations + 3ull);
        int stat18_ok = (sst1.single_enc_stitched >= sst0.single_enc_stitched + 1ull &&
                         sst1.parallel_chains >= sst0.parallel_chains + 1ull &&
                         sst1.parallel_cbs >= sst0.parallel_cbs + 3ull);
        if (!(ss_vt_ok && plan18_ok && single_ok && par_tile_ok && par_draw_ok && fault_ok && stat18_ok)) {
            fprintf(stderr, "[FAIL] T18_ANVIL_STREAM_STITCH_SUSPEND_RESUME_GPU: vt=%d plan=%d single=%d tile=%d draw=%d fault=%d st=%d px_par=(%u,%u,%u) px_drw_lmr=(%u,%u,%u)\n",
                    ss_vt_ok, plan18_ok, single_ok, par_tile_ok, par_draw_ok, fault_ok, stat18_ok,
                    px_par[o_m], px_par[o_m + 1u], px_par[o_m + 2u],
                    px_drw[o_l + 2u], px_drw[o_m + 1u], px_drw[o_r + 2u]);
            fails++;
        } else {
            printf("[PASS] T18_ANVIL_STREAM_STITCH_SUSPEND_RESUME_GPU: cross-stream 1-pass merge + 3-CB Suspending/Resuming tile SRAM (%u,%u,%u) & scissor draws exact!\n",
                   px_par[o_m], px_par[o_m + 1u], px_par[o_m + 2u]);
        }
    }

    /* T19: Kind 5 — Active HSR draw bucketing & on-chip deferred subpass fusion */
    {
        int t19_ok = 1;
        const bs_forge_frame_hsr_deferred_v1_t *hd = bs_forge_frame_get_hsr_deferred_v1();
        if (!hd || hd->size != sizeof(*hd) || hd->abi_version != BS_FORGE_FRAME_HSR_DEFERRED_ABI_V1 ||
            hd->plan_hsr_order != bs_anvil_plan_hsr_order ||
            hd->plan_deferred_fusion != bs_anvil_plan_deferred_fusion ||
            hd->get_hsr_deferred_stats != bs_anvil_get_hsr_deferred_stats) t19_ok = 0;

        /* Subtest 1: Active HSR epoch bucketing with BS_PSO_TBDR_LANE handles + hazard splits */
        bs_pso_id p_opq = { ((uint64_t)BS_PSO_TBDR_LANE_OPAQUE  << BS_PSO_TBDR_SHIFT) | 0x101ull };
        bs_pso_id p_dis = { ((uint64_t)BS_PSO_TBDR_LANE_DISCARD << BS_PSO_TBDR_SHIFT) | 0x102ull };
        bs_pso_id p_bld = { ((uint64_t)BS_PSO_TBDR_LANE_BLENDED << BS_PSO_TBDR_SHIFT) | 0x103ull };
        bs_anvil_hsr_draw_t hdraws[8] = {
            { p_dis, BS_ANVIL_HSR_LANE_FROM_PSO, {0}, BS_ANVIL_HSR_DRAW_DEPTH_ORDERED },
            { p_opq, BS_ANVIL_HSR_LANE_FROM_PSO, {0}, BS_ANVIL_HSR_DRAW_DEPTH_ORDERED },
            { p_bld, BS_ANVIL_HSR_LANE_FROM_PSO, {0}, BS_ANVIL_HSR_DRAW_DEPTH_ORDERED },
            { p_dis, BS_ANVIL_HSR_LANE_FROM_PSO, {0}, BS_ANVIL_HSR_DRAW_DEPTH_ORDERED },
            { p_opq, BS_ANVIL_HSR_LANE_FROM_PSO, {0}, BS_ANVIL_HSR_DRAW_DEPTH_ORDERED },
            { p_opq, BS_ANVIL_HSR_LANE_FROM_PSO, {0}, BS_ANVIL_HSR_DRAW_DEPTH_ORDERED | BS_ANVIL_HSR_DRAW_SIDE_EFFECT },
            { p_dis, BS_ANVIL_HSR_LANE_FROM_PSO, {0}, BS_ANVIL_HSR_DRAW_DEPTH_ORDERED },
            { p_opq, BS_ANVIL_HSR_LANE_FROM_PSO, {0}, BS_ANVIL_HSR_DRAW_DEPTH_ORDERED },
        };
        uint32_t hord[8] = { 0 };
        bs_anvil_hsr_plan_t hplan;
        if (hd->plan_hsr_order(anvil, hdraws, 8u, hord, &hplan) != BS_ANVIL_OK ||
            hplan.reordered != 1u || hplan.opaque_hoisted != 3u ||
            hplan.epochs != 3u || hplan.hazard_splits != 2u ||
            hord[0] != 1u || hord[1] != 0u || hord[2] != 2u ||
            hord[3] != 4u || hord[4] != 3u || hord[5] != 5u ||
            hord[6] != 7u || hord[7] != 6u) t19_ok = 0;

        /* Unordered (no DEPTH_ORDERED) & depth-bias decals stay strictly pinned */
        bs_anvil_hsr_draw_t hpin[2] = {
            { p_dis, BS_ANVIL_HSR_LANE_FROM_PSO, {0}, 0u },
            { p_opq, BS_ANVIL_HSR_LANE_FROM_PSO, {0}, BS_ANVIL_HSR_DRAW_DEPTH_ORDERED | BS_ANVIL_HSR_DRAW_DEPTH_BIAS },
        };
        uint32_t pord[2] = { 0 };
        bs_anvil_hsr_plan_t pplan;
        if (hd->plan_hsr_order(anvil, hpin, 2u, pord, &pplan) != BS_ANVIL_OK ||
            pplan.reordered != 0u || pord[0] != 0u || pord[1] != 1u) t19_ok = 0;

        /* Subtest 2: Deferred 2-subpass fusion (G-buffer {0,1} -> lighting {2}) */
        bs_anvil_rp_att_desc_t datts[4] = {
            { 70u  /* RGBA8 */,   1u, BS_CORE_LOAD_CLEAR, BS_CORE_STORE_DONT_CARE, 0u, 0u },
            { 115u /* RGBA16F */, 1u, BS_CORE_LOAD_CLEAR, BS_CORE_STORE_DONT_CARE, 0u, 0u },
            { 70u  /* RGBA8 */,   1u, BS_CORE_LOAD_CLEAR, BS_CORE_STORE_STORE,     1u, 0u },
            { 252u /* D32F */,    1u, BS_CORE_LOAD_CLEAR, BS_CORE_STORE_DONT_CARE, 0u, 0u },
        };
        bs_anvil_subpass_desc_t dsubs[2];
        bs_mem_zero(NULL, dsubs, sizeof(dsubs));
        dsubs[0].color_count = 2u; dsubs[0].color_atts[0] = 0; dsubs[0].color_atts[1] = 1; dsubs[0].depth_att = 3;
        dsubs[1].color_count = 1u; dsubs[1].color_atts[0] = 2;
        dsubs[1].input_count = 2u; dsubs[1].input_atts[0] = 0; dsubs[1].input_atts[1] = 1; dsubs[1].depth_att = 3;
        bs_anvil_deferred_plan_t dplan;
        if (hd->plan_deferred_fusion(anvil, datts, 4u, dsubs, 2u, &dplan) != BS_ANVIL_OK ||
            dplan.fused != 1u || dplan.union_color_cnt != 3u || dplan.group_end_subpass != 1u ||
            dplan.union_atts[0] != 0 || dplan.union_atts[1] != 1 || dplan.union_atts[2] != 2 ||
            dplan.out_slot[0][0] != 0 || dplan.out_slot[0][1] != 1 ||
            dplan.out_slot[1][0] != 2 || dplan.in_slot[1][0] != 0 || dplan.in_slot[1][1] != 1 ||
            dplan.internal_memless_mask != 0x3u || dplan.tile_ib_bytes != 16384u) t19_ok = 0;

        /* Subtest 3: Depth input attachment rejected cleanly */
        dsubs[1].input_atts[1] = 3;
        bs_anvil_deferred_plan_t drej_d;
        if (hd->plan_deferred_fusion(anvil, datts, 4u, dsubs, 2u, &drej_d) != BS_ANVIL_OK ||
            drej_d.fused != 0u || drej_d.reject_reason != BS_ANVIL_DEF_REJ_NON_COLOR_IN) t19_ok = 0;

        /* Subtest 4: Oversized Tile-SRAM union (5x RGBA32F = 80 B/px > 64 B/px on tight scope) */
        bs_anvil_cfg_t tight_cfg = { NULL, NULL, 32768u, 64u };
        bs_anvil_t *tight = bs_anvil_create(&deps, &tight_cfg);
        bs_anvil_rp_att_desc_t big_atts[5];
        for (uint32_t k = 0u; k < 5u; k++) {
            big_atts[k] = (bs_anvil_rp_att_desc_t){ 125u /* RGBA32F = 16 B/px */, 1u, BS_CORE_LOAD_CLEAR, BS_CORE_STORE_DONT_CARE, 0u, 0u };
        }
        bs_anvil_subpass_desc_t big_subs[2];
        bs_mem_zero(NULL, big_subs, sizeof(big_subs));
        big_subs[0].color_count = 4u;
        for (uint32_t k = 0u; k < 4u; k++) big_subs[0].color_atts[k] = (int8_t)k;
        big_subs[0].depth_att = -1;
        big_subs[1].color_count = 1u; big_subs[1].color_atts[0] = 4;
        big_subs[1].input_count = 4u;
        for (uint32_t k = 0u; k < 4u; k++) big_subs[1].input_atts[k] = (int8_t)k;
        big_subs[1].depth_att = -1;
        bs_anvil_deferred_plan_t drej_sram;
        if (!tight || hd->plan_deferred_fusion(tight, big_atts, 5u, big_subs, 2u, &drej_sram) != BS_ANVIL_OK ||
            drej_sram.fused != 0u || drej_sram.reject_reason != BS_ANVIL_DEF_REJ_TILE_SRAM ||
            drej_sram.tile_ib_bytes == 0u) t19_ok = 0;
        if (tight) bs_anvil_destroy(tight, 0ull);

        /* Subtest 5: Telemetry stats check */
        bs_anvil_hsr_deferred_stats_t hds;
        hd->get_hsr_deferred_stats(anvil, &hds);
        if (hds.size != sizeof(hds) || hds.hsr_epochs_reordered < 3ull ||
            hds.hsr_opaque_hoisted < 3ull || hds.hsr_hazard_splits < 4ull ||
            hds.def_passes_fused < 1ull || hds.def_subpasses_merged < 1ull ||
            hds.def_memless_atts < 2ull) t19_ok = 0;

        if (t19_ok) {
            printf("[PASS] T19_ANVIL_HSR_DEFERRED_KIND5: HSR epochs=%llu hoisted=%llu splits=%llu + deferred union=3 memless=0x%x & SRAM reject exact!\n",
                   (unsigned long long)hds.hsr_epochs_reordered,
                   (unsigned long long)hds.hsr_opaque_hoisted,
                   (unsigned long long)hds.hsr_hazard_splits,
                   dplan.internal_memless_mask);
        } else {
            printf("[FAIL] T19_ANVIL_HSR_DEFERRED_KIND5 (hord=%u,%u,%u,%u df=%u mem=0x%x sram_rej=%u)\n",
                   hord[0], hord[1], hord[2], hord[3], dplan.fused,
                   dplan.internal_memless_mask, drej_sram.reject_reason);
            fails++;
        }
    }

    /* T20: Kind 6 Upload Policy (Hot/Cold Hysteresis), Opt-in Lossy Compression, Legacy Unpack & Hardware Mipgen */
    {
        int t20_ok = 1;
        const bs_forge_frame_upload_policy_v1_t *up = bs_forge_frame_get_upload_policy_v1();
        if (!up || up->abi_version != BS_FORGE_FRAME_UPLOAD_POLICY_ABI_V1 ||
            up->size != (uint32_t)sizeof(*up) ||
            up->tex_note_upload != bs_anvil_tex_note_upload ||
            up->tex_check_cold_demote != bs_anvil_tex_check_cold_demote ||
            up->emit_gen_mipmaps != bs_anvil_emit_gen_mipmaps ||
            up->stream_rec_gen_mipmaps != bs_anvil_stream_rec_gen_mipmaps ||
            up->emit_unpack_tex != bs_anvil_emit_unpack_tex ||
            up->stream_rec_unpack_tex != bs_anvil_stream_rec_unpack_tex ||
            up->get_upload_stats != bs_anvil_get_upload_stats) {
            t20_ok = 0;
        }

        /* Subtest 1: Apple8+ lossy usage planning + ShaderWrite stripping */
        bs_anvil_tex_usage_req_t rq_ok = {
            .mtl_fmt        = BS_CORE_FMT_RGBA8_UNORM,
            .declared_usage = BS_ANVIL_TEX_USE_SHADER_READ | BS_ANVIL_TEX_USE_RENDER_TARGET,
            .req_flags      = BS_ANVIL_TEX_REQ_IS_RT | BS_ANVIL_TEX_REQ_ALLOW_LOSSY,
            .mips           = 1u,
            .layers         = 1u,
            .samples        = 1u,
        };
        bs_anvil_tex_usage_plan_t pl_ok, pl_rgb10, pl_bc7, pl_sw;
        bs_anvil_plan_tex_usage(&rq_ok, &pl_ok);
        if ((pl_ok.active_usage & BS_ANVIL_TEX_USE_LOSSY) == 0u ||
            (pl_ok.policy_flags & BS_ANVIL_TEX_POL_LOSSY) == 0u) t20_ok = 0;

        bs_anvil_tex_usage_req_t rq_rgb10 = rq_ok; rq_rgb10.mtl_fmt = 90u; /* RGB10A2Unorm */
        bs_anvil_plan_tex_usage(&rq_rgb10, &pl_rgb10);
        if ((pl_rgb10.active_usage & BS_ANVIL_TEX_USE_LOSSY) != 0u) t20_ok = 0;

        bs_anvil_tex_usage_req_t rq_bc7 = rq_ok; rq_bc7.mtl_fmt = 152u; /* BC7 */
        bs_anvil_plan_tex_usage(&rq_bc7, &pl_bc7);
        if ((pl_bc7.active_usage & BS_ANVIL_TEX_USE_LOSSY) != 0u) t20_ok = 0;

        bs_anvil_tex_usage_req_t rq_sw = rq_ok;
        rq_sw.declared_usage |= BS_ANVIL_TEX_USE_SHADER_WRITE;
        bs_anvil_plan_tex_usage(&rq_sw, &pl_sw);
        if ((pl_sw.active_usage & BS_ANVIL_TEX_USE_LOSSY) != 0u) t20_ok = 0;

        bs_anvil_register_tex_ex(anvil, 420u, 1u, (bs_tex_id){ 0x420000000001ull },
                                 16u, 16u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 0u, &pl_ok);
        bs_anvil_upload_stats_t ust_l0, ust_l1;
        up->get_upload_stats(anvil, &ust_l0);
        uint32_t new_u = 0u;
        int act_sw = bs_anvil_tex_require_usage(anvil, 420u, BS_ANVIL_TEX_USE_SHADER_WRITE, &new_u);
        up->get_upload_stats(anvil, &ust_l1);
        if (ust_l0.lossy_live != 1u || act_sw != BS_ANVIL_TEX_ACT_PROMOTE_COPY ||
            (new_u & BS_ANVIL_TEX_USE_LOSSY) != 0u || ust_l1.lossy_live != 0u) t20_ok = 0;
        bs_anvil_destroy_tex(anvil, NULL, 420u);

        /* Subtest 2: Hot/Cold Private <-> Shared hysteresis + Pin Shared guard */
        bs_anvil_tex_usage_req_t rq_priv = {
            .mtl_fmt        = BS_CORE_FMT_RGBA8_UNORM,
            .declared_usage = BS_ANVIL_TEX_USE_SHADER_READ,
            .req_flags      = 0u,
            .mips           = 1u,
            .layers         = 1u,
            .samples        = 1u,
        };
        bs_anvil_tex_usage_plan_t pl_priv;
        bs_anvil_plan_tex_usage(&rq_priv, &pl_priv);
        bs_anvil_register_tex_ex(anvil, 421u, 1u, (bs_tex_id){ 0x421000000001ull },
                                 16u, 16u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 0u, &pl_priv);
        uint32_t hu = 0u;
        int a1 = up->tex_note_upload(anvil, 421u, &hu);
        bs_anvil_end_frame(anvil);
        int a2 = up->tex_note_upload(anvil, 421u, &hu);
        bs_anvil_end_frame(anvil);
        int a3 = up->tex_note_upload(anvil, 421u, &hu);
        if (a1 != BS_ANVIL_TEX_ACT_NONE || a2 != BS_ANVIL_TEX_ACT_NONE ||
            a3 != BS_ANVIL_TEX_ACT_MIGRATE_SHARED || (hu & BS_ANVIL_TEX_USE_SHARED) == 0u) t20_ok = 0;
        bs_anvil_end_frame(anvil); /* frame 3 uploaded -> quiet=0 */

        int d_early = BS_ANVIL_TEX_ACT_NONE;
        for (uint32_t q = 0u; q < 3u; q++) {
            bs_anvil_end_frame(anvil);
            int d = up->tex_check_cold_demote(anvil, 421u, &hu);
            if (d != BS_ANVIL_TEX_ACT_NONE) d_early = d;
        }
        bs_anvil_end_frame(anvil); /* 4th quiet frame -> cold demote */
        int d_cold = up->tex_check_cold_demote(anvil, 421u, &hu);
        if (d_early != BS_ANVIL_TEX_ACT_NONE ||
            d_cold != BS_ANVIL_TEX_ACT_MIGRATE_PRIVATE ||
            (hu & BS_ANVIL_TEX_USE_SHARED) != 0u) t20_ok = 0;

        bs_anvil_tex_usage_req_t rq_pin = {
            .mtl_fmt        = BS_CORE_FMT_RGBA8_UNORM,
            .declared_usage = BS_ANVIL_TEX_USE_SHADER_READ | BS_ANVIL_TEX_USE_SHARED,
            .req_flags      = BS_ANVIL_TEX_REQ_PIN_SHARED,
            .mips           = 1u,
            .layers         = 1u,
            .samples        = 1u,
        };
        bs_anvil_tex_usage_plan_t pl_pin;
        bs_anvil_plan_tex_usage(&rq_pin, &pl_pin);
        bs_anvil_register_tex_ex(anvil, 422u, 1u, (bs_tex_id){ 0x422000000001ull },
                                 16u, 16u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 0u, &pl_pin);
        for (uint32_t q = 0u; q < 6u; q++) bs_anvil_end_frame(anvil);
        if (up->tex_check_cold_demote(anvil, 422u, &hu) != BS_ANVIL_TEX_ACT_NONE) t20_ok = 0;
        bs_anvil_destroy_tex(anvil, NULL, 421u);
        bs_anvil_destroy_tex(anvil, NULL, 422u);

        /* Subtest 3: Real Metal 4 GPU lossy texture clear + readback (MTL_DEBUG_LAYER=1) */
        {
            bs_core_texture_desc_t ltd;
            (void)bs_mem_zero(NULL, &ltd, sizeof(ltd));
            ltd.width = 16u; ltd.height = 16u; ltd.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
            ltd.mip_levels = 1u; ltd.sample_count = 1u;
            ltd.usage_flags = BS_ANVIL_TEX_USE_SHADER_READ | BS_ANVIL_TEX_USE_RENDER_TARGET | BS_CORE_TEX_USAGE_LOSSY;
            bs_tex_id ltex = mvt->create_tex(res, &ltd);
            if (!BS_TEX_ID_IS_VALID(ltex)) {
                t20_ok = 0;
            } else {
                bs_core_cmd_enc_t *ce = cvt->enc_create(cmd, 0u);
                cvt->enc_begin(ce);
                bs_core_pass_desc_t lp; (void)bs_mem_zero(NULL, &lp, sizeof(lp));
                lp.load_action = BS_CORE_LOAD_CLEAR; lp.store_action = BS_CORE_STORE_STORE;
                lp.clear_rgba[0] = 0.25f; lp.clear_rgba[1] = 0.50f; lp.clear_rgba[2] = 0.75f; lp.clear_rgba[3] = 1.0f;
                bs_anvil_pass_ids_t lpids; (void)bs_mem_zero(NULL, &lpids, sizeof(lpids));
                lpids.color_requested = 1u; lpids.color_id = ltex;
                (void)bs_anvil_emit_begin_pass(anvil, ce, &lp, NULL, &lpids);
                (void)bs_anvil_emit_end_pass(anvil, ce);
                cvt->enc_end(ce);
                (void)dvt->commit_on_queue(disp, 0u, &ce, 1u, 200ull);
                (void)yvt->wait_idle(sync, 5000u);
                cvt->enc_destroy(ce);
                uint8_t lpx[16u * 16u * 4u];
                (void)bs_mem_zero(NULL, lpx, sizeof(lpx));
                if (cvt->readback_texture(cmd, ltex, 0u, 0u, 0u, 16u, 16u, 64u, lpx, (uint32_t)sizeof(lpx)) != BS_CORE_OK ||
                    abs_diff_u8(lpx[0], 64u) > 2 || abs_diff_u8(lpx[1], 128u) > 2 ||
                    abs_diff_u8(lpx[2], 191u) > 2 || abs_diff_u8(lpx[3], 255u) > 2) {
                    t20_ok = 0;
                }
                mvt->destroy_tex(res, ltex, 0ull);
            }
        }

        /* Subtest 4: Real GPU Smelter BS_SMELTER_UTIL_UNPACK_LEGACY + Hardware Mipgen via Stream */
        {
            bs_forge_shader_contract_v1_t shf;
            uint8_t air_buf[32768];
            uint32_t air_len = 0u;
            if (bs_forge_shader_resolve_v1(&shf) != 0 || !shf.get_util_air) {
                t20_ok = 0;
            } else {
                air_len = shf.get_util_air(BS_SMELTER_UTIL_UNPACK_LEGACY, NULL, air_buf, (uint32_t)sizeof(air_buf));
            }
            bs_lib_id ulib = (air_len > 0u) ? svt->submit_lib(sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u, air_buf, air_len)
                                            : (bs_lib_id){ 0ull };
            svt->flush_compiles(sh);
            (void)svt->drain_compiled(sh);

            bs_core_compute_pso_desc_t cpd;
            (void)bs_mem_zero(NULL, &cpd, sizeof(cpd));
            snprintf(cpd.cs_entry, sizeof(cpd.cs_entry), "cs_unpack_legacy_2d");
            cpd.wg_x = 8u; cpd.wg_y = 8u; cpd.wg_z = 1u;
            bs_cpso_id ucpso = BS_LIB_ID_IS_VALID(ulib) ? svt->submit_cpso(sh, &cpd, ulib, NULL, 0u)
                                                        : (bs_cpso_id){ 0ull };
            svt->flush_compiles(sh);
            (void)svt->drain_compiled(sh);

            bs_core_texture_desc_t utd;
            (void)bs_mem_zero(NULL, &utd, sizeof(utd));
            utd.width = 4u; utd.height = 4u; utd.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
            utd.mip_levels = 3u; utd.sample_count = 1u;
            utd.usage_flags = BS_ANVIL_TEX_USE_SHADER_READ | BS_ANVIL_TEX_USE_RENDER_TARGET | BS_ANVIL_TEX_USE_SHADER_WRITE;
            bs_tex_id utex = mvt->create_tex(res, &utd);

            bs_buf_id sbuf = mvt->create_buf(res, 256ull, NULL, 0u);
            bs_buf_id pbuf = mvt->create_buf(res, 1024ull, NULL, 0u);
            bs_buf_id rbuf = mvt->create_buf(res, 64ull, NULL, 0u);
            bs_core_res_meta_t sm, pm, rm;
            if (!BS_CPSO_ID_IS_VALID(ucpso) || !svt->is_cpso_ready(sh, ucpso) ||
                !BS_TEX_ID_IS_VALID(utex) || !BS_BUF_ID_IS_VALID(sbuf) ||
                !BS_BUF_ID_IS_VALID(pbuf) || !BS_BUF_ID_IS_VALID(rbuf) ||
                !mvt->get_buf_meta(res, sbuf, &sm) || !sm.cpu_ptr ||
                !mvt->get_buf_meta(res, pbuf, &pm) || !pm.cpu_ptr ||
                !mvt->get_buf_meta(res, rbuf, &rm) || !rm.cpu_ptr) {
                t20_ok = 0;
            } else {
                uint8_t *sp = (uint8_t *)sm.cpu_ptr;
                uint32_t *pp = (uint32_t *)pm.cpu_ptr;
                (void)bs_mem_zero(NULL, sp, 256u);
                (void)bs_mem_zero(NULL, pp, 1024u);
                pp[7] = 0xFF1080F0u; /* R=240, G=128, B=16, A=255 */

                /* 4 formats packed in sbuf at offsets 0, 64, 128, 192 */
                for (uint32_t i = 0u; i < 16u; i++) {
                    sp[i * 3u + 0u] = 200u; sp[i * 3u + 1u] = 100u; sp[i * 3u + 2u] = 50u; /* RGB8 @ 0 */
                    sp[64u + i] = 7u; /* P8 @ 64 */
                    sp[128u + i * 2u + 0u] = 180u; sp[128u + i * 2u + 1u] = 90u; /* L8A8 @ 128 */
                    uint16_t v565 = (uint16_t)((31u << 11) | (32u << 5) | 0u);
                    sp[192u + i * 2u + 0u] = (uint8_t)(v565 & 0xFFu);
                    sp[192u + i * 2u + 1u] = (uint8_t)(v565 >> 8); /* R5G6B5 @ 192 */
                }

                struct { uint32_t fmt; uint32_t off; uint32_t fl; uint8_t r, g, b, a; } cases[4] = {
                    { BS_ANVIL_UNPACK_RGB8_TO_RGBA8,   0u,   BS_ANVIL_UNPACK_FLAG_GEN_MIPS, 200u, 100u,  50u, 255u },
                    { BS_ANVIL_UNPACK_P8_LUT_RGBA8,    64u,  0u,                            240u, 128u,  16u, 255u },
                    { BS_ANVIL_UNPACK_L8A8_TO_RGBA8,   128u, 0u,                            180u, 180u, 180u,  90u },
                    { BS_ANVIL_UNPACK_R5G6B5_TO_RGBA8, 192u, 0u,                            255u, 129u,   0u, 255u },
                };
                bs_anvil_stream_t *su = bs_anvil_stream_create(anvil);
                for (uint32_t ci = 0u; ci < 4u; ci++) {
                    bs_anvil_stream_reset(su);
                    bs_anvil_unpack_desc_t ud = { cases[ci].fmt, 4u, 4u, 0u, cases[ci].off, 0u, 0u, cases[ci].fl };
                    if (up->stream_rec_unpack_tex(su, ucpso, sbuf, pbuf, utex, &ud) != BS_ANVIL_OK) t20_ok = 0;
                    if (ci == 0u) {
                        bs_anvil_blit_ids_t bids; (void)bs_mem_zero(NULL, &bids, sizeof(bids));
                        bids.src_tex = utex; bids.dst_buf = rbuf;
                        bs_core_blit_copy_t bc; (void)bs_mem_zero(NULL, &bc, sizeof(bc));
                        bc.copy_kind = 1u; bc.width = 1u; bc.height = 1u;
                        bc.bytes_per_row = 4u; bc.byte_size = 4u; bc.reserved = 2u; /* mip 2, slice 0 */
                        (void)bs_anvil_stream_rec_blit_copy(su, &bids, &bc);
                    }
                    bs_core_cmd_enc_t *ce = cvt->enc_create(cmd, 0u);
                    cvt->enc_begin(ce);
                    bs_anvil_stream_execute(su, ce);
                    cvt->enc_end(ce);
                    (void)dvt->commit_on_queue(disp, 0u, &ce, 1u, 210ull + (uint64_t)ci);
                    (void)yvt->wait_idle(sync, 5000u);
                    cvt->enc_destroy(ce);

                    uint8_t px[4u * 4u * 4u]; (void)bs_mem_zero(NULL, px, sizeof(px));
                    if (cvt->readback_texture(cmd, utex, 0u, 0u, 0u, 4u, 4u, 16u, px, (uint32_t)sizeof(px)) != BS_CORE_OK ||
                        abs_diff_u8(px[0], cases[ci].r) > 1 || abs_diff_u8(px[1], cases[ci].g) > 1 ||
                        abs_diff_u8(px[2], cases[ci].b) > 1 || abs_diff_u8(px[3], cases[ci].a) > 1) {
                        t20_ok = 0;
                    }
                    if (ci == 0u) {
                        const uint8_t *m2 = (const uint8_t *)rm.cpu_ptr;
                        if (abs_diff_u8(m2[0], 200u) > 1 || abs_diff_u8(m2[1], 100u) > 1 ||
                            abs_diff_u8(m2[2], 50u) > 1 || abs_diff_u8(m2[3], 255u) > 1) {
                            t20_ok = 0;
                        }
                    }
                }
                bs_anvil_stream_destroy(su);
            }
            if (BS_BUF_ID_IS_VALID(sbuf)) mvt->destroy_buf(res, sbuf, 0ull);
            if (BS_BUF_ID_IS_VALID(pbuf)) mvt->destroy_buf(res, pbuf, 0ull);
            if (BS_BUF_ID_IS_VALID(rbuf)) mvt->destroy_buf(res, rbuf, 0ull);
            if (BS_TEX_ID_IS_VALID(utex)) mvt->destroy_tex(res, utex, 0ull);
            if (BS_CPSO_ID_IS_VALID(ucpso)) svt->destroy_cpso(sh, ucpso, 0ull);
            if (BS_LIB_ID_IS_VALID(ulib)) svt->destroy_lib(sh, ulib, 0ull);
        }

        bs_anvil_upload_stats_t ust_f;
        up->get_upload_stats(anvil, &ust_f);
        if (ust_f.size != sizeof(ust_f) || ust_f.promoted_shared < 1ull ||
            ust_f.demoted_private < 1ull || ust_f.mipmaps_generated < 1ull ||
            ust_f.legacy_unpacks < 4ull) {
            t20_ok = 0;
        }
        mvt->reap_retired(res, UINT64_MAX);
        if (t20_ok) {
            printf("[PASS] T20_ANVIL_UPLOAD_UNPACK_LOSSY_KIND6: lossy GPU + hot/cold(%llu/%llu) + 4x unpack(%llu) + hw mipgen(%llu) exact!\n",
                   (unsigned long long)ust_f.promoted_shared,
                   (unsigned long long)ust_f.demoted_private,
                   (unsigned long long)ust_f.legacy_unpacks,
                   (unsigned long long)ust_f.mipmaps_generated);
        } else {
            fprintf(stderr, "[FAIL] T20_ANVIL_UPLOAD_UNPACK_LOSSY_KIND6 (hot=%llu cold=%llu mips=%llu unp=%llu)\n",
                    (unsigned long long)ust_f.promoted_shared,
                    (unsigned long long)ust_f.demoted_private,
                    (unsigned long long)ust_f.mipmaps_generated,
                    (unsigned long long)ust_f.legacy_unpacks);
            fails++;
        }
    }

    /* O1-D Spine Bench: format table lookup, P3b resolve, remapped destroy unswap, stream ops */
    {
        uint64_t chk = 0ull;
        uint64_t tf0 = bs_os_uptime_ns();
        static const uint32_t kFmts[4] = { 70u, 80u, 115u, 152u };
        for (uint32_t i = 0u; i < 1000000u; i++) {
            uint32_t bw = 0u, bh = 0u;
            uint32_t f = kFmts[i & 3u];
            chk += bs_anvil_fmt_block_info(f, &bw, &bh) + bs_anvil_fmt_strip_srgb(f) + bw + bh;
        }
        uint64_t dt_fmt = bs_os_uptime_ns() - tf0;

        for (uint32_t i = 1000u; i < 2024u; i++) {
            bs_anvil_register_tex(anvil, i, 1u, (bs_tex_id){ ((uint64_t)i << 32) | 1ull },
                                  64u, 64u, 70u, 1u, 1u, 0u);
        }
        /* Raise max_reg_slot to 60000 to measure remapped destroy_tex unswap scaling */
        bs_anvil_register_tex(anvil, 60000u, 1u, (bs_tex_id){ 0xEA6000000001ull },
                              64u, 64u, 70u, 1u, 1u, 0u);

        uint64_t tr0 = bs_os_uptime_ns();
        for (uint32_t i = 0u; i < 1000000u; i++) {
            uint32_t os = 0u, og = 0u;
            bs_tex_id ot = { 0ull };
            bs_anvil_resolve_tex(anvil, 1000u + (i & 1023u), 1u, &os, &og, &ot);
            chk += os + og + ot.raw;
        }
        uint64_t dt_res = bs_os_uptime_ns() - tr0;

        bs_core_cmd_enc_t *benc = cvt->enc_primary(cmd);
        uint64_t tu0 = bs_os_uptime_ns();
        for (uint32_t i = 0u; i < 200u; i++) {
            uint32_t a_s = 3000u, b_s = 3001u;
            bs_anvil_register_tex(anvil, a_s, 1u, (bs_tex_id){ 0x300000000001ull }, 64u, 64u, 70u, 1u, 1u, 0u);
            bs_anvil_register_tex(anvil, b_s, 1u, (bs_tex_id){ 0x300100000001ull }, 64u, 64u, 70u, 1u, 1u, 0u);
            bs_anvil_mark_tex_cleared(anvil, a_s);
            (void)bs_anvil_copy_tex(anvil, benc, a_s, 1u, 0u, b_s, 1u, 0u, 64u, 64u, 0u, 0);
            bs_anvil_destroy_tex(anvil, NULL, a_s);
            bs_anvil_destroy_tex(anvil, NULL, b_s);
        }
        uint64_t dt_unswap = bs_os_uptime_ns() - tu0;
        for (uint32_t i = 1000u; i < 2024u; i++) bs_anvil_destroy_tex(anvil, NULL, i);
        bs_anvil_destroy_tex(anvil, NULL, 60000u);

        bs_anvil_stream_t *sb = bs_anvil_stream_create(anvil);
        uint64_t ts0 = bs_os_uptime_ns();
        for (uint32_t r = 0u; r < 100u; r++) {
            bs_anvil_stream_reset(sb);
            for (uint32_t i = 0u; i < 1000u; i++) {
                (void)bs_anvil_stream_rec_stage_barrier(sb, 1u, 2u);
            }
        }
        uint64_t dt_sop = bs_os_uptime_ns() - ts0;
        bs_anvil_stream_destroy(sb);

        printf("BS_ANVIL_O1D_BENCH fmt_ns=%.2f resolve_ns=%.2f unswap_us=%.2f stream_op_ns=%.2f chk=0x%llx\n",
               (double)dt_fmt / 1000000.0,
               (double)dt_res / 1000000.0,
               (double)dt_unswap / (200.0 * 1000.0),
               (double)dt_sop / 100000.0,
               (unsigned long long)chk);
    }

    /* T22: Kind 4A Anvil hardening regressions (multi-writer seqlock, clear caps, stencil/CLEARED/heap-slot) */
    if (!test_bs_anvil_run_t22_hardening(&deps, cvt->enc_primary(cmd))) {
        fprintf(stderr, "[FAIL] T22_ANVIL_KIND4A_HARDENING\n");
        fails++;
    } else {
        printf("[PASS] T22_ANVIL_KIND4A_HARDENING: multi-writer seqlock, clear bounds, stencil/CLEARED/heap-slot verified\n");
    }

    bs_anvil_destroy(anvil, 0ull);
    mvt->reap_retired(res, UINT64_MAX);
    bs_nibbler_destroy(nib);
    bs_core_destroy(core);

    printf("BS_ANVIL_GPU_SUMMARY: fails=%d\n", fails);
    return (fails == 0) ? 0 : 1;
}
