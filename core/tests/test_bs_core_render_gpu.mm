/*
 * Blacksmith/core/tests/test_bs_core_render_gpu.mm
 * Real Metal 4 GPU suite covering Shots 88-91 (RT, MetalFX, Tensor/ML, Async IO),
 * Shot C8 Mesh, K4A1-K4A5, sRGB present modes, and Core Option A Lane 1-6 regressions.
 * Runs under MTL_DEBUG_LAYER=1 on Apple Silicon.
 */
#import <QuartzCore/CAMetalLayer.h>
#include "core_test_harness.h"
#include "bs_bellows_mem_cpp.hpp"
#include "bs_bellows_mem_ops.h"
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern "C" {
const uint8_t *test_core_render_air_bytes(void);
uint32_t       test_core_render_air_len(void);
const uint8_t *test_core_render_f6_vs_air_bytes(void);
uint32_t       test_core_render_f6_vs_air_len(void);
const uint8_t *test_core_render_f6_vs2_air_bytes(void);
uint32_t       test_core_render_f6_vs2_air_len(void);
const uint8_t *test_core_render_f6_fs_air_bytes(void);
uint32_t       test_core_render_f6_fs_air_len(void);
const uint8_t *test_m4_core_render_tensor_air_bytes(void);
uint32_t       test_m4_core_render_tensor_air_len(void);
}

#define CHECK(cond, fmt, ...) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FAIL] %s:%d: " fmt "\n", __FILE__, __LINE__, ##__VA_ARGS__); \
        return 1; \
    } \
} while (0)

static int check_vtable_complete(const void *vt, size_t vt_bytes, uint32_t expected_abi,
                                 const char *name, size_t *io_total) {
    CHECK(vt != NULL, "%s vtable NULL", name);
    const uint32_t *hdr = (const uint32_t *)vt;
    CHECK(hdr[0] == (uint32_t)vt_bytes, "%s size mismatch (%u vs %zu)", name, hdr[0], vt_bytes);
    CHECK(hdr[1] == expected_abi, "%s abi_version mismatch (%u vs %u)", name, hdr[1], expected_abi);
    const size_t fp_start = 8u;
    const size_t fp_count = (vt_bytes - fp_start) / sizeof(void *);
    const void *const *fps = (const void *const *)((const uint8_t *)vt + fp_start);
    for (size_t i = 0u; i < fp_count; i++) {
        CHECK(fps[i] != NULL, "%s function pointer slot #%zu is NULL", name, i);
    }
    if (io_total) *io_total += fp_count;
    return 0;
}

static int test_shot88_hardware_ray_tracing_gpu(core_test_ctx_t *tc) {
    bs_core_caps_t caps = {};
    tc->rv->get_caps(tc->res, &caps);
    CHECK((caps.flags & BS_CORE_CAP_RT) != 0u, "BS_CORE_CAP_RT missing");

    /* Single triangle in z=0 plane: (0,0,0), (2,0,0), (0,2,0) */
    float verts[9] = { 0.0f, 0.0f, 0.0f,  2.0f, 0.0f, 0.0f,  0.0f, 2.0f, 0.0f };
    core_test_buf_t vb = {};
    CHECK(core_test_buf_create(tc, sizeof(verts), verts, sizeof(verts), &vb) == 1, "rt vb failed");

    bs_core_rt_build_ids_t blas_desc = {};
    blas_desc.is_tlas                 = 0u;
    blas_desc.usage_flags             = BS_CORE_RT_USAGE_REFIT | BS_CORE_RT_USAGE_FAST_TRACE;
    blas_desc.geom_count              = 1u;
    blas_desc.geoms[0].vb_id          = vb.buf_id;
    blas_desc.geoms[0].vb_stride      = 12u;
    blas_desc.geoms[0].triangle_count = 1u;
    blas_desc.geoms[0].opaque         = 1u;

    bs_core_rt_as_sizes_t blas_sz = {};
    CHECK(tc->rv->rt_get_sizes(tc->res, &blas_desc, &blas_sz) == BS_CORE_OK && blas_sz.as_bytes > 0ull,
          "rt_get_sizes BLAS failed");
    bs_as_id blas      = tc->rv->create_as(tc->res, blas_sz.as_bytes);
    bs_as_id blas_copy = tc->rv->create_as(tc->res, blas_sz.as_bytes);
    CHECK(BS_AS_ID_IS_VALID(blas), "create BLAS failed");
    CHECK(BS_AS_ID_IS_VALID(blas_copy), "create BLAS copy failed");

    /* Instance buffer for 1-instance TLAS */
    core_test_buf_t inst_buf = {};
    CHECK(core_test_buf_create(tc, 256u, NULL, 0u, &inst_buf) == 1, "create inst buf failed");
    bs_core_rt_instance_ids_t inst = {};
    /* Identity 4x3 (column-major: c0=(1,0,0), c1=(0,1,0), c2=(0,0,1), c3=(0,0,0)) */
    inst.transform_4x3[0] = 1.0f;
    inst.transform_4x3[4] = 1.0f;
    inst.transform_4x3[8] = 1.0f;
    inst.mask             = 0xFFu;
    inst.user_id          = 77u;
    inst.blas_id          = blas;
    CHECK(tc->rv->rt_write_instances(tc->res, inst_buf.buf_id, 0ull, &inst, 1u) == BS_CORE_OK,
          "write_instances failed");

    bs_core_rt_build_ids_t tlas_desc = {};
    tlas_desc.is_tlas     = 1u;
    tlas_desc.inst_buf_id = inst_buf.buf_id;
    tlas_desc.inst_count  = 1u;
    bs_core_rt_as_sizes_t tlas_sz = {};
    CHECK(tc->rv->rt_get_sizes(tc->res, &tlas_desc, &tlas_sz) == BS_CORE_OK && tlas_sz.as_bytes > 0ull,
          "rt_get_sizes TLAS failed");
    bs_as_id tlas = tc->rv->create_as(tc->res, tlas_sz.as_bytes);
    CHECK(BS_AS_ID_IS_VALID(tlas), "create TLAS failed");

    uint64_t max_scratch = blas_sz.build_scratch_bytes;
    if (tlas_sz.build_scratch_bytes > max_scratch) max_scratch = tlas_sz.build_scratch_bytes;
    if (blas_sz.refit_scratch_bytes > max_scratch) max_scratch = blas_sz.refit_scratch_bytes;
    if (max_scratch < 4096ull) max_scratch = 4096ull;
    core_test_buf_t scratch_buf = {}, compact_buf = {}, out_buf = {};
    CHECK(core_test_buf_create(tc, (max_scratch + 255ull) & ~255ull, NULL, 0u, &scratch_buf) == 1,
          "create scratch failed");
    CHECK(core_test_buf_create(tc, 256u, NULL, 0u, &compact_buf) == 1, "create compact size buf failed");
    CHECK(core_test_buf_create(tc, 256u, NULL, 0u, &out_buf) == 1, "create rt out buf failed");

    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_render_air_bytes(), test_core_render_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "rt lib failed");
    bs_core_compute_pso_desc_t cpd = {};
    snprintf(cpd.cs_entry, sizeof(cpd.cs_entry), "trace_rays");
    bs_cpso_id cpso = tc->sv->submit_cpso(tc->sh, &cpd, lib, NULL, 0u);
    CHECK(BS_CPSO_ID_IS_VALID(cpso), "rt cpso failed");
    tc->sv->flush_compiles(tc->sh);

    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);
    /* Build BLAS -> barrier -> write compacted size + copy + refit -> build TLAS -> barrier -> trace */
    CHECK(tc->cv->enc_rt_build_as(enc, blas, &blas_desc, scratch_buf.buf_id, 0ull) == BS_CORE_OK,
          "build BLAS failed");
    bs_core_stage_barrier_t as_as = { BS_CORE_STAGE_ACCEL_STRUCT_BIT, BS_CORE_STAGE_ACCEL_STRUCT_BIT };
    tc->cv->enc_stage_barrier(enc, &as_as);
    CHECK(tc->cv->enc_rt_write_compacted_size(enc, blas, compact_buf.buf_id, 0ull) == BS_CORE_OK,
          "write_compact_sz failed");
    CHECK(tc->cv->enc_rt_copy_as(enc, blas, blas_copy) == BS_CORE_OK, "copy BLAS failed");
    tc->cv->enc_stage_barrier(enc, &as_as);
    CHECK(tc->cv->enc_rt_refit_as(enc, blas, blas, &blas_desc, scratch_buf.buf_id, 0ull) == BS_CORE_OK,
          "refit BLAS failed");
    tc->cv->enc_stage_barrier(enc, &as_as);
    CHECK(tc->cv->enc_rt_build_as(enc, tlas, &tlas_desc, scratch_buf.buf_id, 0ull) == BS_CORE_OK,
          "build TLAS failed");

    bs_core_stage_barrier_t as_disp = { BS_CORE_STAGE_ACCEL_STRUCT_BIT, BS_CORE_STAGE_DISPATCH_BIT };
    tc->cv->enc_stage_barrier(enc, &as_disp);

    core_test_enc_bind_as(tc, enc, 0u, tlas);
    core_test_enc_bind_buf(tc, enc, 1u, out_buf.buf_id, 0u);
    core_test_enc_dispatch(tc, enc, cpso, 1u, 1u, 1u, 2u, 1u, 1u);
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, 80ull);

    struct hit_out { uint32_t hit; uint32_t prim; float dist; float u; float v; uint32_t inst; };
    const hit_out *hits = (const hit_out *)out_buf.cpu;
    const uint64_t *csz = (const uint64_t *)compact_buf.cpu;
    CHECK(hits != NULL && csz != NULL, "rt output null");
    CHECK(*csz > 0ull && *csz <= blas_sz.as_bytes, "unexpected compacted size=%llu", (unsigned long long)*csz);
    CHECK(hits[0].hit == 1u && hits[0].prim == 0u && hits[0].inst == 0u &&
          hits[0].dist > 0.99f && hits[0].dist < 1.01f &&
          hits[0].u > 0.24f && hits[0].u < 0.26f &&
          hits[0].v > 0.24f && hits[0].v < 0.26f,
          "ray 0 expected hit t=1.0 uv=(0.25,0.25), got hit=%u t=%.3f uv=(%.3f,%.3f)",
          hits[0].hit, hits[0].dist, hits[0].u, hits[0].v);
    CHECK(hits[1].hit == 0u, "ray 1 expected miss, got hit=1");

    tc->rv->destroy_as(tc->res, blas, 80ull);
    tc->rv->destroy_as(tc->res, blas_copy, 80ull);
    tc->rv->destroy_as(tc->res, tlas, 80ull);
    core_test_buf_destroy(tc, &vb, 80ull);
    core_test_buf_destroy(tc, &inst_buf, 80ull);
    core_test_buf_destroy(tc, &scratch_buf, 80ull);
    core_test_buf_destroy(tc, &compact_buf, 80ull);
    core_test_buf_destroy(tc, &out_buf, 80ull);
    tc->sv->destroy_cpso(tc->sh, cpso, 80ull);
    tc->sv->destroy_lib(tc->sh, lib, 80ull);
    core_test_reap(tc, 80ull);

    printf("  [PASS] T88_1_HARDWARE_RAY_TRACING_GPU (BLAS+refit+TLAS: hit t=%.2f uv=(%.2f,%.2f), miss=0, compact=%llu B)\n",
           hits[0].dist, hits[0].u, hits[0].v, (unsigned long long)*csz);
    return 0;
}

/* ============================================================================
 * Shot 89: Metal 4 MetalFX Spatial, Temporal & Frame Interpolation
 * ============================================================================ */
static int test_shot89_metalfx_gpu(core_test_ctx_t *tc) {
    bs_core_caps_t caps = {};
    tc->rv->get_caps(tc->res, &caps);
    CHECK((caps.flags & BS_CORE_CAP_METALFX_SPATIAL) != 0u &&
          (caps.flags & BS_CORE_CAP_METALFX_TEMPORAL) != 0u,
          "BS_CORE_CAP_METALFX_* missing in caps.flags=0x%x", caps.flags);

    /* Input 128x128 RGBA8, output 256x256 RGBA8 (ShaderRead | RenderTarget | ShaderWrite) */
    bs_core_texture_desc_t in_td = {};
    in_td.width = 128u; in_td.height = 128u;
    in_td.pixel_format = BS_CORE_FMT_RGBA8_UNORM; in_td.mip_levels = 1u; in_td.sample_count = 1u;
    in_td.usage_flags  = 1u | 2u | 4u;
    bs_tex_id in_col = tc->mv->create_tex(tc->res, &in_td);
    CHECK(BS_TEX_ID_IS_VALID(in_col), "fx in_col failed");

    bs_core_texture_desc_t out_td = in_td;
    out_td.width = 256u; out_td.height = 256u;
    bs_tex_id out_sp = tc->mv->create_tex(tc->res, &out_td);
    bs_tex_id out_tp = tc->mv->create_tex(tc->res, &out_td);
    CHECK(BS_TEX_ID_IS_VALID(out_sp), "fx out_sp failed");
    CHECK(BS_TEX_ID_IS_VALID(out_tp), "fx out_tp failed");

    /* Depth (R32Float = 55) and Motion (RG16Float = 65) at 128x128 */
    bs_core_texture_desc_t dep_td = in_td;
    dep_td.pixel_format = 55u /* MTLPixelFormatR32Float */;
    bs_tex_id dep = tc->mv->create_tex(tc->res, &dep_td);
    CHECK(BS_TEX_ID_IS_VALID(dep), "fx dep failed");

    bs_core_texture_desc_t mot_td = in_td;
    mot_td.pixel_format = 65u /* MTLPixelFormatRG16Float */;
    bs_tex_id mot = tc->mv->create_tex(tc->res, &mot_td);
    CHECK(BS_TEX_ID_IS_VALID(mot), "fx mot failed");

    /* 1. Spatial Scaler (128x128 -> 256x256) */
    bs_core_fx_desc_t fxs = {};
    fxs.kind = BS_CORE_FX_SPATIAL;
    fxs.input_w = 128u; fxs.input_h = 128u;
    fxs.output_w = 256u; fxs.output_h = 256u;
    fxs.color_format  = BS_CORE_FMT_RGBA8_UNORM;
    fxs.output_format = BS_CORE_FMT_RGBA8_UNORM;
    fxs.color_processing_mode = 0u; /* Perceptual */
    bs_fx_id fx_sp = tc->pv->fx_create(tc->pol, &fxs);
    CHECK(BS_FX_ID_IS_VALID(fx_sp), "fx_create spatial failed");

    /* 2. Temporal Scaler (128x128 -> 256x256) */
    bs_core_fx_desc_t fxt = fxs;
    fxt.kind          = BS_CORE_FX_TEMPORAL;
    fxt.depth_format  = 55u; /* R32Float */
    fxt.motion_format = 65u; /* RG16Float */
    fxt.sync_init     = 1u;
    bs_fx_id fx_tp = tc->pv->fx_create(tc->pol, &fxt);
    CHECK(BS_FX_ID_IS_VALID(fx_tp), "fx_create temporal failed");

    /* Clear inputs: bright orange (240, 120, 30, 255) color, 0.5 depth, (0,0) motion */
    bs_tex_id no_tex = { 0ull };
    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);
    bs_core_pass_desc_t cp = {};
    cp.load_action = BS_CORE_LOAD_CLEAR; cp.store_action = BS_CORE_STORE_STORE;
    cp.clear_rgba[0] = 240.0f / 255.0f; cp.clear_rgba[1] = 120.0f / 255.0f;
    cp.clear_rgba[2] = 30.0f / 255.0f;  cp.clear_rgba[3] = 1.0f;
    core_test_enc_begin_pass_tex(tc, enc, &cp, in_col, no_tex);
    tc->cv->enc_end_pass(enc);

    cp.clear_rgba[0] = 0.5f; cp.clear_rgba[1] = 0.0f; cp.clear_rgba[2] = 0.0f; cp.clear_rgba[3] = 1.0f;
    core_test_enc_begin_pass_tex(tc, enc, &cp, dep, no_tex);
    tc->cv->enc_end_pass(enc);

    cp.clear_rgba[0] = 0.0f; cp.clear_rgba[1] = 0.0f;
    core_test_enc_begin_pass_tex(tc, enc, &cp, mot, no_tex);
    tc->cv->enc_end_pass(enc);

    /* Encode Spatial & Temporal scalers directly onto MTL4CommandBuffer */
    bs_core_polish_fx_ids_t sp_ids = {};
    sp_ids.color_id  = in_col;
    sp_ids.output_id = out_sp;
    bs_core_fx_encode_t es = {};
    CHECK(tc->pv->fx_encode(tc->pol, enc, fx_sp, &sp_ids, &es) == BS_CORE_OK, "fx_encode spatial failed");

    bs_core_polish_fx_ids_t tp_ids = {};
    tp_ids.color_id  = in_col;
    tp_ids.output_id = out_tp;
    tp_ids.depth_id  = dep;
    tp_ids.motion_id = mot;
    bs_core_fx_encode_t et = {};
    et.motion_scale_x = 1.0f; et.motion_scale_y = 1.0f;
    et.pre_exposure = 1.0f; et.reset_history = 1u;
    CHECK(tc->pv->fx_encode(tc->pol, enc, fx_tp, &tp_ids, &et) == BS_CORE_OK, "fx_encode temporal failed");

    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, 90ull);

    bs_mem::Vec<uint8_t> sp_px(256 * 256 * 4, 0u);
    bs_mem::Vec<uint8_t> tp_px(256 * 256 * 4, 0u);
    CHECK(tc->cv->readback_texture(tc->cmd, out_sp, 0u, 0u, 0u, 256u, 256u, 256u * 4u,
                                   sp_px.data(), (uint32_t)sp_px.size()) == BS_CORE_OK,
          "spatial rb failed");
    CHECK(tc->cv->readback_texture(tc->cmd, out_tp, 0u, 0u, 0u, 256u, 256u, 256u * 4u,
                                   tp_px.data(), (uint32_t)tp_px.size()) == BS_CORE_OK,
          "temporal rb failed");
    size_t mid = (128u * 256u + 128u) * 4u;
    CHECK(abs((int)sp_px[mid + 0] - 240) <= 6 && abs((int)sp_px[mid + 1] - 120) <= 6 && abs((int)sp_px[mid + 2] - 30) <= 6,
          "spatial center mismatch (%u,%u,%u,%u)", sp_px[mid], sp_px[mid+1], sp_px[mid+2], sp_px[mid+3]);
    CHECK(abs((int)tp_px[mid + 0] - 240) <= 6 && abs((int)tp_px[mid + 1] - 120) <= 6 && abs((int)tp_px[mid + 2] - 30) <= 6,
          "temporal center mismatch (%u,%u,%u,%u)", tp_px[mid], tp_px[mid+1], tp_px[mid+2], tp_px[mid+3]);

    /* 3. Frame Interpolator (if supported by device, e.g. Apple M5 Pro) */
    int fi_tested = 0;
    if (caps.flags & BS_CORE_CAP_METALFX_FRAME_INTERP) {
        bs_core_texture_desc_t fi_dep_td = out_td; fi_dep_td.pixel_format = 55u;
        bs_core_texture_desc_t fi_mot_td = out_td; fi_mot_td.pixel_format = 65u;
        bs_tex_id fi_c0  = tc->mv->create_tex(tc->res, &out_td);
        bs_tex_id fi_c1  = tc->mv->create_tex(tc->res, &out_td);
        bs_tex_id fi_out = tc->mv->create_tex(tc->res, &out_td);
        bs_tex_id fi_dep = tc->mv->create_tex(tc->res, &fi_dep_td);
        bs_tex_id fi_mot = tc->mv->create_tex(tc->res, &fi_mot_td);
        CHECK(BS_TEX_ID_IS_VALID(fi_c0) && BS_TEX_ID_IS_VALID(fi_c1) &&
              BS_TEX_ID_IS_VALID(fi_out) && BS_TEX_ID_IS_VALID(fi_dep) &&
              BS_TEX_ID_IS_VALID(fi_mot), "fi textures failed");

        bs_core_fx_desc_t fxi = {};
        fxi.kind = BS_CORE_FX_FRAME_INTERP;
        fxi.input_w = 256u; fxi.input_h = 256u;
        fxi.output_w = 256u; fxi.output_h = 256u;
        fxi.color_format  = BS_CORE_FMT_RGBA8_UNORM;
        fxi.output_format = BS_CORE_FMT_RGBA8_UNORM;
        fxi.depth_format  = 55u;
        fxi.motion_format = 65u;
        bs_fx_id fx_fi = tc->pv->fx_create(tc->pol, &fxi);
        CHECK(BS_FX_ID_IS_VALID(fx_fi), "fx_create frame_interp failed");

        tc->cv->enc_begin(enc);
        cp.clear_rgba[0] = 0.8f; cp.clear_rgba[1] = 0.2f; cp.clear_rgba[2] = 0.2f; cp.clear_rgba[3] = 1.0f;
        core_test_enc_begin_pass_tex(tc, enc, &cp, fi_c0, no_tex); tc->cv->enc_end_pass(enc);
        cp.clear_rgba[0] = 0.2f; cp.clear_rgba[1] = 0.8f; cp.clear_rgba[2] = 0.2f; cp.clear_rgba[3] = 1.0f;
        core_test_enc_begin_pass_tex(tc, enc, &cp, fi_c1, no_tex); tc->cv->enc_end_pass(enc);
        cp.clear_rgba[0] = 0.5f; cp.clear_rgba[1] = 0.0f; cp.clear_rgba[2] = 0.0f; cp.clear_rgba[3] = 1.0f;
        core_test_enc_begin_pass_tex(tc, enc, &cp, fi_dep, no_tex); tc->cv->enc_end_pass(enc);
        cp.clear_rgba[0] = 0.0f; cp.clear_rgba[1] = 0.0f;
        core_test_enc_begin_pass_tex(tc, enc, &cp, fi_mot, no_tex); tc->cv->enc_end_pass(enc);

        bs_core_polish_fx_ids_t fi_ids = {};
        fi_ids.prev_color_id = fi_c0;
        fi_ids.color_id      = fi_c1;
        fi_ids.output_id     = fi_out;
        fi_ids.depth_id      = fi_dep;
        fi_ids.motion_id     = fi_mot;
        bs_core_fx_encode_t ei = {};
        ei.motion_scale_x = 1.0f; ei.motion_scale_y = 1.0f;
        ei.delta_time = 1.0f / 60.0f;
        ei.near_plane = 0.1f; ei.far_plane = 100.0f;
        ei.fov_rad = 1.0472f; ei.aspect_ratio = 1.0f;
        ei.reset_history = 1u;
        CHECK(tc->pv->fx_encode(tc->pol, enc, fx_fi, &fi_ids, &ei) == BS_CORE_OK, "fx_encode frame_interp 0 failed");
        ei.reset_history = 0u;
        CHECK(tc->pv->fx_encode(tc->pol, enc, fx_fi, &fi_ids, &ei) == BS_CORE_OK, "fx_encode frame_interp 1 failed");
        tc->cv->enc_end(enc);
        core_test_commit_wait(tc, enc, 91ull);

        bs_mem::Vec<uint8_t> fi_px(256 * 256 * 4, 0u);
        CHECK(tc->cv->readback_texture(tc->cmd, fi_out, 0u, 0u, 0u, 256u, 256u, 256u * 4u,
                                       fi_px.data(), (uint32_t)fi_px.size()) == BS_CORE_OK,
              "fi rb failed");
        CHECK(fi_px[mid + 0] > 20u || fi_px[mid + 1] > 20u,
              "frame_interp produced black output (%u,%u,%u,%u)",
              fi_px[mid], fi_px[mid+1], fi_px[mid+2], fi_px[mid+3]);
        fi_tested = 1;
        tc->pv->fx_destroy(tc->pol, fx_fi, 91ull);
        tc->mv->destroy_tex(tc->res, fi_c0, 91ull);
        tc->mv->destroy_tex(tc->res, fi_c1, 91ull);
        tc->mv->destroy_tex(tc->res, fi_out, 91ull);
        tc->mv->destroy_tex(tc->res, fi_dep, 91ull);
        tc->mv->destroy_tex(tc->res, fi_mot, 91ull);
    }

    tc->pv->fx_destroy(tc->pol, fx_sp, 91ull);
    tc->pv->fx_destroy(tc->pol, fx_tp, 91ull);
    tc->mv->destroy_tex(tc->res, in_col, 91ull);
    tc->mv->destroy_tex(tc->res, out_sp, 91ull);
    tc->mv->destroy_tex(tc->res, out_tp, 91ull);
    tc->mv->destroy_tex(tc->res, dep, 91ull);
    tc->mv->destroy_tex(tc->res, mot, 91ull);
    core_test_reap(tc, 91ull);

    printf("  [PASS] T89_1_METALFX_GPU (Spatial=(%u,%u,%u) Temporal=(%u,%u,%u) FrameInterp=%s exact)\n",
           sp_px[mid], sp_px[mid+1], sp_px[mid+2],
           tp_px[mid], tp_px[mid+1], tp_px[mid+2],
           fi_tested ? "PASS" : "N/A");
    return 0;
}

/* ============================================================================
 * Shot 90: Apple M5 Neural Accelerators (MTLTensor & ML Command Encoder)
 * ============================================================================ */
static int test_shot90_tensor_and_ml_gpu(core_test_ctx_t *tc) {
    bs_core_caps_t caps = {};
    tc->rv->get_caps(tc->res, &caps);
    CHECK((caps.flags & BS_CORE_CAP_TENSOR) != 0u,
          "BS_CORE_CAP_TENSOR missing in caps.flags=0x%x", caps.flags);
    CHECK((caps.flags & BS_CORE_CAP_ML_ENCODER) != 0u,
          "BS_CORE_CAP_ML_ENCODER missing in caps.flags=0x%x", caps.flags);

    /* Query size/align for a 16x16 float32 tensor */
    const uint32_t N = 16u;
    bs_core_tensor_desc_t td_a = {};
    td_a.data_type    = BS_CORE_TENSOR_DTYPE_FLOAT32;
    td_a.usage_flags  = BS_CORE_TENSOR_USAGE_COMPUTE | BS_CORE_TENSOR_USAGE_RENDER;
    td_a.storage_mode = BS_CORE_HEAP_STORAGE_SHARED;
    td_a.rank         = 2u;
    td_a.dims[0]      = (int64_t)N; /* innermost (cols) */
    td_a.dims[1]      = (int64_t)N; /* outer (rows) */

    bs_core_size_align_t sa = {};
    CHECK(tc->rv->tensor_size_align(tc->res, &td_a, &sa) == BS_CORE_OK, "tensor_size_align failed");
    CHECK(sa.size >= N * N * sizeof(float) && sa.align > 0u,
          "unexpected tensor size=%llu align=%llu",
          (unsigned long long)sa.size, (unsigned long long)sa.align);

    /* Create standalone shared tensors A and B */
    bs_buf_id no_buf = { 0ull };
    bs_tensor_id t_a = tc->rv->create_tensor(tc->res, &td_a, no_buf);
    bs_tensor_id t_b = tc->rv->create_tensor(tc->res, &td_a, no_buf);
    CHECK(BS_TENSOR_ID_IS_VALID(t_a), "create tensor A failed");
    CHECK(BS_TENSOR_ID_IS_VALID(t_b), "create tensor B failed");

    /* Create buffer-backed tensor C */
    core_test_buf_t c_buf = {};
    CHECK(core_test_buf_create(tc, sa.size, NULL, 0u, &c_buf) == 1, "create tensor C backing buf failed");
    bs_core_tensor_desc_t td_c = td_a;
    td_c.buf_offset = 0u;
    td_c.strides[0] = 1;
    td_c.strides[1] = (int64_t)N;
    bs_tensor_id t_c = tc->rv->create_tensor(tc->res, &td_c, c_buf.buf_id);
    CHECK(BS_TENSOR_ID_IS_VALID(t_c), "create buffer-backed tensor C failed");

    /* Populate A and B via tensor_write */
    float host_a[256], host_b[256], host_ref[256];
    for (uint32_t r = 0u; r < N; r++) {
        for (uint32_t c = 0u; c < N; c++) {
            host_a[r * N + c] = (float)((r + 1u) * 0.25f + (c + 1u) * 0.5f);
            host_b[r * N + c] = (float)((r == c) ? 2.0f : ((r + c) % 3u) * 0.25f);
        }
    }
    for (uint32_t r = 0u; r < N; r++) {
        for (uint32_t c = 0u; c < N; c++) {
            float acc = 0.0f;
            for (uint32_t k = 0u; k < N; k++) acc += host_a[r * N + k] * host_b[k * N + c];
            host_ref[r * N + c] = acc;
        }
    }
    CHECK(tc->rv->tensor_write(tc->res, t_a, host_a, NULL) == BS_CORE_OK, "tensor_write A failed");
    CHECK(tc->rv->tensor_write(tc->res, t_b, host_b, NULL) == BS_CORE_OK, "tensor_write B failed");

    /* Verify direct readback of A matches */
    float check_a[256] = {};
    CHECK(tc->rv->tensor_read(tc->res, t_a, check_a, NULL) == BS_CORE_OK, "tensor_read A failed");
    CHECK(fabsf(check_a[0] - host_a[0]) < 1e-5f && fabsf(check_a[255] - host_a[255]) < 1e-5f,
          "tensor_read A mismatch");

    /* Load precompiled Metal 4.0 <metal_tensor> compute matmul shader (using tensor_handle) */
    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_m4_core_render_tensor_air_bytes(),
                                       test_m4_core_render_tensor_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "install tensor MSL 4.0 lib failed");
    bs_core_compute_pso_desc_t cpd = {};
    snprintf(cpd.cs_entry, sizeof(cpd.cs_entry), "tensor_matmul");
    bs_cpso_id cpso = tc->sv->submit_cpso(tc->sh, &cpd, lib, NULL, 0u);
    CHECK(BS_CPSO_ID_IS_VALID(cpso), "install tensor compute pso failed");
    tc->sv->flush_compiles(tc->sh);

    /* Write tensor C gpuResourceID into an argument buffer (BS_CORE_ARGBUF_TENSOR) */
    core_test_buf_t ab_buf = {};
    CHECK(core_test_buf_create(tc, 64u, NULL, 0u, &ab_buf) == 1, "create argbuf failed");
    bs_core_cmd_argbuf_entry_t abe = { BS_CORE_ARGBUF_TENSOR, 0u, t_c.raw, 0ull, 0u, 0u };
    CHECK(tc->cv->write_argbuf(tc->cmd, ab_buf.buf_id, 0u, 0u, &abe, 1u) == BS_CORE_OK,
          "write_argbuf tensor failed");

    /* Dispatch on GPU with BS_CORE_ARG_TENSOR + BS_CORE_STAGE_ML_BIT barrier */
    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);
    bs_core_cmd_arg_ids_t a0 = { BS_CORE_ARG_TENSOR, 0u, 0u, 1u, 1u, 0u, t_a.raw };
    bs_core_cmd_arg_ids_t a1 = { BS_CORE_ARG_TENSOR, 1u, 0u, 2u, 1u, 0u, t_b.raw };
    tc->cv->enc_set_arg(enc, &a0);
    tc->cv->enc_set_arg(enc, &a1);
    core_test_enc_bind_buf(tc, enc, 2u, ab_buf.buf_id, 0u);
    core_test_enc_dispatch(tc, enc, cpso, 2u, 2u, 1u, 8u, 8u, 1u);
    bs_core_stage_barrier_t sb = { BS_CORE_STAGE_DISPATCH_BIT, BS_CORE_STAGE_ML_BIT | BS_CORE_STAGE_BLIT_BIT };
    tc->cv->enc_stage_barrier(enc, &sb);
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, 100ull);

    /* Verify all 256 elements via both tensor_read and backing MTLBuffer contents */
    float gpu_c[256] = {};
    CHECK(tc->rv->tensor_read(tc->res, t_c, gpu_c, NULL) == BS_CORE_OK, "tensor_read C failed");
    const float *buf_c = (const float *)c_buf.cpu;
    CHECK(buf_c != NULL, "backing buf contents NULL");
    for (uint32_t i = 0u; i < 256u; i++) {
        CHECK(fabsf(gpu_c[i] - host_ref[i]) < 1e-3f,
              "tensor C[%u] mismatch: got %.4f expected %.4f", i, gpu_c[i], host_ref[i]);
        CHECK(fabsf(buf_c[i] - host_ref[i]) < 1e-3f,
              "backing buf C[%u] mismatch: got %.4f expected %.4f", i, buf_c[i], host_ref[i]);
    }

    /* Validate ML PSO invalid-function rejection returns cleanly */
    bs_core_ml_pso_desc_t bad_ml = {};
    snprintf(bad_ml.entry, sizeof(bad_ml.entry), "nonexistent_ml_net");
    uint64_t interm = 0ull;
    bs_ml_pso_id bad_id = tc->sv->install_ml_pso(tc->sh, &bad_ml, lib, &interm);
    CHECK(!BS_ML_PSO_ID_IS_VALID(bad_id), "nonexistent ML function should fail cleanly");

    /* Clean retirement */
    tc->rv->destroy_tensor(tc->res, t_a, 100ull);
    tc->rv->destroy_tensor(tc->res, t_b, 100ull);
    tc->rv->destroy_tensor(tc->res, t_c, 100ull);
    core_test_buf_destroy(tc, &c_buf, 100ull);
    core_test_buf_destroy(tc, &ab_buf, 100ull);
    tc->sv->destroy_cpso(tc->sh, cpso, 100ull);
    tc->sv->destroy_lib(tc->sh, lib, 100ull);
    core_test_reap(tc, 100ull);

    printf("  [PASS] T90_1_TENSOR_AND_ML_GPU (16x16 MTLTensor matmul 256/256 exact + argbuf tensor + ML stage barrier)\n");
    return 0;
}

/* ============================================================================
 * Shot 91: Direct Async Storage I/O (MTLIOCommandQueue) & Option A Core Lane Contracts
 * ============================================================================ */
static int test_shot91_async_io_and_contracts_gpu(core_test_ctx_t *tc) {
    bs_core_caps_t caps = {};
    tc->rv->get_caps(tc->res, &caps);
    CHECK((caps.flags & BS_CORE_CAP_ASYNC_IO) != 0u,
          "BS_CORE_CAP_ASYNC_IO missing in caps.flags=0x%x", caps.flags);

    /* 1. Verify all 7 Core Lane contract vtables are 100% populated & ABI-matched */
    size_t fp_total = 0u;
    CHECK(check_vtable_complete(tc->yv, sizeof(*tc->yv), BS_CORE_SYNC_CONTRACT_ABI_V1,     "core_sync",     &fp_total) == 0, "sync vt");
    CHECK(check_vtable_complete(tc->mv, sizeof(*tc->mv), BS_CORE_MEMORY_CONTRACT_ABI_V1,   "core_memory",   &fp_total) == 0, "mem vt");
    CHECK(check_vtable_complete(tc->rv, sizeof(*tc->rv), BS_CORE_RESOURCE_CONTRACT_ABI_V1, "core_resource", &fp_total) == 0, "res vt");
    CHECK(check_vtable_complete(tc->sv, sizeof(*tc->sv), BS_CORE_SHADER_CONTRACT_ABI_V1,   "core_shader",   &fp_total) == 0, "sh vt");
    CHECK(check_vtable_complete(tc->cv, sizeof(*tc->cv), BS_CORE_CMD_CONTRACT_ABI_V1,      "core_command",  &fp_total) == 0, "cmd vt");
    CHECK(check_vtable_complete(tc->pv, sizeof(*tc->pv), BS_CORE_POLISH_CONTRACT_ABI_V1,   "core_polish",   &fp_total) == 0, "pol vt");
    CHECK(check_vtable_complete(tc->dv, sizeof(*tc->dv), BS_CORE_DISPLAY_CONTRACT_ABI_V1,  "core_display",  &fp_total) == 0, "disp vt");

    bs_core_size_align_t test_sa = {};
    CHECK(tc->mv->heap_buf_size_align(tc->res, 4096ull, BS_CORE_HEAP_STORAGE_PRIVATE, &test_sa) == BS_CORE_OK &&
          test_sa.size >= 4096ull, "core_memory indirect call failed");

    /* 2. Write a 2048-byte binary asset file to /tmp (1024B buffer + 1024B 16x16 RGBA8 tex) */
    const char *path = "/tmp/bs_shot91_async_io_test.bin";
    uint32_t src_words[256];
    for (uint32_t i = 0u; i < 256u; i++) src_words[i] = 0xB5910000u ^ (i * 0x01010101u);
    uint8_t src_tex[16 * 16 * 4];
    for (uint32_t y = 0u; y < 16u; y++) {
        for (uint32_t x = 0u; x < 16u; x++) {
            uint32_t idx = (y * 16u + x) * 4u;
            uint8_t chk = ((x ^ y) & 1u) ? 220u : 40u;
            src_tex[idx + 0] = chk;
            src_tex[idx + 1] = (uint8_t)(x * 16u);
            src_tex[idx + 2] = (uint8_t)(y * 16u);
            src_tex[idx + 3] = 255u;
        }
    }
    FILE *fp = fopen(path, "wb");
    CHECK(fp != NULL, "fopen temp asset file failed");
    CHECK(fwrite(src_words, 1, sizeof(src_words), fp) == sizeof(src_words), "fwrite buf failed");
    CHECK(fwrite(src_tex, 1, sizeof(src_tex), fp) == sizeof(src_tex), "fwrite tex failed");
    fclose(fp);

    /* Create destination GPU buffer, destination GPU texture, shared event */
    core_test_buf_t dst_buf = {};
    CHECK(core_test_buf_create(tc, sizeof(src_words), NULL, 0u, &dst_buf) == 1, "create io dst buf failed");
    bs_core_texture_desc_t td = {};
    td.width = 16u; td.height = 16u;
    td.pixel_format = BS_CORE_FMT_RGBA8_UNORM; td.mip_levels = 1u; td.sample_count = 1u;
    td.usage_flags = 1u | 2u;
    bs_tex_id dst_tex = tc->mv->create_tex(tc->res, &td);
    CHECK(BS_TEX_ID_IS_VALID(dst_tex), "create io dst tex failed");
    bs_event_id ev = tc->yv->create_event(tc->sync, BS_CORE_EVENT_SHARED, 0ull);
    CHECK(BS_EVENT_ID_IS_VALID(ev), "create io shared event failed");

    /* Stream directly from NVMe/SSD into GPU buffer & GPU texture via MTLIOCommandQueue */
    bs_io_file_id fid = tc->rv->io_open_file(tc->res, path);
    CHECK(BS_IO_FILE_ID_IS_VALID(fid), "io_open_file failed");
    CHECK(tc->rv->io_load_buffer(tc->res, fid, 0ull, dst_buf.buf_id, 0ull, sizeof(src_words)) == BS_CORE_OK,
          "io_load_buffer failed");
    bs_core_io_load_tex_t lt = { 0u, 0u, 0u, 0u, sizeof(src_words), 64ull, sizeof(src_tex),
                                 0u, 0u, 0u, 0u, 0u, 16u, 16u, 1u };
    CHECK(tc->rv->io_load_texture(tc->res, fid, dst_tex, &lt) == BS_CORE_OK, "io_load_texture failed");
    CHECK(tc->rv->io_commit_and_signal(tc->res, ev, 1ull) == BS_CORE_OK, "io_commit_and_signal failed");

    /* Have Queue 0 wait on the IO shared event, then wait CPU & IO idle */
    CHECK(tc->dv->queue_wait_event(tc->disp, BS_CORE_QUEUE_GRAPHICS, ev, 1ull) == BS_CORE_OK,
          "queue_wait_event on IO event failed");
    CHECK(tc->yv->event_wait_cpu(tc->sync, ev, 1ull, 5000u) == BS_CORE_OK, "event_wait_cpu on IO event failed");
    CHECK(tc->rv->io_wait_idle(tc->res, 5000u) == BS_CORE_OK, "io_wait_idle failed");

    /* Verify 100% byte-exact GPU buffer and GPU texture readback */
    const uint32_t *gpu_words = (const uint32_t *)dst_buf.cpu;
    CHECK(gpu_words != NULL, "io dst buf contents NULL");
    for (uint32_t i = 0u; i < 256u; i++) {
        CHECK(gpu_words[i] == src_words[i],
              "io buf word[%u] mismatch: got 0x%x expected 0x%x", i, gpu_words[i], src_words[i]);
    }
    uint8_t gpu_tex[16 * 16 * 4] = {};
    CHECK(tc->cv->readback_texture(tc->cmd, dst_tex, 0u, 0u, 0u, 16u, 16u, 64u, gpu_tex, sizeof(gpu_tex)) == BS_CORE_OK,
          "io dst tex readback failed");
    CHECK(bs_mem_cmp(gpu_tex, src_tex, sizeof(src_tex)) == 0,
          "io dst tex byte mismatch (px0=(%u,%u,%u,%u) vs (%u,%u,%u,%u))",
          gpu_tex[0], gpu_tex[1], gpu_tex[2], gpu_tex[3],
          src_tex[0], src_tex[1], src_tex[2], src_tex[3]);

    /* Clean retirement & temp file cleanup */
    tc->rv->io_destroy_file(tc->res, fid, 110ull);
    tc->yv->destroy_event(tc->sync, ev, 110ull);
    core_test_buf_destroy(tc, &dst_buf, 110ull);
    tc->mv->destroy_tex(tc->res, dst_tex, 110ull);
    core_test_reap(tc, 110ull);
    remove(path);

    printf("  [PASS] T91_1_ASYNC_IO_AND_CONTRACTS_GPU (MTLIO buf 1024B + tex 16x16 byte-exact + 7 Core contracts %zu/%zu fns non-NULL)\n",
           fp_total, fp_total);
    return 0;
}

/* ============================================================================
 * Shot C8: Specialized Mesh PSO (submit_mesh_pso with function constants)
 * ============================================================================ */
static int test_shot_c8_mesh_pso_specialized_gpu(core_test_ctx_t *tc,
                                                 bs_tex_id *out_mesh_rt,
                                                 bs_pso_id *out_mesh_pso) {
    bs_core_caps_t caps = {};
    tc->rv->get_caps(tc->res, &caps);
    if ((caps.flags & BS_CORE_CAP_MESH) == 0u) {
        printf("  [SKIP] T_MESH_SPEC_1_FUNCTION_CONSTANT (GPU lacks mesh shader support)\n");
        return 0;
    }

    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_render_air_bytes(), test_core_render_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "install mesh spec lib failed");

    bs_lib_id no_lib = { 0ull };
    bs_core_mesh_pso_desc_t md = {};
    snprintf(md.mesh_entry, sizeof(md.mesh_entry), "ms_spec_tri");
    snprintf(md.fs_entry,   sizeof(md.fs_entry),   "fs_spec_mesh");
    md.max_mesh_threads = 32u;
    md.color_format     = BS_CORE_FMT_RGBA8_UNORM;
    md.sample_count     = 1u;

    bs_core_spec_const_t sc_red = {};
    uint32_t sel_red = 1u;
    sc_red.index = 0u; sc_red.type = BS_CORE_SPEC_UINT32;
    bs_mem_copy(NULL, sc_red.value, sizeof(sel_red), &sel_red, sizeof(sel_red));
    bs_pso_id pso_red = tc->sv->submit_mesh_pso(tc->sh, &md, no_lib, lib, lib,
                                                NULL, 0u, NULL, 0u, &sc_red, 1u);
    CHECK(BS_PSO_ID_IS_VALID(pso_red), "submit_mesh_pso red failed");

    bs_core_spec_const_t sc_blue = {};
    uint32_t sel_blue = 2u;
    sc_blue.index = 0u; sc_blue.type = BS_CORE_SPEC_UINT32;
    bs_mem_copy(NULL, sc_blue.value, sizeof(sel_blue), &sel_blue, sizeof(sel_blue));
    bs_pso_id pso_blue = tc->sv->submit_mesh_pso(tc->sh, &md, no_lib, lib, lib,
                                                 NULL, 0u, NULL, 0u, &sc_blue, 1u);
    CHECK(BS_PSO_ID_IS_VALID(pso_blue), "submit_mesh_pso blue failed");
    tc->sv->flush_compiles(tc->sh);

    bs_core_texture_desc_t td = {};
    td.width = 16u; td.height = 16u;
    td.pixel_format = BS_CORE_FMT_RGBA8_UNORM; td.mip_levels = 1u; td.sample_count = 1u;
    td.usage_flags = 1u | 2u;
    bs_tex_id rt = tc->mv->create_tex(tc->res, &td);
    CHECK(BS_TEX_ID_IS_VALID(rt), "create mesh spec rt failed");

    bs_tex_id no_tex = { 0ull };
    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    uint8_t px_red[16 * 16 * 4] = {}, px_blue[16 * 16 * 4] = {};
    bs_pso_id psos[2] = { pso_red, pso_blue };
    uint8_t *outs[2]  = { px_red, px_blue };
    for (int k = 0; k < 2; k++) {
        tc->cv->enc_begin(enc);
        bs_core_pass_desc_t pass = {};
        pass.load_action = BS_CORE_LOAD_CLEAR; pass.store_action = BS_CORE_STORE_STORE;
        core_test_enc_begin_pass_tex(tc, enc, &pass, rt, no_tex);
        bs_core_viewport_scissor_t vs = { 0, 0, 16, 16, 0, 1, 0, 0, 16, 16, BS_CORE_CULL_NONE, BS_CORE_WINDING_CCW };
        tc->cv->enc_set_viewport_scissor(enc, &vs);
        core_test_enc_set_pso(tc, enc, psos[k]);
        bs_core_draw_mesh_t dm = { 1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 0u };
        tc->cv->enc_draw_mesh(enc, &dm);
        tc->cv->enc_end_pass(enc);
        tc->cv->enc_end(enc);
        core_test_commit_wait(tc, enc, 120ull + (uint64_t)k);
        CHECK(tc->cv->readback_texture(tc->cmd, rt, 0u, 0u, 0u, 16u, 16u, 64u, outs[k], 16u * 16u * 4u) == BS_CORE_OK,
              "mesh spec readback failed");
    }
    CHECK(px_red[0] == 255u && px_red[1] == 0u && px_red[2] == 0u && px_red[3] == 255u,
          "mesh spec red mismatch (%u,%u,%u,%u)", px_red[0], px_red[1], px_red[2], px_red[3]);
    CHECK(px_blue[0] == 0u && px_blue[1] == 0u && px_blue[2] == 255u && px_blue[3] == 255u,
          "mesh spec blue mismatch (%u,%u,%u,%u)", px_blue[0], px_blue[1], px_blue[2], px_blue[3]);

    if (out_mesh_rt)  *out_mesh_rt  = rt;
    if (out_mesh_pso) *out_mesh_pso = pso_red;

    printf("  [PASS] T_MESH_SPEC_1_FUNCTION_CONSTANT (specialized mesh PSO red=(%u,%u,%u) blue=(%u,%u,%u) exact)\n",
           px_red[0], px_red[1], px_red[2], px_blue[0], px_blue[1], px_blue[2]);
    return 0;
}

static int test_k4a1_depth_nan_and_attachmentless_gpu(core_test_ctx_t *tc) {
    /* Part A: Native attachmentless render pass at 256x256 with scissor (0,0,256,256)
     * rasterizing beyond 64x64 into an SSBO at pixel (200,200). */
    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_render_air_bytes(), test_core_render_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "install noatt lib failed");
    bs_core_pso_desc_t pd = {};
    snprintf(pd.vs_entry, sizeof(pd.vs_entry), "vs_noatt");
    snprintf(pd.fs_entry, sizeof(pd.fs_entry), "fs_noatt");
    pd.color_format = 0xFFFFFFFFu;
    pd.sample_count = 1u;
    bs_pso_id pso = tc->sv->submit_pso(tc->sh, &pd, lib, lib, NULL, 0u, NULL, 0u);
    CHECK(BS_PSO_ID_IS_VALID(pso), "install noatt pso failed");
    tc->sv->flush_compiles(tc->sh);

    core_test_buf_t ssbo = {};
    CHECK(core_test_buf_create(tc, 256u, NULL, 0u, &ssbo) == 1, "create noatt ssbo failed");
    uint32_t *out_ptr = (uint32_t *)ssbo.cpu;
    CHECK(out_ptr != NULL, "noatt ssbo map failed");
    out_ptr[0] = 0u;

    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);
    bs_core_pass_desc_t npass = {};
    npass.color_tex_slot = 0xFFFFFFFFu;
    npass.load_action    = BS_CORE_LOAD_DONT_CARE;
    npass.store_action   = BS_CORE_STORE_DONT_CARE;
    bs_core_pass_ext_t next = {};
    next.render_target_width         = 256u;
    next.render_target_height        = 256u;
    next.default_raster_sample_count = 1u;
    bs_core_cmd_pass_ids_t nids = {};
    tc->cv->enc_begin_pass(enc, &npass, &next, &nids);
    bs_core_viewport_scissor_t vs = { 0, 0, 256, 256, 0, 1, 0, 0, 256, 256, BS_CORE_CULL_NONE, BS_CORE_WINDING_CCW };
    tc->cv->enc_set_viewport_scissor(enc, &vs);
    core_test_enc_set_pso(tc, enc, pso);
    core_test_enc_bind_buf(tc, enc, 0u, ssbo.buf_id, 0u);
    bs_core_draw_t dr = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };
    tc->cv->enc_draw(enc, &dr);
    tc->cv->enc_end_pass(enc);
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, 130ull);
    CHECK(out_ptr[0] == 0xCAFEBABEu, "attachmentless 256x256 pixel(200,200) expected 0xCAFEBABE, got 0x%08x", out_ptr[0]);

    /* Part B: Depth DONT_CARE pass with NaN clear_depth must not trigger Metal validation abort. */
    bs_core_texture_desc_t dtd = {};
    dtd.width = 16u; dtd.height = 16u;
    dtd.pixel_format = BS_CORE_FMT_D32_FLOAT; dtd.mip_levels = 1u; dtd.sample_count = 1u;
    dtd.usage_flags = 2u;
    bs_tex_id dtex = tc->mv->create_tex(tc->res, &dtd);
    CHECK(BS_TEX_ID_IS_VALID(dtex), "create depth tex failed");
    tc->cv->enc_begin(enc);
    bs_core_pass_desc_t dpass = {};
    dpass.color_tex_slot     = 0xFFFFFFFFu;
    dpass.depth_load_action  = BS_CORE_LOAD_DONT_CARE;
    dpass.depth_store_action = BS_CORE_STORE_DONT_CARE;
    dpass.clear_depth        = __builtin_nanf("");
    bs_core_cmd_pass_ids_t dids = {};
    dids.depth_id        = dtex;
    dids.depth_requested = 1u;
    tc->cv->enc_begin_pass(enc, &dpass, NULL, &dids);
    tc->cv->enc_end_pass(enc);
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, 131ull);

    printf("  [PASS] T_K4A1_DEPTH_NAN_AND_ATTACHMENTLESS (256x256 no-att pixel(200,200)=0x%08x + NaN clearDepth safe)\n",
           out_ptr[0]);
    return 0;
}

static int test_k4a2_mesh_no_fs_and_discard_gpu(core_test_ctx_t *tc, bs_tex_id mesh_rt) {
    bs_core_caps_t caps = {};
    tc->rv->get_caps(tc->res, &caps);
    if (!(caps.flags & BS_CORE_CAP_MESH) || !BS_TEX_ID_IS_VALID(mesh_rt)) {
        printf("  [SKIP] T_K4A2_MESH_NO_FS_AND_DISCARD (no mesh support)\n");
        return 0;
    }
    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_render_air_bytes(), test_core_render_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "install mesh discard lib failed");

    bs_lib_id no_lib = { 0ull };
    bs_core_mesh_pso_desc_t md = {};
    snprintf(md.mesh_entry, sizeof(md.mesh_entry), "ms_discard");
    md.max_mesh_threads = 32u;
    md.color_format     = BS_CORE_FMT_RGBA8_UNORM; /* must be ignored when raster_discard=1 / !has_fs */
    md.sample_count     = 1u;
    md.raster_discard   = 1u;
    bs_pso_id pso = tc->sv->submit_mesh_pso(tc->sh, &md, no_lib, lib, no_lib,
                                            NULL, 0u, NULL, 0u, NULL, 0u);
    CHECK(BS_PSO_ID_IS_VALID(pso), "install mesh discard pso failed");
    tc->sv->flush_compiles(tc->sh);

    core_test_buf_t ssbo = {};
    CHECK(core_test_buf_create(tc, 256u, NULL, 0u, &ssbo) == 1, "create mesh discard ssbo failed");
    uint32_t *out_ptr = (uint32_t *)ssbo.cpu;
    CHECK(out_ptr != NULL, "mesh discard ssbo map failed");
    out_ptr[0] = 0u;

    bs_tex_id no_tex = { 0ull };
    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);
    bs_core_pass_desc_t pass = {};
    pass.load_action = BS_CORE_LOAD_CLEAR; pass.store_action = BS_CORE_STORE_STORE;
    core_test_enc_begin_pass_tex(tc, enc, &pass, mesh_rt, no_tex);
    bs_core_viewport_scissor_t vs = { 0, 0, 16, 16, 0, 1, 0, 0, 16, 16, BS_CORE_CULL_NONE, BS_CORE_WINDING_CCW };
    tc->cv->enc_set_viewport_scissor(enc, &vs);
    core_test_enc_set_pso(tc, enc, pso);
    core_test_enc_bind_buf(tc, enc, 0u, ssbo.buf_id, 0u);
    bs_core_draw_mesh_t dm = { 1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 0u };
    tc->cv->enc_draw_mesh(enc, &dm);
    tc->cv->enc_end_pass(enc);
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, 132ull);
    CHECK(out_ptr[0] == 0x12345678u, "mesh discard SSBO write expected 0x12345678, got 0x%08x", out_ptr[0]);

    printf("  [PASS] T_K4A2_MESH_NO_FS_AND_DISCARD (rasterizationEnabled=NO SSBO=0x%08x exact)\n", out_ptr[0]);
    return 0;
}

static int test_k4a3_intrapass_frag_barrier_and_queue_stage_gpu(core_test_ctx_t *tc,
                                                               bs_tex_id mesh_rt,
                                                               bs_pso_id mesh_pso) {
    if (!BS_TEX_ID_IS_VALID(mesh_rt) || !BS_PSO_ID_IS_VALID(mesh_pso)) {
        printf("  [SKIP] T_K4A3_INTRAPASS_BARRIER_HAL_GUARD (no mesh support)\n");
        return 0;
    }
    bs_tex_id no_tex = { 0ull };
    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);
    bs_core_pass_desc_t pass = {};
    pass.load_action = BS_CORE_LOAD_CLEAR; pass.store_action = BS_CORE_STORE_STORE;
    core_test_enc_begin_pass_tex(tc, enc, &pass, mesh_rt, no_tex);
    bs_core_viewport_scissor_t vs = { 0, 0, 16, 16, 0, 1, 0, 0, 16, 16, BS_CORE_CULL_NONE, BS_CORE_WINDING_CCW };
    tc->cv->enc_set_viewport_scissor(enc, &vs);
    core_test_enc_set_pso(tc, enc, mesh_pso);
    bs_core_draw_mesh_t dm = { 1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u, 0u };
    tc->cv->enc_draw_mesh(enc, &dm);
    /* Must NOT pass illegal MTLStageFragment into barrierAfterEncoderStages: under MTL_DEBUG_LAYER=1 */
    tc->cv->enc_barrier(enc);
    bs_core_stage_barrier_t sb = { BS_CORE_STAGE_FRAGMENT_BIT | BS_CORE_STAGE_VERTEX_BIT,
                                   BS_CORE_STAGE_FRAGMENT_BIT | BS_CORE_STAGE_VERTEX_BIT | BS_CORE_STAGE_MESH_BIT };
    tc->cv->enc_stage_barrier(enc, &sb);
    tc->cv->enc_draw_mesh(enc, &dm);
    tc->cv->enc_end_pass(enc);
    /* Outside pass: queue stage barrier FRAGMENT -> VERTEX|MESH|FRAGMENT must survive into next pass */
    tc->cv->enc_stage_barrier(enc, &sb);
    core_test_enc_begin_pass_tex(tc, enc, &pass, mesh_rt, no_tex);
    tc->cv->enc_end_pass(enc);
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, 133ull);

    printf("  [PASS] T_K4A3_INTRAPASS_BARRIER_HAL_GUARD (0 Metal validation errors on frag intra/queue barriers)\n");
    return 0;
}

static int test_k4a4_msaa_array_resolve_gpu(core_test_ctx_t *tc) {
    /* Create 4x MSAA 2DArray (layers=2) and 1x 2DArray (layers=2), clear+resolve slice 1 to green. */
    bs_core_texture_desc_t ms = {};
    ms.width = 16u; ms.height = 16u;
    ms.pixel_format = BS_CORE_FMT_RGBA8_UNORM; ms.mip_levels = 1u; ms.sample_count = 4u;
    ms.usage_flags  = 2u | (1u << 8) | (2u << 16); /* RT | 2DArray | layers=2 */
    bs_tex_id ms_tex = tc->mv->create_tex(tc->res, &ms);
    CHECK(BS_TEX_ID_IS_VALID(ms_tex), "create MSAA 2DArray failed");

    bs_core_texture_desc_t rs = {};
    rs.width = 16u; rs.height = 16u;
    rs.pixel_format = BS_CORE_FMT_RGBA8_UNORM; rs.mip_levels = 1u; rs.sample_count = 1u;
    rs.usage_flags  = 1u | 2u | (1u << 8) | (2u << 16);
    bs_tex_id rs_tex = tc->mv->create_tex(tc->res, &rs);
    CHECK(BS_TEX_ID_IS_VALID(rs_tex), "create resolve 2DArray failed");

    bs_core_texture_desc_t rd = {};
    rd.width = 16u; rd.height = 16u;
    rd.pixel_format = BS_CORE_FMT_RGBA8_UNORM; rd.mip_levels = 1u; rd.sample_count = 1u;
    rd.usage_flags  = 1u | 2u;
    bs_tex_id rd_tex = tc->mv->create_tex(tc->res, &rd);
    CHECK(BS_TEX_ID_IS_VALID(rd_tex), "create readback 2D failed");

    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);
    bs_core_pass_desc_t pass = {};
    pass.load_action   = BS_CORE_LOAD_CLEAR;
    pass.store_action  = BS_CORE_STORE_DONT_CARE;
    pass.clear_rgba[0] = 0.0f; pass.clear_rgba[1] = 1.0f; pass.clear_rgba[2] = 0.0f; pass.clear_rgba[3] = 1.0f;
    pass.flags         = (1u << 4) | (1u << 20); /* src slice 1, resolve slice 1 */
    bs_core_cmd_pass_ids_t pids = {};
    pids.color_id          = ms_tex;
    pids.resolve_id        = rs_tex;
    pids.color_requested   = 1u;
    pids.resolve_requested = 1u;
    tc->cv->enc_begin_pass(enc, &pass, NULL, &pids);
    tc->cv->enc_end_pass(enc);

    bs_core_blit_copy_t cp = {};
    cp.copy_kind = 3u;
    cp.width = 16u; cp.height = 16u; cp.reserved = BS_CORE_T2T_PACK(0u, 1u, 0u, 0u); /* src slice 1 -> dst slice 0 */
    bs_core_cmd_blit_ids_t bids = {};
    bids.src_tex = rs_tex;
    bids.dst_tex = rd_tex;
    tc->cv->enc_blit_copy(enc, &bids, &cp);
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, 134ull);

    uint8_t px[16 * 16 * 4] = {};
    CHECK(tc->cv->readback_texture(tc->cmd, rd_tex, 0u, 0u, 0u, 16u, 16u, 64u, px, sizeof(px)) == BS_CORE_OK,
          "readback failed");
    CHECK(px[0] == 0u && px[1] == 255u && px[2] == 0u && px[3] == 255u,
          "MSAA 2DArray slice 1 resolve expected (0,255,0,255), got (%u,%u,%u,%u)", px[0], px[1], px[2], px[3]);

    printf("  [PASS] T_K4A4_MSAA_ARRAY_RESOLVE (4x MSAA 2DArray slice 1 -> resolve slice 1 exact)\n");
    return 0;
}

static int test_k4a5_rt_instance_stride_and_flags_gpu(core_test_ctx_t *tc) {
    bs_core_caps_t caps = {};
    tc->rv->get_caps(tc->res, &caps);
    if (!(caps.flags & BS_CORE_CAP_RT)) {
        printf("  [SKIP] T_K4A5_RT_INSTANCE_STRIDE (no RT support)\n");
        return 0;
    }
    bs_as_id blas = tc->rv->create_as(tc->res, 1024ull);
    CHECK(BS_AS_ID_IS_VALID(blas), "create test BLAS failed");

    /* Buffer sized for 64 * 64B (4096B) MUST be rejected for 64 Metal 72B instances;
     * buffer sized for 64 * BS_CORE_RT_MTL_INSTANCE_STRIDE (4608B) MUST succeed,
     * including inactive instances (blas_id == 0) and instance flags. */
    core_test_buf_t small_b = {}, full_b = {};
    CHECK(core_test_buf_create(tc, 64u * 64u, NULL, 0u, &small_b) == 1, "create small rt inst buf failed");
    CHECK(core_test_buf_create(tc, 64u * BS_CORE_RT_MTL_INSTANCE_STRIDE, NULL, 0u, &full_b) == 1,
          "create full rt inst buf failed");

    bs_as_id no_as = { 0ull };
    bs_core_rt_instance_ids_t insts[64] = {};
    for (uint32_t i = 0u; i < 64u; i++) {
        insts[i].transform_4x3[0] = 1.0f;
        insts[i].transform_4x3[4] = 1.0f;
        insts[i].transform_4x3[8] = 1.0f;
        insts[i].mask    = (i == 63u) ? 0u : 0xFFu;
        insts[i].options = BS_CORE_RT_INST_OPT_DISABLE_CULL | BS_CORE_RT_INST_OPT_OPAQUE;
        insts[i].user_id = i;
        insts[i].blas_id = (i == 63u) ? no_as : blas; /* invalid id = inactive instance */
    }
    CHECK(tc->rv->rt_write_instances(tc->res, small_b.buf_id, 0ull, insts, 64u) != BS_CORE_OK,
          "rt_write_instances must reject undersized 4096B buffer for 64 instances");
    CHECK(tc->rv->rt_write_instances(tc->res, full_b.buf_id, 0ull, insts, 64u) == BS_CORE_OK,
          "rt_write_instances failed on 64*72B buffer with inactive instance");

    tc->rv->destroy_as(tc->res, blas, 134ull);
    core_test_buf_destroy(tc, &small_b, 134ull);
    core_test_buf_destroy(tc, &full_b, 134ull);
    core_test_reap(tc, 134ull);

    printf("  [PASS] T_K4A5_RT_INSTANCE_STRIDE (64*72B=4608B exact, 4096B rejected, inactive inst + flags OK)\n");
    return 0;
}

static void srgb_store_done(void *cell_ctx, uint64_t frame_n) {
    uint64_t *cell = (uint64_t *)cell_ctx;
    uint64_t cur = __atomic_load_n(cell, __ATOMIC_ACQUIRE);
    while (cur < frame_n &&
           !__atomic_compare_exchange_n(cell, &cur, frame_n, 1, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {}
}

/* Rescued orphan: BGRA8_UNORM_SRGB present under disable_vsync=1 and disable_vsync=0 */
static int test_srgb_present_modes_gpu(void) {
    for (uint32_t mode = 0u; mode < 2u; mode++) {
        uint32_t disable_vsync = (mode == 0u) ? 1u : 0u;
        @autoreleasepool {
            CAMetalLayer *layer = [CAMetalLayer layer];
            layer.bounds        = CGRectMake(0, 0, 256, 256);
            layer.drawableSize  = CGSizeMake(256, 256);
            layer.contentsScale = 1.0;

            uint64_t done_cell = 0ull;
            bs_core_create_info_t ci = {};
            ci.metal_layer   = (__bridge void *)layer;
            ci.disable_vsync = disable_vsync;
            ci.done_cb       = srgb_store_done;
            ci.done_ctx      = &done_cell;
            core_test_ctx_t tc = {};
            CHECK(core_test_init(&tc, &ci) == 1, "srgb present core_test_init failed");

            bs_core_texture_desc_t rt = { 0u, 0u, 256u, 256u, BS_CORE_FMT_BGRA8_UNORM_SRGB, 1u, 1u, 1u | 2u };
            bs_tex_id rt_id = tc.mv->create_tex(tc.res, &rt);
            CHECK(BS_TEX_ID_IS_VALID(rt_id), "srgb present create tex failed");

            bs_tex_id no_tex = { 0ull };
            bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);
            for (uint32_t f = 1u; f <= 2u; f++) {
                tc.cv->enc_begin(enc);
                bs_core_pass_desc_t bp = {};
                bp.load_action = BS_CORE_LOAD_CLEAR; bp.store_action = BS_CORE_STORE_STORE;
                bp.clear_rgba[0] = 0.25f; bp.clear_rgba[1] = 0.5f; bp.clear_rgba[2] = 0.75f; bp.clear_rgba[3] = 1.0f;
                core_test_enc_begin_pass_tex(&tc, enc, &bp, rt_id, no_tex);
                tc.cv->enc_end_pass(enc);
                tc.dv->present_copy(tc.disp, enc, rt_id, (uint64_t)f);
                core_test_end_primary(&tc, (uint64_t)f);
            }
            tc.yv->wait_frame(tc.sync, 2ull, 5000u);
            tc.yv->wait_idle(tc.sync, 5000u);
            core_test_destroy(&tc);
            CHECK(done_cell >= 2ull, "srgb present frames did not complete");
        }
    }
    printf("  [PASS] T_SRGB_PRESENT (BGRA8Unorm_sRGB mailbox + sync under MTL_DEBUG_LAYER)\n");
    return 0;
}

/* Rescued orphan + Wave A T3/T7 + Wave B B1-B6 + P7 coalescer (100% Option A Core contracts) */
static int test_core_regressions_public_gpu(void) {
    core_test_ctx_t tc = {};
    CHECK(core_test_init(&tc, NULL) == 1, "regressions core_test_init failed");
    bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);
    bs_tex_id no_tex = { 0ull };
    bs_lib_id no_lib = { 0ull };
    uint64_t fn = 0ull;

    /* 1. Vertex-only render PSO (flib==0) with color_format!=0 & write_mask=None */
    {
        bs_core_texture_desc_t rt_d = { 0u, 0u, 32u, 32u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u | 2u };
        bs_core_texture_desc_t dt_d = { 0u, 0u, 32u, 32u, BS_CORE_FMT_D32_FLOAT,   1u, 1u, 2u };
        bs_tex_id rt = tc.mv->create_tex(tc.res, &rt_d);
        bs_tex_id dt = tc.mv->create_tex(tc.res, &dt_d);
        CHECK(BS_TEX_ID_IS_VALID(rt) && BS_TEX_ID_IS_VALID(dt), "vs-only tex failed");
        bs_lib_id lib = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                          test_core_render_air_bytes(), test_core_render_air_len());
        bs_core_pso_desc_t pd = {};
        pd.color_format = BS_CORE_FMT_RGBA8_UNORM; pd.depth_format = BS_CORE_FMT_D32_FLOAT;
        pd.sample_count = 1u; pd.color_write_mask = 0x10u;
        strcpy(pd.vs_entry, "vs_only");
        bs_pso_id pso = tc.sv->submit_pso(tc.sh, &pd, lib, no_lib, NULL, 0u, NULL, 0u);
        tc.sv->flush_compiles(tc.sh);
        tc.cv->enc_begin(enc);
        bs_core_pass_desc_t bp = {};
        bp.load_action = BS_CORE_LOAD_CLEAR; bp.store_action = BS_CORE_STORE_STORE;
        bp.depth_load_action = BS_CORE_LOAD_CLEAR; bp.depth_store_action = BS_CORE_STORE_STORE;
        bp.clear_depth = 1.0f;
        core_test_enc_begin_pass_tex(&tc, enc, &bp, rt, dt);
        core_test_enc_set_pso(&tc, enc, pso);
        bs_core_draw_t dr = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };
        tc.cv->enc_draw(enc, &dr);
        tc.cv->enc_end_pass(enc);
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, ++fn);
        printf("  [PASS] T_VERTEX_ONLY_COLOR_PSO\n");
    }

    /* 2. Wave A T3: create_buf_tex updates bindless texture table (verified via live GPU read) */
    {
        CHECK(tc.rv->activate_bindless(tc.res, 0u) == BS_CORE_OK, "T3 activate_bindless");
        uint32_t texel_rgba = 0xFF3399CCu; /* R=0xCC, G=0x99, B=0x33, A=0xFF */
        uint32_t buf_init[64];
        for (uint32_t i = 0u; i < 64u; i++) buf_init[i] = texel_rgba;
        core_test_buf_t src_b = {};
        CHECK(core_test_buf_create(&tc, sizeof(buf_init), buf_init, (uint32_t)sizeof(buf_init), &src_b) == 1,
              "T3 buf");
        bs_core_buf_tex_desc_t btd = {};
        btd.texel_count = 64u; btd.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
        bs_tex_id bt = tc.rv->create_buf_tex(tc.res, src_b.buf_id, &btd);
        CHECK(BS_TEX_ID_IS_VALID(bt), "T3 create_buf_tex");
        uint32_t bt_slot = (uint32_t)(bt.raw & 0xFFFFFFFFull);

        bs_lib_id lib = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                          test_core_render_air_bytes(), test_core_render_air_len());
        bs_core_compute_pso_desc_t cp = {};
        strcpy(cp.cs_entry, "cs_bl_read");
        bs_cpso_id cpso = tc.sv->submit_cpso(tc.sh, &cp, lib, NULL, 0u);
        tc.sv->flush_compiles(tc.sh);
        core_test_buf_t out_b = {};
        CHECK(core_test_buf_create(&tc, 64u, NULL, 0u, &out_b) == 1, "T3 out buf");
        tc.cv->enc_begin(enc);
        core_test_enc_bind_buf(&tc, enc, 0u, out_b.buf_id, 0u);
        tc.cv->enc_set_inline_bytes(enc, 1u, &bt_slot, sizeof(bt_slot));
        bs_core_cmd_arg_ids_t bl_arg = { BS_CORE_ARG_BINDLESS_TEX, 2u, 0u, 0u, 0u, 0u, 0ull };
        tc.cv->enc_set_arg(enc, &bl_arg);
        core_test_enc_dispatch(&tc, enc, cpso, 1u, 1u, 1u, 1u, 1u, 1u);
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, ++fn);
        uint32_t *outp = (uint32_t *)out_b.cpu;
        CHECK(outp && outp[0] == texel_rgba, "T3 bindless buf_tex GPU readback mismatch");
        printf("  [PASS] T_WAVE_A_T3_BUF_TEX_BINDLESS_GPU (0x%08x)\n", outp[0]);
    }

    /* 3. Wave A T7: Blend-base cache preserves 48-char entry names & ALPHA_TO_ONE flag */
    {
        bs_lib_id lib = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                          test_core_render_air_bytes(), test_core_render_air_len());
        for (uint32_t k = 0u; k < 3u; k++) {
            bs_core_pso_desc_t pd = {};
            pd.color_format = BS_CORE_FMT_RGBA8_UNORM;
            pd.sample_count = 1u; pd.blend_enable = (k > 0u) ? 1u : 0u;
            pd.blend_factors = (k == 2u) ? (1u | (1u << 5) | (1u << 10) | (1u << 15)) : 0u;
            strcpy(pd.vs_entry, "vs_tri");
            strcpy(pd.fs_entry, "fs_long_prefix_thirty_two_chars_RED___00");
            (void)tc.sv->submit_pso(tc.sh, &pd, lib, lib, NULL, 0u, NULL, 0u);
        }
        tc.sv->flush_compiles(tc.sh);
        bs_core_pso_desc_t gp = {};
        gp.color_format = BS_CORE_FMT_RGBA8_UNORM; gp.sample_count = 1u;
        strcpy(gp.vs_entry, "vs_tri");
        strcpy(gp.fs_entry, "fs_long_prefix_thirty_two_chars_GREEN_01");
        bs_pso_id pso_green = tc.sv->submit_pso(tc.sh, &gp, lib, lib, NULL, 0u, NULL, 0u);
        for (uint32_t k = 0u; k < 3u; k++) {
            bs_core_pso_desc_t ap = {};
            ap.color_format = BS_CORE_FMT_RGBA8_UNORM;
            ap.sample_count = 4u; ap.blend_enable = (k > 0u) ? 1u : 0u;
            ap.blend_factors = (k == 2u) ? (1u | (1u << 5) | (1u << 10) | (1u << 15)) : 0u;
            strcpy(ap.vs_entry, "vs_tri"); strcpy(ap.fs_entry, "fs_quarter_alpha");
            (void)tc.sv->submit_pso(tc.sh, &ap, lib, lib, NULL, 0u, NULL, 0u);
        }
        tc.sv->flush_compiles(tc.sh);
        bs_core_pso_desc_t a1 = {};
        a1.color_format = BS_CORE_FMT_RGBA8_UNORM;
        a1.sample_count = 4u; a1.pso_flags = BS_CORE_PSO_FLAG_ALPHA_TO_ONE;
        strcpy(a1.vs_entry, "vs_tri"); strcpy(a1.fs_entry, "fs_quarter_alpha");
        bs_pso_id pso_a2o = tc.sv->submit_pso(tc.sh, &a1, lib, lib, NULL, 0u, NULL, 0u);
        tc.sv->flush_compiles(tc.sh);

        bs_core_texture_desc_t rt_d   = { 0u, 0u, 16u, 16u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u | 2u | 8u };
        bs_core_texture_desc_t msaa_d = { 0u, 0u, 16u, 16u, BS_CORE_FMT_RGBA8_UNORM, 1u, 4u, 2u };
        bs_tex_id rt   = tc.mv->create_tex(tc.res, &rt_d);
        bs_tex_id msaa = tc.mv->create_tex(tc.res, &msaa_d);

        bs_core_pass_desc_t pass = {};
        pass.load_action = BS_CORE_LOAD_CLEAR; pass.store_action = BS_CORE_STORE_STORE;
        bs_core_draw_t dr = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };
        tc.cv->enc_begin(enc);
        core_test_enc_begin_pass_tex(&tc, enc, &pass, rt, no_tex);
        core_test_enc_set_pso(&tc, enc, pso_green);
        tc.cv->enc_draw(enc, &dr);
        tc.cv->enc_end_pass(enc);
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, ++fn);
        uint8_t px[16 * 16 * 4] = {};
        tc.cv->readback_texture(tc.cmd, rt, 0u, 0u, 0u, 16u, 16u, 64u, px, sizeof(px));
        CHECK(px[0] == 0u && px[1] == 255u && px[2] == 0u && px[3] == 255u, "T7a 48-char entry truncated");

        bs_core_pass_desc_t pass2 = {};
        pass2.load_action = BS_CORE_LOAD_CLEAR; pass2.store_action = BS_CORE_STORE_RESOLVE;
        bs_core_cmd_pass_ids_t pids2 = {};
        pids2.color_id          = msaa;
        pids2.resolve_id        = rt;
        pids2.color_requested   = 1u;
        pids2.resolve_requested = 1u;
        tc.cv->enc_begin(enc);
        tc.cv->enc_begin_pass(enc, &pass2, NULL, &pids2);
        core_test_enc_set_pso(&tc, enc, pso_a2o);
        tc.cv->enc_draw(enc, &dr);
        tc.cv->enc_end_pass(enc);
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, ++fn);
        tc.cv->readback_texture(tc.cmd, rt, 0u, 0u, 0u, 16u, 16u, 64u, px, sizeof(px));
        CHECK(px[0] == 255u && px[1] == 0u && px[2] == 0u && px[3] == 255u, "T7b ALPHA_TO_ONE lost in base cache");
        printf("  [PASS] T_WAVE_A_T7_BLEND_BASE_ENTRY48_AND_ALPHA_TO_ONE\n");
    }

    /* 4. Wave B B1/B2/B3/B5/B6 + P7 occlusion coalescer via real GPU & core_command->get_stats */
    {
        bs_lib_id lib = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                          test_core_render_air_bytes(), test_core_render_air_len());
        bs_core_pso_desc_t pb = {};
        pb.color_format = BS_CORE_FMT_RGBA8_UNORM; pb.sample_count = 1u;
        strcpy(pb.vs_entry, "vs_wb"); strcpy(pb.fs_entry, "fs_blue");
        bs_pso_id pso_blue = tc.sv->submit_pso(tc.sh, &pb, lib, lib, NULL, 0u, NULL, 0u);
        bs_core_pso_desc_t pg = pb; strcpy(pg.fs_entry, "fs_green");
        bs_pso_id pso_green = tc.sv->submit_pso(tc.sh, &pg, lib, lib, NULL, 0u, NULL, 0u);
        bs_core_compute_pso_desc_t cp = {};
        strcpy(cp.cs_entry, "cs_noop");
        bs_cpso_id cpso = tc.sv->submit_cpso(tc.sh, &cp, lib, NULL, 0u);
        tc.sv->flush_compiles(tc.sh);
        bs_core_tile_pso_desc_t tp = {};
        tp.color_count = 1u; tp.color_formats[0] = BS_CORE_FMT_RGBA8_UNORM; tp.sample_count = 1u;
        strcpy(tp.tile_entry, "tile_paint_green");
        bs_tile_pso_id tpso = tc.sv->create_tile_pso(tc.sh, &tp, lib);
        CHECK(BS_TILE_PSO_ID_IS_VALID(tpso), "B1 tile pso install");

        /* B1: Draw BLUE -> tile_paint_green overwrites imageblock GREEN -> rebind SAME BLUE PSO -> must draw BLUE! */
        bs_core_texture_desc_t rt_d = { 0u, 0u, 16u, 16u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u | 2u | 8u };
        bs_tex_id rt = tc.mv->create_tex(tc.res, &rt_d);
        bs_core_pass_desc_t pass = {};
        pass.load_action = BS_CORE_LOAD_CLEAR; pass.store_action = BS_CORE_STORE_STORE;
        bs_core_draw_t dr = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };
        tc.cv->enc_begin(enc);
        core_test_enc_begin_pass_tex(&tc, enc, &pass, rt, no_tex);
        core_test_enc_set_pso(&tc, enc, pso_blue);
        tc.cv->enc_draw(enc, &dr);
        tc.cv->enc_set_tile_pso(enc, tpso);
        tc.cv->enc_dispatch_tile(enc, 16u, 16u);
        core_test_enc_set_pso(&tc, enc, pso_blue); /* MUST re-emit setRenderPipelineState after tile PSO! */
        tc.cv->enc_draw(enc, &dr);
        tc.cv->enc_end_pass(enc);
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, ++fn);
        uint8_t px[16 * 16 * 4] = {};
        tc.cv->readback_texture(tc.cmd, rt, 0u, 0u, 0u, 16u, 16u, 64u, px, sizeof(px));
        CHECK(px[0] == 0u && px[1] == 0u && px[2] == 255u && px[3] == 255u, "B1 tile PSO did not invalidate bound GFX PSO");

        /* B2: LOAD+STORE must NOT coalesce into CLEAR+DONT_CARE pass */
        bs_core_cmd_stats_t cs0 = {}, cs1 = {};
        tc.cv->get_stats(tc.cmd, &cs0);
        bs_core_pass_desc_t p_dc = pass; p_dc.store_action = BS_CORE_STORE_DONT_CARE;
        bs_core_pass_desc_t p_st = pass; p_st.load_action  = BS_CORE_LOAD_LOAD;
        tc.cv->enc_begin(enc);
        core_test_enc_begin_pass_tex(&tc, enc, &p_dc, rt, no_tex);
        core_test_enc_begin_pass_tex(&tc, enc, &p_st, rt, no_tex);
        core_test_enc_set_pso(&tc, enc, pso_green);
        tc.cv->enc_draw(enc, &dr);
        tc.cv->enc_end_pass(enc);
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, ++fn);
        tc.cv->get_stats(tc.cmd, &cs1);
        tc.cv->readback_texture(tc.cmd, rt, 0u, 0u, 0u, 16u, 16u, 64u, px, sizeof(px));
        CHECK(cs1.passes_coalesced == cs0.passes_coalesced && px[1] == 255u, "B2 DONT_CARE coalesced into STORE");

        /* B3: Private tex upload -> immediate same-encoder tex->buf blit bit-exact */
        bs_core_texture_desc_t ptd = { 0u, 0u, 16u, 16u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u };
        bs_tex_id ptex = tc.mv->create_tex(tc.res, &ptd);
        core_test_buf_t pbuf = {};
        CHECK(core_test_buf_create(&tc, 16u * 16u * 4u, NULL, 0u, &pbuf) == 1, "B3 pbuf");
        uint8_t green[16 * 16 * 4];
        for (uint32_t i = 0u; i < 16u * 16u; i++) {
            green[i * 4u + 0u] = 0u; green[i * 4u + 1u] = 255u;
            green[i * 4u + 2u] = 0u; green[i * 4u + 3u] = 255u;
        }
        tc.cv->enc_begin(enc);
        bs_core_upload_tex_desc_t up = { 0u, 0u, 16u, 16u, 64u, 0u };
        tc.cv->upload_texture(tc.cmd, enc, ptex, &up, green, sizeof(green));
        bs_core_blit_copy_t bc = {};
        bc.copy_kind = 1u; bc.width = 16u; bc.height = 16u; bc.bytes_per_row = 64u;
        bs_core_cmd_blit_ids_t bids = {};
        bids.src_tex = ptex;
        bids.dst_buf = pbuf.buf_id;
        tc.cv->enc_blit_copy(enc, &bids, &bc);
        /* B5 + B6: stage_barrier -> compute dispatch -> readback -> render pass cleanly under MTL_DEBUG_LAYER */
        bs_core_stage_barrier_t sb = { BS_CORE_STAGE_BLIT_BIT, BS_CORE_STAGE_VERTEX_BIT };
        tc.cv->enc_stage_barrier(enc, &sb);
        core_test_enc_bind_buf(&tc, enc, 0u, pbuf.buf_id, 0u);
        core_test_enc_dispatch(&tc, enc, cpso, 1u, 1u, 1u, 1u, 1u, 1u);
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, ++fn);
        const uint8_t *got = (const uint8_t *)pbuf.cpu;
        CHECK(got && got[4] == 0u && got[5] == 255u && got[6] == 0u && got[7] == 255u, "B3 private tex upload hazard");
        CHECK(tc.cv->readback_texture(tc.cmd, rt, 0u, 0u, 0u, 16u, 16u, 64u, px, sizeof(px)) == BS_CORE_OK,
              "B6 readback");

        /* P7a: Identical coalescable ext (support_color_attachment_map) coalesces; NULL ext breaks */
        bs_core_pass_ext_t ext_map = {};
        ext_map.support_color_attachment_map = 1u;
        bs_core_cmd_pass_ids_t pids_plain = {};
        pids_plain.color_id        = rt;
        pids_plain.color_requested = 1u;

        tc.cv->get_stats(tc.cmd, &cs0);
        tc.cv->enc_begin(enc);
        tc.cv->enc_begin_pass(enc, &pass, &ext_map, &pids_plain);
        tc.cv->enc_begin_pass(enc, &p_st, &ext_map, &pids_plain); /* same ext -> coalesces (+1) */
        tc.cv->enc_begin_pass(enc, &p_st, NULL,     &pids_plain); /* NULL ext -> opens 2nd pass */
        tc.cv->enc_end_pass(enc);
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, ++fn);
        tc.cv->get_stats(tc.cmd, &cs1);
        CHECK(cs1.passes_opened == cs0.passes_opened + 2ull &&
              cs1.passes_coalesced == cs0.passes_coalesced + 1ull,
              "P7a ext pass coalescer mismatch (opened=%llu->%llu coal=%llu->%llu)",
              (unsigned long long)cs0.passes_opened, (unsigned long long)cs1.passes_opened,
              (unsigned long long)cs0.passes_coalesced, (unsigned long long)cs1.passes_coalesced);

        /* P7b: Visibility-buffer passes MUST NOT coalesce (Metal forbids offset reuse per encoder) */
        uint64_t vis_zero[32] = {};
        core_test_buf_t vbuf = {};
        CHECK(core_test_buf_create(&tc, sizeof(vis_zero), vis_zero, sizeof(vis_zero), &vbuf) == 1, "P7b vbuf");
        bs_core_pass_ext_t ext_vis = {};
        ext_vis.visibility_type = BS_CORE_VIS_TYPE_ACCUMULATE;
        bs_core_cmd_pass_ids_t pids_ext = pids_plain;
        pids_ext.vis_buf_id = vbuf.buf_id;

        tc.cv->get_stats(tc.cmd, &cs0);
        tc.cv->enc_begin(enc);
        tc.cv->enc_begin_pass(enc, &pass, &ext_vis, &pids_ext);
        core_test_enc_set_pso(&tc, enc, pso_blue);
        tc.cv->enc_set_visibility_mode(enc, BS_CORE_VIS_COUNTING, 0ull);
        tc.cv->enc_draw(enc, &dr);
        tc.cv->enc_set_visibility_mode(enc, BS_CORE_VIS_DISABLED, 0ull);
        tc.cv->enc_begin_pass(enc, &p_st, &ext_vis, &pids_ext); /* MUST open 2nd pass, not coalesce */
        core_test_enc_set_pso(&tc, enc, pso_green);
        tc.cv->enc_set_visibility_mode(enc, BS_CORE_VIS_COUNTING, 0ull);
        tc.cv->enc_draw(enc, &dr);
        tc.cv->enc_set_visibility_mode(enc, BS_CORE_VIS_DISABLED, 0ull);
        tc.cv->enc_end_pass(enc);
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, ++fn);
        tc.cv->get_stats(tc.cmd, &cs1);
        uint64_t vcnt = ((const uint64_t *)vbuf.cpu)[0];
        CHECK(cs1.passes_opened == cs0.passes_opened + 2ull &&
              cs1.passes_coalesced == cs0.passes_coalesced && vcnt == 512ull,
              "P7b vis_buf non-coalesce mismatch (opened=%llu->%llu coal=%llu->%llu vcnt=%llu)",
              (unsigned long long)cs0.passes_opened, (unsigned long long)cs1.passes_opened,
              (unsigned long long)cs0.passes_coalesced, (unsigned long long)cs1.passes_coalesced,
              (unsigned long long)vcnt);
        printf("  [PASS] T_WAVE_B_GPU_HAZARDS_AND_P7_COALESCER (P7b vis_buf no-coalesce vcnt=%llu)\n",
               (unsigned long long)vcnt);
    }

    core_test_destroy(&tc);
    return 0;
}

static int test_live_inspect_and_capture_gpu(core_test_ctx_t *tc) {
    /* 1. 2D RGBA16Float (115u): 4 zeros, 2 negatives (-2,0.5,1,1), 1 NaN, 1 +Inf, 8 positives (4,2,1,1) */
    uint16_t f16_px[16 * 4];
    for (uint32_t i = 0u; i < 16u; i++) {
        uint16_t r = 0x4400u, g = 0x4000u, b = 0x3C00u, a = 0x3C00u; /* (4.0, 2.0, 1.0, 1.0) */
        if (i < 4u)       { r = 0x0000u; g = 0x0000u; b = 0x0000u; a = 0x0000u; }
        else if (i < 6u)  { r = 0xC000u; g = 0x3800u; b = 0x3C00u; a = 0x3C00u; } /* (-2.0, 0.5, 1, 1) */
        else if (i == 6u) { r = 0x7E00u; g = 0x3C00u; b = 0x3C00u; a = 0x3C00u; } /* NaN */
        else if (i == 7u) { r = 0x7C00u; g = 0x3C00u; b = 0x3C00u; a = 0x3C00u; } /* +Inf */
        f16_px[i * 4u + 0u] = r; f16_px[i * 4u + 1u] = g;
        f16_px[i * 4u + 2u] = b; f16_px[i * 4u + 3u] = a;
    }
    bs_core_texture_desc_t td2d = { 0u, 0u, 4u, 4u, 115u, 1u, 1u, 1u | 8u };
    bs_tex_id tex2d = tc->mv->create_tex(tc->res, &td2d);
    CHECK(BS_TEX_ID_IS_VALID(tex2d), "inspect 2D f16 create failed");
    bs_core_upload_tex_desc_t up2d = { 0u, 0u, 4u, 4u, 4u * 8u, 0u };
    CHECK(tc->cv->upload_texture(tc->cmd, NULL, tex2d, &up2d, f16_px, sizeof(f16_px)) == BS_CORE_OK,
          "inspect 2D f16 upload failed");

    /* 2. 3D RGB9E5Float (93u): 4x4x4 volume, upload slice z=2 with RGB=(2.0, 1.0, 0.5) */
    const uint32_t kRgb9e5Val = (17u << 27) | (64u << 18) | (128u << 9) | 256u;
    uint32_t vol_slice[16];
    uint32_t vol_zero[16];
    for (uint32_t i = 0u; i < 16u; i++) { vol_slice[i] = kRgb9e5Val; vol_zero[i] = 0u; }
    core_test_buf_t b_vol = {};
    CHECK(core_test_buf_create(tc, 512u, NULL, 0u, &b_vol) == 1, "inspect vol buf failed");
    uint8_t *vb = (uint8_t *)b_vol.cpu;
    CHECK(vb != NULL, "inspect vol buf contents null");
    bs_mem_zero(NULL, vb, 512u);
    bs_mem_copy(NULL, vb, sizeof(vol_zero), vol_zero, sizeof(vol_zero));
    bs_mem_copy(NULL, vb + 256u, sizeof(vol_slice), vol_slice, sizeof(vol_slice));

    bs_core_texture_desc_t td3d = { 0u, 0u, 4u, 4u, 93u, 1u, 1u, 1u | (3u << 8) | (4u << 16) };
    bs_tex_id tex3d = tc->mv->create_tex(tc->res, &td3d);
    CHECK(BS_TEX_ID_IS_VALID(tex3d), "inspect 3D rgb9e5 create failed");

    /* 3. Cube RGBA8Unorm (70u): face 3 = (128, 255, 64, 255), face 0 = (0,0,0,0) */
    uint8_t cube_face[16 * 4];
    for (uint32_t i = 0u; i < 16u; i++) {
        cube_face[i * 4u + 0u] = 128u; cube_face[i * 4u + 1u] = 255u;
        cube_face[i * 4u + 2u] = 64u;  cube_face[i * 4u + 3u] = 255u;
    }
    core_test_buf_t b_cube = {};
    CHECK(core_test_buf_create(tc, 512u, NULL, 0u, &b_cube) == 1, "inspect cube buf failed");
    uint8_t *cb = (uint8_t *)b_cube.cpu;
    CHECK(cb != NULL, "inspect cube buf contents null");
    bs_mem_zero(NULL, cb, 512u);
    bs_mem_copy(NULL, cb + 256u, sizeof(cube_face), cube_face, sizeof(cube_face));

    bs_core_texture_desc_t tdc = { 0u, 0u, 4u, 4u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u,
                                   1u | (2u << 8) | (6u << 16) };
    bs_tex_id tex_cube = tc->mv->create_tex(tc->res, &tdc);
    CHECK(BS_TEX_ID_IS_VALID(tex_cube), "inspect cube create failed");

    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);
    for (uint32_t z = 0u; z < 4u; z++) {
        bs_core_blit_copy_t bc = {};
        bc.copy_kind = 2u;
        bc.src_offset = (z == 2u) ? 256u : 0u;
        bc.width = 4u; bc.height = 4u; bc.bytes_per_row = 16u;
        bc.reserved = (z << 16);
        bs_core_cmd_blit_ids_t bids = {};
        bids.src_buf = b_vol.buf_id;
        bids.dst_tex = tex3d;
        tc->cv->enc_blit_copy(enc, &bids, &bc);
    }
    for (uint32_t f = 0u; f < 6u; f++) {
        bs_core_blit_copy_t bc = {};
        bc.copy_kind = 2u;
        bc.src_offset = (f == 3u) ? 256u : 0u;
        bc.width = 4u; bc.height = 4u; bc.bytes_per_row = 16u;
        bc.reserved = (f << 16);
        bs_core_cmd_blit_ids_t bids = {};
        bids.src_buf = b_cube.buf_id;
        bids.dst_tex = tex_cube;
        tc->cv->enc_blit_copy(enc, &bids, &bc);
    }
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, 120ull);

    bs_core_tex_stats_t st = {};
    CHECK(tc->dv->inspect_texture(tc->disp, tex2d, 0u, 0u, 0u, &st) == BS_CORE_OK, "inspect 2D f16 failed");
    CHECK(st.format_known == 1u && st.sampled_texels == 16u &&
          st.zero_texels == 4u && st.nan_texels == 1u && st.inf_texels == 1u && st.neg_texels == 2u,
          "2D f16 counts mismatch: known=%u samp=%u z=%u nan=%u inf=%u neg=%u",
          st.format_known, st.sampled_texels, st.zero_texels, st.nan_texels, st.inf_texels, st.neg_texels);
    CHECK(fabsf(st.min_rgba[0] - (-2.0f)) < 1e-3f && fabsf(st.max_rgba[0] - 4.0f) < 1e-3f &&
          fabsf(st.mean_rgba[0] - 2.0f) < 1e-3f,
          "2D f16 stats mismatch: min=%.3f max=%.3f mean=%.3f",
          st.min_rgba[0], st.max_rgba[0], st.mean_rgba[0]);

    CHECK(tc->dv->inspect_texture(tc->disp, tex3d, 0u, 0u, 2u, &st) == BS_CORE_OK, "inspect 3D z=2 failed");
    CHECK(st.format_known == 1u && st.depth == 4u && st.zero_texels == 0u &&
          fabsf(st.mean_rgba[0] - 2.0f) < 1e-3f && fabsf(st.mean_rgba[1] - 1.0f) < 1e-3f &&
          fabsf(st.mean_rgba[2] - 0.5f) < 1e-3f,
          "3D rgb9e5 z=2 mismatch: mean=(%.3f,%.3f,%.3f)",
          st.mean_rgba[0], st.mean_rgba[1], st.mean_rgba[2]);
    CHECK(tc->dv->inspect_texture(tc->disp, tex3d, 0u, 0u, 0u, &st) == BS_CORE_OK, "inspect 3D z=0 failed");
    CHECK(st.zero_texels == 16u, "3D z=0 expected 16 zeros, got %u", st.zero_texels);

    CHECK(tc->dv->inspect_texture(tc->disp, tex_cube, 0u, 0u, 3u, &st) == BS_CORE_OK, "inspect cube f=3 failed");
    CHECK(st.format_known == 1u && st.zero_texels == 0u &&
          fabsf(st.mean_rgba[0] - (128.0f / 255.0f)) < 1e-2f &&
          fabsf(st.mean_rgba[1] - 1.0f) < 1e-2f &&
          fabsf(st.mean_rgba[2] - (64.0f / 255.0f)) < 1e-2f,
          "cube face 3 mismatch: mean=(%.3f,%.3f,%.3f)",
          st.mean_rgba[0], st.mean_rgba[1], st.mean_rgba[2]);
    CHECK(tc->dv->inspect_texture(tc->disp, tex_cube, 0u, 0u, 0u, &st) == BS_CORE_OK, "inspect cube f=0 failed");
    CHECK(st.zero_texels == 16u, "cube face 0 expected 16 zeros, got %u", st.zero_texels);

    /* 3b. RGBA32Float raw uint32 stats (VT page-table pattern) + BC3 raw blocks */
    uint32_t f32_raw[4u * 4u * 4u];
    bs_mem_zero(NULL, f32_raw, sizeof(f32_raw));
    for (uint32_t i = 0u; i < 4u; i++) {
        f32_raw[i * 4u + 0u] = 0xFFFFFFFFu; f32_raw[i * 4u + 1u] = 0xFFFFFFFFu;
        f32_raw[i * 4u + 2u] = 0xFFFFFFFFu; f32_raw[i * 4u + 3u] = 0xFFFFFFFFu;
    }
    f32_raw[4u * 4u + 0u] = 0x12345678u; f32_raw[4u * 4u + 1u] = 0x9ABCDEF0u;
    f32_raw[4u * 4u + 2u] = 0x00000042u; f32_raw[4u * 4u + 3u] = 0x00000001u;
    core_test_buf_t b_raw = {};
    CHECK(core_test_buf_create(tc, sizeof(f32_raw), f32_raw, (uint32_t)sizeof(f32_raw), &b_raw) == 1, "raw u32 buf");
    bs_core_texture_desc_t td_raw = { 0u, 0u, 4u, 4u, 125u /* MTLPixelFormatRGBA32Float */, 1u, 1u, 1u };
    bs_tex_id tex_raw = tc->mv->create_tex(tc->res, &td_raw);
    CHECK(BS_TEX_ID_IS_VALID(tex_raw), "raw rgba32f tex");

    uint32_t bc3_raw[4u * 4u]; /* 8x8 BC3 = 2x2 = 4 blocks x 16 bytes */
    bs_mem_zero(NULL, bc3_raw, sizeof(bc3_raw));
    bc3_raw[4] = 0xFFFFFFFFu; bc3_raw[5] = 0xFFFFFFFFu; bc3_raw[6] = 0xFFFFFFFFu; bc3_raw[7] = 0xFFFFFFFFu;
    bc3_raw[8] = 0xCAFEBABEu; bc3_raw[9] = 0x01020304u; bc3_raw[10] = 0x55AA1122u; bc3_raw[11] = 0x00FF00FFu;
    bc3_raw[12] = 0x11111111u; bc3_raw[13] = 0x22222222u; bc3_raw[14] = 0x33333333u; bc3_raw[15] = 0x44444444u;
    core_test_buf_t b_bc = {};
    CHECK(core_test_buf_create(tc, sizeof(bc3_raw), bc3_raw, (uint32_t)sizeof(bc3_raw), &b_bc) == 1, "bc3 buf");
    bs_core_texture_desc_t td_bc = { 0u, 0u, 8u, 8u, 134u /* MTLPixelFormatBC3_RGBA */, 1u, 1u, 1u };
    bs_tex_id tex_bc = tc->mv->create_tex(tc->res, &td_bc);
    CHECK(BS_TEX_ID_IS_VALID(tex_bc), "bc3 tex");

    tc->cv->enc_begin(enc);
    {
        bs_core_blit_copy_t bc = {};
        bc.copy_kind = 2u; bc.width = 4u; bc.height = 4u; bc.bytes_per_row = 64u;
        bs_core_cmd_blit_ids_t bids1 = {};
        bids1.src_buf = b_raw.buf_id; bids1.dst_tex = tex_raw;
        tc->cv->enc_blit_copy(enc, &bids1, &bc);

        bs_core_blit_copy_t bc2 = {};
        bc2.copy_kind = 2u; bc2.width = 8u; bc2.height = 8u; bc2.bytes_per_row = 32u;
        bs_core_cmd_blit_ids_t bids2 = {};
        bids2.src_buf = b_bc.buf_id; bids2.dst_tex = tex_bc;
        tc->cv->enc_blit_copy(enc, &bids2, &bc2);
    }
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, 121ull);

    CHECK(tc->dv->inspect_texture(tc->disp, tex_raw, 0u, 0u, 0u, &st) == BS_CORE_OK, "inspect rgba32f raw failed");
    CHECK(st.format_known == 1u && st.is_bc_raw == 0u &&
          st.raw_nonzero_units == 5u && st.raw_allones_units == 4u &&
          st.raw_sample_u32[0] == 0x12345678u && st.raw_sample_u32[1] == 0x9ABCDEF0u &&
          st.raw_sample_u32[2] == 0x00000042u && st.raw_sample_u32[3] == 0x00000001u,
          "rgba32f raw mismatch: nz=%u ff=%u u32=[0x%08x,0x%08x,0x%08x,0x%08x]",
          st.raw_nonzero_units, st.raw_allones_units,
          st.raw_sample_u32[0], st.raw_sample_u32[1], st.raw_sample_u32[2], st.raw_sample_u32[3]);

    CHECK(tc->dv->inspect_texture(tc->disp, tex_bc, 0u, 0u, 0u, &st) == BS_CORE_OK, "inspect bc3 raw failed");
    CHECK(st.format_known == 1u && st.is_bc_raw == 1u &&
          st.sampled_texels == 4u && st.zero_texels == 1u &&
          st.raw_nonzero_units == 3u && st.raw_allones_units == 1u &&
          st.raw_sample_u32[0] == 0xCAFEBABEu && st.raw_sample_u32[1] == 0x01020304u &&
          st.raw_sample_u32[2] == 0x55AA1122u && st.raw_sample_u32[3] == 0x00FF00FFu,
          "bc3 raw mismatch: bc=%u samp=%u z=%u nz=%u ff=%u u32=[0x%08x,0x%08x]",
          st.is_bc_raw, st.sampled_texels, st.zero_texels, st.raw_nonzero_units, st.raw_allones_units,
          st.raw_sample_u32[0], st.raw_sample_u32[1]);

    /* 4. Capture manager lifecycle (safe whether METAL_CAPTURE_ENABLED is 0 or 1) */
    CHECK(tc->dv->capture_end(tc->disp) == BS_CORE_OK, "idle capture_end failed");
    int cap_rc = tc->dv->capture_begin(tc->disp, "/tmp/bs_test_capture_unit.gputrace");
    CHECK(cap_rc == BS_CORE_OK || cap_rc == BS_CORE_ERR_DEVICE,
          "unexpected capture_begin rc=%d", cap_rc);
    if (cap_rc == BS_CORE_OK) {
        CHECK(tc->dv->capture_begin(tc->disp, "/tmp/bs_test_capture_unit.gputrace") == BS_CORE_ERR_INVALID,
              "double capture_begin should fail");
        CHECK(tc->dv->capture_end(tc->disp) == BS_CORE_OK, "capture_end failed");
        [[NSFileManager defaultManager] removeItemAtPath:@"/tmp/bs_test_capture_unit.gputrace" error:nil];
    }

    printf("  [PASS] T_LIVE_INSPECT_AND_CAPTURE_GPU (2D-f16 + 3D-RGB9E5 z=2 + Cube f=3 + Capture)\n");
    return 0;
}

static int test_f6_lib_slot_wrap_while_pso_waits_gpu(core_test_ctx_t *tc) {
    bs_core_shader_build_stats_t s0 = {};
    tc->sv->get_build_stats(tc->sh, &s0);

    bs_core_pso_desc_t pd = {};
    pd.color_format = BS_CORE_FMT_RGBA8_UNORM;
    pd.sample_count = 1u;
    snprintf(pd.vs_entry, sizeof(pd.vs_entry), "f6_vs");
    snprintf(pd.fs_entry, sizeof(pd.fs_entry), "f6_fs");

    /* Case A: vlib ready before submit_pso(vlib, flib); vlib is destroyed & slot wraps to gen+1 while PSO awaits flib */
    bs_lib_id vlib_a = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                          test_core_render_f6_vs_air_bytes(), test_core_render_f6_vs_air_len());
    CHECK(BS_LIB_ID_IS_VALID(vlib_a), "f6 A vs1");
    tc->sv->flush_compiles(tc->sh);
    tc->sv->drain_compiled(tc->sh);
    CHECK(tc->sv->is_lib_ready(tc->sh, vlib_a) == 1, "f6 A vs1 not ready");

    bs_lib_id flib_a = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                          test_core_render_f6_fs_air_bytes(), test_core_render_f6_fs_air_len());
    CHECK(BS_LIB_ID_IS_VALID(flib_a), "f6 A fs1");
    bs_pso_id pso_a = tc->sv->submit_pso(tc->sh, &pd, vlib_a, flib_a, NULL, 0u, NULL, 0u);
    CHECK(BS_PSO_ID_IS_VALID(pso_a), "f6 A pso");

    tc->sv->destroy_lib(tc->sh, vlib_a, 0ull);
    bs_lib_id vlib_a2 = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                           test_core_render_f6_vs2_air_bytes(), test_core_render_f6_vs2_air_len());
    CHECK(BS_LIB_ID_IS_VALID(vlib_a2), "f6 A vs2");
    CHECK((vlib_a2.raw & 0xFFFFFFFFull) == (vlib_a.raw & 0xFFFFFFFFull) &&
          (vlib_a2.raw >> 32) > (vlib_a.raw >> 32), "f6 A slot did not wrap");
    tc->sv->flush_compiles(tc->sh);
    tc->sv->drain_compiled(tc->sh);
    CHECK(tc->sv->is_lib_ready(tc->sh, vlib_a2) == 1, "f6 A vs2 not ready");
    CHECK(tc->sv->is_pso_ready(tc->sh, pso_a) == 1,
          "f6 A: PSO failed after vlib wrapped to gen+1 while waiting on flib");

    /* Case B: PSO submitted while vlib compiles; vlib finishes, then wraps to gen+1 before flib completes */
    bs_lib_id vlib_b = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                          test_core_render_f6_vs_air_bytes(), test_core_render_f6_vs_air_len());
    bs_lib_id flib_b = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                          test_core_render_f6_fs_air_bytes(), test_core_render_f6_fs_air_len());
    CHECK(BS_LIB_ID_IS_VALID(vlib_b) && BS_LIB_ID_IS_VALID(flib_b), "f6 B libs");
    bs_pso_id pso_b = tc->sv->submit_pso(tc->sh, &pd, vlib_b, flib_b, NULL, 0u, NULL, 0u);
    CHECK(BS_PSO_ID_IS_VALID(pso_b), "f6 B pso");
    for (int it = 0; it < 2000 && !tc->sv->is_lib_ready(tc->sh, vlib_b); it++) {
        tc->sv->drain_compiled(tc->sh);
        struct timespec ts = { 0, 1000000L };
        nanosleep(&ts, NULL);
    }
    CHECK(tc->sv->is_lib_ready(tc->sh, vlib_b) == 1, "f6 B vs1 not ready");

    tc->sv->destroy_lib(tc->sh, vlib_b, 0ull);
    bs_lib_id vlib_b2 = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                           test_core_render_f6_vs2_air_bytes(), test_core_render_f6_vs2_air_len());
    CHECK(BS_LIB_ID_IS_VALID(vlib_b2), "f6 B vs2");
    CHECK((vlib_b2.raw & 0xFFFFFFFFull) == (vlib_b.raw & 0xFFFFFFFFull) &&
          (vlib_b2.raw >> 32) > (vlib_b.raw >> 32), "f6 B slot did not wrap");
    tc->sv->flush_compiles(tc->sh);
    tc->sv->drain_compiled(tc->sh);
    CHECK(tc->sv->is_lib_ready(tc->sh, vlib_b2) == 1, "f6 B vs2 not ready");
    CHECK(tc->sv->is_pso_ready(tc->sh, pso_b) == 1,
          "f6 B: PSO failed after vlib wrapped to gen+1 while waiting on flib");

    bs_core_shader_build_stats_t s1 = {};
    tc->sv->get_build_stats(tc->sh, &s1);
    CHECK(s1.pso_compile_failed == s0.pso_compile_failed,
          "f6: unexpected pso_compile_failed delta=%llu",
          (unsigned long long)(s1.pso_compile_failed - s0.pso_compile_failed));

    printf("  [PASS] T_F6_LIB_SLOT_WRAP_WHILE_PSO_WAITS_GPU (Case A & B retained vlib across wrap)\n");
    return 0;
}

static int test_slice33b_core_p0_regressions_gpu(core_test_ctx_t *tc) {
    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    CHECK(enc != NULL, "s33b: primary_enc NULL");
    bs_tex_id no_tex = { 0ull };
    int failures = 0;
    uint64_t fn = 900ull;

    /* 1. Stale-gen tex->tex blit, buf->buf blit, and copy_tex_bounce MUST be rejected */
    bs_tex_id src_tex2 = { 0ull };
    bs_tex_id dst_tex  = { 0ull };
    core_test_buf_t dst_buf = {};
    {
        bs_core_texture_desc_t td = {};
        td.width = 4u; td.height = 4u; td.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
        td.mip_levels = 1u; td.sample_count = 1u; td.usage_flags = 3u; /* ShaderRead | RenderTarget */

        bs_tex_id src_tex1 = tc->mv->create_tex(tc->res, &td);
        dst_tex            = tc->mv->create_tex(tc->res, &td);
        bs_tex_id bnc_tex  = tc->mv->create_tex(tc->res, &td);
        CHECK(BS_TEX_ID_IS_VALID(src_tex1) && BS_TEX_ID_IS_VALID(dst_tex) && BS_TEX_ID_IS_VALID(bnc_tex),
              "s33b: create tex gen1");

        /* Clear src_tex1=RED, dst_tex=GREEN, bnc_tex=GREEN */
        tc->cv->enc_begin(enc);
        bs_core_pass_desc_t pd = {};
        pd.load_action = BS_CORE_LOAD_CLEAR; pd.store_action = BS_CORE_STORE_STORE;
        pd.clear_rgba[0] = 1.0f; pd.clear_rgba[1] = 0.0f; pd.clear_rgba[2] = 0.0f; pd.clear_rgba[3] = 1.0f;
        core_test_enc_begin_pass_tex(tc, enc, &pd, src_tex1, no_tex); tc->cv->enc_end_pass(enc);
        pd.clear_rgba[0] = 0.0f; pd.clear_rgba[1] = 1.0f; pd.clear_rgba[2] = 0.0f; pd.clear_rgba[3] = 1.0f;
        core_test_enc_begin_pass_tex(tc, enc, &pd, dst_tex, no_tex);  tc->cv->enc_end_pass(enc);
        core_test_enc_begin_pass_tex(tc, enc, &pd, bnc_tex, no_tex);  tc->cv->enc_end_pass(enc);
        tc->cv->enc_end(enc);
        core_test_commit_wait(tc, enc, ++fn);

        /* Destroy src_tex1 and recreate on the same slot at gen+1, cleared to BLUE */
        tc->mv->destroy_tex(tc->res, src_tex1, fn);
        core_test_reap(tc, fn);
        src_tex2 = tc->mv->create_tex(tc->res, &td);
        CHECK(BS_TEX_ID_IS_VALID(src_tex2) &&
              (src_tex2.raw & 0xFFFFFFFFull) == (src_tex1.raw & 0xFFFFFFFFull) &&
              (src_tex2.raw >> 32) > (src_tex1.raw >> 32), "s33b: src tex gen wrap failed");

        tc->cv->enc_begin(enc);
        pd.clear_rgba[0] = 0.0f; pd.clear_rgba[1] = 0.0f; pd.clear_rgba[2] = 1.0f; pd.clear_rgba[3] = 1.0f;
        core_test_enc_begin_pass_tex(tc, enc, &pd, src_tex2, no_tex); tc->cv->enc_end_pass(enc);

        /* Issue stale-gen src_tex1 tex->tex blit and bounce copy -> MUST be ignored/rejected */
        bs_core_blit_copy_t stale_t2t = {};
        stale_t2t.copy_kind = 3u;
        stale_t2t.width = 4u; stale_t2t.height = 4u;
        bs_core_cmd_blit_ids_t stale_bids = {};
        stale_bids.src_tex = src_tex1;
        stale_bids.dst_tex = dst_tex;
        tc->cv->enc_blit_copy(enc, &stale_bids, &stale_t2t);

        bs_core_tex_bounce_t stale_tb = {};
        stale_tb.src_w = 4u; stale_tb.src_h = 4u;
        stale_tb.dst_w = 4u; stale_tb.dst_h = 4u;
        stale_tb.bytes_per_row = 16u; stale_tb.byte_size = 64u;
        int bounce_rc = tc->cv->enc_copy_tex_bounce(enc, src_tex1, bnc_tex, &stale_tb);
        if (bounce_rc != BS_CORE_ERR_INVALID) {
            fprintf(stderr, "[REPRO-FAIL] s33b: stale-gen copy_tex_bounce returned %d (expected BS_CORE_ERR_INVALID)\n", bounce_rc);
            failures++;
        }

        tc->cv->enc_end(enc);
        core_test_commit_wait(tc, enc, ++fn);

        uint8_t px_dst[64] = {}, px_bnc[64] = {};
        CHECK(tc->cv->readback_texture(tc->cmd, dst_tex, 0u, 0u, 0u, 4u, 4u, 16u, px_dst, sizeof(px_dst)) == BS_CORE_OK,
              "s33b: rb dst");
        CHECK(tc->cv->readback_texture(tc->cmd, bnc_tex, 0u, 0u, 0u, 4u, 4u, 16u, px_bnc, sizeof(px_bnc)) == BS_CORE_OK,
              "s33b: rb bnc");
        if (!(px_dst[0] == 0u && px_dst[1] == 255u && px_dst[2] == 0u)) {
            fprintf(stderr, "[REPRO-FAIL] s33b: stale-gen tex->tex blit overwrote dst with (%u,%u,%u,%u) instead of staying GREEN\n",
                    px_dst[0], px_dst[1], px_dst[2], px_dst[3]);
            failures++;
        }
        if (!(px_bnc[0] == 0u && px_bnc[1] == 255u && px_bnc[2] == 0u)) {
            fprintf(stderr, "[REPRO-FAIL] s33b: stale-gen bounce overwrote dst with (%u,%u,%u,%u) instead of staying GREEN\n",
                    px_bnc[0], px_bnc[1], px_bnc[2], px_bnc[3]);
            failures++;
        }

        /* Positive check: live src_tex2 tex->tex blit and bounce copy MUST succeed */
        tc->cv->enc_begin(enc);
        bs_core_cmd_blit_ids_t live_bids = {};
        live_bids.src_tex = src_tex2;
        live_bids.dst_tex = dst_tex;
        tc->cv->enc_blit_copy(enc, &live_bids, &stale_t2t);
        CHECK(tc->cv->enc_copy_tex_bounce(enc, src_tex2, bnc_tex, &stale_tb) == BS_CORE_OK,
              "s33b: live copy_tex_bounce failed");
        tc->cv->enc_end(enc);
        core_test_commit_wait(tc, enc, ++fn);
        CHECK(tc->cv->readback_texture(tc->cmd, dst_tex, 0u, 0u, 0u, 4u, 4u, 16u, px_dst, sizeof(px_dst)) == BS_CORE_OK,
              "s33b: rb live dst");
        CHECK(tc->cv->readback_texture(tc->cmd, bnc_tex, 0u, 0u, 0u, 4u, 4u, 16u, px_bnc, sizeof(px_bnc)) == BS_CORE_OK,
              "s33b: rb live bnc");
        CHECK(px_dst[0] == 0u && px_dst[1] == 0u && px_dst[2] == 255u, "s33b: valid live tex->tex failed");
        CHECK(px_bnc[0] == 0u && px_bnc[1] == 0u && px_bnc[2] == 255u, "s33b: valid live bounce failed");

        /* Stale-gen buf->buf blit MUST be rejected */
        uint32_t v1[16], v2[16], vdst[16];
        for (uint32_t i = 0u; i < 16u; i++) { v1[i] = 0x11111111u; v2[i] = 0x22222222u; vdst[i] = 0xAAAAAAAAu; }
        core_test_buf_t src_b1 = {}, src_b2 = {};
        CHECK(core_test_buf_create(tc, 64u, v1, 64u, &src_b1) == 1, "s33b: src_b1");
        bs_buf_id stale_b1_id = src_b1.buf_id;
        core_test_buf_destroy(tc, &src_b1, fn);
        core_test_reap(tc, fn);
        CHECK(core_test_buf_create(tc, 64u, v2, 64u, &src_b2) == 1, "s33b: src_b2");
        CHECK((src_b2.buf_id.raw & 0xFFFFFFFFull) == (stale_b1_id.raw & 0xFFFFFFFFull) &&
              (src_b2.buf_id.raw >> 32) > (stale_b1_id.raw >> 32), "s33b: src buf gen wrap failed");
        CHECK(core_test_buf_create(tc, 64u, vdst, 64u, &dst_buf) == 1, "s33b: dst_buf");

        tc->cv->enc_begin(enc);
        bs_core_blit_copy_t stale_b2b = {};
        stale_b2b.copy_kind = 0u;
        stale_b2b.byte_size = 64u;
        bs_core_cmd_blit_ids_t b2b_ids = {};
        b2b_ids.src_buf = stale_b1_id;
        b2b_ids.dst_buf = dst_buf.buf_id;
        tc->cv->enc_blit_copy(enc, &b2b_ids, &stale_b2b);
        tc->cv->enc_end(enc);
        core_test_commit_wait(tc, enc, ++fn);
        const uint32_t *got_b = (const uint32_t *)dst_buf.cpu;
        CHECK(got_b != NULL, "s33b: dst_buf contents NULL");
        if (got_b[0] != 0xAAAAAAAAu) {
            fprintf(stderr, "[REPRO-FAIL] s33b: stale-gen buf->buf blit overwrote dst with 0x%08x (expected 0xAAAAAAAA)\n", got_b[0]);
            failures++;
        }
    }

    /* 2. Checked-arithmetic overflow & bounds checks across enc_compute / RT / ML / IO / FX */
    {
        /* 2a. enc_upload_buffer wraparound/OOB */
        uint32_t dummy[16] = {};
        int rc_up_wrap = tc->cv->enc_upload_buffer(enc, dst_buf.buf_id, 0xFFFFFFF0u, dummy, 32u);
        if (rc_up_wrap != BS_CORE_ERR_INVALID) {
            fprintf(stderr, "[REPRO-FAIL] s33b: enc_upload_buffer wrap returned %d\n", rc_up_wrap);
            failures++;
        }

        /* 2b. copy_tex_bounce overflow (bytes_per_row * src_h > byte_size / u32 wrap) */
        bs_core_tex_bounce_t ovf_tb = {};
        ovf_tb.src_w = 4u; ovf_tb.src_h = 4u;
        ovf_tb.dst_w = 4u; ovf_tb.dst_h = 4u;
        ovf_tb.bytes_per_row = 0x80000000u; ovf_tb.byte_size = 64u;
        int rc_bnc_ovf = tc->cv->enc_copy_tex_bounce(enc, src_tex2, dst_tex, &ovf_tb);
        if (rc_bnc_ovf != BS_CORE_ERR_INVALID) {
            fprintf(stderr, "[REPRO-FAIL] s33b: copy_tex_bounce overflow returned %d (expected BS_CORE_ERR_INVALID)\n", rc_bnc_ovf);
            failures++;
        }

        /* 2c. RT write_compacted_size & write_instances 64-bit wraparound + create_buf_tex OOB */
        bs_as_id probe_as = tc->rv->create_as(tc->res, 1024ull);
        CHECK(BS_AS_ID_IS_VALID(probe_as), "s33b: probe_as failed");
        int rc_rt_wrap = tc->cv->enc_rt_write_compacted_size(enc, probe_as, dst_buf.buf_id, UINT64_MAX - 4ull);
        if (rc_rt_wrap != BS_CORE_ERR_INVALID) {
            fprintf(stderr, "[REPRO-FAIL] s33b: enc_rt_write_compacted_size wrap returned %d (expected BS_CORE_ERR_INVALID)\n", rc_rt_wrap);
            failures++;
        }
        tc->rv->destroy_as(tc->res, probe_as, fn);
        bs_core_rt_instance_ids_t dummy_inst = {};
        int rc_rti_wrap = tc->rv->rt_write_instances(tc->res, dst_buf.buf_id, UINT64_MAX - 32ull, &dummy_inst, 1u);
        if (rc_rti_wrap != BS_CORE_ERR_INVALID) {
            fprintf(stderr, "[REPRO-FAIL] s33b: rt_write_instances wrap returned %d (expected BS_CORE_ERR_INVALID)\n", rc_rti_wrap);
            failures++;
        }
        bs_core_buf_tex_desc_t oob_btd = {};
        oob_btd.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
        oob_btd.byte_offset = 1024u; oob_btd.texel_count = 4u;
        bs_tex_id oob_bt = tc->rv->create_buf_tex(tc->res, dst_buf.buf_id, &oob_btd);
        if (BS_TEX_ID_IS_VALID(oob_bt)) {
            fprintf(stderr, "[REPRO-FAIL] s33b: create_buf_tex OOB unexpectedly succeeded\n");
            failures++;
        }

        /* 2d. ML tensor stride signed multiplication overflow */
        bs_core_tensor_desc_t ovf_td = {};
        ovf_td.data_type = BS_CORE_TENSOR_DTYPE_FLOAT32;
        ovf_td.rank = 2u;
        ovf_td.dims[0] = INT64_MAX / 2;
        ovf_td.dims[1] = 4;
        bs_core_size_align_t ml_sa = {};
        int rc_ml_ovf = tc->rv->tensor_size_align(tc->res, &ovf_td, &ml_sa);
        if (rc_ml_ovf != BS_CORE_ERR_INVALID) {
            fprintf(stderr, "[REPRO-FAIL] s33b: tensor_size_align overflow returned %d (expected BS_CORE_ERR_INVALID)\n", rc_ml_ovf);
            failures++;
        }

        /* 2e. Async IO load_buffer OOB & 64-bit offset wraparound */
        const char *io_tmp = "/tmp/bs_s33b_io_probe.bin";
        FILE *fp = fopen(io_tmp, "wb");
        CHECK(fp != NULL, "s33b: fopen tmp");
        uint32_t io_words[32] = {};
        fwrite(io_words, 1u, sizeof(io_words), fp);
        fclose(fp);
        bs_io_file_id fid = tc->rv->io_open_file(tc->res, io_tmp);
        CHECK(BS_IO_FILE_ID_IS_VALID(fid), "s33b: io_open_file");
        int rc_io_oob = tc->rv->io_load_buffer(tc->res, fid, 0ull, dst_buf.buf_id, 64ull, 32ull);
        if (rc_io_oob != BS_CORE_ERR_INVALID) {
            fprintf(stderr, "[REPRO-FAIL] s33b: io_load_buffer OOB returned %d (expected BS_CORE_ERR_INVALID)\n", rc_io_oob);
            failures++;
        }
        int rc_io_wrap = tc->rv->io_load_buffer(tc->res, fid, 0ull, dst_buf.buf_id, UINT64_MAX - 16ull, 32ull);
        if (rc_io_wrap != BS_CORE_ERR_INVALID) {
            fprintf(stderr, "[REPRO-FAIL] s33b: io_load_buffer wrap returned %d (expected BS_CORE_ERR_INVALID)\n", rc_io_wrap);
            failures++;
        }
        tc->rv->io_destroy_file(tc->res, fid, fn);
        remove(io_tmp);

        /* 2f. MetalFX reconcile failure MUST propagate error instead of encoding stale scaler */
        bs_core_caps_t caps = {};
        tc->rv->get_caps(tc->res, &caps);
        if (caps.flags & BS_CORE_CAP_METALFX_SPATIAL) {
            bs_core_texture_desc_t ftd = {};
            ftd.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
            ftd.mip_levels = 1u; ftd.sample_count = 1u; ftd.usage_flags = 7u; /* Read|RT|Write */
            ftd.width = 64u; ftd.height = 64u;
            bs_tex_id fx_in = tc->mv->create_tex(tc->res, &ftd);
            CHECK(BS_TEX_ID_IS_VALID(fx_in), "s33b: fx in tex");
            /* Unsupported output format (D32_FLOAT) causes MetalFX spatial reconcile to fail! */
            ftd.width = 128u; ftd.height = 128u;
            ftd.pixel_format = BS_CORE_FMT_D32_FLOAT; ftd.usage_flags = 3u;
            bs_tex_id fx_bad_out = tc->mv->create_tex(tc->res, &ftd);
            CHECK(BS_TEX_ID_IS_VALID(fx_bad_out), "s33b: fx bad out tex");

            bs_core_fx_desc_t fd = {};
            fd.kind = BS_CORE_FX_SPATIAL;
            fd.input_w = 64u; fd.input_h = 64u;
            fd.output_w = 128u; fd.output_h = 128u;
            fd.color_format = BS_CORE_FMT_RGBA8_UNORM;
            fd.output_format = BS_CORE_FMT_RGBA8_UNORM;
            bs_fx_id fx_id = tc->pv->fx_create(tc->pol, &fd);
            CHECK(BS_FX_ID_IS_VALID(fx_id), "s33b: fx create");

            tc->cv->enc_begin(enc);
            bs_core_polish_fx_ids_t fids = {};
            fids.color_id  = fx_in;
            fids.output_id = fx_bad_out;
            bs_core_fx_encode_t fe = {};
            int rc_fx = tc->pv->fx_encode(tc->pol, enc, fx_id, &fids, &fe);
            if (rc_fx == BS_CORE_OK) {
                fprintf(stderr, "[REPRO-FAIL] s33b: fx_encode returned BS_CORE_OK despite failed reconcile!\n");
                failures++;
            }
            tc->cv->enc_end(enc);
            tc->pv->fx_destroy(tc->pol, fx_id, fn);
        }

        /* 2g. tex->buf and buf->tex OOB buffer bounds MUST be rejected cleanly before Metal encode */
        {
            bs_core_texture_desc_t t16 = {};
            t16.width = 16u; t16.height = 16u;
            t16.pixel_format = BS_CORE_FMT_RGBA8_UNORM; t16.mip_levels = 1u; t16.sample_count = 1u; t16.usage_flags = 3u;
            bs_tex_id tex16 = tc->mv->create_tex(tc->res, &t16);
            CHECK(BS_TEX_ID_IS_VALID(tex16), "s33b: 16x16 tex");

            /* Clear tex16 to GREEN, then attempt OOB buf(64B)->tex(1024B) & tex(1024B)->buf(64B) */
            tc->cv->enc_begin(enc);
            bs_core_pass_desc_t pd = {};
            pd.load_action = BS_CORE_LOAD_CLEAR; pd.store_action = BS_CORE_STORE_STORE;
            pd.clear_rgba[1] = 1.0f; pd.clear_rgba[3] = 1.0f;
            core_test_enc_begin_pass_tex(tc, enc, &pd, tex16, no_tex); tc->cv->enc_end_pass(enc);

            bs_core_blit_copy_t oob_b2t = {};
            oob_b2t.copy_kind = 2u;
            oob_b2t.src_offset = 0xFFFFFFF0u; /* wraps 32-bit! */
            oob_b2t.width = 4u; oob_b2t.height = 4u; oob_b2t.bytes_per_row = 16u;
            bs_core_cmd_blit_ids_t b2t_ids = {};
            b2t_ids.src_buf = dst_buf.buf_id;
            b2t_ids.dst_tex = tex16;
            tc->cv->enc_blit_copy(enc, &b2t_ids, &oob_b2t);

            bs_core_blit_copy_t oob_t2b = {};
            oob_t2b.copy_kind = 1u;
            oob_t2b.dst_offset = 0u;
            oob_t2b.width = 16u; oob_t2b.height = 16u; oob_t2b.bytes_per_row = 64u; /* 1024 > 64! */
            bs_core_cmd_blit_ids_t t2b_ids = {};
            t2b_ids.src_tex = tex16;
            t2b_ids.dst_buf = dst_buf.buf_id;
            tc->cv->enc_blit_copy(enc, &t2b_ids, &oob_t2b);
            tc->cv->enc_end(enc);
            if (failures == 0) {
                core_test_commit_wait(tc, enc, ++fn);
            }
        }
    }

    if (failures > 0) {
        fprintf(stderr, "[FAIL] test_slice33b_core_p0_regressions_gpu: %d reproducer check(s) failed\n", failures);
        return 1;
    }
    printf("  [PASS] T_SLICE33B_CORE_P0_REGRESSIONS_GPU (stale-gen blits, overflow/bounds, RT/ML/IO/FX reconcile)\n");
    return 0;
}

struct t2_pthread_stress_arg {
    core_test_ctx_t *tc;
    uint32_t         surface_presents;
    int              failures;
};

static void t2_present_surface_cb(void *ctx, void *iosurface_ref, uint32_t w, uint32_t h, uint32_t is_edr) {
    (void)iosurface_ref; (void)w; (void)h; (void)is_edr;
    t2_pthread_stress_arg *a = (t2_pthread_stress_arg *)ctx;
    if (a) __atomic_fetch_add(&a->surface_presents, 1u, __ATOMIC_RELAXED);
}

static void *t2_raw_pthread_worker(void *arg) {
    /* Deliberately NO outer @autoreleasepool — simulates raw Wine/FEX worker pthread! */
    t2_pthread_stress_arg *a = (t2_pthread_stress_arg *)arg;
    core_test_ctx_t *tc = a->tc;
    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    if (!enc) { a->failures++; return NULL; }

    /* Create render target + FX output target */
    bs_core_texture_desc_t rt = {};
    rt.width = 64u; rt.height = 64u;
    rt.pixel_format = BS_CORE_FMT_BGRA8_UNORM; rt.mip_levels = 1u; rt.sample_count = 1u; rt.usage_flags = 3u;
    bs_tex_id rt600 = tc->mv->create_tex(tc->res, &rt);
    if (!BS_TEX_ID_IS_VALID(rt600)) { a->failures++; return NULL; }
    rt.width = 128u; rt.height = 128u; rt.usage_flags = 3u | 4u;
    bs_tex_id rt601 = tc->mv->create_tex(tc->res, &rt);
    if (!BS_TEX_ID_IS_VALID(rt601)) { a->failures++; return NULL; }

    /* 9 overwritten present_copy calls (>8 flip_mag chambers) before commit -> must NOT strand flip_busy[]! */
    uint64_t fn = 1ull;
    tc->cv->enc_begin(enc);
    for (uint32_t i = 0u; i < 9u; i++) {
        tc->dv->present_copy(tc->disp, enc, rt600, fn);
    }
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, fn + 1ull); /* mismatched frame_n also must release pending flip_busy! */
    fn += 2ull;
    uint32_t pres_before = __atomic_load_n(&a->surface_presents, __ATOMIC_ACQUIRE);

    /* 510 more off-main-thread render passes + presents: MUST still present (proves 0 flip_busy stranding)! */
    bs_tex_id no_tex = { 0ull };
    for (uint32_t i = 0u; i < 510u; i++) {
        tc->cv->enc_begin(enc);
        bs_core_pass_desc_t pd = {};
        pd.load_action = BS_CORE_LOAD_CLEAR; pd.store_action = BS_CORE_STORE_STORE;
        pd.clear_rgba[0] = 0.25f; pd.clear_rgba[3] = 1.0f;
        core_test_enc_begin_pass_tex(tc, enc, &pd, rt600, no_tex);
        tc->cv->enc_end_pass(enc);
        tc->dv->present_copy(tc->disp, enc, rt600, fn);
        tc->cv->enc_end(enc);
        tc->dv->commit_encoders(tc->disp, &enc, 1u, fn++);
    }
    tc->yv->wait_idle(tc->sync, 5000u);
    if (__atomic_load_n(&a->surface_presents, __ATOMIC_ACQUIRE) <= pres_before) {
        fprintf(stderr, "FAIL T2_FLIP_BUSY_STRAND: surface_presents stuck at %u after 10 double present_copy!\n",
                pres_before);
        a->failures++;
    }

    /* 64 off-main-thread library installs + flush + destroy (tests @autoreleasepool + compile_libs clear) */
    bs_lib_id libs[64] = {};
    for (uint32_t i = 0u; i < 64u; i++) {
        libs[i] = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                     test_core_render_air_bytes(), test_core_render_air_len());
        if (!BS_LIB_ID_IS_VALID(libs[i])) {
            a->failures++;
            break;
        }
    }
    tc->sv->flush_compiles(tc->sh);
    for (uint32_t i = 0u; i < 64u; i++) {
        if (BS_LIB_ID_IS_VALID(libs[i])) tc->sv->destroy_lib(tc->sh, libs[i], fn);
    }

    /* MetalFX spatial encode + destroy target textures + wait_idle */
    bs_core_caps_t caps = {};
    tc->rv->get_caps(tc->res, &caps);
    if (caps.flags & BS_CORE_CAP_METALFX_SPATIAL) {
        bs_core_fx_desc_t fd = {};
        fd.kind = BS_CORE_FX_SPATIAL;
        fd.input_w = 64u; fd.input_h = 64u; fd.output_w = 128u; fd.output_h = 128u;
        fd.color_format = BS_CORE_FMT_BGRA8_UNORM; fd.output_format = BS_CORE_FMT_BGRA8_UNORM;
        bs_fx_id fx_id = tc->pv->fx_create(tc->pol, &fd);
        if (BS_FX_ID_IS_VALID(fx_id)) {
            tc->cv->enc_begin(enc);
            bs_core_polish_fx_ids_t fids = {};
            fids.color_id  = rt600;
            fids.output_id = rt601;
            bs_core_fx_encode_t fe = {};
            (void)tc->pv->fx_encode(tc->pol, enc, fx_id, &fids, &fe);
            tc->cv->enc_end(enc);
            core_test_commit_wait(tc, enc, fn++);
            tc->pv->fx_destroy(tc->pol, fx_id, fn);
        }
    }

    /* Force ICB grow (>65536 commands -> 131072) so old ICB + icb_arg retire through core_resource */
    const uint32_t kBigDraws = 70000u;
    core_test_buf_t ibuf = {};
    if (core_test_buf_create(tc, (uint64_t)kBigDraws * 16u, NULL, 0u, &ibuf) == 1) {
        if (ibuf.cpu) bs_mem_zero(NULL, ibuf.cpu, (size_t)kBigDraws * 16u);
        bs_buf_id no_buf = { 0ull };
        tc->cv->enc_begin(enc);
        bs_core_draw_indirect_t di = {};
        di.prim_type = BS_CORE_PRIM_TRIANGLE | BS_CORE_DRAW_IND_PREPASS_BIT | BS_CORE_DRAW_IND_NO_DRAW_ID_BIT;
        di.draw_count = 16u; di.stride = 16u;
        tc->cv->enc_draw_indirect(enc, ibuf.buf_id, no_buf, &di); /* init at 65536 */
        di.draw_count = kBigDraws;
        tc->cv->enc_draw_indirect(enc, ibuf.buf_id, no_buf, &di); /* grow to 131072! */
        tc->cv->enc_end(enc);
        core_test_commit_wait(tc, enc, fn++);
        core_test_buf_destroy(tc, &ibuf, fn);
    }

    tc->mv->destroy_tex(tc->res, rt600, fn);
    tc->mv->destroy_tex(tc->res, rt601, fn);
    tc->yv->wait_idle(tc->sync, 5000u);
    tc->mv->reap_retired(tc->res, fn);
    return NULL;
}

static int test_slice_t2_raw_pthread_steady_state_gpu(void) {
    t2_pthread_stress_arg arg = {};
    bs_core_create_info_t ci = {};
    ci.present_surface_cb  = t2_present_surface_cb;
    ci.present_surface_ctx = &arg;
    core_test_ctx_t tc = {};
    CHECK(core_test_init(&tc, &ci) == 1, "t2: core_test_init failed");
    arg.tc = &tc;

    pthread_t th;
    CHECK(pthread_create(&th, NULL, t2_raw_pthread_worker, &arg) == 0, "t2: pthread_create failed");
    pthread_join(th, NULL);
    core_test_destroy(&tc);

    CHECK(arg.failures == 0, "t2: raw pthread stress had %d failures", arg.failures);
    CHECK(arg.surface_presents > 0u, "t2: expected IOSurface presents > 0 (flip_busy chamber stranded?)");
    printf("  [PASS] T_SLICE_T2_RAW_PTHREAD_STEADY_STATE_GPU (520 passes, %u surface presents, 64 libs, FX, ICB grow)\n",
           arg.surface_presents);
    return 0;
}

static int test_rt_extended_limits_and_inline_cache_gpu(core_test_ctx_t *tc) {
    /* 1. RT pool > 256 concurrent AS handles, 12 BLAS geometries (>8), Float3 + 3x4 row-major transform */
    float verts[9]  = { 0.0f, 0.0f, 0.0f,  2.0f, 0.0f, 0.0f,  0.0f, 2.0f, 0.0f };
    float xform[12] = { 1.0f, 0.0f, 0.0f, 0.0f,  0.0f, 1.0f, 0.0f, 0.0f,  0.0f, 0.0f, 1.0f, 2.0f };
    core_test_buf_t vb = {}, xb = {};
    CHECK(core_test_buf_create(tc, sizeof(verts), verts, sizeof(verts), &vb) == 1, "rt ext vb failed");
    CHECK(core_test_buf_create(tc, sizeof(xform), xform, sizeof(xform), &xb) == 1, "rt ext xf failed");

    bs_core_rt_build_ids_t bd = {};
    bd.geom_count = 12u;
    for (uint32_t i = 0u; i < 12u; i++) {
        bd.geoms[i].vb_id          = vb.buf_id;
        bd.geoms[i].vb_stride      = 12u;
        bd.geoms[i].triangle_count = 1u;
        bd.geoms[i].opaque         = 1u;
        bd.geoms[i].vertex_format  = BS_CORE_RT_VTX_FMT_FLOAT3;
        bd.geoms[i].xform_id       = xb.buf_id;
    }
    bs_core_rt_as_sizes_t sz = {};
    CHECK(tc->rv->rt_get_sizes(tc->res, &bd, &sz) == BS_CORE_OK && sz.as_bytes > 0ull, "rt 12-geom sizes failed");

    /* Allocate 260 tiny filler AS handles to push active slot index >= 260 (>256) */
    bs_as_id fillers[260] = {};
    for (uint32_t i = 0u; i < 260u; i++) {
        fillers[i] = tc->rv->create_as(tc->res, 256ull);
        CHECK(BS_AS_ID_IS_VALID(fillers[i]), "rt filler AS #%u failed", i);
    }
    bs_as_id as_hi = tc->rv->create_as(tc->res, sz.as_bytes);
    CHECK(BS_AS_ID_IS_VALID(as_hi), "rt high-slot AS create failed");
    uint32_t hi_slot = (uint32_t)(as_hi.raw & 0xFFFFFFFFull);
    CHECK(hi_slot > 256u, "expected AS slot > 256, got %u", hi_slot);
    CHECK(tc->rv->as_gpu_id(tc->res, as_hi) != 0ull, "rt high-slot gpu id zero");

    uint64_t scr = (sz.build_scratch_bytes < 4096ull) ? 4096ull : ((sz.build_scratch_bytes + 255ull) & ~255ull);
    core_test_buf_t sb = {};
    CHECK(core_test_buf_create(tc, scr, NULL, 0u, &sb) == 1, "rt ext scratch failed");
    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);
    CHECK(tc->cv->enc_rt_build_as(enc, as_hi, &bd, sb.buf_id, 0ull) == BS_CORE_OK, "rt 12-geom+xform build failed");

    /* 2. Inline-bytes cache holds >= 320 unique payloads per frame (old cap=256 thrashed prescan) */
    bs_core_res_health_t h0 = {}, h1 = {};
    tc->rv->get_health(tc->res, &h0);
    uint32_t pay[4] = { 0u, 0x51A0u, 0x1337u, 0u };
    for (uint32_t i = 0u; i < 320u; i++) { pay[0] = i; tc->cv->enc_set_inline_bytes(enc, 29u, pay, sizeof(pay)); }
    for (uint32_t i = 0u; i < 320u; i++) { pay[0] = i; tc->cv->enc_set_inline_bytes(enc, 29u, pay, sizeof(pay)); }
    tc->rv->get_health(tc->res, &h1);
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, 85ull);

    for (uint32_t i = 0u; i < 260u; i++) tc->rv->destroy_as(tc->res, fillers[i], 85ull);
    tc->rv->destroy_as(tc->res, as_hi, 85ull);
    core_test_buf_destroy(tc, &vb, 85ull);
    core_test_buf_destroy(tc, &xb, 85ull);
    core_test_buf_destroy(tc, &sb, 85ull);
    core_test_reap(tc, 85ull);

    uint64_t hits = h1.lane_inline_cache_hits - h0.lane_inline_cache_hits;
    CHECK(hits >= 280ull, "expected >=280 inline cache hits across 320 payloads, got %llu", (unsigned long long)hits);
    printf("  [PASS] T88_2_RT_EXT_LIMITS_AND_INLINE_CACHE_GPU (slot=%u, 12 geoms+xform, inline_hits=%llu/320)\n",
           hi_slot, (unsigned long long)hits);
    return 0;
}

/* Kind P6C regression: resetting a 3-slot staging slice must re-prime inline-bound
 * argument-table slots back to all-zeros guard_addr instead of leaving dangling pointers
 * into reused staging memory. */
static int test_p6c_inline_slot_reprime_across_ring_wrap_gpu(core_test_ctx_t *tc) {
    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_render_air_bytes(), test_core_render_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "p6c lib failed");
    bs_core_compute_pso_desc_t cpd = {};
    snprintf(cpd.cs_entry, sizeof(cpd.cs_entry), "cs_read_u32_slot30");
    bs_cpso_id cpso = tc->sv->submit_cpso(tc->sh, &cpd, lib, NULL, 0u);
    CHECK(BS_CPSO_ID_IS_VALID(cpso), "p6c cs_read_u32_slot30 cpso failed");
    tc->sv->flush_compiles(tc->sh);

    core_test_buf_t outb = {};
    CHECK(core_test_buf_create(tc, 64u, NULL, 0u, &outb) == 1, "p6c out buf failed");
    uint32_t *outp = (uint32_t *)outb.cpu;
    outp[0] = 0u;

    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);

    /* Frame 0 (ring slot s): bind non-zero inline value on slot 30 and verify GPU reads it. */
    uint32_t v_init = 0xDEADBEEFu;
    tc->cv->enc_begin(enc);
    core_test_enc_bind_buf(tc, enc, 0u, outb.buf_id, 0u);
    tc->cv->enc_set_inline_bytes(enc, 30u, &v_init, sizeof(v_init));
    core_test_enc_dispatch(tc, enc, cpso, 1u, 1u, 1u, 1u, 1u, 1u);
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, 86ull);
    CHECK(outp[0] == 0xDEADBEEFu, "p6c frame 0 expected 0xDEADBEEF, got 0x%08x", outp[0]);

    /* Frames 1..2: advance through the other 2 in-flight ring slots. */
    for (uint64_t s = 87ull; s <= 88ull; s++) {
        tc->cv->enc_begin(enc);
        tc->cv->enc_end(enc);
        core_test_commit_wait(tc, enc, s);
    }

    /* Frame 3 (wraps back to slot s & resets its staging slice): overwrite staging offset 0
     * via slot 29 without rebinding slot 30; slot 30 must read 0 from guard_addr, not 0x11223344. */
    uint32_t v_other = 0x11223344u;
    outp[0] = 0xFFFFFFFFu;
    tc->cv->enc_begin(enc);
    core_test_enc_bind_buf(tc, enc, 0u, outb.buf_id, 0u);
    tc->cv->enc_set_inline_bytes(enc, 29u, &v_other, sizeof(v_other));
    core_test_enc_dispatch(tc, enc, cpso, 1u, 1u, 1u, 1u, 1u, 1u);
    tc->cv->enc_end(enc);
    core_test_commit_wait(tc, enc, 89ull);
    CHECK(outp[0] == 0u, "p6c ring-wrap dangling inline slot read 0x%08x instead of 0", outp[0]);

    core_test_buf_destroy(tc, &outb, 89ull);
    tc->sv->destroy_cpso(tc->sh, cpso, 89ull);
    tc->sv->destroy_lib(tc->sh, lib, 89ull);
    core_test_reap(tc, 89ull);
    printf("  [PASS] T88_3_P6C_INLINE_SLOT_REPRIME_RING_WRAP_GPU (frame0=0xDEADBEEF, wrap=0x00000000)\n");
    return 0;
}

int main(void) {
    core_test_ctx_t tc = {};
    CHECK(core_test_init(&tc, NULL) == 1, "core_test_init failed");

    bs_tex_id mesh_rt  = { 0ull };
    bs_pso_id mesh_pso = { 0ull };
    int rc = 0;
    rc |= test_shot88_hardware_ray_tracing_gpu(&tc);
    if (rc == 0) rc |= test_rt_extended_limits_and_inline_cache_gpu(&tc);
    if (rc == 0) rc |= test_p6c_inline_slot_reprime_across_ring_wrap_gpu(&tc);
    if (rc == 0) rc |= test_shot89_metalfx_gpu(&tc);
    if (rc == 0) rc |= test_shot90_tensor_and_ml_gpu(&tc);
    if (rc == 0) rc |= test_shot91_async_io_and_contracts_gpu(&tc);
    if (rc == 0) rc |= test_shot_c8_mesh_pso_specialized_gpu(&tc, &mesh_rt, &mesh_pso);
    if (rc == 0) rc |= test_k4a1_depth_nan_and_attachmentless_gpu(&tc);
    if (rc == 0) rc |= test_k4a2_mesh_no_fs_and_discard_gpu(&tc, mesh_rt);
    if (rc == 0) rc |= test_k4a3_intrapass_frag_barrier_and_queue_stage_gpu(&tc, mesh_rt, mesh_pso);
    if (rc == 0) rc |= test_k4a4_msaa_array_resolve_gpu(&tc);
    if (rc == 0) rc |= test_k4a5_rt_instance_stride_and_flags_gpu(&tc);
    if (rc == 0) rc |= test_live_inspect_and_capture_gpu(&tc);
    if (rc == 0) rc |= test_f6_lib_slot_wrap_while_pso_waits_gpu(&tc);
    if (rc == 0) rc |= test_slice33b_core_p0_regressions_gpu(&tc);
    core_test_destroy(&tc);

    if (rc == 0) rc |= test_srgb_present_modes_gpu();
    if (rc == 0) rc |= test_core_regressions_public_gpu();
    if (rc == 0) rc |= test_slice_t2_raw_pthread_steady_state_gpu();
    if (rc == 0) {
        printf("=== test_bs_core_render_gpu: ALL TESTS PASSED ===\n");
    }
    return rc;
}
