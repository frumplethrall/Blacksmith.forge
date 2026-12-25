/*
 * Blacksmith/core/include/bs_core.h
 * Sealed Pure-C23 Metal 4 Core Lifecycle & Lane Accessor Header (bs_core).
 *
 * ZERO Metal, Objective-C, AppKit, Forge, Vulkan, Direct3D, Wine, or legacy
 * HAL/slot headers. Boots the six sealed Metal 4 Core lanes (core_sync,
 * core_resource, core_shader, core_command, core_polish, core_display) and
 * exposes opaque lane handles to Shopkeep / Forge boot wiring.
 */
#ifndef BS_CORE_H
#define BS_CORE_H

#include "bs_core_abi.h"
#include "bs_abi_handles.h"
#include "bs_abi_temper.h"
#include "bs_nibbler.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bs_core bs_core_t;

typedef void (*bs_core_fault_cb_t)(void *user_ctx, uint32_t fault_code);
typedef void (*bs_core_done_cb_t)(void *user_ctx, uint64_t frame_n);
typedef void (*bs_core_present_cb_t)(void *user_ctx, uint64_t flip_count);
typedef void (*bs_core_present_surface_cb_t)(void *user_ctx, void *iosurface_ref,
                                             uint32_t w, uint32_t h, uint32_t is_edr);
typedef int  (*bs_core_overlay_needs_present_cb_t)(void *user_ctx);
typedef void (*bs_core_overlay_set_visible_cb_t)(void *user_ctx, uint32_t visible);

typedef struct bs_core_create_info {
    void                              *metal_layer;              /* Optional CAMetalLayer* (NULL for headless or IOSurface scanout) */
    uint32_t                           disable_vsync;            /* 1 = async mailbox uncapped render (display-synced scanout) */
    const uint8_t                     *uma_pool_base;            /* Optional 16 KiB-aligned shared UMA pool for zero-copy blits */
    uint32_t                           uma_pool_bytes;
    bs_core_done_cb_t                  done_cb;                  /* Optional GPU completion callback */
    void                              *done_ctx;
    bs_core_fault_cb_t                 fault_cb;                 /* Optional GPU fault callback */
    void                              *fault_ctx;
    const char                        *pso_cache_path;           /* Optional path override copied at create (NULL = env BS_CORE_PSO_CACHE_PATH) */
    bs_core_present_cb_t               present_cb;               /* Optional swapchain flip/copy callback (DI hook for window activation) */
    void                              *present_ctx;
    bs_core_present_surface_cb_t       present_surface_cb;       /* Optional zero-copy IOSurface game scanout */
    void                              *present_surface_ctx;
    void                              *overlay_metal_layer;      /* Optional transparent CAMetalLayer* for paced <=60 Hz external overlay */
    bs_core_overlay_needs_present_cb_t overlay_needs_present_cb; /* Optional overlay activity probe (NULL = always active while layer set) */
    void                              *overlay_needs_present_ctx;
    uint32_t                           overlay_max_hz;           /* Overlay pacing cap in Hz (0 = default 60 Hz) */
    bs_core_overlay_set_visible_cb_t   overlay_set_visible_cb;   /* Optional demand-gated hide/unhide callback for overlay_metal_layer */
    void                              *overlay_set_visible_ctx;
    uint32_t                           max_present_hz;           /* Optional scanout cadence cap in Hz (0 = uncapped/coalesced) */
    bs_nibbler_event_cb_t              contract_cb;              /* Optional off-hot-path BS_NIBBLER contract-violation callback (DIP) */
    void                              *contract_ctx;
    uint32_t                           nibbler_mode;             /* 0 = auto (OFF unless BS_NIBBLER_DIR/BS_CAPTURE_DIR/contract_cb); or BS_NIBBLER_PROFILE/CAPTURE */
    bs_nibbler_t                      *nibbler;                  /* Optional shared BS_NIBBLER Engine injected via DI (non-owning; self-owned if NULL) */
    uint32_t                           pso_cache_epoch;          /* Optional caller compiler/ABI cache epoch (0 = no sidecar check) */
} bs_core_create_info_t;

typedef struct bs_core_display_attach {
    void                              *metal_layer;
    uint32_t                           disable_vsync;
    bs_core_present_surface_cb_t       present_surface_cb;
    void                              *present_surface_ctx;
    void                              *overlay_metal_layer;
    bs_core_overlay_needs_present_cb_t overlay_needs_present_cb;
    void                              *overlay_needs_present_ctx;
    uint32_t                           overlay_max_hz;
    bs_core_overlay_set_visible_cb_t   overlay_set_visible_cb;
    void                              *overlay_set_visible_ctx;
    uint32_t                           max_present_hz;
} bs_core_display_attach_t;

/* Core lifecycle, capabilities, telemetry & Nibbler control */
bs_core_t    *bs_core_create(const bs_core_create_info_t *info);
void          bs_core_destroy(bs_core_t *core);
int           bs_core_attach_display(bs_core_t *core, const bs_core_display_attach_t *info);
int           bs_core_detach_display(bs_core_t *core);
int           bs_core_query_layer_extent(bs_core_t *core, uint32_t *out_w, uint32_t *out_h);
void          bs_core_get_caps(const bs_core_t *core, bs_core_caps_t *out_caps);
int           bs_core_apply_temper_fence(bs_core_t *core, const bs_temper_profile_t *profile);
void          bs_core_get_stats(const bs_core_t *core, bs_core_stats_t *out_stats);
void          bs_core_request_stop(bs_core_t *core);
void          bs_core_flush_contracts(bs_core_t *core);
void          bs_core_set_nibbler_mode(bs_core_t *core, uint32_t mode);
uint32_t      bs_core_get_nibbler_mode(const bs_core_t *core);
bs_nibbler_t *bs_core_get_nibbler(bs_core_t *core);

/* Opaque Core Lane 1-6 handle accessors for Shopkeep / Forge boot wiring */
struct bs_core_sync;
struct bs_core_res;
struct bs_core_shader;
struct bs_core_cmd;
struct bs_core_polish;
struct bs_core_display;

struct bs_core_sync    *bs_core_get_sync_lane(bs_core_t *core);
struct bs_core_res     *bs_core_get_res_lane(bs_core_t *core);
struct bs_core_shader  *bs_core_get_shader_lane(bs_core_t *core);
struct bs_core_cmd     *bs_core_get_cmd_lane(bs_core_t *core);
struct bs_core_polish  *bs_core_get_polish_lane(bs_core_t *core);
struct bs_core_display *bs_core_get_display_lane(bs_core_t *core);

#ifdef __cplusplus
}
#endif

#endif /* BS_CORE_H */
