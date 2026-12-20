/*
 * Blacksmith/abi/bs_abi_config.h
 * Header-only pure-C23 single source of truth for Blacksmith's Universal
 * Configuration Manager canonical folder kinds and resolved path snapshot.
 *
 * Rev 25 abi/ invariants:
 *   - Pure C23 header-only: ZERO functions, ZERO state, ZERO Metal, ZERO OS calls.
 *   - Includes ONLY C standard headers (<stdint.h>).
 */
#ifndef BS_ABI_CONFIG_H
#define BS_ABI_CONFIG_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_CONFIG_ABI_V1            1u
#define BS_CONFIG_PATH_MAX          512u
#define BS_CONFIG_TEMPER_MAX        32u
#define BS_CONFIG_PRIMARY_DIR_COUNT 5u

/* Canonical Blacksmith managed folder slots.
 * First 5 (0..4) are the primary user-configurable locations; 5..9 derive
 * from BS_CONFIG_DIR_BLACKSMITH unless explicitly overridden. */
typedef enum bs_config_dir_kind {
    BS_CONFIG_DIR_BLACKSMITH = 0u, /* Root Blacksmith data folder */
    BS_CONFIG_DIR_PATRONS    = 1u, /* Drop-in .patron bundles */
    BS_CONFIG_DIR_FORGE      = 2u, /* Forge / Core Runtime binaries & libs */
    BS_CONFIG_DIR_LOGS       = 3u, /* Persistent run logs & Nibbler archives */
    BS_CONFIG_DIR_WINE       = 4u, /* Wine + FEX runner installs (Runners/) */
    BS_CONFIG_DIR_CONFIG     = 5u, /* Config/ (blacksmith.conf, patrons.conf, hotkeys.conf) */
    BS_CONFIG_DIR_SHELVES    = 6u, /* Declarative Shelves/ packages */
    BS_CONFIG_DIR_CASTS      = 7u, /* Optional Cast .bsmith libraries */
    BS_CONFIG_DIR_SDK        = 8u, /* Optional developer SDK install */
    BS_CONFIG_DIR_CACHE      = 9u, /* Download & build caches */
    BS_CONFIG_DIR_COUNT      = 10u
} bs_config_dir_kind_t;

#define BS_CONFIG_CUSTOM_BIT(kind) (1u << (uint32_t)(kind))

/* Fixed-width resolved location snapshot shared by Shopkeep, Forge, Patrons, and apps. */
typedef struct bs_config_paths {
    uint32_t size;
    uint32_t abi_version; /* BS_CONFIG_ABI_V1 */
    uint32_t custom_mask; /* BS_CONFIG_CUSTOM_BIT(k) set when dir k differs from default */
    uint32_t _pad;
    char     config_file[BS_CONFIG_PATH_MAX];
    char     dirs[BS_CONFIG_DIR_COUNT][BS_CONFIG_PATH_MAX];
    char     win_gpu_temper[BS_CONFIG_TEMPER_MAX]; /* "" = auto HW equivalent, else "rtx_5060"|"rtx_5070"|"rtx_5080" */
} bs_config_paths_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_ABI_CONFIG_H */
