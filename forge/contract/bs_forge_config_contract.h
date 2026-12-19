/*
 * Blacksmith/forge/contract/bs_forge_config_contract.h
 * Forge Doorway: "forge.config.v1" — Universal Configuration Manager Paths.
 *
 * Pure-C23 const function-pointer table published once at boot by Shopkeep so
 * external Patrons query canonical Blacksmith folder locations (Blacksmith root,
 * Patrons, Forge/Runtime, Logs, WINE, etc.) with ZERO shopkeep/ includes and
 * ZERO duplicated HOME/Application Support path construction.
 *
 * ZERO Metal, Objective-C, Swift, C++, guest-API, Core, Bellows, or Shopkeep headers.
 * ZERO static inline functions; ZERO mutable globals.
 */
#ifndef BS_FORGE_CONFIG_CONTRACT_H
#define BS_FORGE_CONFIG_CONTRACT_H

#include "bs_abi_config.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_FORGE_CONFIG_CONTRACT_ABI_V1 1u
#define BS_FORGE_SERVICE_CONFIG_V1      "forge.config.v1"

typedef struct bs_forge_config_contract_v1 {
    uint32_t size;
    uint32_t abi_version; /* BS_FORGE_CONFIG_CONTRACT_ABI_V1 */

    /* Immutable resolved configuration snapshot (valid for lifetime of host). */
    const bs_config_paths_t *(*get_paths)(const void *ctx);

    /* O(1) canonical directory lookup by bs_config_dir_kind_t (returns "" if invalid). */
    const char              *(*get_dir)(const void *ctx, bs_config_dir_kind_t kind);

    /* Formats an absolute path as a safe logical folder label (zero full host paths). */
    int                      (*format_display)(const void *ctx, const char *abs_path,
                                               char *out, size_t cap);
} bs_forge_config_contract_v1_t;

/* Boot-published direct const doorway ("forge.config.v1"). */
typedef struct bs_forge_config_service_v1 {
    uint32_t                             size;
    uint32_t                             abi_version; /* BS_FORGE_CONFIG_CONTRACT_ABI_V1 */
    const void                          *ctx;         /* First argument to vt methods */
    const bs_config_paths_t             *paths;       /* Direct O(1) read-only paths pointer */
    const bs_forge_config_contract_v1_t *vt;
} bs_forge_config_service_v1_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_FORGE_CONFIG_CONTRACT_H */
