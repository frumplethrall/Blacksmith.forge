/*
 * Blacksmith/smelter/tests/test_smelter_hardening.c
 * Pure-C23 black-box regression suite locking Priority 0 Kind 4B Smelter hardening invariants
 * strictly through the sealed public bs_smelter.h contract + live Apple air-validate / air-opt.
 */
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"
#include "bs_nibbler.h"
#include "bs_smelter.h"

#include <stdio.h>
#include <string.h>

static int disasm_mtlb_ir(const uint8_t *mtlb, uint32_t mlen, char *out_ll, size_t out_cap) {
    if (!mtlb || mlen < 20u || !out_ll || out_cap < 64u) return 0;
    out_ll[0] = '\0';
    for (uint32_t i = 0u; i + 20u <= mlen; i++) {
        if (mtlb[i] == 0xDEu && mtlb[i + 1u] == 0xC0u && mtlb[i + 2u] == 0x17u && mtlb[i + 3u] == 0x0Bu) {
            uint32_t off = 0u, sz = 0u;
            (void)bs_mem_copy(NULL, &off, 4u, mtlb + i + 8u, 4u);
            (void)bs_mem_copy(NULL, &sz, 4u, mtlb + i + 12u, 4u);
            if (off <= mlen && sz <= mlen && i + off + sz <= mlen && sz >= 16u) {
                char path[256];
                if (bs_os_write_temp_file("/tmp/bs_sm_hc_bc_", mtlb + i + off, sz, path, sizeof(path)) != 0) return 0;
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

static int validate_mtlb_live(const uint8_t *mtlb, uint32_t mlen) {
    char path[256];
    if (bs_os_write_temp_file("/tmp/bs_sm_hc_ml_", mtlb, mlen, path, sizeof(path)) != 0) return 0;
    const char *const argv[] = { "/usr/bin/xcrun", "-sdk", "macosx", "air-validate", path, NULL };
    char out[512];
    size_t olen = 0u;
    int rc = bs_os_run_capture(argv, 15000u, out, sizeof(out), &olen);
    (void)bs_os_unlink(path);
    return (rc == 0) ? 1 : 0;
}

static int test_h1_epoch_and_error_guards(void) {
    int ok = (BS_SMELTER_CACHE_EPOCH >= 50u);
    bs_smelter_ctx_t *ctx = bs_smelter_ctx_create(NULL);
    bs_smelter_mod_t *empty = bs_smelter_mod_create(ctx);
    uint8_t buf[1024];
    bs_smelter_artifact_t art;
    (void)bs_mem_zero(NULL, &art, sizeof(art));
    bs_smelter_mod_compile_opts_t opts;
    (void)bs_mem_zero(NULL, &opts, sizeof(opts));
    opts.stage = BS_SMELTER_STAGE_CS;
    opts.opt_level = 2u;
    opts.strict_verify = 1u;
    if (!ctx || !empty) ok = 0;
    if (ok && bs_smelter_mod_emit_metallib(ctx, empty, buf, sizeof(buf), &art) == BS_SMELTER_OK) ok = 0;
    if (ok && bs_smelter_mod_compile(ctx, empty, &opts, buf, sizeof(buf), &art) == BS_SMELTER_OK) ok = 0;
    if (ok && bs_smelter_mod_emit_metallib(ctx, empty, buf, 64u, &art) != BS_SMELTER_ERR_INVALID) ok = 0;
    bs_smelter_mod_destroy(empty);
    bs_smelter_ctx_destroy(ctx);
    printf("[%s] H1_EPOCH_AND_ERROR_GUARDS (epoch=%u)\n", ok ? "PASS" : "FAIL", (unsigned)BS_SMELTER_CACHE_EPOCH);
    return ok;
}

static int test_h2_reject_reason_lifetime_and_nibbler(void) {
    bs_nibbler_create_desc_t ndesc;
    (void)bs_mem_zero(NULL, &ndesc, sizeof(ndesc));
    ndesc.initial_mode = BS_NIBBLER_CAPTURE;
    ndesc.disable_log = 1u;
    bs_nibbler_t *nib = bs_nibbler_create(&ndesc);
    bs_smelter_deps_t deps;
    (void)bs_mem_zero(NULL, &deps, sizeof(deps));
    deps.nibbler = nib;
    deps.target_air_ver = BS_SMELTER_TARGET_M40_AIR28;
    deps.opt_level = 2u;
    bs_smelter_ctx_t *ctx = bs_smelter_ctx_create(&deps);
    int ok = (nib != NULL && ctx != NULL);
    if (ok) {
        char stack_reason[24];
        snprintf(stack_reason, sizeof(stack_reason), "stack_verify_tag");
        bs_smelter_note_reject(ctx, BS_SMELTER_STAGE_CS, 16u, stack_reason, 7u, 42u, "detail_a", "test_h2");
        snprintf(stack_reason, sizeof(stack_reason), "CLOBBERED_STACK");
        char fmt_buf[1024];
        uint32_t flen = bs_smelter_format_reject_stats(ctx, fmt_buf, sizeof(fmt_buf));
        if (flen == 0u || strstr(fmt_buf, "stack_verify_tag") == NULL || strstr(fmt_buf, "CLOBBERED") != NULL) {
            ok = 0;
        }
        bs_smelter_dump_reject_stats(ctx);
        bs_nibbler_flush(nib);
        bs_nibbler_stats_t nst;
        (void)bs_mem_zero(NULL, &nst, sizeof(nst));
        bs_nibbler_get_stats(nib, "engine.dair", &nst);
        if (nst.total_drained < 2u) ok = 0;
    }
    bs_smelter_ctx_destroy(ctx);
    bs_nibbler_destroy(nib);
    printf("[%s] H2_REJECT_REASON_LIFETIME_AND_NIBBLER\n", ok ? "PASS" : "FAIL");
    return ok;
}

static int test_h3_all_23_utils_live_air_validate(void) {
    uint8_t *buf = (uint8_t *)bs_mem_host_alloc(NULL, 262144u, 16u);
    if (!buf) return 0;
    int ok = 1;
    uint32_t validated = 0u;
    for (uint32_t k = 1u; k <= 23u; k++) {
        uint32_t n = bs_smelter_get_util_air((bs_smelter_util_kind_t)k, NULL, buf, 262144u);
        if (n == 0u || !validate_mtlb_live(buf, n)) {
            printf("  [FAIL] util kind=%u len=%u failed air-validate\n", (unsigned)k, (unsigned)n);
            ok = 0;
        } else {
            validated++;
        }
    }
    /* Also validate RT_INST_XFORM with explicit BDA mapping configured */
    bs_smelter_util_cfg_t cfg;
    (void)bs_mem_zero(NULL, &cfg, sizeof(cfg));
    cfg.size = (uint32_t)sizeof(cfg);
    for (uint32_t i = 0u; i < 8u; i++) cfg.buf_slots[i] = BS_SMELTER_UTIL_SLOT_DEFAULT;
    for (uint32_t i = 0u; i < 4u; i++) {
        cfg.tex_slots[i] = BS_SMELTER_UTIL_SLOT_DEFAULT;
        cfg.smp_slots[i] = BS_SMELTER_UTIL_SLOT_DEFAULT;
    }
    cfg.bda_va_base = 0x100000000ull;
    cfg.bda_off_mask = 0x0FFFFFFFull;
    cfg.bda_slot_shift = 28u;
    cfg.bda_max_slots = 64u;
    uint32_t n_bda = bs_smelter_get_util_air(BS_SMELTER_UTIL_RT_INST_XFORM, &cfg, buf, 262144u);
    if (n_bda == 0u || !validate_mtlb_live(buf, n_bda)) ok = 0;
    bs_mem_host_free(NULL, buf);
    printf("[%s] H3_ALL_23_UTILS_LIVE_AIR_VALIDATE (%u/23 + bda_cfg)\n", ok ? "PASS" : "FAIL", (unsigned)validated);
    return ok;
}

static int test_h4_hardened_util_ir_invariants(void) {
    uint8_t *buf = (uint8_t *)bs_mem_host_alloc(NULL, 262144u, 16u);
    char    *ll  = (char *)bs_mem_host_alloc(NULL, 262144u, 16u);
    if (!buf || !ll) {
        if (ll) bs_mem_host_free(NULL, ll);
        if (buf) bs_mem_host_free(NULL, buf);
        return 0;
    }
    int ok = 1;
    /* (a) RT_ENTRY (#20) must zero-init both [16 x i8] pl and [384 x i8] ctx allocas */
    uint32_t n20 = bs_smelter_get_util_air(BS_SMELTER_UTIL_RT_ENTRY, NULL, buf, 262144u);
    if (n20 == 0u || !disasm_mtlb_ir(buf, n20, ll, 262144u) ||
        strstr(ll, "store [16 x i8] zeroinitializer") == NULL ||
        strstr(ll, "store [384 x i8] zeroinitializer") == NULL) {
        ok = 0;
    }
    /* (b) RT_INST_XFORM (#16) with bda_max_slots==0 omits air-buffer-no-alias on writable buffers
     *     and keeps it on read-only buffers */
    uint32_t n16 = bs_smelter_get_util_air(BS_SMELTER_UTIL_RT_INST_XFORM, NULL, buf, 262144u);
    if (n16 == 0u || !disasm_mtlb_ir(buf, n16, ll, 262144u) ||
        strstr(ll, "i8 addrspace(1)* nocapture readonly \"air-buffer-no-alias\" %0") == NULL ||
        strstr(ll, "i8 addrspace(1)* nocapture %2,") == NULL) {
        ok = 0;
    }
    bs_mem_host_free(NULL, ll);
    bs_mem_host_free(NULL, buf);
    printf("[%s] H4_HARDENED_UTIL_IR_INVARIANTS\n", ok ? "PASS" : "FAIL");
    return ok;
}

static int test_h5_targets_and_pair_link_validate(void) {
    uint8_t *avs = (uint8_t *)bs_mem_host_alloc(NULL, 65536u, 16u);
    uint8_t *afs = (uint8_t *)bs_mem_host_alloc(NULL, 65536u, 16u);
    if (!avs || !afs) {
        if (afs) bs_mem_host_free(NULL, afs);
        if (avs) bs_mem_host_free(NULL, avs);
        return 0;
    }
    int ok = 1;
    const uint32_t targets[3] = {
        BS_SMELTER_TARGET_M40_AIR28,
        BS_SMELTER_TARGET_M40_AIR29,
        BS_SMELTER_TARGET_M41_AIR29
    };
    const float rgba[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
    for (uint32_t ti = 0u; ti < 3u; ti++) {
        bs_smelter_deps_t deps;
        (void)bs_mem_zero(NULL, &deps, sizeof(deps));
        deps.target_air_ver = targets[ti];
        deps.opt_level = 2u;
        deps.flags = BS_SMELTER_CTX_FLAG_STRICT_VERIFY;
        bs_smelter_ctx_t *ctx = bs_smelter_ctx_create(&deps);
        bs_smelter_mod_t *mvs = bs_smelter_mod_create(ctx);
        bs_smelter_mod_t *mfs = bs_smelter_mod_create(ctx);
        bs_smelter_gfx_link_opts_t lopts;
        (void)bs_mem_zero(NULL, &lopts, sizeof(lopts));
        lopts.color_att_mask = 1u;
        lopts.opt_level = 2u;
        lopts.target_air_ver = targets[ti];
        lopts.strict_verify = 1u;
        lopts.compile_flags = BS_SMELTER_COMPILE_FLAG_AUTO_EARLY_Z;
        bs_smelter_artifact_t av, af;
        bs_smelter_gfx_link_result_t lres;
        (void)bs_mem_zero(NULL, &av, sizeof(av));
        (void)bs_mem_zero(NULL, &af, sizeof(af));
        (void)bs_mem_zero(NULL, &lres, sizeof(lres));
        if (!ctx || !mvs || !mfs ||
            bs_smelter_mod_add_fullscreen_vs(mvs, "vs_pair", 0.5f) != BS_SMELTER_OK ||
            bs_smelter_mod_add_const_color_fs(mfs, "fs_pair", rgba) != BS_SMELTER_OK ||
            bs_smelter_mod_compile_gfx_pair(ctx, mvs, mfs, &lopts, avs, 65536u, &av, afs, 65536u, &af, &lres) != BS_SMELTER_OK ||
            !validate_mtlb_live(avs, av.byte_len) ||
            !validate_mtlb_live(afs, af.byte_len) ||
            (af.fs_tbdr_flags & BS_SMELTER_FS_FLAG_EARLY_Z) == 0u) {
            ok = 0;
        }
        bs_smelter_mod_destroy(mfs);
        bs_smelter_mod_destroy(mvs);
        bs_smelter_ctx_destroy(ctx);
    }
    bs_mem_host_free(NULL, afs);
    bs_mem_host_free(NULL, avs);
    printf("[%s] H5_TARGETS_AND_PAIR_LINK_VALIDATE (AIR 2.8 + 2.9 M40/M41)\n", ok ? "PASS" : "FAIL");
    return ok;
}

int main(void) {
    int fails = 0;
    if (!test_h1_epoch_and_error_guards()) fails++;
    if (!test_h2_reject_reason_lifetime_and_nibbler()) fails++;
    if (!test_h3_all_23_utils_live_air_validate()) fails++;
    if (!test_h4_hardened_util_ir_invariants()) fails++;
    if (!test_h5_targets_and_pair_link_validate()) fails++;
    printf("SMELTER_HARDENING_SUMMARY: fails=%d\n", fails);
    return fails ? 1 : 0;
}
