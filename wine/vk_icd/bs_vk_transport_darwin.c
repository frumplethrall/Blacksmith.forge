/*
 * Blacksmith/wine/vk_icd/bs_vk_transport_darwin.c
 * Direct native macOS transport backend for bs_vk_ingress_client.
 * Calls bs_ingress_rt_create / bs_ingress_dispatch / bs_ingress_rt_destroy directly
 * with isolated per-VkInstance runtime ownership and ZERO mutable globals.
 */
#include "bs_vk_ingress_client.h"
#include "bs_shopkeep_ingress.h"
#include "bs_bellows_mem_ops.h"

#include <stddef.h>
#include <string.h>

static void *darwin_transport_open(const bs_vk_client_cfg_t *cfg, uint32_t uma_bytes) {
    if (!cfg) return NULL;
    bs_ingress_create_info_t ci;
    (void)bs_mem_zero(NULL, &ci, sizeof(ci));
    ci.abi_version        = BS_INGRESS_ABI_VERSION;
    ci.windowed           = cfg->windowed ? BS_INGRESS_WINDOW_FULL : BS_INGRESS_WINDOW_HEADLESS;
    ci.width              = cfg->width;
    ci.height             = cfg->height;
    ci.disable_vsync      = cfg->disable_vsync ? 1u : 0u;
    ci.async_workers      = cfg->async_workers;
    ci.enable_profile     = cfg->enable_profile ? 1u : 0u;
    ci.uma_pool_bytes     = uma_bytes;
    ci.window_title       = cfg->window_title;
    ci.display_state_path = cfg->display_state_path;
    ci.pso_cache_path     = cfg->pso_cache_path;
    return (void *)bs_ingress_rt_create(&ci);
}

static int darwin_transport_dispatch(void *ctx, uint32_t op, void *args) {
    if (!ctx) return BS_INGRESS_ERR_INVALID;
    return bs_ingress_dispatch((bs_ingress_rt_t *)ctx, op, args);
}

static void darwin_transport_close(void *ctx) {
    if (!ctx) return;
    bs_ingress_rt_destroy((bs_ingress_rt_t *)ctx);
}

static void darwin_transport_shutdown_for_exit(void *ctx) {
    darwin_transport_close(ctx);
}

static const bs_vk_transport_ops_t k_darwin_transport_ops = {
    darwin_transport_open,
    darwin_transport_dispatch,
    darwin_transport_close,
    darwin_transport_shutdown_for_exit
};

const bs_vk_transport_ops_t *bs_vk_transport_default_ops(void) {
    return &k_darwin_transport_ops;
}
