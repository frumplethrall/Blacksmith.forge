/*
 * Blacksmith/core/tests/test_bs_core_parallel.mm
 * Real Metal 4 GPU TDD test for Option A Core Lane 1-6 contracts + lock-free parallel encoding:
 *   1. Verifies all 7 Option A Core lane contract ABI versions and non-null function tables.
 *   2. Creates 1 Core context, 4 RGBA8 render targets, 1 shared vertex/color buffer via
 *      Option A get_buf_meta CPU pointer, and 1 MSL library + PSO.
 *   3. Spawns 4 pthreads, each owning its own bs_core_cmd_enc_t, concurrently encoding
 *      a render pass + draw with a distinct inline color into its own RT.
 *   4. Commits all 4 encoders in a single ordered dv->commit_encoders(disp, encs, 4, frame_n).
 *   5. Reads back all 4 RTs via cv->readback_texture and verifies exact RGBA pixels
 *      under MTL_DEBUG_LAYER=1.
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

#include "core_test_harness.h"
#include "bs_bellows_mem_cpp.hpp"
#include "bs_bellows_mem_ops.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

extern "C" {
const uint8_t *test_core_parallel_air_bytes(void);
uint32_t       test_core_parallel_air_len(void);
const uint8_t *test_core_parallel_inv_air_bytes(void);
uint32_t       test_core_parallel_inv_air_len(void);
}

@interface TestSlowMetalLayer : CAMetalLayer
@property (nonatomic, assign) uint32_t sleepFirstMs;
- (uint32_t)nextDrawableCallCount;
@end

@implementation TestSlowMetalLayer {
    uint32_t _nextCalls;
}
- (uint32_t)nextDrawableCallCount {
    return __atomic_load_n(&_nextCalls, __ATOMIC_ACQUIRE);
}
- (id<CAMetalDrawable>)nextDrawable {
    uint32_t n = __atomic_fetch_add(&_nextCalls, 1u, __ATOMIC_ACQ_REL) + 1u;
    if (n == 1u && self.sleepFirstMs > 0u) {
        usleep(self.sleepFirstMs * 1000u);
    }
    return [super nextDrawable];
}
@end

static void store_done(void *ctx, uint64_t frame_n) {
    uint64_t *cell = (uint64_t *)ctx;
    uint64_t cur = __atomic_load_n(cell, __ATOMIC_ACQUIRE);
    while (cur < frame_n &&
           !__atomic_compare_exchange_n(cell, &cur, frame_n, 1, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {}
}

struct worker_arg {
    core_test_ctx_t   *tc;
    bs_core_cmd_enc_t *enc;
    bs_tex_id          rt_tex;
    bs_pso_id          pso;
    bs_buf_id          vbuf;
    float              rgba[4];
};

static void *encode_worker(void *p) {
    worker_arg *w = (worker_arg *)p;
    core_test_ctx_t *tc = w->tc;
    bs_tex_id no_tex = { 0ull };

    tc->cv->enc_begin(w->enc);

    bs_core_pass_desc_t bp;
    (void)bs_mem_zero(NULL, &bp, sizeof(bp));
    bp.load_action  = BS_CORE_LOAD_CLEAR;
    bp.store_action = BS_CORE_STORE_STORE;
    core_test_enc_begin_pass_tex(tc, w->enc, &bp, w->rt_tex, no_tex);

    bs_core_viewport_scissor_t vp;
    (void)bs_mem_zero(NULL, &vp, sizeof(vp));
    vp.vp_w = 32.0f; vp.vp_h = 32.0f; vp.vp_zfar = 1.0f;
    vp.sc_w = 32u; vp.sc_h = 32u;
    tc->cv->enc_set_viewport_scissor(w->enc, &vp);

    core_test_enc_set_pso(tc, w->enc, w->pso);
    core_test_enc_bind_buf(tc, w->enc, 0u, w->vbuf, 0u);
    tc->cv->enc_set_inline_bytes(w->enc, 1u, w->rgba, (uint32_t)sizeof(w->rgba));

    bs_core_draw_t dr;
    (void)bs_mem_zero(NULL, &dr, sizeof(dr));
    dr.prim_type      = BS_CORE_PRIM_TRIANGLE;
    dr.vertex_start   = 0u;
    dr.vertex_count   = 3u;
    dr.instance_count = 1u;
    tc->cv->enc_draw(w->enc, &dr);

    tc->cv->enc_end_pass(w->enc);
    tc->cv->enc_end(w->enc);
    return NULL;
}

int main(void) {
    @autoreleasepool {
        bs_tex_id no_tex = { 0ull };
        uint64_t done_cell = 0ull;
        bs_core_create_info_t ci;
        (void)bs_mem_zero(NULL, &ci, sizeof(ci));
        ci.done_cb  = store_done;
        ci.done_ctx = &done_cell;

        core_test_ctx_t tc;
        if (!core_test_init(&tc, &ci)) {
            fprintf(stderr, "FAIL: core_test_init\n");
            return 2;
        }
        if (tc.mv->abi_version != BS_CORE_MEMORY_CONTRACT_ABI_V1 ||
            tc.rv->abi_version != BS_CORE_RESOURCE_CONTRACT_ABI_V1 ||
            tc.sv->abi_version != BS_CORE_SHADER_CONTRACT_ABI_V1 ||
            tc.cv->abi_version != BS_CORE_CMD_CONTRACT_ABI_V1 ||
            tc.dv->abi_version != BS_CORE_DISPLAY_CONTRACT_ABI_V1 ||
            tc.yv->abi_version != BS_CORE_SYNC_CONTRACT_ABI_V1 ||
            tc.pv->abi_version != BS_CORE_POLISH_CONTRACT_ABI_V1 ||
            !tc.mv->create_buf || !tc.dv->commit_encoders) {
            fprintf(stderr, "FAIL: Option A Core contracts invalid\n");
            core_test_destroy(&tc);
            return 1;
        }

        /* 1. Direct zero-copy UMA shared vertex buffer */
        core_test_buf_t vbuf;
        if (!core_test_buf_create(&tc, 256u, NULL, 0u, &vbuf) || !vbuf.cpu || vbuf.bytes < 256u) {
            fprintf(stderr, "FAIL: core_test_buf_create(vbuf)\n");
            core_test_destroy(&tc);
            return 3;
        }
        const float tri[6] = { -1.0f, -1.0f,  3.0f, -1.0f,  -1.0f, 3.0f };
        (void)bs_mem_copy(NULL, vbuf.cpu, sizeof(tri), tri, sizeof(tri));

        /* 2. 4 independent RGBA8 render targets */
        bs_tex_id rts[4];
        for (uint32_t i = 0u; i < 4u; i++) {
            bs_core_texture_desc_t td;
            (void)bs_mem_zero(NULL, &td, sizeof(td));
            td.width        = 32u;
            td.height       = 32u;
            td.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
            td.mip_levels   = 1u;
            td.sample_count = 1u;
            td.usage_flags  = 1u | 2u;
            rts[i] = tc.mv->create_tex(tc.res, &td);
            if (!BS_TEX_ID_IS_VALID(rts[i])) {
                fprintf(stderr, "FAIL: create_tex %u\n", i);
                core_test_destroy(&tc);
                return 5;
            }
        }

        /* 3. Install precompiled AIR library + PSO directly */
        bs_lib_id lib1 = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                           test_core_parallel_air_bytes(),
                                           test_core_parallel_air_len());
        bs_core_pso_desc_t pd;
        (void)bs_mem_zero(NULL, &pd, sizeof(pd));
        pd.color_format     = BS_CORE_FMT_RGBA8_UNORM;
        pd.color_write_mask = 0xFu;
        pd.sample_count     = 1u;
        strcpy(pd.vs_entry, "vs_main");
        strcpy(pd.fs_entry, "fs_main");
        bs_pso_id pso1 = tc.sv->submit_pso(tc.sh, &pd, lib1, lib1, NULL, 0u, NULL, 0u);
        tc.sv->flush_compiles(tc.sh);

        /* 4. Create 4 independent encoders & encode concurrently on 4 worker pthreads */
        const float colors[4][4] = {
            { 1.0f, 0.0f, 0.0f, 1.0f }, /* Red    */
            { 0.0f, 1.0f, 0.0f, 1.0f }, /* Green  */
            { 0.0f, 0.0f, 1.0f, 1.0f }, /* Blue   */
            { 1.0f, 1.0f, 0.0f, 1.0f }  /* Yellow */
        };
        const uint8_t expect[4][4] = {
            { 255,   0,   0, 255 },
            {   0, 255,   0, 255 },
            {   0,   0, 255, 255 },
            { 255, 255,   0, 255 }
        };

        bs_core_cmd_enc_t *encs[4];
        worker_arg args[4];
        pthread_t thrs[4];
        for (uint32_t i = 0u; i < 4u; i++) {
            encs[i] = tc.cv->enc_create(tc.cmd, 0u);
            if (!encs[i]) { fprintf(stderr, "FAIL: enc_create %u\n", i); return 6; }
            args[i].tc     = &tc;
            args[i].enc    = encs[i];
            args[i].rt_tex = rts[i];
            args[i].pso    = pso1;
            args[i].vbuf   = vbuf.buf_id;
            (void)bs_mem_copy(NULL, args[i].rgba, sizeof(colors[i]), colors[i], sizeof(colors[i]));
        }

        for (uint32_t i = 0u; i < 4u; i++) {
            pthread_create(&thrs[i], NULL, encode_worker, &args[i]);
        }
        for (uint32_t i = 0u; i < 4u; i++) {
            pthread_join(thrs[i], NULL);
        }

        /* 5. Commit ALL 4 encoders in a single ordered Metal 4 queue submission */
        tc.dv->commit_encoders(tc.disp, encs, 4u, 1ull);
        tc.yv->wait_idle(tc.sync, 5000u);

        if (__atomic_load_n(&done_cell, __ATOMIC_ACQUIRE) < 1ull) {
            fprintf(stderr, "FAIL: done_cell=%llu < 1\n", (unsigned long long)done_cell);
            return 7;
        }

        /* 6. Read back each RT directly into CPU memory and verify exact pixels */
        uint8_t img[32u * 32u * 4u];
        for (uint32_t i = 0u; i < 4u; i++) {
            (void)bs_mem_zero(NULL, img, sizeof(img));
            if (tc.cv->readback_texture(tc.cmd, rts[i], 0u, 0u, 0u, 32u, 32u, 32u * 4u,
                                        img, (uint32_t)sizeof(img)) != BS_CORE_OK) {
                fprintf(stderr, "FAIL: readback_texture %u\n", i);
                return 8;
            }
            const uint8_t *px = img + (16u * 32u + 16u) * 4u;
            if (px[0] != expect[i][0] || px[1] != expect[i][1] ||
                px[2] != expect[i][2] || px[3] != expect[i][3]) {
                fprintf(stderr, "FAIL: RT%u pixel=(%u,%u,%u,%u) expect=(%u,%u,%u,%u)\n",
                        i, px[0], px[1], px[2], px[3],
                        expect[i][0], expect[i][1], expect[i][2], expect[i][3]);
                return 9;
            }
        }

        /* 7. Verify MTLMathModeFast on MSL 4.0 compute + scoped [[position, invariant]] vertex compile */
        core_test_buf_t fm_in, fm_out;
        bs_tex_id reassoc_tex = { 0ull };
        bs_cpso_id fm_cpso = { 0ull };
        bs_pso_id reassoc_pso = { 0ull };
        {
            if (!core_test_buf_create(&tc, 64u, NULL, 0u, &fm_in) ||
                !core_test_buf_create(&tc, 64u, NULL, 0u, &fm_out)) {
                fprintf(stderr, "FAIL: fastmath buffer create\n");
                return 10;
            }
            float *in_f  = (float *)fm_in.cpu;
            float *out_f = (float *)fm_out.cpu;
            uint32_t pos_inf_bits = 0x7F800000u;
            (void)bs_mem_copy(NULL, in_f, sizeof(pos_inf_bits), &pos_inf_bits, sizeof(pos_inf_bits));
            out_f[0] = -1.0f;

            bs_lib_id fm_lib = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                                 test_core_parallel_air_bytes(),
                                                 test_core_parallel_air_len());
            bs_core_compute_pso_desc_t cpd;
            (void)bs_mem_zero(NULL, &cpd, sizeof(cpd));
            strcpy(cpd.cs_entry, "cs_fastmath");
            fm_cpso = tc.sv->submit_cpso(tc.sh, &cpd, fm_lib, NULL, 0u);

            /* Also ensure a shader explicitly declaring [[position, invariant]] loads cleanly */
            bs_lib_id inv_lib = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                                  test_core_parallel_inv_air_bytes(),
                                                  test_core_parallel_inv_air_len());
            bs_core_pso_desc_t ipd;
            (void)bs_mem_zero(NULL, &ipd, sizeof(ipd));
            ipd.color_format = BS_CORE_FMT_RGBA8_UNORM;
            ipd.color_write_mask = 0xFu; ipd.sample_count = 1u;
            strcpy(ipd.vs_entry, "vs_inv"); strcpy(ipd.fs_entry, "fs_inv");
            (void)tc.sv->submit_pso(tc.sh, &ipd, inv_lib, inv_lib, NULL, 0u, NULL, 0u);

            bs_core_texture_desc_t rtd;
            (void)bs_mem_zero(NULL, &rtd, sizeof(rtd));
            rtd.width = 32u; rtd.height = 32u;
            rtd.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
            rtd.mip_levels = 1u; rtd.sample_count = 1u; rtd.usage_flags = 1u | 2u;
            reassoc_tex = tc.mv->create_tex(tc.res, &rtd);

            bs_lib_id noninv_lib = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                                     test_core_parallel_air_bytes(),
                                                     test_core_parallel_air_len());
            bs_core_pso_desc_t rpd;
            (void)bs_mem_zero(NULL, &rpd, sizeof(rpd));
            rpd.color_format = BS_CORE_FMT_RGBA8_UNORM;
            rpd.color_write_mask = 0xFu; rpd.sample_count = 1u;
            strcpy(rpd.vs_entry, "vs_reassoc"); strcpy(rpd.fs_entry, "fs_reassoc");
            reassoc_pso = tc.sv->submit_pso(tc.sh, &rpd, noninv_lib, noninv_lib, NULL, 0u, NULL, 0u);
            tc.sv->flush_compiles(tc.sh);

            in_f[1] = 1.0f;
            tc.cv->enc_begin(encs[0]);
            core_test_enc_bind_buf(&tc, encs[0], 0u, fm_in.buf_id, 0u);
            core_test_enc_bind_buf(&tc, encs[0], 1u, fm_out.buf_id, 0u);
            core_test_enc_dispatch(&tc, encs[0], fm_cpso, 1u, 1u, 1u, 1u, 1u, 1u);

            bs_core_pass_desc_t rp;
            (void)bs_mem_zero(NULL, &rp, sizeof(rp));
            rp.load_action = BS_CORE_LOAD_CLEAR; rp.store_action = BS_CORE_STORE_STORE;
            core_test_enc_begin_pass_tex(&tc, encs[0], &rp, reassoc_tex, no_tex);
            core_test_enc_set_pso(&tc, encs[0], reassoc_pso);
            core_test_enc_bind_buf(&tc, encs[0], 0u, fm_in.buf_id, 4u);
            bs_core_draw_t dr = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };
            tc.cv->enc_draw(encs[0], &dr);
            tc.cv->enc_end_pass(encs[0]);
            tc.cv->enc_end(encs[0]);
            tc.dv->commit_encoders(tc.disp, &encs[0], 1u, 2ull);
            tc.yv->wait_idle(tc.sync, 5000u);

            uint32_t out_bits = 0u;
            (void)bs_mem_copy(NULL, &out_bits, sizeof(out_bits), out_f, sizeof(out_bits));
            if (out_bits != 0u) {
                fprintf(stderr, "FAIL: MTLMathModeFast not active on MSL 4.0 compute (Inf*0.0f -> 0x%08x, expected 0.0f)\n",
                        out_bits);
                return 11;
            }
            (void)bs_mem_zero(NULL, img, sizeof(img));
            (void)tc.cv->readback_texture(tc.cmd, reassoc_tex, 0u, 0u, 0u, 32u, 32u, 32u * 4u,
                                          img, (uint32_t)sizeof(img));
            const uint8_t *rpx = img + (24u * 32u + 24u) * 4u;
            if (rpx[1] != 255u) {
                fprintf(stderr, "FAIL: non-invariant vertex shader was forced into preserveInvariance=YES (pixel=(%u,%u,%u,%u), expected green)\n",
                        rpx[0], rpx[1], rpx[2], rpx[3]);
                return 12;
            }
        }

        /* 8. Verify BS_CORE_LOAD_FRAG_ONLY_BARRIER downgrades Compute->Render barrier from bar=2 (vtx) to bar=1 (frag) */
        {
            bs_core_cmd_enc_t *b_enc = tc.cv->enc_create(tc.cmd, 1u);
            if (!b_enc) { fprintf(stderr, "FAIL: enc_create(b_enc)\n"); return 13; }

            tc.cv->enc_begin(b_enc);
            core_test_enc_bind_buf(&tc, b_enc, 0u, fm_in.buf_id, 0u);
            core_test_enc_bind_buf(&tc, b_enc, 1u, fm_out.buf_id, 0u);
            core_test_enc_dispatch(&tc, b_enc, fm_cpso, 1u, 1u, 1u, 1u, 1u, 1u);

            bs_core_pass_desc_t rp;
            (void)bs_mem_zero(NULL, &rp, sizeof(rp));
            rp.load_action  = BS_CORE_LOAD_CLEAR | BS_CORE_LOAD_FRAG_ONLY_BARRIER;
            rp.store_action = BS_CORE_STORE_STORE;
            core_test_enc_begin_pass_tex(&tc, b_enc, &rp, reassoc_tex, no_tex);
            core_test_enc_set_pso(&tc, b_enc, reassoc_pso);
            core_test_enc_bind_buf(&tc, b_enc, 0u, fm_in.buf_id, 4u);
            bs_core_draw_t dr = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };
            tc.cv->enc_draw(b_enc, &dr);
            tc.cv->enc_end_pass(b_enc);
            tc.cv->enc_end(b_enc);
            tc.dv->commit_encoders(tc.disp, &b_enc, 1u, 3ull);
            tc.yv->wait_idle(tc.sync, 5000u);

            bs_core_enc_receipts_t rec_b;
            tc.cv->enc_get_receipts(b_enc, &rec_b);
            tc.cv->enc_destroy(b_enc);
            if (rec_b.barriers_frag < 1ull || rec_b.barriers_vtx != 0ull) {
                fprintf(stderr, "FAIL: BS_CORE_LOAD_FRAG_ONLY_BARRIER did not downgrade Compute->Render to bar=1 (frag=%llu vtx=%llu)\n",
                        (unsigned long long)rec_b.barriers_frag, (unsigned long long)rec_b.barriers_vtx);
                return 14;
            }
        }

        for (uint32_t i = 0u; i < 4u; i++) {
            tc.cv->enc_destroy(encs[i]);
        }
        core_test_destroy(&tc);

        /* 9. Shot 30 TDD: 8-chamber rapid-fire latest-wins chaingun present */
        {
            TestSlowMetalLayer *layer = [TestSlowMetalLayer layer];
            layer.drawableSize = CGSizeMake(64, 64);
            layer.sleepFirstMs = 30u;

            uint32_t fault_count = 0u;
            bs_core_create_info_t pci;
            (void)bs_mem_zero(NULL, &pci, sizeof(pci));
            pci.metal_layer   = (__bridge void *)layer;
            pci.disable_vsync = 1u;
            pci.fault_cb      = [](void *ctx, uint32_t) {
                __atomic_fetch_add((uint32_t *)ctx, 1u, __ATOMIC_RELAXED);
            };
            pci.fault_ctx     = &fault_count;

            core_test_ctx_t ptc;
            if (!core_test_init(&ptc, &pci)) { fprintf(stderr, "FAIL: core_test_init(chaingun)\n"); return 15; }

            bs_core_texture_desc_t bt;
            (void)bs_mem_zero(NULL, &bt, sizeof(bt));
            bt.width        = 64u;
            bt.height       = 64u;
            bt.pixel_format = BS_CORE_FMT_BGRA8_UNORM;
            bt.mip_levels   = 1u;
            bt.sample_count = 1u;
            bt.usage_flags  = 1u | 2u; /* RenderTarget | ShaderRead (Private) */
            bs_tex_id back_tex = ptc.mv->create_tex(ptc.res, &bt);
            if (!BS_TEX_ID_IS_VALID(back_tex)) {
                fprintf(stderr, "FAIL: create_tex(chaingun backbuffer)\n");
                core_test_destroy(&ptc);
                return 16;
            }

            bs_core_cmd_enc_t *penc = ptc.cv->enc_primary(ptc.cmd);
            const uint32_t kBurst = 8u;
            for (uint32_t f = 1u; f <= kBurst; f++) {
                ptc.cv->enc_begin(penc);
                bs_core_pass_desc_t cp;
                (void)bs_mem_zero(NULL, &cp, sizeof(cp));
                cp.load_action   = BS_CORE_LOAD_CLEAR;
                cp.store_action  = BS_CORE_STORE_STORE;
                cp.clear_rgba[0] = (float)f / (float)kBurst;
                cp.clear_rgba[3] = 1.0f;
                core_test_enc_begin_pass_tex(&ptc, penc, &cp, back_tex, no_tex);
                ptc.cv->enc_end_pass(penc);
                ptc.dv->present_copy(ptc.disp, penc, back_tex, (uint64_t)f);
                ptc.cv->enc_end(penc);
                ptc.dv->commit_encoders(ptc.disp, &penc, 1u, (uint64_t)f);
            }

            ptc.yv->wait_idle(ptc.sync, 5000u);
            /* Let the presenter finish call #1 (30 ms) plus any latest-wins drain */
            usleep(60000);

            bs_core_stats_t pst;
            bs_core_get_stats(ptc.core, &pst);
            uint32_t nd_calls = [layer nextDrawableCallCount];
            core_test_destroy(&ptc);

            if (fault_count != 0u) {
                fprintf(stderr, "FAIL: chaingun present hit %u GPU faults\n", fault_count);
                return 17;
            }
            if (pst.present_flips != (uint64_t)kBurst || pst.present_copies != 0ull) {
                fprintf(stderr, "FAIL: chaingun expected %u/8 zero-copy flips (flips=%llu copies=%llu nd_calls=%u)\n",
                        kBurst, (unsigned long long)pst.present_flips,
                        (unsigned long long)pst.present_copies, nd_calls);
                return 18;
            }
            if (nd_calls == 0u || nd_calls > 3u) {
                fprintf(stderr, "FAIL: chaingun did not drop stale frames (nd_calls=%u, expected 1..3 for 8-frame burst)\n",
                        nd_calls);
                return 19;
            }
        }

        /* 10. Shot 31 TDD: Cross-frame Compute/Fragment overlap after zero-copy swapped backbuffer */
        {
            auto run_case = [&](int do_zero_copy_swap, unsigned long long *out_bar_comp,
                                unsigned long long *out_bar_frag) -> int {
                CAMetalLayer *ml = [CAMetalLayer layer];
                ml.drawableSize = CGSizeMake(64, 64);

                setenv("BS_CORE_ENC_STATS", "1", 1);
                bs_core_create_info_t ci31;
                (void)bs_mem_zero(NULL, &ci31, sizeof(ci31));
                ci31.metal_layer   = (__bridge void *)ml;
                ci31.disable_vsync = 1u;
                core_test_ctx_t tc31;
                int ok31 = core_test_init(&tc31, &ci31);
                unsetenv("BS_CORE_ENC_STATS");
                if (!ok31) return -1;

                bs_buf_id buf31 = tc31.mv->create_buf(tc31.res, 64u, NULL, 0u);
                bs_core_texture_desc_t td31;
                (void)bs_mem_zero(NULL, &td31, sizeof(td31));
                td31.width = 64u; td31.height = 64u;
                td31.pixel_format = BS_CORE_FMT_BGRA8_UNORM;
                td31.mip_levels = 1u; td31.sample_count = 1u;
                td31.usage_flags = 1u | 2u;
                bs_tex_id tex31 = tc31.mv->create_tex(tc31.res, &td31);

                bs_lib_id lib31 = tc31.sv->submit_lib(tc31.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                                      test_core_parallel_air_bytes(),
                                                      test_core_parallel_air_len());
                bs_core_compute_pso_desc_t cpd31;
                (void)bs_mem_zero(NULL, &cpd31, sizeof(cpd31));
                strcpy(cpd31.cs_entry, "k_noop");
                bs_cpso_id cpso31 = tc31.sv->submit_cpso(tc31.sh, &cpd31, lib31, NULL, 0u);
                tc31.sv->flush_compiles(tc31.sh);
                (void)tc31.sv->drain_compiled(tc31.sh);

                bs_core_cmd_enc_t *e31 = tc31.cv->enc_primary(tc31.cmd);

                /* Frame 1: Render pass storing only tex31; optionally zero-copy swap via present_copy */
                tc31.cv->enc_begin(e31);
                bs_core_pass_desc_t rp1;
                (void)bs_mem_zero(NULL, &rp1, sizeof(rp1));
                rp1.load_action  = BS_CORE_LOAD_CLEAR;
                rp1.store_action = BS_CORE_STORE_STORE;
                core_test_enc_begin_pass_tex(&tc31, e31, &rp1, tex31, no_tex);
                tc31.cv->enc_end_pass(e31);
                if (do_zero_copy_swap) {
                    tc31.dv->present_copy(tc31.disp, e31, tex31, 1ull);
                }
                tc31.cv->enc_end(e31);
                tc31.dv->commit_encoders(tc31.disp, &e31, 1u, 1ull);

                /* Frame 2: Opens with a pure-buffer compute dispatch, then a render pass */
                tc31.cv->enc_begin(e31);
                core_test_enc_bind_buf(&tc31, e31, 0u, buf31, 0u);
                core_test_enc_dispatch(&tc31, e31, cpso31, 1u, 1u, 1u, 1u, 1u, 1u);
                core_test_enc_begin_pass_tex(&tc31, e31, &rp1, tex31, no_tex);
                tc31.cv->enc_end_pass(e31);
                tc31.cv->enc_end(e31);
                tc31.dv->commit_encoders(tc31.disp, &e31, 1u, 2ull);
                tc31.yv->wait_idle(tc31.sync, 5000u);

                bs_core_enc_receipts_t rec31;
                tc31.cv->enc_get_receipts(e31, &rec31);
                core_test_destroy(&tc31);

                *out_bar_comp = (unsigned long long)rec31.barriers_comp;
                *out_bar_frag = (unsigned long long)rec31.barriers_frag;
                return 0;
            };

            unsigned long long bc_swap = 999ull, bf_swap = 0ull;
            unsigned long long bc_noswap = 0ull, bf_noswap = 0ull;
            if (run_case(1, &bc_swap, &bf_swap) != 0 || run_case(0, &bc_noswap, &bf_noswap) != 0) {
                fprintf(stderr, "FAIL: Shot 31 cross-frame compute test setup failed\n");
                return 20;
            }
            if (bc_swap != 0ull) {
                fprintf(stderr, "FAIL: Frame 2 opening compute stalled on swapped-out Frame 1 fragment (barriers_comp=%llu, expected 0)\n",
                        bc_swap);
                return 21;
            }
            if (bc_noswap < 1ull) {
                fprintf(stderr, "FAIL: Frame 2 opening compute skipped barrier after non-swapped offscreen RT (barriers_comp=%llu, expected >=1)\n",
                        bc_noswap);
                return 22;
            }
        }

        /* 11. Shot 33 TDD: bs_core compiler pool aligns to non_eff_cores - 1 (hard cap 16, Super-first) */
        {
            uint32_t non_eff = 0u;
            int nlevels = 0;
            size_t nsz = sizeof(nlevels);
            if (sysctlbyname("hw.nperflevels", &nlevels, &nsz, NULL, 0) == 0 && nlevels > 0) {
                for (int i = 0; i < nlevels && i < 8; i++) {
                    char kname[64], kcpu[64], name[64];
                    int lcpu = 0;
                    size_t namesz = sizeof(name), cpusz = sizeof(lcpu);
                    snprintf(kname, sizeof(kname), "hw.perflevel%d.name", i);
                    snprintf(kcpu,  sizeof(kcpu),  "hw.perflevel%d.logicalcpu", i);
                    name[0] = '\0';
                    (void)sysctlbyname(kname, name, &namesz, NULL, 0);
                    if (sysctlbyname(kcpu, &lcpu, &cpusz, NULL, 0) != 0 || lcpu <= 0) continue;
                    if (strcmp(name, "Efficiency") == 0) continue;
                    non_eff += (uint32_t)lcpu;
                }
            }
            if (non_eff == 0u) {
                long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
                non_eff = (ncpu > 0) ? (uint32_t)ncpu : 2u;
            }
            uint32_t want_workers = (non_eff > 1u) ? (non_eff - 1u) : 1u;
            if (want_workers > 16u) want_workers = 16u;

            bs_core_create_info_t ci33;
            (void)bs_mem_zero(NULL, &ci33, sizeof(ci33));
            core_test_ctx_t tc33;
            int ok33 = core_test_init(&tc33, &ci33);
            unsigned long got_workers = 0ul;
            if (ok33) {
                bs_core_shader_build_stats_t sst33;
                (void)bs_mem_zero(NULL, &sst33, sizeof(sst33));
                tc33.sv->get_build_stats(tc33.sh, &sst33);
                got_workers = (unsigned long)sst33.pool_workers;
                core_test_destroy(&tc33);
            }
            if (got_workers != (unsigned long)want_workers || got_workers > 16ul) {
                fprintf(stderr, "FAIL: bs_core compiler pool workers=%lu (expected non_eff-1=%u, cap=16)\n",
                        got_workers, want_workers);
                return 23;
            }
        }

        /* 12. Shot 36 TDD: Unified Metal 4 MTL4ComputeCommandEncoder keeps interleaved Dispatch<->Blit
         * inside 1 single compute encoder using intra-encoder barriers (zero encoder close/reopen). */
        {
            setenv("BS_CORE_ENC_STATS", "1", 1);
            bs_core_create_info_t ci36;
            (void)bs_mem_zero(NULL, &ci36, sizeof(ci36));
            core_test_ctx_t tc36;
            int ok36 = core_test_init(&tc36, &ci36);
            unsetenv("BS_CORE_ENC_STATS");
            if (!ok36) { fprintf(stderr, "FAIL: Shot 36 core_test_init\n"); return 24; }

            core_test_buf_t bufs36[4];
            for (uint32_t b = 0u; b < 4u; b++) {
                (void)core_test_buf_create(&tc36, 64u, NULL, 0u, &bufs36[b]);
            }
            bs_lib_id lib36 = tc36.sv->submit_lib(tc36.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                                  test_core_parallel_air_bytes(),
                                                  test_core_parallel_air_len());
            bs_core_compute_pso_desc_t cp1, cp2;
            (void)bs_mem_zero(NULL, &cp1, sizeof(cp1));
            strcpy(cp1.cs_entry, "k_write");
            bs_cpso_id cpso1 = tc36.sv->submit_cpso(tc36.sh, &cp1, lib36, NULL, 0u);
            (void)bs_mem_zero(NULL, &cp2, sizeof(cp2));
            strcpy(cp2.cs_entry, "k_add");
            bs_cpso_id cpso2 = tc36.sv->submit_cpso(tc36.sh, &cp2, lib36, NULL, 0u);
            tc36.sv->flush_compiles(tc36.sh);
            (void)tc36.sv->drain_compiled(tc36.sh);

            bs_core_cmd_enc_t *e36 = tc36.cv->enc_primary(tc36.cmd);
            tc36.cv->enc_begin(e36);

            /* Dispatch 1: buf0[0] = 100 */
            core_test_enc_bind_buf(&tc36, e36, 0u, bufs36[0].buf_id, 0u);
            core_test_enc_dispatch(&tc36, e36, cpso1, 1u, 1u, 1u, 1u, 1u, 1u);

            /* Blit 1: buf0 -> buf1 */
            bs_core_blit_copy_t b1;
            (void)bs_mem_zero(NULL, &b1, sizeof(b1));
            b1.copy_kind = 0u; b1.byte_size = 16u;
            bs_core_cmd_blit_ids_t bi1;
            (void)bs_mem_zero(NULL, &bi1, sizeof(bi1));
            bi1.src_buf = bufs36[0].buf_id;
            bi1.dst_buf = bufs36[1].buf_id;
            tc36.cv->enc_blit_copy(e36, &bi1, &b1);

            /* Dispatch 2: buf2[0] = buf1[0] + 23 */
            core_test_enc_bind_buf(&tc36, e36, 0u, bufs36[1].buf_id, 0u);
            core_test_enc_bind_buf(&tc36, e36, 1u, bufs36[2].buf_id, 0u);
            core_test_enc_dispatch(&tc36, e36, cpso2, 1u, 1u, 1u, 1u, 1u, 1u);

            /* Blit 2: buf2 -> buf3 */
            bs_core_blit_copy_t b2;
            (void)bs_mem_zero(NULL, &b2, sizeof(b2));
            b2.copy_kind = 0u; b2.byte_size = 16u;
            bs_core_cmd_blit_ids_t bi2;
            (void)bs_mem_zero(NULL, &bi2, sizeof(bi2));
            bi2.src_buf = bufs36[2].buf_id;
            bi2.dst_buf = bufs36[3].buf_id;
            tc36.cv->enc_blit_copy(e36, &bi2, &b2);

            tc36.cv->enc_end(e36);
            tc36.dv->commit_encoders(tc36.disp, &e36, 1u, 1ull);
            tc36.yv->wait_idle(tc36.sync, 5000u);

            const uint32_t *b4 = (const uint32_t *)bufs36[3].cpu;
            uint32_t got_val = b4 ? b4[0] : 0u;

            bs_core_enc_receipts_t rec36;
            tc36.cv->enc_get_receipts(e36, &rec36);
            core_test_destroy(&tc36);

            unsigned long long n_blit  = (unsigned long long)rec36.blit_encs;
            unsigned long long n_comp  = (unsigned long long)rec36.comp_encs;
            unsigned long long n_intra = (unsigned long long)rec36.barriers_intra;
            if (got_val != 123u) {
                fprintf(stderr, "FAIL: Shot 36 unified compute+blit result=%u (expected 123)\n", got_val);
                return 25;
            }
            if ((n_blit + n_comp) != 1ull || n_intra < 3ull) {
                fprintf(stderr, "FAIL: Shot 36 interleaved Dispatch<->Blit opened %llu encoders (comp=%llu blit=%llu intra=%llu, expected total=1 intra>=3)\n",
                        n_blit + n_comp, n_comp, n_blit, n_intra);
                return 26;
            }
        }

        /* 13. Shot 39 TDD: Order-preserving GPU-ICB stream compaction (>524K sparse draws) +
         * compacted gl_DrawID (spvDrawIndex) preservation + per-PSO single-encode hints. */
        {
            core_test_ctx_t tc39;
            if (!core_test_init(&tc39, NULL)) { fprintf(stderr, "FAIL: Shot 39 core_test_init\n"); return 27; }

            bs_tex_id rt39[2];
            for (uint32_t ti = 0u; ti < 2u; ti++) {
                bs_core_texture_desc_t td;
                (void)bs_mem_zero(NULL, &td, sizeof(td));
                td.width = 32u; td.height = 32u;
                td.pixel_format = BS_CORE_FMT_RGBA8_UNORM; td.mip_levels = 1u; td.sample_count = 1u;
                td.usage_flags = 1u | 2u;
                rt39[ti] = tc39.mv->create_tex(tc39.res, &td);
            }

            uint32_t idxs[3] = { 0u, 1u, 2u };
            bs_buf_id ib39 = tc39.mv->create_buf(tc39.res, (uint64_t)sizeof(idxs), idxs, (uint32_t)sizeof(idxs));

            const uint32_t kSparseN = 600000u;
            uint32_t *sparse = (uint32_t *)bs_mem_host_calloc(NULL, (size_t)kSparseN * 5u, sizeof(uint32_t));
            if (!sparse) { core_test_destroy(&tc39); return 28; }
            sparse[0u * 5u + 0u] = 3u; sparse[0u * 5u + 1u] = 1u; sparse[0u * 5u + 4u] = 0u;
            sparse[300000u * 5u + 0u] = 3u; sparse[300000u * 5u + 1u] = 1u; sparse[300000u * 5u + 4u] = 1u;
            sparse[599999u * 5u + 0u] = 3u; sparse[599999u * 5u + 1u] = 1u; sparse[599999u * 5u + 4u] = 2u;
            bs_buf_id sparse_buf = tc39.mv->create_buf(tc39.res, (uint64_t)kSparseN * 20u,
                                                       sparse, kSparseN * 20u);
            bs_mem_host_free(NULL, sparse);

            uint32_t did_ind[64u * 5u];
            (void)bs_mem_zero(NULL, did_ind, sizeof(did_ind));
            did_ind[7u * 5u + 0u] = 3u;
            did_ind[7u * 5u + 1u] = 1u;
            bs_buf_id did_buf = tc39.mv->create_buf(tc39.res, (uint64_t)sizeof(did_ind),
                                                    did_ind, (uint32_t)sizeof(did_ind));

            bs_lib_id libA = tc39.sv->submit_lib(tc39.sh,
                                                 BS_CORE_LIB_FLAG_AIR_BINARY | BS_CORE_LIB_FLAG_NO_DISC_TS, 0u,
                                                 test_core_parallel_air_bytes(),
                                                 test_core_parallel_air_len());
            bs_lib_id libB = libA;
            bs_core_pso_desc_t p1;
            (void)bs_mem_zero(NULL, &p1, sizeof(p1));
            p1.color_format = BS_CORE_FMT_RGBA8_UNORM; p1.color_write_mask = 0xFu; p1.sample_count = 1u;
            strcpy(p1.vs_entry, "vs_order"); strcpy(p1.fs_entry, "fs_col");
            bs_pso_id psoA = tc39.sv->submit_pso(tc39.sh, &p1, libA, libA, NULL, 0u, NULL, 0u);

            bs_core_pso_desc_t p2 = p1;
            p2.pso_flags = BS_CORE_PSO_FLAG_USES_DRAW_ID;
            p2.draw_id_buf_slot = 7u;
            strcpy(p2.vs_entry, "vs_drawid");
            bs_pso_id psoB = tc39.sv->submit_pso(tc39.sh, &p2, libB, libB, NULL, 0u, NULL, 0u);
            tc39.sv->flush_compiles(tc39.sh);
            (void)tc39.sv->drain_compiled(tc39.sh);

            bs_core_cmd_enc_t *e39 = tc39.cv->enc_primary(tc39.cmd);
            bs_core_viewport_scissor_t vp = { 0.0f, 0.0f, 32.0f, 32.0f, 0.0f, 1.0f, 0u, 0u, 32u, 32u, 0u, 0u };
            tc39.cv->enc_begin(e39);

            /* Pass A: 600K sparse order-preserving compaction (with NO_DRAW_ID hint) */
            bs_core_draw_indirect_t drA = {
                BS_CORE_PRIM_TRIANGLE | BS_CORE_DRAW_IND_PREPASS_BIT | BS_CORE_DRAW_IND_NO_DRAW_ID_BIT,
                BS_CORE_INDEX_U32, 0u, 0u, 0u, 0u, 0u, 0u, kSparseN, 20u, 0u, 0u, { 0ull }
            };
            tc39.cv->enc_draw_indirect(e39, sparse_buf, ib39, &drA);
            bs_core_pass_desc_t rpA;
            (void)bs_mem_zero(NULL, &rpA, sizeof(rpA));
            rpA.load_action = BS_CORE_LOAD_CLEAR; rpA.store_action = BS_CORE_STORE_STORE;
            core_test_enc_begin_pass_tex(&tc39, e39, &rpA, rt39[0], no_tex);
            tc39.cv->enc_set_viewport_scissor(e39, &vp);
            core_test_enc_set_pso(&tc39, e39, psoA);
            drA.prim_type = BS_CORE_PRIM_TRIANGLE;
            tc39.cv->enc_draw_indirect(e39, sparse_buf, ib39, &drA);
            tc39.cv->enc_end_pass(e39);

            /* Pass B: 64-entry sparse DrawID compaction (only gid=7 live, with DRAW_ID hint at non-VK slot 7) */
            bs_core_draw_indirect_t drB = {
                BS_CORE_PRIM_TRIANGLE | BS_CORE_DRAW_IND_PREPASS_BIT | BS_CORE_DRAW_IND_DRAW_ID_BIT,
                BS_CORE_INDEX_U32, 0u, 0u, 0u, 0u, 0u, 0u, 64u, 20u, 0u, 7u, { 0ull }
            };
            tc39.cv->enc_draw_indirect(e39, did_buf, ib39, &drB);
            core_test_enc_begin_pass_tex(&tc39, e39, &rpA, rt39[1], no_tex);
            tc39.cv->enc_set_viewport_scissor(e39, &vp);
            core_test_enc_set_pso(&tc39, e39, psoB);
            drB.prim_type = BS_CORE_PRIM_TRIANGLE;
            tc39.cv->enc_draw_indirect(e39, did_buf, ib39, &drB);
            tc39.cv->enc_end_pass(e39);

            tc39.cv->enc_end(e39);
            tc39.dv->commit_encoders(tc39.disp, &e39, 1u, 1ull);
            tc39.yv->wait_idle(tc39.sync, 5000u);

            uint8_t imgA[32u * 32u * 4u], imgB[32u * 32u * 4u];
            (void)bs_mem_zero(NULL, imgA, sizeof(imgA));
            (void)bs_mem_zero(NULL, imgB, sizeof(imgB));
            (void)tc39.cv->readback_texture(tc39.cmd, rt39[0], 0u, 0u, 0u, 32u, 32u, 32u * 4u,
                                            imgA, (uint32_t)sizeof(imgA));
            (void)tc39.cv->readback_texture(tc39.cmd, rt39[1], 0u, 0u, 0u, 32u, 32u, 32u * 4u,
                                            imgB, (uint32_t)sizeof(imgB));
            core_test_destroy(&tc39);

            const uint8_t *pxA = imgA + (16u * 32u + 16u) * 4u;
            const uint8_t *pxB = imgB + (16u * 32u + 16u) * 4u;
            if (pxA[0] != 0u || pxA[1] != 0u || pxA[2] != 255u || pxA[3] != 255u) {
                fprintf(stderr, "FAIL: Shot 39 600K sparse compacted order pixel=(%u,%u,%u,%u), expected BLUE (0,0,255,255)\n",
                        pxA[0], pxA[1], pxA[2], pxA[3]);
                return 29;
            }
            if (pxB[0] < 208u || pxB[0] > 212u || pxB[1] != 255u || pxB[2] != 0u || pxB[3] != 255u) {
                fprintf(stderr, "FAIL: Shot 39 compacted DrawID(gid=7) pixel=(%u,%u,%u,%u), expected (~210,255,0,255)\n",
                        pxB[0], pxB[1], pxB[2], pxB[3]);
                return 30;
            }
        }

        /* 14. Shot 40: BLACKSMITH_CAPTURE periodic GPU timeline capture. */
        {
            char cap_dir[128];
            snprintf(cap_dir, sizeof(cap_dir), "/tmp/bs_cap_test_%d", (int)getpid());
            mkdir(cap_dir, 0755);
            char tl_path[192];
            snprintf(tl_path, sizeof(tl_path), "%s/gpu_timeline.txt", cap_dir);
            unlink(tl_path);

            setenv("BS_CAPTURE_DIR", cap_dir, 1);
            setenv("BS_CORE_PASS_TIMING_FRAME", "3", 1);

            core_test_ctx_t tc40;
            if (!core_test_init(&tc40, NULL)) {
                unsetenv("BS_CAPTURE_DIR"); unsetenv("BS_CORE_PASS_TIMING_FRAME");
                return 31;
            }

            bs_core_texture_desc_t td40;
            (void)bs_mem_zero(NULL, &td40, sizeof(td40));
            td40.width = 32u; td40.height = 32u;
            td40.pixel_format = BS_CORE_FMT_RGBA8_UNORM; td40.mip_levels = 1u; td40.sample_count = 1u;
            td40.usage_flags = 1u | 2u;
            bs_tex_id rt40 = tc40.mv->create_tex(tc40.res, &td40);
            uint32_t ib40[3] = { 0u, 1u, 2u };
            bs_buf_id ib40_buf = tc40.mv->create_buf(tc40.res, (uint64_t)sizeof(ib40), ib40, (uint32_t)sizeof(ib40));
            const uint32_t kN40 = 32u;
            uint32_t ind40[32u * 5u];
            (void)bs_mem_zero(NULL, ind40, sizeof(ind40));
            uint32_t live_ids[3] = { 1u, 12u, 29u };
            for (uint32_t k = 0u; k < 3u; k++) {
                ind40[live_ids[k] * 5u + 0u] = 3u;
                ind40[live_ids[k] * 5u + 1u] = 1u;
            }
            bs_buf_id ind40_buf = tc40.mv->create_buf(tc40.res, (uint64_t)sizeof(ind40),
                                                      ind40, (uint32_t)sizeof(ind40));

            bs_lib_id lib40 = tc40.sv->submit_lib(tc40.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                                  test_core_parallel_air_bytes(),
                                                  test_core_parallel_air_len());
            bs_core_pso_desc_t p40;
            (void)bs_mem_zero(NULL, &p40, sizeof(p40));
            p40.color_format = BS_CORE_FMT_RGBA8_UNORM; p40.color_write_mask = 0xFu; p40.sample_count = 1u;
            strcpy(p40.vs_entry, "vs40"); strcpy(p40.fs_entry, "fs40");
            bs_pso_id pso40 = tc40.sv->submit_pso(tc40.sh, &p40, lib40, lib40, NULL, 0u, NULL, 0u);
            tc40.sv->flush_compiles(tc40.sh);
            (void)tc40.sv->drain_compiled(tc40.sh);

            bs_core_cmd_enc_t *e40 = tc40.cv->enc_primary(tc40.cmd);
            bs_core_viewport_scissor_t vp40 = { 0.0f, 0.0f, 32.0f, 32.0f, 0.0f, 1.0f, 0u, 0u, 32u, 32u, 0u, 0u };
            for (uint64_t f = 1ull; f <= 11ull; f++) {
                tc40.cv->enc_begin(e40);
                bs_core_draw_indirect_t dr40 = {
                    BS_CORE_PRIM_TRIANGLE | BS_CORE_DRAW_IND_PREPASS_BIT | BS_CORE_DRAW_IND_NO_DRAW_ID_BIT,
                    BS_CORE_INDEX_U32, 0u, 0u, 0u, 0u, 0u, 0u, kN40, 20u, 0u, 0u, { 0ull }
                };
                tc40.cv->enc_draw_indirect(e40, ind40_buf, ib40_buf, &dr40);
                bs_core_pass_desc_t rp40;
                (void)bs_mem_zero(NULL, &rp40, sizeof(rp40));
                rp40.load_action = BS_CORE_LOAD_CLEAR; rp40.store_action = BS_CORE_STORE_STORE;
                core_test_enc_begin_pass_tex(&tc40, e40, &rp40, rt40, no_tex);
                tc40.cv->enc_set_viewport_scissor(e40, &vp40);
                core_test_enc_set_pso(&tc40, e40, pso40);
                dr40.prim_type = BS_CORE_PRIM_TRIANGLE;
                tc40.cv->enc_draw_indirect(e40, ind40_buf, ib40_buf, &dr40);
                tc40.cv->enc_end_pass(e40);
                tc40.cv->enc_end(e40);
                tc40.dv->commit_encoders(tc40.disp, &e40, 1u, f);
            }
            tc40.yv->wait_idle(tc40.sync, 5000u);
            core_test_destroy(&tc40);

            unsetenv("BS_CAPTURE_DIR");
            unsetenv("BS_CORE_PASS_TIMING_FRAME");

            bs_mem::Str cap;
            FILE *fp = fopen(tl_path, "rb");
            if (fp) {
                char buf[1024];
                size_t nr;
                while ((nr = fread(buf, 1u, sizeof(buf), fp)) > 0u) cap.append(buf, nr);
                fclose(fp);
            }
            char nl_path[192];
            snprintf(nl_path, sizeof(nl_path), "%s/nibbler.nibble", cap_dir);
            unlink(tl_path);
            unlink(nl_path);
            rmdir(cap_dir);

            size_t hdr_cnt = 0u, pos = 0u;
            while ((pos = cap.find("=== MTLF_CORE_PASS_TIMING frame=", pos)) != bs_mem::Str::npos) {
                hdr_cnt++;
                pos += 32u;
            }
            if (hdr_cnt < 3u) {
                fprintf(stderr, "FAIL: Shot 40 BLACKSMITH_CAPTURE gpu_timeline.txt emitted %zu frames, expected >= 3\n", hdr_cnt);
                return 32;
            }
            if (cap.find("t=") == bs_mem::Str::npos || cap.find("win_fps=") == bs_mem::Str::npos ||
                cap.find("icb=[3/32]") == bs_mem::Str::npos) {
                fprintf(stderr, "FAIL: Shot 40 gpu_timeline.txt missing t=/win_fps=/icb=[3/32]:\n%s\n", cap.c_str());
                return 33;
            }
            if (cap.find("TOP_DISPATCH:") == bs_mem::Str::npos || cap.find("icb_plain") == bs_mem::Str::npos) {
                fprintf(stderr, "FAIL: BLACKSMITH_CAPTURE gpu_timeline.txt missing TOP_DISPATCH / icb_plain:\n%s\n", cap.c_str());
                return 34;
            }
        }

        /* 15. Shot 44 TDD: Deferred Render->Compute overlap (BS_CORE_DISPATCH_NO_RENDER_BARRIER) +
         * mid-encoder Render->Compute stage barrier flush. */
        {
            setenv("BS_CORE_ENC_STATS", "1", 1);
            core_test_ctx_t tc44;
            int ok44 = core_test_init(&tc44, NULL);
            unsetenv("BS_CORE_ENC_STATS");
            if (!ok44) { fprintf(stderr, "FAIL: Shot 44 core_test_init\n"); return 35; }

            bs_core_texture_desc_t td44;
            (void)bs_mem_zero(NULL, &td44, sizeof(td44));
            td44.width = 16u; td44.height = 16u;
            td44.pixel_format = BS_CORE_FMT_RGBA8_UNORM; td44.mip_levels = 1u; td44.sample_count = 1u;
            td44.usage_flags = 1u | 2u;
            bs_tex_id rt44 = tc44.mv->create_tex(tc44.res, &td44);

            core_test_buf_t bufs44[3];
            for (uint32_t b = 0u; b < 3u; b++) {
                (void)core_test_buf_create(&tc44, 64u, NULL, 0u, &bufs44[b]);
            }

            bs_lib_id lib44 = tc44.sv->submit_lib(tc44.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                                  test_core_parallel_air_bytes(),
                                                  test_core_parallel_air_len());
            bs_core_pso_desc_t gp44;
            (void)bs_mem_zero(NULL, &gp44, sizeof(gp44));
            gp44.color_format = BS_CORE_FMT_RGBA8_UNORM; gp44.color_write_mask = 0xFu; gp44.sample_count = 1u;
            strcpy(gp44.vs_entry, "vs44"); strcpy(gp44.fs_entry, "fs44");
            bs_pso_id pso44 = tc44.sv->submit_pso(tc44.sh, &gp44, lib44, lib44, NULL, 0u, NULL, 0u);

            bs_core_compute_pso_desc_t cp44a, cp44b;
            (void)bs_mem_zero(NULL, &cp44a, sizeof(cp44a));
            strcpy(cp44a.cs_entry, "k_indep");
            bs_cpso_id cpso44a = tc44.sv->submit_cpso(tc44.sh, &cp44a, lib44, NULL, 0u);
            (void)bs_mem_zero(NULL, &cp44b, sizeof(cp44b));
            strcpy(cp44b.cs_entry, "k_sample");
            bs_cpso_id cpso44b = tc44.sv->submit_cpso(tc44.sh, &cp44b, lib44, NULL, 0u);
            tc44.sv->flush_compiles(tc44.sh);
            (void)tc44.sv->drain_compiled(tc44.sh);

            bs_core_cmd_enc_t *e44 = tc44.cv->enc_primary(tc44.cmd);
            bs_core_viewport_scissor_t vp44 = { 0.0f, 0.0f, 16.0f, 16.0f, 0.0f, 1.0f, 0u, 0u, 16u, 16u, 0u, 0u };
            bs_core_dispatch_t d_indep      = { 0u, 0u, 1u, 1u, 1u, 1u, 1u, 1u | BS_CORE_DISPATCH_NO_RENDER_BARRIER };
            bs_core_dispatch_t d_samp_bar   = { 0u, 0u, 1u, 1u, 1u, 1u, 1u, 1u };
            bs_core_dispatch_t d_samp_nobar = { 0u, 0u, 1u, 1u, 1u, 1u, 1u, 1u | BS_CORE_DISPATCH_NO_RENDER_BARRIER };
            bs_core_dispatch_t d_c0         = { 0u, 0u, 1u, 1u, 1u, 1u, 1u, 1u };

            /* Sub-test A: Render(GREEN) -> Dispatch(NO_RENDER_BARRIER) => 0 Render->Compute barriers! */
            tc44.cv->enc_begin(e44);
            bs_core_pass_desc_t rp44;
            (void)bs_mem_zero(NULL, &rp44, sizeof(rp44));
            rp44.load_action = BS_CORE_LOAD_CLEAR; rp44.store_action = BS_CORE_STORE_STORE;
            rp44.clear_rgba[1] = 1.0f; rp44.clear_rgba[3] = 1.0f;
            core_test_enc_begin_pass_tex(&tc44, e44, &rp44, rt44, no_tex);
            tc44.cv->enc_set_viewport_scissor(e44, &vp44);
            core_test_enc_set_pso(&tc44, e44, pso44);
            float col_g[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
            tc44.cv->enc_set_inline_bytes(e44, 0u, col_g, 16u);
            bs_core_draw_t dr44 = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };
            tc44.cv->enc_draw(e44, &dr44);
            tc44.cv->enc_end_pass(e44);

            core_test_enc_bind_buf(&tc44, e44, 0u, bufs44[0].buf_id, 0u);
            tc44.cv->enc_dispatch(e44, cpso44a, 0u, &d_indep);
            tc44.cv->enc_end(e44);
            tc44.dv->commit_encoders(tc44.disp, &e44, 1u, 1ull);

            /* Sub-test B: Render(BLUE) -> Dispatch(NO_RENDER_BARRIER) -> Dispatch(normal, reads RT) */
            tc44.cv->enc_begin(e44);
            rp44.clear_rgba[1] = 0.0f; rp44.clear_rgba[2] = 1.0f;
            core_test_enc_begin_pass_tex(&tc44, e44, &rp44, rt44, no_tex);
            tc44.cv->enc_set_viewport_scissor(e44, &vp44);
            core_test_enc_set_pso(&tc44, e44, pso44);
            float col_b[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
            tc44.cv->enc_set_inline_bytes(e44, 0u, col_b, 16u);
            tc44.cv->enc_draw(e44, &dr44);
            tc44.cv->enc_end_pass(e44);

            core_test_enc_bind_buf(&tc44, e44, 0u, bufs44[0].buf_id, 0u);
            tc44.cv->enc_dispatch(e44, cpso44a, 0u, &d_indep);
            core_test_enc_bind_tex(&tc44, e44, 0u, rt44);
            core_test_enc_bind_buf(&tc44, e44, 0u, bufs44[1].buf_id, 0u);
            tc44.cv->enc_dispatch(e44, cpso44b, 0u, &d_samp_bar);
            tc44.cv->enc_end(e44);
            tc44.dv->commit_encoders(tc44.disp, &e44, 1u, 2ull);

            /* Sub-test C: Render(RED) -> Dispatch(NO_RENDER_BARRIER) -> mid-encoder stage_barrier(V|F->D) -> Dispatch(NO_RENDER_BARRIER) */
            tc44.cv->enc_begin(e44);
            rp44.clear_rgba[2] = 0.0f; rp44.clear_rgba[0] = 1.0f;
            core_test_enc_begin_pass_tex(&tc44, e44, &rp44, rt44, no_tex);
            tc44.cv->enc_set_viewport_scissor(e44, &vp44);
            core_test_enc_set_pso(&tc44, e44, pso44);
            float col_r[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
            tc44.cv->enc_set_inline_bytes(e44, 0u, col_r, 16u);
            tc44.cv->enc_draw(e44, &dr44);
            tc44.cv->enc_end_pass(e44);

            core_test_enc_bind_buf(&tc44, e44, 0u, bufs44[0].buf_id, 0u);
            tc44.cv->enc_dispatch(e44, cpso44a, 0u, &d_indep);
            bs_core_stage_barrier_t sb44 = {
                BS_CORE_STAGE_VERTEX_BIT | BS_CORE_STAGE_FRAGMENT_BIT,
                BS_CORE_STAGE_DISPATCH_BIT
            };
            tc44.cv->enc_stage_barrier(e44, &sb44);
            core_test_enc_bind_tex(&tc44, e44, 0u, rt44);
            core_test_enc_bind_buf(&tc44, e44, 0u, bufs44[2].buf_id, 0u);
            tc44.cv->enc_dispatch(e44, cpso44b, 0u, &d_samp_nobar);
            tc44.cv->enc_end(e44);
            tc44.dv->commit_encoders(tc44.disp, &e44, 1u, 3ull);

            /* Sub-test D (Transitivity regression): Compute0 -> Render -> Compute1(NO_RENDER_BARRIER) */
            tc44.cv->enc_begin(e44);
            core_test_enc_bind_buf(&tc44, e44, 0u, bufs44[0].buf_id, 0u);
            tc44.cv->enc_dispatch(e44, cpso44a, 0u, &d_c0);
            core_test_enc_begin_pass_tex(&tc44, e44, &rp44, rt44, no_tex);
            tc44.cv->enc_set_viewport_scissor(e44, &vp44);
            core_test_enc_set_pso(&tc44, e44, pso44);
            tc44.cv->enc_set_inline_bytes(e44, 0u, col_r, 16u);
            tc44.cv->enc_draw(e44, &dr44);
            tc44.cv->enc_end_pass(e44);
            core_test_enc_bind_buf(&tc44, e44, 0u, bufs44[0].buf_id, 0u);
            tc44.cv->enc_dispatch(e44, cpso44a, 0u, &d_indep);
            tc44.cv->enc_end(e44);
            tc44.dv->commit_encoders(tc44.disp, &e44, 1u, 4ull);

            tc44.yv->wait_idle(tc44.sync, 5000u);

            uint32_t v1 = *(const uint32_t *)bufs44[0].cpu;
            uint32_t v2 = *(const uint32_t *)bufs44[1].cpu;
            uint32_t v3 = *(const uint32_t *)bufs44[2].cpu;

            bs_core_enc_receipts_t rec44;
            tc44.cv->enc_get_receipts(e44, &rec44);
            core_test_destroy(&tc44);

            unsigned long long n_comp_bar = (unsigned long long)rec44.barriers_comp;
            if (v1 != 0xCAFEBABEu || v2 != 0xFFFF0000u || v3 != 0xFF0000FFu) {
                fprintf(stderr, "FAIL: Shot 44 data mismatch v1=0x%08x v2=0x%08x v3=0x%08x\n", v1, v2, v3);
                return 36;
            }
            if (n_comp_bar != 6ull) {
                fprintf(stderr, "FAIL: Shot 44 deferred Render->Compute comp_bar=%llu (expected 6)\n",
                        n_comp_bar);
                return 37;
            }

            /* Sub-tests E, F, G */
            for (int in_ren = 0; in_ren <= 1; in_ren++) {
                setenv("BS_CORE_ENC_STATS", "1", 1);
                core_test_ctx_t tc44e;
                int ok44e = core_test_init(&tc44e, NULL);
                unsetenv("BS_CORE_ENC_STATS");
                if (!ok44e) return 44;

                bs_tex_id rt44e = tc44e.mv->create_tex(tc44e.res, &td44);
                core_test_buf_t buf44e;
                (void)core_test_buf_create(&tc44e, 64u, NULL, 0u, &buf44e);
                bs_lib_id lib44e   = tc44e.sv->submit_lib(tc44e.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                                          test_core_parallel_air_bytes(),
                                                          test_core_parallel_air_len());
                bs_pso_id pso44e   = tc44e.sv->submit_pso(tc44e.sh, &gp44, lib44e, lib44e, NULL, 0u, NULL, 0u);
                bs_cpso_id c44ea   = tc44e.sv->submit_cpso(tc44e.sh, &cp44a, lib44e, NULL, 0u);
                bs_cpso_id c44eb   = tc44e.sv->submit_cpso(tc44e.sh, &cp44b, lib44e, NULL, 0u);
                tc44e.sv->flush_compiles(tc44e.sh);
                (void)tc44e.sv->drain_compiled(tc44e.sh);

                bs_core_cmd_enc_t *e44e = tc44e.cv->enc_primary(tc44e.cmd);
                bs_core_pass_desc_t rp_e;
                (void)bs_mem_zero(NULL, &rp_e, sizeof(rp_e));
                rp_e.load_action = BS_CORE_LOAD_CLEAR; rp_e.store_action = BS_CORE_STORE_STORE;
                rp_e.clear_rgba[1] = 1.0f; rp_e.clear_rgba[3] = 1.0f;

                tc44e.cv->enc_begin(e44e);
                core_test_enc_begin_pass_tex(&tc44e, e44e, &rp_e, rt44e, no_tex);
                tc44e.cv->enc_set_viewport_scissor(e44e, &vp44);
                core_test_enc_set_pso(&tc44e, e44e, pso44e);
                tc44e.cv->enc_set_inline_bytes(e44e, 0u, col_g, 16u);
                tc44e.cv->enc_draw(e44e, &dr44);
                if (in_ren) tc44e.cv->enc_stage_barrier(e44e, &sb44);
                tc44e.cv->enc_end_pass(e44e);
                if (!in_ren) tc44e.cv->enc_stage_barrier(e44e, &sb44);
                core_test_enc_bind_tex(&tc44e, e44e, 0u, rt44e);
                core_test_enc_bind_buf(&tc44e, e44e, 0u, buf44e.buf_id, 0u);
                tc44e.cv->enc_dispatch(e44e, c44eb, 0u, &d_samp_nobar);
                tc44e.cv->enc_end(e44e);
                tc44e.dv->commit_encoders(tc44e.disp, &e44e, 1u, 1ull);

                if (!in_ren) {
                    /* Sub-test G */
                    tc44e.cv->enc_begin(e44e);
                    core_test_enc_begin_pass_tex(&tc44e, e44e, &rp_e, rt44e, no_tex);
                    tc44e.cv->enc_set_viewport_scissor(e44e, &vp44);
                    core_test_enc_set_pso(&tc44e, e44e, pso44e);
                    tc44e.cv->enc_set_inline_bytes(e44e, 0u, col_r, 16u);
                    tc44e.cv->enc_draw(e44e, &dr44);
                    tc44e.cv->enc_end_pass(e44e);
                    bs_core_stage_barrier_t sb_vtx = {
                        BS_CORE_STAGE_VERTEX_BIT | BS_CORE_STAGE_FRAGMENT_BIT,
                        BS_CORE_STAGE_VERTEX_BIT
                    };
                    tc44e.cv->enc_stage_barrier(e44e, &sb_vtx);
                    core_test_enc_bind_buf(&tc44e, e44e, 0u, buf44e.buf_id, 0u);
                    tc44e.cv->enc_dispatch(e44e, c44ea, 0u, &d_indep);
                    bs_core_pass_desc_t rp_g = rp_e;
                    rp_g.load_action = BS_CORE_LOAD_LOAD | BS_CORE_LOAD_FRAG_ONLY_BARRIER;
                    core_test_enc_begin_pass_tex(&tc44e, e44e, &rp_g, rt44e, no_tex);
                    tc44e.cv->enc_set_viewport_scissor(e44e, &vp44);
                    core_test_enc_set_pso(&tc44e, e44e, pso44e);
                    tc44e.cv->enc_set_inline_bytes(e44e, 0u, col_b, 16u);
                    tc44e.cv->enc_draw(e44e, &dr44);
                    tc44e.cv->enc_end_pass(e44e);
                    tc44e.cv->enc_end(e44e);
                    tc44e.dv->commit_encoders(tc44e.disp, &e44e, 1u, 2ull);
                }

                tc44e.yv->wait_idle(tc44e.sync, 5000u);
                uint32_t ve = *(const uint32_t *)buf44e.cpu;

                bs_core_enc_receipts_t rec44e;
                tc44e.cv->enc_get_receipts(e44e, &rec44e);
                core_test_destroy(&tc44e);

                unsigned long long cb_e = (unsigned long long)rec44e.barriers_comp;
                unsigned long long vb_e = (unsigned long long)rec44e.barriers_vtx;
                unsigned long long fb_e = (unsigned long long)rec44e.barriers_frag;
                unsigned long long exp_cb = in_ren ? 1ull : 2ull;
                unsigned long long exp_vb = in_ren ? 0ull : 2ull;
                uint32_t exp_val = in_ren ? 0xFF00FF00u : 0xCAFEBABEu;
                if (ve != exp_val || cb_e != exp_cb || vb_e != exp_vb || fb_e != 0ull) {
                    fprintf(stderr, "FAIL: Shot 44 Sub-test %s: val=0x%08x(exp 0x%08x) comp=%llu(exp %llu) vtx=%llu(exp %llu) frag=%llu(exp 0)\n",
                            in_ren ? "F(in_ren)" : "E+G(between)", ve, exp_val, cb_e, exp_cb, vb_e, exp_vb, fb_e);
                    return 45;
                }
            }
        }

        /* 16. Shot 47 TDD: Metal 4 MTL4ComputePipelineDescriptor exact workgroup hints */
        {
            core_test_ctx_t tc47;
            if (!core_test_init(&tc47, NULL)) return 38;

            core_test_buf_t buf47;
            (void)core_test_buf_create(&tc47, 64u, NULL, 0u, &buf47);
            bs_lib_id lib47 = tc47.sv->submit_lib(tc47.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                                  test_core_parallel_air_bytes(),
                                                  test_core_parallel_air_len());

            /* PSO 1: exact LocalSize (64, 1, 1) -> must tighten maxTotalThreadsPerThreadgroup to 64 */
            bs_core_compute_pso_desc_t cp1;
            (void)bs_mem_zero(NULL, &cp1, sizeof(cp1));
            strcpy(cp1.cs_entry, "k47");
            cp1.wg_x = 64u; cp1.wg_y = 1u; cp1.wg_z = 1u;
            bs_cpso_id cpso47_1 = tc47.sv->submit_cpso(tc47.sh, &cp1, lib47, NULL, 0u);

            /* PSO 2: same lib+entry, unspecified wg (0,0,0) -> must NOT alias PSO 1 and stay > 64 */
            bs_core_compute_pso_desc_t cp2;
            (void)bs_mem_zero(NULL, &cp2, sizeof(cp2));
            strcpy(cp2.cs_entry, "k47");
            bs_cpso_id cpso47_2 = tc47.sv->submit_cpso(tc47.sh, &cp2, lib47, NULL, 0u);

            tc47.sv->flush_compiles(tc47.sh);
            (void)tc47.sv->drain_compiled(tc47.sh);

            uint32_t mt1 = tc47.sv->cpso_max_threads(tc47.sh, cpso47_1);
            uint32_t mt2 = tc47.sv->cpso_max_threads(tc47.sh, cpso47_2);
            if (mt1 != 64u || mt2 <= 64u) {
                fprintf(stderr, "FAIL: Shot 47 compute workgroup hints mt1=%u (expected 64) mt2=%u (expected >64)\n",
                        mt1, mt2);
                core_test_destroy(&tc47);
                return 39;
            }

            bs_core_cmd_enc_t *e47 = tc47.cv->enc_primary(tc47.cmd);
            tc47.cv->enc_begin(e47);
            core_test_enc_bind_buf(&tc47, e47, 0u, buf47.buf_id, 0u);
            core_test_enc_dispatch(&tc47, e47, cpso47_1, 1u, 1u, 1u, 64u, 1u, 1u);
            tc47.cv->enc_end(e47);
            tc47.dv->commit_encoders(tc47.disp, &e47, 1u, 1ull);
            tc47.yv->wait_idle(tc47.sync, 5000u);
            uint32_t got47 = *(const uint32_t *)buf47.cpu;
            core_test_destroy(&tc47);
            if (got47 != 0x47474747u) {
                fprintf(stderr, "FAIL: Shot 47 dispatch result=0x%08x (expected 0x47474747)\n", got47);
                return 40;
            }
        }

        /* 17. Shot 70 TDD: MTLResidencySet commits must coalesce to GPU queue commit boundaries */
        {
            core_test_ctx_t tc70;
            if (!core_test_init(&tc70, NULL)) return 41;

            bs_core_res_health_t h0, h_pre, h_post;
            tc70.rv->get_health(tc70.res, &h0);

            bs_core_cmd_enc_t *encs70[4];
            bs_tex_id tex70[4];
            for (uint32_t i = 0u; i < 4u; i++) {
                encs70[i] = tc70.cv->enc_create(tc70.cmd, 0u);
                if (!encs70[i]) { core_test_destroy(&tc70); return 42; }
                bs_core_texture_desc_t td70 = { 0u, 0u, 16u, 16u, 80u /* BGRA8 */, 1u, 1u, 5u };
                tex70[i] = tc70.mv->create_tex(tc70.res, &td70);
                (void)tc70.mv->create_buf(tc70.res, 4096u, NULL, 0u);
            }
            uint32_t px70[16 * 16];
            for (uint32_t i = 0u; i < 256u; i++) px70[i] = 0xFF112233u;
            for (uint32_t i = 0u; i < 4u; i++) {
                tc70.cv->enc_begin(encs70[i]);
                bs_core_texture_desc_t td_mid = { 0u, 0u, 16u, 16u, 80u, 1u, 1u, 5u };
                (void)tc70.mv->create_tex(tc70.res, &td_mid);
                bs_core_upload_tex_desc_t up = { 0u, 0u, 16u, 16u, 16u * 4u, 0u };
                (void)tc70.cv->upload_texture(tc70.cmd, encs70[i], tex70[i], &up, px70, (uint32_t)sizeof(px70));
                tc70.cv->enc_end(encs70[i]);
            }
            tc70.rv->get_health(tc70.res, &h_pre);
            tc70.dv->commit_encoders(tc70.disp, encs70, 4u, 1ull);
            tc70.yv->wait_idle(tc70.sync, 5000u);
            tc70.rv->get_health(tc70.res, &h_post);

            uint32_t rb70[16 * 16];
            (void)bs_mem_zero(NULL, rb70, sizeof(rb70));
            (void)tc70.cv->readback_texture(tc70.cmd, tex70[3], 0u, 0u, 0u, 16u, 16u, 16u * 4u,
                                            rb70, (uint32_t)sizeof(rb70));
            for (uint32_t i = 0u; i < 4u; i++) tc70.cv->enc_destroy(encs70[i]);
            core_test_destroy(&tc70);

            uint64_t mid_commits   = h_pre.residency_commits  - h0.residency_commits;
            uint64_t total_commits = h_post.residency_commits - h0.residency_commits;
            if (mid_commits != 0ull || total_commits != 1ull) {
                fprintf(stderr, "FAIL: Shot 70 residency commits not coalesced: mid=%llu (expected 0) total=%llu (expected 1)\n",
                        (unsigned long long)mid_commits, (unsigned long long)total_commits);
                return 43;
            }
            if (rb70[0] != 0xFF112233u) {
                fprintf(stderr, "FAIL: Shot 70 texture readback=0x%08x (expected 0xFF112233)\n", rb70[0]);
                return 44;
            }
        }

        /* 18. Shot 71 TDD: Compute intra-encoder barrier deduplication elides redundant back-to-back
         * device barriers with zero intervening compute/blit/AS work while preserving cross-stage
         * hazards (Dispatch->Dispatch, Dispatch->Blit, Blit->Dispatch) and ResourceAlias barriers. */
        {
            core_test_ctx_t tc71;
            if (!core_test_init(&tc71, NULL)) return 45;

            core_test_buf_t bufs71[4];
            for (uint32_t b = 0u; b < 4u; b++) {
                (void)core_test_buf_create(&tc71, 64u, NULL, 0u, &bufs71[b]);
            }
            bs_lib_id lib71 = tc71.sv->submit_lib(tc71.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                                  test_core_parallel_air_bytes(),
                                                  test_core_parallel_air_len());
            bs_core_compute_pso_desc_t cp1, cp2;
            (void)bs_mem_zero(NULL, &cp1, sizeof(cp1));
            strcpy(cp1.cs_entry, "k_write");
            bs_cpso_id cpso1 = tc71.sv->submit_cpso(tc71.sh, &cp1, lib71, NULL, 0u);
            (void)bs_mem_zero(NULL, &cp2, sizeof(cp2));
            strcpy(cp2.cs_entry, "k_add");
            bs_cpso_id cpso2 = tc71.sv->submit_cpso(tc71.sh, &cp2, lib71, NULL, 0u);
            tc71.sv->flush_compiles(tc71.sh);
            (void)tc71.sv->drain_compiled(tc71.sh);

            bs_core_cmd_enc_t *e71 = tc71.cv->enc_primary(tc71.cmd);
            tc71.cv->enc_begin(e71);

            /* Dispatch 1: buf0[0] = 100 */
            core_test_enc_bind_buf(&tc71, e71, 0u, bufs71[0].buf_id, 0u);
            core_test_enc_dispatch(&tc71, e71, cpso1, 1u, 1u, 1u, 1u, 1u, 1u);

            /* 10x Dispatch->Dispatch stage barriers + 3x intrapass DEVICE barriers -> must emit 1 */
            bs_core_stage_barrier_t dd = { BS_CORE_STAGE_DISPATCH_BIT, BS_CORE_STAGE_DISPATCH_BIT };
            for (uint32_t i = 0u; i < 10u; i++) tc71.cv->enc_stage_barrier(e71, &dd);
            for (uint32_t i = 0u; i < 3u; i++) {
                tc71.cv->enc_intrapass_barrier(e71, BS_CORE_STAGE_DISPATCH_BIT,
                                               BS_CORE_STAGE_DISPATCH_BIT, BS_CORE_VIS_OPT_DEVICE);
            }

            /* Dispatch 2: buf1[0] = buf0[0] + 23 = 123 */
            core_test_enc_bind_buf(&tc71, e71, 0u, bufs71[0].buf_id, 0u);
            core_test_enc_bind_buf(&tc71, e71, 1u, bufs71[1].buf_id, 0u);
            core_test_enc_dispatch(&tc71, e71, cpso2, 1u, 1u, 1u, 1u, 1u, 1u);

            /* 5x Dispatch->Blit stage barriers -> must emit 1 (satisfies subsequent Blit) */
            bs_core_stage_barrier_t db = { BS_CORE_STAGE_DISPATCH_BIT, BS_CORE_STAGE_BLIT_BIT };
            for (uint32_t i = 0u; i < 5u; i++) tc71.cv->enc_stage_barrier(e71, &db);

            /* Blit: buf1 -> buf2 */
            bs_core_blit_copy_t bc71;
            (void)bs_mem_zero(NULL, &bc71, sizeof(bc71));
            bc71.copy_kind = 0u; bc71.byte_size = 16u;
            bs_core_cmd_blit_ids_t bi71;
            (void)bs_mem_zero(NULL, &bi71, sizeof(bi71));
            bi71.src_buf = bufs71[1].buf_id;
            bi71.dst_buf = bufs71[2].buf_id;
            tc71.cv->enc_blit_copy(e71, &bi71, &bc71);

            /* 2x Blit->Dispatch RESOURCE_ALIAS barriers -> neither may be elided (+2) */
            for (uint32_t i = 0u; i < 2u; i++) {
                tc71.cv->enc_intrapass_barrier(e71, BS_CORE_STAGE_BLIT_BIT, BS_CORE_STAGE_DISPATCH_BIT,
                                               BS_CORE_VIS_OPT_DEVICE | BS_CORE_VIS_OPT_RESOURCE_ALIAS);
            }

            /* Dispatch 3: buf3[0] = buf2[0] + 23 = 146 */
            core_test_enc_bind_buf(&tc71, e71, 0u, bufs71[2].buf_id, 0u);
            core_test_enc_bind_buf(&tc71, e71, 1u, bufs71[3].buf_id, 0u);
            core_test_enc_dispatch(&tc71, e71, cpso2, 1u, 1u, 1u, 1u, 1u, 1u);

            tc71.cv->enc_end(e71);
            tc71.dv->commit_encoders(tc71.disp, &e71, 1u, 1ull);
            tc71.yv->wait_idle(tc71.sync, 5000u);

            uint32_t got71 = bufs71[3].cpu ? *(const uint32_t *)bufs71[3].cpu : 0u;
            bs_core_enc_receipts_t rec71;
            tc71.cv->enc_get_receipts(e71, &rec71);
            core_test_destroy(&tc71);

            if (got71 != 146u) {
                fprintf(stderr, "FAIL: Shot 71 compute-barrier dedup result=%u (expected 146)\n", got71);
                return 46;
            }
            if ((rec71.comp_encs + rec71.blit_encs) != 1ull || rec71.barriers_intra != 4ull) {
                fprintf(stderr, "FAIL: Shot 71 compute-barrier dedup encs=%llu (exp 1) barriers_intra=%llu (exp 4)\n",
                        (unsigned long long)(rec71.comp_encs + rec71.blit_encs),
                        (unsigned long long)rec71.barriers_intra);
                return 47;
            }
        }

        /* 19. Shot 72 TDD: Hazard-tracked concurrent RT AS builds emit 0 AS->AS barriers for
         * disjoint-scratch BLAS builds while preserving same-scratch, RAW, WAR, and BLAS->TLAS barriers. */
        {
            core_test_ctx_t tc72;
            if (!core_test_init(&tc72, NULL)) return 48;
            bs_core_caps_t caps72 = {};
            tc72.rv->get_caps(tc72.res, &caps72);
            if (caps72.flags & BS_CORE_CAP_RT) {
                static const float verts72[9] = { 0.0f, 1.0f, 0.0f, -1.0f, -1.0f, 0.0f, 1.0f, -1.0f, 0.0f };
                core_test_buf_t vb72 = {}, scr_a = {}, scr_b = {}, scr_t = {}, sz_buf = {}, inst_buf = {};
                if (!core_test_buf_create(&tc72, sizeof(verts72), verts72, (uint32_t)sizeof(verts72), &vb72)) {
                    core_test_destroy(&tc72);
                    return 49;
                }
                bs_core_rt_build_ids_t bd72 = {};
                bd72.geom_count              = 1u;
                bd72.geoms[0].vb_id          = vb72.buf_id;
                bd72.geoms[0].vb_stride      = 12u;
                bd72.geoms[0].triangle_count = 1u;
                bd72.geoms[0].opaque         = 1u;
                bs_core_rt_build_ids_t td72 = {};
                td72.is_tlas    = 1u;
                td72.inst_count = 1u;
                bs_core_rt_as_sizes_t bsz72 = {}, tsz72 = {};
                if (tc72.rv->rt_get_sizes(tc72.res, &bd72, &bsz72) != BS_CORE_OK || bsz72.as_bytes == 0ull ||
                    tc72.rv->rt_get_sizes(tc72.res, &td72, &tsz72) != BS_CORE_OK || tsz72.as_bytes == 0ull) {
                    core_test_destroy(&tc72);
                    return 50;
                }
                bs_as_id blas_a = tc72.rv->create_as(tc72.res, bsz72.as_bytes);
                bs_as_id blas_b = tc72.rv->create_as(tc72.res, bsz72.as_bytes);
                bs_as_id tlas72 = tc72.rv->create_as(tc72.res, tsz72.as_bytes);
                uint64_t bscr = (bsz72.build_scratch_bytes < 4096ull)
                                    ? 4096ull : ((bsz72.build_scratch_bytes + 255ull) & ~255ull);
                uint64_t tscr = (tsz72.build_scratch_bytes < 4096ull)
                                    ? 4096ull : ((tsz72.build_scratch_bytes + 255ull) & ~255ull);
                uint64_t zero64 = 0ull;
                if (!BS_AS_ID_IS_VALID(blas_a) || !BS_AS_ID_IS_VALID(blas_b) || !BS_AS_ID_IS_VALID(tlas72) ||
                    !core_test_buf_create(&tc72, bscr, NULL, 0u, &scr_a) ||
                    !core_test_buf_create(&tc72, bscr, NULL, 0u, &scr_b) ||
                    !core_test_buf_create(&tc72, tscr, NULL, 0u, &scr_t) ||
                    !core_test_buf_create(&tc72, 64u, &zero64, (uint32_t)sizeof(zero64), &sz_buf) ||
                    !core_test_buf_create(&tc72, 256u, NULL, 0u, &inst_buf)) {
                    core_test_destroy(&tc72);
                    return 51;
                }
                bs_core_rt_instance_ids_t inst72 = {};
                inst72.transform_4x3[0] = 1.0f; inst72.transform_4x3[4] = 1.0f; inst72.transform_4x3[8] = 1.0f;
                inst72.mask    = 0xFFu;
                inst72.blas_id = blas_b;
                if (tc72.rv->rt_write_instances(tc72.res, inst_buf.buf_id, 0ull, &inst72, 1u) != BS_CORE_OK) {
                    core_test_destroy(&tc72);
                    return 52;
                }
                td72.inst_buf_id = inst_buf.buf_id;

                /* Part A: 2 disjoint-scratch BLAS builds -> 0 intra-encoder AS->AS barriers */
                bs_core_cmd_enc_t *e72 = tc72.cv->enc_primary(tc72.cmd);
                tc72.cv->enc_begin(e72);
                int r_a1 = tc72.cv->enc_rt_build_as(e72, blas_a, &bd72, scr_a.buf_id, 0ull);
                int r_a2 = tc72.cv->enc_rt_build_as(e72, blas_b, &bd72, scr_b.buf_id, 0ull);
                tc72.cv->enc_end(e72);
                tc72.dv->commit_encoders(tc72.disp, &e72, 1u, 1ull);
                tc72.yv->wait_idle(tc72.sync, 5000u);
                bs_core_enc_receipts_t rec_a = {};
                tc72.cv->enc_get_receipts(e72, &rec_a);

                /* Part B: same-scratch (+1), RAW write_compacted_size (+1), WAR build (+1), BLAS->TLAS (+1) = 4 */
                tc72.cv->enc_begin(e72);
                int r_b1 = tc72.cv->enc_rt_build_as(e72, blas_a, &bd72, scr_a.buf_id, 0ull);
                int r_b2 = tc72.cv->enc_rt_build_as(e72, blas_b, &bd72, scr_a.buf_id, 0ull);
                int r_b3 = tc72.cv->enc_rt_write_compacted_size(e72, blas_b, sz_buf.buf_id, 0ull);
                int r_b4 = tc72.cv->enc_rt_build_as(e72, blas_b, &bd72, scr_b.buf_id, 0ull);
                int r_b5 = tc72.cv->enc_rt_build_as(e72, tlas72, &td72, scr_t.buf_id, 0ull);
                tc72.cv->enc_end(e72);
                tc72.dv->commit_encoders(tc72.disp, &e72, 1u, 2ull);
                tc72.yv->wait_idle(tc72.sync, 5000u);
                bs_core_enc_receipts_t rec_b = {};
                tc72.cv->enc_get_receipts(e72, &rec_b);

                uint64_t comp_sz = sz_buf.cpu ? *(const uint64_t *)sz_buf.cpu : 0ull;
                uint64_t d_intra = rec_b.barriers_intra - rec_a.barriers_intra;
                tc72.rv->destroy_as(tc72.res, tlas72, 2ull);
                tc72.rv->destroy_as(tc72.res, blas_b, 2ull);
                tc72.rv->destroy_as(tc72.res, blas_a, 2ull);
                tc72.mv->destroy_buf(tc72.res, inst_buf.buf_id, 2ull);
                tc72.mv->destroy_buf(tc72.res, sz_buf.buf_id,   2ull);
                tc72.mv->destroy_buf(tc72.res, scr_t.buf_id,    2ull);
                tc72.mv->destroy_buf(tc72.res, scr_b.buf_id,    2ull);
                tc72.mv->destroy_buf(tc72.res, scr_a.buf_id,    2ull);
                tc72.mv->destroy_buf(tc72.res, vb72.buf_id,     2ull);
                core_test_destroy(&tc72);

                if (r_a1 != BS_CORE_OK || r_a2 != BS_CORE_OK || r_b1 != BS_CORE_OK ||
                    r_b2 != BS_CORE_OK || r_b3 != BS_CORE_OK || r_b4 != BS_CORE_OK || r_b5 != BS_CORE_OK) {
                    fprintf(stderr, "FAIL: Shot 72 RT AS encode rc=%d/%d %d/%d/%d/%d/%d\n",
                            r_a1, r_a2, r_b1, r_b2, r_b3, r_b4, r_b5);
                    return 53;
                }
                if (rec_a.rt_builds != 2ull || rec_a.barriers_intra != 0ull) {
                    fprintf(stderr, "FAIL: Shot 72 disjoint BLAS expected rt=2 intra=0, got rt=%llu intra=%llu\n",
                            (unsigned long long)rec_a.rt_builds, (unsigned long long)rec_a.barriers_intra);
                    return 54;
                }
                if (d_intra != 4ull || comp_sz == 0ull) {
                    fprintf(stderr, "FAIL: Shot 72 hazard AS expected d_intra=4 comp_sz>0, got d_intra=%llu comp_sz=%llu\n",
                            (unsigned long long)d_intra, (unsigned long long)comp_sz);
                    return 55;
                }
            } else {
                core_test_destroy(&tc72);
            }
        }

        printf("BS_CORE_PARALLEL_PASS: 4 threads -> 4 MTL4CommandBuffers -> 1 commit -> 4/4 RTs + MTLMathModeFast + 8-chamber chaingun + cross-frame compute overlap + non-eff compiler pool + unified compute+blit + compacted ICB + capture timeline + per-dispatch attribution + deferred Render->Compute overlap + MTL4 compute workgroup hints + Shot70_residency_coalesce + Shot71_comp_barrier_dedup + Shot72_rt_as_concurrent_hazards exact\n");
        return 0;
    }
}
