/*
 * Blacksmith/bellows/src/bs_bellows_iosurface.c
 * Bellows pure-C23 Darwin IOSurface owner (zero Objective-C, zero Metal,
 * zero Core/Nibbler upward dependencies).
 *
 * Owns raw IOSurface create/lock/unlock, Mach-port IPC export/import, and
 * canonical sRGB/EDR color-space tagging for compositor/overlay surfaces.
 */
#include "bs_bellows_iosurface.h"
#include "bs_abi_temper.h"
#include "bs_bellows_mem_ops.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CGColorSpace.h>
#include <IOSurface/IOSurface.h>
#include <mach/mach.h>
#include <stdint.h>

#define BS_FOURCC(a, b, c, d) \
    (((uint32_t)(uint8_t)(a) << 24) | ((uint32_t)(uint8_t)(b) << 16) | \
     ((uint32_t)(uint8_t)(c) << 8)  |  (uint32_t)(uint8_t)(d))

#define BS_IOSURF_MTL_RGBA8_UNORM      70u
#define BS_IOSURF_MTL_RGBA8_UNORM_SRGB 71u
#define BS_IOSURF_MTL_BGRA8_UNORM      80u
#define BS_IOSURF_MTL_BGRA8_UNORM_SRGB 81u
#define BS_IOSURF_MTL_RGBA16_FLOAT     115u

struct bs_mem_iosurface {
    bs_mem_t     *mem;
    IOSurfaceRef  ref;
    uint32_t      width;
    uint32_t      height;
    uint32_t      pitch;
};

static uint32_t bs_iosurface_fourcc_for_fmt(uint32_t pixel_format, uint32_t *out_bpe) {
    switch (pixel_format) {
        case BS_IOSURF_MTL_RGBA16_FLOAT:
            *out_bpe = 8u;
            return BS_FOURCC('R', 'G', 'h', 'A');
        case BS_IOSURF_MTL_RGBA8_UNORM:
        case BS_IOSURF_MTL_RGBA8_UNORM_SRGB:
            *out_bpe = 4u;
            return BS_FOURCC('R', 'G', 'B', 'A');
        case BS_IOSURF_MTL_BGRA8_UNORM:
        case BS_IOSURF_MTL_BGRA8_UNORM_SRGB:
            *out_bpe = 4u;
            return BS_FOURCC('B', 'G', 'R', 'A');
        default:
            *out_bpe = 0u;
            return 0u;
    }
}

static IOSurfaceRef bs_iosurface_alloc_cf(uint32_t width, uint32_t height,
                                          uint32_t bpe, uint64_t bpr,
                                          uint64_t sz, uint32_t fourcc,
                                          int is_edr) {
    const void *keys[6] = {
        kIOSurfaceWidth,
        kIOSurfaceHeight,
        kIOSurfaceBytesPerElement,
        kIOSurfaceBytesPerRow,
        kIOSurfaceAllocSize,
        kIOSurfacePixelFormat,
    };
    int64_t vals[6] = {
        (int64_t)width,
        (int64_t)height,
        (int64_t)bpe,
        (int64_t)bpr,
        (int64_t)sz,
        (int64_t)fourcc,
    };
    CFNumberRef nums[6] = { NULL, NULL, NULL, NULL, NULL, NULL };
    int ok = 1;
    for (uint32_t i = 0u; i < 6u; i++) {
        nums[i] = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &vals[i]);
        if (!nums[i]) ok = 0;
    }
    IOSurfaceRef surf = NULL;
    if (ok) {
        const void *cf_vals[6] = { nums[0], nums[1], nums[2], nums[3], nums[4], nums[5] };
        CFDictionaryRef props = CFDictionaryCreate(
            kCFAllocatorDefault, keys, cf_vals, 6,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        if (props) {
            surf = IOSurfaceCreate(props);
            CFRelease(props);
        }
    }
    for (uint32_t i = 0u; i < 6u; i++) {
        if (nums[i]) CFRelease(nums[i]);
    }
    if (surf) {
        /* Attach canonical CFStringRef color space directly (avoids QuartzCore Swift
         * CGColorSpaceCreateWithPropertyList + dyld4 class scans on Thread 0 at 240 Hz). */
        IOSurfaceSetValue(surf, kIOSurfaceColorSpace,
                          is_edr ? kCGColorSpaceExtendedLinearSRGB : kCGColorSpaceSRGB);
    }
    return surf;
}

bs_mem_iosurface_t *bs_mem_iosurface_create_for_temper(bs_mem_t *mem,
                                                       const bs_temper_profile_t *temper,
                                                       uint32_t width, uint32_t height,
                                                       uint32_t pixel_format) {
    size_t hw_max_w = IOSurfaceGetPropertyMaximum(kIOSurfaceWidth);
    size_t hw_max_h = IOSurfaceGetPropertyMaximum(kIOSurfaceHeight);
    uint32_t max_w  = (hw_max_w > 0u && hw_max_w <= UINT32_MAX) ? (uint32_t)hw_max_w : 16384u;
    uint32_t max_h  = (hw_max_h > 0u && hw_max_h <= UINT32_MAX) ? (uint32_t)hw_max_h : 16384u;
    uint64_t max_sz = 256ull * 1024ull * 1024ull;
    if (temper) {
        if (temper->max_tex_dim_2d > 0u && temper->max_tex_dim_2d < max_w) max_w = temper->max_tex_dim_2d;
        if (temper->max_tex_dim_2d > 0u && temper->max_tex_dim_2d < max_h) max_h = temper->max_tex_dim_2d;
        if (temper->max_buffer_bytes > 0ull && temper->max_buffer_bytes < max_sz) {
            max_sz = temper->max_buffer_bytes;
        }
    }
    if (width == 0u || height == 0u || width > max_w || height > max_h) return NULL;
    uint32_t bpe = 0u;
    uint32_t fourcc = bs_iosurface_fourcc_for_fmt(pixel_format, &bpe);
    if (fourcc == 0u || bpe == 0u) return NULL;

    size_t hw_align = IOSurfaceGetPropertyAlignment(kIOSurfaceBytesPerRow);
    uint64_t align  = (hw_align >= 64u && (hw_align & (hw_align - 1u)) == 0u) ? (uint64_t)hw_align : 64ull;
    if (temper && temper->cache_line_bytes >= 64u &&
        (temper->cache_line_bytes & (temper->cache_line_bytes - 1u)) == 0u &&
        (uint64_t)temper->cache_line_bytes > align) {
        align = (uint64_t)temper->cache_line_bytes;
    }
    uint64_t bpr = (((uint64_t)width * (uint64_t)bpe) + (align - 1ull)) & ~(align - 1ull);
    uint64_t sz  = bpr * (uint64_t)height;
    if (bpr > UINT32_MAX || sz > max_sz) return NULL;

    int is_edr = (pixel_format == BS_IOSURF_MTL_RGBA16_FLOAT) ? 1 : 0;
    IOSurfaceRef surf = bs_iosurface_alloc_cf(width, height, bpe, bpr, sz, fourcc, is_edr);
    if (!surf) return NULL;

    bs_mem_iosurface_t *s = (bs_mem_iosurface_t *)bs_mem_host_calloc(mem, 1u, sizeof(*s));
    if (!s) {
        CFRelease(surf);
        return NULL;
    }
    s->mem    = mem;
    s->ref    = surf;
    s->width  = width;
    s->height = height;
    s->pitch  = (uint32_t)IOSurfaceGetBytesPerRow(surf);
    return s;
}

bs_mem_iosurface_t *bs_mem_iosurface_create(bs_mem_t *mem, uint32_t width, uint32_t height,
                                            uint32_t pixel_format) {
    return bs_mem_iosurface_create_for_temper(mem, NULL, width, height, pixel_format);
}

bs_mem_iosurface_t *bs_mem_iosurface_from_mach_port(bs_mem_t *mem, uint32_t mach_port) {
    if (mach_port == 0u) return NULL;
    IOSurfaceRef surf = IOSurfaceLookupFromMachPort((mach_port_t)mach_port);
    if (!surf) return NULL;
    bs_mem_iosurface_t *s = (bs_mem_iosurface_t *)bs_mem_host_calloc(mem, 1u, sizeof(*s));
    if (!s) {
        CFRelease(surf);
        return NULL;
    }
    s->mem    = mem;
    s->ref    = surf;
    s->width  = (uint32_t)IOSurfaceGetWidth(surf);
    s->height = (uint32_t)IOSurfaceGetHeight(surf);
    s->pitch  = (uint32_t)IOSurfaceGetBytesPerRow(surf);
    return s;
}

uint32_t bs_mem_iosurface_create_mach_port(const bs_mem_iosurface_t *surf) {
    if (!surf || !surf->ref) return 0u;
    return (uint32_t)IOSurfaceCreateMachPort(surf->ref);
}

void bs_mem_iosurface_release_mach_port(uint32_t mach_port) {
    if (mach_port != 0u) {
        (void)mach_port_deallocate(mach_task_self(), (mach_port_t)mach_port);
    }
}

void *bs_mem_iosurface_lock(bs_mem_iosurface_t *surf, uint32_t readonly, uint32_t *out_pitch) {
    if (!surf || !surf->ref) return NULL;
    IOSurfaceLockOptions opts = readonly ? kIOSurfaceLockReadOnly : 0;
    if (IOSurfaceLock(surf->ref, opts, NULL) != kIOReturnSuccess) return NULL;
    if (out_pitch) *out_pitch = surf->pitch;
    return IOSurfaceGetBaseAddress(surf->ref);
}

void bs_mem_iosurface_unlock(bs_mem_iosurface_t *surf, uint32_t readonly) {
    if (!surf || !surf->ref) return;
    IOSurfaceLockOptions opts = readonly ? kIOSurfaceLockReadOnly : 0;
    (void)IOSurfaceUnlock(surf->ref, opts, NULL);
}

void *bs_mem_iosurface_ref(const bs_mem_iosurface_t *surf) {
    return (surf && surf->ref) ? (void *)surf->ref : NULL;
}

void bs_mem_iosurface_get_info(const bs_mem_iosurface_t *surf,
                               uint32_t *out_w, uint32_t *out_h, uint32_t *out_pitch) {
    if (out_w)     *out_w     = surf ? surf->width  : 0u;
    if (out_h)     *out_h     = surf ? surf->height : 0u;
    if (out_pitch) *out_pitch = surf ? surf->pitch  : 0u;
}

void bs_mem_iosurface_destroy(bs_mem_iosurface_t *surf) {
    if (!surf) return;
    if (surf->ref) {
        CFRelease(surf->ref);
        surf->ref = NULL;
    }
    bs_mem_t *mem = surf->mem;
    bs_mem_host_free(mem, surf);
}
