/*
 * Blacksmith/core/tests/test_bs_core_pso_cache_gpu.c
 * Unified Pure-C23 Public-API Metal 4 PSO Archive Cache & Compiler Priority Suite
 * (Option A Core Lane contracts).
 *
 * Covers:
 *   C0..C2: pso_cache_path ownership (kept buffer, scribbled caller buffer, >PATH_MAX)
 *   L0..L2: archive reload across sessions + corrupt shard rejection (0xCBFEBABE)
 *   S0..S2: single-shard serializer, two-batch delta, staggered-wave stress
 *   D0..D3: warm-hit zero recapture (compute & render compact delta shards, multi-archive S3)
 *   T1:     64-shard saturation persistence (rescued from legacy orphan test)
 *   T2:     compute PSO priority bypassing gameplay-mode large-lib throttle
 *   T6:     warm archive key distinction (color_write_mask pixel readback on real GPU)
 */
#include "core_test_harness.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include <dirent.h>
#include <libgen.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

extern const uint8_t *test_core_pso_cache_air_bytes(void);
extern uint32_t       test_core_pso_cache_air_len(void);
extern const uint8_t *test_core_pso_dedup_a_air_bytes(void);
extern uint32_t       test_core_pso_dedup_a_air_len(void);
extern const uint8_t *test_core_pso_dedup_b_air_bytes(void);
extern uint32_t       test_core_pso_dedup_b_air_len(void);

enum {
    kMinShardBytes     = 4096,
    kMetallibExtLen    = 9,
    kComputeSeedCount  = 48,
    kComputeNewCount   = 4,
    kRenderSeedCount   = 16,
    kRenderNewCount    = 1,
    kComputeDeltaRatio = 4,
    kRenderDeltaRatio  = 3,
    kOverlongPad       = PATH_MAX + 8,
    kOverlongCap       = 2 * PATH_MAX + 64
};

static const unsigned char kFatMagic[4] = { 0xCBu, 0xFEu, 0xBAu, 0xBEu };
static const char kCorruptPayload[]     = "NOT_A_VALID_METAL_ARCHIVE_FILE_PAYLOAD_0123456789ABCDEF";
static const char kMetallibSuffix[]     = ".metallib";

typedef struct dir_cache_summary {
    int      file_count;
    int      valid_count;
    uint64_t base_bytes;
    uint64_t shard_bytes;
} dir_cache_summary_t;

static int make_dir_1(const char *root, const char *name, char *out, size_t cap) {
    if (snprintf(out, cap, "%s/pso_cache_gpu.%d.%s", root, (int)getpid(), name) >= (int)cap) return 0;
    return mkdir(out, 0755) == 0;
}

static int valid_shard_file(const char *path, uint64_t *out_bytes) {
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size < kMinShardBytes) return 0;
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    unsigned char m[4] = { 0, 0, 0, 0 };
    size_t n = fread(m, 1u, 4u, fp);
    fclose(fp);
    if (n != 4u || bs_mem_cmp(m, kFatMagic, 4u) != 0) return 0;
    if (out_bytes) *out_bytes = (uint64_t)st.st_size;
    return 1;
}

static int inspect_cache_dir(const char *dir, dir_cache_summary_t *out) {
    bs_mem_zero(NULL, out, sizeof(*out));
    DIR *d = opendir(dir);
    if (!d) return 0;
    for (struct dirent *e = readdir(d); e != NULL; e = readdir(d)) {
        size_t len = strlen(e->d_name);
        if (e->d_name[0] == '.' || len < (size_t)kMetallibExtLen) continue;
        if (strcmp(e->d_name + len - (size_t)kMetallibExtLen, ".metallib") != 0) continue;
        out->file_count++;
        char full[PATH_MAX];
        uint64_t sz = 0ull;
        if (snprintf(full, sizeof(full), "%s/%s", dir, e->d_name) < (int)sizeof(full) &&
            valid_shard_file(full, &sz)) {
            out->valid_count++;
            if (strcmp(e->d_name, "cache.metallib") == 0) out->base_bytes = sz;
            else out->shard_bytes += sz;
        }
    }
    closedir(d);
    return 1;
}

static int count_entries(const char *dir, const char *prefix, const char *suffix) {
    DIR *d = opendir(dir);
    if (!d) return -1;
    size_t pl = strlen(prefix), sl = strlen(suffix);
    int n = 0;
    for (struct dirent *e = readdir(d); e != NULL; e = readdir(d)) {
        size_t len = strlen(e->d_name);
        if (e->d_name[0] == '.' || len < pl + sl) continue;
        if (strncmp(e->d_name, prefix, pl) == 0 && strcmp(e->d_name + len - sl, suffix) == 0) n++;
    }
    closedir(d);
    return n;
}

static int write_garbage_file(const char *path) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return 0;
    size_t n = fwrite(kCorruptPayload, 1u, sizeof(kCorruptPayload) - 1u, fp);
    fclose(fp);
    return n == sizeof(kCorruptPayload) - 1u;
}

static int copy_file_raw(const char *src, const char *dst) {
    FILE *in = fopen(src, "rb");
    if (!in) return 0;
    FILE *out = fopen(dst, "wb");
    if (!out) { fclose(in); return 0; }
    uint8_t buf[16384];
    size_t n;
    int ok = 1;
    while ((n = fread(buf, 1u, sizeof(buf), in)) > 0u) {
        if (fwrite(buf, 1u, n, out) != n) { ok = 0; break; }
    }
    fclose(in);
    fclose(out);
    return ok;
}

static int create_with_cache_epoch(core_test_ctx_t *tc, const char *cache_path, uint32_t epoch) {
    bs_core_create_info_t ci;
    bs_mem_zero(NULL, &ci, sizeof(ci));
    ci.pso_cache_path  = cache_path;
    ci.pso_cache_epoch = epoch;
    return core_test_init(tc, &ci);
}

static int create_with_cache(core_test_ctx_t *tc, const char *cache_path) {
    return create_with_cache_epoch(tc, cache_path, 0u);
}

static void fill_pso_specs(bs_core_spec_const_t specs[3], uint32_t k, uint32_t salt, int math_rounds) {
    bs_mem_zero(NULL, specs, sizeof(bs_core_spec_const_t) * 3u);
    const uint32_t vals[3] = { k, salt, (math_rounds > 0) ? (uint32_t)math_rounds : 0u };
    for (uint32_t i = 0u; i < 3u; i++) {
        specs[i].index = i;
        specs[i].type  = BS_SPEC_UINT32;
        bs_mem_copy(NULL, specs[i].value, sizeof(specs[i].value), &vals[i], sizeof(uint32_t));
    }
}

static bs_cpso_id install_compute(core_test_ctx_t *tc, uint32_t k, uint32_t salt, int math_rounds) {
    bs_lib_id lid = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_pso_cache_air_bytes(),
                                       test_core_pso_cache_air_len());
    bs_core_spec_const_t specs[3];
    fill_pso_specs(specs, k, salt, math_rounds);
    bs_core_compute_pso_desc_t cp;
    bs_mem_zero(NULL, &cp, sizeof(cp));
    strncpy(cp.cs_entry, "cs_pso_var", sizeof(cp.cs_entry) - 1u);
    return tc->sv->submit_cpso(tc->sh, &cp, lid, specs, 3u);
}

static int compile_compute_range(core_test_ctx_t *tc, uint32_t first_k, uint32_t count,
                                 uint32_t salt, int math_rounds) {
    if (count > 128u) return 0;
    bs_cpso_id ids[128];
    for (uint32_t i = 0u; i < count; i++) {
        ids[i] = install_compute(tc, first_k + i, salt, math_rounds);
    }
    tc->sv->flush_compiles(tc->sh);
    for (uint32_t i = 0u; i < count; i++) {
        if (tc->sv->cpso_max_threads(tc->sh, ids[i]) == 0u) return 0;
    }
    return 1;
}

static bs_pso_id install_render(core_test_ctx_t *tc, uint32_t k, uint32_t salt, int math_rounds) {
    bs_lib_id lid = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_pso_cache_air_bytes(),
                                       test_core_pso_cache_air_len());
    bs_core_spec_const_t specs[3];
    fill_pso_specs(specs, k, salt, math_rounds);
    bs_core_pso_desc_t pd;
    bs_mem_zero(NULL, &pd, sizeof(pd));
    pd.color_format = BS_CORE_FMT_BGRA8_UNORM; pd.sample_count = 1u;
    strncpy(pd.vs_entry, "vs_pso_var", sizeof(pd.vs_entry) - 1u);
    strncpy(pd.fs_entry, ((k & 1u) != 0u) ? "fs_pso_tex" : "fs_pso_plain", sizeof(pd.fs_entry) - 1u);
    return tc->sv->submit_pso(tc->sh, &pd, lid, lid, specs, 2u, specs, 3u);
}

static int compile_render_batch(core_test_ctx_t *tc, uint32_t count, uint32_t salt, int math_rounds) {
    if (count > 64u) return 0;
    bs_pso_id ids[64];
    for (uint32_t k = 0u; k < count; k++) ids[k] = install_render(tc, k, salt, math_rounds);
    tc->sv->flush_compiles(tc->sh);
    for (uint32_t k = 0u; k < count; k++) {
        if (tc->sv->is_pso_ready(tc->sh, ids[k]) != 1) return 0;
    }
    return 1;
}

/* ---- C0..C2: pso_cache_path ownership ---- */
static int run_path_case(const char *root, const char *tag, int scribble, int overlong) {
    char base[PATH_MAX], cache[PATH_MAX], work[PATH_MAX], prev[PATH_MAX];
    if (!make_dir_1(root, tag, base, sizeof(base)) ||
        snprintf(cache, sizeof(cache), "%s/cache", base) >= (int)sizeof(cache) ||
        snprintf(work, sizeof(work), "%s/work", base) >= (int)sizeof(work) ||
        mkdir(cache, 0755) != 0 || mkdir(work, 0755) != 0 || !getcwd(prev, sizeof(prev))) {
        fprintf(stderr, "FAIL %s: dir setup failed\n", tag);
        return 1;
    }
    char path_buf[kOverlongCap];
    if (overlong) {
        int len = snprintf(path_buf, sizeof(path_buf), "%s/", cache);
        bs_mem_fill(NULL, path_buf + len, (uint8_t)('a'), (size_t)kOverlongPad);
        bs_mem_copy(NULL, path_buf + len + kOverlongPad, sizeof(kMetallibSuffix), kMetallibSuffix, sizeof(kMetallibSuffix));
    } else {
        snprintf(path_buf, sizeof(path_buf), "%s/cache.metallib", cache);
    }
    if (chdir(work) != 0) return 1;
    core_test_ctx_t tc;
    int ok = 0;
    if (create_with_cache(&tc, path_buf)) {
        if (scribble) { bs_mem_fill(NULL, path_buf, (uint8_t)(0xFF), sizeof(path_buf) - 1u); path_buf[sizeof(path_buf) - 1u] = '\0'; }
        ok = compile_compute_range(&tc, 0u, 8u, 11u + (uint32_t)scribble + (uint32_t)overlong * 2u, 2);
        core_test_destroy(&tc);
    }
    if (chdir(prev) != 0 || !ok) { fprintf(stderr, "FAIL %s: session failed\n", tag); return 1; }
    if (overlong) {
        int c0 = count_entries(cache, "", ""), w0 = count_entries(work, "", "");
        if (c0 != 0 || w0 != 0) { fprintf(stderr, "FAIL %s: cache=%d work=%d\n", tag, c0, w0); return 1; }
    } else {
        int c0 = count_entries(cache, "cache", ".metallib"), s0 = count_entries(work, "(null)", "");
        if (c0 < 1 || s0 != 0) { fprintf(stderr, "FAIL %s: cached=%d strays=%d\n", tag, c0, s0); return 1; }
    }
    printf("PASS %s\n", tag);
    return 0;
}

/* ---- L0..L2: archive reload & corrupt rejection (pure public API) ---- */
static int check_archive_reload_and_corrupt(const char *root) {
    int fails = 0;
    /* L0 + L2: cold seed -> add corrupt shard 250 -> warm reload compiles all 8 with 0 new files */
    char dir[PATH_MAX], cache[PATH_MAX], bad[PATH_MAX];
    if (!make_dir_1(root, "l02", dir, sizeof(dir)) ||
        snprintf(cache, sizeof(cache), "%s/cache.metallib", dir) >= (int)sizeof(cache) ||
        snprintf(bad, sizeof(bad), "%s/cache.250.metallib", dir) >= (int)sizeof(bad)) return 1;
    core_test_ctx_t s1;
    int ok1 = create_with_cache(&s1, cache) && compile_compute_range(&s1, 0u, 8u, 77u, 2);
    core_test_destroy(&s1);
    dir_cache_summary_t sum1;
    if (!ok1 || !inspect_cache_dir(dir, &sum1) || sum1.valid_count != 1) {
        fprintf(stderr, "FAIL L0_COLD_SEED\n"); return 1;
    }
    if (!write_garbage_file(bad)) return 1;
    core_test_ctx_t s2;
    int ok2 = create_with_cache(&s2, cache) && compile_compute_range(&s2, 0u, 8u, 77u, 2);
    core_test_destroy(&s2);
    dir_cache_summary_t sum2;
    if (!ok2 || !inspect_cache_dir(dir, &sum2) || sum2.valid_count != 1 || sum2.file_count != 2 ||
        sum2.base_bytes != sum1.base_bytes) {
        fprintf(stderr, "FAIL L0_L2_WARM_RELOAD_WITH_CORRUPT: ok=%d valid=%d files=%d\n",
                ok2, sum2.valid_count, sum2.file_count);
        fails++;
    } else {
        printf("PASS L0_L2_WARM_RELOAD_AND_CORRUPT_SKIPPED\n");
    }

    /* L1: corrupt base + shard1 only -> skipped cleanly, compile succeeds and writes valid shard */
    char dir1[PATH_MAX], c1[PATH_MAX], sh1[PATH_MAX];
    if (!make_dir_1(root, "l1", dir1, sizeof(dir1)) ||
        snprintf(c1, sizeof(c1), "%s/cache.metallib", dir1) >= (int)sizeof(c1) ||
        snprintf(sh1, sizeof(sh1), "%s/cache.1.metallib", dir1) >= (int)sizeof(sh1) ||
        !write_garbage_file(c1) || !write_garbage_file(sh1)) return 1;
    core_test_ctx_t c_bad;
    int okb = create_with_cache(&c_bad, c1) && compile_compute_range(&c_bad, 0u, 2u, 88u, 2);
    core_test_destroy(&c_bad);
    dir_cache_summary_t sumb;
    if (!okb || !inspect_cache_dir(dir1, &sumb) || sumb.valid_count < 1) {
        fprintf(stderr, "FAIL L1_CORRUPT_ONLY_RECOVERED: ok=%d valid=%d\n", okb, sumb.valid_count);
        fails++;
    } else {
        printf("PASS L1_CORRUPT_FILES_SKIPPED_AND_RECOVERED (valid=%d)\n", sumb.valid_count);
    }
    return fails;
}

/* ---- S0..S2: single-shard, two-batch delta, staggered wave stress ---- */
static int check_single_shard_and_waves(const char *root) {
    int fails = 0;
    char dir[PATH_MAX], cache[PATH_MAX];
    /* S0: 16-kernel cold session writes exactly 1 valid shard */
    if (!make_dir_1(root, "s0", dir, sizeof(dir)) ||
        snprintf(cache, sizeof(cache), "%s/cache.metallib", dir) >= (int)sizeof(cache)) return 1;
    core_test_ctx_t c0;
    int ok0 = create_with_cache(&c0, cache) && compile_compute_range(&c0, 0u, 16u, 101u, 2);
    core_test_destroy(&c0);
    dir_cache_summary_t sum0;
    if (!ok0 || !inspect_cache_dir(dir, &sum0) || sum0.file_count != 1 || sum0.valid_count != 1) {
        fprintf(stderr, "FAIL S0_COLD_SINGLE_FILE: files=%d valid=%d\n", sum0.file_count, sum0.valid_count);
        fails++;
    } else {
        printf("PASS S0_COLD_SINGLE_FILE\n");
    }

    /* S1: 2-batch cold (8+flush+8) -> warm all 16 writes 0 new files */
    if (!make_dir_1(root, "s1", dir, sizeof(dir)) ||
        snprintf(cache, sizeof(cache), "%s/cache.metallib", dir) >= (int)sizeof(cache)) return 1;
    core_test_ctx_t c1;
    int ok1 = create_with_cache(&c1, cache) &&
              compile_compute_range(&c1, 0u, 8u, 202u, 2) &&
              compile_compute_range(&c1, 8u, 8u, 202u, 2);
    core_test_destroy(&c1);
    dir_cache_summary_t sum1, sum2;
    if (!ok1 || !inspect_cache_dir(dir, &sum1) || sum1.file_count < 1 || sum1.file_count > 2 ||
        sum1.valid_count != sum1.file_count) {
        fprintf(stderr, "FAIL S1_TWO_BATCH_COLD: files=%d valid=%d\n", sum1.file_count, sum1.valid_count);
        fails++;
    } else {
        core_test_ctx_t w1;
        int okw = create_with_cache(&w1, cache) && compile_compute_range(&w1, 0u, 16u, 202u, 2);
        core_test_destroy(&w1);
        if (!okw || !inspect_cache_dir(dir, &sum2) || sum2.file_count != sum1.file_count) {
            fprintf(stderr, "FAIL S1_TWO_BATCH_WARM: files=%d (was %d)\n", sum2.file_count, sum1.file_count);
            fails++;
        } else {
            printf("PASS S1_TWO_BATCH_DELTA_WARM (files=%d unchanged)\n", sum2.file_count);
        }
    }

    /* S2: 4x8 staggered wave stress under MTL_DEBUG_LAYER=1 */
    if (!make_dir_1(root, "s2", dir, sizeof(dir)) ||
        snprintf(cache, sizeof(cache), "%s/cache.metallib", dir) >= (int)sizeof(cache)) return 1;
    core_test_ctx_t cs;
    int oks = create_with_cache(&cs, cache);
    bs_cpso_id wave_ids[32];
    for (uint32_t w = 0u; w < 4u && oks; w++) {
        for (uint32_t i = 0u; i < 8u; i++) {
            uint32_t k = w * 8u + i;
            wave_ids[k] = install_compute(&cs, k, 303u, 2);
        }
        usleep(15000u);
    }
    if (oks) {
        cs.sv->flush_compiles(cs.sh);
        for (uint32_t k = 0u; k < 32u; k++) {
            if (cs.sv->cpso_max_threads(cs.sh, wave_ids[k]) == 0u) oks = 0;
        }
    }
    core_test_destroy(&cs);
    dir_cache_summary_t sums;
    if (!oks || !inspect_cache_dir(dir, &sums) || sums.file_count < 1 || sums.file_count > 4 ||
        sums.valid_count != sums.file_count) {
        fprintf(stderr, "FAIL S2_STAGGERED_WAVE_STRESS: files=%d valid=%d\n", sums.file_count, sums.valid_count);
        fails++;
    } else {
        printf("PASS S2_STAGGERED_WAVE_STRESS (files=%d)\n", sums.file_count);
    }
    return fails;
}

/* ---- D0..D3: compact warm delta & zero recapture ---- */
static int check_warm_delta_no_recapture(const char *root) {
    int fails = 0;
    char dir[PATH_MAX], cache[PATH_MAX];
    /* D0 + D3: 48 compute seed -> warm 48 + 4 new -> session 3 all 52 zero writes */
    if (!make_dir_1(root, "d0", dir, sizeof(dir)) ||
        snprintf(cache, sizeof(cache), "%s/cache.metallib", dir) >= (int)sizeof(cache)) return 1;
    core_test_ctx_t s1;
    int ok1 = create_with_cache(&s1, cache) && compile_compute_range(&s1, 0u, kComputeSeedCount, 401u, 20);
    core_test_destroy(&s1);
    dir_cache_summary_t sum1, sum2, sum3;
    if (!ok1 || !inspect_cache_dir(dir, &sum1) || sum1.file_count != 1 || sum1.base_bytes == 0ull) {
        fprintf(stderr, "FAIL D0_SEED\n"); return 1;
    }
    core_test_ctx_t s2;
    int ok2 = create_with_cache(&s2, cache) &&
              compile_compute_range(&s2, 0u, kComputeSeedCount + kComputeNewCount, 401u, 20);
    core_test_destroy(&s2);
    if (!ok2 || !inspect_cache_dir(dir, &sum2) || sum2.file_count != 2 || sum2.valid_count != 2 ||
        sum2.base_bytes != sum1.base_bytes || sum2.shard_bytes == 0ull ||
        sum2.shard_bytes * (uint64_t)kComputeDeltaRatio >= sum1.base_bytes) {
        fprintf(stderr, "FAIL D0_WARM_DELTA: seed=%llu delta=%llu\n",
                (unsigned long long)sum1.base_bytes, (unsigned long long)sum2.shard_bytes);
        fails++;
    } else {
        printf("PASS D0_COMPUTE_WARM_DELTA (seed=%llu delta=%llu)\n",
               (unsigned long long)sum1.base_bytes, (unsigned long long)sum2.shard_bytes);
        core_test_ctx_t s3;
        int ok3 = create_with_cache(&s3, cache) &&
                  compile_compute_range(&s3, 0u, kComputeSeedCount + kComputeNewCount, 401u, 20);
        core_test_destroy(&s3);
        if (!ok3 || !inspect_cache_dir(dir, &sum3) || sum3.file_count != 2 ||
            sum3.shard_bytes != sum2.shard_bytes) {
            fprintf(stderr, "FAIL D3_SESSION3_ZERO_WRITES: files=%d\n", sum3.file_count);
            fails++;
        } else {
            printf("PASS D3_SESSION3_MULTI_ARCHIVE_ZERO_WRITES\n");
        }
    }

    /* D2: 16 render PSOs -> warm 16 + 1 new compact delta */
    if (!make_dir_1(root, "d2", dir, sizeof(dir)) ||
        snprintf(cache, sizeof(cache), "%s/cache.metallib", dir) >= (int)sizeof(cache)) return 1;
    core_test_ctx_t r1;
    int ro1 = create_with_cache(&r1, cache) && compile_render_batch(&r1, kRenderSeedCount, 603u, 18);
    core_test_destroy(&r1);
    dir_cache_summary_t rsum1, rsum2;
    if (!ro1 || !inspect_cache_dir(dir, &rsum1) || rsum1.file_count != 1 || rsum1.base_bytes == 0ull) {
        fprintf(stderr, "FAIL D2_RENDER_SEED\n"); return 1;
    }
    core_test_ctx_t r2;
    int ro2 = create_with_cache(&r2, cache) &&
              compile_render_batch(&r2, kRenderSeedCount + kRenderNewCount, 603u, 18);
    core_test_destroy(&r2);
    if (!ro2 || !inspect_cache_dir(dir, &rsum2) || rsum2.file_count != 2 || rsum2.valid_count != 2 ||
        rsum2.shard_bytes == 0ull || rsum2.shard_bytes * (uint64_t)kRenderDeltaRatio >= rsum1.base_bytes) {
        fprintf(stderr, "FAIL D2_RENDER_WARM_DELTA: seed=%llu delta=%llu\n",
                (unsigned long long)rsum1.base_bytes, (unsigned long long)rsum2.shard_bytes);
        fails++;
    } else {
        printf("PASS D2_RENDER_WARM_DELTA (seed=%llu delta=%llu)\n",
               (unsigned long long)rsum1.base_bytes, (unsigned long long)rsum2.shard_bytes);
    }
    return fails;
}

/* ---- T1: 64-shard saturation persistence (public warm-session check) ---- */
static int check_shard_saturation_persists(const char *root) {
    char dir[PATH_MAX], cache[PATH_MAX], sp[PATH_MAX];
    if (!make_dir_1(root, "t1sat", dir, sizeof(dir)) ||
        snprintf(cache, sizeof(cache), "%s/cache.metallib", dir) >= (int)sizeof(cache)) return 1;
    core_test_ctx_t seed;
    int oks = create_with_cache(&seed, cache) && compile_compute_range(&seed, 0u, 8u, 701u, 12);
    core_test_destroy(&seed);
    if (!oks) { fprintf(stderr, "FAIL T1_SAT: seed failed\n"); return 1; }
    for (int k = 1; k <= 64; k++) {
        snprintf(sp, sizeof(sp), "%s/cache.%d.metallib", dir, k);
        if (!copy_file_raw(cache, sp)) { fprintf(stderr, "FAIL T1_SAT: copy %d\n", k); return 1; }
    }
    /* Session 1 with 65 pre-existing shards: compile brand-new shader k=99 -> must persist shard 65 */
    core_test_ctx_t s1;
    int ok1 = create_with_cache(&s1, cache) && compile_compute_range(&s1, 99u, 1u, 709u, 16);
    core_test_destroy(&s1);
    dir_cache_summary_t sum1, sum2;
    if (!ok1 || !inspect_cache_dir(dir, &sum1) || sum1.file_count != 66 || sum1.valid_count != 66) {
        fprintf(stderr, "FAIL T1_SHARD_SATURATION: files=%d valid=%d (want 66)\n",
                sum1.file_count, sum1.valid_count);
        return 1;
    }
    /* Session 2: warm reload of k=99 must hit shard 65 and write 0 new files */
    core_test_ctx_t s2;
    int ok2 = create_with_cache(&s2, cache) && compile_compute_range(&s2, 99u, 1u, 709u, 16);
    core_test_destroy(&s2);
    if (!ok2 || !inspect_cache_dir(dir, &sum2) || sum2.file_count != 66) {
        fprintf(stderr, "FAIL T1_SHARD_SATURATION_WARM: files=%d (want 66)\n", sum2.file_count);
        return 1;
    }
    printf("PASS T1_SHARD_SATURATION_PERSISTS (64 pre-filled -> shard 65 written & warm-hit)\n");
    return 0;
}

/* ---- T2: compute PSO bypasses gameplay-mode large-lib throttle ---- */
static int check_compute_bypasses_gameplay_throttle(void) {
    core_test_ctx_t tc;
    if (!create_with_cache(&tc, NULL)) return 1;
    uint64_t fn = 0ull;
    for (int i = 0; i < 12; i++) {
        fn++;
        tc.dv->present_copy(tc.disp, NULL, (bs_tex_id){ 0ull }, fn);
        core_test_end_primary(&tc, fn);
        (void)tc.yv->wait_frame(tc.sync, fn, 5000u);
    }
    for (uint32_t i = 0u; i < 6u; i++) (void)install_render(&tc, i, 801u + i, 24);
    core_test_buf_t out_buf;
    if (!core_test_buf_create(&tc, 1024u, NULL, 0u, &out_buf)) {
        core_test_destroy(&tc);
        return 1;
    }
    bs_cpso_id cid = install_compute(&tc, 0u, 899u, 16);

    bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);
    tc.cv->enc_begin(enc);
    core_test_enc_bind_buf(&tc, enc, 0u, out_buf.buf_id, 0u);
    core_test_enc_dispatch(&tc, enc, cid, 1u, 1u, 1u, 32u, 1u, 1u);
    tc.cv->enc_end(enc);
    fn++;
    core_test_end_primary(&tc, fn);
    int wrc = tc.yv->wait_frame(tc.sync, fn, 15000u);
    tc.sv->flush_compiles(tc.sh);
    uint32_t mt = tc.sv->cpso_max_threads(tc.sh, cid);
    core_test_destroy(&tc);
    if (wrc != BS_CORE_OK || mt == 0u) {
        fprintf(stderr, "FAIL T2_COMPUTE_GAMEPLAY_PRIO: wrc=%d mt=%u\n", wrc, mt);
        return 1;
    }
    printf("PASS T2_COMPUTE_BYPASSES_GAMEPLAY_THROTTLE (max_threads=%u)\n", mt);
    return 0;
}

/* ---- T6: warm archive key distinguishes color_write_mask on real GPU ---- */
static int check_archive_key_write_mask_gpu(const char *root) {
    char dir[PATH_MAX], cache[PATH_MAX];
    if (!make_dir_1(root, "t6wm", dir, sizeof(dir)) ||
        snprintf(cache, sizeof(cache), "%s/cache.metallib", dir) >= (int)sizeof(cache)) return 1;
    /* Session 1 seeds both write_mask=0xF and write_mask=0x8; Session 2 reloads & renders both */
    for (int sess = 0; sess < 2; sess++) {
        core_test_ctx_t tc;
        if (!create_with_cache(&tc, cache)) return 1;
        bs_lib_id lid = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                          test_core_pso_cache_air_bytes(),
                                          test_core_pso_cache_air_len());
        bs_core_pso_desc_t p1, p2;
        bs_mem_zero(NULL, &p1, sizeof(p1));
        p1.color_format = BS_CORE_FMT_RGBA8_UNORM; p1.sample_count = 1u;
        p1.color_write_mask = 0xFu;
        strncpy(p1.vs_entry, "vs_wm", sizeof(p1.vs_entry) - 1u);
        strncpy(p1.fs_entry, "fs_wm", sizeof(p1.fs_entry) - 1u);
        p2 = p1; p2.color_write_mask = 0x8u; /* MTLColorWriteMaskRed */
        bs_pso_id psos[2];
        psos[0] = tc.sv->submit_pso(tc.sh, &p1, lid, lid, NULL, 0u, NULL, 0u);
        psos[1] = tc.sv->submit_pso(tc.sh, &p2, lid, lid, NULL, 0u, NULL, 0u);
        tc.sv->flush_compiles(tc.sh);
        if (sess == 1) {
            bs_core_texture_desc_t td;
            bs_mem_zero(NULL, &td, sizeof(td));
            td.width = 4u; td.height = 4u; td.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
            td.mip_levels = 1u; td.sample_count = 1u; td.usage_flags = 2u;
            bs_tex_id texs[2];
            texs[0] = tc.mv->create_tex(tc.res, &td);
            texs[1] = tc.mv->create_tex(tc.res, &td);

            bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);
            tc.cv->enc_begin(enc);
            for (uint32_t idx = 0u; idx < 2u; idx++) {
                bs_core_pass_desc_t rp;
                bs_mem_zero(NULL, &rp, sizeof(rp));
                rp.load_action = BS_CORE_LOAD_CLEAR; rp.store_action = BS_CORE_STORE_STORE;
                core_test_enc_begin_pass_tex(&tc, enc, &rp, texs[idx], (bs_tex_id){ 0ull });
                core_test_enc_set_pso(&tc, enc, psos[idx]);
                bs_core_draw_t dr;
                bs_mem_zero(NULL, &dr, sizeof(dr));
                dr.prim_type = BS_CORE_PRIM_TRIANGLE; dr.vertex_count = 3u; dr.instance_count = 1u;
                tc.cv->enc_draw(enc, &dr);
                tc.cv->enc_end_pass(enc);
            }
            tc.cv->enc_end(enc);
            core_test_commit_wait(&tc, enc, 1ull);

            uint8_t px1[4 * 4 * 4] = { 0 }, px2[4 * 4 * 4] = { 0 };
            tc.cv->readback_texture(tc.cmd, texs[0], 0u, 10u, 1u, 4u, 4u, 16u, px1, sizeof(px1));
            tc.cv->readback_texture(tc.cmd, texs[1], 0u, 11u, 1u, 4u, 4u, 16u, px2, sizeof(px2));
            core_test_destroy(&tc);
            if (px1[0] != 255u || px1[1] != 255u || px1[2] != 255u || px1[3] != 255u ||
                px2[0] != 255u || px2[1] != 0u   || px2[2] != 0u   || px2[3] != 0u) {
                fprintf(stderr, "FAIL T6_ARCHIVE_KEY_WRITE_MASK: p1=(%u,%u,%u,%u) p2=(%u,%u,%u,%u)\n",
                        px1[0], px1[1], px1[2], px1[3], px2[0], px2[1], px2[2], px2[3]);
                return 1;
            }
        } else {
            core_test_destroy(&tc);
        }
    }
    printf("PASS T6_ARCHIVE_KEY_WRITE_MASK_GPU\n");
    return 0;
}

/* ---- C1/C2/C3: lib dedup vs 1-bit diff GPU, 300-PSO base LRU churn, debounced single-shard ---- */
static int check_compile_cache_public_gpu(const char *root) {
    /* C1: identical AIR lib dedup + distinct AIR lib correctness on GPU */
    {
        core_test_ctx_t tc;
        if (!core_test_init(&tc, NULL)) return 1;
        bs_cpso_id cpsos[3];
        for (uint32_t s = 0u; s < 3u; s++) {
            const uint8_t *air = (s == 2u) ? test_core_pso_dedup_b_air_bytes() : test_core_pso_dedup_a_air_bytes();
            uint32_t alen      = (s == 2u) ? test_core_pso_dedup_b_air_len()   : test_core_pso_dedup_a_air_len();
            bs_lib_id lid = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u, air, alen);
            bs_core_compute_pso_desc_t cd;
            bs_mem_zero(NULL, &cd, sizeof(cd));
            strncpy(cd.cs_entry, "k_dedup", sizeof(cd.cs_entry) - 1u);
            cpsos[s] = tc.sv->submit_cpso(tc.sh, &cd, lid, NULL, 0u);
        }
        tc.sv->flush_compiles(tc.sh);
        uint32_t zeros[4] = { 0u, 0u, 0u, 0u };
        core_test_buf_t obufs[3];
        for (uint32_t s = 0u; s < 3u; s++) {
            if (!core_test_buf_create(&tc, sizeof(zeros), zeros, (uint32_t)sizeof(zeros), &obufs[s])) {
                core_test_destroy(&tc);
                return 1;
            }
        }
        bs_core_cmd_enc_t *enc = tc.cv->enc_primary(tc.cmd);
        tc.cv->enc_begin(enc);
        for (uint32_t s = 0u; s < 3u; s++) {
            core_test_enc_bind_buf(&tc, enc, 0u, obufs[s].buf_id, 0u);
            core_test_enc_dispatch(&tc, enc, cpsos[s], 1u, 1u, 1u, 4u, 1u, 1u);
        }
        tc.cv->enc_end(enc);
        core_test_commit_wait(&tc, enc, 1ull);
        const uint32_t *r1 = (const uint32_t *)obufs[0].cpu;
        const uint32_t *r2 = (const uint32_t *)obufs[1].cpu;
        const uint32_t *r3 = (const uint32_t *)obufs[2].cpu;
        int ok = (r1 && r2 && r3 && r1[0] == 1u && r2[0] == 1u && r3[0] == 2u && r3[3] == 5u);
        core_test_destroy(&tc);
        if (!ok) {
            fprintf(stderr, "FAIL C1_LIB_DEDUP_GPU\n");
            return 1;
        }
        printf("PASS C1_LIB_DEDUP_AND_DISTINCT_GPU\n");
    }

    /* C2: 300 distinct vtx_desc stride PSOs exercise bounded 256-entry base_psos LRU eviction */
    {
        core_test_ctx_t tc;
        if (!core_test_init(&tc, NULL)) return 1;
        bs_lib_id lid = tc.sv->submit_lib(tc.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                          test_core_pso_cache_air_bytes(),
                                          test_core_pso_cache_air_len());
        bs_pso_id pids[300];
        for (uint32_t i = 0u; i < 300u; i++) {
            bs_core_pso_desc_t p;
            bs_mem_zero(NULL, &p, sizeof(p));
            p.color_format = BS_CORE_FMT_BGRA8_UNORM; p.sample_count = 1u;
            p.color_write_mask = 0xFu;
            p.blend_enable = (i == 1u) ? 1u : 0u;
            p.vtx_desc.attr_count = 1u; p.vtx_desc.bind_count = 1u;
            p.vtx_desc.attrs[0].location = 0u; p.vtx_desc.attrs[0].mtl_format = 31u;
            p.vtx_desc.attrs[0].offset = 0u; p.vtx_desc.attrs[0].buffer_index = 0u;
            p.vtx_desc.binds[0].stride = 16u + (i + 1u) * 4u; p.vtx_desc.binds[0].step_function = 1u;
            strncpy(p.vs_entry, "vs_lru", sizeof(p.vs_entry) - 1u);
            strncpy(p.fs_entry, "fs_lru", sizeof(p.fs_entry) - 1u);
            pids[i] = tc.sv->submit_pso(tc.sh, &p, lid, lid, NULL, 0u, NULL, 0u);
        }
        tc.sv->flush_compiles(tc.sh);
        uint32_t ready = 0u;
        for (uint32_t i = 0u; i < 300u; i++) {
            if (tc.sv->is_pso_ready(tc.sh, pids[i]) == 1) ready++;
        }
        core_test_destroy(&tc);
        if (ready < 300u) {
            fprintf(stderr, "FAIL C2_BASE_PSO_LRU_CHURN: ready=%u\n", ready);
            return 1;
        }
        printf("PASS C2_BASE_PSO_BOUNDED_LRU_CHURN (ready=%u)\n", ready);
    }

    /* C3: 4 mini-bursts separated by flush_compiles consolidate into 1 shard + warm hit writes 0 */
    {
        char dir[PATH_MAX], cache[PATH_MAX];
        if (!make_dir_1(root, "c3deb", dir, sizeof(dir)) ||
            snprintf(cache, sizeof(cache), "%s/cache.metallib", dir) >= (int)sizeof(cache)) return 1;
        core_test_ctx_t c1;
        if (!create_with_cache(&c1, cache)) return 1;
        for (uint32_t b = 0u; b < 4u; b++) {
            for (uint32_t i = 0u; i < 4u; i++) {
                (void)install_compute(&c1, b * 4u + i, 909u, 3);
            }
            c1.sv->flush_compiles(c1.sh);
        }
        core_test_destroy(&c1);
        dir_cache_summary_t s1, s2;
        if (!inspect_cache_dir(dir, &s1) || s1.file_count != 1) {
            fprintf(stderr, "FAIL C3_DEBOUNCED_SHARD_FLUSH: cold files=%d (want 1)\n", s1.file_count);
            return 1;
        }
        core_test_ctx_t c2;
        if (!create_with_cache(&c2, cache)) return 1;
        for (uint32_t k = 0u; k < 16u; k++) (void)install_compute(&c2, k, 909u, 3);
        c2.sv->flush_compiles(c2.sh);
        core_test_destroy(&c2);
        if (!inspect_cache_dir(dir, &s2) || s2.file_count != 1) {
            fprintf(stderr, "FAIL C3_DEBOUNCED_SHARD_FLUSH: warm files=%d (want 1)\n", s2.file_count);
            return 1;
        }
        printf("PASS C3_DEBOUNCED_SHARD_FLUSH_NO_FRAGMENTATION (files=1 warm_unchanged=1)\n");
    }

    /* C4: BS_CORE_LIB_FLAG_NO_SPEC disables Metal 4 blend-base specialization while normal libs specialize */
    for (uint32_t mode = 0u; mode < 2u; mode++) {
        core_test_ctx_t tc;
        if (!core_test_init(&tc, NULL)) return 1;
        uint32_t lflags = BS_CORE_LIB_FLAG_AIR_BINARY | (mode ? BS_CORE_LIB_FLAG_NO_SPEC : 0u);
        bs_lib_id lid = tc.sv->submit_lib(tc.sh, lflags, 0u,
                                          test_core_pso_cache_air_bytes(),
                                          test_core_pso_cache_air_len());
        bs_pso_id pids[2];
        for (uint32_t i = 0u; i < 2u; i++) {
            bs_core_pso_desc_t p;
            bs_mem_zero(NULL, &p, sizeof(p));
            p.color_format = BS_CORE_FMT_BGRA8_UNORM; p.sample_count = 1u;
            p.color_write_mask = 0xFu;
            p.blend_enable = i;
            p.vtx_desc.attr_count = 1u; p.vtx_desc.bind_count = 1u;
            p.vtx_desc.attrs[0].location = 0u; p.vtx_desc.attrs[0].mtl_format = 31u;
            p.vtx_desc.attrs[0].offset = 0u; p.vtx_desc.attrs[0].buffer_index = 0u;
            p.vtx_desc.binds[0].stride = 16u; p.vtx_desc.binds[0].step_function = 1u;
            strncpy(p.vs_entry, "vs_lru", sizeof(p.vs_entry) - 1u);
            strncpy(p.fs_entry, "fs_lru", sizeof(p.fs_entry) - 1u);
            pids[i] = tc.sv->submit_pso(tc.sh, &p, lid, lid, NULL, 0u, NULL, 0u);
        }
        tc.sv->flush_compiles(tc.sh);
        int r0 = tc.sv->is_pso_ready(tc.sh, pids[0]);
        int r1 = tc.sv->is_pso_ready(tc.sh, pids[1]);
        bs_core_shader_build_stats_t bst;
        bs_mem_zero(NULL, &bst, sizeof(bst));
        tc.sv->get_build_stats(tc.sh, &bst);
        core_test_destroy(&tc);
        int ok = (r0 == 1 && r1 == 1 && bst.pso_compile_failed == 0ull) &&
                 (mode == 0u ? (bst.base_built >= 1u && bst.spec_hits >= 1u)
                             : (bst.base_built == 0u && bst.spec_hits == 0u));
        if (!ok) {
            fprintf(stderr, "FAIL C4_NO_SPEC_LIB_FLAG mode=%u r=(%d,%d) fail=%llu base=%u spec=%u\n",
                    mode, r0, r1, (unsigned long long)bst.pso_compile_failed, bst.base_built, bst.spec_hits);
            return 1;
        }
    }
    printf("PASS C4_NO_SPEC_LIB_FLAG_BYPASSES_BLEND_SPEC\n");
    return 0;
}

/* ---- E1..E3: DI pso_cache_epoch retirement, archive hit/miss stats, and bounded single-session shard ---- */
static int check_epoch_retire_and_stats_gpu(const char *root) {
    char dir[PATH_MAX], cache[PATH_MAX], sp[PATH_MAX];
    if (!make_dir_1(root, "e123", dir, sizeof(dir)) ||
        snprintf(cache, sizeof(cache), "%s/cache.metallib", dir) >= (int)sizeof(cache)) return 1;

    /* E1: Cold seed at epoch=23 -> duplicate to 4 shards -> warm reload at epoch=23 hits all 8 */
    core_test_ctx_t s1;
    bs_core_stats_t st1, st2, st3, st4;
    bs_mem_zero(NULL, &st1, sizeof(st1));
    int ok1 = create_with_cache_epoch(&s1, cache, 23u) && compile_compute_range(&s1, 0u, 8u, 1101u, 4);
    if (s1.core) bs_core_get_stats(s1.core, &st1);
    core_test_destroy(&s1);
    if (!ok1 || st1.pso_archive_shards_loaded != 0u || st1.pso_archive_shards_retired != 0u ||
        st1.pso_archive_hits != 0ull || st1.pso_archive_misses != 8ull) {
        fprintf(stderr, "FAIL E1_COLD_STATS: loaded=%u retired=%u hits=%llu misses=%llu\n",
                st1.pso_archive_shards_loaded, st1.pso_archive_shards_retired,
                (unsigned long long)st1.pso_archive_hits, (unsigned long long)st1.pso_archive_misses);
        return 1;
    }
    for (int k = 1; k <= 3; k++) {
        snprintf(sp, sizeof(sp), "%s/cache.%d.metallib", dir, k);
        if (!copy_file_raw(cache, sp)) return 1;
    }
    core_test_ctx_t s2;
    bs_mem_zero(NULL, &st2, sizeof(st2));
    int ok2 = create_with_cache_epoch(&s2, cache, 23u) && compile_compute_range(&s2, 0u, 8u, 1101u, 4);
    if (s2.core) bs_core_get_stats(s2.core, &st2);
    core_test_destroy(&s2);
    if (!ok2 || st2.pso_archive_shards_loaded != 4u || st2.pso_archive_shards_retired != 0u ||
        st2.pso_archive_hits != 8ull || st2.pso_archive_misses != 0ull) {
        fprintf(stderr, "FAIL E1_WARM_STATS: loaded=%u retired=%u hits=%llu misses=%llu\n",
                st2.pso_archive_shards_loaded, st2.pso_archive_shards_retired,
                (unsigned long long)st2.pso_archive_hits, (unsigned long long)st2.pso_archive_misses);
        return 1;
    }

    /* E2: Epoch bump 23 -> 24 retires all 4 stale shards cleanly and rebuilds 1 fresh shard */
    core_test_ctx_t s3;
    bs_mem_zero(NULL, &st3, sizeof(st3));
    int ok3 = create_with_cache_epoch(&s3, cache, 24u) && compile_compute_range(&s3, 0u, 8u, 1101u, 4);
    if (s3.core) bs_core_get_stats(s3.core, &st3);
    core_test_destroy(&s3);
    dir_cache_summary_t sum3;
    if (!ok3 || st3.pso_archive_shards_retired != 4u || st3.pso_archive_shards_loaded != 0u ||
        st3.pso_archive_hits != 0ull || st3.pso_archive_misses != 8ull ||
        !inspect_cache_dir(dir, &sum3) || sum3.file_count != 1 || sum3.valid_count != 1) {
        fprintf(stderr, "FAIL E2_EPOCH_RETIRE: retired=%u loaded=%u hits=%llu misses=%llu files=%d\n",
                st3.pso_archive_shards_retired, st3.pso_archive_shards_loaded,
                (unsigned long long)st3.pso_archive_hits, (unsigned long long)st3.pso_archive_misses,
                sum3.file_count);
        return 1;
    }
    core_test_ctx_t s4;
    bs_mem_zero(NULL, &st4, sizeof(st4));
    int ok4 = create_with_cache_epoch(&s4, cache, 24u) && compile_compute_range(&s4, 0u, 8u, 1101u, 4);
    if (s4.core) bs_core_get_stats(s4.core, &st4);
    core_test_destroy(&s4);
    if (!ok4 || st4.pso_archive_shards_loaded != 1u || st4.pso_archive_shards_retired != 0u ||
        st4.pso_archive_hits != 8ull || st4.pso_archive_misses != 0ull) {
        fprintf(stderr, "FAIL E2_POST_RETIRE_WARM: loaded=%u retired=%u hits=%llu misses=%llu\n",
                st4.pso_archive_shards_loaded, st4.pso_archive_shards_retired,
                (unsigned long long)st4.pso_archive_hits, (unsigned long long)st4.pso_archive_misses);
        return 1;
    }
    printf("PASS E1_E2_EPOCH_RETIRE_AND_ARCHIVE_STATS (retired=4 -> rebuilt=1 -> warm hits=8 misses=0)\n");

    /* E3: 69 cold compute shaders in multi-wave session consolidate into 1 shard (zero 32-PSO split) */
    char dir3[PATH_MAX], cache3[PATH_MAX];
    if (!make_dir_1(root, "e3cap", dir3, sizeof(dir3)) ||
        snprintf(cache3, sizeof(cache3), "%s/cache.metallib", dir3) >= (int)sizeof(cache3)) return 1;
    core_test_ctx_t b1;
    int okb1 = create_with_cache_epoch(&b1, cache3, 24u) &&
               compile_compute_range(&b1, 0u, 34u, 1201u, 2) &&
               compile_compute_range(&b1, 34u, 34u, 1201u, 2) &&
               compile_compute_range(&b1, 68u, 1u, 1201u, 2);
    core_test_destroy(&b1);
    dir_cache_summary_t sumb;
    if (!okb1 || !inspect_cache_dir(dir3, &sumb) || sumb.file_count != 1 || sumb.valid_count != 1) {
        fprintf(stderr, "FAIL E3_CONSOLIDATED_SHARD: ok=%d files=%d valid=%d (want 1)\n",
                okb1, sumb.file_count, sumb.valid_count);
        return 1;
    }
    core_test_ctx_t b2;
    bs_core_stats_t stb;
    bs_mem_zero(NULL, &stb, sizeof(stb));
    int okb2 = create_with_cache_epoch(&b2, cache3, 24u) && compile_compute_range(&b2, 0u, 69u, 1201u, 2);
    if (b2.core) bs_core_get_stats(b2.core, &stb);
    core_test_destroy(&b2);
    if (!okb2 || stb.pso_archive_shards_loaded != 1u || stb.pso_archive_hits != 69ull || stb.pso_archive_misses != 0ull) {
        fprintf(stderr, "FAIL E3_CONSOLIDATED_WARM: loaded=%u hits=%llu misses=%llu\n",
                stb.pso_archive_shards_loaded, (unsigned long long)stb.pso_archive_hits,
                (unsigned long long)stb.pso_archive_misses);
        return 1;
    }
    printf("PASS E3_CONSOLIDATED_SINGLE_SHARD_69_WARM_HITS (files=1 hits=69 misses=0)\n");
    return 0;
}

/* ---- F1: non-blocking E-core background archive flush during concurrent PSO compilation ---- */
static int check_non_blocking_bg_archive_flush_gpu(const char *root) {
    char dir[PATH_MAX], cache[PATH_MAX];
    if (!make_dir_1(root, "f1bg", dir, sizeof(dir)) ||
        snprintf(cache, sizeof(cache), "%s/cache.metallib", dir) >= (int)sizeof(cache)) return 1;

    core_test_ctx_t s1;
    if (!create_with_cache_epoch(&s1, cache, 30u)) return 1;
    bs_lib_id lid = s1.sv->submit_lib(s1.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                      test_core_pso_cache_air_bytes(),
                                      test_core_pso_cache_air_len());

    /* Wave 1: 260 unique cold compute PSOs exceed CORE_SH_IDLE_FLUSH_MIN_COLD (256) */
    bs_cpso_id w1_ids[260];
    for (uint32_t k = 0u; k < 260u; k++) {
        bs_core_spec_const_t specs[3];
        fill_pso_specs(specs, k, 1301u, 48);
        bs_core_compute_pso_desc_t cp;
        bs_mem_zero(NULL, &cp, sizeof(cp));
        strncpy(cp.cs_entry, "cs_pso_var", sizeof(cp.cs_entry) - 1u);
        w1_ids[k] = s1.sv->submit_cpso(s1.sh, &cp, lid, specs, 3u);
    }
    s1.sv->flush_compiles(s1.sh);
    bs_core_shader_build_stats_t b_pre, b_post;
    bs_mem_zero(NULL, &b_pre, sizeof(b_pre));
    s1.sv->get_build_stats(s1.sh, &b_pre);

    /* Wave 2: immediately submit 16 new cold PSOs while E-core flusher rotates & writes old_gen */
    uint64_t t0 = bs_os_uptime_ns();
    bs_cpso_id w2_ids[16];
    for (uint32_t i = 0u; i < 16u; i++) {
        bs_core_spec_const_t specs[3];
        fill_pso_specs(specs, 260u + i, 1301u, 16);
        bs_core_compute_pso_desc_t cp;
        bs_mem_zero(NULL, &cp, sizeof(cp));
        strncpy(cp.cs_entry, "cs_pso_var", sizeof(cp.cs_entry) - 1u);
        w2_ids[i] = s1.sv->submit_cpso(s1.sh, &cp, lid, specs, 3u);
    }
    s1.sv->flush_compiles(s1.sh);
    double w2_ms = (double)(bs_os_uptime_ns() - t0) / 1e6;
    bs_mem_zero(NULL, &b_post, sizeof(b_post));
    s1.sv->get_build_stats(s1.sh, &b_post);

    int ok_ready = 1;
    for (uint32_t k = 0u; k < 260u && ok_ready; k++) {
        if (s1.sv->cpso_max_threads(s1.sh, w1_ids[k]) == 0u) ok_ready = 0;
    }
    for (uint32_t i = 0u; i < 16u && ok_ready; i++) {
        if (s1.sv->cpso_max_threads(s1.sh, w2_ids[i]) == 0u) ok_ready = 0;
    }
    int flush_triggered = (b_pre.archive_flush_in_flight || b_pre.archive_inc_flushes >= 1u ||
                           b_post.archive_flush_in_flight || b_post.archive_inc_flushes >= 1u) ? 1 : 0;
    int no_hol_stall    = (w2_ms < 120.0) ? 1 : 0;
    core_test_destroy(&s1);

    dir_cache_summary_t sum1, sum2;
    if (!ok_ready || !flush_triggered || !no_hol_stall || !inspect_cache_dir(dir, &sum1) ||
        sum1.file_count < 2 || sum1.valid_count != sum1.file_count) {
        fprintf(stderr, "FAIL F1_BG_ARCHIVE_FLUSH: ready=%d trig=%d no_hol=%d pre=(%u,%u) post=(%u,%u) files=%d valid=%d w2=%.2fms\n",
                ok_ready, flush_triggered, no_hol_stall, b_pre.archive_flush_in_flight, b_pre.archive_inc_flushes,
                b_post.archive_flush_in_flight, b_post.archive_inc_flushes,
                sum1.file_count, sum1.valid_count, w2_ms);
        return 1;
    }

    /* Warm session 2: all 276 PSOs across rotated + shutdown delta shards must hit 276/276 (0 misses) */
    core_test_ctx_t s2;
    if (!create_with_cache_epoch(&s2, cache, 30u)) return 1;
    bs_lib_id lid2 = s2.sv->submit_lib(s2.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_pso_cache_air_bytes(),
                                       test_core_pso_cache_air_len());
    for (uint32_t k = 0u; k < 276u; k++) {
        bs_core_spec_const_t specs[3];
        fill_pso_specs(specs, k, 1301u, (k < 260u) ? 48 : 16);
        bs_core_compute_pso_desc_t cp;
        bs_mem_zero(NULL, &cp, sizeof(cp));
        strncpy(cp.cs_entry, "cs_pso_var", sizeof(cp.cs_entry) - 1u);
        (void)s2.sv->submit_cpso(s2.sh, &cp, lid2, specs, 3u);
    }
    s2.sv->flush_compiles(s2.sh);
    bs_core_stats_t st2;
    bs_mem_zero(NULL, &st2, sizeof(st2));
    if (s2.core) bs_core_get_stats(s2.core, &st2);
    core_test_destroy(&s2);

    if (!inspect_cache_dir(dir, &sum2) || sum2.file_count != sum1.file_count ||
        st2.pso_archive_hits != 276ull || st2.pso_archive_misses != 0ull) {
        fprintf(stderr, "FAIL F1_BG_ARCHIVE_WARM: files=%d(was %d) hits=%llu misses=%llu\n",
                sum2.file_count, sum1.file_count,
                (unsigned long long)st2.pso_archive_hits,
                (unsigned long long)st2.pso_archive_misses);
        return 1;
    }
    printf("PASS F1_NON_BLOCKING_BG_ARCHIVE_FLUSH_GPU (w2_16=%.2fms pre_inflight=%u post_inflight=%u shards=%d warm=276/276)\n",
           w2_ms, b_pre.archive_flush_in_flight, b_post.archive_flush_in_flight, sum1.file_count);
    return 0;
}

static int check_concurrent_fail_isolation_gpu(void) {
    core_test_ctx_t s;
    if (!create_with_cache_epoch(&s, NULL, 30u)) return 1;
    bs_lib_id lid = s.sv->submit_lib(s.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                     test_core_pso_cache_air_bytes(),
                                     test_core_pso_cache_air_len());
    bs_cpso_id good[16];
    bs_cpso_id bad[2];
    for (uint32_t i = 0u; i < 16u; i++) {
        bs_core_spec_const_t specs[3];
        fill_pso_specs(specs, i, 2101u, 16);
        bs_core_compute_pso_desc_t cp;
        bs_mem_zero(NULL, &cp, sizeof(cp));
        strncpy(cp.cs_entry, "cs_pso_var", sizeof(cp.cs_entry) - 1u);
        good[i] = s.sv->submit_cpso(s.sh, &cp, lid, specs, 3u);
    }
    for (uint32_t i = 0u; i < 2u; i++) {
        bs_core_compute_pso_desc_t bad_cp;
        bs_mem_zero(NULL, &bad_cp, sizeof(bad_cp));
        strncpy(bad_cp.cs_entry, "cs_missing_entry_for_isolation", sizeof(bad_cp.cs_entry) - 1u);
        bad[i] = s.sv->submit_cpso(s.sh, &bad_cp, lid, NULL, 0u);
    }
    s.sv->flush_compiles(s.sh);
    bs_core_shader_build_stats_t bstats;
    bs_mem_zero(NULL, &bstats, sizeof(bstats));
    s.sv->get_build_stats(s.sh, &bstats);

    uint32_t good_ok = 0u, bad_ready = 0u;
    for (uint32_t i = 0u; i < 16u; i++) {
        if (BS_CPSO_ID_IS_VALID(good[i]) && s.sv->cpso_max_threads(s.sh, good[i]) > 0u) good_ok++;
    }
    for (uint32_t i = 0u; i < 2u; i++) {
        if (BS_CPSO_ID_IS_VALID(bad[i]) && s.sv->is_cpso_ready(s.sh, bad[i])) bad_ready++;
    }
    core_test_destroy(&s);
    if (good_ok != 16u || bad_ready != 0u || bstats.cpso_compile_failed != 2ull) {
        fprintf(stderr, "FAIL T7_CONCURRENT_FAIL_ISOLATION: good=%u/16 bad_ready=%u failed=%llu\n",
                good_ok, bad_ready, (unsigned long long)bstats.cpso_compile_failed);
        return 1;
    }
    printf("PASS T7_CONCURRENT_FAIL_ISOLATION_GPU (good=16/16 bad_ready=0 failed=2)\n");
    return 0;
}

/* ---- T8: PSO burst (>16) and urgent boost both clear stale gameplay_mode ---- */
static int check_pso_burst_and_boost_clear_gameplay_mode_gpu(void) {
    core_test_ctx_t s;
    if (!create_with_cache(&s, NULL)) return 1;
    bs_lib_id lid = s.sv->submit_lib(s.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                     test_core_pso_cache_air_bytes(),
                                     test_core_pso_cache_air_len());
    s.sv->flush_compiles(s.sh);

    /* Phase 1: enter gameplay_mode via 10 rapid note_present flips at 0 inflight */
    for (int i = 0; i < 10; i++) s.sv->note_present(s.sh);
    bs_core_shader_build_stats_t st0 = { 0 };
    s.sv->get_build_stats(s.sh, &st0);
    if (!st0.gameplay_mode_active) {
        fprintf(stderr, "FAIL T8_GAMEPLAY_DETHROTTLE: expected gameplay_mode=1 after 10 presents\n");
        core_test_destroy(&s);
        return 1;
    }

    /* Phase 2: submit 24 cold CPSOs reusing the already-compiled lib (inflight > 16) */
    for (uint32_t i = 0u; i < 24u; i++) {
        bs_core_spec_const_t specs[3];
        fill_pso_specs(specs, i, 3101u, 24);
        bs_core_compute_pso_desc_t cp;
        bs_mem_zero(NULL, &cp, sizeof(cp));
        strncpy(cp.cs_entry, "cs_pso_var", sizeof(cp.cs_entry) - 1u);
        (void)s.sv->submit_cpso(s.sh, &cp, lid, specs, 3u);
    }
    bs_core_shader_build_stats_t st_burst = { 0 };
    s.sv->get_build_stats(s.sh, &st_burst);
    s.sv->flush_compiles(s.sh);

    /* Phase 3: re-enter gameplay_mode, submit 14 cold CPSOs (<=16), urgent-wait last */
    for (int i = 0; i < 10; i++) s.sv->note_present(s.sh);
    bs_core_shader_build_stats_t st_pre_boost = { 0 };
    s.sv->get_build_stats(s.sh, &st_pre_boost);
    core_test_buf_t out_buf;
    if (!core_test_buf_create(&s, 1024u, NULL, 0u, &out_buf)) {
        core_test_destroy(&s);
        return 1;
    }
    bs_cpso_id last_cid = { 0ull };
    for (uint32_t i = 0u; i < 14u; i++) {
        bs_core_spec_const_t specs[3];
        fill_pso_specs(specs, i, 3201u, 14);
        bs_core_compute_pso_desc_t cp;
        bs_mem_zero(NULL, &cp, sizeof(cp));
        strncpy(cp.cs_entry, "cs_pso_var", sizeof(cp.cs_entry) - 1u);
        last_cid = s.sv->submit_cpso(s.sh, &cp, lid, specs, 3u);
    }
    bs_core_cmd_enc_t *enc = s.cv->enc_primary(s.cmd);
    s.cv->enc_begin(enc);
    core_test_enc_bind_buf(&s, enc, 0u, out_buf.buf_id, 0u);
    core_test_enc_dispatch(&s, enc, last_cid, 1u, 1u, 1u, 32u, 1u, 1u);
    s.cv->enc_end(enc);
    core_test_end_primary(&s, 1ull);
    (void)s.yv->wait_frame(s.sync, 1ull, 10000u);
    bs_core_shader_build_stats_t st_post_boost = { 0 };
    s.sv->get_build_stats(s.sh, &st_post_boost);
    s.sv->flush_compiles(s.sh);
    core_test_destroy(&s);

    if (st_burst.gameplay_mode_active != 0u || !st_pre_boost.gameplay_mode_active ||
        st_post_boost.gameplay_mode_active != 0u) {
        fprintf(stderr, "FAIL T8_GAMEPLAY_DETHROTTLE: burst_gp=%u pre_boost_gp=%u post_boost_gp=%u\n",
                st_burst.gameplay_mode_active, st_pre_boost.gameplay_mode_active,
                st_post_boost.gameplay_mode_active);
        return 1;
    }
    printf("PASS T8_PSO_BURST_AND_BOOST_CLEAR_GAMEPLAY_MODE_GPU (burst_gp=0 post_boost_gp=0)\n");
    return 0;
}

/* ---- T9: orphaned failed-lib CPSO fails fast without 60s hang + stat_total counts CPSOs ---- */
static int check_failed_lib_orphan_wait_fast_fail_gpu(void) {
    core_test_ctx_t s;
    if (!create_with_cache(&s, NULL)) return 1;
    uint8_t bad_air[32];
    (void)bs_mem_fill(NULL, bad_air, 0xFFu, sizeof(bad_air));
    bad_air[0] = 'M'; bad_air[1] = 'T'; bad_air[2] = 'L'; bad_air[3] = 'B';
    bs_lib_id flib = s.sv->submit_lib(s.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                      bad_air, (uint32_t)sizeof(bad_air));
    s.sv->flush_compiles(s.sh);
    bs_core_compute_pso_desc_t cp;
    (void)bs_mem_zero(NULL, &cp, sizeof(cp));
    snprintf(cp.cs_entry, sizeof(cp.cs_entry), "cs_missing");
    bs_cpso_id cid = s.sv->submit_cpso(s.sh, &cp, flib, NULL, 0u);

    uint64_t t0 = bs_os_uptime_ns();
    bs_core_cmd_enc_t *enc = s.cv->enc_primary(s.cmd);
    s.cv->enc_begin(enc);
    core_test_enc_dispatch(&s, enc, cid, 1u, 1u, 1u, 1u, 1u, 1u);
    s.cv->enc_end(enc);
    uint64_t dt_ms = (bs_os_uptime_ns() - t0) / 1000000ull;

    bs_lib_id good_lib = s.sv->submit_lib(s.sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                          test_core_pso_cache_air_bytes(),
                                          test_core_pso_cache_air_len());
    bs_core_spec_const_t specs[3];
    fill_pso_specs(specs, 0u, 9001u, 1);
    (void)bs_mem_zero(NULL, &cp, sizeof(cp));
    snprintf(cp.cs_entry, sizeof(cp.cs_entry), "cs_pso_var");
    bs_cpso_id good_cid = s.sv->submit_cpso(s.sh, &cp, good_lib, specs, 3u);
    s.sv->flush_compiles(s.sh);
    bs_core_shader_build_stats_t st = { 0 };
    s.sv->get_build_stats(s.sh, &st);
    int good_ready = s.sv->is_cpso_ready(s.sh, good_cid);
    core_test_destroy(&s);

    if (dt_ms >= 500ull || !good_ready || st.jobs_total < 1u) {
        fprintf(stderr, "FAIL T9_ORPHAN_FAST_FAIL: dt_ms=%llu good_ready=%d jobs_total=%u\n",
                (unsigned long long)dt_ms, good_ready, st.jobs_total);
        return 1;
    }
    printf("PASS T9_ORPHAN_FAST_FAIL_AND_CPSO_STAT_TOTAL (dt=%llums jobs_total=%u)\n",
           (unsigned long long)dt_ms, st.jobs_total);
    return 0;
}

int main(int argc, char **argv) {
    char exe[PATH_MAX], root[PATH_MAX];
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 1 || snprintf(exe, sizeof(exe), "%s", argv[0]) >= (int)sizeof(exe) || !realpath(dirname(exe), root)) {
        fprintf(stderr, "FAIL: cannot resolve test binary directory\n");
        return 1;
    }
    int fails = 0;
    fails += run_path_case(root, "c0_kept",     0, 0);
    fails += run_path_case(root, "c1_scribble", 1, 0);
    fails += run_path_case(root, "c2_overlong", 0, 1);
    fails += check_archive_reload_and_corrupt(root);
    fails += check_single_shard_and_waves(root);
    fails += check_warm_delta_no_recapture(root);
    fails += check_shard_saturation_persists(root);
    fails += check_compute_bypasses_gameplay_throttle();
    fails += check_archive_key_write_mask_gpu(root);
    fails += check_compile_cache_public_gpu(root);
    fails += check_epoch_retire_and_stats_gpu(root);
    fails += check_non_blocking_bg_archive_flush_gpu(root);
    fails += check_concurrent_fail_isolation_gpu();
    fails += check_pso_burst_and_boost_clear_gameplay_mode_gpu();
    fails += check_failed_lib_orphan_wait_fast_fail_gpu();
    if (fails) {
        fprintf(stderr, "=== test_bs_core_pso_cache_gpu: %d FAILED ===\n", fails);
        return 1;
    }
    printf("=== test_bs_core_pso_cache_gpu (pure C23): ALL PASSED ===\n");
    return 0;
}
