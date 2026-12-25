/*
 * Blacksmith/shopkeep/host/src/bs_shopkeep_host_plugin.c
 * Sealed pure-C23 dynamic .dylib Forge subsystem loader.
 * Zero mutable globals; 100% bs_mem_host_* + 4-byte bs_lock_t.
 */
#include "bs_shopkeep_host_plugin.h"
#include "bs_shopkeep_host.h"
#include "bs_shopkeep_patron_manifest.h"
#include "bs_shopkeep_version.h"
#include "bs_bellows_lock.h"
#include "bs_bellows_os.h"

#include <stddef.h>
#include <string.h>

#define BS_HOST_MAX_PLUGINS 64u

struct bs_host_plugins {
    bs_mem_t                  *host_mem;
    bs_lock_t                  lock;
    bs_os_dl_t                *handles[BS_HOST_MAX_PLUGINS];
    uint32_t                   count;
    uint32_t                   in_flight;
    bs_host_plugin_loaded_cb_t on_loaded;
    void                      *on_loaded_ctx;
};

static int host_plugin_check_manifest_abi(const bs_patron_manifest_t *m) {
    if (!m) return BS_FORGE_OK;
    if (m->sdk_abi != 0u && m->sdk_abi != BS_FORGE_ABI_VERSION) {
        return BS_FORGE_ERR_CONFLICT;
    }
    if (m->sdk_min_version[0] != '\0') {
        bs_version_t req;
        if (bs_shopkeep_version_parse(m->sdk_min_version, &req) != BS_VER_COMPAT_OK) {
            return BS_FORGE_ERR_CONFLICT;
        }
        const bs_version_t host_ver = {
            BS_VER_MATURITY, BS_VER_ABI, BS_VER_FEATURE, BS_VER_FIX
        };
        if (bs_shopkeep_version_check_compat(&host_ver, &req) != BS_VER_COMPAT_OK) {
            return BS_FORGE_ERR_CONFLICT;
        }
    }
    return BS_FORGE_OK;
}

bs_host_plugins_t *bs_host_plugins_create(bs_mem_t *host_mem,
                                          bs_host_plugin_loaded_cb_t on_loaded,
                                          void *on_loaded_ctx) {
    bs_host_plugins_t *p = (bs_host_plugins_t *)bs_mem_host_calloc(host_mem, 1u, sizeof(*p));
    if (!p) return NULL;
    p->host_mem      = host_mem;
    p->lock          = (bs_lock_t)BS_LOCK_INIT;
    p->on_loaded     = on_loaded;
    p->on_loaded_ctx = on_loaded_ctx;
    return p;
}

int bs_host_plugins_load(bs_host_plugins_t *p, bs_forge_t *forge,
                         const char *dylib_path, uint32_t *out_subsys_id) {
    if (!p || !forge || !dylib_path || !dylib_path[0]) return BS_FORGE_ERR_INVALID;
    if (out_subsys_id) *out_subsys_id = 0u;

    bs_lock_lock(&p->lock);
    if (p->count + p->in_flight >= BS_HOST_MAX_PLUGINS) {
        bs_lock_unlock(&p->lock);
        return BS_FORGE_ERR_FULL;
    }
    p->in_flight++;
    bs_lock_unlock(&p->lock);

    int rc = BS_FORGE_OK;
    bs_os_dl_t *dl = NULL;
    const char *load_path = dylib_path;
    char resolved_exec[1024];
    bs_patron_manifest_t manifest;
    bs_patron_hotkey_spec_t hk_spec;
    (void)bs_mem_zero(p->host_mem, &hk_spec, sizeof(hk_spec));
    int has_manifest = 0;
    bs_os_stat_t st;
    (void)bs_mem_zero(p->host_mem, &st, sizeof(st));
    if (bs_os_stat(dylib_path, &st) == 0 && st.is_dir) {
        if (bs_shopkeep_patron_inspect(dylib_path, &manifest) != BS_PATRON_MANIFEST_OK) {
            rc = BS_FORGE_ERR_INVALID;
            goto fail_release;
        }
        has_manifest = 1;
        (void)bs_shopkeep_patron_inspect_hotkeys(dylib_path, &hk_spec);
        rc = host_plugin_check_manifest_abi(&manifest);
        if (rc != BS_FORGE_OK) goto fail_release;
        if (bs_shopkeep_patron_resolve_exec(dylib_path, resolved_exec, sizeof(resolved_exec)) !=
            BS_PATRON_MANIFEST_OK) {
            rc = BS_FORGE_ERR_NOENT;
            goto fail_release;
        }
        load_path = resolved_exec;
    }

    dl = bs_os_dl_open(load_path);
    if (!dl) { rc = BS_FORGE_ERR_NOENT; goto fail_release; }

    bs_forge_plugin_entry_fn_t entry =
        (bs_forge_plugin_entry_fn_t)bs_os_dl_sym(dl, BS_HOST_PLUGIN_EXPORT_SYMBOL);
    if (!entry) { rc = BS_FORGE_ERR_INVALID; goto fail_release; }

    const bs_forge_services_contract_v1_t *abi = entry();
    const uint32_t min_size = (uint32_t)offsetof(bs_forge_services_contract_v1_t, event_priority);
    if (!abi || abi->size < min_size ||
        abi->abi_version != BS_FORGE_ABI_VERSION || !abi->init || !abi->shutdown) {
        rc = BS_FORGE_ERR_INVALID;
        goto fail_release;
    }

    uint32_t assigned_id = 0u;
    rc = bs_forge_register_contract_ex(forge, abi, &assigned_id);
    if (rc != BS_FORGE_OK) goto fail_release;

    bs_lock_lock(&p->lock);
    p->in_flight--;
    p->handles[p->count++] = dl;
    bs_host_plugin_loaded_cb_t cb  = p->on_loaded;
    void                      *ctx = p->on_loaded_ctx;
    bs_lock_unlock(&p->lock);
    if (has_manifest && cb) cb(ctx, &manifest, &hk_spec);
    if (out_subsys_id) *out_subsys_id = assigned_id;
    return BS_FORGE_OK;

fail_release:
    if (dl) bs_os_dl_close(dl);
    bs_lock_lock(&p->lock);
    if (p->in_flight > 0u) p->in_flight--;
    bs_lock_unlock(&p->lock);
    return rc;
}

typedef struct host_dir_item {
    uint32_t rank;
    char     full_path[1024];
} host_dir_item_t;

typedef struct host_dir_collect_ctx {
    const bs_host_policy_t *policy;
    host_dir_item_t        *items;
    uint32_t                count;
} host_dir_collect_ctx_t;

static int host_plugins_collect_cb(const bs_patron_manifest_t *manifest,
                                   const char *full_path, void *user_ctx) {
    host_dir_collect_ctx_t *ctx = (host_dir_collect_ctx_t *)user_ctx;
    if (!ctx || !manifest || !full_path) return 1;
    if (ctx->count >= BS_HOST_MAX_PLUGINS) return 1;
    if (ctx->policy && bs_host_policy_is_disabled(ctx->policy, manifest->stem)) return 0;

    size_t plen = strlen(full_path);
    if (plen >= sizeof(ctx->items[0].full_path)) return 0;
    host_dir_item_t *it = &ctx->items[ctx->count++];
    it->rank = ctx->policy ? bs_host_policy_rank(ctx->policy, manifest->stem) : UINT32_MAX;
    (void)bs_mem_copy(NULL, it->full_path, sizeof(it->full_path), full_path, plen);
    it->full_path[plen] = '\0';
    return 0;
}

int bs_host_plugins_load_dir(bs_host_plugins_t *p, bs_forge_t *forge,
                             const char *dir_path,
                             const bs_host_policy_t *policy_or_null,
                             uint32_t *out_loaded) {
    if (out_loaded) *out_loaded = 0u;
    if (!p || !forge || !dir_path || !dir_path[0]) return BS_FORGE_ERR_INVALID;

    host_dir_item_t *items =
        (host_dir_item_t *)bs_mem_host_calloc(p->host_mem, BS_HOST_MAX_PLUGINS, sizeof(*items));
    if (!items) return BS_FORGE_ERR_NOMEM;

    host_dir_collect_ctx_t ctx = { policy_or_null, items, 0u };
    int scanned = bs_shopkeep_patron_scan_dir(dir_path, host_plugins_collect_cb, &ctx);
    if (scanned < 0) {
        bs_mem_host_free(p->host_mem, items);
        return BS_FORGE_ERR_NOENT;
    }

    /* Stable index sort by authority rank ASC (0 struct copies; unranked keep alphabetical order). */
    uint32_t order[BS_HOST_MAX_PLUGINS];
    for (uint32_t i = 0u; i < ctx.count; i++) order[i] = i;
    for (uint32_t i = 1u; i < ctx.count; i++) {
        uint32_t key_idx = order[i];
        uint32_t key_rank = items[key_idx].rank;
        uint32_t j = i;
        while (j > 0u && key_rank < items[order[j - 1u]].rank) {
            order[j] = order[j - 1u];
            j--;
        }
        order[j] = key_idx;
    }

    uint32_t loaded = 0u;
    for (uint32_t i = 0u; i < ctx.count; i++) {
        uint32_t sid = 0u;
        int rc = bs_host_plugins_load(p, forge, items[order[i]].full_path, &sid);
        if (rc == BS_FORGE_OK) loaded++;
        else if (rc == BS_FORGE_ERR_FULL) break;
    }
    bs_mem_host_free(p->host_mem, items);
    if (out_loaded) *out_loaded = loaded;
    return BS_FORGE_OK;
}

void bs_host_plugins_destroy(bs_host_plugins_t *p) {
    if (!p) return;
    /* Called strictly AFTER bs_forge_destroy + bs_core_destroy + bs_window_destroy. */
    for (uint32_t i = p->count; i > 0u; i--) {
        if (p->handles[i - 1u]) {
            bs_os_dl_close(p->handles[i - 1u]);
            p->handles[i - 1u] = NULL;
        }
    }
    p->count = 0u;
    bs_mem_t *hm = p->host_mem;
    bs_mem_host_free(hm, p);
}
