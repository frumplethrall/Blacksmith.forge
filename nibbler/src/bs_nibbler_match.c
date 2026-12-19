/*
 * Blacksmith/nibbler/src/bs_nibbler_match.c
 * Layer 0 Pure-C23 Loop-Free Bit-Pack Matchers (32x4-bit & 32x2-bit).
 *
 * ZERO Metal/ObjC/AppKit/Vulkan/Forge dependencies; ZERO mutable globals.
 */
#include "bs_nibbler.h"

static uint32_t nibble_collapse_mask64(uint64_t diff) {
    uint64_t nz = diff | (diff >> 1) | (diff >> 2) | (diff >> 3);
    nz &= 0x1111111111111111ull;
    uint32_t out = 0u;
    for (uint32_t i = 0u; i < 16u; i++) {
        if ((nz >> (i * 4u)) & 1ull) out |= (1u << i);
    }
    return out;
}

void bs_nibble128_reset(bs_nibble128_t *n) {
    if (!n) return;
    n->val[0]  = 0ull; n->val[1]  = 0ull;
    n->mask[0] = 0ull; n->mask[1] = 0ull;
}

void bs_nibble128_set(bs_nibble128_t *n, uint32_t slot, uint8_t kind) {
    if (!n || slot >= BS_NIBBLE128_MAX_SLOTS) return;
    uint32_t w   = slot >> 4;
    uint32_t sh  = (slot & 15u) * 4u;
    uint64_t clr = ~(0xFull << sh);
    uint8_t  k   = kind & 0xFu;
    n->val[w]  = (n->val[w]  & clr) | ((uint64_t)k << sh);
    n->mask[w] = (n->mask[w] & clr) | ((k != 0u) ? (0xFull << sh) : 0ull);
}

uint8_t bs_nibble128_get(const bs_nibble128_t *n, uint32_t slot) {
    if (!n || slot >= BS_NIBBLE128_MAX_SLOTS) return 0u;
    uint32_t w  = slot >> 4;
    uint32_t sh = (slot & 15u) * 4u;
    return (uint8_t)((n->val[w] >> sh) & 0xFull);
}

uint32_t bs_nibble128_mismatch_mask(const bs_nibble128_t *bound, const bs_nibble128_t *req) {
    if (!bound || !req) return 0u;
    uint64_t d0 = (bound->val[0] ^ req->val[0]) & req->mask[0] & bound->mask[0];
    uint64_t d1 = (bound->val[1] ^ req->val[1]) & req->mask[1] & bound->mask[1];
    if ((d0 | d1) == 0ull) return 0u;
    return nibble_collapse_mask64(d0) | (nibble_collapse_mask64(d1) << 16);
}

uint32_t bs_nibble128_unbound_mask(const bs_nibble128_t *bound, const bs_nibble128_t *req) {
    if (!bound || !req) return 0u;
    uint64_t u0 = req->mask[0] & ~bound->mask[0];
    uint64_t u1 = req->mask[1] & ~bound->mask[1];
    if ((u0 | u1) == 0ull) return 0u;
    return nibble_collapse_mask64(u0) | (nibble_collapse_mask64(u1) << 16);
}

void bs_nibble2b64_reset(bs_nibble2b64_t *n) {
    if (!n) return;
    n->val  = 0ull;
    n->mask = 0ull;
}

void bs_nibble2b64_set(bs_nibble2b64_t *n, uint32_t slot, uint8_t kind) {
    if (!n || slot >= BS_NIBBLE128_MAX_SLOTS) return;
    uint32_t sh  = slot * 2u;
    uint64_t clr = ~(3ull << sh);
    uint8_t  k   = kind & 3u;
    n->val  = (n->val  & clr) | ((uint64_t)k << sh);
    n->mask = (n->mask & clr) | ((k != 0u) ? (3ull << sh) : 0ull);
}

uint8_t bs_nibble2b64_get(const bs_nibble2b64_t *n, uint32_t slot) {
    if (!n || slot >= BS_NIBBLE128_MAX_SLOTS) return 0u;
    return (uint8_t)((n->val >> (slot * 2u)) & 3ull);
}

uint32_t bs_nibble2b64_mismatch_mask(const bs_nibble2b64_t *bound, const bs_nibble2b64_t *req) {
    if (!bound || !req) return 0u;
    uint64_t d = (bound->val ^ req->val) & req->mask & bound->mask;
    if (d == 0ull) return 0u;
    uint64_t nz  = (d | (d >> 1)) & 0x5555555555555555ull;
    uint32_t out = 0u;
    for (uint32_t i = 0u; i < BS_NIBBLE128_MAX_SLOTS; i++) {
        if ((nz >> (i * 2u)) & 1ull) out |= (1u << i);
    }
    return out;
}
