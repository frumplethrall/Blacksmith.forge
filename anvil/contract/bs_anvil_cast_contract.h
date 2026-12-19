/*
 * Blacksmith/anvil/contract/bs_anvil_cast_contract.h
 * Pure-C23 Anvil Cast Contract (Rev 25 Kind 11).
 *
 * The sole GPU/timeline interface handed to Casts (casts/). Casts declare
 * textures and streaming buffers through this table; Anvil allocates and owns
 * them through core_memory_contract and orders every Cast copy on the GPU
 * timeline — Casts NEVER include core/ headers or call Core directly.
 *
 * ZERO Metal, Objective-C, Swift, C++, Core, Forge, or guest-API headers.
 */
#ifndef BS_ANVIL_CAST_CONTRACT_H
#define BS_ANVIL_CAST_CONTRACT_H

#include "bs_abi_handles.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_ANVIL_CAST_CONTRACT_ABI_V1  1u

#define BS_ANVIL_CAST_TEX_SHADER_READ  (1u << 0)
#define BS_ANVIL_CAST_TEX_RENDER_TGT   (1u << 1)
#define BS_ANVIL_CAST_TEX_SHADER_WRITE (1u << 2)
#define BS_ANVIL_CAST_TEX_FORMAT_VIEW  (1u << 4)

#define BS_ANVIL_CAST_COPY_TEX_TO_BUF  1u
#define BS_ANVIL_CAST_COPY_BUF_TO_TEX  2u

struct bs_anvil;
struct bs_core_cmd_enc;

typedef struct bs_anvil_cast_tex_desc {
    uint32_t width;
    uint32_t height;
    uint32_t depth;        /* >= 1 (3D depth when is_3d != 0) */
    uint32_t array_layers; /* >= 1 (2D array layers when is_3d == 0) */
    uint32_t mip_levels;   /* >= 1 */
    uint32_t pixel_format; /* MTLPixelFormat value */
    uint32_t usage_flags;  /* BS_ANVIL_CAST_TEX_* bitmask */
    uint32_t is_3d;        /* 1 = 3D texture, 0 = 2D / 2DArray */
} bs_anvil_cast_tex_desc_t;

typedef struct bs_anvil_cast_copy {
    uint32_t  copy_kind; /* BS_ANVIL_CAST_COPY_TEX_TO_BUF or BS_ANVIL_CAST_COPY_BUF_TO_TEX */
    uint32_t  src_offset;
    uint32_t  dst_offset;
    uint32_t  byte_size;
    uint32_t  width;
    uint32_t  height;
    uint32_t  bytes_per_row;
    uint32_t  mip;
    uint32_t  slice;
    bs_tex_id src_tex;
    bs_tex_id dst_tex;
    bs_buf_id src_buf;
    bs_buf_id dst_buf;
} bs_anvil_cast_copy_t;

typedef struct bs_anvil_cast_contract_v1 {
    uint32_t size;
    uint32_t abi_version;

    /* Stateless O(1) compressed/texel format queries */
    uint32_t  (*fmt_block_info)(uint32_t mtl_fmt, uint32_t *out_bw, uint32_t *out_bh);
    uint32_t  (*fmt_bpp)(uint32_t mtl_fmt);

    /* Anvil-owned Option A GPU resource allocation (backed by core_memory_contract) */
    bs_buf_id (*alloc_buf)(struct bs_anvil *anvil, uint64_t byte_size);
    void      (*destroy_buf)(struct bs_anvil *anvil, bs_buf_id buf_id, uint64_t retire_serial);
    bs_tex_id (*alloc_tex)(struct bs_anvil *anvil, const bs_anvil_cast_tex_desc_t *desc);
    void      (*destroy_tex)(struct bs_anvil *anvil, bs_tex_id tex_id, uint64_t retire_serial);

    /* Timeline-ordered Cast blit emission via Anvil */
    int       (*emit_copy)(struct bs_anvil *anvil, struct bs_core_cmd_enc *enc,
                           const bs_anvil_cast_copy_t *cp);
} bs_anvil_cast_contract_v1_t;

const bs_anvil_cast_contract_v1_t *bs_anvil_cast_get_contract_v1(void);

#ifdef __cplusplus
}
#endif

#endif /* BS_ANVIL_CAST_CONTRACT_H */
