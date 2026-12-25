/*
 * Blacksmith/shopkeep/runner/src/bs_shopkeep_config.c
 * Pure-C23 single-owner Universal Configuration Manager (`blacksmith.conf`).
 */
#include "bs_shopkeep_config.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define BS_CONFIG_FILE_MAX 32768u

typedef struct cfg_dir_spec {
    const char *key;
    const char *label;
} cfg_dir_spec_t;

static const cfg_dir_spec_t kCfgDirSpecs[BS_CONFIG_DIR_COUNT] = {
    [BS_CONFIG_DIR_BLACKSMITH] = { "blacksmith_dir", "Blacksmith Folder Location" },
    [BS_CONFIG_DIR_PATRONS]    = { "patrons_dir",    "Blacksmith Patron Folder"   },
    [BS_CONFIG_DIR_FORGE]      = { "forge_dir",      "Blacksmith Forge Folder"    },
    [BS_CONFIG_DIR_LOGS]       = { "logs_dir",       "Blacksmith Log Folder"      },
    [BS_CONFIG_DIR_WINE]       = { "wine_dir",       "Blacksmith WINE Folder"     },
    [BS_CONFIG_DIR_CONFIG]     = { "config_dir",     "Blacksmith Config Folder"   },
    [BS_CONFIG_DIR_SHELVES]    = { "shelves_dir",    "Blacksmith Shelves Folder"  },
    [BS_CONFIG_DIR_CASTS]      = { "casts_dir",      "Blacksmith Casts Folder"    },
    [BS_CONFIG_DIR_SDK]        = { "sdk_dir",        "Blacksmith SDK Folder"      },
    [BS_CONFIG_DIR_CACHE]      = { "cache_dir",      "Blacksmith Cache Folder"    },
};

static const char *const kCfgDefaultSubs[BS_CONFIG_DIR_COUNT] = {
    "", "Patrons", "Runtime", "Logs", "Runners", "Config", "Shelves", "Casts", "SDK", "Cache",
};

static const char *const kCfgShortTags[BS_CONFIG_DIR_COUNT] = {
    "Blacksmith", "Patrons", "Forge", "Logs", "WINE", "Config", "Shelves", "Casts", "SDK", "Cache",
};

static const char *const kCfgEnvVars[BS_CONFIG_DIR_COUNT][2] = {
    { "BLACKSMITH_DIR", "BLACKSMITH_APP_DATA_DIR" }, { "BLACKSMITH_PATRONS_DIR", NULL },
    { "BLACKSMITH_FORGE_DIR", "BLACKSMITH_RUNTIME_DIR" }, { "BLACKSMITH_LOGS_DIR", NULL },
    { "BLACKSMITH_WINE_DIR", NULL }, { "BLACKSMITH_CONFIG_DIR", NULL },
    { "BLACKSMITH_SHELVES_DIR", NULL }, { "BLACKSMITH_CASTS_DIR", NULL },
    { "BLACKSMITH_SDK_DIR", NULL }, { "BLACKSMITH_CACHE_DIR", NULL },
};

static int cfg_copy_norm(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return BS_CONFIG_ERR_INVALID;
    dst[0] = '\0';
    if (!src || !src[0]) return BS_CONFIG_OK;
    if (src[0] == '~' && (src[1] == '/' || src[1] == '\0')) {
        const char *home = bs_os_getenv("HOME");
        if (!home || !home[0]) return BS_CONFIG_ERR_NOENT;
        size_t hl = strlen(home);
        while (hl > 1u && home[hl - 1u] == '/') hl--;
        int n = snprintf(dst, cap, "%.*s%s", (int)hl, home, src[1] ? (src + 1) : "");
        if (n <= 0 || (size_t)n >= cap) { dst[0] = '\0'; return BS_CONFIG_ERR_INVALID; }
    } else {
        size_t n = strlen(src);
        if (n >= cap) return BS_CONFIG_ERR_INVALID;
        (void)bs_mem_copy(NULL, dst, cap, src, n);
        dst[n] = '\0';
    }
    size_t len = strlen(dst);
    while (len > 1u && dst[len - 1u] == '/') dst[--len] = '\0';
    return BS_CONFIG_OK;
}

static int cfg_join(char *dst, size_t cap, const char *base, const char *sub) {
    if (!dst || cap == 0u || !base || !base[0]) return BS_CONFIG_ERR_INVALID;
    if (!sub || !sub[0]) return cfg_copy_norm(dst, cap, base);
    size_t bl = strlen(base);
    while (bl > 1u && base[bl - 1u] == '/') bl--;
    int n = snprintf(dst, cap, "%.*s/%s", (int)bl, base, sub);
    if (n <= 0 || (size_t)n >= cap) { dst[0] = '\0'; return BS_CONFIG_ERR_INVALID; }
    return BS_CONFIG_OK;
}

int bs_shopkeep_config_anchor_dir(char *out_dir, size_t cap) {
    if (!out_dir || cap == 0u) return BS_CONFIG_ERR_INVALID;
    out_dir[0] = '\0';
    const char *env_d = bs_os_getenv("BLACKSMITH_DIR");
    if (!env_d || !env_d[0]) env_d = bs_os_getenv("BLACKSMITH_APP_DATA_DIR");
    if (env_d && env_d[0]) return cfg_copy_norm(out_dir, cap, env_d);
    const char *home = bs_os_getenv("HOME");
    return (home && home[0])
               ? cfg_join(out_dir, cap, home, "Library/Application Support/Blacksmith")
               : BS_CONFIG_ERR_NOENT;
}

int bs_shopkeep_config_default_file(char *out_path, size_t cap) {
    if (!out_path || cap == 0u) return BS_CONFIG_ERR_INVALID;
    out_path[0] = '\0';
    const char *env_c = bs_os_getenv("BLACKSMITH_CONFIG_CONF");
    if (env_c && env_c[0]) return cfg_copy_norm(out_path, cap, env_c);
    char anchor[BS_CONFIG_PATH_MAX];
    int rc = bs_shopkeep_config_anchor_dir(anchor, sizeof(anchor));
    return (rc == BS_CONFIG_OK) ? cfg_join(out_path, cap, anchor, "Config/blacksmith.conf") : rc;
}

static int cfg_ieq_n(const char *a, size_t n, const char *b) {
    if (strlen(b) != n) return 0;
    for (size_t i = 0u; i < n; i++) {
        char ca = (a[i] >= 'A' && a[i] <= 'Z') ? (char)(a[i] + 32) : a[i];
        char cb = (b[i] >= 'A' && b[i] <= 'Z') ? (char)(b[i] + 32) : b[i];
        if (ca != cb) return 0;
    }
    return 1;
}

static void cfg_copy_temper_id(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    dst[0] = '\0';
    if (!src || !src[0]) return;
    while (*src == ' ' || *src == '\t') src++;
    size_t n = strlen(src);
    while (n > 0u && (src[n - 1u] == ' ' || src[n - 1u] == '\t' || src[n - 1u] == '\r')) n--;
    if (n == 0u || cfg_ieq_n(src, n, "auto")) return;
    if (n >= cap) n = cap - 1u;
    for (size_t i = 0u; i < n; i++) {
        dst[i] = (src[i] >= 'A' && src[i] <= 'Z') ? (char)(src[i] + 32) : src[i];
    }
    dst[n] = '\0';
}

static void cfg_parse_line(const char *line, size_t llen, bs_config_paths_t *out, uint32_t *mask) {
    for (size_t i = 0u; i < llen; i++) {
        if (line[i] == '#' && (i == 0u || line[i - 1u] == ' ' || line[i - 1u] == '\t')) {
            llen = i;
            break;
        }
    }
    while (llen > 0u && (line[0] == ' ' || line[0] == '\t' || line[0] == '\r')) { line++; llen--; }
    while (llen > 0u && (line[llen - 1u] == ' ' || line[llen - 1u] == '\t' || line[llen - 1u] == '\r')) llen--;
    static const char kEq = '=';
    const char *eq = (llen > 0u) ? (const char *)bs_mem_find(line, (uint64_t)llen, &kEq, 1u) : NULL;
    if (!eq) return;
    size_t klen = (size_t)(eq - line);
    while (klen > 0u && (line[klen - 1u] == ' ' || line[klen - 1u] == '\t')) klen--;
    const char *vs = eq + 1;
    size_t vlen = (size_t)((line + llen) - vs);
    while (vlen > 0u && (*vs == ' ' || *vs == '\t')) { vs++; vlen--; }
    if (klen == 0u || vlen == 0u || vlen >= BS_CONFIG_PATH_MAX) return;
    char vbuf[BS_CONFIG_PATH_MAX];
    (void)bs_mem_copy(NULL, vbuf, sizeof(vbuf), vs, vlen);
    vbuf[vlen] = '\0';
    if (cfg_ieq_n(line, klen, "win_gpu_temper")) {
        cfg_copy_temper_id(out->win_gpu_temper, sizeof(out->win_gpu_temper), vbuf);
        return;
    }
    for (uint32_t i = 0u; i < BS_CONFIG_DIR_COUNT; i++) {
        if (cfg_ieq_n(line, klen, kCfgDirSpecs[i].key)) {
            if (cfg_copy_norm(out->dirs[i], BS_CONFIG_PATH_MAX, vbuf) == BS_CONFIG_OK && out->dirs[i][0]) {
                *mask |= BS_CONFIG_CUSTOM_BIT(i);
            }
            return;
        }
    }
}

static void cfg_finalize_defaults(bs_config_paths_t *out, uint32_t set_mask) {
    char def_root[BS_CONFIG_PATH_MAX] = "";
    const char *home = bs_os_getenv("HOME");
    if (home && home[0]) (void)cfg_join(def_root, sizeof(def_root), home, "Library/Application Support/Blacksmith");
    const char *root = out->dirs[BS_CONFIG_DIR_BLACKSMITH];
    uint32_t custom = (def_root[0] && root[0] && strcmp(root, def_root) != 0)
                          ? BS_CONFIG_CUSTOM_BIT(BS_CONFIG_DIR_BLACKSMITH) : 0u;
    for (uint32_t i = 1u; i < BS_CONFIG_DIR_COUNT; i++) {
        char derived[BS_CONFIG_PATH_MAX] = "";
        if (root[0]) (void)cfg_join(derived, sizeof(derived), root, kCfgDefaultSubs[i]);
        if ((set_mask & BS_CONFIG_CUSTOM_BIT(i)) == 0u || !out->dirs[i][0]) {
            (void)cfg_copy_norm(out->dirs[i], BS_CONFIG_PATH_MAX, derived);
        }
        if (derived[0] && out->dirs[i][0] && strcmp(out->dirs[i], derived) != 0) custom |= BS_CONFIG_CUSTOM_BIT(i);
    }
    out->size = (uint32_t)sizeof(*out);
    out->abi_version = BS_CONFIG_ABI_V1;
    out->custom_mask = custom;
}

static int cfg_load_into(const char *conf_path, bs_config_paths_t *out, uint32_t *set_mask) {
    if (!conf_path || !conf_path[0]) return BS_CONFIG_ERR_NOENT;
    size_t len = 0u;
    char *buf = (char *)bs_os_read_file_alloc(NULL, conf_path, BS_CONFIG_FILE_MAX, &len);
    if (!buf) return BS_CONFIG_ERR_NOENT;
    for (size_t pos = 0u; pos < len; ) {
        size_t s = pos;
        while (pos < len && buf[pos] != '\n') pos++;
        cfg_parse_line(buf + s, pos - s, out, set_mask);
        if (pos < len && buf[pos] == '\n') pos++;
    }
    bs_mem_host_free(NULL, buf);
    return BS_CONFIG_OK;
}

int bs_shopkeep_config_load_file(const char *conf_path, bs_config_paths_t *out) {
    if (!out || !conf_path || !conf_path[0]) return BS_CONFIG_ERR_INVALID;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    (void)bs_shopkeep_config_anchor_dir(out->dirs[BS_CONFIG_DIR_BLACKSMITH], BS_CONFIG_PATH_MAX);
    (void)cfg_copy_norm(out->config_file, sizeof(out->config_file), conf_path);
    uint32_t set_mask = 0u;
    int rc = cfg_load_into(conf_path, out, &set_mask);
    cfg_finalize_defaults(out, set_mask);
    return rc;
}

int bs_shopkeep_config_resolve(const bs_config_paths_t *overrides_or_null,
                               bs_config_paths_t *out) {
    if (!out) return BS_CONFIG_ERR_INVALID;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    int isolated = (overrides_or_null && overrides_or_null->config_file[0] != '\0');
    int anchor_rc = isolated
        ? BS_CONFIG_OK
        : bs_shopkeep_config_anchor_dir(out->dirs[BS_CONFIG_DIR_BLACKSMITH], BS_CONFIG_PATH_MAX);
    if (isolated) {
        (void)cfg_copy_norm(out->config_file, sizeof(out->config_file), overrides_or_null->config_file);
        if (overrides_or_null->dirs[BS_CONFIG_DIR_BLACKSMITH][0]) {
            (void)cfg_copy_norm(out->dirs[BS_CONFIG_DIR_BLACKSMITH], BS_CONFIG_PATH_MAX,
                                overrides_or_null->dirs[BS_CONFIG_DIR_BLACKSMITH]);
        }
    } else {
        (void)bs_shopkeep_config_default_file(out->config_file, sizeof(out->config_file));
    }
    uint32_t set_mask = 0u;
    if (out->config_file[0]) (void)cfg_load_into(out->config_file, out, &set_mask);
    if (!isolated) {
        for (uint32_t i = 0u; i < BS_CONFIG_DIR_COUNT; i++) {
            const char *ev = bs_os_getenv(kCfgEnvVars[i][0]);
            if ((!ev || !ev[0]) && kCfgEnvVars[i][1]) ev = bs_os_getenv(kCfgEnvVars[i][1]);
            if (ev && ev[0] && cfg_copy_norm(out->dirs[i], BS_CONFIG_PATH_MAX, ev) == BS_CONFIG_OK) {
                set_mask |= BS_CONFIG_CUSTOM_BIT(i);
            }
        }
        const char *env_gpu = bs_os_getenv("BLACKSMITH_WIN_GPU_TEMPER");
        if (env_gpu && env_gpu[0]) cfg_copy_temper_id(out->win_gpu_temper, sizeof(out->win_gpu_temper), env_gpu);
    }
    if (overrides_or_null) {
        for (uint32_t i = isolated ? 1u : 0u; i < BS_CONFIG_DIR_COUNT; i++) {
            if (overrides_or_null->dirs[i][0] &&
                cfg_copy_norm(out->dirs[i], BS_CONFIG_PATH_MAX, overrides_or_null->dirs[i]) == BS_CONFIG_OK) {
                set_mask |= BS_CONFIG_CUSTOM_BIT(i);
            }
        }
        if (overrides_or_null->win_gpu_temper[0]) {
            cfg_copy_temper_id(out->win_gpu_temper, sizeof(out->win_gpu_temper), overrides_or_null->win_gpu_temper);
        }
    }
    if (!out->dirs[BS_CONFIG_DIR_BLACKSMITH][0]) return (anchor_rc != BS_CONFIG_OK) ? anchor_rc : BS_CONFIG_ERR_NOENT;
    cfg_finalize_defaults(out, set_mask);
    return BS_CONFIG_OK;
}

static int cfg_write_atomic(const char *path, const bs_config_paths_t *paths) {
    char buf[8192];
    int n = snprintf(buf, sizeof(buf), "# Blacksmith Universal Configuration Manager\n");
    if (n <= 0 || (size_t)n >= sizeof(buf)) return BS_CONFIG_ERR_IO;
    size_t pos = (size_t)n;
    for (uint32_t i = 0u; i < BS_CONFIG_DIR_COUNT; i++) {
        if (!paths->dirs[i][0] || (i > 0u && (paths->custom_mask & BS_CONFIG_CUSTOM_BIT(i)) == 0u)) continue;
        int wn = snprintf(buf + pos, sizeof(buf) - pos, "%s = %s\n", kCfgDirSpecs[i].key, paths->dirs[i]);
        if (wn <= 0 || (size_t)wn >= sizeof(buf) - pos) return BS_CONFIG_ERR_IO;
        pos += (size_t)wn;
    }
    if (paths->win_gpu_temper[0]) {
        int wn = snprintf(buf + pos, sizeof(buf) - pos, "win_gpu_temper = %s\n", paths->win_gpu_temper);
        if (wn <= 0 || (size_t)wn >= sizeof(buf) - pos) return BS_CONFIG_ERR_IO;
        pos += (size_t)wn;
    }
    const char *sl = strrchr(path, '/');
    if (sl && sl > path && (size_t)(sl - path) < BS_CONFIG_PATH_MAX) {
        char pdir[BS_CONFIG_PATH_MAX];
        (void)bs_mem_copy(NULL, pdir, sizeof(pdir), path, (size_t)(sl - path));
        pdir[sl - path] = '\0';
        (void)bs_os_mkdir_p(pdir);
    }
    return (bs_os_write_file_atomic(path, buf, pos) == 0) ? BS_CONFIG_OK : BS_CONFIG_ERR_IO;
}

int bs_shopkeep_config_save_file(const char *conf_path_or_null, const bs_config_paths_t *paths) {
    if (!paths || !paths->dirs[BS_CONFIG_DIR_BLACKSMITH][0]) return BS_CONFIG_ERR_INVALID;
    bs_config_paths_t norm;
    (void)bs_mem_zero(NULL, &norm, sizeof(norm));
    uint32_t mask = 0u;
    for (uint32_t i = 0u; i < BS_CONFIG_DIR_COUNT; i++) {
        if (!paths->dirs[i][0]) continue;
        if (cfg_copy_norm(norm.dirs[i], BS_CONFIG_PATH_MAX, paths->dirs[i]) != BS_CONFIG_OK) return BS_CONFIG_ERR_INVALID;
        mask |= BS_CONFIG_CUSTOM_BIT(i);
    }
    cfg_copy_temper_id(norm.win_gpu_temper, sizeof(norm.win_gpu_temper), paths->win_gpu_temper);
    cfg_finalize_defaults(&norm, mask);
    char target[BS_CONFIG_PATH_MAX];
    if (conf_path_or_null && conf_path_or_null[0]) {
        return (cfg_copy_norm(target, sizeof(target), conf_path_or_null) == BS_CONFIG_OK)
                   ? cfg_write_atomic(target, &norm) : BS_CONFIG_ERR_INVALID;
    }
    int rc = bs_shopkeep_config_default_file(target, sizeof(target));
    if (rc != BS_CONFIG_OK) return rc;
    rc = cfg_write_atomic(target, &norm);
    char reloc[BS_CONFIG_PATH_MAX];
    if (rc == BS_CONFIG_OK &&
        cfg_join(reloc, sizeof(reloc), norm.dirs[BS_CONFIG_DIR_CONFIG], "blacksmith.conf") == BS_CONFIG_OK &&
        strcmp(reloc, target) != 0) {
        (void)cfg_write_atomic(reloc, &norm);
    }
    return rc;
}

int bs_shopkeep_config_ensure_dirs(const bs_config_paths_t *paths) {
    if (!paths || !paths->dirs[BS_CONFIG_DIR_BLACKSMITH][0]) return BS_CONFIG_ERR_INVALID;
    for (uint32_t i = 0u; i < BS_CONFIG_DIR_COUNT; i++) {
        if (!paths->dirs[i][0]) continue;
        if (bs_os_mkdir_p(paths->dirs[i]) != 0) return BS_CONFIG_ERR_IO;
    }
    return BS_CONFIG_OK;
}

static int cfg_is_home_path(const char *norm) {
    const char *home = bs_os_getenv("HOME");
    if (!home || !home[0]) return 0;
    char hnorm[BS_CONFIG_PATH_MAX], priv[BS_CONFIG_PATH_MAX];
    if (cfg_copy_norm(hnorm, sizeof(hnorm), home) != BS_CONFIG_OK || !hnorm[0]) return 0;
    if (strcmp(norm, hnorm) == 0) return 1;
    int pn = snprintf(priv, sizeof(priv), "/private%s", hnorm);
    return (pn > 0 && (size_t)pn < sizeof(priv) && strcmp(norm, priv) == 0);
}

int bs_shopkeep_config_format_display(const bs_config_paths_t *paths, const char *abs_path,
                                      char *out, size_t cap) {
    if (!out || cap == 0u) return BS_CONFIG_ERR_INVALID;
    out[0] = '\0';
    if (!abs_path || !abs_path[0]) return BS_CONFIG_OK;
    char norm[BS_CONFIG_PATH_MAX];
    if (cfg_copy_norm(norm, sizeof(norm), abs_path) != BS_CONFIG_OK) return BS_CONFIG_ERR_INVALID;
    int best = -1;
    size_t best_len = 0u;
    if (paths) {
        for (uint32_t i = 0u; i < BS_CONFIG_DIR_COUNT; i++) {
            const char *d = paths->dirs[i];
            size_t dl = strlen(d);
            if (dl == 0u || dl <= best_len) continue;
            if (strncmp(norm, d, dl) == 0 && (norm[dl] == '\0' || norm[dl] == '/')) {
                best = (int)i;
                best_len = dl;
            }
        }
    }
    int n = 0;
    if (best >= 0 && norm[best_len] == '/') {
        n = snprintf(out, cap, "%s/%s", kCfgShortTags[best], norm + best_len + 1u);
    } else if (best >= 0 && (paths->custom_mask & BS_CONFIG_CUSTOM_BIT((uint32_t)best)) == 0u) {
        n = snprintf(out, cap, "%s", kCfgShortTags[best]);
    } else if (cfg_is_home_path(norm)) {
        n = snprintf(out, cap, "~");
    } else {
        const char *sl = strrchr(norm, '/');
        n = (sl && sl[1]) ? snprintf(out, cap, "\xe2\x80\xa6/%s", sl + 1) : snprintf(out, cap, "%s", norm);
    }
    if (n < 0 || (size_t)n >= cap) { out[cap - 1u] = '\0'; return BS_CONFIG_ERR_INVALID; }
    return BS_CONFIG_OK;
}

static int cfg_is_redact_delim(char c) {
    return c == '\0' || c == '/' || c == ' ' || c == '\t' || c == '\n' || c == '\r' ||
           c == ':' || c == '"' || c == '\'' || c == ')' || c == ']' || c == ',' || c == ';';
}

int bs_shopkeep_config_redact_text(const bs_config_paths_t *paths, const char *text,
                                   char *out, size_t cap) {
    if (!out || cap == 0u) return BS_CONFIG_ERR_INVALID;
    out[0] = '\0';
    if (!text || !text[0]) return BS_CONFIG_OK;
    struct { const char *src; size_t slen; const char *dst; } rules[BS_CONFIG_DIR_COUNT + 2u];
    uint32_t nr = 0u;
    if (paths) {
        for (uint32_t i = 0u; i < BS_CONFIG_DIR_COUNT; i++) {
            size_t sl = strlen(paths->dirs[i]);
            if (sl > 0u) rules[nr++] = (typeof(rules[0])){ paths->dirs[i], sl, kCfgShortTags[i] };
        }
    }
    char hnorm[BS_CONFIG_PATH_MAX] = "", hpriv[BS_CONFIG_PATH_MAX] = "";
    const char *home = bs_os_getenv("HOME");
    if (home && home[0] && cfg_copy_norm(hnorm, sizeof(hnorm), home) == BS_CONFIG_OK && hnorm[0]) {
        int pn = snprintf(hpriv, sizeof(hpriv), "/private%s", hnorm);
        if (pn > 0 && (size_t)pn < sizeof(hpriv)) rules[nr++] = (typeof(rules[0])){ hpriv, (size_t)pn, "~" };
        rules[nr++] = (typeof(rules[0])){ hnorm, strlen(hnorm), "~" };
    }
    for (uint32_t i = 1u; i < nr; i++) {
        auto cur = rules[i];
        uint32_t j = i;
        while (j > 0u && rules[j - 1u].slen < cur.slen) { rules[j] = rules[j - 1u]; j--; }
        rules[j] = cur;
    }
    size_t wp = 0u;
    for (const char *p = text; *p && wp + 1u < cap; ) {
        uint32_t m = nr;
        for (uint32_t i = 0u; i < nr; i++) {
            if (strncmp(p, rules[i].src, rules[i].slen) == 0 && cfg_is_redact_delim(p[rules[i].slen])) {
                m = i; break;
            }
        }
        if (m < nr) {
            size_t dl = strlen(rules[m].dst);
            if (wp + dl >= cap) dl = cap - 1u - wp;
            (void)bs_mem_copy(NULL, out + wp, cap - wp, rules[m].dst, dl);
            wp += dl;
            p += rules[m].slen;
        } else {
            out[wp++] = *p++;
        }
    }
    out[wp] = '\0';
    return BS_CONFIG_OK;
}

const char *bs_shopkeep_config_get_dir(const bs_config_paths_t *paths, bs_config_dir_kind_t kind) {
    return (paths && (uint32_t)kind < BS_CONFIG_DIR_COUNT) ? paths->dirs[kind] : "";
}

const char *bs_shopkeep_config_dir_key(bs_config_dir_kind_t kind) {
    return ((uint32_t)kind < BS_CONFIG_DIR_COUNT) ? kCfgDirSpecs[kind].key : "";
}

const char *bs_shopkeep_config_dir_label(bs_config_dir_kind_t kind) {
    return ((uint32_t)kind < BS_CONFIG_DIR_COUNT) ? kCfgDirSpecs[kind].label : "";
}
