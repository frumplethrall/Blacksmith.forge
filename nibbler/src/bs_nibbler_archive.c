/*
 * Blacksmith/nibbler/src/bs_nibbler_archive.c
 * Layer 0 Pure-C23 Crash-Safe PKZIP 2.0 `.nibble` Archive Writer & Reader.
 *
 * Writes standard PKZIP 2.0 archives using Bellows raw DEFLATE (with automatic
 * STORE fallback for small or already-compressed payloads) and hardware IEEE
 * CRC-32 (`bs_hash_crc32_bytes`). Every commit rewrites the Central Directory
 * + EOCD and truncates/flushes so on-disk `.nibble` files remain valid ZIPs
 * even if the host process crashes mid-session.
 *
 * ZERO direct OS/POSIX/libz calls, ZERO raw libc memory ops, ZERO mutable globals.
 */
#include "bs_nibbler_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NIB_ZIP_SIG_LFH       0x04034B50u
#define NIB_ZIP_SIG_CDH       0x02014B50u
#define NIB_ZIP_SIG_EOCD      0x06054B50u
#define NIB_ZIP_VER_20        20u
#define NIB_ZIP_FLAG_UTF8     0x0800u
#define NIB_ZIP_METHOD_STORE  0u
#define NIB_ZIP_METHOD_DEFL   8u
#define NIB_ZIP_LFH_SZ        30u
#define NIB_ZIP_CDH_SZ        46u
#define NIB_ZIP_EOCD_SZ       22u
#define NIB_ZIP_MAX_ENTRIES   65535u
#define NIB_ZIP_MAX_FILE_SZ   (256u * 1024u * 1024u)
#define NIB_ZIP_MAX_DEPTH     16u
#define NIB_ZIP_MAX_ARCHIVE   0xFFFFFF00u

typedef struct nib_zip_ent {
    char     name[256];
    uint32_t local_off;
    uint32_t data_end;
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint32_t crc32;
    uint16_t method;
    uint16_t mod_time;
    uint16_t mod_date;
} nib_zip_ent_t;

struct bs_nibbler_archive {
    bs_mem_t      *mem;
    bs_os_file_t  *fp;
    char           path[BS_NIB_PATH_CAP];
    int            writable;
    int            dirty;
    uint32_t       data_end;
    uint64_t       file_sz;
    nib_zip_ent_t *entries;
    uint32_t       count;
    uint32_t       cap;
};

static void zip_wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void zip_wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint16_t zip_rd16(const uint8_t *p) {
    return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}

static uint32_t zip_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void zip_dos_now(uint16_t *out_time, uint16_t *out_date) {
    uint16_t dtime = 0u;
    uint16_t ddate = 0x5421u; /* 2022-01-01 fallback */
    char buf[32];
    if (bs_os_format_local_time(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S") == 0 && strlen(buf) >= 19u) {
        unsigned yr = (unsigned)strtoul(buf + 0, nullptr, 10);
        unsigned mo = (unsigned)strtoul(buf + 5, nullptr, 10);
        unsigned dy = (unsigned)strtoul(buf + 8, nullptr, 10);
        unsigned hr = (unsigned)strtoul(buf + 11, nullptr, 10);
        unsigned mi = (unsigned)strtoul(buf + 14, nullptr, 10);
        unsigned sc = (unsigned)strtoul(buf + 17, nullptr, 10);
        if (yr >= 1980u && yr <= 2107u && mo >= 1u && mo <= 12u && dy >= 1u && dy <= 31u) {
            ddate = (uint16_t)(((yr - 1980u) << 9) | (mo << 5) | dy);
            dtime = (uint16_t)(((hr & 31u) << 11) | ((mi & 63u) << 5) | ((sc >> 1) & 31u));
        }
    }
    *out_time = dtime;
    *out_date = ddate;
}

static int zip_sanitize_name(const char *raw, char *out, size_t cap) {
    if (!raw || !out || cap < 2u) return -1;
    while (*raw == '/' || *raw == '\\') raw++;
    size_t pos = 0u;
    for (const char *p = raw; *p != '\0'; p++) {
        char ch = (*p == '\\') ? '/' : *p;
        if (ch == '/' && (pos == 0u || out[pos - 1u] == '/')) continue;
        if (pos + 1u >= cap) return -1;
        out[pos++] = ch;
    }
    while (pos > 0u && out[pos - 1u] == '/') pos--;
    out[pos] = '\0';
    if (pos == 0u) return -1;
    const char *seg = out;
    while (*seg != '\0') {
        const char *sl = strchr(seg, '/');
        size_t slen = sl ? (size_t)(sl - seg) : strlen(seg);
        if (slen == 2u && seg[0] == '.' && seg[1] == '.') return -1;
        if (!sl) break;
        seg = sl + 1;
    }
    return 0;
}

static int zip_should_store(const char *name, size_t len) {
    if (len < 64u || !name) return 1;
    const char *dot = strrchr(name, '.');
    if (!dot) return 0;
    static const char *const kPrecomp[6] = { ".png", ".jpg", ".jpeg", ".zip", ".gz", ".nibble" };
    for (uint32_t i = 0u; i < 6u; i++) {
        if (strcasecmp(dot, kPrecomp[i]) == 0) return 1;
    }
    return 0;
}

static void zip_ensure_parent_dir(const char *path) {
    if (!path || path[0] == '\0') return;
    const char *sl = strrchr(path, '/');
    if (!sl || sl == path) return;
    size_t dlen = (size_t)(sl - path);
    if (dlen >= BS_NIB_PATH_CAP) return;
    char dir[BS_NIB_PATH_CAP];
    (void)bs_mem_copy(nullptr, dir, sizeof(dir), path, dlen);
    dir[dlen] = '\0';
    (void)bs_os_mkdir_p(dir);
}

static int zip_ensure_cap(bs_nibbler_archive_t *ar, uint32_t need) {
    if (need <= ar->cap) return 0;
    if (need > NIB_ZIP_MAX_ENTRIES) return -1;
    uint32_t ncap = (ar->cap == 0u) ? 16u : ar->cap;
    while (ncap < need) {
        ncap = (ncap < (NIB_ZIP_MAX_ENTRIES / 2u)) ? (ncap * 2u) : NIB_ZIP_MAX_ENTRIES;
    }
    nib_zip_ent_t *next = (nib_zip_ent_t *)bs_mem_host_realloc(
        ar->mem, ar->entries, (uint64_t)ncap * sizeof(*next), 16u);
    if (!next) return -1;
    ar->entries = next;
    ar->cap     = ncap;
    return 0;
}

static int zip_find_entry(const bs_nibbler_archive_t *ar, const char *name) {
    if (!ar || !name) return -1;
    for (uint32_t i = 0u; i < ar->count; i++) {
        if (strcmp(ar->entries[i].name, name) == 0) return (int)i;
    }
    return -1;
}

static int zip_locate_eocd(bs_os_file_t *fp, bs_mem_t *mem, uint64_t file_sz,
                           uint16_t *out_cnt, uint32_t *out_cd_sz, uint32_t *out_cd_off) {
    if (file_sz < NIB_ZIP_EOCD_SZ) return -1;
    uint64_t scan_len = (file_sz > 65557ull) ? 65557ull : file_sz;
    uint64_t start_off = file_sz - scan_len;
    uint8_t *tail = (uint8_t *)bs_mem_host_alloc(mem, scan_len, 16u);
    if (!tail) return -1;
    int rc = -1;
    if (bs_os_file_seek(fp, (int64_t)start_off, BS_OS_SEEK_SET) == 0 &&
        bs_os_file_read(fp, tail, (size_t)scan_len) == (size_t)scan_len) {
        for (size_t i = (size_t)scan_len - NIB_ZIP_EOCD_SZ + 1u; i > 0u; i--) {
            size_t pos = i - 1u;
            if (zip_rd32(tail + pos) != NIB_ZIP_SIG_EOCD) continue;
            uint16_t cmt = zip_rd16(tail + pos + 20u);
            if (pos + NIB_ZIP_EOCD_SZ + (size_t)cmt != (size_t)scan_len) continue;
            *out_cnt    = zip_rd16(tail + pos + 10u);
            *out_cd_sz  = zip_rd32(tail + pos + 12u);
            *out_cd_off = zip_rd32(tail + pos + 16u);
            rc = 0;
            break;
        }
    }
    bs_mem_host_free(mem, tail);
    return rc;
}

static int zip_parse_cd(bs_nibbler_archive_t *ar, uint64_t file_sz) {
    uint16_t count = 0u;
    uint32_t cd_sz = 0u, cd_off = 0u;
    if (zip_locate_eocd(ar->fp, ar->mem, file_sz, &count, &cd_sz, &cd_off) != 0) return -1;
    if ((uint64_t)cd_off + (uint64_t)cd_sz > file_sz) return -1;
    if (count == 0u) {
        ar->count    = 0u;
        ar->data_end = cd_off;
        return 0;
    }
    if (zip_ensure_cap(ar, count) != 0) return -1;
    uint8_t *cd = (uint8_t *)bs_mem_host_alloc(ar->mem, cd_sz, 16u);
    if (!cd) return -1;
    int ok = (bs_os_file_seek(ar->fp, (int64_t)cd_off, BS_OS_SEEK_SET) == 0 &&
              bs_os_file_read(ar->fp, cd, cd_sz) == cd_sz) ? 1 : 0;
    uint32_t pos = 0u;
    uint32_t parsed = 0u;
    while (ok && parsed < count) {
        if (pos + NIB_ZIP_CDH_SZ > cd_sz || zip_rd32(cd + pos) != NIB_ZIP_SIG_CDH) { ok = 0; break; }
        uint16_t nlen = zip_rd16(cd + pos + 28u);
        uint16_t elen = zip_rd16(cd + pos + 30u);
        uint16_t clen = zip_rd16(cd + pos + 32u);
        uint32_t step = NIB_ZIP_CDH_SZ + (uint32_t)nlen + (uint32_t)elen + (uint32_t)clen;
        if (pos + step > cd_sz || nlen == 0u || nlen >= sizeof(ar->entries[0].name)) { ok = 0; break; }
        nib_zip_ent_t *e = &ar->entries[parsed];
        (void)bs_mem_zero(ar->mem, e, sizeof(*e));
        e->method      = zip_rd16(cd + pos + 10u);
        e->mod_time    = zip_rd16(cd + pos + 12u);
        e->mod_date    = zip_rd16(cd + pos + 14u);
        e->crc32       = zip_rd32(cd + pos + 16u);
        e->comp_size   = zip_rd32(cd + pos + 20u);
        e->uncomp_size = zip_rd32(cd + pos + 24u);
        e->local_off   = zip_rd32(cd + pos + 42u);
        e->data_end    = e->local_off + NIB_ZIP_LFH_SZ + (uint32_t)nlen + e->comp_size;
        (void)bs_mem_copy(ar->mem, e->name, sizeof(e->name), cd + pos + NIB_ZIP_CDH_SZ, nlen);
        e->name[nlen] = '\0';
        pos += step;
        parsed++;
    }
    bs_mem_host_free(ar->mem, cd);
    if (!ok) return -1;
    ar->count    = parsed;
    ar->data_end = cd_off;
    return 0;
}

bs_nibbler_archive_t *bs_nibbler_archive_open(bs_mem_t *mem, const char *path) {
    if (!path || path[0] == '\0') return nullptr;
    zip_ensure_parent_dir(path);

    bs_nibbler_archive_t *ar = (bs_nibbler_archive_t *)bs_mem_host_calloc(mem, 1u, sizeof(*ar));
    if (!ar) return nullptr;
    ar->mem      = mem;
    ar->writable = 1;
    size_t plen = strlen(path);
    if (plen >= sizeof(ar->path)) plen = sizeof(ar->path) - 1u;
    (void)bs_mem_copy(mem, ar->path, sizeof(ar->path), path, plen);
    ar->path[plen] = '\0';

    bs_os_stat_t st;
    if (bs_os_stat(path, &st) == 0 && !st.is_dir && st.byte_size >= NIB_ZIP_EOCD_SZ) {
        ar->fp = bs_os_file_open(path, BS_OS_FILE_READ_WRITE);
        if (ar->fp && zip_parse_cd(ar, st.byte_size) == 0) {
            ar->file_sz = st.byte_size;
            return ar;
        }
        if (ar->fp) {
            (void)bs_os_file_close(ar->fp);
            ar->fp = nullptr;
        }
        ar->count    = 0u;
        ar->data_end = 0u;
        ar->file_sz  = 0ull;
    }

    ar->fp = bs_os_file_open(path, BS_OS_FILE_READ_WRITE_TRUNC);
    if (!ar->fp) {
        bs_mem_host_free(mem, ar->entries);
        bs_mem_host_free(mem, ar);
        return nullptr;
    }
    ar->dirty = 1;
    return ar;
}

bs_nibbler_archive_t *bs_nib_archive_open_locked(bs_mem_t *mem, const char *path, int *out_busy) {
    if (out_busy) *out_busy = 0;
    if (!path || path[0] == '\0') return nullptr;
    zip_ensure_parent_dir(path);

    bs_os_file_t *fp = bs_os_file_open_locked(path, 1, out_busy);
    if (!fp) return nullptr;

    bs_nibbler_archive_t *ar = (bs_nibbler_archive_t *)bs_mem_host_calloc(mem, 1u, sizeof(*ar));
    if (!ar) {
        (void)bs_os_file_close(fp);
        return nullptr;
    }
    ar->mem      = mem;
    ar->fp       = fp;
    ar->writable = 1;
    ar->dirty    = 1;
    size_t plen = strlen(path);
    if (plen >= sizeof(ar->path)) plen = sizeof(ar->path) - 1u;
    (void)bs_mem_copy(mem, ar->path, sizeof(ar->path), path, plen);
    ar->path[plen] = '\0';
    return ar;
}

void bs_nib_archive_drop_tail(bs_nibbler_archive_t *ar, const char *entry_name) {
    if (!ar || !ar->writable || ar->count == 0u || !entry_name) return;
    char norm[256];
    if (zip_sanitize_name(entry_name, norm, sizeof(norm)) != 0) return;
    nib_zip_ent_t *last = &ar->entries[ar->count - 1u];
    if (strcmp(last->name, norm) == 0) {
        ar->data_end = last->local_off;
        ar->count--;
        ar->dirty = 1;
    }
}

static int zip_compact_remove_entry(bs_nibbler_archive_t *ar, uint32_t idx) {
    if (!ar || !ar->fp || idx + 1u >= ar->count) return -1;
    uint32_t dst_off = ar->entries[idx].local_off;
    uint32_t src_off = ar->entries[idx + 1u].local_off;
    if (src_off < dst_off || ar->data_end < src_off) return -1;
    uint32_t shift = src_off - dst_off;
    uint32_t rem   = ar->data_end - src_off;
    bs_os_file_flush(ar->fp);
    uint8_t chunk[16384];
    uint32_t copied = 0u;
    while (copied < rem) {
        size_t want = ((rem - copied) > sizeof(chunk)) ? sizeof(chunk) : (size_t)(rem - copied);
        if (bs_os_file_seek(ar->fp, (int64_t)(src_off + copied), BS_OS_SEEK_SET) != 0 ||
            bs_os_file_read(ar->fp, chunk, want) != want ||
            bs_os_file_seek(ar->fp, (int64_t)(dst_off + copied), BS_OS_SEEK_SET) != 0 ||
            bs_os_file_write(ar->fp, chunk, want) != want) {
            return -1;
        }
        copied += (uint32_t)want;
    }
    bs_os_file_flush(ar->fp);
    for (uint32_t i = idx; i + 1u < ar->count; i++) {
        (void)bs_mem_copy(ar->mem, &ar->entries[i], sizeof(ar->entries[i]),
                          &ar->entries[i + 1u], sizeof(ar->entries[i + 1u]));
        ar->entries[i].local_off -= shift;
        ar->entries[i].data_end  -= shift;
    }
    ar->count--;
    ar->data_end -= shift;
    ar->dirty = 1;
    return 0;
}

int bs_nibbler_archive_add_bytes(bs_nibbler_archive_t *ar, const char *entry_name,
                                 const void *data, size_t len) {
    if (!ar || !ar->writable || !ar->fp || !entry_name) return -1;
    if (len > 0u && !data) return -1;
    if (len > NIB_ZIP_MAX_FILE_SZ) return -1;

    char norm[256];
    if (zip_sanitize_name(entry_name, norm, sizeof(norm)) != 0) return -1;
    uint16_t nlen = (uint16_t)strlen(norm);

    int existing = zip_find_entry(ar, norm);
    if (existing < 0 && zip_ensure_cap(ar, ar->count + 1u) != 0) return -1;
    if (existing >= 0 && (uint32_t)existing < ar->count - 1u) {
        if (zip_compact_remove_entry(ar, (uint32_t)existing) != 0) return -1;
        existing = -1;
    }

    uint32_t write_off = ar->data_end;
    if (existing >= 0 && (uint32_t)existing == ar->count - 1u) {
        write_off = ar->entries[existing].local_off;
    }

    uint32_t crc = bs_hash_crc32_bytes(BS_HASH_CRC32_SEED, data, len);
    uint16_t method = NIB_ZIP_METHOD_STORE;
    const void *payload = data;
    size_t comp_len = len;
    uint8_t *comp_buf = nullptr;

    if (!zip_should_store(norm, len)) {
        comp_buf = (uint8_t *)bs_mem_host_alloc(ar->mem, len, 16u);
        if (comp_buf) {
            size_t out_n = 0u;
            if (bs_os_deflate_raw(data, len, comp_buf, len - 1u, &out_n) == 0 && out_n < len) {
                method   = NIB_ZIP_METHOD_DEFL;
                payload  = comp_buf;
                comp_len = out_n;
            }
        }
    }

    uint64_t rec_sz = (uint64_t)NIB_ZIP_LFH_SZ + (uint64_t)nlen + (uint64_t)comp_len;
    if ((uint64_t)write_off + rec_sz > (uint64_t)NIB_ZIP_MAX_ARCHIVE) {
        bs_mem_host_free(ar->mem, comp_buf);
        return -1;
    }

    uint16_t dtime = 0u, ddate = 0u;
    zip_dos_now(&dtime, &ddate);

    uint8_t lfh[NIB_ZIP_LFH_SZ];
    zip_wr32(lfh + 0u,  NIB_ZIP_SIG_LFH);
    zip_wr16(lfh + 4u,  NIB_ZIP_VER_20);
    zip_wr16(lfh + 6u,  NIB_ZIP_FLAG_UTF8);
    zip_wr16(lfh + 8u,  method);
    zip_wr16(lfh + 10u, dtime);
    zip_wr16(lfh + 12u, ddate);
    zip_wr32(lfh + 14u, crc);
    zip_wr32(lfh + 18u, (uint32_t)comp_len);
    zip_wr32(lfh + 22u, (uint32_t)len);
    zip_wr16(lfh + 26u, nlen);
    zip_wr16(lfh + 28u, 0u);

    int ok = (bs_os_file_seek(ar->fp, (int64_t)write_off, BS_OS_SEEK_SET) == 0 &&
              bs_os_file_write(ar->fp, lfh, sizeof(lfh)) == sizeof(lfh) &&
              bs_os_file_write(ar->fp, norm, nlen) == nlen &&
              (comp_len == 0u || bs_os_file_write(ar->fp, payload, comp_len) == comp_len)) ? 1 : 0;
    bs_mem_host_free(ar->mem, comp_buf);
    if (!ok) return -1;

    nib_zip_ent_t *ent = (existing >= 0) ? &ar->entries[existing] : &ar->entries[ar->count++];
    (void)bs_mem_zero(ar->mem, ent, sizeof(*ent));
    (void)bs_mem_copy(ar->mem, ent->name, sizeof(ent->name), norm, (size_t)nlen + 1u);
    ent->local_off   = write_off;
    ent->data_end    = write_off + (uint32_t)rec_sz;
    ent->comp_size   = (uint32_t)comp_len;
    ent->uncomp_size = (uint32_t)len;
    ent->crc32       = crc;
    ent->method      = method;
    ent->mod_time    = dtime;
    ent->mod_date    = ddate;
    ar->data_end     = ent->data_end;
    ar->dirty        = 1;
    return 0;
}

int bs_nibbler_archive_add_file(bs_nibbler_archive_t *ar, const char *entry_name,
                                const char *src_path) {
    if (!ar || !entry_name || !src_path || src_path[0] == '\0') return -1;
    size_t flen = 0u;
    void *buf = bs_os_read_file_alloc(ar->mem, src_path, NIB_ZIP_MAX_FILE_SZ, &flen);
    if (!buf) return -1;
    int rc = bs_nibbler_archive_add_bytes(ar, entry_name, buf, flen);
    bs_mem_host_free(ar->mem, buf);
    return rc;
}

typedef struct zip_ingest_ctx {
    bs_nibbler_archive_t *ar;
    const char           *prefix;
    uint32_t              depth;
    int                   failed;
} zip_ingest_ctx_t;

static int zip_ingest_dir_rec(bs_nibbler_archive_t *ar, const char *prefix,
                              const char *src_dir, uint32_t depth);

static int zip_ingest_cb(const char *entry_name, const char *full_path, void *user_ctx) {
    zip_ingest_ctx_t *ctx = (zip_ingest_ctx_t *)user_ctx;
    if (!ctx || !entry_name || !full_path) return 1;
    bs_os_stat_t st;
    if (bs_os_lstat(full_path, &st) != 0 || st.is_symlink) return 0;

    char rel[256];
    int n = (ctx->prefix && ctx->prefix[0] != '\0')
                ? snprintf(rel, sizeof(rel), "%s/%s", ctx->prefix, entry_name)
                : snprintf(rel, sizeof(rel), "%s", entry_name);
    if (n <= 0 || (size_t)n >= sizeof(rel)) {
        ctx->failed = 1;
        return 1;
    }
    if (st.is_dir) {
        if (zip_ingest_dir_rec(ctx->ar, rel, full_path, ctx->depth + 1u) != 0) {
            ctx->failed = 1;
            return 1;
        }
        return 0;
    }
    if (bs_nibbler_archive_add_file(ctx->ar, rel, full_path) != 0) {
        ctx->failed = 1;
        return 1;
    }
    return 0;
}

static int zip_ingest_dir_rec(bs_nibbler_archive_t *ar, const char *prefix,
                              const char *src_dir, uint32_t depth) {
    if (depth > NIB_ZIP_MAX_DEPTH) return -1;
    zip_ingest_ctx_t ctx = { ar, prefix, depth, 0 };
    if (bs_os_dir_scan_all(src_dir, zip_ingest_cb, &ctx) < 0) return -1;
    return ctx.failed ? -1 : 0;
}

int bs_nibbler_archive_ingest_dir(bs_nibbler_archive_t *ar, const char *prefix,
                                  const char *src_dir, int delete_src) {
    if (!ar || !ar->writable || !src_dir || src_dir[0] == '\0') return -1;
    char norm_pfx[256];
    norm_pfx[0] = '\0';
    if (prefix && prefix[0] != '\0') {
        if (zip_sanitize_name(prefix, norm_pfx, sizeof(norm_pfx)) != 0) return -1;
    }
    if (zip_ingest_dir_rec(ar, norm_pfx, src_dir, 0u) != 0) return -1;
    if (bs_nibbler_archive_commit(ar) != 0) return -1;
    if (delete_src) (void)bs_os_remove_tree(src_dir);
    return 0;
}

int bs_nibbler_archive_commit(bs_nibbler_archive_t *ar) {
    if (!ar || !ar->writable || !ar->fp) return -1;
    if (bs_os_file_seek(ar->fp, (int64_t)ar->data_end, BS_OS_SEEK_SET) != 0) return -1;

    uint32_t cd_sz = 0u;
    for (uint32_t i = 0u; i < ar->count; i++) {
        const nib_zip_ent_t *e = &ar->entries[i];
        uint16_t nlen = (uint16_t)strlen(e->name);
        uint8_t cdh[NIB_ZIP_CDH_SZ];
        (void)bs_mem_zero(ar->mem, cdh, sizeof(cdh));
        zip_wr32(cdh + 0u,  NIB_ZIP_SIG_CDH);
        zip_wr16(cdh + 4u,  NIB_ZIP_VER_20);
        zip_wr16(cdh + 6u,  NIB_ZIP_VER_20);
        zip_wr16(cdh + 8u,  NIB_ZIP_FLAG_UTF8);
        zip_wr16(cdh + 10u, e->method);
        zip_wr16(cdh + 12u, e->mod_time);
        zip_wr16(cdh + 14u, e->mod_date);
        zip_wr32(cdh + 16u, e->crc32);
        zip_wr32(cdh + 20u, e->comp_size);
        zip_wr32(cdh + 24u, e->uncomp_size);
        zip_wr16(cdh + 28u, nlen);
        zip_wr32(cdh + 42u, e->local_off);
        if (bs_os_file_write(ar->fp, cdh, sizeof(cdh)) != sizeof(cdh) ||
            bs_os_file_write(ar->fp, e->name, nlen) != nlen) {
            return -1;
        }
        cd_sz += (uint32_t)sizeof(cdh) + (uint32_t)nlen;
    }

    uint8_t eocd[NIB_ZIP_EOCD_SZ];
    (void)bs_mem_zero(ar->mem, eocd, sizeof(eocd));
    zip_wr32(eocd + 0u,  NIB_ZIP_SIG_EOCD);
    zip_wr16(eocd + 8u,  (uint16_t)ar->count);
    zip_wr16(eocd + 10u, (uint16_t)ar->count);
    zip_wr32(eocd + 12u, cd_sz);
    zip_wr32(eocd + 16u, ar->data_end);
    if (bs_os_file_write(ar->fp, eocd, sizeof(eocd)) != sizeof(eocd)) return -1;

    uint64_t final_sz = (uint64_t)ar->data_end + (uint64_t)cd_sz + (uint64_t)sizeof(eocd);
    if (final_sz < ar->file_sz) {
        if (bs_os_file_truncate(ar->fp, final_sz) != 0) return -1;
    }
    bs_os_file_flush(ar->fp);
    ar->file_sz = final_sz;
    ar->dirty   = 0;
    return 0;
}

void bs_nibbler_archive_close(bs_nibbler_archive_t *ar) {
    if (!ar) return;
    if (ar->writable && ar->dirty) (void)bs_nibbler_archive_commit(ar);
    if (ar->fp) {
        (void)bs_os_file_close(ar->fp);
        ar->fp = nullptr;
    }
    bs_mem_t *mem = ar->mem;
    bs_mem_host_free(mem, ar->entries);
    bs_mem_host_free(mem, ar);
}

bs_nibbler_archive_t *bs_nibbler_archive_read_open(bs_mem_t *mem, const char *path) {
    if (!path || path[0] == '\0') return nullptr;
    bs_os_stat_t st;
    if (bs_os_stat(path, &st) != 0 || st.is_dir || st.byte_size < NIB_ZIP_EOCD_SZ) return nullptr;

    bs_nibbler_archive_t *ar = (bs_nibbler_archive_t *)bs_mem_host_calloc(mem, 1u, sizeof(*ar));
    if (!ar) return nullptr;
    ar->mem     = mem;
    ar->file_sz = st.byte_size;
    ar->fp      = bs_os_file_open(path, BS_OS_FILE_READ);
    if (!ar->fp || zip_parse_cd(ar, st.byte_size) != 0) {
        bs_nibbler_archive_read_close(ar);
        return nullptr;
    }
    return ar;
}

uint32_t bs_nibbler_archive_entry_count(const bs_nibbler_archive_t *ar) {
    return ar ? ar->count : 0u;
}

int bs_nibbler_archive_entry_info(const bs_nibbler_archive_t *ar, uint32_t idx,
                                  bs_nibbler_archive_entry_t *out) {
    if (!ar || !out || idx >= ar->count) return -1;
    const nib_zip_ent_t *e = &ar->entries[idx];
    (void)bs_mem_zero(nullptr, out, sizeof(*out));
    (void)bs_mem_copy(nullptr, out->name, sizeof(out->name), e->name, sizeof(e->name));
    out->comp_size   = e->comp_size;
    out->uncomp_size = e->uncomp_size;
    out->crc32       = e->crc32;
    out->method      = e->method;
    return 0;
}

int bs_nibbler_archive_extract(const bs_nibbler_archive_t *ar, const char *entry_name,
                               bs_mem_t *mem, void **out_data, size_t *out_len) {
    if (out_data) *out_data = nullptr;
    if (out_len) *out_len = 0u;
    if (!ar || !ar->fp || !entry_name || !out_data || !out_len) return -1;

    char norm[256];
    if (zip_sanitize_name(entry_name, norm, sizeof(norm)) != 0) return -1;
    int idx = zip_find_entry(ar, norm);
    if (idx < 0) return -1;

    const nib_zip_ent_t *e = &ar->entries[idx];
    if (e->uncomp_size > NIB_ZIP_MAX_FILE_SZ || e->comp_size > NIB_ZIP_MAX_FILE_SZ) return -1;
    if (e->method == NIB_ZIP_METHOD_STORE && e->comp_size != e->uncomp_size) return -1;
    uint8_t lfh[NIB_ZIP_LFH_SZ];
    if (bs_os_file_seek(ar->fp, (int64_t)e->local_off, BS_OS_SEEK_SET) != 0 ||
        bs_os_file_read(ar->fp, lfh, sizeof(lfh)) != sizeof(lfh) ||
        zip_rd32(lfh) != NIB_ZIP_SIG_LFH) {
        return -1;
    }
    uint64_t data_off = (uint64_t)e->local_off + (uint64_t)NIB_ZIP_LFH_SZ +
                        (uint64_t)zip_rd16(lfh + 26u) + (uint64_t)zip_rd16(lfh + 28u);
    if (data_off > ar->file_sz || (uint64_t)e->comp_size > ar->file_sz - data_off) return -1;
    if (bs_os_file_seek(ar->fp, (int64_t)data_off, BS_OS_SEEK_SET) != 0) return -1;

    uint8_t *out = (uint8_t *)bs_mem_host_alloc(mem, (uint64_t)e->uncomp_size + 1u, 16u);
    if (!out) return -1;

    int ok = 0;
    if (e->method == NIB_ZIP_METHOD_STORE) {
        ok = (e->comp_size == e->uncomp_size &&
              (e->uncomp_size == 0u || bs_os_file_read(ar->fp, out, e->uncomp_size) == e->uncomp_size)) ? 1 : 0;
    } else if (e->method == NIB_ZIP_METHOD_DEFL) {
        uint8_t *comp = (uint8_t *)bs_mem_host_alloc(mem, e->comp_size ? (uint64_t)e->comp_size : 1u, 16u);
        size_t dec_n = 0u;
        if (comp &&
            (e->comp_size == 0u || bs_os_file_read(ar->fp, comp, e->comp_size) == e->comp_size) &&
            bs_os_inflate_raw(comp, e->comp_size, out, e->uncomp_size, &dec_n) == 0 &&
            dec_n == (size_t)e->uncomp_size) {
            ok = 1;
        }
        bs_mem_host_free(mem, comp);
    }

    if (!ok || bs_hash_crc32_bytes(BS_HASH_CRC32_SEED, out, e->uncomp_size) != e->crc32) {
        bs_mem_host_free(mem, out);
        return -1;
    }
    out[e->uncomp_size] = '\0';
    *out_data = out;
    *out_len  = (size_t)e->uncomp_size;
    return 0;
}

void bs_nibbler_archive_read_close(bs_nibbler_archive_t *ar) {
    bs_nibbler_archive_close(ar);
}
