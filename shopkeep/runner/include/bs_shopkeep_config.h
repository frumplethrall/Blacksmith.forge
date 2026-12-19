/*
 * Blacksmith/shopkeep/runner/include/bs_shopkeep_config.h
 * Sealed Pure-C23 Universal Configuration Manager (`blacksmith.conf`).
 * Depends strictly on `abi/bs_abi_config.h` and `<stddef.h>`/`<stdint.h>`.
 */
#ifndef BS_SHOPKEEP_CONFIG_H
#define BS_SHOPKEEP_CONFIG_H

#include "bs_abi_config.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_CONFIG_OK          0
#define BS_CONFIG_ERR_INVALID (-1)
#define BS_CONFIG_ERR_NOENT   (-2)
#define BS_CONFIG_ERR_IO      (-3)

const char *bs_shopkeep_config_get_dir(const bs_config_paths_t *paths, bs_config_dir_kind_t kind);
const char *bs_shopkeep_config_dir_key(bs_config_dir_kind_t kind);
const char *bs_shopkeep_config_dir_label(bs_config_dir_kind_t kind);

#ifdef __cplusplus
}
#endif
#endif /* BS_SHOPKEEP_CONFIG_H */
