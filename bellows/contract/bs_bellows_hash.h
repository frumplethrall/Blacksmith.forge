/*
 * Blacksmith/bellows/contract/bs_bellows_hash.h
 * Sealed pure-C23 single-source-of-truth hashing & cryptographic digest primitives
 * for all Blacksmith C4 boxes.
 *
 * Pure C23 public API: ZERO Objective-C, ZERO CommonCrypto/OS headers,
 * ZERO static inline, ZERO mutable globals, ZERO raw memory/heap calls.
 */
#ifndef BS_BELLOWS_HASH_H
#define BS_BELLOWS_HASH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_HASH_FNV32_SEED  2166136261u
#define BS_HASH_FNV64_SEED  14695981039346656037ull
#define BS_HASH_CRC32_SEED  0u
#define BS_HASH_SHA256_LEN  32u

/* 32-bit FNV-1a streaming hash (pass BS_HASH_FNV32_SEED on first chunk). */
uint32_t bs_hash_fnv32_bytes(uint32_t seed, const void *data, size_t len);

/* 64-bit FNV-1a streaming hash (pass BS_HASH_FNV64_SEED on first chunk). */
uint64_t bs_hash_fnv64_bytes(uint64_t seed, const void *data, size_t len);
uint64_t bs_hash_fnv64_u64(uint64_t seed, uint64_t v);
uint64_t bs_hash_fnv64_u32s(uint64_t seed, const uint32_t *words, size_t count);
uint64_t bs_hash_fnv64_cstr(uint64_t seed, const char *s, size_t max_len);

/* 128-bit dual-lane FNV-1a streaming hash (lo/hi cache keys; 8-byte word stride). */
void bs_hash128_u64(uint64_t *lo, uint64_t *hi, uint64_t v);
void bs_hash128_bytes(uint64_t *lo, uint64_t *hi, const void *data, size_t len);

/* 64-bit SplitMix64 avalanche mixer, golden-ratio pair combiner, and
 * ARM64 hardware-accelerated fast in-memory 64-bit hash (NOT for disk persistence). */
uint64_t bs_hash_mix64(uint64_t x);
uint64_t bs_hash_combine64(uint64_t lo, uint64_t hi);
uint64_t bs_hash_fast64(const void *data, size_t len);

/* IEEE 802.3 CRC-32 (poly 0xEDB88320, ARM64 hardware-accelerated; seed = BS_HASH_CRC32_SEED). */
uint32_t bs_hash_crc32_bytes(uint32_t seed, const void *data, size_t len);

/* Opaque-sized stack-allocatable streaming SHA-256 context (zero OS headers). */
typedef struct bs_sha256_ctx {
    uint64_t opaque[16];
} bs_sha256_ctx_t;

/* SHA-256 cryptographic digest (one-shot and streaming, chunk-safe > 4 GiB) and 64-bit fold. */
void     bs_hash_sha256_init(bs_sha256_ctx_t *ctx);
void     bs_hash_sha256_update(bs_sha256_ctx_t *ctx, const void *data, size_t len);
void     bs_hash_sha256_final(bs_sha256_ctx_t *ctx, uint8_t out[BS_HASH_SHA256_LEN]);
void     bs_hash_sha256(const void *data, size_t len, uint8_t out[BS_HASH_SHA256_LEN]);
uint64_t bs_hash_sha256_u64(const uint8_t digest[BS_HASH_SHA256_LEN]);

#ifdef __cplusplus
}
#endif

#endif /* BS_BELLOWS_HASH_H */
