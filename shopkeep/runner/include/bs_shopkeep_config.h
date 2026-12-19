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

int         bs_shopkeep_config_anchor_dir(char *out_dir, size_t cap);
int         bs_shopkeep_config_default_file(char *out_path, size_t cap);
int         bs_shopkeep_config_resolve(const bs_config_paths_t *overrides_or_null,
                                       bs_config_paths_t *out);
int         bs_shopkeep_config_load_file(const char *conf_path, bs_config_paths_t *out);
int         bs_shopkeep_config_save_file(const char *conf_path_or_null,
                                         const bs_config_paths_t *paths);
int         bs_shopkeep_config_ensure_dirs(const bs_config_paths_t *paths);
int         bs_shopkeep_config_format_display(const bs_config_paths_t *paths, const char *abs_path,
                                              char *out, size_t cap);
int         bs_shopkeep_config_redact_text(const bs_config_paths_t *paths, const char *text,
                                           char *out, size_t cap);
const char *bs_shopkeep_config_get_dir(const bs_config_paths_t *paths, bs_config_dir_kind_t kind);
const char *bs_shopkeep_config_dir_key(bs_config_dir_kind_t kind);
const char *bs_shopkeep_config_dir_label(bs_config_dir_kind_t kind);

#ifdef __cplusplus
}
#endif
#endif /* BS_SHOPKEEP_CONFIG_H */
