/*
 * Blacksmith/smelter/tests/test_smelter_neutral.c
 * Pure-C23 Guest-Blind & Metal-Blind Smelter Spine Contract Verification.
 *
 * Links strictly against libbs_smelter.a + libbs_nibbler.a + libbs_bellows.a
 * (ZERO Patron Kits, ZERO Core, ZERO Metal, ZERO guest bytecode).
 */
#include "bs_smelter.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"
#include "bs_nibbler.h"

#include <stdio.h>
#include <string.h>

static int has_mtlb_magic(const uint8_t *buf, uint32_t len) {
    return (buf && len >= 64u &&
            buf[0] == 'M' && buf[1] == 'T' && buf[2] == 'L' && buf[3] == 'B') ? 1 : 0;
}

static int test_neutral_module_emit(void) {
    bs_smelter_deps_t deps;
    (void)bs_mem_zero(NULL, &deps, sizeof(deps));
    deps.target_air_ver = BS_SMELTER_TARGET_M40_AIR28;
    deps.opt_level      = 2u;

    bs_smelter_ctx_t *ctx = bs_smelter_ctx_create(&deps);
    if (!ctx) return 0;

    bs_smelter_mod_t *mod = bs_smelter_mod_create(ctx);
    if (!mod) { bs_smelter_ctx_destroy(ctx); return 0; }

    const float rgba[4] = { 1.0f, 0.5f, 0.25f, 1.0f };
    int ok = (bs_smelter_mod_add_fullscreen_vs(mod, "vs_neutral", 0.25f) == BS_SMELTER_OK) &&
             (bs_smelter_mod_add_const_color_fs(mod, "fs_neutral", rgba) == BS_SMELTER_OK);

    uint8_t *air = (uint8_t *)bs_mem_host_alloc(NULL, 65536u, 16u);
    bs_smelter_artifact_t art;
    (void)bs_mem_zero(NULL, &art, sizeof(art));
    int rc = ok ? bs_smelter_mod_emit_metallib(ctx, mod, air, 65536u, &art) : BS_SMELTER_ERR_INVALID;

    bs_smelter_stats_t st;
    bs_smelter_get_stats(ctx, &st);
    ok = ok && (rc == BS_SMELTER_OK) && has_mtlb_magic(air, art.byte_len) &&
         (art.color_out_mask == 0x101u) && (art.air_ver_minor == 8u) &&
         (art.metal_ver_major == 4u) && (art.metal_ver_minor == 0u) &&
         (art.used_disc_ts == 0u) && (st.compiled_ok == 1u) && (st.rejected == 0u) &&
         (st.total_air_bytes == (uint64_t)art.byte_len);

    /* Defensive error paths: NULL args, empty module, small buffer overflow */
    bs_smelter_mod_t *empty_mod = bs_smelter_mod_create(ctx);
    int r_null = bs_smelter_mod_emit_metallib(NULL, mod, air, 65536u, NULL);
    int r_empty = bs_smelter_mod_emit_metallib(ctx, empty_mod, air, 65536u, NULL);
    int r_ovf = bs_smelter_mod_emit_metallib(ctx, mod, air, 256u, NULL);
    int r_bad_vs = bs_smelter_mod_add_fullscreen_vs(mod, "", 0.0f);
    int r_bad_fs = bs_smelter_mod_add_const_color_fs(mod, "fs_bad", NULL);
    char diag[1024];
    uint32_t dlen = bs_smelter_format_reject_stats(ctx, diag, (uint32_t)sizeof(diag));
    bs_smelter_get_stats(ctx, &st);

    ok = ok && (r_null == BS_SMELTER_ERR_INVALID) && (r_empty == BS_SMELTER_ERR_INVALID) &&
         (r_ovf == BS_SMELTER_ERR_OVERFLOW) && (r_bad_vs == BS_SMELTER_ERR_INVALID) &&
         (r_bad_fs == BS_SMELTER_ERR_INVALID) && (st.rejected == 2u) && (dlen > 0u);

    bs_smelter_mod_destroy(empty_mod);
    bs_smelter_mod_destroy(mod);
    bs_smelter_ctx_destroy(ctx);

    /* AIR 2.9 / Metal 4.1 target version check */
    deps.target_air_ver = BS_SMELTER_TARGET_M41_AIR29;
    ctx = bs_smelter_ctx_create(&deps);
    mod = bs_smelter_mod_create(ctx);
    int rc29 = (ctx && mod && bs_smelter_mod_add_const_color_fs(mod, "fs_m41", rgba) == BS_SMELTER_OK)
        ? bs_smelter_mod_emit_metallib(ctx, mod, air, 65536u, &art)
        : BS_SMELTER_ERR_INVALID;
    ok = ok && (rc29 == BS_SMELTER_OK) && has_mtlb_magic(air, art.byte_len) &&
         (art.air_ver_minor == 9u) && (art.metal_ver_major == 4u) && (art.metal_ver_minor == 1u);

    bs_smelter_mod_destroy(mod);
    bs_smelter_ctx_destroy(ctx);
    bs_mem_host_free(NULL, air);
    printf("[%s] T1_SMELTER_NEUTRAL_MOD_EMIT\n", ok ? "PASS" : "FAIL");
    return ok;
}

static int buf_contains_cstr(const uint8_t *buf, uint32_t len, const char *s) {
    size_t slen = strlen(s) + 1u;
    for (uint32_t off = 0u; off + (uint32_t)slen <= len; off++) {
        if (bs_mem_cmp(buf + off, s, slen) == 0) return 1;
    }
    return 0;
}

static int test_util_air_kernels(void) {
    uint8_t *buf = (uint8_t *)bs_mem_host_alloc(NULL, 65536u, 16u);
    if (!buf) return 0;
    bs_smelter_util_cfg_t bad_cfg;
    (void)bs_mem_zero(NULL, &bad_cfg, sizeof(bad_cfg));
    bad_cfg.size = 4u;
    int ok = (bs_smelter_get_util_air((bs_smelter_util_kind_t)0u, NULL, buf, 65536u) == 0u) &&
             (bs_smelter_get_util_air((bs_smelter_util_kind_t)99u, NULL, buf, 65536u) == 0u) &&
             (bs_smelter_get_util_air(BS_SMELTER_UTIL_BLIT, NULL, buf, 16u) == 0u) &&
             (bs_smelter_get_util_air(BS_SMELTER_UTIL_BLIT, &bad_cfg, buf, 65536u) == 0u);
    static const char *const kBannedGuestSyms[7] = {
        "vs_vk", "fs_vk", "cs_vk", "obj_vk", "mesh_vk", "rt_dispatch_vk", "src_vk_inst"
    };
    uint32_t built = 0u;
    for (uint32_t k = (uint32_t)BS_SMELTER_UTIL_NOOP_GFX; k <= (uint32_t)BS_SMELTER_UTIL_UNPACK_LEGACY; k++) {
        uint32_t n = bs_smelter_get_util_air((bs_smelter_util_kind_t)k, NULL, buf, 65536u);
        if (!has_mtlb_magic(buf, n)) {
            fprintf(stderr, "  FAIL util kind=%u len=%u\n", k, n);
            ok = 0;
        } else {
            built++;
            for (uint32_t b = 0u; b < 7u; b++) {
                if (buf_contains_cstr(buf, n, kBannedGuestSyms[b])) {
                    fprintf(stderr, "  FAIL neutral util kind=%u leaked guest symbol %s\n",
                            k, kBannedGuestSyms[b]);
                    ok = 0;
                }
            }
        }
    }
    /* Verify guest-neutral default entry names & caller-supplied slot/entry overrides */
    uint32_t ng_n = bs_smelter_get_util_air(BS_SMELTER_UTIL_NOOP_GFX, NULL, buf, 65536u);
    ok = ok && buf_contains_cstr(buf, ng_n, "vs_noop") && buf_contains_cstr(buf, ng_n, "fs_noop");
    uint32_t rt_n = bs_smelter_get_util_air(BS_SMELTER_UTIL_RT_ENTRY, NULL, buf, 65536u);
    ok = ok && buf_contains_cstr(buf, rt_n, "cs_rt_dispatch");

    bs_smelter_util_cfg_t custom;
    (void)bs_mem_zero(NULL, &custom, sizeof(custom));
    custom.size = (uint32_t)sizeof(custom);
    (void)bs_mem_fill(NULL, custom.buf_slots, (uint8_t)BS_SMELTER_UTIL_SLOT_DEFAULT, sizeof(custom.buf_slots));
    (void)bs_mem_fill(NULL, custom.tex_slots, (uint8_t)BS_SMELTER_UTIL_SLOT_DEFAULT, sizeof(custom.tex_slots));
    (void)bs_mem_fill(NULL, custom.smp_slots, (uint8_t)BS_SMELTER_UTIL_SLOT_DEFAULT, sizeof(custom.smp_slots));
    custom.entry_names[0] = "vs_custom_patron";
    custom.entry_names[1] = "fs_custom_patron";
    uint32_t cn = bs_smelter_get_util_air(BS_SMELTER_UTIL_NOOP_GFX, &custom, buf, 65536u);
    ok = ok && has_mtlb_magic(buf, cn) &&
         buf_contains_cstr(buf, cn, "vs_custom_patron") &&
         buf_contains_cstr(buf, cn, "fs_custom_patron") &&
         !buf_contains_cstr(buf, cn, "vs_noop");

    custom.entry_names[0] = "cs_custom_rt";
    custom.entry_names[1] = NULL;
    custom.buf_slots[0]   = 7u;
    uint32_t crn = bs_smelter_get_util_air(BS_SMELTER_UTIL_RT_ENTRY, &custom, buf, 65536u);
    ok = ok && has_mtlb_magic(buf, crn) &&
         buf_contains_cstr(buf, crn, "cs_custom_rt") &&
         !buf_contains_cstr(buf, crn, "cs_rt_dispatch");

    uint32_t blit_n = bs_smelter_get_util_air(BS_SMELTER_UTIL_BLIT, NULL, buf, 65536u);
    static const char *const kBlitEntries[13] = {
        "vs_blit", "fs_blit", "fs_blit_2da", "fs_blit_3d",
        "fs_blit_n", "fs_blit_u", "fs_blit_i",
        "fs_blit_2da_n", "fs_blit_2da_u", "fs_blit_2da_i",
        "fs_blit_3d_n", "fs_blit_3d_u", "fs_blit_3d_i",
    };
    uint32_t blit_found = 0u;
    for (uint32_t i = 0u; i < 13u; i++) {
        if (buf_contains_cstr(buf, blit_n, kBlitEntries[i])) blit_found++;
        else { fprintf(stderr, "  FAIL blit missing entry %s\n", kBlitEntries[i]); ok = 0; }
    }
    uint32_t ul_n = bs_smelter_get_util_air(BS_SMELTER_UTIL_UNPACK_LEGACY, NULL, buf, 65536u);
    ok = ok && has_mtlb_magic(buf, ul_n) && buf_contains_cstr(buf, ul_n, "cs_unpack_legacy_2d");
    bs_mem_host_free(NULL, buf);
    printf("[%s] T2_SMELTER_UTIL_AIR_KERNELS (built=%u/23 blit_entries=%u/13)\n", ok ? "PASS" : "FAIL", built, blit_found);
    return ok;
}

static int test_hw_binding_scope(void) {
    int ok = (BS_ABI_MAX_ARG_BUFS == 31u) &&
             (BS_ABI_MAX_ARG_TEXS == 128u) &&
             (BS_ABI_MAX_ARG_SMPS == 16u) &&
             (BS_ABI_MAX_VTX_ATTRS == 31u) &&
             (BS_ABI_MAX_VTX_BINDS == 31u);
    printf("[%s] T3_SMELTER_HW_BINDING_SCOPE\n", ok ? "PASS" : "FAIL");
    return ok;
}

static int test_fs_tbdr_flags_and_early_z(void) {
    bs_smelter_deps_t deps;
    (void)bs_mem_zero(NULL, &deps, sizeof(deps));
    deps.target_air_ver = BS_SMELTER_TARGET_M40_AIR28;
    deps.opt_level      = 2u;
    deps.flags          = BS_SMELTER_CTX_FLAG_STRICT_VERIFY;
    bs_smelter_ctx_t *ctx = bs_smelter_ctx_create(&deps);
    if (!ctx) return 0;

    uint8_t *air0 = (uint8_t *)bs_mem_host_alloc(NULL, 65536u, 16u);
    uint8_t *air1 = (uint8_t *)bs_mem_host_alloc(NULL, 65536u, 16u);
    uint8_t *airv = (uint8_t *)bs_mem_host_alloc(NULL, 65536u, 16u);
    uint8_t *airf = (uint8_t *)bs_mem_host_alloc(NULL, 65536u, 16u);
    const float rgba[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
    int ok = (air0 != NULL && air1 != NULL && airv != NULL && airf != NULL);

    bs_smelter_mod_t *m0 = ok ? bs_smelter_mod_create(ctx) : NULL;
    bs_smelter_mod_t *m1 = ok ? bs_smelter_mod_create(ctx) : NULL;
    bs_smelter_mod_t *mv = ok ? bs_smelter_mod_create(ctx) : NULL;
    bs_smelter_mod_t *mf = ok ? bs_smelter_mod_create(ctx) : NULL;
    ok = ok && m0 && m1 && mv && mf &&
         (bs_smelter_mod_add_const_color_fs(m0, "fs_tbdr", rgba) == BS_SMELTER_OK) &&
         (bs_smelter_mod_add_const_color_fs(m1, "fs_tbdr", rgba) == BS_SMELTER_OK) &&
         (bs_smelter_mod_add_fullscreen_vs(mv, "vs_pair", 0.5f) == BS_SMELTER_OK) &&
         (bs_smelter_mod_add_const_color_fs(mf, "fs_tbdr", rgba) == BS_SMELTER_OK);

    bs_smelter_mod_compile_opts_t o0, o1;
    (void)bs_mem_zero(NULL, &o0, sizeof(o0));
    o0.stage = BS_SMELTER_STAGE_FS; o0.opt_level = 2u; o0.strict_verify = 1u;
    o1 = o0;
    o1.compile_flags = BS_SMELTER_COMPILE_FLAG_AUTO_EARLY_Z;

    bs_smelter_artifact_t a0, a1, av, af;
    (void)bs_mem_zero(NULL, &a0, sizeof(a0));
    (void)bs_mem_zero(NULL, &a1, sizeof(a1));
    (void)bs_mem_zero(NULL, &av, sizeof(av));
    (void)bs_mem_zero(NULL, &af, sizeof(af));

    if (ok) {
        int rc0 = bs_smelter_mod_compile(ctx, m0, &o0, air0, 65536u, &a0);
        int rc1 = bs_smelter_mod_compile(ctx, m1, &o1, air1, 65536u, &a1);
        bs_smelter_gfx_link_opts_t lo;
        (void)bs_mem_zero(NULL, &lo, sizeof(lo));
        lo.opt_level = 2u; lo.strict_verify = 1u;
        lo.compile_flags = BS_SMELTER_COMPILE_FLAG_AUTO_EARLY_Z;
        int rcp = bs_smelter_mod_compile_gfx_pair(ctx, mv, mf, &lo, airv, 65536u, &av, airf, 65536u, &af, NULL);
        ok = (rc0 == BS_SMELTER_OK && rc1 == BS_SMELTER_OK && rcp == BS_SMELTER_OK &&
              has_mtlb_magic(air0, a0.byte_len) && has_mtlb_magic(air1, a1.byte_len) &&
              has_mtlb_magic(airf, af.byte_len) &&
              a0.fs_tbdr_flags == 0u &&
              a1.fs_tbdr_flags == BS_SMELTER_FS_FLAG_EARLY_Z &&
              av.fs_tbdr_flags == 0u &&
              af.fs_tbdr_flags == BS_SMELTER_FS_FLAG_EARLY_Z &&
              a1.byte_len > a0.byte_len &&
              af.byte_len > a0.byte_len);
    }

    bs_smelter_mod_destroy(mf);
    bs_smelter_mod_destroy(mv);
    bs_smelter_mod_destroy(m1);
    bs_smelter_mod_destroy(m0);
    bs_mem_host_free(NULL, airf);
    bs_mem_host_free(NULL, airv);
    bs_mem_host_free(NULL, air1);
    bs_mem_host_free(NULL, air0);
    bs_smelter_ctx_destroy(ctx);
    printf("[%s] T4_SMELTER_FS_TBDR_FLAGS_AND_EARLY_Z (plain=%uB early_z=%uB pair_fs=%uB)\n",
           ok ? "PASS" : "FAIL", a0.byte_len, a1.byte_len, af.byte_len);
    return ok;
}

static int air_opt_disasm_mtlb(const uint8_t *mtlb, uint32_t mlen, char *out_ll, size_t out_cap) {
    if (!mtlb || mlen < 20u || !out_ll || out_cap < 64u) return 0;
    out_ll[0] = '\0';
    for (uint32_t i = 0u; i + 20u <= mlen; i++) {
        if (mtlb[i] == 0xDEu && mtlb[i + 1u] == 0xC0u && mtlb[i + 2u] == 0x17u && mtlb[i + 3u] == 0x0Bu) {
            uint32_t off = 0u, sz = 0u;
            (void)bs_mem_copy(NULL, &off, 4u, mtlb + i + 8u, 4u);
            (void)bs_mem_copy(NULL, &sz, 4u, mtlb + i + 12u, 4u);
            if (off <= mlen && sz <= mlen && i + off + sz <= mlen && sz >= 16u) {
                char path[256];
                if (bs_os_write_temp_file("/tmp/bs_sm_airopt_", mtlb + i + off, sz, path, sizeof(path)) != 0) return 0;
                const char *const argv[] = { "/usr/bin/xcrun", "air-opt", "-S", path, "-o", "-", NULL };
                size_t olen = 0u;
                int rc = bs_os_run_capture(argv, 15000u, out_ll, out_cap, &olen);
                (void)bs_os_unlink(path);
                return (rc == 0 && olen > 0u) ? 1 : 0;
            }
        }
    }
    return 0;
}

static int test_fp_attr_modes(void) {
    bs_smelter_deps_t deps;
    (void)bs_mem_zero(NULL, &deps, sizeof(deps));
    deps.target_air_ver = BS_SMELTER_TARGET_M41_AIR29;
    deps.opt_level      = 2u;
    bs_smelter_ctx_t *ctx = bs_smelter_ctx_create(&deps);
    if (!ctx) return 0;
    bs_smelter_mod_t *mvs = bs_smelter_mod_create(ctx);
    bs_smelter_mod_t *mfs = bs_smelter_mod_create(ctx);
    uint8_t *avs = (uint8_t *)bs_mem_host_alloc(NULL, 65536u, 16u);
    uint8_t *afs = (uint8_t *)bs_mem_host_alloc(NULL, 65536u, 16u);
    char    *llv = (char *)bs_mem_host_alloc(NULL, 65536u, 16u);
    char    *llf = (char *)bs_mem_host_alloc(NULL, 65536u, 16u);
    const float rgba[4] = { 0.2f, 0.4f, 0.6f, 1.0f };
    bs_smelter_artifact_t art_v, art_f;
    (void)bs_mem_zero(NULL, &art_v, sizeof(art_v));
    (void)bs_mem_zero(NULL, &art_f, sizeof(art_f));
    int ok = (mvs && mfs && avs && afs && llv && llf &&
              bs_smelter_mod_add_fullscreen_vs(mvs, "vs_inv", 0.5f) == BS_SMELTER_OK &&
              bs_smelter_mod_add_const_color_fs(mfs, "fs_fast", rgba) == BS_SMELTER_OK &&
              bs_smelter_mod_emit_metallib(ctx, mvs, avs, 65536u, &art_v) == BS_SMELTER_OK &&
              bs_smelter_mod_emit_metallib(ctx, mfs, afs, 65536u, &art_f) == BS_SMELTER_OK);
    if (ok) {
        ok = air_opt_disasm_mtlb(avs, art_v.byte_len, llv, 65536u) &&
             air_opt_disasm_mtlb(afs, art_f.byte_len, llf, 65536u) &&
             strstr(llv, "\"invariance-late-contract\"") != NULL &&
             strstr(llv, "\"unsafe-fp-math\"") == NULL &&
             strstr(llf, "\"unsafe-fp-math\"=\"true\"") != NULL &&
             strstr(llf, "\"invariance-late-contract\"") == NULL;
    }
    bs_mem_host_free(NULL, llf);
    bs_mem_host_free(NULL, llv);
    bs_mem_host_free(NULL, afs);
    bs_mem_host_free(NULL, avs);
    bs_smelter_mod_destroy(mfs);
    bs_smelter_mod_destroy(mvs);
    bs_smelter_ctx_destroy(ctx);
    printf("[%s] T5_SMELTER_FP_ATTR_MODES\n", ok ? "PASS" : "FAIL");
    return ok;
}

int main(void) {
    int fails = 0;
    if (!test_neutral_module_emit()) fails++;
    if (!test_util_air_kernels()) fails++;
    if (!test_hw_binding_scope()) fails++;
    if (!test_fs_tbdr_flags_and_early_z()) fails++;
    if (!test_fp_attr_modes()) fails++;
    printf("SMELTER_NEUTRAL_SUMMARY: fails=%d\n", fails);
    return fails ? 1 : 0;
}
