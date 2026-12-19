/*
 * Blacksmith/core/tests/test_bs_core_profiler_gpu.mm
 * Public-API GPU profiler & ICB timeline suite (Option A Core Lane contracts, ZERO private headers).
 *   P1: Private texture upload recorded as BLIT pass
 *   P2: MetalFX (FX) & real RT BLAS build (RT) recorded in gpu_timeline.txt
 *   P3: Depth-stencil resolve (begin_pass ext) & present blit (CAMetalLayer) recorded
 *   P4: 140 passes fit (cap >= 256) + 270 passes emit OVERFLOW warning
 *   P5: Default disp_mode=relaxed, opt-in disp_mode=precise, header gap=
 *   P6: Async compute queue commit + immediate enc_destroy resolves q=async_comp
 *   P8: 600 compute dispatches fit without OVERFLOW (cap >= 4096)
 *   P9: 4x512 indirect-count ICB batches hit fused compaction (icb=[3/512,...] fused=4, exact pixels)
 *   P10: >256 unique (pass, pso) dispatch pairs + icb_miss= diagnostics
 *   P11: Nibble128 dormant/capture-gated log, live toggle, safe write_argbuf, tg==0 drop
 */
#import <QuartzCore/CAMetalLayer.h>

#include "core_test_harness.h"

extern "C" {
const uint8_t *test_core_profiler_air_bytes(void);
uint32_t       test_core_profiler_air_len(void);
}
#include "bs_bellows_mem_cpp.hpp"
#include "bs_bellows_mem_ops.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_fails = 0;

#define CHECK(cond, name, fmt, ...) do { \
    if (cond) { \
        printf("[PASS] %s\n", name); \
    } else { \
        fprintf(stderr, "[FAIL] %s: " fmt "\n", name, ##__VA_ARGS__); \
        g_fails++; \
    } \
} while (0)

static bs_mem::Str read_file_str(const char *path) {
    bs_mem::Str out;
    FILE *fp = fopen(path, "rb");
    if (!fp) return out;
    char buf[1024];
    size_t nr = 0u;
    while ((nr = fread(buf, 1u, sizeof(buf), fp)) > 0u) out.append(buf, nr);
    fclose(fp);
    return out;
}

static bs_mem::Str make_cap_dir(const char *tag, bs_mem::Str *out_tl) {
    char dir[160];
    snprintf(dir, sizeof(dir), "/tmp/bs_prof_%s_%d", tag, (int)getpid());
    mkdir(dir, 0755);
    bs_mem::Str tl = bs_mem::Str(dir) + "/gpu_timeline.txt";
    unlink(tl.c_str());
    *out_tl = tl;
    return bs_mem::Str(dir);
}

static bs_mem::Str read_nibble_log_str(const char *ar_path) {
    bs_mem::Str out;
    bs_nibbler_archive_t *rd = bs_nibbler_archive_read_open(NULL, ar_path);
    if (!rd) return out;
    void *data = NULL;
    size_t len = 0u;
    if (bs_nibbler_archive_extract(rd, "nibble128.log", NULL, &data, &len) == 0 && data) {
        out.append((const char *)data, len);
        bs_mem_host_free(NULL, data);
    }
    bs_nibbler_archive_read_close(rd);
    return out;
}

static void cleanup_cap_dir(const bs_mem::Str &dir, const bs_mem::Str &tl) {
    unlink(tl.c_str());
    bs_mem::Str nlog = dir + "/nibbler.nibble";
    unlink(nlog.c_str());
    rmdir(dir.c_str());
}

/* P1: Private texture upload must appear in gpu_timeline.txt as a BLIT pass with draws>=1 */
static void test_p1_private_upload_profiled(void) {
    bs_mem::Str tl;
    bs_mem::Str dir = make_cap_dir("p1", &tl);
    setenv("BS_CAPTURE_DIR", dir.c_str(), 1);
    setenv("BS_CORE_PASS_TIMING_FRAME", "1", 1);

    core_test_ctx_t tc;
    if (!core_test_init(&tc, NULL)) { CHECK(0, "P1_PRIVATE_UPLOAD_PROFILED", "core_test_init failed"); goto done; }

    {
        bs_core_texture_desc_t td = { 0u, 0u, 16u, 16u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u };
        bs_tex_id tex = tc.mv->create_tex(tc.res, &td);
        uint8_t px[16 * 16 * 4];
        bs_mem_fill(NULL, px, (uint8_t)(0xAB), sizeof(px));

        bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);
        tc.cv->enc_begin(enc);
        bs_core_upload_tex_desc_t up = { 0u, 0u, 16u, 16u, 16u * 4u, 0u };
        tc.cv->upload_texture(tc.cmd, enc, tex, &up, px, sizeof(px));
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, 1ull);
        core_test_destroy(&tc);
    }

    {
        bs_mem::Str cap = read_file_str(tl.c_str());
        bool has_blit  = (cap.find(" BLIT ") != bs_mem::Str::npos);
        bool has_draws = (cap.find("draws=1 ") != bs_mem::Str::npos);
        CHECK(has_blit && has_draws, "P1_PRIVATE_UPLOAD_PROFILED",
              "expected BLIT with draws=1 in gpu_timeline.txt, got:\n%s", cap.c_str());
    }

done:
    unsetenv("BS_CAPTURE_DIR");
    unsetenv("BS_CORE_PASS_TIMING_FRAME");
    cleanup_cap_dir(dir, tl);
}

/* P2: MetalFX (FX) and real RT BLAS build (RT) must appear in gpu_timeline.txt */
static void test_p2_fx_and_rt_profiled(void) {
    bs_mem::Str tl;
    bs_mem::Str dir = make_cap_dir("p2", &tl);
    setenv("BS_CAPTURE_DIR", dir.c_str(), 1);
    setenv("BS_CORE_PASS_TIMING_FRAME", "1", 1);

    core_test_ctx_t tc;
    if (!core_test_init(&tc, NULL)) { CHECK(0, "P2_FX_AND_RT_PROFILED", "core_test_init failed"); goto done; }

    {
        bs_core_caps_t caps = {};
        tc.rv->get_caps(tc.res, &caps);
        bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);

        bool tested_fx = false;
        bs_fx_id  fx_id  = { 0ull };
        bs_tex_id fx_src = { 0ull };
        bs_tex_id fx_dst = { 0ull };
        if (caps.flags & BS_CORE_CAP_METALFX_SPATIAL) {
            bs_core_texture_desc_t src_td = { 0u, 0u, 32u, 32u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u | 2u | 8u };
            bs_core_texture_desc_t dst_td = { 0u, 0u, 64u, 64u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u | 2u | 4u };
            fx_src = tc.mv->create_tex(tc.res, &src_td);
            fx_dst = tc.mv->create_tex(tc.res, &dst_td);
            bs_core_fx_desc_t fxd = {};
            fxd.kind = BS_CORE_FX_SPATIAL;
            fxd.input_w = 32u; fxd.input_h = 32u; fxd.output_w = 64u; fxd.output_h = 64u;
            fxd.color_format = BS_CORE_FMT_RGBA8_UNORM;
            fxd.output_format = BS_CORE_FMT_RGBA8_UNORM;
            fx_id = tc.pv->fx_create(tc.pol, &fxd);
            if (BS_FX_ID_IS_VALID(fx_id)) tested_fx = true;
        }

        bool tested_rt = false;
        bs_core_rt_build_ids_t blas_desc = {};
        bs_as_id        blas_as = { 0ull };
        core_test_buf_t rt_vb   = {};
        core_test_buf_t rt_scr  = {};
        if (caps.flags & BS_CORE_CAP_RT) {
            static const float verts[9] = { 0.0f, 1.0f, 0.0f, -1.0f, -1.0f, 0.0f, 1.0f, -1.0f, 0.0f };
            if (core_test_buf_create(&tc, sizeof(verts), verts, (uint32_t)sizeof(verts), &rt_vb)) {
                blas_desc.geom_count = 1u;
                blas_desc.geoms[0].vb_id = rt_vb.buf_id;
                blas_desc.geoms[0].vb_stride = 12u;
                blas_desc.geoms[0].triangle_count = 1u;
                blas_desc.geoms[0].opaque = 1u;
                bs_core_rt_as_sizes_t sz = {};
                if (tc.rv->rt_get_sizes(tc.res, &blas_desc, &sz) == BS_CORE_OK && sz.as_bytes > 0ull) {
                    blas_as = tc.rv->create_as(tc.res, sz.as_bytes);
                    if (BS_AS_ID_IS_VALID(blas_as) &&
                        core_test_buf_create(&tc, sz.build_scratch_bytes + 256ull, NULL, 0u, &rt_scr)) {
                        tested_rt = true;
                    }
                }
            }
        }

        tc.cv->enc_begin(enc);
        if (tested_fx) {
            bs_core_polish_fx_ids_t tids = {};
            tids.color_id  = fx_src;
            tids.output_id = fx_dst;
            bs_core_fx_encode_t fxe = {};
            (void)tc.pv->fx_encode(tc.pol, enc, fx_id, &tids, &fxe);
        }
        if (tested_rt) {
            (void)tc.cv->enc_rt_build_as(enc, blas_as, &blas_desc, rt_scr.buf_id, 0ull);
        }
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, 1ull);
        core_test_destroy(&tc);

        bs_mem::Str cap = read_file_str(tl.c_str());
        bool has_rt = (!tested_rt) || (cap.find(" RT   ") != bs_mem::Str::npos);
        bool has_fx = (!tested_fx) || (cap.find(" FX   ") != bs_mem::Str::npos);
        CHECK(has_rt && has_fx, "P2_FX_AND_RT_PROFILED",
              "tested_fx=%d has_fx=%d tested_rt=%d has_rt=%d cap:\n%s",
              tested_fx ? 1 : 0, has_fx ? 1 : 0, tested_rt ? 1 : 0, has_rt ? 1 : 0, cap.c_str());
    }

done:
    unsetenv("BS_CAPTURE_DIR");
    unsetenv("BS_CORE_PASS_TIMING_FRAME");
    cleanup_cap_dir(dir, tl);
}

/* P3: Depth-stencil resolve (begin_pass ext) & present blit (CAMetalLayer) both profiled publicly */
static void test_p3_present_blit_and_dsrs_profiled(void) {
    @autoreleasepool {
        bs_mem::Str tl;
        bs_mem::Str dir = make_cap_dir("p3", &tl);
        setenv("BS_CAPTURE_DIR", dir.c_str(), 1);
        setenv("BS_CORE_PASS_TIMING_FRAME", "1", 1);

        CAMetalLayer *layer = [CAMetalLayer layer];
        layer.bounds        = CGRectMake(0, 0, 32, 32);
        layer.drawableSize  = CGSizeMake(32, 32);
        layer.contentsScale = 1.0;

        bs_core_create_info_t ci = {};
        ci.metal_layer   = (__bridge void *)layer;
        ci.disable_vsync = 0u; /* sync present path exercises core_cmd_enc_blit_present_tex */
        core_test_ctx_t tc;
        if (!core_test_init(&tc, &ci)) { CHECK(0, "P3_PRESENT_BLIT_AND_DSRS_PROFILED", "core_test_init failed"); goto done; }

        {
            bs_core_texture_desc_t col_td = { 0u, 0u, 32u, 32u, BS_CORE_FMT_BGRA8_UNORM, 1u, 1u, 1u | 2u };
            bs_core_texture_desc_t ms_d   = { 0u, 0u, 32u, 32u, BS_CORE_FMT_D32_FLOAT,   1u, 4u, 1u | 2u };
            bs_core_texture_desc_t res_d  = { 0u, 0u, 32u, 32u, BS_CORE_FMT_D32_FLOAT,   1u, 1u, 1u | 2u };
            bs_tex_id col_tex = tc.mv->create_tex(tc.res, &col_td);
            bs_tex_id ms_tex  = tc.mv->create_tex(tc.res, &ms_d);
            bs_tex_id res_tex = tc.mv->create_tex(tc.res, &res_d);

            bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);
            tc.cv->enc_begin(enc);
            /* 1) Depth-only MSAA pass with depth_resolve_id -> triggers DS resolve pass */
            bs_core_pass_desc_t rp = {};
            rp.depth_load_action  = BS_CORE_LOAD_CLEAR;
            rp.depth_store_action = BS_CORE_STORE_STORE;
            rp.clear_depth        = 1.0f;
            bs_core_pass_ext_t ext = {};
            ext.depth_resolve_mode = BS_CORE_DS_RESOLVE_SAMPLE0;
            bs_core_cmd_pass_ids_t pids = {};
            pids.depth_id         = ms_tex;
            pids.depth_requested  = 1u;
            pids.depth_resolve_id = res_tex;
            tc.cv->enc_begin_pass(enc, &rp, &ext, &pids);
            tc.cv->enc_end_pass(enc);
            /* 2) Present blit to CAMetalLayer */
            tc.dv->present_copy(tc.disp, enc, col_tex, 1ull);
            tc.cv->enc_end(enc);
            core_test_commit_wait(&tc, enc, 1ull);
            core_test_destroy(&tc);

            bs_mem::Str cap = read_file_str(tl.c_str());
            bool has_blit = (cap.find(" BLIT ") != bs_mem::Str::npos);
            bool has_dsrs = (cap.find("d=LD/RS") != bs_mem::Str::npos);
            CHECK(has_blit && has_dsrs, "P3_PRESENT_BLIT_AND_DSRS_PROFILED",
                  "expected d=LD/RS + BLIT in cap:\n%s", cap.c_str());
        }

done:
        unsetenv("BS_CAPTURE_DIR");
        unsetenv("BS_CORE_PASS_TIMING_FRAME");
        cleanup_cap_dir(dir, tl);
    }
}

/* P4: 270 passes must fit (cap >= 1024) and 1038 passes must emit an explicit OVERFLOW warning */
static void test_p4_overflow_warnings_and_256_cap(void) {
    bs_mem::Str tl;
    bs_mem::Str dir = make_cap_dir("p4", &tl);
    setenv("BS_CAPTURE_DIR", dir.c_str(), 1);
    setenv("BS_CORE_PASS_TIMING_FRAME", "1", 1);

    core_test_ctx_t tc;
    if (!core_test_init(&tc, NULL)) { CHECK(0, "P4_OVERFLOW_WARNINGS_AND_1024_CAP", "core_test_init failed"); goto done; }

    {
        bs_core_texture_desc_t rt = { 0u, 0u, 16u, 16u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u | 2u };
        bs_tex_id rt_tex = tc.mv->create_tex(tc.res, &rt);
        bs_core_pass_desc_t rp = {};
        rp.load_action = BS_CORE_LOAD_CLEAR; rp.store_action = BS_CORE_STORE_STORE;

        bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);
        tc.cv->enc_begin(enc);
        for (uint32_t i = 0u; i < 270u; i++) {
            core_test_enc_begin_pass_tex(&tc, enc, &rp, rt_tex, (bs_tex_id){ 0ull });
            tc.cv->enc_end_pass(enc);
        }
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, 1ull);

        tc.cv->enc_begin(enc);
        for (uint32_t i = 0u; i < 1038u; i++) {
            core_test_enc_begin_pass_tex(&tc, enc, &rp, rt_tex, (bs_tex_id){ 0ull });
            tc.cv->enc_end_pass(enc);
        }
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, 2ull);
        core_test_destroy(&tc);

        bs_mem::Str cap = read_file_str(tl.c_str());
        bool fit_270 = (cap.find("recs=270 ") != bs_mem::Str::npos);
        bool warned  = (cap.find("OVERFLOW: recs_dropped=14") != bs_mem::Str::npos);
        CHECK(fit_270 && warned, "P4_OVERFLOW_WARNINGS_AND_1024_CAP",
              "fit_270=%d warned=%d", fit_270 ? 1 : 0, warned ? 1 : 0);
    }

done:
    unsetenv("BS_CAPTURE_DIR");
    unsetenv("BS_CORE_PASS_TIMING_FRAME");
    cleanup_cap_dir(dir, tl);
}

/* P5: Default disp_mode=relaxed, opt-in BS_CORE_PROF_PRECISE=1, header gap= */
static void test_p5_span_pct_and_relaxed_default(void) {
    bs_mem::Str tl1, tl2;
    bs_mem::Str dir1 = make_cap_dir("p5a", &tl1);
    bs_mem::Str dir2 = make_cap_dir("p5b", &tl2);

    auto run_one = [](const bs_mem::Str &dir, int precise) {
        setenv("BS_CAPTURE_DIR", dir.c_str(), 1);
        setenv("BS_CORE_PASS_TIMING_FRAME", "1", 1);
        if (precise) setenv("BS_CORE_PROF_PRECISE", "1", 1);
        else         unsetenv("BS_CORE_PROF_PRECISE");
        core_test_ctx_t tc;
        if (core_test_init(&tc, NULL)) {
            bs_core_texture_desc_t rt = { 0u, 0u, 16u, 16u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u | 2u };
            bs_tex_id rt_tex = tc.mv->create_tex(tc.res, &rt);
            bs_core_pass_desc_t rp = {};
            rp.load_action = BS_CORE_LOAD_CLEAR; rp.store_action = BS_CORE_STORE_STORE;
            bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);
            tc.cv->enc_begin(enc);
            core_test_enc_begin_pass_tex(&tc, enc, &rp, rt_tex, (bs_tex_id){ 0ull });
            tc.cv->enc_end_pass(enc);
            tc.cv->enc_end(enc);
            core_test_commit_wait(&tc, enc, 1ull);
            core_test_destroy(&tc);
        }
        unsetenv("BS_CAPTURE_DIR");
        unsetenv("BS_CORE_PASS_TIMING_FRAME");
        unsetenv("BS_CORE_PROF_PRECISE");
    };

    run_one(dir1, 0);
    run_one(dir2, 1);

    bs_mem::Str cap1 = read_file_str(tl1.c_str());
    bs_mem::Str cap2 = read_file_str(tl2.c_str());
    bool has_relaxed = (cap1.find("disp_mode=relaxed") != bs_mem::Str::npos);
    bool has_gap     = (cap1.find("gap=") != bs_mem::Str::npos);
    bool has_precise = (cap2.find("disp_mode=precise") != bs_mem::Str::npos);
    CHECK(has_relaxed && has_gap && has_precise, "P5_SPAN_PCT_AND_RELAXED_DEFAULT",
          "relaxed=%d gap=%d precise=%d", has_relaxed ? 1 : 0, has_gap ? 1 : 0, has_precise ? 1 : 0);

    cleanup_cap_dir(dir1, tl1);
    cleanup_cap_dir(dir2, tl2);
}

/* P6: Async compute queue commit + immediate enc_destroy resolves valid q=async_comp */
static void test_p6_async_compute_queue_profiled(void) {
    bs_mem::Str tl;
    bs_mem::Str dir = make_cap_dir("p6", &tl);
    setenv("BS_CAPTURE_DIR", dir.c_str(), 1);
    setenv("BS_CORE_PASS_TIMING_FRAME", "1", 1);

    core_test_ctx_t tc;
    if (!core_test_init(&tc, NULL)) { CHECK(0, "P6_ASYNC_COMPUTE_QUEUE_PROFILED", "core_test_init failed"); goto done; }

    {
        bs_lib_id lid = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                          test_core_profiler_air_bytes(),
                                          test_core_profiler_air_len());
        bs_core_compute_pso_desc_t cpd = {};
        strcpy(cpd.cs_entry, "k_async_prof");
        bs_cpso_id cid = tc.sv->submit_cpso(tc.sh, &cpd, lid, NULL, 0u);
        tc.sv->flush_compiles(tc.sh);
        (void)tc.sv->drain_compiled(tc.sh);

        core_test_buf_t buf;
        (void)core_test_buf_create(&tc, 4096u, NULL, 0u, &buf);

        bs_core_cmd_enc_t *enc_c = tc.cv->enc_create(tc.cmd, 0u);
        tc.cv->enc_begin(enc_c);
        core_test_enc_bind_buf(&tc, enc_c, 0u, buf.buf_id, 0u);
        core_test_enc_dispatch(&tc, enc_c, cid, 16u, 1u, 1u, 64u, 1u, 1u);
        tc.cv->enc_end(enc_c);
        bs_core_cmd_enc_t *encs[1] = { enc_c };
        (void)tc.dv->commit_on_queue(tc.disp, BS_CORE_QUEUE_COMPUTE, encs, 1u, 1ull);
        tc.cv->enc_destroy(enc_c);
        core_test_destroy(&tc);

        bs_mem::Str cap = read_file_str(tl.c_str());
        bool has_q     = (cap.find("q=async_comp") != bs_mem::Str::npos);
        bool has_comp  = (cap.find(" COMP ") != bs_mem::Str::npos);
        bool has_draws = (cap.find("draws=1 ") != bs_mem::Str::npos);
        bool nonzero   = (cap.find("sum=0.000ms") == bs_mem::Str::npos) && (cap.find("sum=") != bs_mem::Str::npos);
        CHECK(has_q && has_comp && has_draws && nonzero, "P6_ASYNC_COMPUTE_QUEUE_PROFILED",
              "q=%d comp=%d draws=%d nonzero=%d", has_q ? 1 : 0, has_comp ? 1 : 0, has_draws ? 1 : 0, nonzero ? 1 : 0);
    }

done:
    unsetenv("BS_CAPTURE_DIR");
    unsetenv("BS_CORE_PASS_TIMING_FRAME");
    cleanup_cap_dir(dir, tl);
}

/* P8: 600 compute dispatches in 1 profiled frame must NOT overflow (cap >= 4096). */
static void test_p8_profiler_4096_disp_cap(void) {
    bs_mem::Str tl;
    bs_mem::Str dir = make_cap_dir("p8", &tl);
    setenv("BS_CAPTURE_DIR", dir.c_str(), 1);
    setenv("BS_CORE_PASS_TIMING_FRAME", "1", 1);

    core_test_ctx_t tc;
    if (!core_test_init(&tc, NULL)) { CHECK(0, "P8_PROFILER_4096_DISP_CAP", "core_test_init failed"); goto done; }

    {
        bs_lib_id lid = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                          test_core_profiler_air_bytes(),
                                          test_core_profiler_air_len());
        bs_core_compute_pso_desc_t cpd = {};
        strcpy(cpd.cs_entry, "k_p8");
        bs_cpso_id cid = tc.sv->submit_cpso(tc.sh, &cpd, lid, NULL, 0u);
        tc.sv->flush_compiles(tc.sh);
        (void)tc.sv->drain_compiled(tc.sh);

        core_test_buf_t buf;
        (void)core_test_buf_create(&tc, 1024u, NULL, 0u, &buf);

        bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);
        tc.cv->enc_begin(enc);
        core_test_enc_bind_buf(&tc, enc, 0u, buf.buf_id, 0u);
        for (uint32_t i = 0u; i < 600u; i++) {
            core_test_enc_dispatch(&tc, enc, cid, 1u, 1u, 1u, 32u, 1u, 1u);
        }
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, 1ull);
        core_test_destroy(&tc);

        bs_mem::Str cap = read_file_str(tl.c_str());
        bool has_600 = (cap.find("calls=600") != bs_mem::Str::npos);
        bool no_ovf  = (cap.find("OVERFLOW:") == bs_mem::Str::npos);
        CHECK(has_600 && no_ovf, "P8_PROFILER_4096_DISP_CAP",
              "has_600=%d no_ovf=%d", has_600 ? 1 : 0, no_ovf ? 1 : 0);
    }

done:
    unsetenv("BS_CAPTURE_DIR");
    unsetenv("BS_CORE_PASS_TIMING_FRAME");
    cleanup_cap_dir(dir, tl);
}

/* P9: 4x512 indirect-count ICB batches hit fused compaction (verified via public timeline + pixels) */
static void test_p9_icb_fused_parallel(void) {
    bs_mem::Str tl;
    bs_mem::Str dir = make_cap_dir("p9", &tl);
    setenv("BS_CAPTURE_DIR", dir.c_str(), 1);
    setenv("BS_CORE_PASS_TIMING_FRAME", "1", 1);

    core_test_ctx_t tc;
    if (!core_test_init(&tc, NULL)) { CHECK(0, "P9_ICB_FUSED_PARALLEL", "core_test_init failed"); goto done; }

    {
        bs_lib_id lid = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                          test_core_profiler_air_bytes(),
                                          test_core_profiler_air_len());
        bs_core_pso_desc_t pd = {};
        pd.color_format = BS_CORE_FMT_RGBA8_UNORM;
        pd.sample_count = 1u; pd.color_write_mask = 0xFu;
        strcpy(pd.vs_entry, "vs_icb"); strcpy(pd.fs_entry, "fs_icb");
        bs_pso_id pso_id = tc.sv->submit_pso(tc.sh, &pd, lid, lid, NULL, 0u, NULL, 0u);
        tc.sv->flush_compiles(tc.sh);
        (void)tc.sv->drain_compiled(tc.sh);

        bs_core_texture_desc_t td = { 0u, 0u, 16u, 16u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 2u | 1u };
        bs_tex_id rt_tex = tc.mv->create_tex(tc.res, &td);
        uint16_t idx_data[4] = { 0u, 1u, 2u, 0u };
        core_test_buf_t ib_buf, ind_buf, cnt_buf;
        (void)core_test_buf_create(&tc, 64u, idx_data, sizeof(idx_data), &ib_buf);

        const uint32_t kDrawsPerBatch = 512u;
        uint32_t ind_raw[4u * kDrawsPerBatch * 5u];
        bs_mem_zero(NULL, ind_raw, sizeof(ind_raw));
        for (uint32_t b = 0u; b < 4u; b++) {
            uint32_t base_d = b * kDrawsPerBatch;
            for (uint32_t d = 0u; d < kDrawsPerBatch; d++) {
                uint32_t *e = &ind_raw[(base_d + d) * 5u];
                if (d == 5u || d == 200u || d == 300u || d == 400u) {
                    e[0] = 3u; e[1] = 1u; e[2] = 0u; e[3] = 0u;
                    e[4] = (b << 8) | ((d == 300u) ? 200u : (d == 400u ? 99u : 40u));
                }
            }
        }
        (void)core_test_buf_create(&tc, sizeof(ind_raw), ind_raw, (uint32_t)sizeof(ind_raw), &ind_buf);
        uint32_t cnt_data[4] = { 301u, 301u, 301u, 301u };
        (void)core_test_buf_create(&tc, 64u, cnt_data, sizeof(cnt_data), &cnt_buf);

        bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);
        tc.cv->enc_begin(enc);
        for (uint32_t b = 0u; b < 4u; b++) {
            bs_core_draw_indirect_t pre = {
                BS_CORE_PRIM_TRIANGLE | BS_CORE_DRAW_IND_PREPASS_BIT |
                    BS_CORE_DRAW_IND_HAS_COUNT_BIT | BS_CORE_DRAW_IND_NO_DRAW_ID_BIT,
                BS_CORE_INDEX_U16, 0u, 0u, 0u,
                0u, 0u, b * kDrawsPerBatch * 20u, kDrawsPerBatch, 20u,
                b * 4u, 0u, cnt_buf.buf_id
            };
            tc.cv->enc_draw_indirect(enc, ind_buf.buf_id, ib_buf.buf_id, &pre);
        }
        bs_core_pass_desc_t rp = {};
        rp.load_action = BS_CORE_LOAD_CLEAR; rp.store_action = BS_CORE_STORE_STORE;
        core_test_enc_begin_pass_tex(&tc, enc, &rp, rt_tex, (bs_tex_id){ 0ull });
        bs_core_viewport_scissor_t vs = { 0, 0, 16, 16, 0, 1, 0, 0, 16, 16, BS_CORE_CULL_NONE, BS_CORE_WINDING_CCW };
        tc.cv->enc_set_viewport_scissor(enc, &vs);
        core_test_enc_set_pso(&tc, enc, pso_id);
        for (uint32_t b = 0u; b < 4u; b++) {
            bs_core_draw_indirect_t dr = {
                BS_CORE_PRIM_TRIANGLE, BS_CORE_INDEX_U16, 0u, 0u, 0u,
                0u, 0u, b * kDrawsPerBatch * 20u, kDrawsPerBatch, 20u, 0u, 0u, { 0ull }
            };
            tc.cv->enc_draw_indirect(enc, ind_buf.buf_id, ib_buf.buf_id, &dr);
        }
        tc.cv->enc_end_pass(enc);
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, 1ull);

        uint8_t px[16 * 16 * 4] = {0};
        int rb_ok = (tc.cv->readback_texture(tc.cmd, rt_tex, 0u, 65u, 1u, 16u, 16u, 64u, px, sizeof(px)) == BS_CORE_OK);
        core_test_destroy(&tc);

        bs_mem::Str cap = read_file_str(tl.c_str());
        bool px_ok    = (rb_ok && abs((int)px[0] - 200) <= 1 && abs((int)px[1] - 3) <= 1 &&
                         abs((int)px[2] - 128) <= 2 && px[3] == 255u);
        bool fused_ok = (cap.find("icb=[3/512,3/512,3/512,3/512]") != bs_mem::Str::npos) &&
                        (cap.find("fused=4") != bs_mem::Str::npos) &&
                        (cap.find("icb_miss=") == bs_mem::Str::npos);
        CHECK(px_ok && fused_ok, "P9_ICB_FUSED_PARALLEL",
              "px=(%u,%u,%u,%u) cap:\n%s", px[0], px[1], px[2], px[3], cap.c_str());
    }

done:
    unsetenv("BS_CAPTURE_DIR");
    unsetenv("BS_CORE_PASS_TIMING_FRAME");
    cleanup_cap_dir(dir, tl);
}

/* P10: >256 unique (pass, pso) dispatch pairs + icb_miss= diagnostics */
static void test_p10_profiler_unbounded_aggs_and_icb_miss(void) {
    bs_mem::Str tl;
    bs_mem::Str dir = make_cap_dir("p10", &tl);
    setenv("BS_CAPTURE_DIR", dir.c_str(), 1);
    setenv("BS_CORE_PASS_TIMING_FRAME", "1", 1);
    setenv("BS_CORE_PROF_PRECISE", "1", 1);

    core_test_ctx_t tc;
    if (!core_test_init(&tc, NULL)) { CHECK(0, "P10_PROFILER_UNBOUNDED_AGGS_AND_ICB_MISS", "core_test_init failed"); goto done; }

    {
        bs_lib_id lid = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                          test_core_profiler_air_bytes(),
                                          test_core_profiler_air_len());
        bs_cpso_id fast_cpso[10];
        for (uint32_t i = 0u; i < 10u; i++) {
            bs_core_compute_pso_desc_t cpd = {};
            strcpy(cpd.cs_entry, "k_fast");
            fast_cpso[i] = tc.sv->submit_cpso(tc.sh, &cpd, lid, NULL, 0u);
        }
        bs_core_compute_pso_desc_t hpd = {};
        strcpy(hpd.cs_entry, "k_heavy");
        bs_cpso_id heavy_cpso = tc.sv->submit_cpso(tc.sh, &hpd, lid, NULL, 0u);

        bs_core_pso_desc_t gpd = {};
        gpd.color_format = BS_CORE_FMT_RGBA8_UNORM; gpd.sample_count = 1u; gpd.color_write_mask = 0xFu;
        strcpy(gpd.vs_entry, "vs_p10"); strcpy(gpd.fs_entry, "fs_p10");
        bs_pso_id gfx_pso = tc.sv->submit_pso(tc.sh, &gpd, lid, lid, NULL, 0u, NULL, 0u);
        tc.sv->flush_compiles(tc.sh);
        (void)tc.sv->drain_compiled(tc.sh);

        core_test_buf_t cbuf, ind_buf;
        (void)core_test_buf_create(&tc, 4096u, NULL, 0u, &cbuf);
        uint32_t ind_raw[16u * 4u] = {0};
        (void)core_test_buf_create(&tc, sizeof(ind_raw), ind_raw, (uint32_t)sizeof(ind_raw), &ind_buf);
        bs_core_texture_desc_t td = { 0u, 0u, 8u, 8u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 2u | 1u };
        bs_tex_id rt_tex = tc.mv->create_tex(tc.res, &td);

        bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);
        tc.cv->enc_begin(enc);
        bs_core_pass_desc_t rp = {};
        rp.load_action = BS_CORE_LOAD_CLEAR; rp.store_action = BS_CORE_STORE_DONT_CARE;

        for (uint32_t p = 0u; p < 27u; p++) {
            core_test_enc_bind_buf(&tc, enc, 0u, cbuf.buf_id, 0u);
            for (uint32_t i = 0u; i < 10u; i++) {
                bs_core_dispatch_t dp = { 70u + i, 1u, 1u, 1u, 1u, 32u, 1u, 1u };
                tc.cv->enc_dispatch(enc, fast_cpso[i], 0u, &dp);
            }
            core_test_enc_begin_pass_tex(&tc, enc, &rp, rt_tex, (bs_tex_id){ 0ull });
            if (p == 0u) {
                bs_core_viewport_scissor_t vs = { 0, 0, 8, 8, 0, 1, 0, 0, 8, 8, BS_CORE_CULL_NONE, BS_CORE_WINDING_CCW };
                tc.cv->enc_set_viewport_scissor(enc, &vs);
                core_test_enc_set_pso(&tc, enc, gfx_pso);
                bs_core_draw_indirect_t dr = { BS_CORE_PRIM_TRIANGLE, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 16u, 16u, 0u, 0u, { 0ull } };
                tc.cv->enc_draw_indirect(enc, ind_buf.buf_id, (bs_buf_id){ 0ull }, &dr);
            }
            tc.cv->enc_end_pass(enc);
        }
        core_test_enc_bind_buf(&tc, enc, 0u, cbuf.buf_id, 0u);
        bs_core_dispatch_t hdp = { 99u, 1u, 16u, 1u, 1u, 256u, 1u, 1u };
        tc.cv->enc_dispatch(enc, heavy_cpso, 0u, &hdp);
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, 1ull);
        core_test_destroy(&tc);

        bs_mem::Str cap = read_file_str(tl.c_str());
        bool has_pso99    = (cap.find("pso=99 ") != bs_mem::Str::npos);
        bool has_icb_miss = (cap.find("icb_miss=") != bs_mem::Str::npos);
        CHECK(has_pso99 && has_icb_miss, "P10_PROFILER_UNBOUNDED_AGGS_AND_ICB_MISS",
              "has_pso99=%d has_icb_miss=%d", has_pso99 ? 1 : 0, has_icb_miss ? 1 : 0);
    }

done:
    unsetenv("BS_CAPTURE_DIR");
    unsetenv("BS_CORE_PASS_TIMING_FRAME");
    unsetenv("BS_CORE_PROF_PRECISE");
    cleanup_cap_dir(dir, tl);
}

/* P11: Nibble128 stays dormant when BS_CAPTURE_DIR is unset and activates E-core ring ->
 * decoded $BS_CAPTURE_DIR/nibble128.log when Blacksmith Capture is ON (even without contract_cb). */
static void test_p11_nibble128_capture_gated_log_gpu(void) {
    unsetenv("BS_NIBBLER_DIR");
    unsetenv("BS_CAPTURE_DIR");
    unsetenv("BS_CORE_STRICT");
    core_test_ctx_t tc_off;
    int off_ok = core_test_init(&tc_off, NULL);
    uint32_t mode_boot = off_ok ? bs_core_get_nibbler_mode(tc_off.core) : 99u;
    bs_core_stats_t st_off;
    bs_mem_zero(NULL, &st_off, sizeof(st_off));
    bs_core_cmd_arg_ids_t stale_b = {};
    stale_b.arg_kind      = BS_CORE_ARG_BUFFER;
    stale_b.binding_index = 0u;
    stale_b.diag_slot     = 999u;
    stale_b.diag_gen      = 99u;
    stale_b.handle_raw    = 0ull;
    if (off_ok) {
        bs_core_cmd_enc_t *e_off = tc_off.cv->enc_create(tc_off.cmd, 0u);
        tc_off.cv->enc_begin(e_off);
        tc_off.cv->enc_set_arg(e_off, &stale_b);
        tc_off.cv->enc_end(e_off);
        tc_off.cv->enc_destroy(e_off);
        bs_core_flush_contracts(tc_off.core);
        bs_core_get_stats(tc_off.core, &st_off);
        core_test_destroy(&tc_off);
    }
    CHECK(off_ok && mode_boot == BS_NIBBLER_OFF && st_off.contract_violations == 0ull,
          "P11a_NIBBLE128_DORMANT_NO_CAPTURE",
          "expected mode=OFF & 0 violations when dormant, got mode=%u viol=%llu",
          mode_boot, (unsigned long long)st_off.contract_violations);

    bs_mem::Str tl;
    bs_mem::Str dir = make_cap_dir("p11_nibble", &tl);
    bs_mem::Str nlog = dir + "/nibbler.nibble";
    unlink(nlog.c_str());

    setenv("BS_CAPTURE_DIR", dir.c_str(), 1);
    core_test_ctx_t tc_on;
    int on_ok = core_test_init(&tc_on, NULL);
    unsetenv("BS_CAPTURE_DIR");
    bs_core_stats_t st_on;
    bs_mem_zero(NULL, &st_on, sizeof(st_on));
    if (on_ok) {
        bs_lib_id lid = tc_on.sv->submit_lib(tc_on.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                             test_core_profiler_air_bytes(),
                                             test_core_profiler_air_len());
        bs_core_pso_desc_t pso;
        bs_mem_zero(NULL, &pso, sizeof(pso));
        pso.color_format = BS_CORE_FMT_RGBA8_UNORM; pso.sample_count = 1u;
        strncpy(pso.vs_entry, "vs_p11", sizeof(pso.vs_entry) - 1u);
        strncpy(pso.fs_entry, "fs_p11", sizeof(pso.fs_entry) - 1u);
        bs_pso_id pso_id = tc_on.sv->submit_pso(tc_on.sh, &pso, lid, lid, NULL, 0u, NULL, 0u);
        tc_on.sv->flush_compiles(tc_on.sh);

        bs_core_texture_desc_t td_rt = { 0u, 0u, 16u, 16u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u | 2u };
        bs_core_texture_desc_t td_2d = { 0u, 0u, 4u, 4u, BS_CORE_FMT_RGBA8_UNORM, 1u, 1u, 1u };
        bs_core_sampler_desc_t sd = { 0u, 0u, 0u, 1u, 0.0f, 0.0f, 0.0f };
        bs_tex_id rt_tex  = tc_on.mv->create_tex(tc_on.res, &td_rt);
        bs_tex_id tex_2d  = tc_on.mv->create_tex(tc_on.res, &td_2d);
        bs_smp_id smp_ok  = tc_on.rv->create_smp(tc_on.res, &sd);

        bs_core_pass_desc_t pass;
        bs_mem_zero(NULL, &pass, sizeof(pass));
        pass.load_action = BS_CORE_LOAD_CLEAR; pass.store_action = BS_CORE_STORE_STORE;
        bs_core_draw_t dr = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };

        bs_core_cmd_enc_t *e_on = tc_on.cv->enc_create(tc_on.cmd, 0u);
        tc_on.cv->enc_begin(e_on);
        core_test_enc_begin_pass_tex(&tc_on, e_on, &pass, rt_tex, (bs_tex_id){ 0ull });
        core_test_enc_set_pso(&tc_on, e_on, pso_id);
        core_test_enc_bind_tex(&tc_on, e_on, 2u, tex_2d);
        core_test_enc_bind_smp(&tc_on, e_on, 0u, smp_ok);
        tc_on.cv->enc_draw(e_on, &dr);
        tc_on.cv->enc_set_arg(e_on, &stale_b);
        tc_on.cv->enc_end_pass(e_on);
        tc_on.cv->enc_end(e_on);
        tc_on.cv->enc_destroy(e_on);
        bs_core_flush_contracts(tc_on.core);
        bs_core_get_stats(tc_on.core, &st_on);
        core_test_destroy(&tc_on);
    }

    bs_mem::Str log_txt = read_nibble_log_str(nlog.c_str());
    bool ok_stats = (st_on.contract_manifest_mismatch >= 1ull &&
                     st_on.contract_unbound_slots >= 1ull &&
                     st_on.contract_stale_res >= 1ull);
    bool ok_log   = (log_txt.find("[BLACKSMITH ERROR] [core.contract]") != bs_mem::Str::npos &&
                     log_txt.find("wrong_tex_kind") != bs_mem::Str::npos &&
                     log_txt.find("tex(2) got=2D req=3D") != bs_mem::Str::npos &&
                     log_txt.find("unbound_req_slot") != bs_mem::Str::npos &&
                     log_txt.find("buf(0)") != bs_mem::Str::npos &&
                     log_txt.find("stale_buf_slot") != bs_mem::Str::npos &&
                     log_txt.find("bind_idx=0") != bs_mem::Str::npos);
    CHECK(on_ok && ok_stats && ok_log,
          "P11b_NIBBLE128_CAPTURE_MIRROR_LOG_GPU",
          "mm=%llu unb=%llu stale=%llu log=\n%s",
          (unsigned long long)st_on.contract_manifest_mismatch,
          (unsigned long long)st_on.contract_unbound_slots,
          (unsigned long long)st_on.contract_stale_res,
          log_txt.c_str());
    cleanup_cap_dir(dir, tl);

    /* P11c: Live OFF -> PROFILE -> CAPTURE -> OFF toggle, <game_dir>/Blacksmith/Logs/Nibbler_*.log,
     * safe guard fallback + continuation in write_argbuf, and tg==0 compute DROP_ZERO_WORK. */
    bs_mem::Str tl_c;
    bs_mem::Str game_dir = make_cap_dir("p11c_game", &tl_c);
    char saved_cwd[PATH_MAX] = {0};
    (void)getcwd(saved_cwd, sizeof(saved_cwd));
    (void)chdir(game_dir.c_str());
    unsetenv("BS_NIBBLER_DIR");
    unsetenv("BS_CAPTURE_DIR");
    unsetenv("BS_CORE_STRICT");

    core_test_ctx_t tc_tog;
    int ok_c = 0;
    if (core_test_init(&tc_tog, NULL)) {
        core_test_buf_t ab, vb;
        (void)core_test_buf_create(&tc_tog, 64u, NULL, 0u, &ab);
        (void)core_test_buf_create(&tc_tog, 64u, NULL, 0u, &vb);

        bs_core_set_nibbler_mode(tc_tog.core, BS_NIBBLER_PROFILE);
        uint32_t m_prof = bs_core_get_nibbler_mode(tc_tog.core);
        bs_core_cmd_enc_t *et = tc_tog.cv->enc_create(tc_tog.cmd, 0u);
        tc_tog.cv->enc_begin(et);
        tc_tog.cv->enc_set_arg(et, &stale_b); /* PROFILE mode: zero contract violations */
        bs_core_stats_t st_p = {};
        bs_core_get_stats(tc_tog.core, &st_p);

        /* Switch live to CAPTURE (auto-creates Blacksmith/Logs/Nibbler_*.log) */
        bs_core_set_nibbler_mode(tc_tog.core, BS_NIBBLER_CAPTURE);
        uint32_t m_cap = bs_core_get_nibbler_mode(tc_tog.core);
        bs_core_cmd_argbuf_entry_t batch[2] = {
            { BS_CORE_ARGBUF_BUFFER, 0u, 0ull,          0ull, 999u, 99u }, /* stale -> guard fallback */
            { BS_CORE_ARGBUF_BUFFER, 8u, vb.buf_id.raw, 0ull, 2u,   1u  }  /* valid -> must STILL be written */
        };
        int ab_rc = tc_tog.cv->write_argbuf(tc_tog.cmd, ab.buf_id, 1u, 1u, batch, 2u);
        const uint64_t *ab_u64 = (const uint64_t *)ab.cpu;
        int ab_safe_cont = (ab_rc == BS_CORE_ERR_INVALID && ab_u64 != NULL &&
                            ab_u64[0] != 0ull && ab_u64[1] != 0ull && ab_u64[0] != ab_u64[1]);

        /* tg_x == 0 must drop loudly instead of running 1 threadgroup */
        bs_core_dispatch_t dp0 = { 1u, 1u, 0u, 1u, 1u, 1u, 1u, 1u };
        tc_tog.cv->enc_dispatch(et, (bs_cpso_id){ 1ull }, 0u, &dp0);
        tc_tog.cv->enc_end(et);
        tc_tog.cv->enc_destroy(et);

        /* Switch CAPTURE -> OFF flushes log file cleanly */
        bs_core_set_nibbler_mode(tc_tog.core, BS_NIBBLER_OFF);
        uint32_t m_off = bs_core_get_nibbler_mode(tc_tog.core);
        bs_core_stats_t st_c = {};
        bs_core_get_stats(tc_tog.core, &st_c);
        core_test_destroy(&tc_tog);

        /* Verify Blacksmith/Nibbler/Nibbler_*.nibble was created and contains decoded errors */
        bs_mem::Str logs_dir = game_dir + "/Blacksmith/Nibbler";
        bs_mem::Str found_log;
        DIR *dp_dir = opendir(logs_dir.c_str());
        if (dp_dir) {
            for (struct dirent *de = readdir(dp_dir); de; de = readdir(dp_dir)) {
                if (strncmp(de->d_name, "Nibbler_", 8) == 0 && strstr(de->d_name, ".nibble") != NULL) {
                    found_log = logs_dir + "/" + de->d_name;
                    break;
                }
            }
            closedir(dp_dir);
        }
        bs_mem::Str auto_txt = found_log.empty() ? bs_mem::Str() : read_nibble_log_str(found_log.c_str());
        ok_c = (m_prof == BS_NIBBLER_PROFILE && st_p.contract_violations == 0ull &&
                m_cap == BS_NIBBLER_CAPTURE && m_off == BS_NIBBLER_OFF && ab_safe_cont &&
                st_c.contract_argbuf_bad >= 1ull && st_c.contract_drops >= 1ull &&
                auto_txt.find("argbuf_stale_slot") != bs_mem::Str::npos &&
                auto_txt.find("drop_zero_work") != bs_mem::Str::npos);
        if (!found_log.empty()) unlink(found_log.c_str());
        rmdir(logs_dir.c_str());
        rmdir((game_dir + "/Blacksmith").c_str());
    }
    if (saved_cwd[0]) (void)chdir(saved_cwd);
    CHECK(ok_c, "P11c_NIBBLER_LIVE_TOGGLE_AUTO_LOG_AND_SAFE_ARGBUF",
          "live toggle / auto-log / safe argbuf / tg==0 drop failed");
    cleanup_cap_dir(game_dir, tl_c);
}

/* P12: On-demand enc_profile_frame window (BS_CAPTURE_DIR unset, multi-CB precise dispatch). */
static void test_p12_on_demand_window_gpu(void) {
    bs_mem::Str tl;
    bs_mem::Str dir = make_cap_dir("p12", &tl);
    bs_mem::Str prof = dir + "/gpu_profile_live.txt";
    unsetenv("BS_CAPTURE_DIR");
    unsetenv("BS_CORE_PASS_TIMING_FRAME");
    unsetenv("BS_CORE_PROF_PRECISE");

    core_test_ctx_t tc;
    if (!core_test_init(&tc, NULL)) { CHECK(0, "P12_ON_DEMAND_WINDOW", "core_test_init failed"); goto done; }

    {
        bs_lib_id lid = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                          test_core_profiler_air_bytes(),
                                          test_core_profiler_air_len());
        bs_core_compute_pso_desc_t cpd = {};
        strcpy(cpd.cs_entry, "k_p8");
        bs_cpso_id cid = tc.sv->submit_cpso(tc.sh, &cpd, lid, NULL, 0u);
        tc.sv->flush_compiles(tc.sh);
        (void)tc.sv->drain_compiled(tc.sh);

        core_test_buf_t buf;
        (void)core_test_buf_create(&tc, 1024u, NULL, 0u, &buf);
        bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);

        int rc_arm = tc.cv->enc_profile_frame(enc, prof.c_str(), 1u);
        for (uint64_t cb = 1ull; cb <= 2ull; cb++) {
            tc.cv->enc_begin(enc);
            core_test_enc_bind_buf(&tc, enc, 0u, buf.buf_id, 0u);
            for (uint32_t i = 0u; i < 4u; i++) {
                core_test_enc_dispatch(&tc, enc, cid, 1u, 1u, 1u, 32u, 1u, 1u);
            }
            tc.cv->enc_end(enc);
            core_test_commit_wait(&tc, enc, cb);
        }
        int rc_end = tc.cv->enc_profile_frame(enc, NULL, 0u);
        /* Subsequent frame after disarm must NOT append to gpu_profile_live.txt. */
        tc.cv->enc_begin(enc);
        core_test_enc_bind_buf(&tc, enc, 0u, buf.buf_id, 0u);
        core_test_enc_dispatch(&tc, enc, cid, 1u, 1u, 1u, 32u, 1u, 1u);
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, 3ull);
        core_test_destroy(&tc);

        bs_mem::Str cap = read_file_str(prof.c_str());
        bool ok_rc = (rc_arm == BS_CORE_OK && rc_end == BS_CORE_OK);
        bool has_f1 = (cap.find("frame=1 ") != bs_mem::Str::npos);
        bool has_f2 = (cap.find("frame=2 ") != bs_mem::Str::npos);
        bool no_f3  = (cap.find("frame=3 ") == bs_mem::Str::npos);
        bool has_pr = (cap.find("disp_mode=precise") != bs_mem::Str::npos);
        bool has_td = (cap.find("TOP_DISPATCH:") != bs_mem::Str::npos &&
                       cap.find("calls=4") != bs_mem::Str::npos);
        CHECK(ok_rc && has_f1 && has_f2 && no_f3 && has_pr && has_td,
              "P12_ON_DEMAND_WINDOW",
              "rc=%d/%d f1=%d f2=%d no_f3=%d precise=%d top=%d",
              rc_arm, rc_end, has_f1 ? 1 : 0, has_f2 ? 1 : 0, no_f3 ? 1 : 0,
              has_pr ? 1 : 0, has_td ? 1 : 0);
    }

done:
    unlink(prof.c_str());
    cleanup_cap_dir(dir, tl);
}

/* P13: RT AS & Blit profiler tags + chronological DISP_TIMELINE/DISP_SUMMARY (precise=1 only). */
static void test_p13_rt_blit_tags_and_precise_timeline_gpu(void) {
    bs_mem::Str tl;
    bs_mem::Str dir = make_cap_dir("p13", &tl);
    bs_mem::Str prof_pr  = dir + "/gpu_profile_precise.txt";
    bs_mem::Str prof_rel = dir + "/gpu_profile_relaxed.txt";
    unsetenv("BS_CAPTURE_DIR");
    unsetenv("BS_CORE_PASS_TIMING_FRAME");
    unsetenv("BS_CORE_PROF_PRECISE");

    core_test_ctx_t tc;
    if (!core_test_init(&tc, NULL)) { CHECK(0, "P13_RT_BLIT_TAGS_AND_PRECISE_TIMELINE", "core_test_init failed"); goto done; }

    {
        bs_core_caps_t caps = {};
        tc.rv->get_caps(tc.res, &caps);
        core_test_buf_t bsrc = {}, bdst = {}, rt_vb = {}, rt_scr = {}, rt_inst = {};
        (void)core_test_buf_create(&tc, 256u, NULL, 0u, &bsrc);
        (void)core_test_buf_create(&tc, 256u, NULL, 0u, &bdst);

        bool tested_rt = false;
        bs_core_rt_build_ids_t blas_desc = {};
        bs_core_rt_build_ids_t tlas_desc = {};
        bs_as_id blas_as = { 0ull }, blas_cp = { 0ull }, tlas_as = { 0ull };
        if (caps.flags & BS_CORE_CAP_RT) {
            static const float verts[9] = { 0.0f, 1.0f, 0.0f, -1.0f, -1.0f, 0.0f, 1.0f, -1.0f, 0.0f };
            if (core_test_buf_create(&tc, sizeof(verts), verts, (uint32_t)sizeof(verts), &rt_vb)) {
                blas_desc.geom_count              = 1u;
                blas_desc.geoms[0].vb_id          = rt_vb.buf_id;
                blas_desc.geoms[0].vb_stride      = 12u;
                blas_desc.geoms[0].triangle_count = 1u;
                blas_desc.geoms[0].opaque         = 1u;
                bs_core_rt_as_sizes_t bsz = {}, tsz = {};
                tlas_desc.is_tlas    = 1u;
                tlas_desc.inst_count = 1u;
                if (tc.rv->rt_get_sizes(tc.res, &blas_desc, &bsz) == BS_CORE_OK && bsz.as_bytes > 0ull &&
                    tc.rv->rt_get_sizes(tc.res, &tlas_desc, &tsz) == BS_CORE_OK && tsz.as_bytes > 0ull) {
                    blas_as = tc.rv->create_as(tc.res, bsz.as_bytes);
                    blas_cp = tc.rv->create_as(tc.res, bsz.as_bytes);
                    tlas_as = tc.rv->create_as(tc.res, tsz.as_bytes);
                    uint64_t scr_sz = (bsz.build_scratch_bytes > tsz.build_scratch_bytes)
                                          ? bsz.build_scratch_bytes : tsz.build_scratch_bytes;
                    scr_sz = (scr_sz < 4096ull) ? 4096ull : ((scr_sz + 255ull) & ~255ull);
                    if (BS_AS_ID_IS_VALID(blas_as) && BS_AS_ID_IS_VALID(blas_cp) &&
                        BS_AS_ID_IS_VALID(tlas_as) &&
                        core_test_buf_create(&tc, scr_sz, NULL, 0u, &rt_scr) &&
                        core_test_buf_create(&tc, 256u, NULL, 0u, &rt_inst)) {
                        bs_core_rt_instance_ids_t inst = {};
                        inst.transform_4x3[0] = 1.0f; inst.transform_4x3[4] = 1.0f; inst.transform_4x3[8] = 1.0f;
                        inst.mask    = 0xFFu;
                        inst.blas_id = blas_as;
                        if (tc.rv->rt_write_instances(tc.res, rt_inst.buf_id, 0ull, &inst, 1u) == BS_CORE_OK) {
                            tlas_desc.inst_buf_id = rt_inst.buf_id;
                            tested_rt = true;
                        }
                    }
                }
            }
        }

        bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);
        bs_core_blit_copy_t bc = {};
        bc.copy_kind = 0u; bc.byte_size = 64u;
        bs_core_cmd_blit_ids_t bi = {};
        bi.src_buf = bsrc.buf_id; bi.dst_buf = bdst.buf_id;

        /* Frame 1: precise=1 -> TOP_DISPATCH + chronological DISP_TIMELINE + DISP_SUMMARY */
        int rc_a1 = tc.cv->enc_profile_frame(enc, prof_pr.c_str(), 1u);
        tc.cv->enc_begin(enc);
        tc.cv->enc_blit_copy(enc, &bi, &bc);
        if (tested_rt) {
            (void)tc.cv->enc_rt_build_as(enc, blas_as, &blas_desc, rt_scr.buf_id, 0ull);
            (void)tc.cv->enc_rt_build_as(enc, tlas_as, &tlas_desc, rt_scr.buf_id, 0ull);
            (void)tc.cv->enc_rt_copy_as(enc, blas_as, blas_cp);
        }
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, 1ull);
        int rc_e1 = tc.cv->enc_profile_frame(enc, NULL, 0u);

        /* Frame 2: precise=0 -> relaxed mode must NOT emit DISP_TIMELINE / DISP_SUMMARY */
        int rc_a2 = tc.cv->enc_profile_frame(enc, prof_rel.c_str(), 0u);
        tc.cv->enc_begin(enc);
        tc.cv->enc_blit_copy(enc, &bi, &bc);
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, 2ull);
        int rc_e2 = tc.cv->enc_profile_frame(enc, NULL, 0u);

        if (BS_AS_ID_IS_VALID(tlas_as)) tc.rv->destroy_as(tc.res, tlas_as, 2ull);
        if (BS_AS_ID_IS_VALID(blas_cp)) tc.rv->destroy_as(tc.res, blas_cp, 2ull);
        if (BS_AS_ID_IS_VALID(blas_as)) tc.rv->destroy_as(tc.res, blas_as, 2ull);
        if (BS_BUF_ID_IS_VALID(rt_inst.buf_id)) tc.mv->destroy_buf(tc.res, rt_inst.buf_id, 2ull);
        if (BS_BUF_ID_IS_VALID(rt_scr.buf_id))  tc.mv->destroy_buf(tc.res, rt_scr.buf_id,  2ull);
        if (BS_BUF_ID_IS_VALID(rt_vb.buf_id))   tc.mv->destroy_buf(tc.res, rt_vb.buf_id,   2ull);
        tc.mv->destroy_buf(tc.res, bdst.buf_id, 2ull);
        tc.mv->destroy_buf(tc.res, bsrc.buf_id, 2ull);
        core_test_destroy(&tc);

        bs_mem::Str cap_pr  = read_file_str(prof_pr.c_str());
        bs_mem::Str cap_rel = read_file_str(prof_rel.c_str());
        size_t tl_blit = cap_pr.find("DISP_TIMELINE:");
        size_t p_blit  = (tl_blit != bs_mem::Str::npos) ? cap_pr.find("blit     ", tl_blit) : bs_mem::Str::npos;
        size_t p_blas  = (tl_blit != bs_mem::Str::npos) ? cap_pr.find("rt_blas  ", tl_blit) : bs_mem::Str::npos;
        size_t p_tlas  = (tl_blit != bs_mem::Str::npos) ? cap_pr.find("rt_tlas  ", tl_blit) : bs_mem::Str::npos;
        size_t p_copy  = (tl_blit != bs_mem::Str::npos) ? cap_pr.find("rt_copy  ", tl_blit) : bs_mem::Str::npos;
        bool ok_rc     = (rc_a1 == BS_CORE_OK && rc_e1 == BS_CORE_OK &&
                          rc_a2 == BS_CORE_OK && rc_e2 == BS_CORE_OK);
        bool ok_top    = (cap_pr.find("TOP_DISPATCH:") != bs_mem::Str::npos &&
                          cap_pr.find("blit     ") != bs_mem::Str::npos &&
                          (!tested_rt || (cap_pr.find("rt_blas  ") != bs_mem::Str::npos &&
                                          cap_pr.find("rt_tlas  ") != bs_mem::Str::npos &&
                                          cap_pr.find("rt_copy  ") != bs_mem::Str::npos)));
        bool ok_order  = (p_blit != bs_mem::Str::npos) &&
                         (!tested_rt || (p_blas != bs_mem::Str::npos && p_tlas != bs_mem::Str::npos &&
                                         p_copy != bs_mem::Str::npos &&
                                         p_blit < p_blas && p_blas < p_tlas && p_tlas < p_copy));
        bool ok_sum    = (cap_pr.find(tested_rt ? "DISP_SUMMARY: ops=4 shown=4 "
                                                : "DISP_SUMMARY: ops=1 shown=1 ") != bs_mem::Str::npos &&
                          cap_pr.find("unaccounted=") != bs_mem::Str::npos);
        bool ok_rel    = (cap_rel.find("disp_mode=relaxed") != bs_mem::Str::npos &&
                          cap_rel.find("DISP_TIMELINE:") == bs_mem::Str::npos &&
                          cap_rel.find("DISP_SUMMARY:")  == bs_mem::Str::npos);
        CHECK(ok_rc && ok_top && ok_order && ok_sum && ok_rel,
              "P13_RT_BLIT_TAGS_AND_PRECISE_TIMELINE",
              "rc=%d/%d/%d/%d rt=%d top=%d order=%d sum=%d rel=%d\npr:\n%s\nrel:\n%s",
              rc_a1, rc_e1, rc_a2, rc_e2, tested_rt ? 1 : 0, ok_top ? 1 : 0,
              ok_order ? 1 : 0, ok_sum ? 1 : 0, ok_rel ? 1 : 0,
              cap_pr.c_str(), cap_rel.c_str());
    }

done:
    unlink(prof_pr.c_str());
    unlink(prof_rel.c_str());
    cleanup_cap_dir(dir, tl);
}

int main(void) {
    test_p1_private_upload_profiled();
    test_p2_fx_and_rt_profiled();
    test_p3_present_blit_and_dsrs_profiled();
    test_p4_overflow_warnings_and_256_cap();
    test_p5_span_pct_and_relaxed_default();
    test_p6_async_compute_queue_profiled();
    test_p8_profiler_4096_disp_cap();
    test_p9_icb_fused_parallel();
    test_p10_profiler_unbounded_aggs_and_icb_miss();
    test_p11_nibble128_capture_gated_log_gpu();
    test_p12_on_demand_window_gpu();
    test_p13_rt_blit_tags_and_precise_timeline_gpu();
    printf("BS_CORE_PROFILER_GPU_SUMMARY: fails=%d\n", g_fails);
    return g_fails ? 1 : 0;
}
