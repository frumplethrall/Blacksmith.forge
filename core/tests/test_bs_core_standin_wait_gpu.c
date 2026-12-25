/*
 * Blacksmith/core/tests/test_bs_core_standin_wait_gpu.c
 * Pure-C23 live-GPU regression test for Core stand-in-aware PSO wait (Kind #4A).
 */
#include "core_test_harness.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include <stdio.h>
#include <string.h>
extern const uint8_t *test_core_pso_cache_air_bytes(void);
extern uint32_t       test_core_pso_cache_air_len(void);

static void fill_specs(bs_core_spec_const_t s[3], uint32_t k, uint32_t salt, uint32_t rounds) {
    const uint32_t vals[3] = { k, salt, rounds };
    bs_mem_zero(NULL, s, sizeof(bs_core_spec_const_t) * 3u);
    for (uint32_t i = 0u; i < 3u; i++) {
        s[i].index = i; s[i].type = BS_SPEC_UINT32;
        bs_mem_copy(NULL, s[i].value, sizeof(s[i].value), &vals[i], sizeof(uint32_t));
    }
}

static bs_pso_id submit_gfx(core_test_ctx_t *tc, bs_lib_id lib, const char *vs, const char *fs,
                            const bs_core_spec_const_t *sp, uint32_t vc, uint32_t fc) {
    bs_core_pso_desc_t pd;
    bs_mem_zero(NULL, &pd, sizeof(pd));
    pd.color_format = BS_CORE_FMT_BGRA8_UNORM; pd.sample_count = 1u; pd.color_write_mask = 0x1Fu;
    strncpy(pd.vs_entry, vs, sizeof(pd.vs_entry) - 1u);
    strncpy(pd.fs_entry, fs, sizeof(pd.fs_entry) - 1u);
    return tc->sv->submit_pso(tc->sh, &pd, lib, lib, sp, vc, sp, fc);
}

static int run_draw(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc, bs_tex_id rt, uint64_t fn,
                    bs_pso_id pid, bs_pso_id sid, uint64_t *d_si, uint64_t *d_drop, uint8_t px[4]) {
    bs_core_pass_desc_t bp; bs_core_viewport_scissor_t vp; bs_core_cmd_stats_t s0, s1;
    bs_mem_zero(NULL, &bp, sizeof(bp));
    bp.load_action = BS_CORE_LOAD_CLEAR; bp.store_action = BS_CORE_STORE_STORE;
    bp.clear_rgba[2] = 1.0f; bp.clear_rgba[3] = 1.0f;
    bs_mem_zero(NULL, &vp, sizeof(vp));
    vp.vp_w = 16.0f; vp.vp_h = 16.0f; vp.vp_zfar = 1.0f; vp.sc_w = 16u; vp.sc_h = 16u;
    bs_core_draw_t dr = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 1u, 0u, 0u };
    tc->cv->get_stats(tc->cmd, &s0);
    tc->cv->enc_begin(enc);
    core_test_enc_begin_pass_tex(tc, enc, &bp, rt, (bs_tex_id){ 0ull });
    tc->cv->enc_set_viewport_scissor(enc, &vp);
    core_test_enc_set_pso_standin(tc, enc, pid, sid);
    tc->cv->enc_draw(enc, &dr);
    tc->cv->enc_end_pass(enc);
    tc->cv->enc_end(enc);
    tc->cv->get_stats(tc->cmd, &s1);
    *d_si = s1.standin_fallbacks - s0.standin_fallbacks;
    *d_drop = s1.draws_dropped_no_pso - s0.draws_dropped_no_pso;
    core_test_commit_wait(tc, enc, fn);
    if (!px) return 1;
    uint8_t img[16u * 16u * 4u]; bs_mem_zero(NULL, img, sizeof(img));
    if (tc->cv->readback_texture(tc->cmd, rt, 0u, 10u, 1u, 16u, 16u, 64u, img, sizeof(img)) != BS_CORE_OK) return 0;
    bs_mem_copy(NULL, px, 4u, img + (8u * 16u + 8u) * 4u, 4u);
    return 1;
}

static int test_edge_cases(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc, bs_tex_id rt, bs_lib_id lib) {
    uint64_t si_c1 = 0, dr_c1 = 0, si_c2 = 0, dr_c2 = 0, si_d = 0, dr_d = 0, si_e = 0, dr_e = 0;
    uint8_t px_c1[4] = {0}, px_d[4] = {0};
    /* C1: mid-wait failing stand-in falls back cleanly to compiling primary (red pixel) */
    int ok = run_draw(tc, enc, rt, 3ull, submit_gfx(tc, lib, "vs_wm", "fs_lru", NULL, 0u, 0u),
                      submit_gfx(tc, lib, "vs_wm", "fs_missing_si", NULL, 0u, 0u), &si_c1, &dr_c1, px_c1);
    /* C2: pre-failed stand-in falls back cleanly to compiling primary */
    bs_pso_id pre_bad = submit_gfx(tc, lib, "vs_wm", "fs_wm", NULL, 0u, 0u);
    tc->sv->fail_pso(tc->sh, pre_bad);
    ok &= run_draw(tc, enc, rt, 4ull, submit_gfx(tc, lib, "vs_wm", "fs_lru", NULL, 0u, 0u),
                   pre_bad, &si_c2, &dr_c2, NULL);
    /* D: stale/destroyed primary waits for & binds compiling stand-in (white pixel) */
    bs_pso_id stale = submit_gfx(tc, lib, "vs_wm", "fs_lru", NULL, 0u, 0u);
    tc->sv->flush_compiles(tc->sh);
    tc->sv->destroy_pso(tc->sh, stale, 0ull);
    ok &= run_draw(tc, enc, rt, 5ull, stale, submit_gfx(tc, lib, "vs_wm", "fs_wm", NULL, 0u, 0u),
                   &si_d, &dr_d, px_d);
    /* E: both primary and stand-in failed -> drops cleanly without hanging */
    uint64_t te0 = bs_os_uptime_ns();
    ok &= run_draw(tc, enc, rt, 6ull, submit_gfx(tc, lib, "vs_wm", "fs_missing_p", NULL, 0u, 0u),
                   submit_gfx(tc, lib, "vs_wm", "fs_missing_s", NULL, 0u, 0u), &si_e, &dr_e, NULL);
    double e_ms = (double)(bs_os_uptime_ns() - te0) / 1e6;
    if (!ok || si_c1 || dr_c1 || px_c1[2] != 255u || px_c1[0] != 0u || si_c2 || dr_c2 ||
        si_d != 1ull || dr_d || px_d[0] != 255u || px_d[2] != 255u || si_e || dr_e != 1ull || e_ms >= 1000.0) {
        fprintf(stderr, "FAIL C/D/E: ok=%d si=(%llu,%llu,%llu,%llu) dr=(%llu,%llu,%llu,%llu) e_ms=%.2f\n",
                ok, (unsigned long long)si_c1, (unsigned long long)si_c2, (unsigned long long)si_d,
                (unsigned long long)si_e, (unsigned long long)dr_c1, (unsigned long long)dr_c2,
                (unsigned long long)dr_d, (unsigned long long)dr_e, e_ms);
        return 0;
    }
    return 1;
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    core_test_ctx_t tc;
    if (!core_test_init(&tc, NULL)) return 1;
    bs_core_texture_desc_t td; bs_mem_zero(NULL, &td, sizeof(td));
    td.width = 16u; td.height = 16u; td.pixel_format = BS_CORE_FMT_BGRA8_UNORM;
    td.mip_levels = 1u; td.sample_count = 1u; td.usage_flags = 1u | 2u;
    bs_tex_id rt = tc.mv->create_tex(tc.res, &td);
    bs_lib_id lib = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                      test_core_pso_cache_air_bytes(), test_core_pso_cache_air_len());
    tc.sv->flush_compiles(tc.sh);
    bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);
    uint32_t salt = (uint32_t)(bs_os_uptime_ns() ^ 0x5A3C91E7ull) | 1u;
    for (uint32_t i = 0u; i < 64u; i++) {
        bs_core_spec_const_t cs[3]; fill_specs(cs, i, salt, 24u);
        bs_core_compute_pso_desc_t cp; bs_mem_zero(NULL, &cp, sizeof(cp));
        strncpy(cp.cs_entry, "cs_pso_var", sizeof(cp.cs_entry) - 1u);
        (void)tc.sv->submit_cpso(tc.sh, &cp, lib, cs, 3u);
    }
    bs_core_spec_const_t ps[3]; fill_specs(ps, 999u, salt, 24u);
    bs_pso_id pid = submit_gfx(&tc, lib, "vs_pso_var", "fs_pso_plain", ps, 2u, 3u);
    bs_pso_id sid = submit_gfx(&tc, lib, "vs_wm", "fs_wm", NULL, 0u, 0u);
    int pre_p = tc.sv->is_pso_ready(tc.sh, pid), pre_s = tc.sv->is_pso_ready(tc.sh, sid);
    uint64_t si_a = 0, dr_a = 0, si_b = 0, dr_b = 0; uint8_t px_a[4] = {0};
    int ok = run_draw(&tc, enc, rt, 1ull, pid, sid, &si_a, &dr_a, px_a);
    tc.sv->flush_compiles(tc.sh);
    ok &= run_draw(&tc, enc, rt, 2ull, pid, sid, &si_b, &dr_b, NULL);
    ok &= test_edge_cases(&tc, enc, rt, lib);
    tc.sv->flush_compiles(tc.sh);
    tc.mv->destroy_tex(tc.res, rt, 6ull);
    core_test_destroy(&tc);
    if (!ok || pre_p || pre_s || si_a != 1ull || dr_a || px_a[0] != 255u || px_a[2] != 255u || si_b || dr_b) {
        fprintf(stderr, "FAIL A/B: ok=%d pre=(%d,%d) si=(%llu,%llu) dr=(%llu,%llu)\n", ok, pre_p, pre_s,
                (unsigned long long)si_a, (unsigned long long)si_b, (unsigned long long)dr_a, (unsigned long long)dr_b);
        return 1;
    }
    printf("PASS test_bs_core_standin_wait_gpu (A/B/C1/C2/D/E verified)\n");
    return 0;
}
