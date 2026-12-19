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

int bs_shopkeep_config_ensure_dirs(const bs_config_paths_t *paths) {
    if (!paths || !paths->dirs[BS_CONFIG_DIR_BLACKSMITH][0]) return BS_CONFIG_ERR_INVALID;
    for (uint32_t i = 0u; i < BS_CONFIG_DIR_COUNT; i++) {
        if (!paths->dirs[i][0]) continue;
        if (bs_os_mkdir_p(paths->dirs[i]) != 0) return BS_CONFIG_ERR_IO;
    }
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
