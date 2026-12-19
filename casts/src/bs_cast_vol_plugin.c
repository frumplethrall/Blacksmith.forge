/*
 * Blacksmith/casts/src/bs_cast_vol_plugin.c
 * Standalone drag-and-drop Cast bundle entry (build/casts/vol.bsmith).
 *
 * Pure C23 — ZERO Core, Metal, ObjC, OS, or bs_forge_* function calls.
 * Publishes BS_CAP_DOMAIN_CAST / "cast.vol" ("cast.vol.builtin.1.0" v1.0.0)
 * through Forge's unified capability registry desk handed at init().
 */
#include "bs_cast_vol.h"
#include "bs_forge_services_contract.h"

#include <string.h>

static const bs_cast_vol_service_v1_t kCastVolService = {
    (uint32_t)sizeof(bs_cast_vol_service_v1_t),
    BS_CAST_VOL_ABI_V1,
    bs_cast_vol_is_block_texel_alias,
    bs_cast_vol_create,
    bs_cast_vol_destroy,
    bs_cast_vol_has_volumes,
    bs_cast_vol_is_scratch_ready,
    bs_cast_vol_get_shadow_info,
    bs_cast_vol_get_stats,
    bs_cast_vol_build_shadow_tex_desc,
    bs_cast_vol_register,
    bs_cast_vol_find_by_parent,
    bs_cast_vol_unregister_parent,
    bs_cast_vol_mark_shadow_written,
    bs_cast_vol_mark_parent_written,
    bs_cast_vol_sync_to_parent_all,
    bs_cast_vol_sync_to_shadow_all,
    bs_cast_vol_sync_for_compute,
    bs_cast_vol_find_by_parent_mip,
};

static int cast_vol_plugin_init(const bs_forge_services_v1_t *svc, void **out_ctx) {
    if (!svc || !out_ctx) return BS_FORGE_ERR_INVALID;
    if (svc->size >= (uint32_t)sizeof(bs_forge_services_v1_t) && svc->register_capability) {
        bs_cap_desc_v1_t cap = {
            (uint32_t)sizeof(bs_cap_desc_v1_t), BS_CAP_DOMAIN_CAST,
            BS_CAST_VOL_CAP_NAME, "cast.vol.builtin.1.0", BS_CAP_VERSION(1u, 0u, 0u),
            BS_CAP_PRIO_BUILTIN, BS_CAST_VOL_ABI_V1, 0u, (void *)&kCastVolService
        };
        int rc = svc->register_capability(svc->host_ctx, svc->self_service_id, &cap);
        if (rc != BS_FORGE_OK) return rc;
    }
    *out_ctx = (void *)&kCastVolService;
    return BS_FORGE_OK;
}

static void cast_vol_plugin_shutdown(void *ctx) {
    (void)ctx;
}

static void *cast_vol_plugin_query_service(void *ctx, const char *service_name) {
    if (!ctx || !service_name) return NULL;
    return (strcmp(service_name, BS_CAST_VOL_SERVICE_NAME) == 0) ? ctx : NULL;
}

const bs_forge_services_contract_v1_t *bs_cast_vol_get_contract_v1(void) {
    static const bs_forge_services_contract_v1_t kAbi = {
        (uint32_t)sizeof(bs_forge_services_contract_v1_t),
        BS_FORGE_ABI_VERSION,
        0u,
        BS_CAST_VOL_SERVICE_NAME,
        cast_vol_plugin_init,
        cast_vol_plugin_shutdown,
        NULL,
        NULL,
        cast_vol_plugin_query_service,
        BS_FORGE_PRIO_NORMAL,
        0u,
        "Blacksmith Volumetric Cast",
    };
    return &kAbi;
}
