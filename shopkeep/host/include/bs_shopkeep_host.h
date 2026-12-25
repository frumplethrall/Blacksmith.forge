/*
 * Blacksmith/shopkeep/host/include/bs_shopkeep_host.h
 * Sealed Pure-C23 Wine/Vulkan-Free Blacksmith Forge Composition Root Public ABI.
 *
 * Boots and owns the core native macOS runtime stack:
 *   - Optional Thread-0 AppKit NSWindow + CAMetalLayer + Overlay compositor (bs_window)
 *   - Standalone Metal 4 HAL + bs_mem unified memory manager (bs_core)
 *   - Profiler HUD overlay controller (parameterized renderer/upscaler tags)
 *   - Forge Tier-1 Patron host + typed Option A doorways + capability registry
 *   - Tell-Don't-Ask host window service ("host.window.v1")
 *
 * ZERO Wine, FEX, Vulkan, GDI, Win32, Metal, Objective-C, or AppKit headers.
 * ZERO static inline functions; ZERO mutable globals.
 */
#ifndef BS_SHOPKEEP_HOST_H
#define BS_SHOPKEEP_HOST_H

#include "bs_abi_config.h"
#include "bs_abi_selftest.h"
#include "bs_abi_temper.h"
#include "bs_abi_version.h"
#include "bs_core.h"
#include "bs_bellows_mem_ops.h"
#include "bs_forge.h"
#include "bs_forge_window_contract.h"
#include "bs_window.h"
#include "bs_window_overlay.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_HOST_ABI_VERSION          1u
#define BS_HOST_SERVICE_WINDOW_V1    BS_FORGE_SERVICE_WINDOW_V1
#define BS_HOST_WINDOW_ABI_V1        BS_FORGE_WINDOW_CONTRACT_ABI_V1
#define BS_HOST_SERVICE_FRAME_V1     "forge.frame.v1"
#define BS_HOST_FRAME_ABI_V1         1u
#define BS_HOST_PLUGIN_EXPORT_SYMBOL "bs_forge_plugin_get_abi_v1"

typedef const bs_forge_services_contract_v1_t *(*bs_forge_plugin_entry_fn_t)(void);

enum bs_host_window_mode {
    BS_HOST_WINDOW_HEADLESS         = 0u,
    BS_HOST_WINDOW_FULL             = 1u,
    BS_HOST_WINDOW_EXTERNAL_PRESENT = 2u, /* Window created; standalone presenter plugin owns scanout */
};

typedef struct bs_host bs_host_t;
struct bs_anvil;
struct bs_core_cmd;
struct bs_forge_frame_contract_v1;

/* Shopkeep-published Anvil + Core Command + direct forge_frame doorway ("forge.frame.v1"). */
typedef struct bs_host_frame_service_v1 {
    uint32_t                                 size;
    uint32_t                                 abi_version; /* BS_HOST_FRAME_ABI_V1 */
    struct bs_anvil                         *anvil;
    struct bs_core_cmd                      *cmd;
    const struct bs_forge_frame_contract_v1 *vt;
} bs_host_frame_service_v1_t;

/* Optional observer fired inside bs_host's fenced callback envelope immediately
 * after bs_forge_dispatch_event() returns (dispatch_rc may be BS_FORGE_CONSUMED). */
typedef void (*bs_host_post_event_cb_t)(void *user_ctx, uint32_t event_kind,
                                        const void *body, uint32_t len, int dispatch_rc);
typedef void (*bs_host_hotkey_cb_t)(void *user_ctx, uint32_t hotkey_id);

typedef struct bs_host_create_info {
    uint32_t                size;
    uint32_t                abi_version;    /* 0 or BS_HOST_ABI_VERSION */
    uint32_t                width;          /* 0 -> default 1920 */
    uint32_t                height;         /* 0 -> default 1080 */
    uint32_t                window_mode;    /* enum bs_host_window_mode */
    uint32_t                start_fullscreen;
    uint32_t                disable_vsync;
    uint32_t                enable_profile;
    uint32_t                async_workers;  /* 0 -> auto P-core topology */
    uint32_t                uma_pool_bytes; /* Optional bs_mem UMA pool bytes (0 = none) */
    uint32_t                enable_steam_overlay_isolation; /* 1 = honor BLACKSMITH_ISOLATE_OVERLAY */
    uint32_t                target_display;                 /* 0 = main display; 1..N = 1-based NSScreen index */
    const char             *window_title;
    const char             *renderer_tag;   /* HUD active Patron/renderer tag (NULL -> active Patron or Core) */
    const char             *display_state_path;
    const char             *pso_cache_path;
    uint32_t                pso_cache_epoch; /* Optional caller ABI/compiler cache epoch forwarded to bs_core */
    bs_host_post_event_cb_t on_post_event;  /* Optional post-dispatch event hook */
    bs_host_hotkey_cb_t     on_hotkey;      /* Optional additional hotkey observer */
    void                   *event_user_ctx;
    const char             *patrons_dir;       /* Optional Patrons/ folder auto-scanned at boot */
    const char             *casts_dir;         /* Optional Casts/ folder auto-scanned at boot */
    const char             *patrons_conf_path; /* Optional patrons.conf authority file (else BLACKSMITH_PATRONS_CONF) */
    void                   *external_uma_pool; /* Optional 16 KiB-aligned caller-owned UMA pool (not freed by host) */
    const char             *temper_override;   /* Optional dev Temper override preset ID or .temper path (else BLACKSMITH_TEMPER) */
    const char             *win_gpu_override;  /* Optional Windows GPU preset ("rtx_5060"|"rtx_5070"|"rtx_5080", else config/auto) */
} bs_host_create_info_t;

/* ABI-identical alias for bs_forge_window_contract.h ("host.window.v1").
 * Patrons include bs_forge_window_contract.h directly (never bs_shopkeep_host.h). */
typedef bs_forge_window_service_v1_t bs_host_window_service_v1_t;

void       bs_host_get_version(bs_version_info_t *out);
bs_host_t *bs_host_create(const bs_host_create_info_t *info);
void       bs_host_fence_callbacks(bs_host_t *host, uint32_t timeout_ms);
void       bs_host_destroy(bs_host_t *host);
void       bs_host_shutdown_non_appkit(bs_host_t *host);

/* Native Recomp frame callback invoked by bs_host_run(). Return 0 to continue,
 * >0 to request a clean exit, or <0 to abort with an error code. */
typedef int (*bs_host_tick_fn_t)(bs_host_t *host, void *user_ctx,
                                 uint64_t frame_idx, double dt_sec);

typedef struct bs_host_run_desc {
    bs_host_tick_fn_t tick_fn;
    void             *user_ctx;
    uint64_t          max_frames; /* 0 = run until quit or tick_fn returns non-zero */
} bs_host_run_desc_t;

int      bs_host_register_contract(bs_host_t *host, const bs_forge_services_contract_v1_t *abi);
int      bs_host_load_plugin(bs_host_t *host, const char *dylib_path, uint32_t *out_subsys_id);
int      bs_host_load_patrons_dir(bs_host_t *host, const char *dir_path, uint32_t *out_loaded);
int      bs_host_load_casts_dir(bs_host_t *host, const char *dir_path, uint32_t *out_loaded);
int      bs_host_load_authority_file(bs_host_t *host, const char *conf_path);
int      bs_host_set_patron_authority(bs_host_t *host,
                                      const char *const *ordered_patrons, uint32_t count);
int      bs_host_is_patron_disabled(const bs_host_t *host, const char *patron_name);
int      bs_host_set_hotkeys(bs_host_t *host, const bs_window_hotkey_table_t *table);
int      bs_host_load_hotkeys_file(bs_host_t *host, const char *conf_path);
void     bs_host_set_window_title(bs_host_t *host, const char *game_title);
void     bs_host_set_active_patron(bs_host_t *host, const char *patron_name,
                                   const char *patron_version);
void    *bs_host_lookup_service(bs_host_t *host, const char *service_name);
int      bs_host_resolve_capability(bs_host_t *host, uint32_t domain, const char *cap_name,
                                    bs_cap_info_v1_t *out_info);
uint32_t bs_host_list_capabilities(bs_host_t *host, uint32_t domain, const char *cap_name_or_null,
                                   bs_cap_info_v1_t *out_items, uint32_t max_items);
int   bs_host_run(bs_host_t *host, const bs_host_run_desc_t *desc);
void  bs_host_request_quit(bs_host_t *host);

bs_forge_t                   *bs_host_get_forge(bs_host_t *host);
bs_core_t                    *bs_host_get_core(bs_host_t *host);
bs_nibbler_t                 *bs_host_get_nibbler(bs_host_t *host);
struct bs_anvil              *bs_host_get_anvil(bs_host_t *host);
const bs_display_metrics_t   *bs_host_get_display_metrics(const bs_host_t *host);
const bs_temper_profile_t    *bs_host_get_temper_profile(const bs_host_t *host);
const bs_config_paths_t      *bs_host_get_config_paths(const bs_host_t *host);
void                         *bs_host_get_uma_pool(const bs_host_t *host, uint32_t *out_bytes);
int                           bs_host_ensure_uma_pool(bs_host_t *host, uint32_t byte_len);
int                           bs_host_set_external_uma_pool(bs_host_t *host, void *base, uint32_t byte_len);
int                           bs_host_enable_window(bs_host_t *host, const bs_host_create_info_t *info);
int                           bs_host_attach_external_layer(bs_host_t *host, void *metal_layer,
                                                            uint32_t disable_vsync);
int                           bs_host_query_layer_extent(bs_host_t *host, uint32_t *out_w,
                                                         uint32_t *out_h);

int  bs_host_inject_input(bs_host_t *host, const bs_input_event_t *ev);
int  bs_host_inject_gamepad(bs_host_t *host, const bs_gamepad_event_t *ev);
void bs_host_ensure_app_loop(bs_host_t *host);

/* ABI + size-checked lookup helpers via svc->lookup_service(). */
const bs_host_window_service_v1_t *bs_host_lookup_window_v1(const bs_forge_services_v1_t *svc);
const bs_host_frame_service_v1_t  *bs_host_lookup_frame_v1(const bs_forge_services_v1_t *svc);

/* Live windowed or headless sequential Patron Graphics Output Self-Test ("selftest.gfx.*"). */
int bs_host_run_gfx_showcase(const bs_selftest_showcase_cfg_t *cfg, bs_selftest_showcase_report_t *out);
int bs_host_run_gfx_showcase_on_host(bs_host_t *host, const bs_selftest_showcase_cfg_t *cfg,
                                     bs_selftest_showcase_report_t *out);

#ifdef __cplusplus
}
#endif

#endif /* BS_SHOPKEEP_HOST_H */
