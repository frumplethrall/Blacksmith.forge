/*
 * Blacksmith/shopkeep/runner/src/bs_shopkeep_config.c
 * Pure-C23 single-owner Universal Configuration Manager (`blacksmith.conf`).
 */
#include "bs_shopkeep_config.h"

#include <stddef.h>
#include <stdint.h>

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

const char *bs_shopkeep_config_get_dir(const bs_config_paths_t *paths, bs_config_dir_kind_t kind) {
    return (paths && (uint32_t)kind < BS_CONFIG_DIR_COUNT) ? paths->dirs[kind] : "";
}

const char *bs_shopkeep_config_dir_key(bs_config_dir_kind_t kind) {
    return ((uint32_t)kind < BS_CONFIG_DIR_COUNT) ? kCfgDirSpecs[kind].key : "";
}

const char *bs_shopkeep_config_dir_label(bs_config_dir_kind_t kind) {
    return ((uint32_t)kind < BS_CONFIG_DIR_COUNT) ? kCfgDirSpecs[kind].label : "";
}
