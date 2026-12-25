/*
 * Blacksmith/casts/tests/test_bs_cast_vol_gpu.c
 * Pure-C23 Real Apple Silicon Metal 4 GPU verification of casts/ (bs_cast_vol)
 * plugged strictly onto Anvil via bs_anvil_cast_contract.h (100% Option A handles,
 * ZERO legacy bs_mem GPU calls, ZERO legacy (slot, gen) descriptors):
 *   T1: All 14 BC formats classification + RGBA8 reject + Anvil Option A shadow alloc accounting
 *   T2: 3D volume registration, bs_anvil_cast_tex_desc_t validation, reuse, stats
 *   T3: Real GPU forward sync (compute writes Anvil-owned 3D RG32Uint shadow -> Anvil-owned 64KiB
 *       chunked scratch -> 3D BC4_RUnorm parent -> compute samples 8/8 Z-slices pixel-exact)
 *   T4: Real GPU reverse sync (parent 3D BC4_RUnorm -> sync_for_compute + sync_to_shadow_all ->
 *       fresh Anvil-owned 3D RG32Uint shadow -> compute reads raw uint2 endpoints bit-exact)
 *   T5: Unregister parent reclaims Anvil-owned shadow texture and disables further syncs
 *   T6: bs_cast_vol_destroy reclaims all Anvil-owned scratch buffers + shadow textures
 *   T7: NPOT mipmapped per-mip shadow volumes (22x22x8 BC4 mips 0..4, GPU round-trip on
 *       mip 2 (5x5x2 -> 2x2x2) & mip 4 (1x1x1 -> 1x1x1) + multi-entry unregister reclaim)
 */
#include "bs_cast_vol.h"
#include "bs_anvil.h"
#include "bs_core.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"
#include "bs_nibbler.h"
#include "bs_core_command_contract.h"
#include "bs_core_display_contract.h"
#include "bs_core_memory_contract.h"
#include "bs_core_polish_contract.h"
#include "bs_core_resource_contract.h"
#include "bs_core_shader_contract.h"
#include "bs_core_sync_contract.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const uint8_t *test_bs_cast_vol_bc4_air_bytes(void);
extern uint32_t       test_bs_cast_vol_bc4_air_len(void);

typedef struct cast_test_env {
    bs_core_t                           *core;
    bs_core_res_t                       *res;
    bs_core_shader_t                    *shader;
    bs_core_cmd_t                       *cmd;
    bs_core_display_t                   *disp;
    bs_core_sync_t                      *sync;
    const bs_core_memory_contract_v1_t  *mem_vt;
    const bs_core_resource_contract_v1_t *res_vt;
    const bs_core_shader_contract_v1_t  *sh_vt;
    const bs_core_cmd_contract_v1_t     *cmd_vt;
    const bs_core_display_contract_v1_t *disp_vt;
    const bs_core_sync_contract_v1_t    *sync_vt;
    bs_anvil_t                          *anvil;
    const bs_anvil_cast_contract_v1_t   *cast_vt;
} cast_test_env_t;

static bs_cast_vol_t *make_vol(const cast_test_env_t *env, uint32_t scratch_bytes) {
    bs_cast_vol_deps_t d = {
        .anvil         = env->anvil,
        .cast_vt       = env->cast_vt,
        .nibbler       = NULL,
        .host_mem      = NULL,
        .scratch_bytes = scratch_bytes,
    };
    return bs_cast_vol_create(&d);
}

static int t1_register_class(const cast_test_env_t *env, uint32_t fmt,
                             uint32_t want_bb, uint32_t want_sh_fmt) {
    bs_cast_vol_t *ctx = make_vol(env, BS_CAST_VOL_DEFAULT_SCRATCH_SZ);
    if (!ctx) return 1;
    bs_core_res_health_t h0, h1;
    env->res_vt->get_health(env->res, &h0);
    bs_cast_vol_desc_t d = { fmt, 64u, 64u, 1u, 1u, 1u, 0u, 0u };
    bs_cast_vol_entry_t *e = bs_cast_vol_register(ctx, &d, 0x100ull, (bs_tex_id){ 0ull },
                                                  0ull, (bs_tex_id){ 0ull }, NULL);
    env->res_vt->get_health(env->res, &h1);
    bs_cast_vol_shadow_info_t info;
    (void)bs_mem_zero(NULL, &info, sizeof(info));
    int ok = e ? bs_cast_vol_get_shadow_info(e, &info) : 0;
    int fail = (!ok || !BS_TEX_ID_IS_VALID(info.shadow_tex) ||
                info.block_bytes != want_bb || info.shadow_mtl_fmt != want_sh_fmt ||
                h1.live_objects != h0.live_objects + 1u);
    if (fail) {
        fprintf(stderr, "[FAIL] T1: fmt=%u ok=%d bb=%u sh=%u live=%u->%u\n",
                fmt, ok, (uint32_t)info.block_bytes, info.shadow_mtl_fmt,
                h0.live_objects, h1.live_objects);
    }
    bs_cast_vol_destroy(ctx);
    env->mem_vt->reap_retired(env->res, UINT64_MAX);
    return fail ? 1 : 0;
}

static int test_t1_bc_classification(const cast_test_env_t *env) {
    const uint32_t bc8[4] = { 130u, 131u, 140u, 141u };
    for (int i = 0; i < 4; i++) {
        if (t1_register_class(env, bc8[i], 8u, BS_CAST_VOL_MTL_RG32_UINT)) return 1;
        if (!bs_cast_vol_is_block_texel_alias(env->cast_vt, bc8[i], BS_CAST_VOL_MTL_RG32_UINT)) return 1;
        if (bs_cast_vol_is_block_texel_alias(env->cast_vt, bc8[i], BS_CAST_VOL_MTL_RGBA32_UINT)) return 1;
    }
    const uint32_t bc16[10] = { 132u, 133u, 134u, 135u, 142u, 143u, 150u, 151u, 152u, 153u };
    for (int i = 0; i < 10; i++) {
        if (t1_register_class(env, bc16[i], 16u, BS_CAST_VOL_MTL_RGBA32_UINT)) return 1;
        if (!bs_cast_vol_is_block_texel_alias(env->cast_vt, bc16[i], BS_CAST_VOL_MTL_RGBA32_UINT)) return 1;
        if (bs_cast_vol_is_block_texel_alias(env->cast_vt, bc16[i], BS_CAST_VOL_MTL_RG32_UINT)) return 1;
    }
    bs_cast_vol_t *ctx = make_vol(env, BS_CAST_VOL_DEFAULT_SCRATCH_SZ);
    bs_core_res_health_t h0, h1;
    env->res_vt->get_health(env->res, &h0);
    bs_cast_vol_desc_t rgba8 = { 70u, 64u, 64u, 1u, 1u, 1u, 0u, 0u };
    int fail = (bs_cast_vol_register(ctx, &rgba8, 0x200ull, (bs_tex_id){ 0ull },
                                     0ull, (bs_tex_id){ 0ull }, NULL) != NULL ||
                bs_cast_vol_is_block_texel_alias(env->cast_vt, 70u, 103u));
    env->res_vt->get_health(env->res, &h1);
    if (h1.live_objects != h0.live_objects) fail = 1;
    bs_cast_vol_destroy(ctx);
    if (fail) {
        fprintf(stderr, "[FAIL] T1_BC_CLASSIFICATION: RGBA8 reject failed\n");
        return 1;
    }
    printf("[PASS] T1_BC_CLASSIFICATION: 14 BC formats + RGBA8 reject + Anvil alloc exact\n");
    return 0;
}

static int test_t2_register_and_shadow_creation(const cast_test_env_t *env) {
    bs_cast_vol_t *ctx = make_vol(env, BS_CAST_VOL_DEFAULT_SCRATCH_SZ);
    bs_core_res_health_t h0, h1, h2;
    env->res_vt->get_health(env->res, &h0);

    bs_cast_vol_desc_t d66 = { 140u, 512u, 512u, 112u, 1u, 1u, 1u, 0u };
    int reused = -1;
    bs_cast_vol_entry_t *e = bs_cast_vol_register(ctx, &d66, 0x66ull, (bs_tex_id){ 0ull },
                                                  0ull, (bs_tex_id){ 0ull }, &reused);
    env->res_vt->get_health(env->res, &h1);
    bs_cast_vol_shadow_info_t info;
    if (!e || reused != 0 || !bs_cast_vol_get_shadow_info(e, &info) ||
        !BS_TEX_ID_IS_VALID(info.shadow_tex) || info.shadow_width != 128u ||
        info.shadow_height != 128u || info.shadow_mtl_fmt != BS_CAST_VOL_MTL_RG32_UINT ||
        h1.live_objects != h0.live_objects + 1u) {
        fprintf(stderr, "[FAIL] T2_REGISTER: wrong shadow dims or live count\n");
        bs_cast_vol_destroy(ctx);
        return 1;
    }
    bs_anvil_cast_tex_desc_t td;
    if (!bs_cast_vol_build_shadow_tex_desc(env->cast_vt, &d66, &td) ||
        td.width != 128u || td.height != 128u || td.depth != 112u || td.is_3d != 1u ||
        td.pixel_format != BS_CAST_VOL_MTL_RG32_UINT ||
        td.usage_flags != (BS_ANVIL_CAST_TEX_SHADER_READ |
                           BS_ANVIL_CAST_TEX_SHADER_WRITE |
                           BS_ANVIL_CAST_TEX_FORMAT_VIEW)) {
        fprintf(stderr, "[FAIL] T2_REGISTER: wrong cast texture desc\n");
        bs_cast_vol_destroy(ctx);
        return 1;
    }
    bs_cast_vol_entry_t *e2 = bs_cast_vol_register(ctx, &d66, 0x66ull, (bs_tex_id){ 0ull },
                                                   0ull, (bs_tex_id){ 0ull }, &reused);
    env->res_vt->get_health(env->res, &h2);
    bs_cast_vol_stats_t st;
    bs_cast_vol_get_stats(ctx, &st);
    bs_cast_vol_destroy(ctx);
    env->mem_vt->reap_retired(env->res, UINT64_MAX);
    if (e2 != e || reused != 1 || h2.live_objects != h1.live_objects ||
        st.volumes_registered != 1ull || st.active_volumes != 1u) {
        fprintf(stderr, "[FAIL] T2_REGISTER: reuse or stats mismatch\n");
        return 1;
    }
    printf("[PASS] T2_REGISTER_AND_SHADOW_CREATION: Anvil-owned 3D shadow + reuse exact\n");
    return 0;
}

static void bind_arg(const cast_test_env_t *env, bs_core_cmd_enc_t *enc,
                     uint32_t kind, uint32_t idx, uint64_t raw) {
    bs_core_cmd_arg_ids_t a = {
        .arg_kind = kind, .binding_index = idx, .diag_slot = 1u, .diag_gen = 1u, .handle_raw = raw,
    };
    env->cmd_vt->enc_set_arg(enc, &a);
}

typedef struct cast_t3_bundle {
    bs_core_cmd_enc_t *enc;
    bs_tex_id          parent_tex;
    bs_buf_id          out_fwd;
    bs_buf_id          out_rev;
    bs_smp_id          smp;
    bs_lib_id          lib;
    bs_cpso_id         p1;
    bs_cpso_id         p2;
    bs_cpso_id         p3;
} cast_t3_bundle_t;

static int t3_bundle_init(const cast_test_env_t *env, cast_t3_bundle_t *b) {
    (void)bs_mem_zero(NULL, b, sizeof(*b));
    b->enc = env->cmd_vt->enc_create(env->cmd, 0u);
    if (!b->enc) return 0;
    bs_core_texture_desc_t ptex;
    (void)bs_mem_zero(NULL, &ptex, sizeof(ptex));
    ptex.width = 64u; ptex.height = 64u; ptex.pixel_format = 140u;
    ptex.mip_levels = 1u; ptex.sample_count = 1u;
    ptex.usage_flags = 1u | (3u << 8) | (8u << 16);
    b->parent_tex = env->mem_vt->create_tex(env->res, &ptex);
    uint32_t zeros[64];
    (void)bs_mem_zero(NULL, zeros, sizeof(zeros));
    b->out_fwd = env->mem_vt->create_buf(env->res, 256ull, zeros, (uint32_t)sizeof(zeros));
    b->out_rev = env->mem_vt->create_buf(env->res, 256ull, zeros, (uint32_t)sizeof(zeros));
    bs_core_sampler_desc_t sd;
    (void)bs_mem_zero(NULL, &sd, sizeof(sd));
    sd.min_mag_linear = 0u; sd.addr_clamp = 1u;
    b->smp = env->res_vt->create_smp(env->res, &sd);
    b->lib = env->sh_vt->submit_lib(env->shader, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                    test_bs_cast_vol_bc4_air_bytes(),
                                    test_bs_cast_vol_bc4_air_len());
    bs_core_compute_pso_desc_t cp1, cp2, cp3;
    (void)bs_mem_zero(NULL, &cp1, sizeof(cp1)); strncpy(cp1.cs_entry, "cs_write_bc4", sizeof(cp1.cs_entry) - 1u);
    (void)bs_mem_zero(NULL, &cp2, sizeof(cp2)); strncpy(cp2.cs_entry, "cs_sample_bc4", sizeof(cp2.cs_entry) - 1u);
    (void)bs_mem_zero(NULL, &cp3, sizeof(cp3)); strncpy(cp3.cs_entry, "cs_read_shadow", sizeof(cp3.cs_entry) - 1u);
    b->p1 = env->sh_vt->submit_cpso(env->shader, &cp1, b->lib, NULL, 0u);
    b->p2 = env->sh_vt->submit_cpso(env->shader, &cp2, b->lib, NULL, 0u);
    b->p3 = env->sh_vt->submit_cpso(env->shader, &cp3, b->lib, NULL, 0u);
    env->sh_vt->flush_compiles(env->shader);
    return 1;
}

static void t3_bundle_destroy(const cast_test_env_t *env, const cast_t3_bundle_t *b) {
    env->sh_vt->destroy_cpso(env->shader, b->p1, 0ull);
    env->sh_vt->destroy_cpso(env->shader, b->p2, 0ull);
    env->sh_vt->destroy_cpso(env->shader, b->p3, 0ull);
    env->sh_vt->destroy_lib(env->shader, b->lib, 0ull);
    env->res_vt->destroy_smp(env->res, b->smp, 0ull);
    env->mem_vt->destroy_buf(env->res, b->out_fwd, 0ull);
    env->mem_vt->destroy_buf(env->res, b->out_rev, 0ull);
    env->mem_vt->destroy_tex(env->res, b->parent_tex, 0ull);
    env->cmd_vt->enc_destroy(b->enc);
}

static int t3_run_forward_sync(const cast_test_env_t *env, const cast_t3_bundle_t *b,
                               bs_cast_vol_t *vctx, const bs_cast_vol_shadow_info_t *vinfo,
                               uint32_t exp_scratch_bytes, uint64_t commit_serial, const char *label) {
    env->cmd_vt->enc_begin(b->enc);
    uint32_t clean_sync = bs_cast_vol_sync_to_parent_all(vctx, b->enc);
    bind_arg(env, b->enc, BS_CORE_ARG_TEXTURE, 0u, vinfo->shadow_tex.raw);
    bs_core_dispatch_t d1 = { 0u, 0u, 2u, 2u, 8u, 8u, 8u, 1u };
    env->cmd_vt->enc_dispatch(b->enc, b->p1, 0u, &d1);

    bs_core_res_health_t h0, h1;
    env->res_vt->get_health(env->res, &h0);
    bs_cast_vol_mark_shadow_written(vctx, vinfo->shadow_tag, 0u, 1u);
    uint32_t fwd_sync = bs_cast_vol_sync_for_compute(vctx, b->enc, 0);
    env->res_vt->get_health(env->res, &h1);
    uint32_t dup_sync = bs_cast_vol_sync_to_parent_all(vctx, b->enc);

    bind_arg(env, b->enc, BS_CORE_ARG_TEXTURE, 0u, b->parent_tex.raw);
    bind_arg(env, b->enc, BS_CORE_ARG_SAMPLER, 0u, b->smp.raw);
    bind_arg(env, b->enc, BS_CORE_ARG_BUFFER,  0u, b->out_fwd.raw);
    bs_core_dispatch_t d2 = { 0u, 0u, 1u, 1u, 1u, 8u, 1u, 1u };
    env->cmd_vt->enc_dispatch(b->enc, b->p2, 0u, &d2);
    env->cmd_vt->enc_end(b->enc);

    bs_core_cmd_enc_t *encs[1] = { b->enc };
    env->disp_vt->commit_encoders(env->disp, encs, 1u, commit_serial);
    env->sync_vt->wait_idle(env->sync, 5000u);

    bs_core_res_meta_t m_fwd;
    (void)bs_mem_zero(NULL, &m_fwd, sizeof(m_fwd));
    (void)env->mem_vt->get_buf_meta(env->res, b->out_fwd, &m_fwd);
    const float *vals = (const float *)m_fwd.cpu_ptr;
    int bad = (!vals || clean_sync != 0u || fwd_sync != 8u || dup_sync != 0u ||
               !bs_cast_vol_is_scratch_ready(vctx) ||
               h1.live_buf_bytes != h0.live_buf_bytes + (uint64_t)exp_scratch_bytes);
    for (uint32_t z = 0u; vals && z < 8u; z++) {
        float exp_v = (float)((z + 1u) * 30u) / 255.0f;
        if (fabsf(vals[z] - exp_v) > 0.005f) bad = 1;
    }
    if (bad) {
        fprintf(stderr, "[FAIL] %s: clean=%u fwd=%u dup=%u buf_b=%llu->%llu\n",
                label, clean_sync, fwd_sync, dup_sync,
                (unsigned long long)h0.live_buf_bytes, (unsigned long long)h1.live_buf_bytes);
        return 1;
    }
    printf("[PASS] %s: 8/8 3D BC4 slices pixel-exact + Anvil %uB scratch exact\n",
           label, exp_scratch_bytes);
    return 0;
}

static int t4_run_reverse_sync(const cast_test_env_t *env, const cast_t3_bundle_t *b,
                               bs_cast_vol_t *rctx, const bs_cast_vol_desc_t *vd) {
    bs_cast_vol_entry_t *re = bs_cast_vol_register(rctx, vd, b->parent_tex.raw, b->parent_tex,
                                                   0ull, (bs_tex_id){ 0ull }, NULL);
    bs_cast_vol_shadow_info_t rinfo;
    (void)bs_mem_zero(NULL, &rinfo, sizeof(rinfo));
    (void)bs_cast_vol_get_shadow_info(re, &rinfo);

    env->cmd_vt->enc_begin(b->enc);
    bs_cast_vol_mark_parent_written(rctx, b->parent_tex.raw, 0u, 1u);
    uint32_t rev_sync = bs_cast_vol_sync_for_compute(rctx, b->enc, 1);
    uint32_t rev_dup  = bs_cast_vol_sync_to_shadow_all(rctx, b->enc);
    bind_arg(env, b->enc, BS_CORE_ARG_TEXTURE, 0u, rinfo.shadow_tex.raw);
    bind_arg(env, b->enc, BS_CORE_ARG_BUFFER,  0u, b->out_rev.raw);
    bs_core_dispatch_t d3 = { 0u, 0u, 1u, 1u, 1u, 8u, 1u, 1u };
    env->cmd_vt->enc_dispatch(b->enc, b->p3, 0u, &d3);
    env->cmd_vt->enc_end(b->enc);

    bs_core_cmd_enc_t *encs[1] = { b->enc };
    env->disp_vt->commit_encoders(env->disp, encs, 1u, 2ull);
    env->sync_vt->wait_idle(env->sync, 5000u);

    bs_core_res_meta_t m_rev;
    (void)bs_mem_zero(NULL, &m_rev, sizeof(m_rev));
    (void)env->mem_vt->get_buf_meta(env->res, b->out_rev, &m_rev);
    const uint32_t *w0s = (const uint32_t *)m_rev.cpu_ptr;
    int bad = (!re || !w0s || rev_sync != 8u || rev_dup != 0u);
    for (uint32_t z = 0u; w0s && z < 8u; z++) {
        uint32_t ep = (z + 1u) * 30u;
        if (w0s[z] != ((ep & 0xFFu) | ((ep & 0xFFu) << 8))) bad = 1;
    }
    if (bad) {
        fprintf(stderr, "[FAIL] T4_REVERSE_SYNC_GPU: rev=%u dup=%u w0[0]=0x%x\n",
                rev_sync, rev_dup, w0s ? w0s[0] : 0u);
        return 1;
    }
    printf("[PASS] T4_REVERSE_SYNC_GPU: 8/8 parent BC4 -> shadow RG32Uint endpoints bit-exact\n");
    return 0;
}

static int t5_t6_run_unreg_destroy(const cast_test_env_t *env, const cast_t3_bundle_t *b,
                                   bs_cast_vol_t *vctx, bs_cast_vol_t *rctx,
                                   const bs_cast_vol_shadow_info_t *vinfo) {
    int fails = 0;
    uint64_t otag = 0ull;
    bs_tex_id otex = { 0ull };
    int unreg_ok = bs_cast_vol_unregister_parent(vctx, b->parent_tex.raw, &otag, &otex);
    bs_cast_vol_mark_shadow_written(vctx, vinfo->shadow_tag, 0u, 1u);
    env->cmd_vt->enc_begin(b->enc);
    uint32_t post_unreg = bs_cast_vol_sync_to_parent_all(vctx, b->enc);
    env->cmd_vt->enc_end(b->enc);
    bs_core_cmd_enc_t *encs[1] = { b->enc };
    env->disp_vt->commit_encoders(env->disp, encs, 1u, 3ull);
    env->sync_vt->wait_idle(env->sync, 5000u);
    if (!unreg_ok || otag != vinfo->shadow_tag || otex.raw != vinfo->shadow_tex.raw ||
        bs_cast_vol_find_by_parent(vctx, b->parent_tex.raw) != NULL || post_unreg != 0u) {
        fprintf(stderr, "[FAIL] T5_UNREGISTER: ok=%d otag=0x%llx post=%u\n",
                unreg_ok, (unsigned long long)otag, post_unreg);
        fails++;
    } else {
        printf("[PASS] T5_UNREGISTER: Anvil-owned shadow reclaimed & subsequent syncs disabled\n");
    }

    bs_core_res_health_t hb, ha;
    env->res_vt->get_health(env->res, &hb);
    bs_cast_vol_destroy(rctx);
    bs_cast_vol_destroy(vctx);
    env->sync_vt->wait_idle(env->sync, 5000u);
    env->mem_vt->reap_retired(env->res, UINT64_MAX);
    env->res_vt->get_health(env->res, &ha);
    if (hb.live_buf_bytes < ha.live_buf_bytes + 131072ull || hb.live_objects < ha.live_objects + 3u) {
        fprintf(stderr, "[FAIL] T6_DESTROY_RECLAIMS_GPU_RESOURCES: buf_bytes=%llu->%llu live=%u->%u\n",
                (unsigned long long)hb.live_buf_bytes, (unsigned long long)ha.live_buf_bytes,
                hb.live_objects, ha.live_objects);
        fails++;
    } else {
        printf("[PASS] T6_DESTROY_RECLAIMS_GPU_RESOURCES: buf_bytes=%llu->%llu live=%u->%u exact\n",
               (unsigned long long)hb.live_buf_bytes, (unsigned long long)ha.live_buf_bytes,
               hb.live_objects, ha.live_objects);
    }
    return fails;
}

static int test_t3_t4_t5_t6_bidirectional_gpu(const cast_test_env_t *env) {
    cast_t3_bundle_t b;
    if (!t3_bundle_init(env, &b)) return 1;
    bs_cast_vol_t *vctx = make_vol(env, 65536u);
    bs_cast_vol_desc_t vd = { 140u, 64u, 64u, 8u, 1u, 1u, 1u, 0u };
    bs_cast_vol_entry_t *ve = bs_cast_vol_register(vctx, &vd, b.parent_tex.raw, b.parent_tex,
                                                   0ull, (bs_tex_id){ 0ull }, NULL);
    bs_cast_vol_shadow_info_t vinfo;
    (void)bs_mem_zero(NULL, &vinfo, sizeof(vinfo));
    if (!vctx || bs_cast_vol_is_scratch_ready(vctx) != 0 || !ve ||
        !bs_cast_vol_get_shadow_info(ve, &vinfo) || !BS_TEX_ID_IS_VALID(vinfo.shadow_tex)) {
        fprintf(stderr, "[FAIL] T3 setup failed\n");
        bs_cast_vol_destroy(vctx);
        t3_bundle_destroy(env, &b);
        return 1;
    }
    int fails = t3_run_forward_sync(env, &b, vctx, &vinfo, 65536u, 1ull, "T3_FORWARD_SYNC_GPU");
    bs_cast_vol_t *rctx = make_vol(env, 65536u);
    fails += t4_run_reverse_sync(env, &b, rctx, &vd);
    fails += t5_t6_run_unreg_destroy(env, &b, vctx, rctx, &vinfo);
    t3_bundle_destroy(env, &b);
    return fails;
}

static int t7_register_all_mips(bs_cast_vol_t *wctx, bs_cast_vol_t *rctx, bs_tex_id parent_tex,
                                bs_cast_vol_shadow_info_t wi[5], bs_cast_vol_shadow_info_t ri[5]) {
    const uint32_t exp_w[5] = { 6u, 3u, 2u, 1u, 1u };
    const uint32_t exp_d[5] = { 8u, 4u, 2u, 1u, 1u };
    int fails = 0;
    for (uint32_t m = 0u; m < 5u; m++) {
        bs_cast_vol_desc_t vd = { 140u, 22u, 22u, 8u, 1u, 1u, 1u, m };
        int r1 = -1, r2 = -1;
        bs_cast_vol_entry_t *ew = bs_cast_vol_register(wctx, &vd, parent_tex.raw, parent_tex, 0ull, (bs_tex_id){ 0ull }, &r1);
        bs_cast_vol_entry_t *er = bs_cast_vol_register(rctx, &vd, parent_tex.raw, parent_tex, 0ull, (bs_tex_id){ 0ull }, &r2);
        if (!ew || !er || r1 != 0 || r2 != 0 ||
            !bs_cast_vol_get_shadow_info(ew, &wi[m]) || !bs_cast_vol_get_shadow_info(er, &ri[m]) ||
            wi[m].shadow_width != exp_w[m] || wi[m].shadow_height != exp_w[m] || wi[m].depth != exp_d[m] ||
            bs_cast_vol_find_by_parent_mip(wctx, parent_tex.raw, m, 1u) != ew) {
            fprintf(stderr, "[FAIL] T7 setup mip=%u got=%ux%ux%u exp=%ux%ux%u\n",
                    m, wi[m].shadow_width, wi[m].shadow_height, wi[m].depth, exp_w[m], exp_w[m], exp_d[m]);
            fails++;
        }
    }
    return fails;
}

static int test_t7_npot_per_mip_shadow_sync_gpu(const cast_test_env_t *env) {
    bs_core_cmd_enc_t *enc = env->cmd_vt->enc_create(env->cmd, 0u);
    if (!enc) return 1;
    bs_core_texture_desc_t ptex;
    (void)bs_mem_zero(NULL, &ptex, sizeof(ptex));
    ptex.width = 22u; ptex.height = 22u; ptex.pixel_format = 140u;
    ptex.mip_levels = 5u; ptex.sample_count = 1u;
    ptex.usage_flags = 1u | (3u << 8) | (8u << 16);
    bs_tex_id parent_tex = env->mem_vt->create_tex(env->res, &ptex);
    uint32_t zeros[16];
    (void)bs_mem_zero(NULL, zeros, sizeof(zeros));
    bs_buf_id out_m2 = env->mem_vt->create_buf(env->res, 64ull, zeros, (uint32_t)sizeof(zeros));
    bs_buf_id out_m4 = env->mem_vt->create_buf(env->res, 64ull, zeros, (uint32_t)sizeof(zeros));
    bs_lib_id lib = env->sh_vt->submit_lib(env->shader, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                           test_bs_cast_vol_bc4_air_bytes(), test_bs_cast_vol_bc4_air_len());
    bs_core_compute_pso_desc_t cp1, cp3;
    (void)bs_mem_zero(NULL, &cp1, sizeof(cp1)); strncpy(cp1.cs_entry, "cs_write_bc4", sizeof(cp1.cs_entry) - 1u);
    (void)bs_mem_zero(NULL, &cp3, sizeof(cp3)); strncpy(cp3.cs_entry, "cs_read_shadow", sizeof(cp3.cs_entry) - 1u);
    bs_cpso_id p1 = env->sh_vt->submit_cpso(env->shader, &cp1, lib, NULL, 0u);
    bs_cpso_id p3 = env->sh_vt->submit_cpso(env->shader, &cp3, lib, NULL, 0u);
    env->sh_vt->flush_compiles(env->shader);

    bs_cast_vol_t *wctx = make_vol(env, 65536u);
    bs_cast_vol_t *rctx = make_vol(env, 65536u);
    bs_cast_vol_shadow_info_t wi[5], ri[5];
    int fails = t7_register_all_mips(wctx, rctx, parent_tex, wi, ri);

    env->cmd_vt->enc_begin(enc);
    bind_arg(env, enc, BS_CORE_ARG_TEXTURE, 0u, wi[2].shadow_tex.raw);
    bs_core_dispatch_t dw2 = { 0u, 0u, 1u, 1u, 2u, 2u, 2u, 1u };
    env->cmd_vt->enc_dispatch(enc, p1, 0u, &dw2);
    bind_arg(env, enc, BS_CORE_ARG_TEXTURE, 0u, wi[4].shadow_tex.raw);
    bs_core_dispatch_t dw4 = { 0u, 0u, 1u, 1u, 1u, 1u, 1u, 1u };
    env->cmd_vt->enc_dispatch(enc, p1, 0u, &dw4);
    bs_cast_vol_mark_shadow_written(wctx, wi[2].shadow_tag, 0u, 1u);
    bs_cast_vol_mark_shadow_written(wctx, wi[4].shadow_tag, 0u, 1u);
    uint32_t fwd = bs_cast_vol_sync_to_parent_all(wctx, enc);
    bs_cast_vol_mark_parent_written(rctx, parent_tex.raw, 2u, 1u);
    bs_cast_vol_mark_parent_written(rctx, parent_tex.raw, 4u, 1u);
    uint32_t rev = bs_cast_vol_sync_to_shadow_all(rctx, enc);
    bind_arg(env, enc, BS_CORE_ARG_TEXTURE, 0u, ri[2].shadow_tex.raw);
    bind_arg(env, enc, BS_CORE_ARG_BUFFER,  0u, out_m2.raw);
    bs_core_dispatch_t dr2 = { 0u, 0u, 1u, 1u, 1u, 2u, 1u, 1u };
    env->cmd_vt->enc_dispatch(enc, p3, 0u, &dr2);
    bind_arg(env, enc, BS_CORE_ARG_TEXTURE, 0u, ri[4].shadow_tex.raw);
    bind_arg(env, enc, BS_CORE_ARG_BUFFER,  0u, out_m4.raw);
    bs_core_dispatch_t dr4 = { 0u, 0u, 1u, 1u, 1u, 1u, 1u, 1u };
    env->cmd_vt->enc_dispatch(enc, p3, 0u, &dr4);
    env->cmd_vt->enc_end(enc);
    bs_core_cmd_enc_t *encs[1] = { enc };
    env->disp_vt->commit_encoders(env->disp, encs, 1u, 4ull);
    env->sync_vt->wait_idle(env->sync, 5000u);

    bs_core_res_meta_t mm2, mm4;
    (void)bs_mem_zero(NULL, &mm2, sizeof(mm2));
    (void)bs_mem_zero(NULL, &mm4, sizeof(mm4));
    (void)env->mem_vt->get_buf_meta(env->res, out_m2, &mm2);
    (void)env->mem_vt->get_buf_meta(env->res, out_m4, &mm4);
    const uint32_t *w2 = (const uint32_t *)mm2.cpu_ptr;
    const uint32_t *w4 = (const uint32_t *)mm4.cpu_ptr;
    uint32_t unreg_cnt = 0u;
    while (bs_cast_vol_unregister_parent(wctx, parent_tex.raw, NULL, NULL)) unreg_cnt++;
    if (fwd != 3u || rev != 3u || !w2 || !w4 ||
        w2[0] != 0x1E1Eu || w2[1] != 0x3C3Cu || w4[0] != 0x1E1Eu ||
        unreg_cnt != 5u || bs_cast_vol_has_volumes(wctx) != 0) {
        fprintf(stderr, "[FAIL] T7_NPOT_PER_MIP_SHADOW_SYNC_GPU: fwd=%u rev=%u unreg=%u\n", fwd, rev, unreg_cnt);
        fails++;
    } else {
        printf("[PASS] T7_NPOT_PER_MIP_SHADOW_SYNC_GPU: 22x22x8 mips 0..4 exact, mip2/mip4 GPU bit-exact, 5/5 reclaimed\n");
    }
    bs_cast_vol_destroy(rctx); bs_cast_vol_destroy(wctx);
    env->sh_vt->destroy_cpso(env->shader, p1, 0ull); env->sh_vt->destroy_cpso(env->shader, p3, 0ull);
    env->sh_vt->destroy_lib(env->shader, lib, 0ull);
    env->mem_vt->destroy_buf(env->res, out_m2, 0ull); env->mem_vt->destroy_buf(env->res, out_m4, 0ull);
    env->mem_vt->destroy_tex(env->res, parent_tex, 0ull);
    env->cmd_vt->enc_destroy(enc);
    return fails;
}

typedef struct t8_mock_ctx {
    uint32_t alloc_buf_calls;
    uint32_t fail_first_alloc;
    uint32_t copies_emitted;
    uint64_t next_id;
} t8_mock_ctx_t;

static bs_buf_id t8_mock_alloc_buf(struct bs_anvil *a, uint64_t sz) {
    t8_mock_ctx_t *m = (t8_mock_ctx_t *)a;
    (void)sz;
    m->alloc_buf_calls++;
    if (m->fail_first_alloc && m->alloc_buf_calls == 1u) return (bs_buf_id){ 0ull };
    return (bs_buf_id){ ++m->next_id };
}
static bs_tex_id t8_mock_alloc_tex(struct bs_anvil *a, const bs_anvil_cast_tex_desc_t *d) {
    t8_mock_ctx_t *m = (t8_mock_ctx_t *)a;
    (void)d;
    return (bs_tex_id){ ++m->next_id };
}
static void t8_mock_destroy_buf(struct bs_anvil *a, bs_buf_id id, uint64_t r) { (void)a; (void)id; (void)r; }
static void t8_mock_destroy_tex(struct bs_anvil *a, bs_tex_id id, uint64_t r) { (void)a; (void)id; (void)r; }
static int t8_mock_emit_copy(struct bs_anvil *a, struct bs_core_cmd_enc *enc,
                             const bs_anvil_cast_copy_t *cp) {
    t8_mock_ctx_t *m = (t8_mock_ctx_t *)a;
    (void)enc; (void)cp;
    m->copies_emitted++;
    return 0;
}

static void t8_nib_cb(void *ctx, const bs_nibbler_event_t *ev) {
    uint32_t *mask = (uint32_t *)ctx;
    if (!mask || !ev || !ev->domain || !ev->reason || strcmp(ev->domain, "engine.vol") != 0) return;
    if (strcmp(ev->reason, "vol_scratch_alloc_fail") == 0) *mask |= 1u;
    if (strcmp(ev->reason, "vol_slice_too_large") == 0)    *mask |= 2u;
    if (strcmp(ev->reason, "vol_reuse_mismatch") == 0)     *mask |= 4u;
}

typedef struct t8_mt_arg {
    bs_cast_vol_t *vol;
    uint32_t       tid;
    int            ok;
} t8_mt_arg_t;

static void t8_mt_worker(void *arg) {
    t8_mt_arg_t *w = (t8_mt_arg_t *)arg;
    w->ok = 1;
    bs_cast_vol_desc_t d = { 140u, 32u, 32u, 4u, 1u, 1u, 1u, 0u };
    uint64_t ptag = 0x8000ull + (uint64_t)w->tid;
    uint64_t stag = 0x9000ull + (uint64_t)w->tid;
    for (uint32_t i = 0u; i < 400u; i++) {
        bs_cast_vol_entry_t *e = bs_cast_vol_register(w->vol, &d, ptag, (bs_tex_id){ ptag },
                                                      stag, (bs_tex_id){ stag }, NULL);
        if (!e || bs_cast_vol_find_by_parent(w->vol, ptag) != e) { w->ok = 0; break; }
        bs_cast_vol_mark_shadow_written(w->vol, stag, 0u, 1u);
        bs_cast_vol_mark_parent_written(w->vol, ptag, 0u, 1u);
        bs_cast_vol_stats_t st;
        bs_cast_vol_get_stats(w->vol, &st);
        (void)bs_cast_vol_has_volumes(w->vol);
        if (!bs_cast_vol_unregister_parent(w->vol, ptag, NULL, NULL)) { w->ok = 0; break; }
    }
}

static int t8_oom_dual_npot_overflow(const cast_test_env_t *env) {
    uint32_t nib_mask = 0u;
    bs_nibbler_create_desc_t nd;
    (void)bs_mem_zero(NULL, &nd, sizeof(nd));
    nd.initial_mode = BS_NIBBLER_CAPTURE; nd.disable_log = 1;
    nd.cb = t8_nib_cb; nd.cb_ctx = &nib_mask;
    bs_nibbler_t *nib = bs_nibbler_create(&nd);

    t8_mock_ctx_t mock = { 0u, 1u, 0u, 100ull };
    bs_anvil_cast_contract_v1_t mvt = *env->cast_vt;
    mvt.alloc_buf = t8_mock_alloc_buf; mvt.alloc_tex = t8_mock_alloc_tex;
    mvt.destroy_buf = t8_mock_destroy_buf; mvt.destroy_tex = t8_mock_destroy_tex;
    mvt.emit_copy = t8_mock_emit_copy;

    bs_cast_vol_deps_t deps = { (struct bs_anvil *)&mock, &mvt, nib, NULL, 65536u, 0u };
    bs_cast_vol_t *v = bs_cast_vol_create(&deps);
    bs_cast_vol_desc_t d = { 140u, 64u, 64u, 8u, 1u, 1u, 1u, 0u };
    bs_cast_vol_entry_t *e1 = bs_cast_vol_register(v, &d, 0x11ull, (bs_tex_id){ 11ull }, 0x101ull, (bs_tex_id){ 0ull }, NULL);
    bs_cast_vol_entry_t *e2 = bs_cast_vol_register(v, &d, 0x22ull, (bs_tex_id){ 22ull }, 0x102ull, (bs_tex_id){ 0ull }, NULL);
    struct bs_core_cmd_enc *fake_enc = (struct bs_core_cmd_enc *)&mock;

    bs_cast_vol_mark_shadow_written(v, 0x101ull, 0u, 1u);
    uint32_t s_oom = bs_cast_vol_sync_to_parent_all(v, fake_enc);
    uint32_t s_ok  = bs_cast_vol_sync_to_parent_all(v, fake_enc);

    bs_cast_vol_mark_parent_written(v, 0x11ull, 0u, 1u);
    bs_cast_vol_mark_shadow_written(v, 0x102ull, 0u, 1u);
    uint32_t s_both = bs_cast_vol_sync_for_compute(v, fake_enc, 0);
    bs_cast_vol_stats_t st;
    bs_cast_vol_get_stats(v, &st);

    bs_cast_vol_desc_t npot = { 140u, 18u, 18u, 1u, 1u, 2u, 0u, 0u };
    bs_anvil_cast_tex_desc_t td;
    int npot_ok = (bs_cast_vol_build_shadow_tex_desc(env->cast_vt, &npot, &td) == 1 &&
                   td.width == 5u && td.height == 5u && td.mip_levels == 1u);

    bs_cast_vol_desc_t huge = { 140u, 1u << 20, 1u << 20, 1u, 1u, 1u, 0u, 0u };
    bs_cast_vol_entry_t *eh = bs_cast_vol_register(v, &huge, 0x33ull, (bs_tex_id){ 33ull }, 0x103ull, (bs_tex_id){ 0ull }, NULL);
    bs_cast_vol_mark_shadow_written(v, 0x103ull, 0u, 1u);
    uint32_t s_huge = bs_cast_vol_sync_to_parent_all(v, fake_enc);

    bs_cast_vol_desc_t mis = { 140u, 128u, 128u, 8u, 1u, 1u, 1u, 0u };
    bs_cast_vol_entry_t *bad_re = bs_cast_vol_register(v, &mis, 0x11ull, (bs_tex_id){ 11ull }, 0x109ull, (bs_tex_id){ 0ull }, NULL);
    bs_nibbler_flush(nib);

    int ok = (e1 && e2 && eh && s_oom == 0u && s_ok == 8u && s_both == 16u &&
              st.syncs_to_shadow == 1ull && st.syncs_to_parent == 2ull &&
              npot_ok && s_huge == 0u && bad_re == NULL && nib_mask == 7u);
    bs_cast_vol_destroy(v);
    bs_nibbler_destroy(nib);
    return ok ? 0 : 1;
}

static int test_t8_kind4a_hardening_gpu(const cast_test_env_t *env) {
    int fails = 0;
    /* 1. Real 4 KiB multi-chunk GPU sync (4 chunks x 2 slices across 64x64x8 BC4) */
    cast_t3_bundle_t b;
    if (!t3_bundle_init(env, &b)) return 1;
    bs_cast_vol_t *v4k = make_vol(env, 4096u);
    bs_cast_vol_desc_t vd = { 140u, 64u, 64u, 8u, 1u, 1u, 1u, 0u };
    bs_cast_vol_entry_t *ve = bs_cast_vol_register(v4k, &vd, b.parent_tex.raw, b.parent_tex,
                                                   0ull, (bs_tex_id){ 0ull }, NULL);
    bs_cast_vol_shadow_info_t vinfo;
    (void)bs_mem_zero(NULL, &vinfo, sizeof(vinfo));
    if (!ve || !bs_cast_vol_get_shadow_info(ve, &vinfo)) {
        fails++;
    } else {
        fails += t3_run_forward_sync(env, &b, v4k, &vinfo, 4096u, 5ull, "T8A_MULTICHUNK_4K_GPU");
    }
    bs_cast_vol_destroy(v4k);
    env->mem_vt->reap_retired(env->res, UINT64_MAX);
    t3_bundle_destroy(env, &b);

    /* 2. Scratch OOM preservation, dual-dir sync, NPOT mip clamp, 64-bit overflow, reuse mismatch */
    if (t8_oom_dual_npot_overflow(env) != 0) {
        fprintf(stderr, "[FAIL] T8B_OOM_DUAL_NPOT_OVERFLOW\n");
        fails++;
    }

    /* 3. 4-thread concurrency + Bellows host_mem zero-leak check */
    bs_mem_t *hmem = bs_mem_host_ctx_create();
    bs_cast_vol_deps_t md = { NULL, env->cast_vt, NULL, hmem, 0u, 0u };
    bs_cast_vol_t *mvol = bs_cast_vol_create(&md);
    t8_mt_arg_t args[4];
    bs_os_thread_t *th[4];
    for (uint32_t i = 0u; i < 4u; i++) {
        args[i] = (t8_mt_arg_t){ mvol, i, 0 };
        th[i] = bs_os_thread_spawn(t8_mt_worker, &args[i]);
    }
    int mt_ok = 1;
    for (uint32_t i = 0u; i < 4u; i++) {
        bs_os_thread_join(th[i]);
        if (!args[i].ok) mt_ok = 0;
    }
    if (bs_cast_vol_has_volumes(mvol) != 0) mt_ok = 0;
    bs_cast_vol_destroy(mvol);
    bs_mem_host_stats_t hs;
    bs_mem_host_get_stats(hmem, &hs);
    bs_mem_host_ctx_destroy(hmem);
    if (!mt_ok || hs.host_allocs_total == 0ull || hs.host_bytes_live != 0ull) {
        fprintf(stderr, "[FAIL] T8C_MT_HOSTMEM: mt=%d live=%llu\n", mt_ok, (unsigned long long)hs.host_bytes_live);
        fails++;
    } else if (fails == 0) {
        printf("[PASS] T8_KIND4A_HARDENING: 4KiB multi-chunk GPU, OOM retry, dual-sync, NPOT clamp, 4-thread + 0B leak exact\n");
    }
    return fails;
}

int main(void) {
    bs_core_create_info_t ci;
    (void)bs_mem_zero(NULL, &ci, sizeof(ci));
    bs_core_t *core = bs_core_create(&ci);
    if (!core) { fprintf(stderr, "[FAIL] bs_core_create\n"); return 1; }

    cast_test_env_t env = {
        .core    = core,
        .res     = bs_core_get_res_lane(core),
        .shader  = bs_core_get_shader_lane(core),
        .cmd     = bs_core_get_cmd_lane(core),
        .disp    = bs_core_get_display_lane(core),
        .sync    = bs_core_get_sync_lane(core),
        .mem_vt  = bs_core_memory_get_contract_v1(),
        .res_vt  = bs_core_resource_get_contract_v1(),
        .sh_vt   = bs_core_shader_get_contract_v1(),
        .cmd_vt  = bs_core_cmd_get_contract_v1(),
        .disp_vt = bs_core_display_get_contract_v1(),
        .sync_vt = bs_core_sync_get_contract_v1(),
        .cast_vt = bs_anvil_cast_get_contract_v1(),
    };
    bs_anvil_deps_t ad = {
        .res       = env.res,
        .mem_vt    = env.mem_vt,
        .cmd       = env.cmd,
        .cmd_vt    = env.cmd_vt,
        .polish    = bs_core_get_polish_lane(core),
        .polish_vt = bs_core_polish_get_contract_v1(),
        .nibbler   = NULL,
        .host_mem  = NULL,
    };
    env.anvil = bs_anvil_create(&ad, NULL);
    if (!env.anvil) { bs_core_destroy(core); return 1; }

    int fails = 0;
    fails += test_t1_bc_classification(&env);
    fails += test_t2_register_and_shadow_creation(&env);
    fails += test_t3_t4_t5_t6_bidirectional_gpu(&env);
    fails += test_t7_npot_per_mip_shadow_sync_gpu(&env);
    fails += test_t8_kind4a_hardening_gpu(&env);

    bs_anvil_destroy(env.anvil, 0ull);
    bs_core_destroy(core);
    printf("CAST_VOL_GPU_SUMMARY: fails=%d\n", fails);
    return fails ? 1 : 0;
}
