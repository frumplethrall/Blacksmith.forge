/*
 * Blacksmith/core/tests/test_bs_hash.c
 * Strict unit, standard-vector, streaming-equivalence, and throughput tests
 * for Layer-0 bs_hash (core/include_leaf/bs_bellows_hash.h + core/src/bs_bellows_hash.c).
 */
#include "bs_bellows_hash.h"

#include <stdint.h>
#include <stdio.h>
#include <time.h>

static uint32_t ref_crc32_sw(const uint8_t *p, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0u; i < len; i++) {
        crc ^= (uint32_t)p[i];
        for (uint32_t b = 0u; b < 8u; b++) {
            crc = (crc >> 1u) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

static int eq_bytes(const uint8_t *a, const uint8_t *b, size_t n) {
    for (size_t i = 0u; i < n; i++) {
        if (a[i] != b[i]) return 0;
    }
    return 1;
}

static int test_t1_fnv_vectors(void) {
    int fails = 0;

    /* Official IETF FNV-1a 32-bit vectors */
    if (bs_hash_fnv32_bytes(BS_HASH_FNV32_SEED, "", 0u) != 0x811c9dc5u) fails++;
    if (bs_hash_fnv32_bytes(BS_HASH_FNV32_SEED, "a", 1u) != 0xe40c292cu) fails++;
    if (bs_hash_fnv32_bytes(BS_HASH_FNV32_SEED, "foobar", 6u) != 0xbf9cf968u) fails++;
    /* Streaming split equivalence */
    uint32_t f32_split = bs_hash_fnv32_bytes(BS_HASH_FNV32_SEED, "foo", 3u);
    f32_split = bs_hash_fnv32_bytes(f32_split, "bar", 3u);
    if (f32_split != 0xbf9cf968u) fails++;
    /* NULL safety */
    if (bs_hash_fnv32_bytes(BS_HASH_FNV32_SEED, NULL, 16u) != BS_HASH_FNV32_SEED) fails++;

    /* Official IETF FNV-1a 64-bit vectors */
    if (bs_hash_fnv64_bytes(BS_HASH_FNV64_SEED, "", 0u) != 0xcbf29ce484222325ull) fails++;
    if (bs_hash_fnv64_bytes(BS_HASH_FNV64_SEED, "a", 1u) != 0xaf63dc4c8601ec8cull) fails++;
    if (bs_hash_fnv64_bytes(BS_HASH_FNV64_SEED, "foobar", 6u) != 0x85944171f73967e8ull) fails++;
    uint64_t f64_split = bs_hash_fnv64_bytes(BS_HASH_FNV64_SEED, "foo", 3u);
    f64_split = bs_hash_fnv64_bytes(f64_split, "bar", 3u);
    if (f64_split != 0x85944171f73967e8ull) fails++;
    if (bs_hash_fnv64_bytes(BS_HASH_FNV64_SEED, NULL, 16u) != BS_HASH_FNV64_SEED) fails++;

    /* u64, u32s, cstr helpers */
    const uint32_t words[3] = { 1u, 2u, 3u };
    uint64_t hw = bs_hash_fnv64_u32s(BS_HASH_FNV64_SEED, words, 3u);
    uint64_t hr = bs_hash_fnv64_u64(bs_hash_fnv64_u64(bs_hash_fnv64_u64(BS_HASH_FNV64_SEED, 1u), 2u), 3u);
    if (hw != hr) fails++;
    if (bs_hash_fnv64_u32s(BS_HASH_FNV64_SEED, NULL, 3u) != BS_HASH_FNV64_SEED) fails++;

    uint64_t hc1 = bs_hash_fnv64_cstr(BS_HASH_FNV64_SEED, "main_vs", 4u);
    uint64_t hc2 = bs_hash_fnv64_u64(bs_hash_fnv64_bytes(BS_HASH_FNV64_SEED, "main", 4u), 4u);
    if (hc1 != hc2) fails++;
    if (bs_hash_fnv64_cstr(BS_HASH_FNV64_SEED, NULL, 32u) !=
        bs_hash_fnv64_u64(BS_HASH_FNV64_SEED, 0u)) fails++;

    printf("  [%s] T1_FNV32_AND_FNV64_VECTORS (fails=%d)\n", fails ? "FAIL" : "PASS", fails);
    return fails;
}

static int test_t2_hash128_and_mix64(void) {
    int fails = 0;

    /* NULL safety */
    uint64_t lo = BS_HASH_FNV64_SEED, hi = 0x9e3779b97f4a7c15ull;
    bs_hash128_u64(NULL, &hi, 42ull);
    bs_hash128_bytes(&lo, &hi, NULL, 16u);
    if (lo != BS_HASH_FNV64_SEED || hi != 0x9e3779b97f4a7c15ull) fails++;

    /* Unaligned + all tail lengths 1..31 must be deterministic and distinct */
    uint8_t buf[64];
    for (size_t i = 0u; i < sizeof(buf); i++) buf[i] = (uint8_t)(i * 37u + 11u);
    uint64_t prev_lo = 0ull, prev_hi = 0ull;
    for (size_t len = 1u; len <= 31u; len++) {
        uint64_t a_lo = BS_HASH_FNV64_SEED, a_hi = 0x517cc1b727220a95ull;
        uint64_t b_lo = BS_HASH_FNV64_SEED, b_hi = 0x517cc1b727220a95ull;
        bs_hash128_bytes(&a_lo, &a_hi, buf, len);
        /* Same content at an unaligned offset (+3) must produce identical hash */
        uint8_t shifted[64];
        for (size_t k = 0u; k < len; k++) shifted[k + 3u] = buf[k];
        bs_hash128_bytes(&b_lo, &b_hi, shifted + 3u, len);
        if (a_lo != b_lo || a_hi != b_hi) fails++;
        if (a_lo == prev_lo && a_hi == prev_hi) fails++;
        prev_lo = a_lo;
        prev_hi = a_hi;
    }

    /* SplitMix64 avalanche and combine64 exact formula */
    uint64_t m0 = bs_hash_mix64(0ull);
    uint64_t m1 = bs_hash_mix64(1ull);
    uint64_t m2 = bs_hash_mix64(2ull);
    if (m0 == 0ull || m0 == m1 || m1 == m2 || m0 == m2) fails++;
    uint64_t comb = bs_hash_combine64(0x123456789abcdef0ull, 0x0fedcba987654321ull);
    if (comb != (0x123456789abcdef0ull ^ (0x0fedcba987654321ull * 0x9e3779b97f4a7c15ull))) fails++;

    /* bs_hash_fast64: unaligned equivalence + single-bit sensitivity across lengths 1..31 */
    for (size_t len = 1u; len <= 31u; len++) {
        uint8_t shifted[64];
        for (size_t k = 0u; k < len; k++) shifted[k + 5u] = buf[k];
        uint64_t fa = bs_hash_fast64(buf, len);
        uint64_t fb = bs_hash_fast64(shifted + 5u, len);
        if (fa != fb || fa == 0ull) fails++;
        shifted[5u + (len - 1u)] ^= 0x01u;
        if (bs_hash_fast64(shifted + 5u, len) == fa) fails++;
    }
    if (bs_hash_fast64(NULL, 16u) != bs_hash_fast64("", 0u)) fails++;

    printf("  [%s] T2_HASH128_AND_MIX64 (fails=%d)\n", fails ? "FAIL" : "PASS", fails);
    return fails;
}

static int test_t3_crc32_ieee(void) {
    int fails = 0;

    /* Standard IEEE 802.3 CRC-32 check value ("123456789" -> 0xCBF43926) */
    uint32_t check = bs_hash_crc32_bytes(BS_HASH_CRC32_SEED, "123456789", 9u);
    if (check != 0xCBF43926u) fails++;
    if (bs_hash_crc32_bytes(BS_HASH_CRC32_SEED, "", 0u) != 0u) fails++;
    if (bs_hash_crc32_bytes(BS_HASH_CRC32_SEED, NULL, 10u) != 0u) fails++;

    /* Streaming equivalence */
    uint32_t s1 = bs_hash_crc32_bytes(BS_HASH_CRC32_SEED, "1234", 4u);
    uint32_t s2 = bs_hash_crc32_bytes(s1, "56789", 5u);
    if (s2 != 0xCBF43926u) fails++;

    /* Bit-exact match against software 0xEDB88320 across lengths 0..127 and alignments 0..7 */
    uint8_t buf[140];
    for (size_t i = 0u; i < sizeof(buf); i++) buf[i] = (uint8_t)((i * 131u) ^ 0x5Au);
    for (size_t off = 0u; off < 8u; off++) {
        for (size_t len = 0u; len < 128u; len++) {
            uint32_t hw = bs_hash_crc32_bytes(BS_HASH_CRC32_SEED, buf + off, len);
            uint32_t sw = ref_crc32_sw(buf + off, len);
            if (hw != sw) {
                fails++;
                break;
            }
        }
    }

    printf("  [%s] T3_CRC32_IEEE_VECTORS_AND_HW (check=0x%08X, fails=%d)\n",
           fails ? "FAIL" : "PASS", check, fails);
    return fails;
}

static int test_t4_sha256_nist(void) {
    int fails = 0;

    static const uint8_t kShaEmpty[32] = {
        0xe3,0xb0,0xc4,0x42,0x98,0xfc,0x1c,0x14,0x9a,0xfb,0xf4,0xc8,0x99,0x6f,0xb9,0x24,
        0x27,0xae,0x41,0xe4,0x64,0x9b,0x93,0x4c,0xa4,0x95,0x99,0x1b,0x78,0x52,0xb8,0x55
    };
    static const uint8_t kShaAbc[32] = {
        0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
        0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad
    };

    uint8_t out[BS_HASH_SHA256_LEN];
    bs_hash_sha256(NULL, 0u, out);
    if (!eq_bytes(out, kShaEmpty, BS_HASH_SHA256_LEN)) fails++;

    bs_hash_sha256("abc", 3u, out);
    if (!eq_bytes(out, kShaAbc, BS_HASH_SHA256_LEN)) fails++;

    /* Non-zero 64-bit fold + NULL safety */
    uint64_t f_abc = bs_hash_sha256_u64(out);
    if (f_abc == 0ull) fails++;
    uint8_t zeros[BS_HASH_SHA256_LEN] = { 0 };
    if (bs_hash_sha256_u64(zeros) != 1ull) fails++;
    if (bs_hash_sha256_u64(NULL) != 1ull) fails++;
    bs_hash_sha256("abc", 3u, NULL); /* must not crash */

    printf("  [%s] T4_SHA256_NIST_VECTORS (fails=%d)\n", fails ? "FAIL" : "PASS", fails);
    return fails;
}

static int test_t5_throughput_sanity(void) {
    static uint8_t kBuf[65536];
    for (size_t i = 0u; i < sizeof(kBuf); i++) kBuf[i] = (uint8_t)(i * 73u + 19u);

    const uint32_t kIters = 256u;
    const double total_mb = (double)((size_t)kIters * sizeof(kBuf)) / (1024.0 * 1024.0);

    uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    uint32_t crc = BS_HASH_CRC32_SEED;
    for (uint32_t i = 0u; i < kIters; i++) crc = bs_hash_crc32_bytes(crc, kBuf, sizeof(kBuf));
    uint64_t t1 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);

    uint64_t lo = BS_HASH_FNV64_SEED, hi = 0x517cc1b727220a95ull;
    for (uint32_t i = 0u; i < kIters; i++) bs_hash128_bytes(&lo, &hi, kBuf, sizeof(kBuf));
    uint64_t t2 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);

    uint8_t sha[BS_HASH_SHA256_LEN];
    for (uint32_t i = 0u; i < 64u; i++) bs_hash_sha256(kBuf, sizeof(kBuf), sha);
    uint64_t t3 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);

    uint64_t fh = 0ull;
    for (uint32_t i = 0u; i < kIters; i++) fh ^= bs_hash_fast64(kBuf, sizeof(kBuf));
    uint64_t t4 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);

    double crc_gbs  = (total_mb / 1024.0) / ((double)(t1 - t0) * 1e-9);
    double h128_gbs = (total_mb / 1024.0) / ((double)(t2 - t1) * 1e-9);
    double sha_gbs  = ((double)(64u * sizeof(kBuf)) / (1024.0 * 1024.0 * 1024.0)) /
                      ((double)(t3 - t2) * 1e-9);
    double fast_gbs = (total_mb / 1024.0) / ((double)(t4 - t3) * 1e-9);
    printf("  [PASS] T5_THROUGHPUT_SANITY (crc32=%.2f GB/s [0x%08X], fast64=%.2f GB/s [0x%llX], h128=%.2f GB/s [0x%llX], sha256=%.2f GB/s [0x%02X])\n",
           crc_gbs, crc, fast_gbs, (unsigned long long)fh, h128_gbs, (unsigned long long)(lo ^ hi), sha_gbs, (unsigned)sha[0]);
    return 0;
}

int main(void) {
    printf("=== test_bs_hash ===\n");
    int fails = 0;
    fails += test_t1_fnv_vectors();
    fails += test_t2_hash128_and_mix64();
    fails += test_t3_crc32_ieee();
    fails += test_t4_sha256_nist();
    fails += test_t5_throughput_sanity();
    printf("BS_HASH_SUMMARY: fails=%d\n", fails);
    return fails ? 1 : 0;
}
