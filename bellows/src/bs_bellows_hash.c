/*
 * Blacksmith/bellows/src/bs_bellows_hash.c
 * Bellows pure-C23 hashing & cryptographic digest engine.
 *
 * ZERO mutable globals (Rule 6), ZERO raw memory/heap primitives (Gate A21),
 * ZERO Metal/ObjC/Core/Nibbler deps; ARMv8.1+ hardware CRC-32 acceleration
 * (IEEE 802.3 0xEDB88320) and chunk-safe CommonCrypto SHA-256.
 */
#include "bs_bellows_hash.h"

#include <CommonCrypto/CommonDigest.h>
#ifdef __ARM_FEATURE_CRC32
#include <arm_acle.h>
#endif

static constexpr uint32_t kFnv32Prime = 16777619u;
static constexpr uint64_t kFnv64Prime = 1099511628211ull;
static constexpr uint64_t kGolden64   = 0x9e3779b97f4a7c15ull;

static uint64_t hash_load_le64(const uint8_t *p) {
    return (uint64_t)p[0] |
           ((uint64_t)p[1] << 8) |
           ((uint64_t)p[2] << 16) |
           ((uint64_t)p[3] << 24) |
           ((uint64_t)p[4] << 32) |
           ((uint64_t)p[5] << 40) |
           ((uint64_t)p[6] << 48) |
           ((uint64_t)p[7] << 56);
}

#ifdef __ARM_FEATURE_CRC32
static uint32_t hash_load_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint16_t hash_load_le16(const uint8_t *p) {
    return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}
#endif

uint32_t bs_hash_fnv32_bytes(uint32_t seed, const void *data, size_t len) {
    uint32_t h = seed;
    const uint8_t *p = (const uint8_t *)data;
    if (!p) return h;
    for (size_t i = 0u; i < len; i++) {
        h ^= (uint32_t)p[i];
        h *= kFnv32Prime;
    }
    return h;
}

uint64_t bs_hash_fnv64_bytes(uint64_t seed, const void *data, size_t len) {
    uint64_t h = seed;
    const uint8_t *p = (const uint8_t *)data;
    if (!p) return h;
    for (size_t i = 0u; i < len; i++) {
        h ^= (uint64_t)p[i];
        h *= kFnv64Prime;
    }
    return h;
}

uint64_t bs_hash_fnv64_u64(uint64_t seed, uint64_t v) {
    return (seed ^ v) * kFnv64Prime;
}

uint64_t bs_hash_fnv64_u32s(uint64_t seed, const uint32_t *words, size_t count) {
    uint64_t h = seed;
    if (!words) return h;
    for (size_t i = 0u; i < count; i++) {
        h = (h ^ (uint64_t)words[i]) * kFnv64Prime;
    }
    return h;
}

uint64_t bs_hash_fnv64_cstr(uint64_t seed, const char *s, size_t max_len) {
    size_t n = 0u;
    if (s) {
        while (n < max_len && s[n] != '\0') n++;
    }
    seed = bs_hash_fnv64_bytes(seed, s, n);
    return bs_hash_fnv64_u64(seed, (uint64_t)n);
}

void bs_hash128_u64(uint64_t *lo, uint64_t *hi, uint64_t v) {
    if (!lo || !hi) return;
    uint64_t a = (*lo ^ v) * kFnv64Prime;
    uint64_t b = (*hi ^ (v + kGolden64)) * kFnv64Prime;
    b ^= (a >> 29);
    *lo = a;
    *hi = b;
}

void bs_hash128_bytes(uint64_t *lo, uint64_t *hi, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    if (!lo || !hi || !p || len == 0u) return;
    size_t i = 0u;
    while (i + 8u <= len) {
        bs_hash128_u64(lo, hi, hash_load_le64(p + i));
        i += 8u;
    }
    if (i < len) {
        size_t rem = len - i;
        uint64_t tail = 0ull;
        for (size_t k = 0u; k < rem; k++) {
            tail |= ((uint64_t)p[i + k]) << (k * 8u);
        }
        bs_hash128_u64(lo, hi, tail ^ ((uint64_t)rem << 56));
    }
}

uint64_t bs_hash_mix64(uint64_t x) {
    x += kGolden64;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

uint64_t bs_hash_combine64(uint64_t lo, uint64_t hi) {
    return lo ^ (hi * kGolden64);
}

uint64_t bs_hash_fast64(const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    if (!p || len == 0u) return bs_hash_mix64(0ull);
#ifdef __ARM_FEATURE_CRC32
    uint32_t a = 0xFFFFFFFFu ^ (uint32_t)len;
    uint32_t b = 0x9e3779b9u ^ (uint32_t)(len >> 32);
    size_t i = 0u;
    while (i + 8u <= len) {
        uint64_t w = hash_load_le64(p + i);
        a = __crc32d(a, w);
        b = __crc32cd(b, w ^ kGolden64);
        i += 8u;
    }
    if (i + 4u <= len) {
        uint32_t w = hash_load_le32(p + i);
        a = __crc32w(a, w);
        b = __crc32cw(b, w ^ 0x9e3779b9u);
        i += 4u;
    }
    if (i + 2u <= len) {
        uint16_t w = hash_load_le16(p + i);
        a = __crc32h(a, w);
        b = __crc32ch(b, (uint16_t)(w ^ 0x79b9u));
        i += 2u;
    }
    if (i < len) {
        uint8_t w = p[i];
        a = __crc32b(a, w);
        b = __crc32cb(b, (uint8_t)(w ^ 0xb9u));
    }
    return bs_hash_mix64(((uint64_t)a << 32) | (uint64_t)b);
#else
    uint64_t lo = BS_HASH_FNV64_SEED, hi = kGolden64 ^ (uint64_t)len;
    bs_hash128_bytes(&lo, &hi, p, len);
    return bs_hash_mix64(bs_hash_combine64(lo, hi));
#endif
}

uint32_t bs_hash_crc32_bytes(uint32_t seed, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    if (!p || len == 0u) return seed;
    uint32_t crc = ~seed;
#ifdef __ARM_FEATURE_CRC32
    size_t i = 0u;
    while (i + 8u <= len) {
        crc = __crc32d(crc, hash_load_le64(p + i));
        i += 8u;
    }
    if (i + 4u <= len) {
        crc = __crc32w(crc, hash_load_le32(p + i));
        i += 4u;
    }
    if (i + 2u <= len) {
        crc = __crc32h(crc, hash_load_le16(p + i));
        i += 2u;
    }
    if (i < len) {
        crc = __crc32b(crc, p[i]);
    }
#else
    for (size_t i = 0u; i < len; i++) {
        crc ^= (uint32_t)p[i];
        for (uint32_t b = 0u; b < 8u; b++) {
            crc = (crc >> 1u) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
#endif
    return ~crc;
}

_Static_assert(sizeof(CC_SHA256_CTX) <= sizeof(bs_sha256_ctx_t), "bs_sha256_ctx_t too small");
_Static_assert(_Alignof(CC_SHA256_CTX) <= _Alignof(bs_sha256_ctx_t), "bs_sha256_ctx_t alignment");

void bs_hash_sha256_init(bs_sha256_ctx_t *ctx) {
    if (!ctx) return;
    CC_SHA256_Init((CC_SHA256_CTX *)(void *)ctx->opaque);
}

void bs_hash_sha256_update(bs_sha256_ctx_t *ctx, const void *data, size_t len) {
    if (!ctx || !data || len == 0u) return;
    const uint8_t *p = (const uint8_t *)data;
    while (len > 0u) {
        CC_LONG chunk = (len > 0x40000000u) ? 0x40000000u : (CC_LONG)len;
        CC_SHA256_Update((CC_SHA256_CTX *)(void *)ctx->opaque, p, chunk);
        p   += chunk;
        len -= (size_t)chunk;
    }
}

void bs_hash_sha256_final(bs_sha256_ctx_t *ctx, uint8_t out[BS_HASH_SHA256_LEN]) {
    if (!ctx || !out) return;
    CC_SHA256_Final(out, (CC_SHA256_CTX *)(void *)ctx->opaque);
}

void bs_hash_sha256(const void *data, size_t len, uint8_t out[BS_HASH_SHA256_LEN]) {
    if (!out) return;
    bs_sha256_ctx_t ctx;
    bs_hash_sha256_init(&ctx);
    bs_hash_sha256_update(&ctx, data, len);
    bs_hash_sha256_final(&ctx, out);
}

uint64_t bs_hash_sha256_u64(const uint8_t digest[BS_HASH_SHA256_LEN]) {
    if (!digest) return 1ull;
    uint64_t h0 = hash_load_le64(digest);
    uint64_t h1 = hash_load_le64(digest + 8u);
    uint64_t h  = bs_hash_combine64(h0, h1);
    return h ? h : 1ull;
}
