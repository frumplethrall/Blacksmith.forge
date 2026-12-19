/*
 * Blacksmith/core/tests/test_bs_core_multi_instance.mm
 * Real Metal 4 GPU isolation test (Option A Core Lane contracts):
 * Verifies two bs_core_t instances coexist concurrently with zero shared mutable global state:
 *   1. Create Core A (green) and Core B (blue) simultaneously.
 *   2. Compile shaders + PSOs, render, and read back exact pixels on both concurrently.
 *   3. Destroy Core A while Core B remains active.
 *   4. Compile a new shader + PSO (red), render, and read back exact pixels on Core B.
 *   5. Destroy Core B cleanly.
 */
#import <Foundation/Foundation.h>

#include "core_test_harness.h"
#include "bs_bellows_mem_ops.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct core_inst {
    core_test_ctx_t tc;
    bs_tex_id       rt_tex;
    uint64_t        frame_n;
};

static int inst_init(core_inst *inst) {
    bs_mem_zero(NULL, inst, sizeof(*inst));
    if (!core_test_init(&inst->tc, NULL)) return -1;

    bs_core_texture_desc_t rt;
    bs_mem_zero(NULL, &rt, sizeof(rt));
    rt.width        = 32u;
    rt.height       = 32u;
    rt.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
    rt.mip_levels   = 1u;
    rt.sample_count = 1u;
    rt.usage_flags  = 1u | 2u;
    inst->rt_tex = inst->tc.mv->create_tex(inst->tc.res, &rt);
    return BS_TEX_ID_IS_VALID(inst->rt_tex) ? 0 : -1;
}

extern "C" {
const uint8_t *test_core_multi_inst_air_bytes(void);
uint32_t       test_core_multi_inst_air_len(void);
}

static bs_pso_id inst_install_color_shader(core_inst *inst, float r, float g, float b) {
    bs_lib_id lid = inst->tc.sv->submit_lib(inst->tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                            test_core_multi_inst_air_bytes(),
                                            test_core_multi_inst_air_len());

    bs_core_spec_const_t fs_specs[3];
    bs_mem_zero(NULL, fs_specs, sizeof(fs_specs));
    const float vals[3] = { r, g, b };
    for (uint32_t i = 0u; i < 3u; i++) {
        fs_specs[i].index = i;
        fs_specs[i].type  = BS_SPEC_FLOAT;
        bs_mem_copy(NULL, fs_specs[i].value, sizeof(fs_specs[i].value), &vals[i], sizeof(float));
    }

    bs_core_pso_desc_t pp;
    bs_mem_zero(NULL, &pp, sizeof(pp));
    pp.color_format     = BS_CORE_FMT_RGBA8_UNORM;
    pp.color_write_mask = 0xFu;
    pp.sample_count     = 1u;
    strcpy(pp.vs_entry, "vs_main");
    strcpy(pp.fs_entry, "fs_main");
    bs_pso_id pid = inst->tc.sv->submit_pso(inst->tc.sh, &pp, lid, lid, NULL, 0u, fs_specs, 3u);
    inst->tc.sv->flush_compiles(inst->tc.sh);
    return pid;
}

static void inst_draw_and_readback(core_inst *inst, bs_pso_id pso_id, uint8_t out_rgba[4]) {
    core_test_ctx_t *tc = &inst->tc;
    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    tc->cv->enc_begin(enc);

    bs_core_pass_desc_t bp;
    bs_mem_zero(NULL, &bp, sizeof(bp));
    bp.load_action  = BS_CORE_LOAD_CLEAR;
    bp.store_action = BS_CORE_STORE_STORE;
    core_test_enc_begin_pass_tex(tc, enc, &bp, inst->rt_tex, (bs_tex_id){ 0ull });

    bs_core_viewport_scissor_t vp;
    bs_mem_zero(NULL, &vp, sizeof(vp));
    vp.vp_w = 32.0f; vp.vp_h = 32.0f; vp.vp_zfar = 1.0f;
    vp.sc_w = 32u; vp.sc_h = 32u;
    tc->cv->enc_set_viewport_scissor(enc, &vp);

    core_test_enc_set_pso(tc, enc, pso_id);

    bs_core_draw_t dp;
    bs_mem_zero(NULL, &dp, sizeof(dp));
    dp.prim_type      = BS_CORE_PRIM_TRIANGLE;
    dp.vertex_count   = 3u;
    dp.instance_count = 1u;
    tc->cv->enc_draw(enc, &dp);

    tc->cv->enc_end_pass(enc);
    tc->cv->enc_end(enc);

    core_test_commit_wait(tc, enc, ++inst->frame_n);

    uint8_t img[32u * 32u * 4u];
    bs_mem_zero(NULL, img, sizeof(img));
    tc->cv->readback_texture(tc->cmd, inst->rt_tex, 0u, 10u, 1u,
                             32u, 32u, 32u * 4u, img, (uint32_t)sizeof(img));
    bs_mem_copy(NULL, out_rgba, 4u, img + (16u * 32u + 16u) * 4u, 4u);
}

int main(void) {
    @autoreleasepool {
        core_inst a, b;
        if (inst_init(&a) != 0 || inst_init(&b) != 0) {
            fprintf(stderr, "FAIL: inst_init\n");
            return 1;
        }

        bs_pso_id pso_a  = inst_install_color_shader(&a, 0.0f, 1.0f, 0.0f); /* green */
        bs_pso_id pso_b1 = inst_install_color_shader(&b, 0.0f, 0.0f, 1.0f); /* blue  */

        uint8_t px_a[4] = {0}, px_b1[4] = {0}, px_b2[4] = {0};
        inst_draw_and_readback(&a, pso_a, px_a);
        inst_draw_and_readback(&b, pso_b1, px_b1);

        if (px_a[0] != 0 || px_a[1] != 255 || px_a[2] != 0 || px_a[3] != 255) {
            fprintf(stderr, "FAIL: Core A pixel = (%u,%u,%u,%u)\n", px_a[0], px_a[1], px_a[2], px_a[3]);
            return 2;
        }
        if (px_b1[0] != 0 || px_b1[1] != 0 || px_b1[2] != 255 || px_b1[3] != 255) {
            fprintf(stderr, "FAIL: Core B pixel1 = (%u,%u,%u,%u)\n", px_b1[0], px_b1[1], px_b1[2], px_b1[3]);
            return 3;
        }

        core_test_destroy(&a.tc);

        bs_pso_id pso_b2 = inst_install_color_shader(&b, 1.0f, 0.0f, 0.0f); /* red */
        inst_draw_and_readback(&b, pso_b2, px_b2);
        if (px_b2[0] != 255 || px_b2[1] != 0 || px_b2[2] != 0 || px_b2[3] != 255) {
            fprintf(stderr, "FAIL: Core B post-A-destroy pixel2 = (%u,%u,%u,%u)\n",
                    px_b2[0], px_b2[1], px_b2[2], px_b2[3]);
            return 4;
        }

        core_test_destroy(&b.tc);
        printf("BS_CORE_MULTI_INSTANCE_PASS: A=(0,255,0,255) B1=(0,0,255,255) B2_after_A_destroy=(255,0,0,255)\n");
        return 0;
    }
}
