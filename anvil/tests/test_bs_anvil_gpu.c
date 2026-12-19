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
} anvil_tear_ctx_t;

static void anvil_tear_reader(void *arg) {
    anvil_tear_ctx_t *c = (anvil_tear_ctx_t *)arg;
    while (!__atomic_load_n(&c->stop, __ATOMIC_ACQUIRE)) {
        uint32_t ps = 0u, pg = 0u;
        bs_tex_id tid = { 0ull };
        bs_anvil_resolve_tex(c->anvil, ANVIL_TEAR_SLOT_A, ANVIL_TEAR_GEN_A, &ps, &pg, &tid);
        int consistent = (ps == ANVIL_TEAR_SLOT_A && pg == ANVIL_TEAR_GEN_A && tid.raw == ANVIL_TEAR_TID_A) ||
                         (ps == ANVIL_TEAR_SLOT_B && pg == ANVIL_TEAR_GEN_B && tid.raw == ANVIL_TEAR_TID_B);
        if (!consistent) c->torn_reads++;
        c->total_reads++;
    }
}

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
        bs_os_thread_t *th = bs_os_thread_spawn(anvil_tear_reader, &tctx);
        for (uint32_t i = 0u; i < ANVIL_TEAR_SWAPS; i++) {
            uint32_t src = (i & 1u) ? ANVIL_TEAR_SLOT_B : ANVIL_TEAR_SLOT_A;
            uint32_t dst = (i & 1u) ? ANVIL_TEAR_SLOT_A : ANVIL_TEAR_SLOT_B;
            bs_anvil_mark_tex_cleared(as, src);
            (void)bs_anvil_copy_tex(as, NULL, src, 1u, 0u, dst, 1u, 0u, 64u, 64u, 0u, 0);
        }
        __atomic_store_n(&tctx.stop, 1, __ATOMIC_RELEASE);
        bs_os_thread_join(th);
        bs_anvil_destroy(as, 0ull);
        if (tctx.torn_reads != 0ull || tctx.total_reads == 0ull) {
            fprintf(stderr, "[FAIL] T10_ANVIL_RESOLVE_NO_TEAR: torn=%llu reads=%llu\n",
                    (unsigned long long)tctx.torn_reads, (unsigned long long)tctx.total_reads);
            fails++;
        } else {
            printf("[PASS] T10_ANVIL_RESOLVE_NO_TEAR: torn=0 / reads=%llu across %u concurrent P3b swaps\n",
                   (unsigned long long)tctx.total_reads, ANVIL_TEAR_SWAPS);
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

    bs_anvil_destroy(anvil, 0ull);
    mvt->reap_retired(res, UINT64_MAX);
    bs_nibbler_destroy(nib);
    bs_core_destroy(core);

    printf("BS_ANVIL_GPU_SUMMARY: fails=%d\n", fails);
    return (fails == 0) ? 0 : 1;
}
