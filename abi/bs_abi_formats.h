/*
 * Blacksmith/abi/bs_abi_formats.h
 * Pure-C23 Platform- & Guest-Neutral GPU Format, Geometry, Blend & State Facts (abi/, Rev 25).
 *
 * Metal translation tables (bs_pixel_format_t -> MTLPixelFormat, etc.) stay private
 * inside Core lanes; guest API tables (VkFormat/DXGI_FORMAT -> bs_pixel_format_t)
 * stay inside Patrons. Byte sizes and block dimensions live here via X-macro fact tables
 * so every box expands immutable static constexpr lookup tables with zero duplication.
 *
 * ZERO functions, ZERO state, ZERO Metal/OS/guest headers.
 * Includes ONLY C standard headers (<stdint.h>).
 */
#ifndef BS_ABI_FORMATS_H
#define BS_ABI_FORMATS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Texture dimensionality (0 = wildcard/none) */
typedef enum bs_tex_kind {
    BS_TEX_KIND_NONE         = 0u,
    BS_TEX_KIND_1D           = 1u,
    BS_TEX_KIND_1D_ARRAY     = 2u,
    BS_TEX_KIND_2D           = 3u,
    BS_TEX_KIND_2D_ARRAY     = 4u,
    BS_TEX_KIND_2D_MS        = 5u,
    BS_TEX_KIND_CUBE         = 6u,
    BS_TEX_KIND_CUBE_ARRAY   = 7u,
    BS_TEX_KIND_3D           = 8u,
    BS_TEX_KIND_2D_MS_ARRAY  = 9u,
    BS_TEX_KIND_BUFFER       = 10u
} bs_tex_kind_t;

/* Texture pixel / shader numeric data-type family */
typedef enum bs_tex_dtype {
    BS_TEX_DTYPE_ANY   = 0u,
    BS_TEX_DTYPE_FLOAT = 1u,
    BS_TEX_DTYPE_UINT  = 2u,
    BS_TEX_DTYPE_SINT  = 3u
} bs_tex_dtype_t;

/* Pixel format property bitflags */
typedef enum bs_fmt_flag_bits {
    BS_FMT_FLAG_NONE       = 0u,
    BS_FMT_FLAG_SRGB       = (1u << 0),
    BS_FMT_FLAG_DEPTH      = (1u << 1),
    BS_FMT_FLAG_STENCIL    = (1u << 2),
    BS_FMT_FLAG_COMPRESSED = (1u << 3),
    BS_FMT_FLAG_IEEE_FLOAT  = (1u << 4),
    BS_FMT_FLAG_PACKED      = (1u << 5),
    BS_FMT_FLAG_TEXBUF_ONLY = (1u << 6)
} bs_fmt_flag_bits_t;

typedef struct bs_pixel_fmt_info {
    uint8_t block_bytes;
    uint8_t block_w;
    uint8_t block_h;
    uint8_t dtype; /* enum bs_tex_dtype */
    uint8_t flags; /* bitmask of enum bs_fmt_flag_bits */
} bs_pixel_fmt_info_t;

/*
 * Canonical pixel format fact table:
 *   X(ENUM_NAME, BLOCK_BYTES, BLOCK_W, BLOCK_H, DTYPE, FLAGS)
 */
#define BS_PIXEL_FORMAT_LIST(X) \
    /* 8-bit */ \
    X(BS_PIXEL_FMT_A8_UNORM,             1u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_R8_UNORM,             1u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_R8_UNORM_SRGB,        1u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_R8_SNORM,             1u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_R8_UINT,              1u,  1u,  1u, BS_TEX_DTYPE_UINT,  BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_R8_SINT,              1u,  1u,  1u, BS_TEX_DTYPE_SINT,  BS_FMT_FLAG_NONE) \
    /* 16-bit */ \
    X(BS_PIXEL_FMT_R16_UNORM,            2u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_R16_SNORM,            2u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_R16_UINT,             2u,  1u,  1u, BS_TEX_DTYPE_UINT,  BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_R16_SINT,             2u,  1u,  1u, BS_TEX_DTYPE_SINT,  BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_R16_FLOAT,            2u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_IEEE_FLOAT) \
    X(BS_PIXEL_FMT_RG8_UNORM,            2u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_RG8_UNORM_SRGB,       2u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_RG8_SNORM,            2u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_RG8_UINT,             2u,  1u,  1u, BS_TEX_DTYPE_UINT,  BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_RG8_SINT,             2u,  1u,  1u, BS_TEX_DTYPE_SINT,  BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_B5G6R5_UNORM,         2u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_PACKED) \
    X(BS_PIXEL_FMT_A1BGR5_UNORM,         2u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_PACKED) \
    X(BS_PIXEL_FMT_ABGR4_UNORM,          2u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_PACKED) \
    X(BS_PIXEL_FMT_BGR5A1_UNORM,         2u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_PACKED) \
    /* 24-bit (Metal 4.1 read-only MTLTextureTypeTextureBuffer only) */ \
    X(BS_PIXEL_FMT_RGB8_UNORM,           3u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_TEXBUF_ONLY) \
    X(BS_PIXEL_FMT_RGB8_SNORM,           3u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_TEXBUF_ONLY) \
    X(BS_PIXEL_FMT_RGB8_UINT,            3u,  1u,  1u, BS_TEX_DTYPE_UINT,  BS_FMT_FLAG_TEXBUF_ONLY) \
    X(BS_PIXEL_FMT_RGB8_SINT,            3u,  1u,  1u, BS_TEX_DTYPE_SINT,  BS_FMT_FLAG_TEXBUF_ONLY) \
    /* 32-bit */ \
    X(BS_PIXEL_FMT_R32_UINT,             4u,  1u,  1u, BS_TEX_DTYPE_UINT,  BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_R32_SINT,             4u,  1u,  1u, BS_TEX_DTYPE_SINT,  BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_R32_FLOAT,            4u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_IEEE_FLOAT) \
    X(BS_PIXEL_FMT_RG16_UNORM,           4u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_RG16_SNORM,           4u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_RG16_UINT,            4u,  1u,  1u, BS_TEX_DTYPE_UINT,  BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_RG16_SINT,            4u,  1u,  1u, BS_TEX_DTYPE_SINT,  BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_RG16_FLOAT,           4u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_IEEE_FLOAT) \
    X(BS_PIXEL_FMT_RGBA8_UNORM,          4u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_RGBA8_UNORM_SRGB,     4u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_RGBA8_SNORM,          4u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_RGBA8_UINT,           4u,  1u,  1u, BS_TEX_DTYPE_UINT,  BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_RGBA8_SINT,           4u,  1u,  1u, BS_TEX_DTYPE_SINT,  BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_BGRA8_UNORM,          4u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_BGRA8_UNORM_SRGB,     4u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_RGB10A2_UNORM,        4u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_PACKED) \
    X(BS_PIXEL_FMT_RGB10A2_UINT,         4u,  1u,  1u, BS_TEX_DTYPE_UINT,  BS_FMT_FLAG_PACKED) \
    X(BS_PIXEL_FMT_RG11B10_FLOAT,        4u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_IEEE_FLOAT | BS_FMT_FLAG_PACKED) \
    X(BS_PIXEL_FMT_RGB9E5_FLOAT,         4u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_IEEE_FLOAT | BS_FMT_FLAG_PACKED) \
    X(BS_PIXEL_FMT_BGR10A2_UNORM,        4u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_PACKED) \
    /* 48-bit (Metal 4.1 read-only MTLTextureTypeTextureBuffer only) */ \
    X(BS_PIXEL_FMT_RGB16_UNORM,          6u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_TEXBUF_ONLY) \
    X(BS_PIXEL_FMT_RGB16_SNORM,          6u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_TEXBUF_ONLY) \
    X(BS_PIXEL_FMT_RGB16_UINT,           6u,  1u,  1u, BS_TEX_DTYPE_UINT,  BS_FMT_FLAG_TEXBUF_ONLY) \
    X(BS_PIXEL_FMT_RGB16_SINT,           6u,  1u,  1u, BS_TEX_DTYPE_SINT,  BS_FMT_FLAG_TEXBUF_ONLY) \
    X(BS_PIXEL_FMT_RGB16_FLOAT,          6u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_IEEE_FLOAT | BS_FMT_FLAG_TEXBUF_ONLY) \
    /* 64-bit */ \
    X(BS_PIXEL_FMT_RG32_UINT,            8u,  1u,  1u, BS_TEX_DTYPE_UINT,  BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_RG32_SINT,            8u,  1u,  1u, BS_TEX_DTYPE_SINT,  BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_RG32_FLOAT,           8u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_IEEE_FLOAT) \
    X(BS_PIXEL_FMT_RGBA16_UNORM,         8u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_RGBA16_SNORM,         8u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_RGBA16_UINT,          8u,  1u,  1u, BS_TEX_DTYPE_UINT,  BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_RGBA16_SINT,          8u,  1u,  1u, BS_TEX_DTYPE_SINT,  BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_RGBA16_FLOAT,         8u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_IEEE_FLOAT) \
    /* 96-bit (Metal 4.1 read-only MTLTextureTypeTextureBuffer only) */ \
    X(BS_PIXEL_FMT_RGB32_UINT,           12u, 1u,  1u, BS_TEX_DTYPE_UINT,  BS_FMT_FLAG_TEXBUF_ONLY) \
    X(BS_PIXEL_FMT_RGB32_SINT,           12u, 1u,  1u, BS_TEX_DTYPE_SINT,  BS_FMT_FLAG_TEXBUF_ONLY) \
    X(BS_PIXEL_FMT_RGB32_FLOAT,          12u, 1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_IEEE_FLOAT | BS_FMT_FLAG_TEXBUF_ONLY) \
    /* 128-bit */ \
    X(BS_PIXEL_FMT_RGBA32_UINT,          16u, 1u,  1u, BS_TEX_DTYPE_UINT,  BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_RGBA32_SINT,          16u, 1u,  1u, BS_TEX_DTYPE_SINT,  BS_FMT_FLAG_NONE) \
    X(BS_PIXEL_FMT_RGBA32_FLOAT,         16u, 1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_IEEE_FLOAT) \
    /* Depth & Stencil */ \
    X(BS_PIXEL_FMT_D16_UNORM,            2u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_DEPTH) \
    X(BS_PIXEL_FMT_D32_FLOAT,            4u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_DEPTH | BS_FMT_FLAG_IEEE_FLOAT) \
    X(BS_PIXEL_FMT_S8_UINT,              1u,  1u,  1u, BS_TEX_DTYPE_UINT,  BS_FMT_FLAG_STENCIL) \
    X(BS_PIXEL_FMT_D32_FLOAT_S8_UINT,    8u,  1u,  1u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_DEPTH | BS_FMT_FLAG_STENCIL) \
    X(BS_PIXEL_FMT_X32_S8_UINT,          8u,  1u,  1u, BS_TEX_DTYPE_UINT,  BS_FMT_FLAG_STENCIL) \
    /* BCn (4x4 blocks) */ \
    X(BS_PIXEL_FMT_BC1_RGBA,             8u,  4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_BC1_RGBA_SRGB,        8u,  4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_BC2_RGBA,             16u, 4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_BC2_RGBA_SRGB,        16u, 4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_BC3_RGBA,             16u, 4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_BC3_RGBA_SRGB,        16u, 4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_BC4_R_UNORM,          8u,  4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_BC4_R_SNORM,          8u,  4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_BC5_RG_UNORM,         16u, 4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_BC5_RG_SNORM,         16u, 4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_BC6H_RGB_FLOAT,       16u, 4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_IEEE_FLOAT) \
    X(BS_PIXEL_FMT_BC6H_RGB_UFLOAT,      16u, 4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_IEEE_FLOAT) \
    X(BS_PIXEL_FMT_BC7_RGBA_UNORM,       16u, 4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_BC7_RGBA_UNORM_SRGB,  16u, 4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    /* EAC / ETC2 (4x4 blocks) */ \
    X(BS_PIXEL_FMT_EAC_R11_UNORM,        8u,  4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_EAC_R11_SNORM,        8u,  4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_EAC_RG11_UNORM,       16u, 4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_EAC_RG11_SNORM,       16u, 4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_EAC_RGBA8,            16u, 4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_EAC_RGBA8_SRGB,       16u, 4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_ETC2_RGB8,            8u,  4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_ETC2_RGB8_SRGB,       8u,  4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_ETC2_RGB8A1,          8u,  4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_ETC2_RGB8A1_SRGB,     8u,  4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    /* ASTC sRGB / LDR / HDR */ \
    X(BS_PIXEL_FMT_ASTC_4X4_SRGB,        16u, 4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_ASTC_5X4_SRGB,        16u, 5u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_ASTC_5X5_SRGB,        16u, 5u,  5u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_ASTC_6X5_SRGB,        16u, 6u,  5u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_ASTC_6X6_SRGB,        16u, 6u,  6u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_ASTC_8X5_SRGB,        16u, 8u,  5u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_ASTC_8X6_SRGB,        16u, 8u,  6u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_ASTC_8X8_SRGB,        16u, 8u,  8u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_ASTC_10X5_SRGB,       16u, 10u, 5u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_ASTC_10X6_SRGB,       16u, 10u, 6u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_ASTC_10X8_SRGB,       16u, 10u, 8u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_ASTC_10X10_SRGB,      16u, 10u, 10u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_ASTC_12X10_SRGB,      16u, 12u, 10u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_ASTC_12X12_SRGB,      16u, 12u, 12u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_SRGB) \
    X(BS_PIXEL_FMT_ASTC_4X4_LDR,         16u, 4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_ASTC_5X4_LDR,         16u, 5u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_ASTC_5X5_LDR,         16u, 5u,  5u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_ASTC_6X5_LDR,         16u, 6u,  5u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_ASTC_6X6_LDR,         16u, 6u,  6u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_ASTC_8X5_LDR,         16u, 8u,  5u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_ASTC_8X6_LDR,         16u, 8u,  6u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_ASTC_8X8_LDR,         16u, 8u,  8u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_ASTC_10X5_LDR,        16u, 10u, 5u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_ASTC_10X6_LDR,        16u, 10u, 6u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_ASTC_10X8_LDR,        16u, 10u, 8u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_ASTC_10X10_LDR,       16u, 10u, 10u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_ASTC_12X10_LDR,       16u, 12u, 10u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_ASTC_12X12_LDR,       16u, 12u, 12u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED) \
    X(BS_PIXEL_FMT_ASTC_4X4_HDR,         16u, 4u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_IEEE_FLOAT) \
    X(BS_PIXEL_FMT_ASTC_5X4_HDR,         16u, 5u,  4u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_IEEE_FLOAT) \
    X(BS_PIXEL_FMT_ASTC_5X5_HDR,         16u, 5u,  5u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_IEEE_FLOAT) \
    X(BS_PIXEL_FMT_ASTC_6X5_HDR,         16u, 6u,  5u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_IEEE_FLOAT) \
    X(BS_PIXEL_FMT_ASTC_6X6_HDR,         16u, 6u,  6u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_IEEE_FLOAT) \
    X(BS_PIXEL_FMT_ASTC_8X5_HDR,         16u, 8u,  5u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_IEEE_FLOAT) \
    X(BS_PIXEL_FMT_ASTC_8X6_HDR,         16u, 8u,  6u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_IEEE_FLOAT) \
    X(BS_PIXEL_FMT_ASTC_8X8_HDR,         16u, 8u,  8u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_IEEE_FLOAT) \
    X(BS_PIXEL_FMT_ASTC_10X5_HDR,        16u, 10u, 5u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_IEEE_FLOAT) \
    X(BS_PIXEL_FMT_ASTC_10X6_HDR,        16u, 10u, 6u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_IEEE_FLOAT) \
    X(BS_PIXEL_FMT_ASTC_10X8_HDR,        16u, 10u, 8u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_IEEE_FLOAT) \
    X(BS_PIXEL_FMT_ASTC_10X10_HDR,       16u, 10u, 10u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_IEEE_FLOAT) \
    X(BS_PIXEL_FMT_ASTC_12X10_HDR,       16u, 12u, 10u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_IEEE_FLOAT) \
    X(BS_PIXEL_FMT_ASTC_12X12_HDR,       16u, 12u, 12u, BS_TEX_DTYPE_FLOAT, BS_FMT_FLAG_COMPRESSED | BS_FMT_FLAG_IEEE_FLOAT)

#define BS_PIXEL_FMT_ENUM_ITEM(name, bb, bw, bh, dt, fl) name,
typedef enum bs_pixel_format {
    BS_PIXEL_FMT_INVALID = 0u,
    BS_PIXEL_FORMAT_LIST(BS_PIXEL_FMT_ENUM_ITEM)
    BS_PIXEL_FMT_COUNT
} bs_pixel_format_t;
#undef BS_PIXEL_FMT_ENUM_ITEM

typedef struct bs_vertex_fmt_info {
    uint8_t byte_size;
    uint8_t components;
} bs_vertex_fmt_info_t;

/*
 * Canonical vertex attribute format fact table:
 *   X(ENUM_NAME, BYTE_SIZE, COMPONENTS)
 */
#define BS_VERTEX_FORMAT_LIST(X) \
    X(BS_VTX_FMT_UCHAR,              1u,  1u) \
    X(BS_VTX_FMT_UCHAR2,             2u,  2u) \
    X(BS_VTX_FMT_UCHAR3,             3u,  3u) \
    X(BS_VTX_FMT_UCHAR4,             4u,  4u) \
    X(BS_VTX_FMT_CHAR,               1u,  1u) \
    X(BS_VTX_FMT_CHAR2,              2u,  2u) \
    X(BS_VTX_FMT_CHAR3,              3u,  3u) \
    X(BS_VTX_FMT_CHAR4,              4u,  4u) \
    X(BS_VTX_FMT_UCHAR_NORM,         1u,  1u) \
    X(BS_VTX_FMT_UCHAR2_NORM,        2u,  2u) \
    X(BS_VTX_FMT_UCHAR3_NORM,        3u,  3u) \
    X(BS_VTX_FMT_UCHAR4_NORM,        4u,  4u) \
    X(BS_VTX_FMT_UCHAR4_NORM_BGRA,   4u,  4u) \
    X(BS_VTX_FMT_CHAR_NORM,          1u,  1u) \
    X(BS_VTX_FMT_CHAR2_NORM,         2u,  2u) \
    X(BS_VTX_FMT_CHAR3_NORM,         3u,  3u) \
    X(BS_VTX_FMT_CHAR4_NORM,         4u,  4u) \
    X(BS_VTX_FMT_USHORT,             2u,  1u) \
    X(BS_VTX_FMT_USHORT2,            4u,  2u) \
    X(BS_VTX_FMT_USHORT3,            6u,  3u) \
    X(BS_VTX_FMT_USHORT4,            8u,  4u) \
    X(BS_VTX_FMT_SHORT,              2u,  1u) \
    X(BS_VTX_FMT_SHORT2,             4u,  2u) \
    X(BS_VTX_FMT_SHORT3,             6u,  3u) \
    X(BS_VTX_FMT_SHORT4,             8u,  4u) \
    X(BS_VTX_FMT_USHORT_NORM,        2u,  1u) \
    X(BS_VTX_FMT_USHORT2_NORM,       4u,  2u) \
    X(BS_VTX_FMT_USHORT3_NORM,       6u,  3u) \
    X(BS_VTX_FMT_USHORT4_NORM,       8u,  4u) \
    X(BS_VTX_FMT_SHORT_NORM,         2u,  1u) \
    X(BS_VTX_FMT_SHORT2_NORM,        4u,  2u) \
    X(BS_VTX_FMT_SHORT3_NORM,        6u,  3u) \
    X(BS_VTX_FMT_SHORT4_NORM,        8u,  4u) \
    X(BS_VTX_FMT_HALF,               2u,  1u) \
    X(BS_VTX_FMT_HALF2,              4u,  2u) \
    X(BS_VTX_FMT_HALF3,              6u,  3u) \
    X(BS_VTX_FMT_HALF4,              8u,  4u) \
    X(BS_VTX_FMT_FLOAT,              4u,  1u) \
    X(BS_VTX_FMT_FLOAT2,             8u,  2u) \
    X(BS_VTX_FMT_FLOAT3,             12u, 3u) \
    X(BS_VTX_FMT_FLOAT4,             16u, 4u) \
    X(BS_VTX_FMT_INT,                4u,  1u) \
    X(BS_VTX_FMT_INT2,               8u,  2u) \
    X(BS_VTX_FMT_INT3,               12u, 3u) \
    X(BS_VTX_FMT_INT4,               16u, 4u) \
    X(BS_VTX_FMT_UINT,               4u,  1u) \
    X(BS_VTX_FMT_UINT2,              8u,  2u) \
    X(BS_VTX_FMT_UINT3,              12u, 3u) \
    X(BS_VTX_FMT_UINT4,              16u, 4u) \
    X(BS_VTX_FMT_INT1010102_NORM,    4u,  4u) \
    X(BS_VTX_FMT_UINT1010102_NORM,   4u,  4u) \
    X(BS_VTX_FMT_RGB10A2_UNORM_BGRA, 4u,  4u) \
    X(BS_VTX_FMT_RGB10A2_SNORM_BGRA, 4u,  4u)

#define BS_VTX_FMT_ENUM_ITEM(name, sz, comp) name,
typedef enum bs_vertex_format {
    BS_VTX_FMT_INVALID = 0u,
    BS_VERTEX_FORMAT_LIST(BS_VTX_FMT_ENUM_ITEM)
    BS_VTX_FMT_COUNT
} bs_vertex_format_t;
#undef BS_VTX_FMT_ENUM_ITEM

/* Blend, depth/stencil compare, raster, topology, load/store, swizzle & stage enums */
typedef enum bs_blend_factor {
    BS_BLEND_ZERO                     = 0u,
    BS_BLEND_ONE                      = 1u,
    BS_BLEND_SRC_COLOR                = 2u,
    BS_BLEND_ONE_MINUS_SRC_COLOR      = 3u,
    BS_BLEND_SRC_ALPHA                = 4u,
    BS_BLEND_ONE_MINUS_SRC_ALPHA      = 5u,
    BS_BLEND_DST_COLOR                = 6u,
    BS_BLEND_ONE_MINUS_DST_COLOR      = 7u,
    BS_BLEND_DST_ALPHA                = 8u,
    BS_BLEND_ONE_MINUS_DST_ALPHA      = 9u,
    BS_BLEND_SRC_ALPHA_SATURATED      = 10u,
    BS_BLEND_BLEND_COLOR              = 11u,
    BS_BLEND_ONE_MINUS_BLEND_COLOR    = 12u,
    BS_BLEND_BLEND_ALPHA              = 13u,
    BS_BLEND_ONE_MINUS_BLEND_ALPHA    = 14u,
    BS_BLEND_SRC1_COLOR               = 15u,
    BS_BLEND_ONE_MINUS_SRC1_COLOR     = 16u,
    BS_BLEND_SRC1_ALPHA               = 17u,
    BS_BLEND_ONE_MINUS_SRC1_ALPHA     = 18u
} bs_blend_factor_t;

typedef enum bs_blend_op {
    BS_BLEND_OP_ADD              = 0u,
    BS_BLEND_OP_SUBTRACT         = 1u,
    BS_BLEND_OP_REVERSE_SUBTRACT = 2u,
    BS_BLEND_OP_MIN              = 3u,
    BS_BLEND_OP_MAX              = 4u
} bs_blend_op_t;

typedef enum bs_compare_func {
    BS_COMPARE_NEVER         = 0u,
    BS_COMPARE_LESS          = 1u,
    BS_COMPARE_EQUAL         = 2u,
    BS_COMPARE_LESS_EQUAL    = 3u,
    BS_COMPARE_GREATER       = 4u,
    BS_COMPARE_NOT_EQUAL     = 5u,
    BS_COMPARE_GREATER_EQUAL = 6u,
    BS_COMPARE_ALWAYS        = 7u
} bs_compare_func_t;

typedef enum bs_stencil_op {
    BS_STENCIL_KEEP            = 0u,
    BS_STENCIL_ZERO            = 1u,
    BS_STENCIL_REPLACE         = 2u,
    BS_STENCIL_INCR_CLAMP      = 3u,
    BS_STENCIL_DECR_CLAMP      = 4u,
    BS_STENCIL_INVERT          = 5u,
    BS_STENCIL_INCR_WRAP       = 6u,
    BS_STENCIL_DECR_WRAP       = 7u
} bs_stencil_op_t;

typedef enum bs_cull_mode {
    BS_CULL_NONE  = 0u,
    BS_CULL_FRONT = 1u,
    BS_CULL_BACK  = 2u
} bs_cull_mode_t;

typedef enum bs_winding {
    BS_WINDING_CW  = 0u,
    BS_WINDING_CCW = 1u
} bs_winding_t;

typedef enum bs_prim_type {
    BS_PRIM_POINT          = 0u,
    BS_PRIM_LINE           = 1u,
    BS_PRIM_LINE_STRIP     = 2u,
    BS_PRIM_TRIANGLE       = 3u,
    BS_PRIM_TRIANGLE_STRIP = 4u
} bs_prim_type_t;

typedef enum bs_index_type {
    BS_INDEX_U16 = 0u,
    BS_INDEX_U32 = 1u
} bs_index_type_t;

typedef enum bs_load_op {
    BS_LOAD_DONT_CARE = 0u,
    BS_LOAD_LOAD      = 1u,
    BS_LOAD_CLEAR     = 2u
} bs_load_op_t;

typedef enum bs_store_op {
    BS_STORE_DONT_CARE = 0u,
    BS_STORE_STORE     = 1u,
    BS_STORE_RESOLVE   = 2u
} bs_store_op_t;

typedef enum bs_color_write_mask {
    BS_COLOR_WRITE_NONE  = 0u,
    BS_COLOR_WRITE_RED   = (1u << 0),
    BS_COLOR_WRITE_GREEN = (1u << 1),
    BS_COLOR_WRITE_BLUE  = (1u << 2),
    BS_COLOR_WRITE_ALPHA = (1u << 3),
    BS_COLOR_WRITE_ALL   = 0xFu
} bs_color_write_mask_t;

typedef enum bs_swizzle {
    BS_SWIZZLE_ZERO  = 0u,
    BS_SWIZZLE_ONE   = 1u,
    BS_SWIZZLE_RED   = 2u,
    BS_SWIZZLE_GREEN = 3u,
    BS_SWIZZLE_BLUE  = 4u,
    BS_SWIZZLE_ALPHA = 5u
} bs_swizzle_t;

typedef enum bs_stage_bits {
    BS_STAGE_VERTEX_BIT         = (1u << 0),
    BS_STAGE_FRAGMENT_BIT       = (1u << 1),
    BS_STAGE_DISPATCH_BIT       = (1u << 2),
    BS_STAGE_BLIT_BIT           = (1u << 3),
    BS_STAGE_OBJECT_BIT         = (1u << 4),
    BS_STAGE_MESH_BIT           = (1u << 5),
    BS_STAGE_RESOURCE_STATE_BIT = (1u << 6),
    BS_STAGE_TILE_BIT           = (1u << 7),
    BS_STAGE_ACCEL_STRUCT_BIT   = (1u << 8),
    BS_STAGE_ML_BIT             = (1u << 9)
} bs_stage_bits_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_ABI_FORMATS_H */
