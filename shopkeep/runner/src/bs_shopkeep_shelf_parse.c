/*
 * Blacksmith/shopkeep/runner/src/bs_shopkeep_shelf_parse.c
 * Table-driven `shelf.conf` parser, catalog loader, and Bellows SHA-256 verifier.
 *
 * ZERO mutable globals (Gate A6a), ZERO raw libc mem/file primitives (Gate A21),
 * ZERO Forge/Core/OS dependencies outside Bellows (Gate A27).
 */
#include "bs_shopkeep_shelf_internal.h"

#include "bs_bellows_hash.h"
#include "bs_bellows_os.h"

#include <stdio.h>
#include <string.h>

#define BS_SHELF_CONF_MAX_BYTES 65536u
#define BS_SHELF_HASH_MAX_BYTES (512u * 1024u * 1024u)

typedef struct shelf_abi_tag {
    const char *name;
    uint32_t    bit;
} shelf_abi_tag_t;

typedef struct shelf_kind_tag {
    const char     *name;
    bs_shelf_kind_t kind;
} shelf_kind_tag_t;

typedef void (*shelf_key_fn_t)(bs_shelf_entry_t *e, const char *val);

typedef struct shelf_key_entry {
    const char    *key;
    shelf_key_fn_t fn;
} shelf_key_entry_t;

static const shelf_abi_tag_t kShelfAbiTags[6] = {
    { "x86",          BS_SHELF_ABI_X86          },
    { "x64",          BS_SHELF_ABI_X64          },
    { "guest_window", BS_SHELF_ABI_GUEST_WINDOW },
    { "arm64_x18",    BS_SHELF_ABI_ARM64_X18    },
    { "arm64ec_x18",  BS_SHELF_ABI_ARM64EC_X18  },
    { "darwin_arm64", BS_SHELF_ABI_DARWIN_ARM64 },
};

static const shelf_kind_tag_t kShelfKindTags[4] = {
    { "runner",     BS_SHELF_KIND_RUNNER     },
    { "guest_libs", BS_SHELF_KIND_GUEST_LIBS },
    { "runtime",    BS_SHELF_KIND_RUNTIME    },
    { "storefront", BS_SHELF_KIND_STOREFRONT },
};

static int shelf_is_space(char ch) {
    return (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') ? 1 : 0;
}

void bs_shelf_str_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    if (n > 0u) (void)bs_mem_copy(NULL, dst, cap, src, n);
    dst[n] = '\0';
}

void bs_shelf_trim_slice(const char *src, size_t len, char *out, size_t cap) {
    size_t a = 0u, b = len;
    while (a < b && shelf_is_space(src[a])) a++;
    while (b > a && shelf_is_space(src[b - 1u])) b--;
    size_t n = b - a;
    if (n >= cap) n = cap - 1u;
    if (n > 0u) (void)bs_mem_copy(NULL, out, cap, src + a, n);
    out[n] = '\0';
}

int bs_shelf_join_path(char *out, size_t cap, const char *base, const char *rel) {
    if (!out || cap == 0u || !rel || !rel[0]) return -1;
    if (rel[0] == '/') {
        bs_shelf_str_copy(out, cap, rel);
        return 0;
    }
    if (!base || !base[0]) return -1;
    size_t blen = strlen(base);
    while (blen > 1u && base[blen - 1u] == '/') blen--;
    int n = snprintf(out, cap, "%.*s/%s", (int)blen, base, rel);
    if (n <= 0 || (size_t)n >= cap) {
        out[0] = '\0';
        return -1;
    }
    return 0;
}

static uint32_t shelf_parse_csv(const char *val, char *out_base, size_t stride, uint32_t max_items) {
    uint32_t cnt = 0u;
    const char *p = val;
    while (*p && cnt < max_items) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        char *slot = out_base + (size_t)cnt * stride;
        bs_shelf_trim_slice(p, len, slot, stride);
        if (slot[0] != '\0') cnt++;
        if (!comma) break;
        p = comma + 1;
    }
    return cnt;
}

static uint32_t shelf_parse_abi_mask(const char *val) {
    char toks[8][32];
    uint32_t n = shelf_parse_csv(val, &toks[0][0], 32u, 8u);
    uint32_t mask = 0u;
    for (uint32_t i = 0u; i < n; i++) {
        for (size_t k = 0u; k < sizeof(kShelfAbiTags) / sizeof(kShelfAbiTags[0]); k++) {
            if (strcasecmp(toks[i], kShelfAbiTags[k].name) == 0) {
                mask |= kShelfAbiTags[k].bit;
                break;
            }
        }
    }
    return mask;
}

static void key_id(bs_shelf_entry_t *e, const char *v)               { bs_shelf_str_copy(e->meta.id, sizeof(e->meta.id), v); }
static void key_title(bs_shelf_entry_t *e, const char *v)            { bs_shelf_str_copy(e->meta.title, sizeof(e->meta.title), v); }
static void key_family(bs_shelf_entry_t *e, const char *v)           { bs_shelf_str_copy(e->meta.family, sizeof(e->meta.family), v); }
static void key_version(bs_shelf_entry_t *e, const char *v)          { bs_shelf_str_copy(e->meta.version, sizeof(e->meta.version), v); }
static void key_default(bs_shelf_entry_t *e, const char *v)          { e->meta.is_default = (strcmp(v, "1") == 0 || strcasecmp(v, "true") == 0) ? 1 : 0; }
static void key_abi(bs_shelf_entry_t *e, const char *v)              { e->meta.abi_bits |= shelf_parse_abi_mask(v); }
static void key_requires_abi(bs_shelf_entry_t *e, const char *v)     { e->meta.requires_abi |= shelf_parse_abi_mask(v); }
static void key_forbids_abi(bs_shelf_entry_t *e, const char *v)      { e->meta.forbids_abi |= shelf_parse_abi_mask(v); }
static void key_root(bs_shelf_entry_t *e, const char *v)             { bs_shelf_str_copy(e->root_rel, sizeof(e->root_rel), v); }
static void key_loader(bs_shelf_entry_t *e, const char *v)           { bs_shelf_str_copy(e->loader_rel, sizeof(e->loader_rel), v); }
static void key_wineserver(bs_shelf_entry_t *e, const char *v)       { bs_shelf_str_copy(e->wineserver_rel, sizeof(e->wineserver_rel), v); }
static void key_patron(bs_shelf_entry_t *e, const char *v)           { (void)bs_shopkeep_policy_normalize(v, e->patron_stem, sizeof(e->patron_stem)); }
static void key_requires_staged(bs_shelf_entry_t *e, const char *v)  { bs_shelf_str_copy(e->requires_staged, sizeof(e->requires_staged), v); }
static void key_payload_env(bs_shelf_entry_t *e, const char *v)      { bs_shelf_str_copy(e->payload_dir_env, sizeof(e->payload_dir_env), v); }
static void key_payload_fallback(bs_shelf_entry_t *e, const char *v) { bs_shelf_str_copy(e->payload_dir_fallback, sizeof(e->payload_dir_fallback), v); }
static void key_sys32_dir(bs_shelf_entry_t *e, const char *v)        { bs_shelf_str_copy(e->sys32_dir, sizeof(e->sys32_dir), v); }
static void key_syswow64_dir(bs_shelf_entry_t *e, const char *v)     { bs_shelf_str_copy(e->syswow64_dir, sizeof(e->syswow64_dir), v); }
static void key_override(bs_shelf_entry_t *e, const char *v)         { bs_shelf_str_copy(e->override_mode, sizeof(e->override_mode), v); }
static void key_conflicts_fam(bs_shelf_entry_t *e, const char *v)    { bs_shelf_str_copy(e->conflicts_family, sizeof(e->conflicts_family), v); }
static void key_detect_rel(bs_shelf_entry_t *e, const char *v)       { bs_shelf_str_copy(e->detect_rel, sizeof(e->detect_rel), v); }
static void key_install_args(bs_shelf_entry_t *e, const char *v)     { bs_shelf_str_copy(e->install_args, sizeof(e->install_args), v); }
static void key_sha256(bs_shelf_entry_t *e, const char *v)           { bs_shelf_str_copy(e->sha256, sizeof(e->sha256), v); }
static void key_copy_mode(bs_shelf_entry_t *e, const char *v)        { e->copy_mode = (strcmp(v, "1") == 0 || strcasecmp(v, "true") == 0) ? 1 : 0; }

static void key_kind(bs_shelf_entry_t *e, const char *v) {
    for (size_t i = 0u; i < 4u; i++) {
        if (strcasecmp(v, kShelfKindTags[i].name) == 0) {
            e->meta.kind = kShelfKindTags[i].kind;
            return;
        }
    }
}

static void key_install_msi(bs_shelf_entry_t *e, const char *v) {
    bs_shelf_str_copy(e->install_rel, sizeof(e->install_rel), v);
    e->install_is_msi = 1;
}

static void key_install_exe(bs_shelf_entry_t *e, const char *v) {
    bs_shelf_str_copy(e->install_rel, sizeof(e->install_rel), v);
    e->install_is_msi = 0;
}

static void key_conflicts(bs_shelf_entry_t *e, const char *v) {
    e->conflict_count = shelf_parse_csv(v, &e->conflicts[0][0], 48u, BS_SHELF_MAX_CONFLICTS);
}

static void key_sys32_dll(bs_shelf_entry_t *e, const char *v) {
    if (e->sys32_dll_count < BS_SHELF_MAX_STATIC_DLLS) {
        bs_shelf_str_copy(e->sys32_dlls[e->sys32_dll_count++], 64u, v);
    }
}

static void key_syswow64_dll(bs_shelf_entry_t *e, const char *v) {
    if (e->syswow64_dll_count < BS_SHELF_MAX_STATIC_DLLS) {
        bs_shelf_str_copy(e->syswow64_dlls[e->syswow64_dll_count++], 64u, v);
    }
}

static void key_cap_dll(bs_shelf_entry_t *e, const char *v) {
    if (e->cap_count >= BS_SHELF_MAX_CAPS) return;
    const char *c1 = strchr(v, ':');
    if (!c1) return;
    const char *c2 = strchr(c1 + 1, ':');
    bs_shelf_cap_rule_t *r = &e->caps[e->cap_count];
    (void)bs_mem_zero(NULL, r, sizeof(*r));
    bs_shelf_trim_slice(v, (size_t)(c1 - v), r->cap_name, sizeof(r->cap_name));
    char dll_part[256];
    size_t dlen = c2 ? (size_t)(c2 - (c1 + 1)) : strlen(c1 + 1);
    bs_shelf_trim_slice(c1 + 1, dlen, dll_part, sizeof(dll_part));
    r->dll_count = shelf_parse_csv(dll_part, &r->dlls[0][0], 48u, BS_SHELF_MAX_DLLS_PER);
    if (c2) {
        char raw_comps[BS_SHELF_MAX_COMP_PER][BS_POLICY_NAME_MAX];
        uint32_t raw_n = shelf_parse_csv(c2 + 1, &raw_comps[0][0], BS_POLICY_NAME_MAX, BS_SHELF_MAX_COMP_PER);
        for (uint32_t i = 0u; i < raw_n; i++) {
            if (bs_shopkeep_policy_normalize(raw_comps[i], r->comps[r->comp_count], BS_POLICY_NAME_MAX)) {
                r->comp_count++;
            }
        }
    }
    if (r->cap_name[0] && r->dll_count > 0u) e->cap_count++;
}

static void key_cap_aux(bs_shelf_entry_t *e, const char *v) {
    if (e->aux_count >= BS_SHELF_MAX_AUX) return;
    const char *c1 = strchr(v, ':');
    if (!c1) return;
    bs_shelf_aux_rule_t *a = &e->aux[e->aux_count];
    (void)bs_mem_zero(NULL, a, sizeof(*a));
    bs_shelf_trim_slice(v, (size_t)(c1 - v), a->dll_name, sizeof(a->dll_name));
    a->trigger_count = shelf_parse_csv(c1 + 1, &a->triggers[0][0], BS_POLICY_CAP_MAX, BS_SHELF_MAX_CAPS);
    if (a->dll_name[0] && a->trigger_count > 0u) e->aux_count++;
}

static void key_reg_impl(bs_shelf_entry_t *e, const char *v, int is_sys) {
    if (e->reg_count >= BS_SHELF_MAX_REGS_PER) return;
    const char *s1 = strchr(v, '|');
    if (!s1) return;
    const char *s2 = strchr(s1 + 1, '|');
    if (!s2) return;
    bs_shelf_reg_op_t *r = &e->regs[e->reg_count];
    (void)bs_mem_zero(NULL, r, sizeof(*r));
    r->is_system_reg = is_sys;
    bs_shelf_trim_slice(v, (size_t)(s1 - v), r->section, sizeof(r->section));
    bs_shelf_trim_slice(s1 + 1, (size_t)(s2 - (s1 + 1)), r->value_name, sizeof(r->value_name));
    bs_shelf_trim_slice(s2 + 1, strlen(s2 + 1), r->value_rhs, sizeof(r->value_rhs));
    if (r->section[0] && r->value_name[0]) e->reg_count++;
}

static void key_reg_user(bs_shelf_entry_t *e, const char *v) { key_reg_impl(e, v, 0); }
static void key_reg_sys(bs_shelf_entry_t *e, const char *v)  { key_reg_impl(e, v, 1); }

static void key_env(bs_shelf_entry_t *e, const char *v) {
    if (e->env_count >= BS_SHELF_MAX_ENVS_PER) return;
    const char *eq = strchr(v, '=');
    if (!eq) return;
    bs_shelf_env_op_t *ev = &e->envs[e->env_count];
    bs_shelf_trim_slice(v, (size_t)(eq - v), ev->key, sizeof(ev->key));
    bs_shelf_trim_slice(eq + 1, strlen(eq + 1), ev->value, sizeof(ev->value));
    if (ev->key[0]) e->env_count++;
}

static const shelf_key_entry_t kShelfKeyTable[34] = {
    { "id",                   key_id               },
    { "title",                key_title            },
    { "family",               key_family           },
    { "version",              key_version          },
    { "kind",                 key_kind             },
    { "default",              key_default          },
    { "abi",                  key_abi              },
    { "requires_abi",         key_requires_abi     },
    { "forbids_abi",          key_forbids_abi      },
    { "root",                 key_root             },
    { "loader",               key_loader           },
    { "wineserver",           key_wineserver       },
    { "patron",               key_patron           },
    { "requires_staged",      key_requires_staged  },
    { "payload_dir_env",      key_payload_env      },
    { "payload_dir_fallback", key_payload_fallback },
    { "sys32_dir",            key_sys32_dir        },
    { "syswow64_dir",         key_syswow64_dir     },
    { "sys32_dll",            key_sys32_dll        },
    { "syswow64_dll",         key_syswow64_dll     },
    { "override",             key_override         },
    { "copy_mode",            key_copy_mode        },
    { "conflicts_family",     key_conflicts_fam    },
    { "conflicts",            key_conflicts        },
    { "detect_rel",           key_detect_rel       },
    { "install_msi",          key_install_msi      },
    { "install_exe",          key_install_exe      },
    { "install_args",         key_install_args     },
    { "sha256",               key_sha256           },
    { "cap_dll",              key_cap_dll          },
    { "cap_aux_if_any",       key_cap_aux          },
    { "reg_user",             key_reg_user         },
    { "reg_sys",              key_reg_sys          },
    { "env",                  key_env              },
};

static void shelf_parse_line(bs_shelf_entry_t *e, const char *line, size_t len) {
    for (size_t i = 0u; i < len; i++) {
        if (line[i] == '#' && (i == 0u || line[i - 1u] == ' ' || line[i - 1u] == '\t')) {
            len = i;
            break;
        }
    }
    char trimmed[640];
    bs_shelf_trim_slice(line, len, trimmed, sizeof(trimmed));
    if (!trimmed[0]) return;
    char *eq = strchr(trimmed, '=');
    if (!eq) return;
    char k[64], v[576];
    bs_shelf_trim_slice(trimmed, (size_t)(eq - trimmed), k, sizeof(k));
    bs_shelf_trim_slice(eq + 1, strlen(eq + 1), v, sizeof(v));
    if (!k[0]) return;
    for (size_t i = 0u; i < 34u; i++) {
        if (strcasecmp(k, kShelfKeyTable[i].key) == 0) {
            kShelfKeyTable[i].fn(e, v);
            return;
        }
    }
}

bs_shelf_catalog_t *bs_shopkeep_shelf_catalog_create(bs_mem_t *host_mem) {
    bs_shelf_catalog_t *cat = (bs_shelf_catalog_t *)bs_mem_host_calloc(host_mem, 1u, sizeof(*cat));
    if (!cat) return NULL;
    cat->host_mem = host_mem;
    return cat;
}

void bs_shopkeep_shelf_catalog_destroy(bs_shelf_catalog_t *cat) {
    if (!cat) return;
    bs_mem_t *hm = cat->host_mem;
    bs_mem_host_free(hm, cat->entries);
    bs_mem_host_free(hm, cat);
}

static int shelf_catalog_append(bs_shelf_catalog_t *cat, const bs_shelf_entry_t *entry) {
    for (uint32_t i = 0u; i < cat->count; i++) {
        if (strcmp(cat->entries[i].meta.id, entry->meta.id) == 0) {
            (void)bs_mem_copy(cat->host_mem, &cat->entries[i], sizeof(*entry), entry, sizeof(*entry));
            return BS_SHELF_OK;
        }
    }
    if (cat->count >= BS_SHELF_MAX_ENTRIES) return BS_SHELF_ERR_FULL;
    if (cat->count == cat->cap) {
        uint32_t ncap = (cat->cap == 0u) ? 8u : (cat->cap * 2u);
        if (ncap > BS_SHELF_MAX_ENTRIES) ncap = BS_SHELF_MAX_ENTRIES;
        bs_shelf_entry_t *next = (bs_shelf_entry_t *)bs_mem_host_realloc(
            cat->host_mem, cat->entries, (size_t)ncap * sizeof(*next), 16u);
        if (!next) return BS_SHELF_ERR_FULL;
        cat->entries = next;
        cat->cap     = ncap;
    }
    (void)bs_mem_copy(cat->host_mem, &cat->entries[cat->count], sizeof(*entry), entry, sizeof(*entry));
    cat->count++;
    return BS_SHELF_OK;
}

int bs_shopkeep_shelf_catalog_load_file(bs_shelf_catalog_t *cat, const char *manifest_path) {
    if (!cat || !manifest_path || !manifest_path[0]) return BS_SHELF_ERR_INVALID;
    size_t len = 0u;
    char *buf = (char *)bs_os_read_file_alloc(NULL, manifest_path, BS_SHELF_CONF_MAX_BYTES, &len);
    if (!buf) return BS_SHELF_ERR_NOENT;

    bs_shelf_entry_t *entry = (bs_shelf_entry_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*entry));
    if (!entry) {
        bs_mem_host_free(NULL, buf);
        return BS_SHELF_ERR_FULL;
    }
    entry->meta.is_default = 1;

    const char *slash = strrchr(manifest_path, '/');
    if (slash) {
        size_t dlen = (slash == manifest_path) ? 1u : (size_t)(slash - manifest_path);
        if (dlen >= sizeof(entry->shelf_dir)) dlen = sizeof(entry->shelf_dir) - 1u;
        (void)bs_mem_copy(NULL, entry->shelf_dir, sizeof(entry->shelf_dir), manifest_path, dlen);
        entry->shelf_dir[dlen] = '\0';
    } else {
        bs_shelf_str_copy(entry->shelf_dir, sizeof(entry->shelf_dir), ".");
    }

    size_t pos = 0u;
    while (pos < len) {
        size_t start = pos;
        while (pos < len && buf[pos] != '\n') pos++;
        shelf_parse_line(entry, buf + start, pos - start);
        if (pos < len && buf[pos] == '\n') pos++;
    }
    bs_mem_host_free(NULL, buf);

    int rc = BS_SHELF_ERR_INVALID;
    if (entry->meta.id[0] != '\0' && entry->meta.kind != BS_SHELF_KIND_NONE) {
        if (!entry->meta.title[0]) bs_shelf_str_copy(entry->meta.title, sizeof(entry->meta.title), entry->meta.id);
        rc = shelf_catalog_append(cat, entry);
    }
    bs_mem_host_free(NULL, entry);
    return rc;
}

static int shelf_dir_scan_cb(const char *entry_name, const char *full_path, void *user_ctx) {
    if (entry_name[0] == '.') return 0;
    bs_os_stat_t st;
    if (bs_os_stat(full_path, &st) != 0 || !st.is_dir) return 0;
    char conf_path[1024];
    if (bs_shelf_join_path(conf_path, sizeof(conf_path), full_path, "shelf.conf") != 0) return 0;
    if (!bs_os_path_exists(conf_path)) return 0;
    (void)bs_shopkeep_shelf_catalog_load_file((bs_shelf_catalog_t *)user_ctx, conf_path);
    return 0;
}

int bs_shopkeep_shelf_catalog_load_dir(bs_shelf_catalog_t *cat, const char *shelves_dir) {
    if (!cat || !shelves_dir || !shelves_dir[0]) return BS_SHELF_ERR_INVALID;
    int visited = bs_os_dir_scan_all(shelves_dir, shelf_dir_scan_cb, cat);
    return (visited < 0) ? BS_SHELF_ERR_NOENT : BS_SHELF_OK;
}

uint32_t bs_shopkeep_shelf_catalog_count(const bs_shelf_catalog_t *cat) {
    return cat ? cat->count : 0u;
}

int bs_shopkeep_shelf_catalog_get(const bs_shelf_catalog_t *cat, uint32_t idx,
                                  bs_shelf_summary_t *out) {
    if (!cat || !out || idx >= cat->count) return BS_SHELF_ERR_INVALID;
    (void)bs_mem_copy(NULL, out, sizeof(*out), &cat->entries[idx].meta, sizeof(*out));
    return BS_SHELF_OK;
}

int bs_shopkeep_shelf_verify_sha256(const char *file_path, const char *expected_hex) {
    if (!file_path || !file_path[0] || !expected_hex || strlen(expected_hex) != 64u) {
        return BS_SHELF_ERR_INVALID;
    }
    bs_os_stat_t st;
    if (bs_os_stat(file_path, &st) != 0 || st.is_dir || st.byte_size > (uint64_t)BS_SHELF_HASH_MAX_BYTES) {
        return BS_SHELF_ERR_NOENT;
    }
    bs_os_file_t *f = bs_os_file_open(file_path, BS_OS_FILE_READ);
    if (!f) return BS_SHELF_ERR_NOENT;

    uint8_t *chunk = (uint8_t *)bs_mem_host_alloc(NULL, 65536u, 16u);
    if (!chunk) {
        (void)bs_os_file_close(f);
        return BS_SHELF_ERR_NOENT;
    }
    bs_sha256_ctx_t ctx;
    bs_hash_sha256_init(&ctx);
    uint64_t total = 0ull;
    int over = 0;
    for (;;) {
        size_t n = bs_os_file_read(f, chunk, 65536u);
        if (n == 0u) break;
        total += (uint64_t)n;
        if (total > (uint64_t)BS_SHELF_HASH_MAX_BYTES) { over = 1; break; }
        bs_hash_sha256_update(&ctx, chunk, n);
    }
    bs_mem_host_free(NULL, chunk);
    (void)bs_os_file_close(f);
    if (over) return BS_SHELF_ERR_NOENT;

    uint8_t digest[BS_HASH_SHA256_LEN];
    bs_hash_sha256_final(&ctx, digest);

    static const char kHex[17] = "0123456789abcdef";
    char hex[65];
    for (size_t i = 0u; i < BS_HASH_SHA256_LEN; i++) {
        hex[i * 2u]      = kHex[(digest[i] >> 4u) & 0xFu];
        hex[i * 2u + 1u] = kHex[digest[i] & 0xFu];
    }
    hex[64] = '\0';
    return (strcasecmp(hex, expected_hex) == 0) ? BS_SHELF_OK : BS_SHELF_ERR_SHA256;
}
