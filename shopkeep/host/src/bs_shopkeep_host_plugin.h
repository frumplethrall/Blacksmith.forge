/*
 * Blacksmith/shopkeep/host/src/bs_shopkeep_host_plugin.h
 * Private opaque dynamic .dylib Tier-1 subsystem plugin registry owned by bs_host_t.
 * Strictly reverse-DAG dlclose AFTER bs_forge_destroy + bs_core_destroy + bs_window_destroy.
 */
#ifndef BS_SHOPKEEP_HOST_PLUGIN_H
#define BS_SHOPKEEP_HOST_PLUGIN_H

#include "bs_forge.h"
#include "bs_bellows_mem_ops.h"
#include "bs_shopkeep_host_policy.h"
#include "bs_shopkeep_patron_manifest.h"

#include <stdint.h>

typedef struct bs_host_plugins bs_host_plugins_t;
typedef void (*bs_host_plugin_loaded_cb_t)(void *user_ctx,
                                           const bs_patron_manifest_t *manifest,
                                           const bs_patron_hotkey_spec_t *hotkeys);

bs_host_plugins_t *bs_host_plugins_create(bs_mem_t *host_mem,
                                          bs_host_plugin_loaded_cb_t on_loaded,
                                          void *on_loaded_ctx);
int                bs_host_plugins_load(bs_host_plugins_t *p, bs_forge_t *forge,
                                        const char *dylib_path, uint32_t *out_subsys_id);
int                bs_host_plugins_load_dir(bs_host_plugins_t *p, bs_forge_t *forge,
                                            const char *dir_path,
                                            const bs_host_policy_t *policy_or_null,
                                            uint32_t *out_loaded);
void               bs_host_plugins_destroy(bs_host_plugins_t *p);

#endif /* BS_SHOPKEEP_HOST_PLUGIN_H */
