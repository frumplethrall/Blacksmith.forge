/*
 * Blacksmith/forge/contract/bs_forge_window_contract.h
 * Forge Doorway: Tell-Don't-Ask host window, cursor, HUD, gamepad, and overlay
 * compositor service ("host.window.v1").
 *
 * Published by Shopkeep (bs_host) into Forge at boot and discovered by Patrons
 * and SDK plugins strictly via bs_forge_lookup_window_v1(svc) — never via
 * upward includes of shopkeep/host/include/bs_shopkeep_host.h or raw bs_window_t*.
 *
 * ZERO Metal, Objective-C, Swift, C++, guest-API, or Shopkeep headers.
 * ZERO static inline functions; ZERO mutable globals.
 */
#ifndef BS_FORGE_WINDOW_CONTRACT_H
#define BS_FORGE_WINDOW_CONTRACT_H

#include "bs_abi_display_metrics.h"
#include "bs_abi_window_types.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_FORGE_SERVICE_WINDOW_V1      "host.window.v1"
#define BS_FORGE_WINDOW_CONTRACT_ABI_V1 1u

typedef struct bs_forge_window_service_v1 {
    uint32_t size;
    uint32_t abi_version; /* BS_FORGE_WINDOW_CONTRACT_ABI_V1 */
    void    *ctx;

    int  (*has_window)(const void *ctx);
    void (*get_display_metrics)(const void *ctx, bs_display_metrics_t *out_metrics);
    void (*set_fullscreen)(void *ctx, uint32_t enable);
    void (*set_relative_hint)(void *ctx, int hint);
    void (*set_cursor)(void *ctx, const bs_cursor_snapshot_t *snap);
    void (*set_cursor_clip)(void *ctx, uint32_t mode);
    void (*get_cursor_debug_state)(const void *ctx, bs_cursor_debug_state_t *out_dbg);
    void (*ensure_app_loop)(void *ctx);
    void (*request_quit)(void *ctx);

    /* Parameterize Profiler HUD tags (NULL leaves field unchanged). */
    void (*set_hud_tags)(void *ctx, const char *renderer_tag, const char *upscaler_tag);

    /* Tell-Don't-Ask overlay compositor channels (single owner for patron_overlay & Ingress). */
    bs_overlay_id_t (*overlay_create)(void *ctx, const bs_overlay_desc_t *desc);
    void            (*overlay_destroy)(void *ctx, bs_overlay_id_t id);
    void            (*overlay_set_visible)(void *ctx, bs_overlay_id_t id, uint32_t visible);
    void            (*overlay_set_interactive)(void *ctx, bs_overlay_id_t id, uint32_t interactive);
    void            (*overlay_set_anchor)(void *ctx, bs_overlay_id_t id, uint32_t anchor);
    void            (*overlay_set_custom_rect)(void *ctx, bs_overlay_id_t id,
                                               float x, float y, float w, float h);
    void            (*overlay_set_opacity)(void *ctx, bs_overlay_id_t id, float opacity);
    int             (*overlay_present_iosurface)(void *ctx, bs_overlay_id_t id,
                                                 void *iosurface_ref, uint32_t w, uint32_t h);
    void           *(*overlay_get_metal_layer)(void *ctx, bs_overlay_id_t id);
    int             (*overlay_any_interactive)(const void *ctx);
    void            (*get_picture_rect)(const void *ctx, bs_window_rect_t *out_rect);

    /* Hardware GCController gamepad snapshots & CoreHaptics rumble (0..3). */
    int             (*get_gamepad_state)(const void *ctx, uint32_t player_index,
                                         bs_gamepad_state_t *out_state);
    int             (*set_gamepad_rumble)(void *ctx, uint32_t player_index,
                                          float low_freq, float high_freq, uint32_t duration_ms);

    /* Zero-copy IOSurface game scanout onto host window's coalesced non-Metal CALayer. */
    void            (*present_game_iosurface)(void *ctx, void *iosurface_ref,
                                              uint32_t w, uint32_t h, uint32_t is_edr);

    /* Additive tail pointers (0.4.0.0): update game window title and active graphics Patron
     * ("<patron_name> <patron_version>"), refreshing both the host NSWindow title bar and
     * the Profiler HUD from one owner. Check size >= offsetof(..., set_active_patron) + 8. */
    void            (*set_window_title)(void *ctx, const char *game_title);
    void            (*set_active_patron)(void *ctx, const char *patron_name,
                                         const char *patron_version);
} bs_forge_window_service_v1_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_FORGE_WINDOW_CONTRACT_H */
