/*
 * Blacksmith/shopkeep/runner/include/bs_shopkeep_hotkeys.h
 * Sealed Pure-C23 Dynamic Nibbler & Profiler HUD Hotkey Config (`hotkeys.conf`).
 *
 * Single source of truth shared by Shopkeep's in-process host (`bs_host_t`),
 * pre-launch runner (`shopkeep/runner/`), and external apps (`BlacksmithApp`)
 * via `blacksmith.bsmith`.
 *
 * Pure C23 contract: depends strictly on `abi/bs_abi_window_types.h` and
 * `<stddef.h>`/`<stdint.h>` — ZERO AppKit, Metal, Forge, or OS headers.
 */
#ifndef BS_SHOPKEEP_HOTKEYS_H
#define BS_SHOPKEEP_HOTKEYS_H

#include "bs_abi_window_types.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_HOTKEYS_OK           0
#define BS_HOTKEYS_ERR_INVALID  (-1)
#define BS_HOTKEYS_ERR_NOENT    (-2)
#define BS_HOTKEYS_ERR_IO       (-3)
#define BS_HOTKEYS_ERR_CONFLICT (-4)

void bs_shopkeep_hotkeys_defaults(bs_window_hotkey_table_t *out);

int  bs_shopkeep_hotkeys_resolve_path(const char *app_data_dir,
                                      char *out_path, size_t cap);
int  bs_shopkeep_hotkeys_default_save_path(const char *app_data_dir,
                                           char *out_path, size_t cap);

int  bs_shopkeep_hotkeys_load_file(const char *conf_path,
                                   bs_window_hotkey_table_t *out);
int  bs_shopkeep_hotkeys_save_file(const char *conf_path,
                                   const bs_window_hotkey_table_t *table);

int  bs_shopkeep_hotkeys_parse_spec(const char *spec,
                                    bs_window_hotkey_bind_t *out);
int  bs_shopkeep_hotkeys_format_spec(const bs_window_hotkey_bind_t *bind,
                                     char *out, size_t cap);
int  bs_shopkeep_hotkeys_format_display(const bs_window_hotkey_bind_t *bind,
                                        char *out, size_t cap);

const char *bs_shopkeep_hotkeys_action_key(uint32_t hotkey_id);
const char *bs_shopkeep_hotkeys_action_label(uint32_t hotkey_id);

void bs_shopkeep_hotkeys_patron_table_init(bs_window_patron_hotkey_table_t *out);
int  bs_shopkeep_hotkeys_load_patron_file(const char *conf_path,
                                          bs_window_patron_hotkey_table_t *out);
void bs_shopkeep_hotkeys_merge_patron_overrides(bs_window_patron_hotkey_table_t *base,
                                                const bs_window_patron_hotkey_table_t *overrides);
int  bs_shopkeep_hotkeys_check_conflicts(const bs_window_hotkey_table_t *core,
                                         const bs_window_patron_hotkey_table_t *patrons);
int  bs_shopkeep_hotkeys_save_all_file(const char *conf_path,
                                       const bs_window_hotkey_table_t *core,
                                       const bs_window_patron_hotkey_table_t *patrons);

#ifdef __cplusplus
}
#endif

#endif /* BS_SHOPKEEP_HOTKEYS_H */
