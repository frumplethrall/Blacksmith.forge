/*
 * Blacksmith/bellows/src/bs_bellows_compress.c
 * Isolated selective-archive pure-C23 raw RFC 1951 DEFLATE / INFLATE owner (Bellows).
 *
 * Kept in its own translation unit inside libbs_bellows.a so only targets that
 * reference bs_os_deflate_raw / bs_os_inflate_raw pull system /usr/lib/libz.1.dylib.
 * Routes all zlib internal allocations through bs_mem_host_calloc / bs_mem_host_free.
 *
 * ZERO mutable globals (Gate A6a), ZERO raw libc memory primitives (Gate A21).
 */
#include "bs_bellows_os.h"
#include "bs_bellows_mem_ops.h"

#include <limits.h>
#include <zlib.h>

static voidpf bs_z_alloc(voidpf opaque, uInt items, uInt size) {
    (void)opaque;
    if (items == 0u || size == 0u) return Z_NULL;
    return bs_mem_host_calloc(nullptr, (uint64_t)items, (uint64_t)size);
}

static void bs_z_free(voidpf opaque, voidpf address) {
    (void)opaque;
    if (address) bs_mem_host_free(nullptr, address);
}

int bs_os_deflate_raw(const void *src, size_t src_len,
                      void *dst, size_t dst_cap, size_t *out_len) {
    if (out_len) *out_len = 0u;
    if (!out_len) return -1;
    if ((src_len > 0u && !src) || (dst_cap > 0u && !dst)) return -1;
    if (src_len > (size_t)UINT_MAX || dst_cap > (size_t)UINT_MAX) return -1;

    z_stream zs;
    (void)bs_mem_zero(nullptr, &zs, sizeof(zs));
    zs.zalloc = bs_z_alloc;
    zs.zfree  = bs_z_free;
    zs.opaque = Z_NULL;

    if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED,
                     -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        return -1;
    }

    static const uint8_t kEmptyByte = 0u;
    zs.next_in   = (Bytef *)(uintptr_t)(src ? src : (const void *)&kEmptyByte);
    zs.avail_in  = (uInt)src_len;
    zs.next_out  = (Bytef *)dst;
    zs.avail_out = (uInt)dst_cap;

    int rc = deflate(&zs, Z_FINISH);
    size_t produced = (size_t)zs.total_out;
    (void)deflateEnd(&zs);
    if (rc != Z_STREAM_END) return -1;

    *out_len = produced;
    return 0;
}

int bs_os_inflate_raw(const void *src, size_t src_len,
                      void *dst, size_t dst_cap, size_t *out_len) {
    if (out_len) *out_len = 0u;
    if (!out_len) return -1;
    if ((src_len > 0u && !src) || (dst_cap > 0u && !dst)) return -1;
    if (src_len > (size_t)UINT_MAX || dst_cap > (size_t)UINT_MAX) return -1;

    z_stream zs;
    (void)bs_mem_zero(nullptr, &zs, sizeof(zs));
    zs.zalloc = bs_z_alloc;
    zs.zfree  = bs_z_free;
    zs.opaque = Z_NULL;

    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) return -1;

    static const uint8_t kEmptyByte = 0u;
    zs.next_in   = (Bytef *)(uintptr_t)(src ? src : (const void *)&kEmptyByte);
    zs.avail_in  = (uInt)src_len;
    zs.next_out  = (Bytef *)dst;
    zs.avail_out = (uInt)dst_cap;

    int rc = inflate(&zs, Z_FINISH);
    size_t produced = (size_t)zs.total_out;
    (void)inflateEnd(&zs);
    if (rc != Z_STREAM_END) return -1;

    *out_len = produced;
    return 0;
}
