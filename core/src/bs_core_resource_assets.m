/*
 * Blacksmith/core/src/bs_core_resource_assets.m
 * Core Lane 2 (core_resource, Layer 2.1d): plain Objective-C (-std=c23 -fno-objc-arc, zero C++).
 *
 * Owns synchronous Metal asset creation & pools behind Option A handles:
 *   - MTLBuffer (shared + mmap no-copy import), MTLTexture (2D/3D/Cube/Array/IOSurface/BufTex/View)
 *   - MTLSamplerState, MTLTextureViewPool (bs_view_pool_id), MTLRasterizationRateMap (bs_rate_map_id)
 */
#include "bs_core_resource_internal.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#include "bs_bellows_lock.h"
#include <math.h>
#include <stddef.h>
#include <stdint.h>

struct core_view_pool_entry {
    bs_lock_t              lock;
    id<MTLTextureViewPool> pool;
    uint32_t               gen;
    uint32_t               view_count;
};

struct core_rate_map_entry {
    bs_lock_t                   lock;
    id<MTLRasterizationRateMap> rm;
    uint32_t                    gen;
};

struct core_res_assets {
    core_slot_pool_t view_pools;
    core_slot_pool_t rate_maps;
};

/* ============================================================================
 * Lifecycle
 * ============================================================================ */

core_res_assets_t *core_res_assets_create(void) {
    core_res_assets_t *a = (core_res_assets_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*a));
    if (!a) return NULL;
    core_slot_pool_init(&a->view_pools, (uint32_t)sizeof(struct core_view_pool_entry), 6u, BS_CORE_SLOT_VIEW_POOL);
    core_slot_pool_init(&a->rate_maps,  (uint32_t)sizeof(struct core_rate_map_entry),  6u, BS_CORE_SLOT_RATE_MAP);
    return a;
}

void core_res_assets_destroy(bs_core_res_t *res, core_res_assets_t *a) {
    if (!a) return;
    @autoreleasepool {
        uint32_t rm_hw = core_slot_pool_high_water(&a->rate_maps);
        for (uint32_t i = 1u; i < rm_hw; i++) {
            struct core_rate_map_entry *re =
                (struct core_rate_map_entry *)core_slot_pool_at(&a->rate_maps, i);
            if (!re) continue;
            bs_lock_lock(&re->lock);
            id<MTLRasterizationRateMap> rm = re->rm;
            re->rm = nil;
            bs_lock_unlock(&re->lock);
            if (rm) {
                core_resource_release_on_teardown(res, BS_CORE_SLOT_RATE_MAP, rm);
                [rm release];
            }
        }
        uint32_t vp_hw = core_slot_pool_high_water(&a->view_pools);
        for (uint32_t i = 1u; i < vp_hw; i++) {
            struct core_view_pool_entry *ve =
                (struct core_view_pool_entry *)core_slot_pool_at(&a->view_pools, i);
            if (!ve) continue;
            bs_lock_lock(&ve->lock);
            id<MTLTextureViewPool> vp = ve->pool;
            ve->pool       = nil;
            ve->view_count = 0u;
            bs_lock_unlock(&ve->lock);
            if (vp) {
                core_resource_release_on_teardown(res, BS_CORE_SLOT_VIEW_POOL, vp);
                [vp release];
            }
        }
    }
    core_slot_pool_destroy(&a->rate_maps);
    core_slot_pool_destroy(&a->view_pools);
    bs_mem_host_free(NULL, a);
}

/* ============================================================================
 * Buffers & Shared-Memory Import
 * ============================================================================ */

static uint64_t assets_max_buf_bytes(const bs_core_res_t *res, id<MTLDevice> dev) {
    bs_core_caps_t caps;
    core_res_slots_get_caps(res, &caps);
    uint64_t lim = caps.hw_scope.max_buffer_bytes;
    uint64_t dev_max = (uint64_t)[dev maxBufferLength];
    if (lim == 0ull || (dev_max > 0ull && lim > dev_max)) lim = dev_max;
    return lim;
}

static uint64_t assets_working_set_bytes(const bs_core_res_t *res, id<MTLDevice> dev) {
    bs_core_caps_t caps;
    core_res_slots_get_caps(res, &caps);
    uint64_t lim = caps.hw_scope.recommended_working_set;
    uint64_t dev_lim = (uint64_t)[dev recommendedMaxWorkingSetSize];
    if (lim == 0ull || (dev_lim > 0ull && lim > dev_lim)) lim = dev_lim;
    return lim;
}

static int assets_check_tex_bounds(const bs_core_res_t *res, const bs_core_texture_desc_t *desc,
                                   const char *op) {
    bs_core_caps_t caps;
    core_res_slots_get_caps(res, &caps);
    uint32_t lim_dim = 0u;
    if (!core_resource_tex_dims_fit(&caps.hw_scope, desc, &lim_dim)) {
        uint32_t dims = ((desc->width & 0xFFFFu) << 16) | (desc->height & 0xFFFFu);
        bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_WARN,
                         "temper_tex_limit", op, dims, desc->pixel_format,
                         BS_NIB_FMT_U32, "max_dim", lim_dim);
        return 0;
    }
    return 1;
}

bs_buf_id core_res_assets_vt_create_buf(bs_core_res_t *res, uint64_t byte_size,
                                        const void *init_data, uint32_t init_len) {
    bs_buf_id invalid = { 0ull };
    id<MTLDevice> dev = core_res_device(res);
    if (byte_size == 0ull) {
        core_res_report_zero_dim(res, 0, 0u, 0u, __func__);
        return invalid;
    }
    if (!dev) return invalid;
    uint64_t max_buf = assets_max_buf_bytes(res, dev);
    if (byte_size > max_buf) {
        bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_WARN,
                         "temper_buf_limit", __func__,
                         (uint32_t)(byte_size > UINT32_MAX ? UINT32_MAX : byte_size), 0u,
                         BS_NIB_FMT_U32, "max_buf",
                         (uint32_t)(max_buf > UINT32_MAX ? UINT32_MAX : max_buf));
        return invalid;
    }
    if (byte_size >= (16ull << 20)) {
        uint64_t budget = assets_working_set_bytes(res, dev);
        uint64_t usage  = (uint64_t)[dev currentAllocatedSize];
        if (budget > 0ull && (usage >= budget || byte_size > budget - usage)) {
            bs_core_sync_t *sync = core_res_sync(res);
            if (sync) {
                core_resource_reap_retired(res, core_sync_live_done_serial(sync));
                core_resource_commit_residency_if_dirty(res);
                usage = (uint64_t)[dev currentAllocatedSize];
            }
            if (usage >= budget || byte_size > budget - usage) return invalid;
        }
    }

    id<MTLBuffer> buf = nil;
    @autoreleasepool {
        buf = [dev newBufferWithLength:(NSUInteger)byte_size options:MTLResourceStorageModeShared];
    }
    if (!buf) {
        bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_ERROR,
                         "buf_alloc_fail", __func__, 0u, 0u,
                         BS_NIB_FMT_U32, "bytes", (uint32_t)byte_size);
        return invalid;
    }
    if (init_data && init_len > 0u) {
        uint64_t n = ((uint64_t)init_len <= byte_size) ? (uint64_t)init_len : byte_size;
        (void)bs_mem_copy(NULL, core_resource_buf_contents(buf), byte_size, init_data, n);
    }
    bs_buf_id bid = core_resource_install_buf(res, buf);
    [buf release];
    return bid;
}

int core_res_assets_vt_update_buf(bs_core_res_t *res, bs_buf_id buf_id,
                                  uint32_t dst_offset, const void *src_data,
                                  uint32_t byte_size) {
    if (!res || !src_data || byte_size == 0u) return BS_CORE_ERR_INVALID;
    void *cpu = NULL;
    uint64_t len = 0ull;
    id<MTLBuffer> buf = core_resource_copy_buf_mapped(res, buf_id, &cpu, &len);
    if (!buf || !cpu) {
        [buf release];
        return BS_CORE_ERR_INVALID;
    }
    if ((uint64_t)dst_offset + (uint64_t)byte_size > len) {
        [buf release];
        return BS_CORE_ERR_INVALID;
    }
    (void)bs_mem_copy(NULL, (uint8_t *)cpu + dst_offset,
                      len - (uint64_t)dst_offset, src_data, byte_size);
    [buf release];
    return BS_CORE_OK;
}

bs_buf_id core_res_assets_vt_import_shared_buf(bs_core_res_t *res, const char *path,
                                               uint64_t byte_size, uint32_t unlink_fd) {
    bs_buf_id invalid = { 0ull };
    id<MTLDevice> dev = core_res_device(res);
    if (!dev || !path || path[0] == '\0' || byte_size == 0ull) return invalid;

    uint64_t aligned64 = (byte_size + 16383ull) & ~16383ull;
    if (aligned64 == 0ull || aligned64 < byte_size || aligned64 > assets_max_buf_bytes(res, dev)) {
        return invalid;
    }
    size_t aligned_len = (size_t)aligned64;

    char safe_path[256];
    (void)bs_mem_zero(NULL, safe_path, sizeof(safe_path));
    size_t plen = 0u;
    while (plen + 1u < sizeof(safe_path) && path[plen] != '\0') plen++;
    if (plen == 0u) return invalid;
    (void)bs_mem_copy(NULL, safe_path, sizeof(safe_path), path, plen);

    id<MTLBuffer> buf = nil;
    @autoreleasepool {
        void *ptr = bs_os_map_shared_file(safe_path, aligned_len, unlink_fd ? 1 : 0);
        if (!ptr) return invalid;
        buf = [dev newBufferWithBytesNoCopy:ptr
                                     length:(NSUInteger)aligned_len
                                    options:MTLResourceStorageModeShared
                                deallocator:^(void *pointer, NSUInteger length) {
                                    bs_os_unmap(pointer, (size_t)length);
                                }];
        if (!buf) {
            bs_os_unmap(ptr, aligned_len);
            return invalid;
        }
    }
    bs_buf_id bid = core_resource_install_buf(res, buf);
    [buf release];
    return bid;
}

bs_buf_id core_res_assets_vt_create_buf_nocopy(bs_core_res_t *res, void *host_ptr,
                                               uint64_t byte_size) {
    bs_buf_id invalid = { 0ull };
    id<MTLDevice> dev = core_res_device(res);
    if (!dev || !host_ptr || byte_size == 0ull) return invalid;
    if (((uintptr_t)host_ptr & 16383u) != 0u) return invalid;
    if (byte_size > UINT64_MAX - 16383ull) return invalid;

    uint64_t aligned64 = (byte_size + 16383ull) & ~16383ull;
    if (aligned64 == 0ull || aligned64 > assets_max_buf_bytes(res, dev)) return invalid;

    id<MTLBuffer> buf = nil;
    @autoreleasepool {
        buf = [dev newBufferWithBytesNoCopy:host_ptr
                                     length:(NSUInteger)aligned64
                                    options:MTLResourceStorageModeShared
                                deallocator:nil];
    }
    if (!buf) return invalid;
    bs_buf_id bid = core_resource_install_buf(res, buf);
    [buf release];
    return bid;
}

/* ============================================================================
 * Textures, IOSurface Wrap, Buffer-Textures, Texture Views & Samplers
 * ============================================================================ */

bs_tex_id core_res_assets_vt_create_tex(bs_core_res_t *res, const bs_core_texture_desc_t *desc) {
    bs_tex_id invalid = { 0ull };
    id<MTLDevice> dev = core_res_device(res);
    if (desc && (desc->width == 0u || desc->height == 0u)) {
        core_res_report_zero_dim(res, 1, desc->width, desc->height, __func__);
        return invalid;
    }
    if (!dev || !desc) return invalid;
    if (!assets_check_tex_bounds(res, desc, __func__)) return invalid;

    bs_core_caps_t caps;
    core_res_slots_get_caps(res, &caps);
    id<MTLTexture> tex = nil;
    int over_limit = 0;
    @autoreleasepool {
        MTLTextureDescriptor *td = core_resource_new_tex_desc(desc, 0, MTLStorageModePrivate,
                                                              MTLHazardTrackingModeDefault,
                                                              caps.hw_features, NULL);
        if (td) {
            uint64_t est = core_resource_tex_est_bytes(td);
            uint64_t max_single = assets_max_buf_bytes(res, dev);
            if (max_single == 0ull || max_single > (4ull << 30)) max_single = (4ull << 30);
            uint64_t budget = assets_working_set_bytes(res, dev);
            uint64_t usage  = (uint64_t)[dev currentAllocatedSize];
            if (est > max_single ||
                (est >= (16ull << 20) && budget > 0ull && (usage >= budget || est > budget - usage))) {
                over_limit = 1;
            } else {
                tex = [dev newTextureWithDescriptor:td];
            }
            [td release];
        }
    }
    if (over_limit) return invalid;
    if (!tex) {
        uint32_t dims = ((desc->width & 0xFFFFu) << 16) | (desc->height & 0xFFFFu);
        bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_ERROR,
                         "tex_alloc_fail", __func__, desc->pixel_format, 0u,
                         BS_NIB_FMT_U16_PAIR, "dims", dims);
        return invalid;
    }
    bs_tex_id tid = core_resource_install_tex(res, tex);
    [tex release];
    return tid;
}

int core_res_assets_vt_update_tex(bs_core_res_t *res, bs_tex_id tex_id,
                                  const bs_core_upload_tex_desc_t *desc,
                                  const void *src_data, uint32_t byte_size) {
    if (!res || !desc || !src_data || byte_size == 0u || !BS_TEX_ID_IS_VALID(tex_id) ||
        desc->width == 0u || desc->height == 0u || desc->bytes_per_row == 0u) {
        return BS_CORE_ERR_INVALID;
    }
    uint64_t need = 0ull;
    if (__builtin_mul_overflow((uint64_t)desc->bytes_per_row, (uint64_t)desc->height, &need) ||
        need > (uint64_t)byte_size) {
        return BS_CORE_ERR_INVALID;
    }
    id<MTLTexture> tex = core_resource_copy_tex(res, tex_id);
    if (!tex) return BS_CORE_ERR_INVALID;
    if (tex.storageMode == MTLStorageModePrivate || desc->mip_level >= tex.mipmapLevelCount) {
        [tex release];
        return BS_CORE_ERR_INVALID;
    }
    uint32_t mw = (uint32_t)tex.width  >> desc->mip_level; if (mw == 0u) mw = 1u;
    uint32_t mh = (uint32_t)tex.height >> desc->mip_level; if (mh == 0u) mh = 1u;
    if (desc->width > mw || desc->height > mh) {
        [tex release];
        return BS_CORE_ERR_INVALID;
    }
    [tex replaceRegion:MTLRegionMake2D(0, 0, desc->width, desc->height)
           mipmapLevel:desc->mip_level
             withBytes:src_data
           bytesPerRow:desc->bytes_per_row];
    core_resource_tex_mark_written(res, tex_id);
    [tex release];
    return BS_CORE_OK;
}

int core_res_assets_vt_readback_tex_cpu(const bs_core_res_t *res, bs_tex_id tex_id,
                                        uint32_t w, uint32_t h, uint32_t bytes_per_row,
                                        void *dst, uint32_t dst_len) {
    if (!res || !dst || w == 0u || h == 0u || bytes_per_row == 0u || !BS_TEX_ID_IS_VALID(tex_id)) {
        return BS_CORE_ERR_INVALID;
    }
    uint64_t need = 0ull;
    if (__builtin_mul_overflow((uint64_t)bytes_per_row, (uint64_t)h, &need) ||
        need > (uint64_t)dst_len) {
        return BS_CORE_ERR_INVALID;
    }
    id<MTLTexture> tex = core_resource_copy_tex(res, tex_id);
    if (!tex) return BS_CORE_ERR_INVALID;
    if (tex.storageMode == MTLStorageModePrivate || w > (uint32_t)tex.width || h > (uint32_t)tex.height) {
        [tex release];
        return BS_CORE_ERR_INVALID;
    }
    [tex getBytes:dst
      bytesPerRow:bytes_per_row
       fromRegion:MTLRegionMake2D(0, 0, w, h)
      mipmapLevel:0];
    [tex release];
    return BS_CORE_OK;
}

bs_tex_id core_res_assets_vt_create_tex_iosurface(bs_core_res_t *res,
                                                  const bs_core_texture_desc_t *desc,
                                                  void *iosurface_ref) {
    bs_tex_id invalid = { 0ull };
    id<MTLDevice> dev = core_res_device(res);
    if (!dev || !desc || !iosurface_ref || desc->width == 0u || desc->height == 0u) return invalid;

    id<MTLTexture> tex = nil;
    @autoreleasepool {
        MTLTextureDescriptor *td = core_resource_new_tex_desc(desc, 0, MTLStorageModeShared,
                                                              MTLHazardTrackingModeDefault, 0u, NULL);
        if (td) {
            td.storageMode = MTLStorageModeShared;
            tex = [dev newTextureWithDescriptor:td iosurface:(IOSurfaceRef)iosurface_ref plane:0];
            [td release];
        }
    }
    if (!tex) {
        uint32_t dims = ((desc->width & 0xFFFFu) << 16) | (desc->height & 0xFFFFu);
        bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_ERROR,
                         "iosurf_tex_alloc_fail", __func__, desc->pixel_format, 0u,
                         BS_NIB_FMT_U16_PAIR, "dims", dims);
        return invalid;
    }
    bs_tex_id tid = core_resource_install_tex(res, tex);
    [tex release];
    return tid;
}

static int assets_align_up_u64(uint64_t v, uint64_t align, uint64_t *out) {
    if (align == 0ull) return 0;
    uint64_t rem = v % align;
    uint64_t pad = rem ? (align - rem) : 0ull;
    return !__builtin_add_overflow(v, pad, out);
}

static uint64_t assets_align_down_u64(uint64_t v, uint64_t align) {
    return align ? ((v / align) * align) : v;
}

static int assets_calc_buf_tex_bpr(bs_nibbler_t *nib, id<MTLDevice> dev, id<MTLBuffer> buf,
                                   MTLTextureDescriptor *td, uint32_t byte_offset,
                                   NSUInteger *out_bpr) {
    uint32_t bpp32 = 0u, bw = 1u;
    core_resource_fmt_block_info(td.pixelFormat, &bpp32, &bw, NULL);
    NSUInteger bpp   = (bpp32 > 0u && bw == 1u) ? (NSUInteger)bpp32 : 4u;
    NSUInteger align = [dev minimumTextureBufferAlignmentForPixelFormat:td.pixelFormat];
    if (align == 0u) return 0;
    if ((uint64_t)byte_offset >= (uint64_t)buf.length) return 0;
    if (((uint64_t)byte_offset % (uint64_t)align) != 0ull) {
        bs_nibbler_fault(nib, "core.resource", BS_NIB_LEVEL_ERROR,
                         "buf_tex_unaligned_offset", __func__, byte_offset, 0u,
                         BS_NIB_FMT_U32, "align", (uint32_t)align);
        return 0;
    }
    uint64_t max_b = (uint64_t)buf.length - (uint64_t)byte_offset;
    uint64_t row_bytes = 0ull, bpr64 = 0ull;
    if (__builtin_mul_overflow((uint64_t)td.width, (uint64_t)bpp, &row_bytes) ||
        !assets_align_up_u64(row_bytes, (uint64_t)align, &bpr64)) {
        bpr64 = max_b + 1ull;
    }
    if (bpr64 > max_b) {
        uint64_t fit_w = max_b / (uint64_t)bpp;
        if (fit_w == 0ull) return 0;
        td.width = (NSUInteger)fit_w;
        if (!assets_align_up_u64(fit_w * (uint64_t)bpp, (uint64_t)align, &bpr64) || bpr64 > max_b) {
            bpr64 = assets_align_down_u64(max_b, (uint64_t)align);
        }
        if (bpr64 < (uint64_t)bpp) return 0;
        if ((uint64_t)td.width * (uint64_t)bpp > bpr64) td.width = (NSUInteger)(bpr64 / (uint64_t)bpp);
        if (td.width == 0u) return 0;
    }
    *out_bpr = (NSUInteger)bpr64;
    return 1;
}

bs_tex_id core_res_assets_vt_create_buf_tex(bs_core_res_t *res, bs_buf_id buf_id,
                                            const bs_core_buf_tex_desc_t *desc) {
    bs_tex_id invalid = { 0ull };
    id<MTLDevice> dev = core_res_device(res);
    if (!dev || !desc) return invalid;
    bs_core_caps_t caps;
    core_res_slots_get_caps(res, &caps);
    id<MTLBuffer> buf = core_resource_copy_buf(res, buf_id);
    if (!buf) return invalid;

    id<MTLTexture> tex = nil;
    @autoreleasepool {
        MTLTextureDescriptor *td = [[MTLTextureDescriptor alloc] init];
        if (td) {
            td.textureType      = MTLTextureTypeTextureBuffer;
            td.pixelFormat      = desc->pixel_format ? (MTLPixelFormat)desc->pixel_format : MTLPixelFormatRGBA8Unorm;
            if (!core_resource_fmt_supports_texbuf_read(td.pixelFormat, caps.flags)) {
                bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_ERROR,
                                 "buf_tex_unsupported_fmt", __func__, 0u, 0u,
                                 BS_NIB_FMT_U32, "mtl_fmt", (uint32_t)td.pixelFormat);
                [td release];
                [buf release];
                return invalid;
            }
            td.width            = desc->texel_count ? desc->texel_count : 1u;
            td.height           = 1u;
            td.depth            = 1u;
            td.mipmapLevelCount = 1u;
            td.storageMode      = buf.storageMode;
            td.usage            = MTLTextureUsageShaderRead;
            if (core_resource_fmt_supports_texbuf_write(td.pixelFormat)) {
                td.usage |= MTLTextureUsageShaderWrite;
                if (td.pixelFormat == MTLPixelFormatR32Uint || td.pixelFormat == MTLPixelFormatR32Sint) {
                    if (@available(macOS 14.0, *)) {
                        td.usage |= MTLTextureUsageShaderAtomic;
                    }
                }
            }
            NSUInteger bpr = 0u;
            if (assets_calc_buf_tex_bpr(core_res_nibbler(res), dev, buf, td, desc->byte_offset, &bpr)) {
                tex = [buf newTextureWithDescriptor:td offset:desc->byte_offset bytesPerRow:bpr];
            }
            [td release];
        }
    }
    [buf release];
    if (!tex) return invalid;
    bs_tex_id tid = core_resource_install_tex(res, tex);
    [tex release];
    return tid;
}

static MTLTextureType assets_resolve_view_type(id<MTLTexture> parent, uint32_t tex_type,
                                               NSUInteger *io_bl, NSUInteger *io_lc) {
    if (parent.textureType == MTLTextureType3D || tex_type == 5u) {
        *io_bl = 0u;
        *io_lc = 1u;
        return MTLTextureType3D;
    }
    switch (tex_type) {
        case 1u:
            *io_lc = 1u;
            return (parent.sampleCount > 1u) ? MTLTextureType2DMultisample : MTLTextureType2D;
        case 2u:
            return (parent.sampleCount > 1u) ? MTLTextureType2DMultisampleArray : MTLTextureType2DArray;
        case 3u:
            if (*io_lc >= 6u) {
                *io_lc = 6u;
                return MTLTextureTypeCube;
            }
            return parent.textureType;
        case 4u:
            if (*io_lc >= 6u) {
                *io_lc = (*io_lc / 6u) * 6u;
                return MTLTextureTypeCubeArray;
            }
            return parent.textureType;
        default:
            return parent.textureType;
    }
}

static id<MTLTexture> NS_RETURNS_RETAINED assets_new_tex_view_obj(
    id<MTLTexture> parent, MTLPixelFormat fmt, MTLTextureType tt,
    NSRange levels, NSRange slices, uint32_t swizzle, float min_lod) {
    int has_sw = (swizzle & 0x80000000u) != 0u;
    MTLTextureSwizzleChannels sw = {
        (MTLTextureSwizzle)(swizzle & 0xFu),
        (MTLTextureSwizzle)((swizzle >> 4) & 0xFu),
        (MTLTextureSwizzle)((swizzle >> 8) & 0xFu),
        (MTLTextureSwizzle)((swizzle >> 12) & 0xFu)
    };
    if (min_lod > 0.0f) {
        if (@available(macOS 27.0, *)) {
            MTLTextureViewDescriptor *tvd = [[MTLTextureViewDescriptor alloc] init];
            if (!tvd) return nil;
            tvd.pixelFormat = fmt;
            tvd.textureType = tt;
            tvd.levelRange  = levels;
            tvd.sliceRange  = slices;
            if (has_sw) tvd.swizzle = sw;
            tvd.minLOD = min_lod;
            id<MTLTexture> view = [parent newTextureViewWithDescriptor:tvd];
            [tvd release];
            return view;
        }
    }
    if (has_sw) {
        return [parent newTextureViewWithPixelFormat:fmt textureType:tt
                                              levels:levels slices:slices swizzle:sw];
    }
    return [parent newTextureViewWithPixelFormat:fmt textureType:tt
                                          levels:levels slices:slices];
}

bs_tex_id core_res_assets_vt_create_tex_view(bs_core_res_t *res, bs_tex_id parent_id,
                                             const bs_core_tex_view_desc_t *desc) {
    bs_tex_id invalid = { 0ull };
    if (!res || !desc) return invalid;
    if (!isfinite(desc->min_lod) || desc->min_lod < 0.0f) {
        bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_ERROR,
                         "tex_view_invalid_min_lod", __func__, 0u, 0u,
                         BS_NIB_FMT_U32, "base_mip", desc->base_mip);
        return invalid;
    }
    if (desc->min_lod > 0.0f) {
        bs_core_caps_t caps;
        core_res_slots_get_caps(res, &caps);
        if ((caps.flags & BS_CORE_CAP_TEX_VIEW_MIN_LOD) == 0u) {
            bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_ERROR,
                             "tex_view_min_lod_unsupported", __func__, 0u, 0u,
                             BS_NIB_FMT_U32, "gpu_family", caps.gpu_family);
            return invalid;
        }
    }
    id<MTLTexture> parent = core_resource_copy_tex(res, parent_id);
    if (!parent) return invalid;

    id<MTLTexture> view = nil;
    @autoreleasepool {
        MTLPixelFormat fmt = desc->pixel_format ? (MTLPixelFormat)desc->pixel_format : parent.pixelFormat;
        if (fmt != parent.pixelFormat && (parent.usage & MTLTextureUsagePixelFormatView) == 0) {
            uint32_t pair = (((uint32_t)fmt & 0xFFFFu) << 16) | ((uint32_t)parent.pixelFormat & 0xFFFFu);
            bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_ERROR,
                             "tex_view_missing_pfv", __func__, 0u, 0u,
                             BS_NIB_FMT_U16_PAIR, "req_parent_fmt", pair);
            [parent release];
            return invalid;
        }
        NSUInteger max_mips = parent.mipmapLevelCount ? parent.mipmapLevelCount : 1u;
        NSUInteger bm = (desc->base_mip < max_mips) ? desc->base_mip : (max_mips - 1u);
        NSUInteger mc = (desc->mip_count == 0u || bm + desc->mip_count > max_mips)
                            ? (max_mips - bm) : desc->mip_count;
        if (mc == 0u) mc = 1u;

        NSUInteger max_slices = (parent.textureType == MTLTextureType3D)
                                    ? 1u : (NSUInteger)core_resource_tex_slice_count(parent, 0u);
        NSUInteger bl = (desc->base_layer < max_slices) ? desc->base_layer : (max_slices - 1u);
        NSUInteger lc = (desc->layer_count == 0u || bl + desc->layer_count > max_slices)
                            ? (max_slices - bl) : desc->layer_count;
        if (lc == 0u) lc = 1u;

        MTLTextureType tt = assets_resolve_view_type(parent, desc->tex_type, &bl, &lc);
        view = assets_new_tex_view_obj(parent, fmt, tt, NSMakeRange(bm, mc), NSMakeRange(bl, lc),
                                       desc->swizzle, desc->min_lod);
    }
    [parent release];
    if (!view) {
        uint32_t pair = ((desc->pixel_format & 0xFFFFu) << 16) | (desc->tex_type & 0xFFFFu);
        bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_ERROR,
                         "tex_view_alloc_fail", __func__, 0u, 0u,
                         BS_NIB_FMT_U16_PAIR, "fmt_type", pair);
        return invalid;
    }
    bs_tex_id tid = core_resource_install_tex(res, view);
    [view release];
    if (BS_TEX_ID_IS_VALID(tid)) {
        core_resource_tex_set_view_parent(res, tid, parent_id);
    }
    return tid;
}

static void assets_fill_sampler_filters(MTLSamplerDescriptor *sd, const bs_core_sampler_desc_t *p) {
    uint32_t fl        = p->min_mag_linear;
    int      unnorm    = (fl & BS_CORE_SMP_UNNORMALIZED_BIT) != 0u;
    uint32_t min_lin   = fl & 1u;
    uint32_t mag_lin   = (fl & (1u << 12)) ? ((fl >> 13) & 1u) : min_lin;
    uint32_t mip_mode  = unnorm ? 3u : ((fl >> 1) & 3u);
    uint32_t max_aniso = unnorm ? 1u : ((fl >> 4) & 0xFu);
    uint32_t lod_min   = (fl >> 8) & 0xFu;
    sd.normalizedCoordinates = unnorm ? NO : YES;
    sd.minFilter = min_lin ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    sd.magFilter = mag_lin ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    switch (mip_mode) {
        case 0u: sd.mipFilter = min_lin ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNearest; break;
        case 1u: sd.mipFilter = MTLSamplerMipFilterNearest; break;
        case 2u: sd.mipFilter = MTLSamplerMipFilterLinear; break;
        default: sd.mipFilter = MTLSamplerMipFilterNotMipmapped; break;
    }
    if (max_aniso > 1u) sd.maxAnisotropy = max_aniso;
    if (unnorm) {
        sd.lodMinClamp = 0.0f;
        sd.lodMaxClamp = 0.0f;
    } else if ((fl & BS_CORE_SMP_EXACT_LOD_BIT) != 0u) {
        float lo = (p->lod_min > 0.0f) ? p->lod_min : 0.0f;
        float hi = (p->lod_max >= lo) ? p->lod_max : lo;
        sd.lodMinClamp = lo;
        sd.lodMaxClamp = hi;
    } else {
        if (lod_min > 0u) sd.lodMinClamp = (float)lod_min;
        if (fl & (1u << 14)) {
            uint32_t lod_max_q4 = (fl >> 16) & 0xFFu;
            sd.lodMaxClamp = (float)lod_max_q4 / 16.0f;
        }
    }
    if (@available(macOS 26.0, *)) {
        if (!unnorm && p->lod_bias != 0.0f) sd.lodBias = p->lod_bias;
        uint32_t red_mode = (fl >> BS_CORE_SMP_REDUCTION_SHIFT) & BS_CORE_SMP_REDUCTION_MASK;
        if (red_mode == 1u)      sd.reductionMode = MTLSamplerReductionModeMinimum;
        else if (red_mode == 2u) sd.reductionMode = MTLSamplerReductionModeMaximum;
    }
}

static MTLSamplerAddressMode assets_sanitize_unnorm_addr(MTLSamplerAddressMode m) {
    return (m == MTLSamplerAddressModeClampToEdge || m == MTLSamplerAddressModeClampToZero ||
            m == MTLSamplerAddressModeClampToBorderColor)
               ? m : MTLSamplerAddressModeClampToEdge;
}

static void assets_fill_sampler_address(MTLSamplerDescriptor *sd, uint32_t addr_clamp) {
    if ((addr_clamp & 0x80000000u) != 0u) {
        sd.sAddressMode = (MTLSamplerAddressMode)(addr_clamp & 0xFu);
        sd.tAddressMode = (MTLSamplerAddressMode)((addr_clamp >> 4) & 0xFu);
        if ((addr_clamp & 0x40000000u) != 0u) {
            sd.rAddressMode = (MTLSamplerAddressMode)((addr_clamp >> 8) & 0xFu);
        }
        if ((addr_clamp & 0x20000000u) != 0u) {
            uint32_t bc = (addr_clamp >> 12) & 3u;
            sd.borderColor = (bc == 2u) ? MTLSamplerBorderColorOpaqueWhite
                           : (bc == 1u) ? MTLSamplerBorderColorOpaqueBlack
                                        : MTLSamplerBorderColorTransparentBlack;
        }
        if ((addr_clamp & 0x10000000u) != 0u && sd.normalizedCoordinates) {
            sd.compareFunction = (MTLCompareFunction)((addr_clamp >> 16) & 7u);
        }
    } else {
        sd.sAddressMode = addr_clamp ? MTLSamplerAddressModeClampToEdge : MTLSamplerAddressModeRepeat;
        sd.tAddressMode = addr_clamp ? MTLSamplerAddressModeClampToEdge : MTLSamplerAddressModeRepeat;
    }
    if (!sd.normalizedCoordinates) {
        sd.sAddressMode = assets_sanitize_unnorm_addr(sd.sAddressMode);
        sd.tAddressMode = assets_sanitize_unnorm_addr(sd.tAddressMode);
        sd.rAddressMode = assets_sanitize_unnorm_addr(sd.rAddressMode);
    }
}

bs_smp_id core_res_assets_vt_create_smp(bs_core_res_t *res, const bs_core_sampler_desc_t *desc) {
    bs_smp_id invalid = { 0ull };
    id<MTLDevice> dev = core_res_device(res);
    if (!dev || !desc) return invalid;

    id<MTLSamplerState> smp = nil;
    @autoreleasepool {
        MTLSamplerDescriptor *sd = [[MTLSamplerDescriptor alloc] init];
        if (sd) {
            sd.supportArgumentBuffers = YES;
            assets_fill_sampler_filters(sd, desc);
            assets_fill_sampler_address(sd, desc->addr_clamp);
            smp = [dev newSamplerStateWithDescriptor:sd];
            [sd release];
        }
    }
    if (!smp) {
        bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_ERROR,
                         "sampler_alloc_fail", __func__, 0u, 0u,
                         BS_NIB_FMT_U32, "kind", BS_CORE_SLOT_SAMPLER);
        return invalid;
    }
    bs_smp_id sid = core_resource_install_smp(res, smp);
    [smp release];
    return sid;
}

/* ============================================================================
 * Metal 4 MTLTextureViewPool (Option A bs_view_pool_id)
 * ============================================================================ */

static id<MTLTextureViewPool> NS_RETURNS_RETAINED vp_copy_ref(const bs_core_res_t *res,
                                                              bs_view_pool_id pool_id,
                                                              uint32_t *out_count) {
    core_res_assets_t *a = core_res_assets_sub(res);
    uint32_t slot = (uint32_t)(pool_id.raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(pool_id.raw >> 32);
    struct core_view_pool_entry *ve = (a && gen != 0u)
                                          ? (struct core_view_pool_entry *)core_slot_pool_at(&a->view_pools, slot)
                                          : NULL;
    if (!ve) return nil;
    bs_lock_lock(&ve->lock);
    id<MTLTextureViewPool> out = (ve->gen == gen && ve->pool) ? [ve->pool retain] : nil;
    if (out_count) *out_count = out ? ve->view_count : 0u;
    bs_lock_unlock(&ve->lock);
    return out;
}

bs_view_pool_id core_res_assets_vt_create_view_pool(bs_core_res_t *res, uint32_t view_count) {
    bs_view_pool_id invalid = { 0ull };
    core_res_assets_t *a = core_res_assets_sub(res);
    id<MTLDevice> dev    = core_res_device(res);
    if (!a || !dev || view_count == 0u) return invalid;

    uint32_t slot = core_slot_pool_alloc(&a->view_pools);
    struct core_view_pool_entry *ve = (slot != 0u)
                                          ? (struct core_view_pool_entry *)core_slot_pool_at(&a->view_pools, slot)
                                          : NULL;
    if (!ve) return invalid;

    id<MTLTextureViewPool> pool = nil;
    @autoreleasepool {
        if (@available(macOS 26.0, *)) {
            MTLResourceViewPoolDescriptor *d = [[MTLResourceViewPoolDescriptor alloc] init];
            if (d) {
                d.resourceViewCount = view_count;
                d.label = [NSString stringWithFormat:@"bs.core.view_pool.%u", slot];
                NSError *err = nil;
                pool = [dev newTextureViewPoolWithDescriptor:d error:&err];
                [d release];
                if (!pool) {
                    bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_ERROR,
                                     "view_pool_alloc_fail", __func__, slot, view_count,
                                     BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
                }
            }
        }
    }
    if (!pool) {
        core_slot_pool_free(&a->view_pools, slot);
        return invalid;
    }

    bs_lock_lock(&ve->lock);
    uint32_t gen = ve->gen + 1u;
    if (gen == 0u) gen = 1u;
    ve->pool       = pool; /* adopts +1 from newTextureViewPoolWithDescriptor */
    ve->gen        = gen;
    ve->view_count = view_count;
    bs_lock_unlock(&ve->lock);

    core_resource_commit_install(res, BS_CORE_SLOT_VIEW_POOL, slot, gen, pool, nil, 0u);
    bs_view_pool_id out = { ((uint64_t)gen << 32) | (uint64_t)slot };
    return out;
}

void core_res_assets_vt_destroy_view_pool(bs_core_res_t *res, bs_view_pool_id pool_id,
                                          uint64_t retire_serial) {
    core_res_assets_t *a = core_res_assets_sub(res);
    uint32_t slot = (uint32_t)(pool_id.raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(pool_id.raw >> 32);
    struct core_view_pool_entry *ve = (a && gen != 0u)
                                          ? (struct core_view_pool_entry *)core_slot_pool_at(&a->view_pools, slot)
                                          : NULL;
    if (!ve) return;

    id<MTLTextureViewPool> old = nil;
    bs_lock_lock(&ve->lock);
    if (ve->gen == gen && ve->pool) {
        old            = ve->pool;
        ve->pool       = nil;
        ve->gen        = (gen + 1u == 0u) ? 1u : (gen + 1u);
        ve->view_count = 0u;
    }
    bs_lock_unlock(&ve->lock);
    if (old) {
        core_resource_retire_destroyed(res, BS_CORE_SLOT_VIEW_POOL, slot, gen, old, retire_serial);
        [old release];
        core_slot_pool_free(&a->view_pools, slot);
    }
}

int core_res_assets_vt_view_pool_set_tex(bs_core_res_t *res, bs_view_pool_id pool_id,
                                         bs_tex_id tex_id,
                                         const bs_core_view_pool_tex_desc_t *desc,
                                         uint64_t *out_rid) {
    if (!res || !desc || !isfinite(desc->min_lod) || desc->min_lod < 0.0f) {
        return BS_CORE_ERR_INVALID;
    }
    if (desc->min_lod > 0.0f) {
        bs_core_caps_t caps;
        core_res_slots_get_caps(res, &caps);
        if ((caps.flags & BS_CORE_CAP_TEX_VIEW_MIN_LOD) == 0u) {
            return BS_CORE_ERR_INVALID;
        }
    }
    uint32_t vcount = 0u;
    id<MTLTextureViewPool> pool = vp_copy_ref(res, pool_id, &vcount);
    if (!pool || desc->index >= vcount) {
        [pool release];
        return BS_CORE_ERR_INVALID;
    }
    id<MTLTexture> tex = core_resource_copy_tex(res, tex_id);
    if (!tex) {
        [pool release];
        return BS_CORE_ERR_INVALID;
    }

    MTLResourceID rid = { 0ull };
    @autoreleasepool {
        if (desc->pixel_format == 0u && desc->min_lod == 0.0f) {
            rid = [pool setTextureView:tex atIndex:desc->index];
        } else {
            MTLTextureViewDescriptor *tvd = [[MTLTextureViewDescriptor alloc] init];
            if (tvd) {
                tvd.pixelFormat = desc->pixel_format ? (MTLPixelFormat)desc->pixel_format : tex.pixelFormat;
                tvd.textureType = desc->pixel_format ? (MTLTextureType)desc->tex_type : tex.textureType;
                uint32_t def_m  = desc->pixel_format ? 1u
                                                     : (uint32_t)(tex.mipmapLevelCount ? tex.mipmapLevelCount : 1u);
                uint32_t def_l  = desc->pixel_format ? 1u : core_resource_tex_slice_count(tex, 0u);
                uint32_t mcnt   = desc->mip_count ? desc->mip_count : def_m;
                uint32_t lcnt   = desc->layer_count ? desc->layer_count : def_l;
                tvd.levelRange  = NSMakeRange(desc->base_mip, mcnt);
                tvd.sliceRange  = NSMakeRange(desc->base_layer, lcnt);
                if (desc->swizzle != 0u) {
                    MTLTextureSwizzleChannels sw;
                    sw.red   = (MTLTextureSwizzle)((desc->swizzle >> 0) & 0xFu);
                    sw.green = (MTLTextureSwizzle)((desc->swizzle >> 4) & 0xFu);
                    sw.blue  = (MTLTextureSwizzle)((desc->swizzle >> 8) & 0xFu);
                    sw.alpha = (MTLTextureSwizzle)((desc->swizzle >> 12) & 0xFu);
                    tvd.swizzle = sw;
                }
                if (desc->min_lod > 0.0f) {
                    if (@available(macOS 27.0, *)) {
                        tvd.minLOD = desc->min_lod;
                    }
                }
                rid = [pool setTextureView:tex descriptor:tvd atIndex:desc->index];
                [tvd release];
            }
        }
    }
    [tex release];
    [pool release];
    if (out_rid) *out_rid = rid._impl;
    return BS_CORE_OK;
}

int core_res_assets_vt_view_pool_set_buf_tex(bs_core_res_t *res, bs_view_pool_id pool_id,
                                             bs_buf_id buf_id,
                                             const bs_core_view_pool_buf_tex_desc_t *desc,
                                             uint64_t *out_rid) {
    if (!res || !desc || desc->width == 0u || desc->height == 0u || desc->bytes_per_row == 0u ||
        core_resource_fmt_is_rgb_texbuf_only((MTLPixelFormat)desc->pixel_format)) {
        return BS_CORE_ERR_INVALID;
    }
    uint32_t vcount = 0u;
    id<MTLTextureViewPool> pool = vp_copy_ref(res, pool_id, &vcount);
    if (!pool || desc->index >= vcount) {
        [pool release];
        return BS_CORE_ERR_INVALID;
    }
    id<MTLBuffer> buf = core_resource_copy_buf(res, buf_id);
    if (!buf) {
        [pool release];
        return BS_CORE_ERR_INVALID;
    }
    uint64_t span = 0ull, end_off = 0ull;
    if (__builtin_mul_overflow((uint64_t)desc->bytes_per_row, (uint64_t)desc->height, &span) ||
        __builtin_add_overflow((uint64_t)desc->byte_offset, span, &end_off) ||
        end_off > (uint64_t)buf.length) {
        [buf release];
        [pool release];
        return BS_CORE_ERR_INVALID;
    }

    MTLResourceID rid = { 0ull };
    @autoreleasepool {
        MTLTextureDescriptor *td = [[MTLTextureDescriptor alloc] init];
        if (td) {
            td.textureType      = MTLTextureType2D;
            td.pixelFormat      = (MTLPixelFormat)desc->pixel_format;
            td.width            = desc->width;
            td.height           = desc->height;
            td.mipmapLevelCount = 1u;
            td.storageMode      = buf.storageMode;
            td.usage            = core_resource_map_tex_usage(desc->usage_flags, td.pixelFormat);
            rid = [pool setTextureViewFromBuffer:buf
                                      descriptor:td
                                          offset:desc->byte_offset
                                     bytesPerRow:desc->bytes_per_row
                                         atIndex:desc->index];
            [td release];
        }
    }
    [buf release];
    [pool release];
    if (out_rid) *out_rid = rid._impl;
    return BS_CORE_OK;
}

int core_res_assets_vt_view_pool_copy(bs_core_res_t *res,
                                      bs_view_pool_id dst_id, uint32_t dst_index,
                                      bs_view_pool_id src_id, uint32_t src_index,
                                      uint32_t count) {
    if (!res || count == 0u) return BS_CORE_ERR_INVALID;
    uint32_t dcnt = 0u, scnt = 0u;
    id<MTLTextureViewPool> dst = vp_copy_ref(res, dst_id, &dcnt);
    id<MTLTextureViewPool> src = vp_copy_ref(res, src_id, &scnt);
    if (!dst || !src ||
        (uint64_t)dst_index + count > dcnt || (uint64_t)src_index + count > scnt) {
        [src release];
        [dst release];
        return BS_CORE_ERR_INVALID;
    }
    [dst copyResourceViewsFromPool:src sourceRange:NSMakeRange(src_index, count) destinationIndex:dst_index];
    [src release];
    [dst release];
    return BS_CORE_OK;
}

int core_res_assets_vt_view_pool_base_id(const bs_core_res_t *res, bs_view_pool_id pool_id,
                                         uint64_t *out_base_id) {
    if (!res || !out_base_id) return BS_CORE_ERR_INVALID;
    id<MTLTextureViewPool> pool = vp_copy_ref(res, pool_id, NULL);
    if (!pool) return BS_CORE_ERR_INVALID;
    *out_base_id = pool.baseResourceID._impl;
    [pool release];
    return BS_CORE_OK;
}

/* ============================================================================
 * VRS Rasterization Rate Maps (Option A bs_rate_map_id)
 * ============================================================================ */

id<MTLRasterizationRateMap> NS_RETURNS_RETAINED core_resource_copy_rate_map(
    const bs_core_res_t *res, bs_rate_map_id rm_id) {
    core_res_assets_t *a = core_res_assets_sub(res);
    uint32_t slot = (uint32_t)(rm_id.raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(rm_id.raw >> 32);
    struct core_rate_map_entry *re = (a && gen != 0u)
                                         ? (struct core_rate_map_entry *)core_slot_pool_at(&a->rate_maps, slot)
                                         : NULL;
    if (!re) return nil;
    bs_lock_lock(&re->lock);
    id<MTLRasterizationRateMap> out = (re->gen == gen && re->rm) ? [re->rm retain] : nil;
    bs_lock_unlock(&re->lock);
    return out;
}

bs_rate_map_id core_res_assets_vt_create_rate_map(bs_core_res_t *res,
                                                  const bs_core_rate_map_desc_t *desc) {
    bs_rate_map_id invalid = { 0ull };
    core_res_assets_t *a = core_res_assets_sub(res);
    id<MTLDevice> dev    = core_res_device(res);
    if (!a || !dev || !desc ||
        desc->screen_w == 0u || desc->screen_h == 0u ||
        desc->sample_w == 0u || desc->sample_h == 0u ||
        desc->layer_count == 0u || desc->layer_count > 8u ||
        !desc->horiz_rates || !desc->vert_rates) {
        return invalid;
    }
    bs_core_caps_t caps;
    core_res_slots_get_caps(res, &caps);
    if ((caps.flags & BS_CORE_CAP_VRS) == 0u) {
        bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_WARN,
                         "temper_vrs_fenced", __func__, 0u, 0u,
                         BS_NIB_FMT_U32, "gpu_family", caps.gpu_family);
        return invalid;
    }

    uint32_t slot = core_slot_pool_alloc(&a->rate_maps);
    struct core_rate_map_entry *re = (slot != 0u)
                                         ? (struct core_rate_map_entry *)core_slot_pool_at(&a->rate_maps, slot)
                                         : NULL;
    if (!re) return invalid;

    id<MTLRasterizationRateMap> rm = nil;
    @autoreleasepool {
        MTLRasterizationRateMapDescriptor *rmd =
            [MTLRasterizationRateMapDescriptor rasterizationRateMapDescriptorWithScreenSize:
                MTLSizeMake(desc->screen_w, desc->screen_h, 0u)];
        rmd.label = [NSString stringWithFormat:@"bs.core.vrs.%u", slot];
        for (uint32_t l = 0u; l < desc->layer_count; l++) {
            const float *hr = desc->horiz_rates + (size_t)l * desc->sample_w;
            const float *vr = desc->vert_rates  + (size_t)l * desc->sample_h;
            MTLRasterizationRateLayerDescriptor *ld =
                [[MTLRasterizationRateLayerDescriptor alloc] initWithSampleCount:MTLSizeMake(desc->sample_w, desc->sample_h, 0u)
                                                                      horizontal:hr
                                                                        vertical:vr];
            rmd.layers[l] = ld;
            [ld release];
        }
        rm = [dev newRasterizationRateMapWithDescriptor:rmd];
    }
    if (!rm) {
        uint32_t dims = ((desc->screen_w & 0xFFFFu) << 16) | (desc->screen_h & 0xFFFFu);
        bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_ERROR,
                         "vrs_rate_map_alloc_fail", __func__, slot, 0u,
                         BS_NIB_FMT_U16_PAIR, "dims", dims);
        core_slot_pool_free(&a->rate_maps, slot);
        return invalid;
    }

    bs_lock_lock(&re->lock);
    uint32_t gen = re->gen + 1u;
    if (gen == 0u) gen = 1u;
    re->rm  = rm; /* adopts +1 from newRasterizationRateMapWithDescriptor */
    re->gen = gen;
    bs_lock_unlock(&re->lock);

    core_resource_commit_install(res, BS_CORE_SLOT_RATE_MAP, slot, gen, rm, nil, 0u);
    bs_rate_map_id out = { ((uint64_t)gen << 32) | (uint64_t)slot };
    return out;
}

void core_res_assets_vt_destroy_rate_map(bs_core_res_t *res, bs_rate_map_id rm_id,
                                         uint64_t retire_serial) {
    core_res_assets_t *a = core_res_assets_sub(res);
    uint32_t slot = (uint32_t)(rm_id.raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(rm_id.raw >> 32);
    struct core_rate_map_entry *re = (a && gen != 0u)
                                         ? (struct core_rate_map_entry *)core_slot_pool_at(&a->rate_maps, slot)
                                         : NULL;
    if (!re) return;

    id<MTLRasterizationRateMap> old = nil;
    bs_lock_lock(&re->lock);
    if (re->gen == gen && re->rm) {
        old     = re->rm;
        re->rm  = nil;
        re->gen = (gen + 1u == 0u) ? 1u : (gen + 1u);
    }
    bs_lock_unlock(&re->lock);
    if (old) {
        core_resource_retire_destroyed(res, BS_CORE_SLOT_RATE_MAP, slot, gen, old, retire_serial);
        [old release];
        core_slot_pool_free(&a->rate_maps, slot);
    }
}

int core_res_assets_vt_rate_map_phys_size(const bs_core_res_t *res, bs_rate_map_id rm_id,
                                          uint32_t layer, uint32_t *out_w, uint32_t *out_h,
                                          bs_core_size_align_t *out_sa) {
    if (!res) return BS_CORE_ERR_INVALID;
    id<MTLRasterizationRateMap> rm = core_resource_copy_rate_map(res, rm_id);
    if (!rm || layer >= rm.layerCount) {
        [rm release];
        return BS_CORE_ERR_INVALID;
    }
    MTLSize ps = [rm physicalSizeForLayer:layer];
    if (out_w) *out_w = (uint32_t)ps.width;
    if (out_h) *out_h = (uint32_t)ps.height;
    if (out_sa) {
        MTLSizeAndAlign sa = rm.parameterBufferSizeAndAlign;
        out_sa->size  = (uint64_t)sa.size;
        out_sa->align = (uint64_t)sa.align;
    }
    [rm release];
    return BS_CORE_OK;
}

int core_res_assets_vt_rate_map_copy_params(const bs_core_res_t *res, bs_rate_map_id rm_id,
                                            bs_buf_id dst_buf, uint64_t byte_offset) {
    if (!res) return BS_CORE_ERR_INVALID;
    id<MTLRasterizationRateMap> rm = core_resource_copy_rate_map(res, rm_id);
    id<MTLBuffer> buf = core_resource_copy_buf(res, dst_buf);
    if (!rm || !buf) {
        [buf release];
        [rm release];
        return BS_CORE_ERR_INVALID;
    }
    MTLSizeAndAlign sa = rm.parameterBufferSizeAndAlign;
    uint64_t end_off = 0ull;
    if (__builtin_add_overflow(byte_offset, (uint64_t)sa.size, &end_off) ||
        end_off > (uint64_t)buf.length) {
        [buf release];
        [rm release];
        return BS_CORE_ERR_INVALID;
    }
    [rm copyParameterDataToBuffer:buf offset:(NSUInteger)byte_offset];
    [buf release];
    [rm release];
    return BS_CORE_OK;
}

id<MTLTexture> NS_RETURNS_RETAINED core_resource_alloc_mtl_tex(bs_core_res_t *res,
                                                               MTLTextureDescriptor *desc) {
    id<MTLDevice> dev = core_res_device(res);
    if (!dev || !desc) return nil;
    id<MTLTexture> tex = [dev newTextureWithDescriptor:desc];
    if (tex) core_resource_add_residency(res, tex);
    return tex;
}

id<MTLTexture> NS_RETURNS_RETAINED core_resource_wrap_iosurface_mtl_tex(bs_core_res_t *res,
                                                                        MTLTextureDescriptor *desc,
                                                                        void *iosurface_ref,
                                                                        uint32_t plane) {
    id<MTLDevice> dev = core_res_device(res);
    if (!dev || !desc || !iosurface_ref) return nil;
    id<MTLTexture> tex = [dev newTextureWithDescriptor:desc
                                             iosurface:(IOSurfaceRef)iosurface_ref
                                                 plane:(NSUInteger)plane];
    if (tex) core_resource_add_residency(res, tex);
    return tex;
}
