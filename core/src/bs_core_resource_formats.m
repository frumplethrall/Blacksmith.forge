/*
 * Blacksmith/core/src/bs_core_resource_formats.m
 * Core Lane 2 (core_resource, Layer 2.0a): plain Objective-C (-std=c23 -fno-objc-arc).
 *
 * Single owner of stateless Metal pixel-format facts, dimensionality LUTs,
 * texture usage mapping, slice-count calculation, and MTLTextureDescriptor assembly.
 */
#include "bs_core_resource_lane.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stddef.h>
#include <stdint.h>

static constexpr uint8_t kMtlTexKindLut[10] = {
    BS_CORE_TK_1D, BS_CORE_TK_1D_ARRAY, BS_CORE_TK_2D, BS_CORE_TK_2D_ARRAY, BS_CORE_TK_2D_MS,
    BS_CORE_TK_CUBE, BS_CORE_TK_CUBE_ARRAY, BS_CORE_TK_3D, BS_CORE_TK_2D_MS_ARRAY, BS_CORE_TK_BUF
};

struct core_fmt_block_ent {
    MTLPixelFormat fmt;
    uint8_t        bytes;
    uint8_t        bw;
    uint8_t        bh;
};

static constexpr struct core_fmt_block_ent kCoreFmtBlocks[] = {
    { MTLPixelFormatA8Unorm,            1u,  1u,  1u },
    { MTLPixelFormatR8Unorm,            1u,  1u,  1u },
    { MTLPixelFormatR8Unorm_sRGB,       1u,  1u,  1u },
    { MTLPixelFormatR8Snorm,            1u,  1u,  1u },
    { MTLPixelFormatR8Uint,             1u,  1u,  1u },
    { MTLPixelFormatR8Sint,             1u,  1u,  1u },
    { MTLPixelFormatStencil8,           1u,  1u,  1u },
    { MTLPixelFormatR16Unorm,           2u,  1u,  1u },
    { MTLPixelFormatR16Snorm,           2u,  1u,  1u },
    { MTLPixelFormatR16Uint,            2u,  1u,  1u },
    { MTLPixelFormatR16Sint,            2u,  1u,  1u },
    { MTLPixelFormatR16Float,           2u,  1u,  1u },
    { MTLPixelFormatRG8Unorm,           2u,  1u,  1u },
    { MTLPixelFormatRG8Unorm_sRGB,      2u,  1u,  1u },
    { MTLPixelFormatRG8Snorm,           2u,  1u,  1u },
    { MTLPixelFormatRG8Uint,            2u,  1u,  1u },
    { MTLPixelFormatRG8Sint,            2u,  1u,  1u },
    { MTLPixelFormatB5G6R5Unorm,        2u,  1u,  1u },
    { MTLPixelFormatA1BGR5Unorm,        2u,  1u,  1u },
    { MTLPixelFormatABGR4Unorm,         2u,  1u,  1u },
    { MTLPixelFormatBGR5A1Unorm,        2u,  1u,  1u },
    { MTLPixelFormatDepth16Unorm,       2u,  1u,  1u },
    { MTLPixelFormatRGB8Unorm,          3u,  1u,  1u },
    { MTLPixelFormatRGB8Snorm,          3u,  1u,  1u },
    { MTLPixelFormatRGB8Uint,           3u,  1u,  1u },
    { MTLPixelFormatRGB8Sint,           3u,  1u,  1u },
    { MTLPixelFormatR32Uint,            4u,  1u,  1u },
    { MTLPixelFormatR32Sint,            4u,  1u,  1u },
    { MTLPixelFormatR32Float,           4u,  1u,  1u },
    { MTLPixelFormatRG16Unorm,          4u,  1u,  1u },
    { MTLPixelFormatRG16Snorm,          4u,  1u,  1u },
    { MTLPixelFormatRG16Uint,           4u,  1u,  1u },
    { MTLPixelFormatRG16Sint,           4u,  1u,  1u },
    { MTLPixelFormatRG16Float,          4u,  1u,  1u },
    { MTLPixelFormatRGBA8Unorm,         4u,  1u,  1u },
    { MTLPixelFormatRGBA8Unorm_sRGB,    4u,  1u,  1u },
    { MTLPixelFormatRGBA8Snorm,         4u,  1u,  1u },
    { MTLPixelFormatRGBA8Uint,          4u,  1u,  1u },
    { MTLPixelFormatRGBA8Sint,          4u,  1u,  1u },
    { MTLPixelFormatBGRA8Unorm,         4u,  1u,  1u },
    { MTLPixelFormatBGRA8Unorm_sRGB,    4u,  1u,  1u },
    { MTLPixelFormatRGB10A2Unorm,       4u,  1u,  1u },
    { MTLPixelFormatRGB10A2Uint,        4u,  1u,  1u },
    { MTLPixelFormatRG11B10Float,       4u,  1u,  1u },
    { MTLPixelFormatRGB9E5Float,        4u,  1u,  1u },
    { MTLPixelFormatBGR10A2Unorm,       4u,  1u,  1u },
    { MTLPixelFormatDepth32Float,       4u,  1u,  1u },
    { MTLPixelFormatRGB16Unorm,         6u,  1u,  1u },
    { MTLPixelFormatRGB16Snorm,         6u,  1u,  1u },
    { MTLPixelFormatRGB16Uint,          6u,  1u,  1u },
    { MTLPixelFormatRGB16Sint,          6u,  1u,  1u },
    { MTLPixelFormatRGB16Float,         6u,  1u,  1u },
    { MTLPixelFormatRG32Uint,           8u,  1u,  1u },
    { MTLPixelFormatRG32Sint,           8u,  1u,  1u },
    { MTLPixelFormatRG32Float,          8u,  1u,  1u },
    { MTLPixelFormatRGBA16Unorm,        8u,  1u,  1u },
    { MTLPixelFormatRGBA16Snorm,        8u,  1u,  1u },
    { MTLPixelFormatRGBA16Uint,         8u,  1u,  1u },
    { MTLPixelFormatRGBA16Sint,         8u,  1u,  1u },
    { MTLPixelFormatRGBA16Float,        8u,  1u,  1u },
    { MTLPixelFormatRGB32Uint,         12u,  1u,  1u },
    { MTLPixelFormatRGB32Sint,         12u,  1u,  1u },
    { MTLPixelFormatRGB32Float,        12u,  1u,  1u },
    { MTLPixelFormatRGBA32Uint,        16u,  1u,  1u },
    { MTLPixelFormatRGBA32Sint,        16u,  1u,  1u },
    { MTLPixelFormatRGBA32Float,       16u,  1u,  1u },
    { MTLPixelFormatBC1_RGBA,           8u,  4u,  4u },
    { MTLPixelFormatBC1_RGBA_sRGB,      8u,  4u,  4u },
    { MTLPixelFormatBC4_RUnorm,         8u,  4u,  4u },
    { MTLPixelFormatBC4_RSnorm,         8u,  4u,  4u },
    { MTLPixelFormatBC2_RGBA,          16u,  4u,  4u },
    { MTLPixelFormatBC2_RGBA_sRGB,     16u,  4u,  4u },
    { MTLPixelFormatBC3_RGBA,          16u,  4u,  4u },
    { MTLPixelFormatBC3_RGBA_sRGB,     16u,  4u,  4u },
    { MTLPixelFormatBC5_RGUnorm,       16u,  4u,  4u },
    { MTLPixelFormatBC5_RGSnorm,       16u,  4u,  4u },
    { MTLPixelFormatBC6H_RGBFloat,     16u,  4u,  4u },
    { MTLPixelFormatBC6H_RGBUfloat,    16u,  4u,  4u },
    { MTLPixelFormatBC7_RGBAUnorm,     16u,  4u,  4u },
    { MTLPixelFormatBC7_RGBAUnorm_sRGB,16u,  4u,  4u },
    { MTLPixelFormatEAC_R11Unorm,       8u,  4u,  4u },
    { MTLPixelFormatEAC_R11Snorm,       8u,  4u,  4u },
    { MTLPixelFormatEAC_RG11Unorm,     16u,  4u,  4u },
    { MTLPixelFormatEAC_RG11Snorm,     16u,  4u,  4u },
    { MTLPixelFormatEAC_RGBA8,         16u,  4u,  4u },
    { MTLPixelFormatEAC_RGBA8_sRGB,    16u,  4u,  4u },
    { MTLPixelFormatETC2_RGB8,          8u,  4u,  4u },
    { MTLPixelFormatETC2_RGB8_sRGB,     8u,  4u,  4u },
    { MTLPixelFormatETC2_RGB8A1,        8u,  4u,  4u },
    { MTLPixelFormatETC2_RGB8A1_sRGB,   8u,  4u,  4u },
    { MTLPixelFormatASTC_4x4_sRGB,     16u,  4u,  4u },
    { MTLPixelFormatASTC_5x4_sRGB,     16u,  5u,  4u },
    { MTLPixelFormatASTC_5x5_sRGB,     16u,  5u,  5u },
    { MTLPixelFormatASTC_6x5_sRGB,     16u,  6u,  5u },
    { MTLPixelFormatASTC_6x6_sRGB,     16u,  6u,  6u },
    { MTLPixelFormatASTC_8x5_sRGB,     16u,  8u,  5u },
    { MTLPixelFormatASTC_8x6_sRGB,     16u,  8u,  6u },
    { MTLPixelFormatASTC_8x8_sRGB,     16u,  8u,  8u },
    { MTLPixelFormatASTC_10x5_sRGB,    16u, 10u,  5u },
    { MTLPixelFormatASTC_10x6_sRGB,    16u, 10u,  6u },
    { MTLPixelFormatASTC_10x8_sRGB,    16u, 10u,  8u },
    { MTLPixelFormatASTC_10x10_sRGB,   16u, 10u, 10u },
    { MTLPixelFormatASTC_12x10_sRGB,   16u, 12u, 10u },
    { MTLPixelFormatASTC_12x12_sRGB,   16u, 12u, 12u },
    { MTLPixelFormatASTC_4x4_LDR,      16u,  4u,  4u },
    { MTLPixelFormatASTC_5x4_LDR,      16u,  5u,  4u },
    { MTLPixelFormatASTC_5x5_LDR,      16u,  5u,  5u },
    { MTLPixelFormatASTC_6x5_LDR,      16u,  6u,  5u },
    { MTLPixelFormatASTC_6x6_LDR,      16u,  6u,  6u },
    { MTLPixelFormatASTC_8x5_LDR,      16u,  8u,  5u },
    { MTLPixelFormatASTC_8x6_LDR,      16u,  8u,  6u },
    { MTLPixelFormatASTC_8x8_LDR,      16u,  8u,  8u },
    { MTLPixelFormatASTC_10x5_LDR,     16u, 10u,  5u },
    { MTLPixelFormatASTC_10x6_LDR,     16u, 10u,  6u },
    { MTLPixelFormatASTC_10x8_LDR,     16u, 10u,  8u },
    { MTLPixelFormatASTC_10x10_LDR,    16u, 10u, 10u },
    { MTLPixelFormatASTC_12x10_LDR,    16u, 12u, 10u },
    { MTLPixelFormatASTC_12x12_LDR,    16u, 12u, 12u },
    { MTLPixelFormatASTC_4x4_HDR,      16u,  4u,  4u },
    { MTLPixelFormatASTC_5x4_HDR,      16u,  5u,  4u },
    { MTLPixelFormatASTC_5x5_HDR,      16u,  5u,  5u },
    { MTLPixelFormatASTC_6x5_HDR,      16u,  6u,  5u },
    { MTLPixelFormatASTC_6x6_HDR,      16u,  6u,  6u },
    { MTLPixelFormatASTC_8x5_HDR,      16u,  8u,  5u },
    { MTLPixelFormatASTC_8x6_HDR,      16u,  8u,  6u },
    { MTLPixelFormatASTC_8x8_HDR,      16u,  8u,  8u },
    { MTLPixelFormatASTC_10x5_HDR,     16u, 10u,  5u },
    { MTLPixelFormatASTC_10x6_HDR,     16u, 10u,  6u },
    { MTLPixelFormatASTC_10x8_HDR,     16u, 10u,  8u },
    { MTLPixelFormatASTC_10x10_HDR,    16u, 10u, 10u },
    { MTLPixelFormatASTC_12x10_HDR,    16u, 12u, 10u },
    { MTLPixelFormatASTC_12x12_HDR,    16u, 12u, 12u },
};

uint8_t core_resource_map_mtl_tex_kind(MTLTextureType tex_type) {
    NSUInteger v = (NSUInteger)tex_type;
    return (v < 10u) ? kMtlTexKindLut[v] : BS_CORE_TK_NONE;
}

uint8_t core_resource_map_mtl_fmt_dtype(MTLPixelFormat fmt) {
    static constexpr MTLPixelFormat kUintFmts[] = {
        MTLPixelFormatR8Uint,      MTLPixelFormatR16Uint,
        MTLPixelFormatRG8Uint,     MTLPixelFormatRGB8Uint,
        MTLPixelFormatR32Uint,     MTLPixelFormatRG16Uint,
        MTLPixelFormatRGBA8Uint,   MTLPixelFormatRGB10A2Uint,
        MTLPixelFormatRGB16Uint,   MTLPixelFormatRG32Uint,
        MTLPixelFormatRGBA16Uint,  MTLPixelFormatRGB32Uint,
        MTLPixelFormatRGBA32Uint,
    };
    static constexpr MTLPixelFormat kSintFmts[] = {
        MTLPixelFormatR8Sint,      MTLPixelFormatR16Sint,
        MTLPixelFormatRG8Sint,     MTLPixelFormatRGB8Sint,
        MTLPixelFormatR32Sint,     MTLPixelFormatRG16Sint,
        MTLPixelFormatRGBA8Sint,   MTLPixelFormatRGB16Sint,
        MTLPixelFormatRG32Sint,    MTLPixelFormatRGBA16Sint,
        MTLPixelFormatRGB32Sint,   MTLPixelFormatRGBA32Sint,
    };
    if (fmt == MTLPixelFormatInvalid) return BS_CORE_DT_ANY;
    if (fmt == MTLPixelFormatStencil8 || fmt == MTLPixelFormatX32_Stencil8) return BS_CORE_DT_UINT;
    for (size_t i = 0u; i < sizeof(kUintFmts) / sizeof(kUintFmts[0]); i++) {
        if (kUintFmts[i] == fmt) return BS_CORE_DT_UINT;
    }
    for (size_t i = 0u; i < sizeof(kSintFmts) / sizeof(kSintFmts[0]); i++) {
        if (kSintFmts[i] == fmt) return BS_CORE_DT_SINT;
    }
    return BS_CORE_DT_FLOAT;
}

int core_resource_fmt_is_integer(MTLPixelFormat fmt) {
    if (fmt == MTLPixelFormatStencil8 || fmt == MTLPixelFormatX32_Stencil8) return 0;
    return (core_resource_map_mtl_fmt_dtype(fmt) >= BS_CORE_DT_UINT) ? 1 : 0;
}

int core_resource_fmt_is_ieee_float(MTLPixelFormat fmt) {
    static constexpr MTLPixelFormat kIeeeFmts[] = {
        MTLPixelFormatR16Float,      MTLPixelFormatRG16Float,
        MTLPixelFormatRGB16Float,    MTLPixelFormatRGBA16Float,
        MTLPixelFormatR32Float,      MTLPixelFormatRG32Float,
        MTLPixelFormatRGB32Float,    MTLPixelFormatRGBA32Float,
        MTLPixelFormatRG11B10Float,  MTLPixelFormatRGB9E5Float,
    };
    for (size_t i = 0u; i < sizeof(kIeeeFmts) / sizeof(kIeeeFmts[0]); i++) {
        if (kIeeeFmts[i] == fmt) return 1;
    }
    return 0;
}

void core_resource_fmt_block_info(MTLPixelFormat fmt, uint32_t *out_block_bytes,
                                  uint32_t *out_block_w, uint32_t *out_block_h) {
    uint32_t bytes = 0u, bw = 1u, bh = 1u;
    size_t n = sizeof(kCoreFmtBlocks) / sizeof(kCoreFmtBlocks[0]);
    for (size_t i = 0u; i < n; i++) {
        if (kCoreFmtBlocks[i].fmt == fmt) {
            bytes = kCoreFmtBlocks[i].bytes;
            bw    = kCoreFmtBlocks[i].bw;
            bh    = kCoreFmtBlocks[i].bh;
            break;
        }
    }
    if (out_block_bytes) *out_block_bytes = bytes;
    if (out_block_w)     *out_block_w     = bw;
    if (out_block_h)     *out_block_h     = bh;
}

int core_resource_fmt_is_rgb_texbuf_only(MTLPixelFormat fmt) {
    static constexpr MTLPixelFormat kRgbTexBufOnlyFmts[] = {
        MTLPixelFormatRGB8Unorm,   MTLPixelFormatRGB8Snorm,
        MTLPixelFormatRGB8Uint,    MTLPixelFormatRGB8Sint,
        MTLPixelFormatRGB16Unorm,  MTLPixelFormatRGB16Snorm,
        MTLPixelFormatRGB16Uint,   MTLPixelFormatRGB16Sint,
        MTLPixelFormatRGB16Float,  MTLPixelFormatRGB32Uint,
        MTLPixelFormatRGB32Sint,   MTLPixelFormatRGB32Float,
    };
    for (size_t i = 0u; i < sizeof(kRgbTexBufOnlyFmts) / sizeof(kRgbTexBufOnlyFmts[0]); i++) {
        if (kRgbTexBufOnlyFmts[i] == fmt) return 1;
    }
    return 0;
}

int core_resource_fmt_supports_texbuf_read(MTLPixelFormat fmt, uint32_t cap_flags) {
    if (core_resource_fmt_supports_texbuf_write(fmt)) return 1;
    if (fmt == MTLPixelFormatBGRA8Unorm || fmt == MTLPixelFormatA8Unorm) return 1;
    if ((cap_flags & BS_CORE_CAP_RGB_TEXBUF) != 0u) {
        if (@available(macOS 27.0, *)) {
            if (core_resource_fmt_is_rgb_texbuf_only(fmt)) return 1;
        }
    }
    return 0;
}

int core_resource_fmt_supports_texbuf_write(MTLPixelFormat fmt) {
    static constexpr MTLPixelFormat kWritableTexBufFmts[] = {
        MTLPixelFormatR8Unorm,       MTLPixelFormatR8Snorm,       MTLPixelFormatR8Uint,       MTLPixelFormatR8Sint,
        MTLPixelFormatRG8Unorm,      MTLPixelFormatRG8Snorm,      MTLPixelFormatRG8Uint,      MTLPixelFormatRG8Sint,
        MTLPixelFormatR16Unorm,      MTLPixelFormatR16Snorm,      MTLPixelFormatR16Uint,      MTLPixelFormatR16Sint,
        MTLPixelFormatR16Float,      MTLPixelFormatRG16Unorm,     MTLPixelFormatRG16Snorm,    MTLPixelFormatRG16Uint,
        MTLPixelFormatRG16Sint,      MTLPixelFormatRG16Float,     MTLPixelFormatRGBA8Unorm,   MTLPixelFormatRGBA8Snorm,
        MTLPixelFormatRGBA8Uint,     MTLPixelFormatRGBA8Sint,     MTLPixelFormatRGB10A2Unorm, MTLPixelFormatRGB10A2Uint,
        MTLPixelFormatRG11B10Float,  MTLPixelFormatR32Uint,       MTLPixelFormatR32Sint,      MTLPixelFormatR32Float,
        MTLPixelFormatRG32Uint,      MTLPixelFormatRG32Sint,      MTLPixelFormatRG32Float,    MTLPixelFormatRGBA16Unorm,
        MTLPixelFormatRGBA16Snorm,   MTLPixelFormatRGBA16Uint,    MTLPixelFormatRGBA16Sint,   MTLPixelFormatRGBA16Float,
        MTLPixelFormatRGBA32Uint,    MTLPixelFormatRGBA32Sint,    MTLPixelFormatRGBA32Float,
    };
    size_t n = sizeof(kWritableTexBufFmts) / sizeof(kWritableTexBufFmts[0]);
    for (size_t i = 0u; i < n; i++) {
        if (kWritableTexBufFmts[i] == fmt) return 1;
    }
    return 0;
}

static int fmt_is_depth(MTLPixelFormat fmt) {
    return (fmt == MTLPixelFormatDepth32Float ||
            fmt == MTLPixelFormatDepth32Float_Stencil8 ||
            fmt == MTLPixelFormatDepth16Unorm ||
            fmt == MTLPixelFormatStencil8) ? 1 : 0;
}

MTLTextureUsage core_resource_map_tex_usage(uint32_t usage_flags, MTLPixelFormat fmt) {
    int is_depth = fmt_is_depth(fmt);
    MTLTextureUsage u = 0;
    if (usage_flags & 1u) u |= MTLTextureUsageShaderRead;
    if (usage_flags & 2u) u |= MTLTextureUsageRenderTarget;
    if ((usage_flags & 4u) && !is_depth) {
        u |= MTLTextureUsageShaderWrite;
        if (fmt == MTLPixelFormatR32Uint || fmt == MTLPixelFormatR32Sint) {
            if (@available(macOS 14.0, *)) {
                u |= MTLTextureUsageShaderAtomic;
            }
        }
    }
    if ((usage_flags & 16u) && (!is_depth || fmt == MTLPixelFormatDepth32Float_Stencil8)) {
        u |= MTLTextureUsagePixelFormatView;
    }
    if (u == 0) u = MTLTextureUsageShaderRead;
    return u;
}

static void fmt_configure_tex_type(MTLTextureDescriptor *td, uint32_t sample_count,
                                   uint32_t tex_type, uint32_t layers) {
    if (sample_count > 1u) {
        if (tex_type == 1u || layers > 1u) {
            td.textureType = MTLTextureType2DMultisampleArray;
            td.arrayLength = (layers > 0u) ? layers : 1u;
        } else {
            td.textureType = MTLTextureType2DMultisample;
        }
        return;
    }
    if (tex_type == 3u) {
        td.textureType = MTLTextureType3D;
        td.depth       = (layers > 0u) ? layers : 1u;
        return;
    }
    if (tex_type == 2u) {
        if (layers > 6u) {
            td.textureType = MTLTextureTypeCubeArray;
            td.arrayLength = layers / 6u;
        } else {
            td.textureType = MTLTextureTypeCube;
        }
        return;
    }
    if (tex_type == 1u || layers > 1u) {
        td.textureType = MTLTextureType2DArray;
        td.arrayLength = (layers > 0u) ? layers : 1u;
        return;
    }
    td.textureType = MTLTextureType2D;
}

static constexpr MTLPixelFormat kCoreLossyFormats[] = {
    MTLPixelFormatR8Unorm,
    MTLPixelFormatRG8Unorm,
    MTLPixelFormatRGBA8Unorm,
    MTLPixelFormatRGBA8Unorm_sRGB,
    MTLPixelFormatBGRA8Unorm,
    MTLPixelFormatBGRA8Unorm_sRGB,
    MTLPixelFormatR16Float,
    MTLPixelFormatRG16Float,
    MTLPixelFormatRGBA16Float,
};

int core_resource_fmt_supports_lossy(MTLPixelFormat fmt) {
    size_t n = sizeof(kCoreLossyFormats) / sizeof(kCoreLossyFormats[0]);
    for (size_t i = 0u; i < n; i++) {
        if (kCoreLossyFormats[i] == fmt) return 1;
    }
    return 0;
}

static void fmt_configure_tex_storage(MTLTextureDescriptor *td,
                                      const bs_core_texture_desc_t *desc,
                                      int override_storage,
                                      MTLStorageMode forced_storage,
                                      MTLHazardTrackingMode hazard_mode,
                                      int *out_is_memoryless) {
    if (override_storage) {
        td.storageMode        = forced_storage;
        td.hazardTrackingMode = hazard_mode;
        return;
    }
    int is_depth        = fmt_is_depth(td.pixelFormat);
    int is_int_msaa     = (desc->sample_count > 1u && core_resource_fmt_is_integer(td.pixelFormat));
    int can_memoryless  = (td.textureType == MTLTextureType2D ||
                           td.textureType == MTLTextureType2DMultisample ||
                           td.textureType == MTLTextureType2DArray ||
                           td.textureType == MTLTextureType2DMultisampleArray);
    int want_memoryless = (can_memoryless && (desc->usage_flags & 32u) != 0u &&
                           (desc->usage_flags & 2u) != 0u && !is_int_msaa);
    int want_shared     = (!is_depth && desc->sample_count <= 1u && !want_memoryless &&
                           ((desc->usage_flags & 8u) != 0u));
    td.storageMode = want_memoryless ? MTLStorageModeMemoryless
                   : want_shared     ? MTLStorageModeShared : MTLStorageModePrivate;
    if (out_is_memoryless) *out_is_memoryless = want_memoryless;
}

MTLTextureDescriptor * NS_RETURNS_RETAINED core_resource_new_tex_desc(
    const bs_core_texture_desc_t *desc,
    int override_storage,
    MTLStorageMode forced_storage,
    MTLHazardTrackingMode hazard_mode,
    uint32_t hw_features,
    int *out_is_memoryless) {
    if (out_is_memoryless) *out_is_memoryless = 0;
    if (!desc || core_resource_fmt_is_rgb_texbuf_only((MTLPixelFormat)desc->pixel_format)) return nil;
    MTLTextureDescriptor *td = [[MTLTextureDescriptor alloc] init];
    if (!td) return nil;
    uint32_t tex_type = (desc->usage_flags >> 8) & 0xFu;
    uint32_t layers   = (desc->usage_flags >> 16) & 0xFFFFu;
    fmt_configure_tex_type(td, desc->sample_count, tex_type, layers);
    td.pixelFormat      = (MTLPixelFormat)desc->pixel_format;
    td.width            = desc->width;
    td.height           = desc->height;
    td.mipmapLevelCount = (desc->mip_levels > 0u) ? desc->mip_levels : 1u;
    td.sampleCount      = (desc->sample_count > 0u) ? desc->sample_count : 1u;
    fmt_configure_tex_storage(td, desc, override_storage, forced_storage, hazard_mode, out_is_memoryless);
    td.usage = core_resource_map_tex_usage(desc->usage_flags, td.pixelFormat);
    if (desc->usage_flags & BS_CORE_TEX_USAGE_SWIZZLE_BGRA) {
        td.swizzle = MTLTextureSwizzleChannelsMake(MTLTextureSwizzleBlue, MTLTextureSwizzleGreen,
                                                   MTLTextureSwizzleRed, MTLTextureSwizzleAlpha);
        td.usage &= ~(MTLTextureUsageRenderTarget | MTLTextureUsageShaderWrite);
    }
    if ((desc->usage_flags & BS_CORE_TEX_USAGE_NO_GPU_OPT) != 0u &&
        td.storageMode != MTLStorageModeMemoryless) {
        td.allowGPUOptimizedContents = NO;
    }
    if (desc->sample_count > 1u && core_resource_fmt_is_integer(td.pixelFormat)) {
        td.usage |= MTLTextureUsageShaderRead;
    }
    if ((desc->usage_flags & BS_CORE_TEX_USAGE_LOSSY) != 0u &&
        (hw_features & BS_CORE_HW_FEAT_LOSSY_COMPRESSION) != 0u &&
        td.storageMode == MTLStorageModePrivate &&
        td.allowGPUOptimizedContents == YES &&
        (td.usage & (MTLTextureUsageShaderWrite | MTLTextureUsagePixelFormatView | MTLTextureUsageShaderAtomic)) == 0 &&
        td.textureType != MTLTextureType1D && td.textureType != MTLTextureType1DArray &&
        td.textureType != MTLTextureTypeTextureBuffer &&
        core_resource_fmt_supports_lossy(td.pixelFormat)) {
        td.compressionType = MTLTextureCompressionTypeLossy;
    }
    return td;
}

uint32_t core_resource_tex_slice_count(id<MTLTexture> tex, uint32_t mip) {
    if (!tex) return 1u;
    if (tex.textureType == MTLTextureType3D) {
        NSUInteger d = tex.depth >> mip;
        return (d > 1u) ? (uint32_t)d : 1u;
    }
    int is_cube = (tex.textureType == MTLTextureTypeCube || tex.textureType == MTLTextureTypeCubeArray);
    NSUInteger cnt = (tex.arrayLength ? tex.arrayLength : 1u) * (is_cube ? 6u : 1u);
    return (cnt > 1u) ? (uint32_t)cnt : 1u;
}

uint64_t core_resource_tex_est_bytes(MTLTextureDescriptor *td) {
    if (!td || td.storageMode == MTLStorageModeMemoryless) return 0ull;
    uint32_t bb = 0u, bw = 1u, bh = 1u;
    core_resource_fmt_block_info(td.pixelFormat, &bb, &bw, &bh);
    if (bb == 0u) {
        bb = (td.pixelFormat == MTLPixelFormatDepth32Float_Stencil8 ||
              td.pixelFormat == MTLPixelFormatX32_Stencil8) ? 8u : 4u;
    }
    uint64_t slices = td.arrayLength ? (uint64_t)td.arrayLength : 1ull;
    if (td.textureType == MTLTextureTypeCube || td.textureType == MTLTextureTypeCubeArray) {
        if (__builtin_mul_overflow(slices, 6ull, &slices)) return UINT64_MAX;
    }
    uint64_t samples = td.sampleCount ? (uint64_t)td.sampleCount : 1ull;
    uint32_t mips    = td.mipmapLevelCount ? (uint32_t)td.mipmapLevelCount : 1u;
    int      is_3d   = (td.textureType == MTLTextureType3D) ? 1 : 0;
    uint64_t per_sl  = 0ull;
    for (uint32_t m = 0u; m < mips && m < 32u; m++) {
        uint64_t mw = (uint64_t)td.width  >> m; if (mw == 0ull) mw = 1ull;
        uint64_t mh = (uint64_t)td.height >> m; if (mh == 0ull) mh = 1ull;
        uint64_t md = is_3d ? ((uint64_t)td.depth >> m) : 1ull; if (md == 0ull) md = 1ull;
        uint64_t bx = (mw + (uint64_t)bw - 1ull) / (uint64_t)bw;
        uint64_t by = (mh + (uint64_t)bh - 1ull) / (uint64_t)bh;
        uint64_t lv = 0ull;
        if (__builtin_mul_overflow(bx, by, &lv) ||
            __builtin_mul_overflow(lv, (uint64_t)bb, &lv) ||
            __builtin_mul_overflow(lv, md, &lv) ||
            __builtin_add_overflow(per_sl, lv, &per_sl)) {
            return UINT64_MAX;
        }
    }
    uint64_t total = 0ull;
    if (__builtin_mul_overflow(per_sl, slices, &total) ||
        __builtin_mul_overflow(total, samples, &total)) {
        return UINT64_MAX;
    }
    return total;
}

uint32_t core_resource_fmt_strip_srgb(uint32_t mtl_fmt) {
    struct srgb_pair {
        MTLPixelFormat srgb;
        MTLPixelFormat lin;
    };
    static constexpr struct srgb_pair kSrgbPairs[] = {
        { MTLPixelFormatR8Unorm_sRGB,       MTLPixelFormatR8Unorm       },
        { MTLPixelFormatRG8Unorm_sRGB,      MTLPixelFormatRG8Unorm      },
        { MTLPixelFormatRGBA8Unorm_sRGB,    MTLPixelFormatRGBA8Unorm    },
        { MTLPixelFormatBGRA8Unorm_sRGB,    MTLPixelFormatBGRA8Unorm    },
        { MTLPixelFormatBC1_RGBA_sRGB,      MTLPixelFormatBC1_RGBA      },
        { MTLPixelFormatBC2_RGBA_sRGB,      MTLPixelFormatBC2_RGBA      },
        { MTLPixelFormatBC3_RGBA_sRGB,      MTLPixelFormatBC3_RGBA      },
        { MTLPixelFormatBC7_RGBAUnorm_sRGB, MTLPixelFormatBC7_RGBAUnorm },
        { MTLPixelFormatEAC_RGBA8_sRGB,     MTLPixelFormatEAC_RGBA8     },
        { MTLPixelFormatETC2_RGB8_sRGB,     MTLPixelFormatETC2_RGB8     },
        { MTLPixelFormatETC2_RGB8A1_sRGB,   MTLPixelFormatETC2_RGB8A1   },
    };
    if ((mtl_fmt >= (uint32_t)MTLPixelFormatASTC_4x4_sRGB &&
         mtl_fmt <= (uint32_t)MTLPixelFormatASTC_6x6_sRGB) ||
        (mtl_fmt >= (uint32_t)MTLPixelFormatASTC_8x5_sRGB &&
         mtl_fmt <= (uint32_t)MTLPixelFormatASTC_12x12_sRGB)) {
        return mtl_fmt + 18u;
    }
    MTLPixelFormat f = (MTLPixelFormat)mtl_fmt;
    for (size_t i = 0u; i < sizeof(kSrgbPairs) / sizeof(kSrgbPairs[0]); i++) {
        if (kSrgbPairs[i].srgb == f) return (uint32_t)kSrgbPairs[i].lin;
    }
    return mtl_fmt;
}

typedef struct core_apple_family_profile {
    uint32_t max_arg_buf_binds;
    uint32_t max_arg_tex_binds;
    uint32_t max_arg_smp_binds;
    uint32_t max_vtx_attrs;
    uint32_t max_vtx_buf_layouts;
    uint32_t max_color_atts;
    uint32_t max_color_bpp_per_sample;
    uint32_t max_tile_mem_bytes;
    uint32_t max_visibility_query_bytes;
    uint32_t max_viewports;
    uint32_t max_tex_dim_2d;
    uint32_t max_tex_dim_3d;
    uint32_t max_tex_array_layers;
} core_apple_family_profile_t;

/* Single-source Apple GPU Feature Set table (MTLGPUFamilyApple1..Apple11). */
static constexpr MTLGPUFamily kCoreAppleFamilies[11] = {
    MTLGPUFamilyApple1,  MTLGPUFamilyApple2,  MTLGPUFamilyApple3,  MTLGPUFamilyApple4,
    MTLGPUFamilyApple5,  MTLGPUFamilyApple6,  MTLGPUFamilyApple7,  MTLGPUFamilyApple8,
    MTLGPUFamilyApple9,  MTLGPUFamilyApple10, MTLGPUFamilyApple11,
};

static constexpr core_apple_family_profile_t kCoreAppleProfiles[11] = {
    /* Apple1  */ { 31u,  31u, 16u, 31u, 31u, 4u,  16u,     0u,  65536u,  1u,  8192u, 2048u, 2048u },
    /* Apple2  */ { 31u,  31u, 16u, 31u, 31u, 8u,  32u,     0u,  65536u,  1u,  8192u, 2048u, 2048u },
    /* Apple3  */ { 31u,  96u, 16u, 31u, 31u, 8u,  32u, 16384u,  65536u,  1u, 16384u, 2048u, 2048u },
    /* Apple4  */ { 31u,  96u, 16u, 31u, 31u, 8u,  64u, 32768u,  65536u,  1u, 16384u, 2048u, 2048u },
    /* Apple5  */ { 31u, 128u, 16u, 31u, 31u, 8u,  64u, 32768u,  65536u, 16u, 16384u, 2048u, 2048u },
    /* Apple6  */ { 31u, 128u, 16u, 31u, 31u, 8u,  64u, 32768u,  65536u, 16u, 16384u, 2048u, 2048u },
    /* Apple7  */ { 31u, 128u, 16u, 31u, 31u, 8u,  64u, 32768u,  65536u, 16u, 16384u, 2048u, 2048u },
    /* Apple8  */ { 31u, 128u, 16u, 31u, 31u, 8u,  64u, 32768u,  65536u, 16u, 16384u, 2048u, 2048u },
    /* Apple9  */ { 31u, 128u, 16u, 31u, 31u, 8u, 128u, 32768u, 262144u, 16u, 16384u, 2048u, 2048u },
    /* Apple10 */ { 31u, 128u, 16u, 31u, 31u, 8u, 128u, 32768u, 262144u, 16u, 32768u, 2048u, 2048u },
    /* Apple11 */ { 31u, 128u, 16u, 31u, 31u, 8u, 128u, 32768u, 262144u, 16u, 32768u, 2048u, 2048u },
};

static uint32_t core_probe_hw_features(id<MTLDevice> dev, uint32_t family) {
    uint32_t hf = (family >= 4u) ? BS_CORE_HW_FEAT_IMAGEBLOCKS : 0u;
    if (family >= 7u)                               hf |= BS_CORE_HW_FEAT_ALPHA0_BORDER_ERRATA | BS_CORE_HW_FEAT_ATOMIC_FLOAT;
    if (family >= 8u)                               hf |= BS_CORE_HW_FEAT_ATOMIC_U64_MINMAX | BS_CORE_HW_FEAT_LOSSY_COMPRESSION;
    if ([dev supports32BitFloatFiltering])          hf |= BS_CORE_HW_FEAT_32BIT_FLOAT_FILTER;
    if ([dev supports32BitMSAA])                    hf |= BS_CORE_HW_FEAT_32BIT_MSAA;
    if ([dev supportsBCTextureCompression])         hf |= BS_CORE_HW_FEAT_BC_COMPRESSION;
    if ([dev supportsQueryTextureLOD])              hf |= BS_CORE_HW_FEAT_QUERY_TEX_LOD;
    if ([dev supportsPullModelInterpolation])       hf |= BS_CORE_HW_FEAT_PULL_MODEL_INTERP;
    if ([dev supportsShaderBarycentricCoordinates]) hf |= BS_CORE_HW_FEAT_BARYCENTRIC_COORDS;
    if ([dev supportsFunctionPointers])             hf |= BS_CORE_HW_FEAT_FUNC_PTRS;
    if ([dev supportsFunctionPointersFromRender])   hf |= BS_CORE_HW_FEAT_FUNC_PTRS_RENDER;
    if ([dev supportsRaytracingFromRender])         hf |= BS_CORE_HW_FEAT_RT_FROM_RENDER;
    if ([dev supportsPrimitiveMotionBlur])          hf |= BS_CORE_HW_FEAT_PRIM_MOTION_BLUR;
    if ([dev supportsDynamicLibraries])             hf |= BS_CORE_HW_FEAT_DYN_LIBS;
    if ([dev supportsRenderDynamicLibraries])       hf |= BS_CORE_HW_FEAT_DYN_LIBS_RENDER;
    if (@available(macOS 26.4, *)) {
        if ([dev supportsPlacementSparse])          hf |= BS_CORE_HW_FEAT_PLACEMENT_SPARSE;
    }
    return hf;
}

void core_resource_populate_hw_scope(id<MTLDevice> dev, bs_core_caps_t *caps) {
    if (!dev || !caps) return;
    uint32_t family = 0u;
    for (uint32_t i = 0u; i < 11u; i++) {
        if ([dev supportsFamily:kCoreAppleFamilies[i]]) family = i + 1u;
    }
    caps->gpu_family = family;
    uint32_t idx = (family > 0u) ? ((family <= 11u) ? (family - 1u) : 10u) : 6u;
    const core_apple_family_profile_t *p = &kCoreAppleProfiles[idx];
    bs_core_hw_scope_t *hs = &caps->hw_scope;
    hs->max_arg_buf_binds        = p->max_arg_buf_binds;
    hs->max_arg_tex_binds        = p->max_arg_tex_binds;
    hs->max_arg_smp_binds        = p->max_arg_smp_binds;
    hs->max_vtx_attrs            = p->max_vtx_attrs;
    hs->max_vtx_buf_layouts      = p->max_vtx_buf_layouts;
    hs->max_color_atts           = p->max_color_atts;
    hs->max_color_bpp_per_sample = p->max_color_bpp_per_sample;
    hs->max_tile_mem_bytes         = p->max_tile_mem_bytes;
    hs->max_visibility_query_bytes = p->max_visibility_query_bytes;
    hs->max_viewports              = p->max_viewports;
    hs->max_tex_dim_2d           = p->max_tex_dim_2d;
    hs->max_tex_dim_3d           = p->max_tex_dim_3d;
    hs->max_tex_array_layers     = p->max_tex_array_layers;
    hs->max_argbuf_samplers      = (uint32_t)[dev maxArgumentBufferSamplerCount];
    hs->max_tg_mem_bytes         = (uint32_t)[dev maxThreadgroupMemoryLength];
    MTLSize tg = [dev maxThreadsPerThreadgroup];
    hs->max_threads_per_tg[0]    = (uint32_t)tg.width;
    hs->max_threads_per_tg[1]    = (uint32_t)tg.height;
    hs->max_threads_per_tg[2]    = (uint32_t)tg.depth;
    hs->read_write_tex_tier      = (uint32_t)[dev readWriteTextureSupport];
    hs->arg_buf_tier             = ([dev argumentBuffersSupport] >= MTLArgumentBuffersTier2) ? 2u : 1u;
    hs->max_buffer_bytes         = (uint64_t)[dev maxBufferLength];
    hs->recommended_working_set  = (uint64_t)[dev recommendedMaxWorkingSetSize];
    if (hs->max_tile_mem_bytes > 0u && hs->max_tg_mem_bytes > hs->max_tile_mem_bytes) {
        hs->max_tile_mem_bytes = hs->max_tg_mem_bytes;
    }

    caps->max_arg_buf_slots = hs->max_arg_buf_binds;
    caps->hw_features       = core_probe_hw_features(dev, family);
    caps->flags = BS_CORE_CAP_METAL4 | BS_CORE_CAP_BINDLESS | BS_CORE_CAP_FLIP |
                  BS_CORE_CAP_PARALLEL_ENC | BS_CORE_CAP_PLACEMENT_HEAP;
    if (@available(macOS 26.0, *)) {
        caps->flags |= BS_CORE_CAP_VIEW_POOL | BS_CORE_CAP_SPEC_CONST | BS_CORE_CAP_SHADER_LOG |
                       BS_CORE_CAP_BINARY_LINKING | BS_CORE_CAP_OCCLUSION_QUERY |
                       BS_CORE_CAP_ASYNC_COMPUTE_QUEUE;
    }
    if ((caps->hw_features & BS_CORE_HW_FEAT_IMAGEBLOCKS) != 0u) caps->flags |= BS_CORE_CAP_TILE_SHADERS;
    if ((caps->hw_features & BS_CORE_HW_FEAT_PLACEMENT_SPARSE) != 0u || family >= 6u) {
        caps->flags |= BS_CORE_CAP_SPARSE_RESOURCES;
    }
    if (@available(macOS 27.0, *)) {
        caps->flags |= BS_CORE_CAP_METAL4_1;
        if (family >= 11u) caps->flags |= BS_CORE_CAP_RGB_TEXBUF | BS_CORE_CAP_TEX_VIEW_MIN_LOD;
    }
    if ([dev supportsVertexAmplificationCount:2])             caps->flags |= BS_CORE_CAP_MULTIVIEW;
    if ([dev supportsRasterizationRateMapWithLayerCount:1])   caps->flags |= BS_CORE_CAP_VRS;
    if ([dev supportsRaytracing])                             caps->flags |= BS_CORE_CAP_RT;
    if (family >= 7u)                                         caps->flags |= BS_CORE_CAP_MESH;
}

static uint32_t core_fmt_clamp_u32(uint32_t cur, uint32_t lim) {
    return (lim > 0u && lim < cur) ? lim : cur;
}

static uint64_t core_fmt_clamp_u64(uint64_t cur, uint64_t lim) {
    return (lim > 0ull && lim < cur) ? lim : cur;
}

typedef struct core_temper_fence_map {
    bs_temper_feature_t feat;
    uint32_t            core_bit;
    uint8_t             in_hw_features; /* 0 = caps->flags, 1 = caps->hw_features */
} core_temper_fence_map_t;

static constexpr core_temper_fence_map_t kCoreTemperFenceMap[] = {
    { BS_TEMPER_FEAT_RAYTRACING_API,      BS_CORE_CAP_RT,                       0u },
    { BS_TEMPER_FEAT_MESH_SHADERS,        BS_CORE_CAP_MESH,                     0u },
    { BS_TEMPER_FEAT_TENSOR_NEURAL,       BS_CORE_CAP_TENSOR,                   0u },
    { BS_TEMPER_FEAT_SPARSE_RESOURCES,    BS_CORE_CAP_SPARSE_RESOURCES,         0u },
    { BS_TEMPER_FEAT_TILE_SHADERS,        BS_CORE_CAP_TILE_SHADERS,             0u },
    { BS_TEMPER_FEAT_VRS,                 BS_CORE_CAP_VRS,                      0u },
    { BS_TEMPER_FEAT_MULTIVIEW,           BS_CORE_CAP_MULTIVIEW,                0u },
    { BS_TEMPER_FEAT_RGB_TEXBUF,          BS_CORE_CAP_RGB_TEXBUF,               0u },
    { BS_TEMPER_FEAT_METAL4_1,            BS_CORE_CAP_METAL4_1,                 0u },
    { BS_TEMPER_FEAT_RT_FROM_RENDER,      BS_CORE_HW_FEAT_RT_FROM_RENDER,       1u },
    { BS_TEMPER_FEAT_PLACEMENT_SPARSE,    BS_CORE_HW_FEAT_PLACEMENT_SPARSE,     1u },
    { BS_TEMPER_FEAT_IMAGEBLOCKS,         BS_CORE_HW_FEAT_IMAGEBLOCKS,          1u },
    { BS_TEMPER_FEAT_BC_COMPRESSION,      BS_CORE_HW_FEAT_BC_COMPRESSION,       1u },
    { BS_TEMPER_FEAT_FLOAT32_FILTER,      BS_CORE_HW_FEAT_32BIT_FLOAT_FILTER,   1u },
    { BS_TEMPER_FEAT_FLOAT32_MSAA,        BS_CORE_HW_FEAT_32BIT_MSAA,           1u },
    { BS_TEMPER_FEAT_BARYCENTRICS,        BS_CORE_HW_FEAT_BARYCENTRIC_COORDS,   1u },
    { BS_TEMPER_FEAT_PULL_MODEL_INTERP,   BS_CORE_HW_FEAT_PULL_MODEL_INTERP,    1u },
    { BS_TEMPER_FEAT_FUNC_PTRS,           BS_CORE_HW_FEAT_FUNC_PTRS,            1u },
    { BS_TEMPER_FEAT_DYN_LIBS,            BS_CORE_HW_FEAT_DYN_LIBS,             1u },
    { BS_TEMPER_FEAT_ATOMIC_FLOAT,        BS_CORE_HW_FEAT_ATOMIC_FLOAT,         1u },
    { BS_TEMPER_FEAT_ATOMIC_U64_MINMAX,   BS_CORE_HW_FEAT_ATOMIC_U64_MINMAX,    1u },
    { BS_TEMPER_FEAT_ALPHA0_BORDER_ERRATA,BS_CORE_HW_FEAT_ALPHA0_BORDER_ERRATA, 1u },
    { BS_TEMPER_FEAT_LOSSY_COMPRESSION,   BS_CORE_HW_FEAT_LOSSY_COMPRESSION,    1u },
};

void core_resource_clamp_caps_for_temper(bs_core_caps_t *caps, const bs_temper_profile_t *p) {
    if (!caps || !p) return;
    caps->gpu_family = core_fmt_clamp_u32(caps->gpu_family, p->apple_gpu_family);
    bs_core_hw_scope_t *hs = &caps->hw_scope;
    hs->max_buffer_bytes           = core_fmt_clamp_u64(hs->max_buffer_bytes, p->max_buffer_bytes);
    hs->recommended_working_set    = core_fmt_clamp_u64(hs->recommended_working_set, p->recommended_working_set);
    hs->max_tex_dim_2d             = core_fmt_clamp_u32(hs->max_tex_dim_2d, p->max_tex_dim_2d);
    hs->max_tex_dim_3d             = core_fmt_clamp_u32(hs->max_tex_dim_3d, p->max_tex_dim_3d);
    hs->max_tex_array_layers       = core_fmt_clamp_u32(hs->max_tex_array_layers, p->max_tex_array_layers);
    hs->max_color_atts             = core_fmt_clamp_u32(hs->max_color_atts, p->max_color_atts);
    hs->max_color_bpp_per_sample   = core_fmt_clamp_u32(hs->max_color_bpp_per_sample, p->max_color_bpp_per_sample);
    hs->max_tile_mem_bytes         = core_fmt_clamp_u32(hs->max_tile_mem_bytes, p->max_tile_mem_bytes);
    hs->max_tg_mem_bytes           = core_fmt_clamp_u32(hs->max_tg_mem_bytes, p->max_tg_mem_bytes);
    hs->max_visibility_query_bytes = core_fmt_clamp_u32(hs->max_visibility_query_bytes, p->max_visibility_query_bytes);
    hs->max_viewports              = core_fmt_clamp_u32(hs->max_viewports, p->max_viewports);
    hs->max_arg_buf_binds          = core_fmt_clamp_u32(hs->max_arg_buf_binds, p->max_arg_buf_binds);
    hs->max_arg_tex_binds          = core_fmt_clamp_u32(hs->max_arg_tex_binds, p->max_arg_tex_binds);
    hs->max_arg_smp_binds          = core_fmt_clamp_u32(hs->max_arg_smp_binds, p->max_arg_smp_binds);
    hs->max_vtx_attrs              = core_fmt_clamp_u32(hs->max_vtx_attrs, p->max_vtx_attrs);
    hs->max_vtx_buf_layouts        = core_fmt_clamp_u32(hs->max_vtx_buf_layouts, p->max_vtx_buf_layouts);
    hs->max_argbuf_samplers        = core_fmt_clamp_u32(hs->max_argbuf_samplers, p->max_argbuf_samplers);
    caps->max_arg_buf_slots        = hs->max_arg_buf_binds;

    uint64_t enabled = p->hw_features | p->sw_emul_features;
    uint32_t flags   = __atomic_load_n(&caps->flags, __ATOMIC_ACQUIRE);
    size_t n = sizeof(kCoreTemperFenceMap) / sizeof(kCoreTemperFenceMap[0]);
    for (size_t i = 0u; i < n; i++) {
        if ((enabled & BS_TEMPER_FEAT_BIT(kCoreTemperFenceMap[i].feat)) != 0ull) continue;
        if (kCoreTemperFenceMap[i].in_hw_features) {
            caps->hw_features &= ~kCoreTemperFenceMap[i].core_bit;
        } else {
            flags &= ~kCoreTemperFenceMap[i].core_bit;
        }
    }
    if ((flags & BS_CORE_CAP_TENSOR) == 0u) hs->max_tensor_rank = 0u;
    __atomic_store_n(&caps->flags, flags, __ATOMIC_RELEASE);
}

int core_resource_tex_dims_fit(const bs_core_hw_scope_t *hs,
                               const bs_core_texture_desc_t *desc,
                               uint32_t *out_limit) {
    if (!hs || !desc) return 0;
    uint32_t tex_type = (desc->usage_flags >> 8) & 0xFu;
    uint32_t layers   = (desc->usage_flags >> 16) & 0xFFFFu;
    if (tex_type == 3u) {
        uint32_t d = layers ? layers : 1u;
        if (hs->max_tex_dim_3d > 0u &&
            (desc->width > hs->max_tex_dim_3d ||
             desc->height > hs->max_tex_dim_3d ||
             d > hs->max_tex_dim_3d)) {
            if (out_limit) *out_limit = hs->max_tex_dim_3d;
            return 0;
        }
        return 1;
    }
    if (hs->max_tex_dim_2d > 0u &&
        (desc->width > hs->max_tex_dim_2d || desc->height > hs->max_tex_dim_2d)) {
        if (out_limit) *out_limit = hs->max_tex_dim_2d;
        return 0;
    }
    if (hs->max_tex_array_layers > 0u && layers > hs->max_tex_array_layers) {
        if (out_limit) *out_limit = hs->max_tex_array_layers;
        return 0;
    }
    return 1;
}
