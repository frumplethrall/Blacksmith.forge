/*
 * Blacksmith/shopkeep/runner/src/bs_shopkeep_pe_probe.c
 * Pure-C23 seek-based Windows PE inspector (arch, ARM64EC CHPE, >4 MiB
 * import-table scan, and sibling DLSS marker scan) via Bellows OS I/O.
 *
 * ZERO mutable globals (Gate A6a), ZERO raw libc file/mem primitives (Gate A21),
 * ZERO Forge/Core/OS dependencies outside Bellows (Gate A27).
 */
#include "bs_shopkeep_pe_probe.h"

#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define BS_PE_MAX_SECTIONS    256u
#define BS_PE_MAX_IMPORTS     4096u
#define BS_PE_IMPORT_BATCH    64u
#define BS_PE_CHPE_OFF_IN_LC  0xC8u
#define BS_PE_LC_MIN_CHPE_SZ  0xD0u

typedef struct pe_sec_map {
    uint32_t vrva;
    uint32_t raw_sz;
    uint32_t raw_off;
} pe_sec_map_t;

typedef struct pe_mach_entry {
    uint16_t     machine;
    bs_pe_arch_t arch;
} pe_mach_entry_t;

typedef struct pe_api_entry {
    const char *dll_name;
    uint32_t    bit;
} pe_api_entry_t;

static const pe_mach_entry_t kPeMachTable[4] = {
    { 0x014Cu, BS_PE_ARCH_X86     },
    { 0x8664u, BS_PE_ARCH_X64     },
    { 0xAA64u, BS_PE_ARCH_ARM64   },
    { 0xA641u, BS_PE_ARCH_ARM64EC },
};

static const pe_api_entry_t kPeApiTable[11] = {
    { "vulkan-1.dll",  BS_PE_API_VULKAN   },
    { "d3d8.dll",      BS_PE_API_D3D8     },
    { "d3d9.dll",      BS_PE_API_D3D9     },
    { "d3d10.dll",     BS_PE_API_D3D10    },
    { "d3d10_1.dll",   BS_PE_API_D3D10    },
    { "d3d10core.dll", BS_PE_API_D3D10    },
    { "d3d11.dll",     BS_PE_API_D3D11    },
    { "dxgi.dll",      BS_PE_API_DXGI     },
    { "opengl32.dll",  BS_PE_API_OPENGL32 },
    { "d3d12.dll",     BS_PE_API_D3D12    },
    { "d3d12core.dll", BS_PE_API_D3D12    },
};

static const char *const kPeArchNames[5] = {
    "unknown", /* BS_PE_ARCH_UNKNOWN */
    "x86",     /* BS_PE_ARCH_X86     */
    "x64",     /* BS_PE_ARCH_X64     */
    "arm64",   /* BS_PE_ARCH_ARM64   */
    "arm64ec", /* BS_PE_ARCH_ARM64EC */
};

static uint16_t pe_rd16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8u));
}

static uint32_t pe_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8u) |
           ((uint32_t)p[2] << 16u) | ((uint32_t)p[3] << 24u);
}

static uint64_t pe_rd64(const uint8_t *p) {
    return (uint64_t)pe_rd32(p) | ((uint64_t)pe_rd32(p + 4u) << 32u);
}

static size_t pe_read_at(bs_os_file_t *f, int64_t off, void *dst, size_t len) {
    if (off < 0 || len == 0u) return 0u;
    if (bs_os_file_seek(f, off, BS_OS_SEEK_SET) != 0) return 0u;
    return bs_os_file_read(f, dst, len);
}

static bs_pe_arch_t pe_map_machine(uint16_t machine) {
    for (size_t i = 0u; i < 4u; i++) {
        if (kPeMachTable[i].machine == machine) return kPeMachTable[i].arch;
    }
    return BS_PE_ARCH_UNKNOWN;
}

static int pe_rva_to_off(uint32_t rva, const pe_sec_map_t *secs, uint32_t nsec, int64_t *out_off) {
    for (uint32_t i = 0u; i < nsec; i++) {
        if (secs[i].raw_sz > 0u && rva >= secs[i].vrva && (rva - secs[i].vrva) < secs[i].raw_sz) {
            *out_off = (int64_t)secs[i].raw_off + (int64_t)(rva - secs[i].vrva);
            return 1;
        }
    }
    return 0;
}

static uint32_t pe_classify_dll_name(const char *name) {
    for (size_t i = 0u; i < sizeof(kPeApiTable) / sizeof(kPeApiTable[0]); i++) {
        if (strcasecmp(name, kPeApiTable[i].dll_name) == 0) return kPeApiTable[i].bit;
    }
    return BS_PE_API_NONE;
}

static int pe_dlss_marker_cb(const char *entry_name, const char *full_path, void *user_ctx) {
    (void)full_path;
    int *found = (int *)user_ctx;
    if (strcasecmp(entry_name, "nvngx_dlss.dll") == 0 ||
        strcasecmp(entry_name, "sl.interposer.dll") == 0) {
        *found = 1;
        return 1;
    }
    return 0;
}

static int pe_dir_has_dlss_marker(const char *exe_path) {
    if (!exe_path || !exe_path[0]) return 0;
    const char *slash = strrchr(exe_path, '/');
    char dir[1024];
    if (!slash) {
        dir[0] = '.';
        dir[1] = '\0';
    } else {
        size_t len = (slash == exe_path) ? 1u : (size_t)(slash - exe_path);
        if (len >= sizeof(dir)) return 0;
        (void)bs_mem_copy(NULL, dir, sizeof(dir), exe_path, len);
        dir[len] = '\0';
    }
    int found = 0;
    (void)bs_os_dir_scan_all(dir, pe_dlss_marker_cb, &found);
    return found;
}

static uint32_t pe_load_sections(bs_os_file_t *f, int64_t sec_off, uint16_t raw_nsec,
                                 pe_sec_map_t *secs) {
    uint32_t nsec = (raw_nsec > BS_PE_MAX_SECTIONS) ? BS_PE_MAX_SECTIONS : (uint32_t)raw_nsec;
    uint8_t sbuf[40];
    uint32_t loaded = 0u;
    for (uint32_t i = 0u; i < nsec; i++) {
        if (pe_read_at(f, sec_off + (int64_t)i * 40, sbuf, sizeof(sbuf)) != sizeof(sbuf)) break;
        secs[loaded].vrva    = pe_rd32(sbuf + 12u);
        secs[loaded].raw_sz  = pe_rd32(sbuf + 16u);
        secs[loaded].raw_off = pe_rd32(sbuf + 20u);
        loaded++;
    }
    return loaded;
}

static int pe_probe_chpe_hybrid(bs_os_file_t *f, int64_t file_size, uint32_t lc_rva,
                                uint32_t lc_sz, const pe_sec_map_t *secs, uint32_t nsec) {
    if (lc_rva == 0u || lc_sz < BS_PE_LC_MIN_CHPE_SZ) return 0;
    int64_t lc_off = 0;
    if (!pe_rva_to_off(lc_rva, secs, nsec, &lc_off)) return 0;
    if (lc_off + (int64_t)BS_PE_LC_MIN_CHPE_SZ > file_size) return 0;
    uint8_t chpe_raw[8];
    if (pe_read_at(f, lc_off + (int64_t)BS_PE_CHPE_OFF_IN_LC, chpe_raw, 8u) != 8u) return 0;
    return (pe_rd64(chpe_raw) != 0ull) ? 1 : 0;
}

static void pe_classify_name_rvas(bs_os_file_t *f, int64_t file_size,
                                  const uint32_t *name_rvas, uint32_t n_rvas,
                                  const pe_sec_map_t *secs, uint32_t nsec,
                                  bs_pe_probe_info_t *out) {
    for (uint32_t i = 0u; i < n_rvas; i++) {
        int64_t noff = 0;
        if (!pe_rva_to_off(name_rvas[i], secs, nsec, &noff) || noff >= file_size) continue;
        char name[260];
        size_t n = pe_read_at(f, noff, name, sizeof(name) - 1u);
        if (n == 0u) continue;
        name[n] = '\0';
        out->api_mask |= pe_classify_dll_name(name);
    }
}

static void pe_scan_imports(bs_os_file_t *f, int64_t file_size, uint32_t imp_rva,
                            const pe_sec_map_t *secs, uint32_t nsec, bs_pe_probe_info_t *out) {
    int64_t imp_off = 0;
    if (imp_rva == 0u || !pe_rva_to_off(imp_rva, secs, nsec, &imp_off) || imp_off >= file_size) {
        return;
    }
    uint8_t batch[BS_PE_IMPORT_BATCH * 20u];
    uint32_t name_rvas[BS_PE_IMPORT_BATCH];
    int64_t cur_off = imp_off;
    uint32_t scanned = 0u;
    int done = 0;

    while (!done && scanned < BS_PE_MAX_IMPORTS && cur_off + 20 <= file_size) {
        uint32_t rem = BS_PE_MAX_IMPORTS - scanned;
        uint32_t want = (rem < BS_PE_IMPORT_BATCH) ? rem : BS_PE_IMPORT_BATCH;
        size_t got = pe_read_at(f, cur_off, batch, (size_t)want * 20u);
        uint32_t n_full = (uint32_t)(got / 20u);
        if (n_full == 0u) break;

        uint32_t n_rvas = 0u;
        for (uint32_t i = 0u; i < n_full; i++) {
            const uint8_t *d = batch + (size_t)i * 20u;
            uint32_t orig_thunk  = pe_rd32(d + 0u);
            uint32_t name_rva    = pe_rd32(d + 12u);
            uint32_t first_thunk = pe_rd32(d + 16u);
            if (orig_thunk == 0u && name_rva == 0u && first_thunk == 0u) {
                done = 1;
                break;
            }
            if (name_rva != 0u) name_rvas[n_rvas++] = name_rva;
            scanned++;
        }
        pe_classify_name_rvas(f, file_size, name_rvas, n_rvas, secs, nsec, out);
        cur_off += (int64_t)n_full * 20;
    }
    out->import_count = scanned;
}

static void pe_scan_delay_imports(bs_os_file_t *f, int64_t file_size, uint32_t dly_rva,
                                  uint64_t image_base, const pe_sec_map_t *secs, uint32_t nsec,
                                  bs_pe_probe_info_t *out) {
    int64_t dly_off = 0;
    if (dly_rva == 0u || !pe_rva_to_off(dly_rva, secs, nsec, &dly_off) || dly_off >= file_size) {
        return;
    }
    uint8_t batch[BS_PE_IMPORT_BATCH * 32u];
    uint32_t name_rvas[BS_PE_IMPORT_BATCH];
    int64_t cur_off = dly_off;
    uint32_t scanned = 0u;
    int done = 0;

    while (!done && scanned < BS_PE_MAX_IMPORTS && cur_off + 32 <= file_size) {
        uint32_t rem = BS_PE_MAX_IMPORTS - scanned;
        uint32_t want = (rem < BS_PE_IMPORT_BATCH) ? rem : BS_PE_IMPORT_BATCH;
        size_t got = pe_read_at(f, cur_off, batch, (size_t)want * 32u);
        uint32_t n_full = (uint32_t)(got / 32u);
        if (n_full == 0u) break;

        uint32_t n_rvas = 0u;
        for (uint32_t i = 0u; i < n_full; i++) {
            const uint8_t *d = batch + (size_t)i * 32u;
            uint32_t attrs    = pe_rd32(d + 0u);
            uint32_t raw_name = pe_rd32(d + 4u);
            uint32_t rva_hmod = pe_rd32(d + 8u);
            uint32_t rva_iat  = pe_rd32(d + 12u);
            uint32_t rva_int  = pe_rd32(d + 16u);
            if (attrs == 0u && raw_name == 0u && rva_hmod == 0u && rva_iat == 0u && rva_int == 0u) {
                done = 1;
                break;
            }
            if (raw_name != 0u) {
                if ((attrs & 1u) != 0u) {
                    name_rvas[n_rvas++] = raw_name;
                } else if ((uint64_t)raw_name >= image_base &&
                           ((uint64_t)raw_name - image_base) <= 0xFFFFFFFFull) {
                    name_rvas[n_rvas++] = (uint32_t)((uint64_t)raw_name - image_base);
                }
            }
            scanned++;
        }
        pe_classify_name_rvas(f, file_size, name_rvas, n_rvas, secs, nsec, out);
        cur_off += (int64_t)n_full * 32;
    }
    out->delay_import_count = scanned;
}

typedef struct pe_parsed_hdr {
    int64_t file_size;
    uint16_t machine, magic;
    uint64_t image_base;
    uint32_t imp_rva, rsrc_rva, rsrc_sz, lc_rva, lc_sz, dly_rva, nsec;
    pe_sec_map_t secs[BS_PE_MAX_SECTIONS];
} pe_parsed_hdr_t;

static int pe_parse_headers(bs_os_file_t *f, pe_parsed_hdr_t *h) {
    (void)bs_mem_zero(NULL, h, sizeof(*h));
    if (bs_os_file_seek(f, 0, BS_OS_SEEK_END) != 0) return -1;
    h->file_size = bs_os_file_tell(f);
    if (h->file_size < 0x40) return -1;
    uint8_t dos[0x40], pe_hdr[24];
    if (pe_read_at(f, 0, dos, sizeof(dos)) != sizeof(dos) || dos[0] != 'M' || dos[1] != 'Z') return -1;
    int64_t pe_off = (int64_t)pe_rd32(dos + 0x3Cu);
    if (pe_read_at(f, pe_off, pe_hdr, sizeof(pe_hdr)) != sizeof(pe_hdr) ||
        pe_hdr[0] != 'P' || pe_hdr[1] != 'E' || pe_hdr[2] != 0u || pe_hdr[3] != 0u) return -1;
    h->machine = pe_rd16(pe_hdr + 4u);
    uint16_t raw_nsec = pe_rd16(pe_hdr + 6u), opt_sz = pe_rd16(pe_hdr + 20u);
    if (opt_sz < 2u) return 0;
    uint8_t opt[256];
    size_t got_opt = pe_read_at(f, pe_off + 24, opt, (opt_sz < sizeof(opt)) ? (size_t)opt_sz : sizeof(opt));
    if (got_opt < 2u) return 0;
    h->magic = pe_rd16(opt);
    size_t num_dd_off = (h->magic == 0x20Bu) ? 108u : (h->magic == 0x10Bu ? 92u : 0u);
    if (num_dd_off == 0u) return 0;
    size_t dd_off = num_dd_off + 4u;
    if (got_opt >= 32u) h->image_base = (h->magic == 0x20Bu) ? pe_rd64(opt + 24u) : (uint64_t)pe_rd32(opt + 28u);
    if (dd_off + 16u > got_opt || raw_nsec == 0u) return 0;
    uint32_t num_dd = pe_rd32(opt + num_dd_off);
    if (num_dd >= 2u) h->imp_rva = pe_rd32(opt + dd_off + 8u);
    if (num_dd >= 3u && dd_off + 24u <= got_opt) {
        h->rsrc_rva = pe_rd32(opt + dd_off + 16u);
        h->rsrc_sz  = pe_rd32(opt + dd_off + 20u);
    }
    if (h->magic == 0x20Bu && num_dd >= 11u && dd_off + 88u <= got_opt) {
        h->lc_rva = pe_rd32(opt + dd_off + 80u);
        h->lc_sz  = pe_rd32(opt + dd_off + 84u);
    }
    if (num_dd >= 14u && dd_off + 112u <= got_opt) h->dly_rva = pe_rd32(opt + dd_off + 104u);
    h->nsec = pe_load_sections(f, pe_off + 24 + (int64_t)opt_sz, raw_nsec, h->secs);
    return 0;
}

int bs_shopkeep_pe_probe(const char *exe_path, bs_pe_probe_info_t *out) {
    if (!out) return -1;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    out->arch = BS_PE_ARCH_UNKNOWN;
    if (!exe_path || !exe_path[0]) return -1;

    out->has_dlss_marker = pe_dir_has_dlss_marker(exe_path);

    bs_os_file_t *f = bs_os_file_open(exe_path, BS_OS_FILE_READ);
    if (!f) return -1;

    pe_parsed_hdr_t h;
    int rc = pe_parse_headers(f, &h);
    if (rc == 0) {
        out->machine = h.machine;
        out->arch    = pe_map_machine(h.machine);
        if (h.nsec > 0u) {
            if (h.magic == 0x20Bu &&
                pe_probe_chpe_hybrid(f, h.file_size, h.lc_rva, h.lc_sz, h.secs, h.nsec)) {
                out->is_hybrid = 1;
                if (h.machine == 0x8664u) out->arch = BS_PE_ARCH_ARM64EC;
            }
            pe_scan_imports(f, h.file_size, h.imp_rva, h.secs, h.nsec, out);
            pe_scan_delay_imports(f, h.file_size, h.dly_rva, h.image_base, h.secs, h.nsec, out);
        }
    }

    (void)bs_os_file_close(f);
    return rc;
}

const char *bs_shopkeep_pe_arch_str(bs_pe_arch_t arch) {
    uint32_t idx = ((uint32_t)arch < 5u) ? (uint32_t)arch : 0u;
    return kPeArchNames[idx];
}

#define BS_PE_RT_ICON        3u
#define BS_PE_RT_GROUP_ICON  14u
#define BS_PE_MAX_RSRC_ENTS  512u
#define BS_PE_MAX_ICON_ENTS  64u
#define BS_PE_MAX_ICON_BLOB  (4u * 1024u * 1024u)
#define BS_PE_MAX_ICO_BYTES  (8u * 1024u * 1024u)

typedef struct pe_icon_slot {
    uint8_t  w, h, cc, is_png;
    uint16_t planes, bpp;
    uint32_t area, blob_sz;
    int64_t  blob_off;
} pe_icon_slot_t;

static void pe_wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
}

static void pe_wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
    p[2] = (uint8_t)((v >> 16u) & 0xFFu);
    p[3] = (uint8_t)((v >> 24u) & 0xFFu);
}

static int pe_rsrc_find_id(bs_os_file_t *f, int64_t file_size, int64_t rsrc_off,
                           uint32_t dir_rel, uint32_t want_id, uint32_t *out_sub) {
    int64_t base = rsrc_off + (int64_t)dir_rel;
    if (base < 0 || base + 16 > file_size) return 0;
    uint8_t dhdr[16];
    if (pe_read_at(f, base, dhdr, sizeof(dhdr)) != sizeof(dhdr)) return 0;
    uint32_t total = (uint32_t)pe_rd16(dhdr + 12u) + (uint32_t)pe_rd16(dhdr + 14u);
    if (total > BS_PE_MAX_RSRC_ENTS) total = BS_PE_MAX_RSRC_ENTS;
    for (uint32_t i = 0u; i < total; i++) {
        int64_t eoff = base + 16 + (int64_t)i * 8;
        if (eoff + 8 > file_size) break;
        uint8_t ent[8];
        if (pe_read_at(f, eoff, ent, sizeof(ent)) != sizeof(ent)) break;
        uint32_t nid = pe_rd32(ent);
        if ((nid & 0x80000000u) == 0u && nid == want_id) {
            *out_sub = pe_rd32(ent + 4u);
            return 1;
        }
    }
    return 0;
}

static int pe_rsrc_first_leaf(bs_os_file_t *f, const pe_parsed_hdr_t *h, int64_t rsrc_off,
                              uint32_t sub, uint32_t depth, int64_t *out_off, uint32_t *out_sz) {
    if (depth >= 4u) return 0;
    if ((sub & 0x80000000u) != 0u) {
        int64_t base = rsrc_off + (int64_t)(sub & 0x7FFFFFFFu);
        if (base < 0 || base + 16 > h->file_size) return 0;
        uint8_t dhdr[16];
        if (pe_read_at(f, base, dhdr, sizeof(dhdr)) != sizeof(dhdr)) return 0;
        uint32_t total = (uint32_t)pe_rd16(dhdr + 12u) + (uint32_t)pe_rd16(dhdr + 14u);
        if (total > BS_PE_MAX_RSRC_ENTS) total = BS_PE_MAX_RSRC_ENTS;
        for (uint32_t i = 0u; i < total; i++) {
            int64_t eoff = base + 16 + (int64_t)i * 8;
            if (eoff + 8 > h->file_size) break;
            uint8_t ent[8];
            if (pe_read_at(f, eoff, ent, sizeof(ent)) != sizeof(ent)) break;
            if (pe_rsrc_first_leaf(f, h, rsrc_off, pe_rd32(ent + 4u),
                                   depth + 1u, out_off, out_sz)) {
                return 1;
            }
        }
        return 0;
    }
    int64_t loff = rsrc_off + (int64_t)sub;
    if (loff < 0 || loff + 8 > h->file_size) return 0;
    uint8_t leaf[8];
    if (pe_read_at(f, loff, leaf, sizeof(leaf)) != sizeof(leaf)) return 0;
    uint32_t data_rva = pe_rd32(leaf), data_sz = pe_rd32(leaf + 4u);
    int64_t foff = 0;
    if (data_sz == 0u || data_sz > BS_PE_MAX_ICON_BLOB ||
        !pe_rva_to_off(data_rva, h->secs, h->nsec, &foff) ||
        foff < 0 || foff + (int64_t)data_sz > h->file_size) {
        return 0;
    }
    *out_off = foff;
    *out_sz  = data_sz;
    return 1;
}

static int pe_icon_better(const pe_icon_slot_t *a, const pe_icon_slot_t *b) {
    if (a->area != b->area) return a->area > b->area;
    if (a->bpp != b->bpp) return a->bpp > b->bpp;
    return (a->is_png != b->is_png) ? (a->is_png > b->is_png) : (a->blob_sz > b->blob_sz);
}

static uint32_t pe_collect_group_icons(bs_os_file_t *f, const pe_parsed_hdr_t *h, int64_t rsrc_off,
                                       uint32_t rt_icon_sub, int64_t goff, uint32_t gsz,
                                       pe_icon_slot_t *slots, size_t *out_total_blobs) {
    static const uint8_t kPngSig[8] = { 0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au };
    uint8_t ghdr[6];
    if (gsz < 6u || pe_read_at(f, goff, ghdr, 6u) != 6u ||
        pe_rd16(ghdr) != 0u || pe_rd16(ghdr + 2u) != 1u) return 0u;
    uint32_t raw_cnt = (uint32_t)pe_rd16(ghdr + 4u), max_cnt = (gsz - 6u) / 14u;
    if (raw_cnt > max_cnt) raw_cnt = max_cnt;
    if (raw_cnt > BS_PE_MAX_ICON_ENTS) raw_cnt = BS_PE_MAX_ICON_ENTS;
    uint32_t n = 0u;
    size_t blob_sum = 0u;
    const size_t max_blobs = BS_PE_MAX_ICO_BYTES - 6u - (size_t)BS_PE_MAX_ICON_ENTS * 16u;
    for (uint32_t i = 0u; i < raw_cnt; i++) {
        uint8_t ge[14], probe[16];
        uint32_t icon_sub = 0u, isz = 0u;
        int64_t ioff = 0;
        if (pe_read_at(f, goff + 6 + (int64_t)i * 14, ge, 14u) != 14u) break;
        if (!pe_rsrc_find_id(f, h->file_size, rsrc_off, rt_icon_sub & 0x7FFFFFFFu,
                             (uint32_t)pe_rd16(ge + 12u), &icon_sub) ||
            !pe_rsrc_first_leaf(f, h, rsrc_off, icon_sub, 1u, &ioff, &isz) ||
            blob_sum + (size_t)isz > max_blobs) continue;
        size_t got_p = pe_read_at(f, ioff, probe, sizeof(probe));
        pe_icon_slot_t s = {
            .w = ge[0], .h = ge[1], .cc = ge[2],
            .is_png = (got_p >= 8u && bs_mem_cmp(probe, kPngSig, 8u) == 0) ? 1u : 0u,
            .planes = pe_rd16(ge + 4u), .bpp = pe_rd16(ge + 6u),
            .area = (ge[0] ? (uint32_t)ge[0] : 256u) * (ge[1] ? (uint32_t)ge[1] : 256u),
            .blob_sz = isz, .blob_off = ioff,
        };
        if (!s.is_png && s.bpp == 0u && got_p >= 16u) s.bpp = pe_rd16(probe + 14u);
        uint32_t pos = n++;
        while (pos > 0u && pe_icon_better(&s, &slots[pos - 1u])) {
            slots[pos] = slots[pos - 1u];
            pos--;
        }
        slots[pos] = s;
        blob_sum += (size_t)isz;
    }
    *out_total_blobs = blob_sum;
    return n;
}

int bs_shopkeep_pe_extract_icon_ico(const char *exe_path, const char *out_ico_path) {
    if (!exe_path || !exe_path[0] || !out_ico_path || !out_ico_path[0]) return -1;
    bs_os_file_t *f = bs_os_file_open(exe_path, BS_OS_FILE_READ);
    if (!f) return -1;
    int rc = -1;
    pe_parsed_hdr_t h;
    int64_t rsrc_off = 0, goff = 0;
    uint32_t grp_sub = 0u, icon_sub = 0u, gsz = 0u;
    if (pe_parse_headers(f, &h) == 0 && h.nsec > 0u && h.rsrc_rva != 0u &&
        pe_rva_to_off(h.rsrc_rva, h.secs, h.nsec, &rsrc_off) &&
        pe_rsrc_find_id(f, h.file_size, rsrc_off, 0u, BS_PE_RT_GROUP_ICON, &grp_sub) &&
        pe_rsrc_find_id(f, h.file_size, rsrc_off, 0u, BS_PE_RT_ICON, &icon_sub) &&
        (icon_sub & 0x80000000u) != 0u &&
        pe_rsrc_first_leaf(f, &h, rsrc_off, grp_sub, 0u, &goff, &gsz)) {
        pe_icon_slot_t slots[BS_PE_MAX_ICON_ENTS];
        size_t blob_sum = 0u;
        uint32_t cnt = pe_collect_group_icons(f, &h, rsrc_off, icon_sub, goff, gsz, slots, &blob_sum);
        size_t total_sz = 6u + (size_t)cnt * 16u + blob_sum;
        uint8_t *buf = (cnt > 0u && total_sz <= BS_PE_MAX_ICO_BYTES)
                           ? (uint8_t *)bs_mem_host_alloc(NULL, (uint64_t)total_sz, 16u) : NULL;
        if (buf) {
            pe_wr16(buf + 0u, 0u); pe_wr16(buf + 2u, 1u); pe_wr16(buf + 4u, (uint16_t)cnt);
            size_t cur = 6u + (size_t)cnt * 16u;
            int ok = 1;
            for (uint32_t i = 0u; i < cnt; i++) {
                uint8_t *e = buf + 6u + (size_t)i * 16u;
                e[0] = slots[i].w; e[1] = slots[i].h; e[2] = slots[i].cc; e[3] = 0u;
                pe_wr16(e + 4u, slots[i].planes); pe_wr16(e + 6u, slots[i].bpp);
                pe_wr32(e + 8u, slots[i].blob_sz); pe_wr32(e + 12u, (uint32_t)cur);
                if (pe_read_at(f, slots[i].blob_off, buf + cur, slots[i].blob_sz) != slots[i].blob_sz) {
                    ok = 0; break;
                }
                cur += (size_t)slots[i].blob_sz;
            }
            if (ok) {
                size_t prev_sz = 0u;
                void *prev = bs_os_read_file_alloc(NULL, out_ico_path, BS_PE_MAX_ICO_BYTES, &prev_sz);
                if (prev && prev_sz == total_sz && bs_mem_cmp(prev, buf, total_sz) == 0) rc = 0;
                else rc = (bs_os_write_file_atomic(out_ico_path, buf, total_sz) == 0) ? 1 : -1;
                if (prev) bs_mem_host_free(NULL, prev);
            }
            bs_mem_host_free(NULL, buf);
        }
    }
    (void)bs_os_file_close(f);
    return rc;
}
