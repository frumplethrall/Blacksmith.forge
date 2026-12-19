/*
 * Blacksmith/casts/src/bs_cast_entry.c
 * Pure-C23 single-export entry shim for standalone Blacksmith Cast `.bsmith`
 * plugins (e.g. `vol.bsmith`). Linked with `casts/src/bs_cast_entry.exp` so
 * each Cast bundle exports strictly `_bs_forge_plugin_get_abi_v1`.
 */
#include "bs_forge_services_contract.h"

extern const bs_forge_services_contract_v1_t *BS_CAST_ENTRY_FN(void);

__attribute__((visibility("default")))
const bs_forge_services_contract_v1_t *bs_forge_plugin_get_abi_v1(void) {
    return BS_CAST_ENTRY_FN();
}
