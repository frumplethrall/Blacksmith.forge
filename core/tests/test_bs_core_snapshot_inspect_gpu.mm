/*
 * Blacksmith/core/tests/test_bs_core_snapshot_inspect_gpu.mm
 * Real Metal 4 GPU suite (Option A Core Lane contracts) verifying:
 *   C1: 9 extended Metal uncompressed pixel format decoders (incl. 3D R8Snorm)
 *   C2: Depth-only pass (no color attachment) emits 0 false-positive error logs
 *   C3: Destroyed/stale compiled_ring PSO drop emits 0 false-positive error logs
 *   C4: Single-owner core_display snapshot_texture (.png + .ppm + presented drawable)
 *   C5: bs_core_draw_mesh_indirect_t.base_draw_id propagates gl_DrawID
 *   C6: Whole-surface grid inspection (regions_sampled/regions_nonzero) sees data a centred patch misses
 * Runs under MTL_DEBUG_LAYER=1 on Apple Silicon.
 */
#import <Foundation/Foundation.h>

#include "core_test_harness.h"

extern "C" {
const uint8_t *test_core_snapshot_air_bytes(void);
uint32_t       test_core_snapshot_air_len(void);
}
#include "bs_bellows_mem_ops.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(cond, fmt, ...) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FAIL] %s:%d: " fmt "\n", __FILE__, __LINE__, ##__VA_ARGS__); \
        return 1; \
    } \
} while (0)

static int test_core_inspect_ext_formats_and_log_hygiene_gpu(core_test_ctx_t *tc) {
    CHECK(tc && tc->dv && tc->dv->inspect_texture, "core_display missing inspect_texture");

    /* C1: 9 previously UNDECODED Metal uncompressed formats (including 3D R8Snorm voxel SDF) */
    struct fmt_case_t {
        uint32_t mtl_fmt;
        uint32_t bpp;
        uint32_t is_3d;
        uint8_t  px[4];
        float    exp_r;
        uint32_t exp_neg;
    };
    const fmt_case_t cases[9] = {
        { 12u /* R8Snorm    */, 1u, 1u, { 0xC0u, 0u, 0u, 0u }, -64.0f / 127.0f, 16u },
        { 13u /* R8Uint     */, 1u, 0u, { 42u,   0u, 0u, 0u }, 42.0f,            0u },
        { 22u /* R16Snorm   */, 2u, 0u, { 0x00u, 0xC0u, 0u, 0u }, -16384.0f / 32767.0f, 16u },
        { 23u /* R16Uint    */, 2u, 0u, { 0x39u, 0x05u, 0u, 0u }, 1337.0f,          0u },
        { 32u /* RG8Snorm   */, 2u, 0u, { 0x40u, 0xC0u, 0u, 0u },  64.0f / 127.0f, 16u },
        { 60u /* RG16Unorm  */, 4u, 0u, { 0xFFu, 0xFFu, 0x00u, 0x80u }, 1.0f,       0u },
        { 63u /* RG16Uint   */, 4u, 0u, { 0x07u, 0x00u, 0x09u, 0x00u }, 7.0f,       0u },
        { 72u /* RGBA8Snorm */, 4u, 0u, { 0xC0u, 0x40u, 0x00u, 0x7Fu }, -64.0f / 127.0f, 16u },
        { 73u /* RGBA8Uint  */, 4u, 0u, { 11u, 22u, 33u, 44u }, 11.0f,              0u },
    };
    bs_tex_id       fmt_tex[9];
    core_test_buf_t fmt_buf[9];
    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    uint8_t pat[4u * 4u * 4u];
    for (uint32_t ci = 0u; ci < 9u; ci++) {
        const fmt_case_t &fc = cases[ci];
        bs_core_texture_desc_t td = {
            0u, 0u, 4u, 4u, fc.mtl_fmt, 1u, 1u,
            fc.is_3d ? (1u | (3u << 8) | (4u << 16)) : 1u
        };
        fmt_tex[ci] = tc->mv->create_tex(tc->res, &td);
        CHECK(BS_TEX_ID_IS_VALID(fmt_tex[ci]), "ext fmt tex %u create failed", fc.mtl_fmt);
        for (uint32_t i = 0u; i < 16u; i++) {
            for (uint32_t b = 0u; b < fc.bpp; b++) pat[i * fc.bpp + b] = fc.px[b];
        }
        CHECK(core_test_buf_create(tc, 256u, pat, 16u * fc.bpp, &fmt_buf[ci]),
              "ext fmt buf %u", fc.mtl_fmt);
    }
    tc->cv->enc_begin(enc);
    for (uint32_t ci = 0u; ci < 9u; ci++) {
        const fmt_case_t &fc = cases[ci];
        bs_core_cmd_blit_ids_t bids = {};
        bids.src_buf = fmt_buf[ci].buf_id;
        bids.dst_tex = fmt_tex[ci];
        bs_core_blit_copy_t bc = {};
        bc.copy_kind = 2u;
        bc.width = 4u; bc.height = 4u; bc.bytes_per_row = 4u * fc.bpp;
        bc.reserved = fc.is_3d ? (2u << 16) : 0u;
        tc->cv->enc_blit_copy(enc, &bids, &bc);
    }
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, 10ull);

    for (uint32_t ci = 0u; ci < 9u; ci++) {
        const fmt_case_t &fc = cases[ci];
        bs_core_tex_stats_t st = {};
        CHECK(tc->dv->inspect_texture(tc->disp, fmt_tex[ci], 0u, 0u, fc.is_3d ? 2u : 0u, &st) == BS_CORE_OK,
              "inspect ext fmt %u failed", fc.mtl_fmt);
        CHECK(st.format_known == 1u && st.sampled_texels == 16u && st.regions_sampled == 1u &&
              st.neg_texels == fc.exp_neg && fabsf(st.mean_rgba[0] - fc.exp_r) < 1e-2f,
              "ext fmt %u decode mismatch: known=%u samp=%u neg=%u(exp %u) mean0=%.4f(exp %.4f)",
              fc.mtl_fmt, st.format_known, st.sampled_texels, st.neg_texels, fc.exp_neg,
              st.mean_rgba[0], fc.exp_r);
    }

    /* C2 & C3: Capture stderr around depth-only pass and benign stale-handle compiled_ring PSO drop */
    const char *log_tmp = "/tmp/bs_test_core_stderr_hygiene.log";
    (void)unlink(log_tmp);
    fflush(stderr);
    int saved_err = dup(STDERR_FILENO);
    FILE *cap_f = fopen(log_tmp, "w+");
    CHECK(saved_err >= 0 && cap_f != NULL, "stderr capture open failed");
    dup2(fileno(cap_f), STDERR_FILENO);

    /* C2: Depth-only pass with no color attachment */
    bs_core_texture_desc_t dtd = { 0u, 0u, 16u, 16u, BS_CORE_FMT_D32_FLOAT, 1u, 1u, 2u };
    bs_tex_id depth_tex = tc->mv->create_tex(tc->res, &dtd);
    tc->cv->enc_begin(enc);
    bs_core_pass_desc_t dbp = {};
    dbp.load_action        = BS_CORE_LOAD_DONT_CARE;
    dbp.store_action       = BS_CORE_STORE_DONT_CARE;
    dbp.depth_load_action  = BS_CORE_LOAD_CLEAR;
    dbp.depth_store_action = BS_CORE_STORE_STORE;
    dbp.clear_depth        = 1.0f;
    core_test_enc_begin_pass_tex(tc, enc, &dbp, (bs_tex_id){ 0ull }, depth_tex);
    tc->cv->enc_end_pass(enc);
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, 11ull);

    /* C3: Queue async PSO then destroy its handle before flushing so compiled_ring drops it silently */
    bs_lib_id slib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                        test_core_snapshot_air_bytes(),
                                        test_core_snapshot_air_len());
    tc->sv->flush_compiles(tc->sh);
    bs_core_pso_desc_t spd = {};
    spd.color_format = BS_CORE_FMT_RGBA8_UNORM;
    spd.sample_count = 1u;
    strcpy(spd.vs_entry, "vs_sg"); strcpy(spd.fs_entry, "fs_sg");
    bs_pso_id stale_pso = tc->sv->submit_pso(tc->sh, &spd, slib, slib, NULL, 0u, NULL, 0u);
    tc->sv->destroy_pso(tc->sh, stale_pso, 0ull);
    tc->sv->flush_compiles(tc->sh);

    fflush(stderr);
    dup2(saved_err, STDERR_FILENO);
    close(saved_err);

    char log_buf[4096];
    bs_mem_zero(NULL, log_buf, sizeof(log_buf));
    rewind(cap_f);
    size_t nread = fread(log_buf, 1u, sizeof(log_buf) - 1u, cap_f);
    log_buf[nread] = '\0';
    fclose(cap_f);
    (void)unlink(log_tmp);

    CHECK(strstr(log_buf, "missing color0 texture") == NULL,
          "depth-only pass emitted false-positive error: %s", log_buf);
    CHECK(strstr(log_buf, "compiled_ring: PSO slot install failed") == NULL,
          "stale-gen compiled_ring drop emitted false-positive error: %s", log_buf);

    /* C4: Single-owner snapshot_texture (.png + .ppm + BGRA8 + RGBA16Float + is_drawable=1 presented) */
    CHECK(tc->dv->snapshot_texture != NULL, "core_display missing snapshot_texture");
    const uint32_t sw = 8u, sh = 4u;
    uint8_t bgra_px[8u * 4u * 4u];
    for (uint32_t i = 0u; i < sw * sh; i++) {
        bgra_px[i * 4u + 0u] = 0x20u; /* B */
        bgra_px[i * 4u + 1u] = 0x80u; /* G */
        bgra_px[i * 4u + 2u] = 0xF0u; /* R */
        bgra_px[i * 4u + 3u] = 0xFFu; /* A */
    }
    bs_core_texture_desc_t std = { 0u, 0u, sw, sh, BS_CORE_FMT_BGRA8_UNORM, 1u, 1u, 1u | 2u | 8u };
    bs_tex_id bgra_tex = tc->mv->create_tex(tc->res, &std);
    CHECK(BS_TEX_ID_IS_VALID(bgra_tex), "snap bgra8 tex create failed");
    bs_core_upload_tex_desc_t sup = { 0u, 0u, sw, sh, sw * 4u, 0u };
    CHECK(tc->cv->upload_texture(tc->cmd, NULL, bgra_tex, &sup, bgra_px, (uint32_t)sizeof(bgra_px)) == BS_CORE_OK,
          "snap bgra8 upload failed");
    bs_core_texture_desc_t f16d = { 0u, 0u, 4u, 4u, 115u /* RGBA16Float */, 1u, 1u, 1u | 2u };
    bs_tex_id f16_tex = tc->mv->create_tex(tc->res, &f16d);
    CHECK(BS_TEX_ID_IS_VALID(f16_tex), "snap f16 tex create failed");
    tc->cv->enc_begin(enc);
    bs_core_pass_desc_t f16p = {};
    f16p.load_action = BS_CORE_LOAD_CLEAR; f16p.store_action = BS_CORE_STORE_STORE;
    f16p.clear_rgba[0] = 1.0f; f16p.clear_rgba[1] = 0.5f; f16p.clear_rgba[2] = 0.25f; f16p.clear_rgba[3] = 1.0f;
    core_test_enc_begin_pass_tex(tc, enc, &f16p, f16_tex, (bs_tex_id){ 0ull });
    tc->cv->enc_end_pass(enc);
    tc->dv->present_copy(tc->disp, enc, bgra_tex, 12ull);
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, 12ull);

    const char *png_p0 = "/tmp/bs_test_snap_pres.png";
    const char *ppm_p0 = "/tmp/bs_test_snap_f16.ppm";
    (void)unlink(png_p0);
    (void)unlink(ppm_p0);
    CHECK(tc->dv->snapshot_texture(tc->disp, (bs_tex_id){ 0ull }, 1u, png_p0) == BS_CORE_OK,
          "snapshot_texture(presented, png) failed");
    CHECK(tc->dv->snapshot_texture(tc->disp, f16_tex, 0u, ppm_p0) == BS_CORE_OK,
          "snapshot_texture(f16, ppm) failed");
    {
        FILE *pf = fopen(png_p0, "rb");
        CHECK(pf != NULL, "png file missing");
        uint8_t pbuf[512];
        size_t pn = fread(pbuf, 1u, sizeof(pbuf), pf);
        fclose(pf);
        static const uint8_t kSig[8] = { 0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au };
        CHECK(pn > 64u && bs_mem_cmp(pbuf, kSig, 8u) == 0, "PNG signature mismatch");
        uint32_t pw = ((uint32_t)pbuf[16] << 24) | ((uint32_t)pbuf[17] << 16) |
                      ((uint32_t)pbuf[18] << 8)  | (uint32_t)pbuf[19];
        uint32_t ph = ((uint32_t)pbuf[20] << 24) | ((uint32_t)pbuf[21] << 16) |
                      ((uint32_t)pbuf[22] << 8)  | (uint32_t)pbuf[23];
        CHECK(pw == sw && ph == sh && pbuf[24] == 8u && pbuf[25] == 2u,
              "PNG IHDR mismatch: %ux%u b=%u ct=%u", pw, ph, pbuf[24], pbuf[25]);
        CHECK(pbuf[48] == 0u && pbuf[49] == 0xF0u && pbuf[50] == 0x80u && pbuf[51] == 0x20u,
              "PNG RGB pixel mismatch: f=%u rgb=(0x%02x,0x%02x,0x%02x)",
              pbuf[48], pbuf[49], pbuf[50], pbuf[51]);
        FILE *mf = fopen(ppm_p0, "rb");
        CHECK(mf != NULL, "ppm file missing");
        char mhdr[32];
        bs_mem_zero(NULL, mhdr, sizeof(mhdr));
        size_t mn = fread(mhdr, 1u, 16u, mf);
        fclose(mf);
        CHECK(mn >= 11u && strncmp(mhdr, "P6\n4 4\n255\n", 11u) == 0, "PPM header mismatch");
    }
    (void)unlink(png_p0);
    (void)unlink(ppm_p0);

    /* C5: bs_core_draw_mesh_indirect_t.base_draw_id propagates non-zero gl_DrawID when draw_count==1 */
    {
        bs_lib_id mlib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                            test_core_snapshot_air_bytes(),
                                            test_core_snapshot_air_len());
        CHECK(BS_LIB_ID_IS_VALID(mlib), "mesh base_draw_id lib");
        bs_core_mesh_pso_desc_t mpd = {};
        mpd.max_mesh_threads = 32u;
        mpd.depth_format = BS_CORE_FMT_D32_FLOAT;
        mpd.sample_count = 1u; mpd.raster_discard = 1u;
        mpd.pso_flags = BS_CORE_PSO_FLAG_USES_DRAW_ID;
        mpd.draw_id_buf_slot = 5u;
        strcpy(mpd.mesh_entry, "ms_did");
        bs_pso_id mpso = tc->sv->submit_mesh_pso(tc->sh, &mpd, (bs_lib_id){ 0ull }, mlib, (bs_lib_id){ 0ull },
                                                 NULL, 0u, NULL, 0u, NULL, 0u);
        CHECK(BS_PSO_ID_IS_VALID(mpso), "mesh base_draw_id pso");
        tc->sv->flush_compiles(tc->sh);
        CHECK(tc->sv->is_pso_ready(tc->sh, mpso) == 1, "mesh base_draw_id pso not ready");
        uint32_t ind_args[3] = { 1u, 1u, 1u };
        uint32_t zero_u32 = 0xDEADBEEFu;
        core_test_buf_t ind_buf, out_buf;
        CHECK(core_test_buf_create(tc, 64u, ind_args, sizeof(ind_args), &ind_buf), "mesh ind buf");
        CHECK(core_test_buf_create(tc, 64u, &zero_u32, sizeof(zero_u32), &out_buf), "mesh out buf");
        tc->cv->enc_begin(enc);
        bs_core_pass_desc_t nbp = {};
        nbp.load_action = BS_CORE_LOAD_DONT_CARE; nbp.store_action = BS_CORE_STORE_DONT_CARE;
        nbp.depth_load_action = BS_CORE_LOAD_DONT_CARE; nbp.depth_store_action = BS_CORE_STORE_DONT_CARE;
        core_test_enc_begin_pass_tex(tc, enc, &nbp, (bs_tex_id){ 0ull }, depth_tex);
        bs_core_viewport_scissor_t mvs = { 0, 0, 16, 16, 0, 1, 0, 0, 16, 16, BS_CORE_CULL_NONE, BS_CORE_WINDING_CCW };
        tc->cv->enc_set_viewport_scissor(enc, &mvs);
        core_test_enc_set_pso(tc, enc, mpso);
        core_test_enc_bind_buf(tc, enc, 0u, out_buf.buf_id, 0u);
        bs_core_draw_mesh_indirect_t dmi = { 0u, 0u, 0u, 1u, 12u, 1u, 1u, 1u, 1u, 1u, 1u, 7u };
        tc->cv->enc_draw_mesh_indirect(enc, ind_buf.buf_id, &dmi);
        tc->cv->enc_end_pass(enc);
        tc->cv->enc_end(enc);
        core_test_commit_wait(tc, enc, 13ull);
        const uint32_t *got = (const uint32_t *)out_buf.cpu;
        CHECK(got && got[0] == 7u, "mesh indirect base_draw_id mismatch: got=%u exp=7", got ? got[0] : 0u);
        core_test_buf_destroy(tc, &ind_buf, 13ull);
        core_test_buf_destroy(tc, &out_buf, 13ull);
    }

    for (uint32_t ci = 0u; ci < 9u; ci++) {
        core_test_buf_destroy(tc, &fmt_buf[ci], 13ull);
        tc->mv->destroy_tex(tc->res, fmt_tex[ci], 13ull);
    }
    tc->mv->destroy_tex(tc->res, bgra_tex, 13ull);
    tc->mv->destroy_tex(tc->res, f16_tex, 13ull);
    tc->mv->destroy_tex(tc->res, depth_tex, 13ull);

    printf("  [PASS] T_CORE_EXT_FORMATS_AND_LOG_HYGIENE_GPU (9 formats + PNG/PPM snapshot + base_draw_id=7 + 0 false-positive logs)\n");
    return 0;
}

/* C6: a 1024x1024 R8Unorm surface holding data only in its top-left 256x256 corner. The 4x4 grid of
 * 64x64 cells spread over the whole surface must find exactly that one occupied cell (origin 0,0);
 * the former single centred 256x256 patch (384..639) read 100% zero here (e.g. a streamed VT tile cache). */
static int test_core_inspect_whole_surface_grid_gpu(core_test_ctx_t *tc) {
    CHECK(tc && tc->dv && tc->dv->inspect_texture, "core_display missing inspect_texture");
    const uint32_t kDim = 1024u, kFill = 256u;
    bs_core_texture_desc_t td = { 0u, 0u, kDim, kDim, 10u /* R8Unorm */, 1u, 1u, 1u };
    bs_tex_id grid_tex = tc->mv->create_tex(tc->res, &td);
    CHECK(BS_TEX_ID_IS_VALID(grid_tex), "grid tex create failed");
    static uint8_t zeros[1024u * 1024u];
    static uint8_t corner[256u * 256u];
    bs_mem_zero(NULL, zeros, sizeof(zeros));
    bs_mem_fill(NULL, corner, 200u, sizeof(corner));
    core_test_buf_t zb, cb;
    CHECK(core_test_buf_create(tc, sizeof(zeros), zeros, (uint32_t)sizeof(zeros), &zb), "grid zero buf");
    CHECK(core_test_buf_create(tc, sizeof(corner), corner, (uint32_t)sizeof(corner), &cb), "grid corner buf");
    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);
    bs_core_cmd_blit_ids_t bids = {};
    bids.src_buf = zb.buf_id;
    bids.dst_tex = grid_tex;
    bs_core_blit_copy_t bz = {};
    bz.copy_kind = 2u; bz.width = kDim; bz.height = kDim; bz.bytes_per_row = kDim;
    tc->cv->enc_blit_copy(enc, &bids, &bz);
    bids.src_buf = cb.buf_id;
    bs_core_blit_copy_t bc = bz;
    bc.width = kFill; bc.height = kFill; bc.bytes_per_row = kFill;
    tc->cv->enc_blit_copy(enc, &bids, &bc);
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, 14ull);
    bs_core_tex_stats_t st = {};
    CHECK(tc->dv->inspect_texture(tc->disp, grid_tex, 0u, 0u, 0u, &st) == BS_CORE_OK, "grid inspect failed");
    CHECK(st.format_known == 1u && st.regions_sampled == 16u && st.regions_nonzero == 1u &&
          st.sampled_texels == 16u * 64u * 64u && st.zero_texels == 15u * 64u * 64u &&
          fabsf(st.max_rgba[0] - 200.0f / 255.0f) < 1e-3f,
          "grid inspect: regions=%u/%u sampled=%u zero=%u max0=%.4f (exp 1/16, 65536, 61440, %.4f)",
          st.regions_nonzero, st.regions_sampled, st.sampled_texels, st.zero_texels,
          st.max_rgba[0], 200.0f / 255.0f);
    tc->mv->destroy_tex(tc->res, grid_tex, 15ull);
    core_test_buf_destroy(tc, &zb, 15ull);
    core_test_buf_destroy(tc, &cb, 15ull);
    printf("  [PASS] T_CORE_INSPECT_WHOLE_SURFACE_GRID_GPU (regions=1/16 at corner, centred patch would read 100%% zero)\n");
    return 0;
}

/* C7: core_command readback_buffer (GPU-written Private heap buffer + Shared buffer, offset & OOB)
 * and Depth32Float_Stencil8 depth-plane readback_texture (MTLBlitOptionDepthFromDepthStencil). */
static int test_core_readback_buffer_and_d32s8_gpu(core_test_ctx_t *tc) {
    CHECK(tc && tc->cv && tc->cv->readback_buffer && tc->cv->readback_texture,
          "core_command missing readback_buffer/readback_texture");
    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);

    uint32_t src_words[64];
    for (uint32_t i = 0u; i < 64u; i++) src_words[i] = 0xA5000000u | (i * 0x101u);
    core_test_buf_t src_b;
    CHECK(core_test_buf_create(tc, sizeof(src_words), src_words, (uint32_t)sizeof(src_words), &src_b),
          "rb src buf create");

    /* Allocate GPU-only Private buffer on a Private heap (cpu_ptr == NULL) */
    bs_core_heap_desc_t hd = {};
    hd.byte_size    = 65536ull;
    hd.heap_type    = BS_CORE_HEAP_TYPE_PLACEMENT;
    hd.storage_mode = BS_CORE_HEAP_STORAGE_PRIVATE;
    bs_heap_id priv_heap = tc->mv->create_heap(tc->res, &hd);
    CHECK(BS_HEAP_ID_IS_VALID(priv_heap), "private heap create");
    bs_core_size_align_t sa = {};
    CHECK(tc->mv->heap_buf_size_align(tc->res, sizeof(src_words), BS_CORE_HEAP_STORAGE_PRIVATE, &sa) == BS_CORE_OK, "heap sa");
    bs_core_heap_alloc_t ha = {};
    CHECK(tc->mv->heap_alloc_range(tc->res, priv_heap, sa.size, sa.align, &ha) == BS_CORE_OK, "heap range");
    bs_buf_id priv_buf = tc->mv->create_buf_on_heap(tc->res, priv_heap, ha.offset,
                                                    sizeof(src_words), NULL, 0u);
    CHECK(BS_BUF_ID_IS_VALID(priv_buf), "private buf create");
    bs_core_res_meta_t pmeta = {};
    CHECK(tc->mv->get_buf_meta(tc->res, priv_buf, &pmeta) && pmeta.cpu_ptr == NULL,
          "expected Private buffer cpu_ptr == NULL");

    /* Copy src -> priv_buf and clear a Depth32Float_Stencil8 (260) texture to 0.375f on GPU */
    bs_core_texture_desc_t dsd = { 0u, 0u, 8u, 8u, 260u /* Depth32Float_Stencil8 */, 1u, 1u, 1u | 2u };
    bs_tex_id d32s8_tex = tc->mv->create_tex(tc->res, &dsd);
    CHECK(BS_TEX_ID_IS_VALID(d32s8_tex), "d32s8 tex create");

    tc->cv->enc_begin(enc);
    bs_core_cmd_blit_ids_t bids = {};
    bids.src_buf = src_b.buf_id;
    bids.dst_buf = priv_buf;
    bs_core_blit_copy_t bc = {};
    bc.copy_kind = 0u; bc.byte_size = (uint32_t)sizeof(src_words);
    tc->cv->enc_blit_copy(enc, &bids, &bc);

    bs_core_pass_desc_t dp = {};
    dp.load_action        = BS_CORE_LOAD_DONT_CARE;
    dp.store_action       = BS_CORE_STORE_DONT_CARE;
    dp.depth_load_action  = BS_CORE_LOAD_CLEAR;
    dp.depth_store_action = BS_CORE_STORE_STORE;
    dp.clear_depth        = 0.375f;
    core_test_enc_begin_pass_tex(tc, enc, &dp, (bs_tex_id){ 0ull }, d32s8_tex);
    tc->cv->enc_end_pass(enc);
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, 16ull);

    /* Read back full Private buffer + non-zero offset slice + Shared buffer */
    uint32_t got_full[64] = {};
    uint32_t got_slice[16] = {};
    uint32_t got_shared[8] = {};
    CHECK(tc->cv->readback_buffer(tc->cmd, priv_buf, 0ull, got_full, (uint32_t)sizeof(got_full)) == BS_CORE_OK,
          "readback_buffer(private full) failed");
    CHECK(bs_mem_cmp(got_full, src_words, sizeof(src_words)) == 0, "private full payload mismatch");
    CHECK(tc->cv->readback_buffer(tc->cmd, priv_buf, 128ull, got_slice, (uint32_t)sizeof(got_slice)) == BS_CORE_OK,
          "readback_buffer(private off=128) failed");
    CHECK(bs_mem_cmp(got_slice, src_words + 32u, sizeof(got_slice)) == 0, "private offset payload mismatch");
    CHECK(tc->cv->readback_buffer(tc->cmd, src_b.buf_id, 16ull, got_shared, (uint32_t)sizeof(got_shared)) == BS_CORE_OK,
          "readback_buffer(shared off=16) failed");
    CHECK(bs_mem_cmp(got_shared, src_words + 4u, sizeof(got_shared)) == 0, "shared offset payload mismatch");

    /* Defensive validation: invalid handle, zero length, OOB, overflow */
    CHECK(tc->cv->readback_buffer(tc->cmd, (bs_buf_id){ 0ull }, 0ull, got_slice, 16u) == BS_CORE_ERR_INVALID,
          "invalid buf handle must fail");
    CHECK(tc->cv->readback_buffer(tc->cmd, priv_buf, 0ull, got_slice, 0u) == BS_CORE_ERR_INVALID,
          "zero byte_size must fail");
    CHECK(tc->cv->readback_buffer(tc->cmd, priv_buf, sizeof(src_words) - 8u, got_slice, 16u) == BS_CORE_ERR_INVALID,
          "OOB readback_buffer must fail");
    CHECK(tc->cv->readback_buffer(tc->cmd, priv_buf, UINT64_MAX - 4ull, got_slice, 16u) == BS_CORE_ERR_INVALID,
          "overflow readback_buffer must fail");

    /* Depth32Float_Stencil8 depth-plane readback via readback_texture */
    float depth_px[8u * 8u] = {};
    CHECK(tc->cv->readback_texture(tc->cmd, d32s8_tex, 0u, 0u, 0u, 8u, 8u, 8u * 4u,
                                   depth_px, (uint32_t)sizeof(depth_px)) == BS_CORE_OK,
          "readback_texture(Depth32Float_Stencil8) failed");
    for (uint32_t i = 0u; i < 64u; i++) {
        CHECK(fabsf(depth_px[i] - 0.375f) < 1e-6f,
              "d32s8 depth[%u]=%.6f exp 0.375", i, depth_px[i]);
    }

    tc->mv->destroy_tex(tc->res, d32s8_tex, 17ull);
    tc->mv->destroy_buf(tc->res, priv_buf, 17ull);
    (void)tc->mv->heap_free_range(tc->res, priv_heap, &ha);
    tc->mv->destroy_heap(tc->res, priv_heap, 17ull);
    core_test_buf_destroy(tc, &src_b, 17ull);
    printf("  [PASS] T_CORE_READBACK_BUFFER_AND_D32S8_GPU (Private+Shared buf readback, OOB guards, D32S8 depth=0.375)\n");
    return 0;
}

static int test_core_display_kind3b_hardening_gpu(core_test_ctx_t *tc) {
    /* 1. Unknown queue_id rejected cleanly by queue_{signal,wait}_event */
    bs_event_id ev = tc->yv->create_event(tc->sync, 1u, 0ull);
    CHECK(BS_EVENT_ID_IS_VALID(ev), "create_event failed");
    CHECK(tc->dv->queue_signal_event(tc->disp, 99u, ev, 1ull) == BS_CORE_ERR_INVALID,
          "invalid queue_id must fail signal");
    CHECK(tc->dv->queue_wait_event(tc->disp, 99u, ev, 1ull) == BS_CORE_ERR_INVALID,
          "invalid queue_id must fail wait");
    tc->yv->destroy_event(tc->sync, ev, 0ull);

    /* 2. Non-CAMetalLayer pointer rejected cleanly by pump_overlay_metal_layer */
    NSObject *not_a_layer = [[NSObject alloc] init];
    CHECK(tc->dv->pump_overlay_metal_layer(tc->disp, (__bridge void *)not_a_layer) == BS_CORE_ERR_INVALID,
          "non-CAMetalLayer object must be rejected");

    /* 3. RG8Unorm snapshot writes B=0 (no magenta tint) and R8Uint normalizes (not clipped to 255) */
    bs_core_texture_desc_t rg_td;
    (void)bs_mem_zero(NULL, &rg_td, sizeof(rg_td));
    rg_td.width = 4u; rg_td.height = 4u; rg_td.pixel_format = 30u; /* RG8Unorm */
    rg_td.mip_levels = 1u; rg_td.sample_count = 1u; rg_td.usage_flags = 1u | 2u;
    bs_tex_id rg_tex = tc->mv->create_tex(tc->res, &rg_td);
    CHECK(BS_TEX_ID_IS_VALID(rg_tex), "RG8Unorm tex create failed");

    bs_core_texture_desc_t u8_td = rg_td;
    u8_td.pixel_format = 13u; /* R8Uint */
    bs_tex_id u8_tex = tc->mv->create_tex(tc->res, &u8_td);
    CHECK(BS_TEX_ID_IS_VALID(u8_tex), "R8Uint tex create failed");

    uint8_t rg_data[4u * 4u * 2u], u8_data[4u * 4u];
    for (uint32_t i = 0u; i < 16u; i++) {
        rg_data[i * 2u] = 255u; rg_data[i * 2u + 1u] = 0u;
        u8_data[i]      = 128u;
    }
    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    bs_core_upload_tex_desc_t ud_rg = { 0u, 0u, 4u, 4u, 8u, 0u };
    bs_core_upload_tex_desc_t ud_u8 = { 0u, 0u, 4u, 4u, 4u, 0u };
    tc->cv->enc_begin(enc);
    CHECK(tc->cv->upload_texture(tc->cmd, enc, rg_tex, &ud_rg, rg_data, (uint32_t)sizeof(rg_data)) == BS_CORE_OK,
          "RG8 upload failed");
    CHECK(tc->cv->upload_texture(tc->cmd, enc, u8_tex, &ud_u8, u8_data, (uint32_t)sizeof(u8_data)) == BS_CORE_OK,
          "R8Uint upload failed");
    tc->cv->enc_end(enc);
    bs_core_cmd_enc_t *encs[1] = { enc };
    /* 4. Commit with a non-monotonic frame_n <= last_sub and verify safe GPU completion */
    uint64_t prev_sub = tc->yv->submitted_serial(tc->sync);
    tc->dv->commit_encoders(tc->disp, encs, 1u, prev_sub);
    uint64_t cur_sub = tc->yv->submitted_serial(tc->sync);
    CHECK(cur_sub > prev_sub, "non-monotonic commit with cmdbuf must advance serial");
    CHECK(tc->yv->wait_frame(tc->sync, cur_sub, 2000u) == BS_CORE_OK, "wait_frame after non-monotonic commit failed");

    const char *rg_ppm = "/tmp/bs_test_k3b_rg8.ppm";
    const char *u8_ppm = "/tmp/bs_test_k3b_r8u.ppm";
    CHECK(tc->dv->snapshot_texture(tc->disp, rg_tex, 0u, rg_ppm) == BS_CORE_OK, "RG8 snapshot failed");
    CHECK(tc->dv->snapshot_texture(tc->disp, u8_tex, 0u, u8_ppm) == BS_CORE_OK, "R8Uint snapshot failed");

    uint8_t rg_rgb[3] = { 1u, 1u, 1u }, u8_rgb[3] = { 0u, 0u, 0u };
    FILE *fp = fopen(rg_ppm, "rb");
    CHECK(fp != NULL, "open RG8 ppm failed");
    char magic[4] = {}; int w = 0, h = 0, mv = 0;
    CHECK(fscanf(fp, "%3s %d %d %d", magic, &w, &h, &mv) == 4 && fgetc(fp) != EOF &&
          fread(rg_rgb, 1u, 3u, fp) == 3u, "read RG8 ppm failed");
    fclose(fp); unlink(rg_ppm);
    CHECK(rg_rgb[0] == 255u && rg_rgb[1] == 0u && rg_rgb[2] == 0u,
          "RG8 snapshot expected (255,0,0), got (%u,%u,%u)", rg_rgb[0], rg_rgb[1], rg_rgb[2]);

    fp = fopen(u8_ppm, "rb");
    CHECK(fp != NULL, "open R8Uint ppm failed");
    CHECK(fscanf(fp, "%3s %d %d %d", magic, &w, &h, &mv) == 4 && fgetc(fp) != EOF &&
          fread(u8_rgb, 1u, 3u, fp) == 3u, "read R8Uint ppm failed");
    fclose(fp); unlink(u8_ppm);
    CHECK(u8_rgb[0] >= 127u && u8_rgb[0] <= 129u && u8_rgb[1] == u8_rgb[0] && u8_rgb[2] == u8_rgb[0],
          "R8Uint snapshot expected (~128,~128,~128), got (%u,%u,%u)", u8_rgb[0], u8_rgb[1], u8_rgb[2]);

    tc->mv->destroy_tex(tc->res, rg_tex, cur_sub + 1ull);
    tc->mv->destroy_tex(tc->res, u8_tex, cur_sub + 1ull);
    printf("  [PASS] T_CORE_DISPLAY_KIND3B_HARDENING_GPU (queue_id + CAMetalLayer class + non-mono serial + RG8/R8Uint snapshots)\n");
    return 0;
}

int main(void) {
    core_test_ctx_t tc;
    CHECK(core_test_init(&tc, NULL), "core_test_init failed");
    int rc = test_core_inspect_ext_formats_and_log_hygiene_gpu(&tc);
    if (rc == 0) rc = test_core_inspect_whole_surface_grid_gpu(&tc);
    if (rc == 0) rc = test_core_readback_buffer_and_d32s8_gpu(&tc);
    if (rc == 0) rc = test_core_display_kind3b_hardening_gpu(&tc);
    core_test_destroy(&tc);
    if (rc == 0) {
        printf("=== test_bs_core_snapshot_inspect_gpu: ALL TESTS PASSED ===\n");
    }
    return rc;
}
