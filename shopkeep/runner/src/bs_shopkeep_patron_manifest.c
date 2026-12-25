/*
 * Blacksmith/shopkeep/runner/src/bs_shopkeep_patron_manifest.c
 * Sealed pure-C23 static `.patron` bundle & `.dylib` metadata inspector.
 *
 * ZERO dlopen, ZERO mutable globals (Gate A6a), ZERO raw libc memory (Gate A21),
 * ZERO direct OS calls outside Bellows (Gate A27), all functions <= 80L (Gate A23).
 */
#include "bs_shopkeep_patron_manifest.h"

#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"
#include "bs_shopkeep_hotkeys.h"
#include "bs_shopkeep_policy.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PM_CONF_MAX_BYTES    32768u
#define PM_MACHO_MAGIC_64    0xFEEDFACFu
#define PM_MACHO_FAT_CIGAM   0xBEBAFECAu
#define PM_MACHO_FAT_CIGAM64 0xBFBAFECAu
#define PM_MACHO_CPU_ARM64   0x0100000Cu
#define PM_MACHO_CPU_ABI64   0x01000000u
#define PM_MACHO_LC_SEG64    0x19u
#define PM_MACHO_HDR64_SZ    32u
#define PM_MACHO_SEG64_SZ    72u
#define PM_MACHO_SECT64_SZ   80u

typedef struct pm_macho_meta_v1 {
    char     magic[8];
    uint32_t abi_version;
    uint32_t reserved;
    char     stem[32];
    char     display_name[96];
} pm_macho_meta_v1_t;

_Static_assert(sizeof(pm_macho_meta_v1_t) == 144u, "pm_macho_meta_v1 size mismatch");
_Static_assert(BS_PATRON_WINE_MAX_CAP_RULES <= 32u, "cap_fallback_mask width");

static int pm_is_space(char ch) {
    return (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') ? 1 : 0;
}

static void pm_copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    if (n > 0u) (void)bs_mem_copy(NULL, dst, cap, src, n);
    dst[n] = '\0';
}

static void pm_trim_slice(const char *src, size_t len, char *out, size_t cap) {
    size_t a = 0u, b = len;
    while (a < b && pm_is_space(src[a])) a++;
    while (b > a && pm_is_space(src[b - 1u])) b--;
    size_t n = b - a;
    if (n >= cap) n = cap - 1u;
    if (n > 0u) (void)bs_mem_copy(NULL, out, cap, src + a, n);
    out[n] = '\0';
}

static void pm_lower_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = 0u;
    while (src[n] && n + 1u < cap) {
        char ch = src[n];
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + ('a' - 'A'));
        dst[n++] = ch;
    }
    dst[n] = '\0';
}

static int pm_has_suffix_ci(const char *name, const char *suffix) {
    if (!name || !suffix) return 0;
    size_t nlen = strlen(name);
    size_t slen = strlen(suffix);
    if (nlen <= slen) return 0;
    for (size_t i = 0u; i < slen; i++) {
        char a = name[nlen - slen + i];
        char b = suffix[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
        if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
        if (a != b) return 0;
    }
    return 1;
}

static int pm_clean_path_and_base(const char *raw, char *clean, size_t clean_cap,
                                  char *base, size_t base_cap) {
    if (!raw || !raw[0] || !clean || clean_cap == 0u || !base || base_cap == 0u) return 0;
    pm_copy_str(clean, clean_cap, raw);
    size_t len = strlen(clean);
    while (len > 1u && clean[len - 1u] == '/') clean[--len] = '\0';
    const char *slash = strrchr(clean, '/');
    const char *b = slash ? (slash + 1) : clean;
    if (!b[0]) return 0;
    pm_copy_str(base, base_cap, b);
    return 1;
}

static int pm_is_safe_exec_name(const char *s) {
    if (!s || !s[0] || s[0] == '.') return 0;
    for (const char *p = s; *p; p++) {
        if (*p == '/' || *p == '\\') return 0;
    }
    return 1;
}

static uint32_t pm_rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t pm_rd_u64(const uint8_t *p) {
    return (uint64_t)pm_rd_u32(p) | ((uint64_t)pm_rd_u32(p + 4) << 32);
}

static uint32_t pm_rd_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint64_t pm_rd_be64(const uint8_t *p) {
    return ((uint64_t)pm_rd_be32(p) << 32) | (uint64_t)pm_rd_be32(p + 4);
}

static size_t pm_strip_comment_len(const char *line, size_t len) {
    for (size_t i = 0u; i < len; i++) {
        int at_bound = (i == 0u || line[i - 1u] == ' ' || line[i - 1u] == '\t') ? 1 : 0;
        if (!at_bound) continue;
        if (line[i] == '#' || (line[i] == '/' && i + 1u < len && line[i + 1u] == '/')) {
            return i;
        }
    }
    return len;
}

static void pm_add_cap(char arr[][BS_PATRON_MANIFEST_CAP_MAX], uint32_t *cnt, const char *raw) {
    if (!raw || !raw[0] || *cnt >= BS_PATRON_MANIFEST_MAX_CAPS) return;
    char low[BS_PATRON_MANIFEST_CAP_MAX];
    pm_lower_copy(low, sizeof(low), raw);
    if (!low[0]) return;
    for (uint32_t i = 0u; i < *cnt; i++) {
        if (strcmp(arr[i], low) == 0) return;
    }
    pm_copy_str(arr[*cnt], BS_PATRON_MANIFEST_CAP_MAX, low);
    (*cnt)++;
}

static void pm_parse_cap_list(char arr[][BS_PATRON_MANIFEST_CAP_MAX], uint32_t *cnt, const char *val) {
    const char *p = val;
    while (p && *p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        char tok[BS_PATRON_MANIFEST_CAP_MAX];
        pm_trim_slice(p, len, tok, sizeof(tok));
        if (tok[0]) pm_add_cap(arr, cnt, tok);
        p = comma ? (comma + 1) : NULL;
    }
}

typedef void (*pm_key_fn_t)(bs_patron_manifest_t *out, const char *val);

static void pm_set_stem(bs_patron_manifest_t *o, const char *v) {
    (void)bs_shopkeep_policy_normalize(v, o->stem, sizeof(o->stem));
}
static void pm_set_title(bs_patron_manifest_t *o, const char *v) {
    pm_copy_str(o->display_name, sizeof(o->display_name), v);
}
static void pm_set_version(bs_patron_manifest_t *o, const char *v) {
    pm_copy_str(o->version, sizeof(o->version), v);
}
static void pm_set_sdk_abi(bs_patron_manifest_t *o, const char *v) {
    o->sdk_abi = (uint32_t)strtoul(v, NULL, 10);
}
static void pm_set_sdk_min_version(bs_patron_manifest_t *o, const char *v) {
    pm_copy_str(o->sdk_min_version, sizeof(o->sdk_min_version), v);
}
static void pm_set_exec(bs_patron_manifest_t *o, const char *v) {
    if (pm_is_safe_exec_name(v)) pm_copy_str(o->exec_name, sizeof(o->exec_name), v);
}
static void pm_set_provides(bs_patron_manifest_t *o, const char *v) {
    pm_parse_cap_list(o->provides, &o->provides_count, v);
}
static void pm_set_requires(bs_patron_manifest_t *o, const char *v) {
    pm_parse_cap_list(o->requires, &o->requires_count, v);
}

typedef struct pm_key_spec {
    const char *key;
    pm_key_fn_t fn;
} pm_key_spec_t;

static const pm_key_spec_t kManifestKeys[] = {
    { "stem",            pm_set_stem            },
    { "title",           pm_set_title           },
    { "display_name",    pm_set_title           },
    { "version",         pm_set_version         },
    { "sdk_abi",         pm_set_sdk_abi         },
    { "min_sdk_version", pm_set_sdk_min_version },
    { "exec",            pm_set_exec            },
    { "provides",        pm_set_provides        },
    { "requires",        pm_set_requires        },
};

static void pm_parse_conf_line(bs_patron_manifest_t *out, const char *line, size_t len) {
    len = pm_strip_comment_len(line, len);
    char trimmed[512];
    pm_trim_slice(line, len, trimmed, sizeof(trimmed));
    char *eq = strchr(trimmed, '=');
    if (!eq) return;

    char key[32], val[448], lkey[32];
    pm_trim_slice(trimmed, (size_t)(eq - trimmed), key, sizeof(key));
    pm_trim_slice(eq + 1, strlen(eq + 1), val, sizeof(val));
    if (!key[0] || !val[0]) return;
    pm_lower_copy(lkey, sizeof(lkey), key);

    for (size_t i = 0u; i < sizeof(kManifestKeys) / sizeof(kManifestKeys[0]); i++) {
        if (strcmp(lkey, kManifestKeys[i].key) == 0) {
            kManifestKeys[i].fn(out, val);
            return;
        }
    }
}

static int pm_load_manifest_conf(const char *bundle_dir, bs_patron_manifest_t *out) {
    char conf_path[1024];
    int n = snprintf(conf_path, sizeof(conf_path), "%s/Contents/Resources/manifest.conf", bundle_dir);
    if (n <= 0 || (size_t)n >= sizeof(conf_path)) return 0;

    size_t len = 0u;
    char *buf = (char *)bs_os_read_file_alloc(NULL, conf_path, PM_CONF_MAX_BYTES, &len);
    if (!buf) return 0;

    size_t pos = 0u;
    while (pos < len) {
        size_t start = pos;
        while (pos < len && buf[pos] != '\n') pos++;
        pm_parse_conf_line(out, buf + start, pos - start);
        if (pos < len && buf[pos] == '\n') pos++;
    }
    bs_mem_host_free(NULL, buf);
    return 1;
}

static int pm_scan_macho_seg64(bs_os_file_t *f, uint64_t slice_off, const uint8_t *seg, uint32_t csz,
                               char *out_stem, size_t stem_cap,
                               char *out_title, size_t title_cap) {
    if (csz < PM_MACHO_SEG64_SZ) return 0;
    if (strncmp((const char *)(seg + 8), "__TEXT", 6u) != 0 || seg[14] != '\0') return 0;
    uint32_t nsects = pm_rd_u32(seg + 64);
    uint32_t soff = PM_MACHO_SEG64_SZ;
    for (uint32_t si = 0u; si < nsects && soff + PM_MACHO_SECT64_SZ <= csz; si++) {
        const uint8_t *sc = seg + soff;
        if (strncmp((const char *)sc, "__bs_patron", 11u) == 0 && sc[11] == '\0' &&
            pm_rd_u64(sc + 40) >= (uint64_t)sizeof(pm_macho_meta_v1_t)) {
            uint64_t file_off = slice_off + (uint64_t)pm_rd_u32(sc + 48);
            pm_macho_meta_v1_t meta;
            (void)bs_mem_zero(NULL, &meta, sizeof(meta));
            if (bs_os_file_seek(f, (int64_t)file_off, BS_OS_SEEK_SET) == 0 &&
                bs_os_file_read(f, &meta, sizeof(meta)) == sizeof(meta) &&
                bs_mem_cmp(meta.magic, "BSPATRN1", 8u) == 0 && meta.abi_version == 1u) {
                meta.stem[sizeof(meta.stem) - 1u] = '\0';
                meta.display_name[sizeof(meta.display_name) - 1u] = '\0';
                if (out_stem && !out_stem[0] && meta.stem[0]) {
                    (void)bs_shopkeep_policy_normalize(meta.stem, out_stem, stem_cap);
                }
                if (out_title && !out_title[0] && meta.display_name[0]) {
                    pm_copy_str(out_title, title_cap, meta.display_name);
                }
                return 1;
            }
        }
        soff += PM_MACHO_SECT64_SZ;
    }
    return 0;
}

static int pm_resolve_macho_slice(bs_os_file_t *f, uint64_t *out_off) {
    uint8_t fat[8];
    if (bs_os_file_read(f, fat, sizeof(fat)) != sizeof(fat)) return 0;
    uint32_t magic = pm_rd_u32(fat);
    if (magic == PM_MACHO_MAGIC_64) {
        *out_off = 0ull;
        return 1;
    }
    if (magic != PM_MACHO_FAT_CIGAM && magic != PM_MACHO_FAT_CIGAM64) return 0;
    uint32_t narch = pm_rd_be32(fat + 4);
    if (narch == 0u || narch > 16u) return 0;
    size_t ent_sz = (magic == PM_MACHO_FAT_CIGAM64) ? 32u : 20u;
    uint64_t fallback_off = 0ull;
    int has_fallback = 0;
    for (uint32_t i = 0u; i < narch; i++) {
        uint8_t ent[32];
        if (bs_os_file_read(f, ent, ent_sz) != ent_sz) return 0;
        uint32_t cpu = pm_rd_be32(ent);
        uint64_t off = (magic == PM_MACHO_FAT_CIGAM64) ? pm_rd_be64(ent + 8) : (uint64_t)pm_rd_be32(ent + 8);
        if (cpu == PM_MACHO_CPU_ARM64) { *out_off = off; return 1; }
        if (!has_fallback && (cpu & PM_MACHO_CPU_ABI64) != 0u) {
            fallback_off = off;
            has_fallback = 1;
        }
    }
    if (!has_fallback) return 0;
    *out_off = fallback_off;
    return 1;
}

static int pm_read_macho_meta(const char *bin_path, char *out_stem, size_t stem_cap,
                              char *out_title, size_t title_cap) {
    bs_os_file_t *f = bs_os_file_open(bin_path, BS_OS_FILE_READ);
    if (!f) return 0;

    uint64_t slice_off = 0ull;
    uint8_t hdr[PM_MACHO_HDR64_SZ];
    if (!pm_resolve_macho_slice(f, &slice_off) ||
        bs_os_file_seek(f, (int64_t)slice_off, BS_OS_SEEK_SET) != 0 ||
        bs_os_file_read(f, hdr, sizeof(hdr)) != sizeof(hdr) ||
        pm_rd_u32(hdr) != PM_MACHO_MAGIC_64) {
        (void)bs_os_file_close(f);
        return 0;
    }
    uint32_t ncmds   = pm_rd_u32(hdr + 16);
    uint32_t cmds_sz = pm_rd_u32(hdr + 20);
    if (ncmds == 0u || cmds_sz == 0u || cmds_sz > 262144u) {
        (void)bs_os_file_close(f);
        return 0;
    }
    uint8_t *cmds = (uint8_t *)bs_mem_host_alloc(NULL, cmds_sz, 16u);
    if (!cmds) { (void)bs_os_file_close(f); return 0; }
    int found = 0;
    if (bs_os_file_read(f, cmds, cmds_sz) == cmds_sz) {
        uint32_t off = 0u;
        for (uint32_t ci = 0u; ci < ncmds && off + 8u <= cmds_sz && !found; ci++) {
            uint32_t cmd = pm_rd_u32(cmds + off);
            uint32_t csz = pm_rd_u32(cmds + off + 4);
            if (csz < 8u || off + csz > cmds_sz) break;
            if (cmd == PM_MACHO_LC_SEG64) {
                found = pm_scan_macho_seg64(f, slice_off, cmds + off, csz, out_stem, stem_cap,
                                            out_title, title_cap);
            }
            off += csz;
        }
    }
    bs_mem_host_free(NULL, cmds);
    (void)bs_os_file_close(f);
    return found;
}

static int pm_resolve_bundle_exec_locked(const char *clean_dir, const char *base,
                                         bs_patron_manifest_t *m,
                                         char *out_exec, size_t out_cap) {
    (void)pm_load_manifest_conf(clean_dir, m);
    if (!m->exec_name[0]) {
        size_t blen = strlen(base);
        size_t n = (blen > 7u) ? (blen - 7u) : 0u;
        if (n == 0u || n >= sizeof(m->exec_name)) return BS_PATRON_MANIFEST_ERR_INVALID;
        (void)bs_mem_copy(NULL, m->exec_name, sizeof(m->exec_name), base, n);
        m->exec_name[n] = '\0';
        if (!pm_is_safe_exec_name(m->exec_name)) return BS_PATRON_MANIFEST_ERR_INVALID;
    }
    int n = snprintf(out_exec, out_cap, "%s/Contents/MacOS/%s", clean_dir, m->exec_name);
    if (n <= 0 || (size_t)n >= out_cap) return BS_PATRON_MANIFEST_ERR_INVALID;
    bs_os_stat_t est;
    if (bs_os_stat(out_exec, &est) != 0 || est.is_dir) return BS_PATRON_MANIFEST_ERR_NOENT;
    return BS_PATRON_MANIFEST_OK;
}

int bs_shopkeep_patron_resolve_exec(const char *path, char *out_exec_path, size_t cap) {
    if (!path || !path[0] || !out_exec_path || cap == 0u) return BS_PATRON_MANIFEST_ERR_INVALID;
    out_exec_path[0] = '\0';

    char clean[1024], base[64];
    if (!pm_clean_path_and_base(path, clean, sizeof(clean), base, sizeof(base))) {
        return BS_PATRON_MANIFEST_ERR_INVALID;
    }
    bs_os_stat_t st;
    if (bs_os_stat(clean, &st) != 0) return BS_PATRON_MANIFEST_ERR_NOENT;
    if (st.is_dir) {
        if (!pm_has_suffix_ci(base, ".patron")) return BS_PATRON_MANIFEST_ERR_INVALID;
        bs_patron_manifest_t tmp;
        (void)bs_mem_zero(NULL, &tmp, sizeof(tmp));
        return pm_resolve_bundle_exec_locked(clean, base, &tmp, out_exec_path, cap);
    }
    if (strlen(clean) >= cap) return BS_PATRON_MANIFEST_ERR_INVALID;
    pm_copy_str(out_exec_path, cap, clean);
    return BS_PATRON_MANIFEST_OK;
}

int bs_shopkeep_patron_inspect(const char *entry_path, bs_patron_manifest_t *out) {
    if (!entry_path || !entry_path[0] || !out) return BS_PATRON_MANIFEST_ERR_INVALID;
    (void)bs_mem_zero(NULL, out, sizeof(*out));

    char clean[1024], base[64], exec_path[1024];
    if (!pm_clean_path_and_base(entry_path, clean, sizeof(clean), base, sizeof(base))) {
        return BS_PATRON_MANIFEST_ERR_INVALID;
    }
    bs_os_stat_t st;
    if (bs_os_stat(clean, &st) != 0) return BS_PATRON_MANIFEST_ERR_NOENT;

    pm_copy_str(out->filename, sizeof(out->filename), base);
    if (st.is_dir) {
        if (!pm_has_suffix_ci(base, ".patron")) return BS_PATRON_MANIFEST_ERR_INVALID;
        out->is_bundle = 1u;
        int rc = pm_resolve_bundle_exec_locked(clean, base, out, exec_path, sizeof(exec_path));
        if (rc != BS_PATRON_MANIFEST_OK) return rc;
    } else {
        if (!pm_has_suffix_ci(base, ".dylib") && !pm_has_suffix_ci(base, ".bsmith")) {
            return BS_PATRON_MANIFEST_ERR_INVALID;
        }
        out->is_bundle = 0u;
        pm_copy_str(out->exec_name, sizeof(out->exec_name), base);
        pm_copy_str(exec_path, sizeof(exec_path), clean);
    }

    if (!out->stem[0] || !out->display_name[0]) {
        (void)pm_read_macho_meta(exec_path, out->stem, sizeof(out->stem),
                                 out->display_name, sizeof(out->display_name));
    }
    if (!out->stem[0] && !bs_shopkeep_policy_normalize(base, out->stem, sizeof(out->stem))) {
        return BS_PATRON_MANIFEST_ERR_INVALID;
    }
    if (!out->display_name[0]) pm_copy_str(out->display_name, sizeof(out->display_name), out->stem);
    if (out->sdk_abi == 0u) out->sdk_abi = 1u;
    return BS_PATRON_MANIFEST_OK;
}

static void pm_add_safe_dll_item(char arr[][BS_PATRON_WINE_NAME_MAX], uint32_t *cnt,
                                 uint32_t max_cnt, const char *raw) {
    if (!arr || !cnt || !raw || !raw[0] || *cnt >= max_cnt) return;
    char low[BS_PATRON_WINE_NAME_MAX];
    pm_lower_copy(low, sizeof(low), raw);
    if (!pm_is_safe_exec_name(low) || !pm_has_suffix_ci(low, ".dll")) return;
    for (uint32_t i = 0u; i < *cnt; i++) {
        if (strcmp(arr[i], low) == 0) return;
    }
    pm_copy_str(arr[*cnt], BS_PATRON_WINE_NAME_MAX, low);
    (*cnt)++;
}

static void pm_parse_safe_dll_csv(char arr[][BS_PATRON_WINE_NAME_MAX], uint32_t *cnt,
                                  uint32_t max_cnt, const char *val) {
    const char *p = val;
    while (p && *p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        char tok[BS_PATRON_WINE_NAME_MAX];
        pm_trim_slice(p, len, tok, sizeof(tok));
        if (tok[0]) pm_add_safe_dll_item(arr, cnt, max_cnt, tok);
        p = comma ? (comma + 1) : NULL;
    }
}

static void pm_wine_set_dlls(bs_patron_wine_spec_t *o, const char *v) {
    pm_parse_safe_dll_csv(o->dlls, &o->dll_count, BS_PATRON_WINE_MAX_DLLS, v);
}

static void pm_wine_add_cap_dll_ex(bs_patron_wine_spec_t *o, const char *v, int is_fallback) {
    if (o->cap_dll_count >= BS_PATRON_WINE_MAX_CAP_RULES) return;
    const char *colon = strchr(v, ':');
    if (!colon) return;
    char raw_cap[BS_PATRON_MANIFEST_CAP_MAX], low_cap[BS_PATRON_MANIFEST_CAP_MAX];
    pm_trim_slice(v, (size_t)(colon - v), raw_cap, sizeof(raw_cap));
    pm_lower_copy(low_cap, sizeof(low_cap), raw_cap);
    if (!low_cap[0]) return;
    bs_patron_wine_cap_rule_t *rule = &o->cap_dlls[o->cap_dll_count];
    (void)bs_mem_zero(NULL, rule, sizeof(*rule));
    pm_copy_str(rule->cap_name, sizeof(rule->cap_name), low_cap);
    pm_parse_safe_dll_csv(rule->dlls, &rule->dll_count, BS_PATRON_WINE_MAX_CAP_DLLS, colon + 1);
    if (rule->dll_count == 0u) {
        (void)bs_mem_zero(NULL, rule, sizeof(*rule));
        return;
    }
    if (is_fallback) o->cap_fallback_mask |= (1u << o->cap_dll_count);
    o->cap_dll_count++;
}

static void pm_wine_add_cap_dll(bs_patron_wine_spec_t *o, const char *v) {
    pm_wine_add_cap_dll_ex(o, v, 0);
}

static void pm_wine_add_fallback_cap_dll(bs_patron_wine_spec_t *o, const char *v) {
    pm_wine_add_cap_dll_ex(o, v, 1);
}

static void pm_wine_add_aux_dll(bs_patron_wine_spec_t *o, const char *v) {
    if (o->aux_dll_count >= BS_PATRON_WINE_MAX_AUX_RULES) return;
    const char *colon = strchr(v, ':');
    if (!colon) return;
    char raw_dll[BS_PATRON_WINE_NAME_MAX], low_dll[BS_PATRON_WINE_NAME_MAX];
    pm_trim_slice(v, (size_t)(colon - v), raw_dll, sizeof(raw_dll));
    pm_lower_copy(low_dll, sizeof(low_dll), raw_dll);
    if (!pm_is_safe_exec_name(low_dll) || !pm_has_suffix_ci(low_dll, ".dll")) return;
    bs_patron_wine_aux_rule_t *rule = &o->aux_dlls[o->aux_dll_count];
    (void)bs_mem_zero(NULL, rule, sizeof(*rule));
    pm_copy_str(rule->dll_name, sizeof(rule->dll_name), low_dll);
    const char *p = colon + 1;
    while (p && *p && rule->trigger_count < BS_PATRON_WINE_MAX_AUX_TRIGS) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        char tok[BS_PATRON_MANIFEST_CAP_MAX], ltok[BS_PATRON_MANIFEST_CAP_MAX];
        pm_trim_slice(p, len, tok, sizeof(tok));
        pm_lower_copy(ltok, sizeof(ltok), tok);
        if (ltok[0]) {
            int dup = 0;
            for (uint32_t i = 0u; i < rule->trigger_count; i++) {
                if (strcmp(rule->triggers[i], ltok) == 0) { dup = 1; break; }
            }
            if (!dup) pm_copy_str(rule->triggers[rule->trigger_count++], BS_PATRON_MANIFEST_CAP_MAX, ltok);
        }
        p = comma ? (comma + 1) : NULL;
    }
    if (rule->trigger_count == 0u) {
        (void)bs_mem_zero(NULL, rule, sizeof(*rule));
        return;
    }
    o->aux_dll_count++;
}

static void pm_wine_add_alias(bs_patron_wine_spec_t *o, const char *v) {
    if (o->alias_count >= BS_PATRON_WINE_MAX_ALIASES) return;
    const char *colon = strchr(v, ':');
    if (!colon) return;
    char rdst[BS_PATRON_WINE_NAME_MAX], rsrc[BS_PATRON_WINE_NAME_MAX];
    char ldst[BS_PATRON_WINE_NAME_MAX], lsrc[BS_PATRON_WINE_NAME_MAX];
    pm_trim_slice(v, (size_t)(colon - v), rdst, sizeof(rdst));
    pm_trim_slice(colon + 1, strlen(colon + 1), rsrc, sizeof(rsrc));
    pm_lower_copy(ldst, sizeof(ldst), rdst);
    pm_lower_copy(lsrc, sizeof(lsrc), rsrc);
    if (!pm_is_safe_exec_name(ldst) || !pm_has_suffix_ci(ldst, ".dll") ||
        !pm_is_safe_exec_name(lsrc) || !pm_has_suffix_ci(lsrc, ".dll")) {
        return;
    }
    for (uint32_t i = 0u; i < o->alias_count; i++) {
        if (strcmp(o->aliases[i].dst_dll, ldst) == 0) return;
    }
    pm_copy_str(o->aliases[o->alias_count].dst_dll, BS_PATRON_WINE_NAME_MAX, ldst);
    pm_copy_str(o->aliases[o->alias_count].src_dll, BS_PATRON_WINE_NAME_MAX, lsrc);
    o->alias_count++;
}

static void pm_wine_set_override(bs_patron_wine_spec_t *o, const char *v) {
    static const char *const kValidOverrides[5] = {
        "native", "builtin", "disabled", "native,builtin", "builtin,native",
    };
    char low[32];
    pm_lower_copy(low, sizeof(low), v);
    for (size_t i = 0u; i < 5u; i++) {
        if (strcmp(low, kValidOverrides[i]) == 0) {
            pm_copy_str(o->override_mode, sizeof(o->override_mode), low);
            return;
        }
    }
}

static void pm_wine_set_if_present(bs_patron_wine_spec_t *o, const char *v) {
    if (pm_is_safe_exec_name(v)) pm_copy_str(o->if_present, sizeof(o->if_present), v);
}

static void pm_wine_set_requires_staged(bs_patron_wine_spec_t *o, const char *v) {
    char low[BS_PATRON_WINE_NAME_MAX];
    pm_lower_copy(low, sizeof(low), v);
    if (pm_is_safe_exec_name(low) && pm_has_suffix_ci(low, ".dll")) {
        pm_copy_str(o->requires_staged, sizeof(o->requires_staged), low);
    }
}

static void pm_wine_set_cert(bs_patron_wine_spec_t *o, const char *v) {
    if (pm_is_safe_exec_name(v) && pm_has_suffix_ci(v, ".json")) {
        pm_copy_str(o->cert_file, sizeof(o->cert_file), v);
    }
}

static void pm_wine_set_gate(bs_patron_wine_spec_t *o, const char *v) {
    char low[32];
    pm_lower_copy(low, sizeof(low), v);
    if (pm_is_safe_exec_name(low)) pm_copy_str(o->gate, sizeof(o->gate), low);
}

static void pm_wine_set_copy(bs_patron_wine_spec_t *o, const char *v) {
    o->copy_file = (v[0] == '1' || v[0] == 't' || v[0] == 'T' || v[0] == 'y' || v[0] == 'Y') ? 1u : 0u;
}

typedef void (*pm_wine_key_fn_t)(bs_patron_wine_spec_t *out, const char *val);

typedef struct pm_wine_key_spec {
    const char      *key;
    pm_wine_key_fn_t fn;
} pm_wine_key_spec_t;

static const pm_wine_key_spec_t kWineKeys[] = {
    { "wine_dlls",             pm_wine_set_dlls             },
    { "wine_cap_dll",          pm_wine_add_cap_dll          },
    { "wine_fallback_cap_dll", pm_wine_add_fallback_cap_dll },
    { "wine_aux_dll",          pm_wine_add_aux_dll          },
    { "wine_dll_alias",        pm_wine_add_alias            },
    { "wine_override",         pm_wine_set_override         },
    { "wine_if_present",       pm_wine_set_if_present       },
    { "wine_requires_staged",  pm_wine_set_requires_staged  },
    { "wine_cert",             pm_wine_set_cert             },
    { "wine_gate",             pm_wine_set_gate             },
    { "wine_copy",             pm_wine_set_copy             },
};

static void pm_parse_wine_line(bs_patron_wine_spec_t *out, const char *line, size_t len) {
    len = pm_strip_comment_len(line, len);
    char trimmed[512];
    pm_trim_slice(line, len, trimmed, sizeof(trimmed));
    char *eq = strchr(trimmed, '=');
    if (!eq) return;

    char key[48], val[448], lkey[48];
    pm_trim_slice(trimmed, (size_t)(eq - trimmed), key, sizeof(key));
    pm_trim_slice(eq + 1, strlen(eq + 1), val, sizeof(val));
    if (!key[0] || !val[0]) return;
    pm_lower_copy(lkey, sizeof(lkey), key);

    for (size_t i = 0u; i < sizeof(kWineKeys) / sizeof(kWineKeys[0]); i++) {
        if (strcmp(lkey, kWineKeys[i].key) == 0) {
            kWineKeys[i].fn(out, val);
            return;
        }
    }
}

static uint32_t pm_probe_wine_arch_dir(const char *bundle_dir, const char *arch) {
    char d[1024];
    int n = snprintf(d, sizeof(d), "%s/Contents/Resources/wine/%s", bundle_dir, arch);
    if (n <= 0 || (size_t)n >= sizeof(d)) return 0u;
    bs_os_stat_t st;
    return (bs_os_stat(d, &st) == 0 && st.is_dir) ? 1u : 0u;
}

int bs_shopkeep_patron_inspect_wine(const char *entry_path, bs_patron_wine_spec_t *out) {
    if (!entry_path || !entry_path[0] || !out) return BS_PATRON_MANIFEST_ERR_INVALID;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    pm_copy_str(out->override_mode, sizeof(out->override_mode), "native");

    char clean[1024], base[64];
    if (!pm_clean_path_and_base(entry_path, clean, sizeof(clean), base, sizeof(base))) {
        return BS_PATRON_MANIFEST_ERR_INVALID;
    }
    bs_os_stat_t st;
    if (bs_os_stat(clean, &st) != 0) return BS_PATRON_MANIFEST_ERR_NOENT;
    if (!st.is_dir || !pm_has_suffix_ci(base, ".patron")) return BS_PATRON_MANIFEST_OK;

    char conf_path[1024];
    int n = snprintf(conf_path, sizeof(conf_path), "%s/Contents/Resources/manifest.conf", clean);
    if (n > 0 && (size_t)n < sizeof(conf_path)) {
        size_t len = 0u;
        char *buf = (char *)bs_os_read_file_alloc(NULL, conf_path, PM_CONF_MAX_BYTES, &len);
        if (buf) {
            size_t pos = 0u;
            while (pos < len) {
                size_t start = pos;
                while (pos < len && buf[pos] != '\n') pos++;
                pm_parse_wine_line(out, buf + start, pos - start);
                if (pos < len && buf[pos] == '\n') pos++;
            }
            bs_mem_host_free(NULL, buf);
        }
    }
    out->has_arm64ec = pm_probe_wine_arch_dir(clean, "arm64ec");
    out->has_x64     = pm_probe_wine_arch_dir(clean, "x64");
    out->has_i386    = pm_probe_wine_arch_dir(clean, "i386");
    return BS_PATRON_MANIFEST_OK;
}

typedef void (*pm_test_key_fn_t)(bs_patron_test_spec_t *o, const char *v);
static void pm_t_schema(bs_patron_test_spec_t *o, const char *v) { o->schema = (uint32_t)strtoul(v, NULL, 10); }
static void pm_t_stage_ms(bs_patron_test_spec_t *o, const char *v) { o->stage_ms = (uint32_t)strtoul(v, NULL, 10); }
static void pm_t_show_huds(bs_patron_test_spec_t *o, const char *v) {
    char low[16];
    pm_lower_copy(low, sizeof(low), v);
    if (strcmp(low, "true") == 0 || strcmp(low, "yes") == 0 || strcmp(low, "on") == 0) {
        o->show_huds = 1u;
    } else if (strcmp(low, "false") == 0 || strcmp(low, "no") == 0 || strcmp(low, "off") == 0) {
        o->show_huds = 0u;
    } else {
        o->show_huds = (strtoul(v, NULL, 10) != 0ul) ? 1u : 0u;
    }
}
static void pm_t_name(bs_patron_test_spec_t *o, const char *v) { pm_copy_str(o->name, sizeof(o->name), v); }
static void pm_t_kind(bs_patron_test_spec_t *o, const char *v) { pm_lower_copy(o->kind, sizeof(o->kind), v); }
static void pm_t_cap(bs_patron_test_spec_t *o, const char *v) { pm_lower_copy(o->capability, sizeof(o->capability), v); }
static void pm_t_desc(bs_patron_test_spec_t *o, const char *v) { pm_copy_str(o->description, sizeof(o->description), v); }
static void pm_t_req(bs_patron_test_spec_t *o, const char *v) { pm_parse_cap_list(o->requires, &o->requires_count, v); }

static const struct { const char *key; pm_test_key_fn_t fn; } kTestKeys[] = {
    { "schema", pm_t_schema }, { "name", pm_t_name }, { "kind", pm_t_kind },
    { "capability", pm_t_cap }, { "stage_ms", pm_t_stage_ms }, { "show_huds", pm_t_show_huds },
    { "description", pm_t_desc }, { "requires", pm_t_req },
};

static void pm_parse_test_line(bs_patron_test_spec_t *out, const char *line, size_t len) {
    char trimmed[320]; pm_trim_slice(line, len, trimmed, sizeof(trimmed));
    if (!trimmed[0] || trimmed[0] == '#') return;
    const char *eq = strchr(trimmed, '=');
    if (!eq) return;
    char key[32], lkey[32], val[256];
    pm_trim_slice(trimmed, (size_t)(eq - trimmed), key, sizeof(key));
    pm_trim_slice(eq + 1, strlen(eq + 1), val, sizeof(val));
    if (!key[0] || !val[0]) return;
    pm_lower_copy(lkey, sizeof(lkey), key);
    for (size_t i = 0u; i < sizeof(kTestKeys) / sizeof(kTestKeys[0]); i++) {
        if (strcmp(lkey, kTestKeys[i].key) == 0) { kTestKeys[i].fn(out, val); return; }
    }
}

static int pm_find_test_cb(const char *name, const char *full, void *vctx) {
    char *out = (char *)vctx;
    if (!name || name[0] == '.' || !pm_has_suffix_ci(name, ".test")) return 0;
    pm_copy_str(out, 1024u, full);
    return 1;
}

int bs_shopkeep_patron_inspect_test(const char *entry_path, bs_patron_test_spec_t *out) {
    if (!entry_path || !entry_path[0] || !out) return BS_PATRON_MANIFEST_ERR_INVALID;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    char clean[1024], base[64];
    if (!pm_clean_path_and_base(entry_path, clean, sizeof(clean), base, sizeof(base))) return BS_PATRON_MANIFEST_ERR_INVALID;
    bs_os_stat_t st;
    if (bs_os_stat(clean, &st) != 0) return BS_PATRON_MANIFEST_ERR_NOENT;
    if (!st.is_dir || !pm_has_suffix_ci(base, ".patron")) return BS_PATRON_MANIFEST_OK;
    char res_dir[1024], test_path[1024];
    test_path[0] = '\0';
    int n = snprintf(res_dir, sizeof(res_dir), "%s/Contents/Resources", clean);
    if (n <= 0 || (size_t)n >= sizeof(res_dir)) return BS_PATRON_MANIFEST_OK;
    char stem[BS_POLICY_NAME_MAX];
    if (bs_shopkeep_policy_normalize(base, stem, sizeof(stem))) {
        char pref[1024];
        int pn = snprintf(pref, sizeof(pref), "%s/%s.test", res_dir, stem);
        bs_os_stat_t tst;
        if (pn > 0 && (size_t)pn < sizeof(pref) && bs_os_stat(pref, &tst) == 0 && !tst.is_dir) {
            pm_copy_str(test_path, sizeof(test_path), pref);
        }
    }
    if (!test_path[0]) (void)bs_os_dir_scan_all(res_dir, pm_find_test_cb, test_path);
    if (!test_path[0]) return BS_PATRON_MANIFEST_OK;
    size_t len = 0u;
    char *buf = (char *)bs_os_read_file_alloc(NULL, test_path, PM_CONF_MAX_BYTES, &len);
    if (!buf) return BS_PATRON_MANIFEST_OK;
    out->schema = 1u; out->show_huds = 1u;
    for (size_t pos = 0u; pos < len;) {
        size_t start = pos;
        while (pos < len && buf[pos] != '\n') pos++;
        pm_parse_test_line(out, buf + start, pos - start);
        if (pos < len && buf[pos] == '\n') pos++;
    }
    bs_mem_host_free(NULL, buf);
    out->has_test = (out->kind[0] || out->capability[0]) ? 1u : 0u;
    return BS_PATRON_MANIFEST_OK;
}

static int pm_is_safe_hotkey_action_id(const char *s) {
    if (!s || !s[0]) return 0;
    size_t len = 0u;
    for (const char *p = s; *p; p++, len++) {
        char c = *p;
        int ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok || len + 1u >= BS_PATRON_HOTKEY_ACTION_MAX) return 0;
    }
    return 1;
}

static void pm_parse_hotkey_line(bs_patron_hotkey_spec_t *out, const char *line, size_t len) {
    len = pm_strip_comment_len(line, len);
    char trimmed[320];
    pm_trim_slice(line, len, trimmed, sizeof(trimmed));
    char *eq = strchr(trimmed, '=');
    if (!eq) return;

    char key[32], lkey[32], val[256];
    pm_trim_slice(trimmed, (size_t)(eq - trimmed), key, sizeof(key));
    pm_trim_slice(eq + 1, strlen(eq + 1), val, sizeof(val));
    pm_lower_copy(lkey, sizeof(lkey), key);
    if (strcmp(lkey, "hotkey") != 0 || !val[0]) return;

    char *p1 = strchr(val, '|');
    if (!p1) return;
    char *p2 = strchr(p1 + 1, '|');
    if (!p2) return;

    char act_raw[64], action_id[BS_PATRON_HOTKEY_ACTION_MAX];
    char label[BS_PATRON_HOTKEY_LABEL_MAX], spec[64];
    pm_trim_slice(val, (size_t)(p1 - val), act_raw, sizeof(act_raw));
    pm_lower_copy(action_id, sizeof(action_id), act_raw);
    pm_trim_slice(p1 + 1, (size_t)(p2 - (p1 + 1)), label, sizeof(label));
    pm_trim_slice(p2 + 1, strlen(p2 + 1), spec, sizeof(spec));
    if (!pm_is_safe_hotkey_action_id(action_id) || !label[0] || !spec[0]) return;

    bs_window_hotkey_bind_t bind;
    if (bs_shopkeep_hotkeys_parse_spec(spec, &bind) != BS_HOTKEYS_OK) return;

    for (uint32_t i = 0u; i < out->count; i++) {
        if (strcmp(out->items[i].action_id, action_id) == 0) {
            pm_copy_str(out->items[i].label, sizeof(out->items[i].label), label);
            out->items[i].default_bind = bind;
            return;
        }
    }
    if (out->count >= BS_PATRON_HOTKEY_MAX_PER) return;
    bs_patron_hotkey_decl_t *dst = &out->items[out->count++];
    pm_copy_str(dst->action_id, sizeof(dst->action_id), action_id);
    pm_copy_str(dst->label, sizeof(dst->label), label);
    dst->default_bind = bind;
}

int bs_shopkeep_patron_inspect_hotkeys(const char *entry_path, bs_patron_hotkey_spec_t *out) {
    if (!entry_path || !entry_path[0] || !out) return BS_PATRON_MANIFEST_ERR_INVALID;
    (void)bs_mem_zero(NULL, out, sizeof(*out));

    char clean[1024], base[64];
    if (!pm_clean_path_and_base(entry_path, clean, sizeof(clean), base, sizeof(base))) {
        return BS_PATRON_MANIFEST_ERR_INVALID;
    }
    bs_os_stat_t st;
    if (bs_os_stat(clean, &st) != 0) return BS_PATRON_MANIFEST_ERR_NOENT;
    if (!st.is_dir || !pm_has_suffix_ci(base, ".patron")) return BS_PATRON_MANIFEST_OK;

    char conf_path[1024];
    int n = snprintf(conf_path, sizeof(conf_path), "%s/Contents/Resources/manifest.conf", clean);
    if (n <= 0 || (size_t)n >= sizeof(conf_path)) return BS_PATRON_MANIFEST_OK;

    size_t len = 0u;
    char *buf = (char *)bs_os_read_file_alloc(NULL, conf_path, PM_CONF_MAX_BYTES, &len);
    if (!buf) return BS_PATRON_MANIFEST_OK;

    for (size_t pos = 0u; pos < len;) {
        size_t start = pos;
        while (pos < len && buf[pos] != '\n') pos++;
        pm_parse_hotkey_line(out, buf + start, pos - start);
        if (pos < len && buf[pos] == '\n') pos++;
    }
    bs_mem_host_free(NULL, buf);
    return BS_PATRON_MANIFEST_OK;
}

typedef struct pm_scan_ctx {
    bs_patron_scan_cb_t cb;
    void               *user_ctx;
    int                 visited;
} pm_scan_ctx_t;

static int pm_dir_entry_cb(const char *entry_name, const char *full_path, void *user_ctx) {
    pm_scan_ctx_t *ctx = (pm_scan_ctx_t *)user_ctx;
    if (!ctx || !entry_name || !entry_name[0] || entry_name[0] == '.') return 0;
    if (!pm_has_suffix_ci(entry_name, ".patron") && !pm_has_suffix_ci(entry_name, ".dylib") &&
        !pm_has_suffix_ci(entry_name, ".bsmith")) {
        return 0;
    }
    bs_patron_manifest_t m;
    if (bs_shopkeep_patron_inspect(full_path, &m) != BS_PATRON_MANIFEST_OK) return 0;
    ctx->visited++;
    return ctx->cb(&m, full_path, ctx->user_ctx);
}

int bs_shopkeep_patron_scan_dir(const char *dir_path, bs_patron_scan_cb_t cb, void *user_ctx) {
    if (!dir_path || !dir_path[0] || !cb) return BS_PATRON_MANIFEST_ERR_INVALID;
    pm_scan_ctx_t ctx = { cb, user_ctx, 0 };
    int rc = bs_os_dir_scan_all(dir_path, pm_dir_entry_cb, &ctx);
    if (rc < 0) return BS_PATRON_MANIFEST_ERR_NOENT;
    return ctx.visited;
}
