/*
 * Blacksmith/window/src/bs_window_overlay_internal.h
 * Internal sealed overlay host owned by bs_window_t.
 * Encapsulates gameSublayer (IOSurface scanout) and BS_WINDOW_MAX_OVERLAYS z-ordered
 * CoreAnimation child layers behind a single table-driven lifecycle.
 *
 * Pure C/CG extern "C" header (zero C++, zero <Metal/Metal.h>, zero mutable globals).
 */
#ifndef BS_WINDOW_OVERLAY_INTERNAL_H
#define BS_WINDOW_OVERLAY_INTERNAL_H

#include "bs_window_overlay.h"
#include <CoreGraphics/CoreGraphics.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bs_window_overlay_host bs_window_overlay_host_t;
typedef void (*bs_overlay_interactive_cb_t)(void *ctx, uint32_t any_interactive);

typedef struct bs_window_overlay_deps {
    void                       *root_layer;       /* CALayer* (borrowed; retained internally) */
    void                       *game_metal_layer; /* CALayer* (borrowed; weakly referenced) */
    bs_overlay_interactive_cb_t on_interactive_changed;
    void                       *cb_ctx;
} bs_window_overlay_deps_t;

bs_window_overlay_host_t *bs_win_ovl_create(const bs_window_overlay_deps_t *deps);
void                      bs_win_ovl_destroy(bs_window_overlay_host_t *host);

void bs_win_ovl_update_layout(bs_window_overlay_host_t *host,
                              CGRect pic_rect,
                              CGSize view_bounds,
                              CGFloat backing_scale);

void bs_win_ovl_present_game_iosurface(bs_window_overlay_host_t *host,
                                       void *iosurface_ref,
                                       uint32_t w,
                                       uint32_t h,
                                       uint32_t is_edr);

int  bs_win_ovl_has_game_iosurface(const bs_window_overlay_host_t *host,
                                   uint32_t *out_w,
                                   uint32_t *out_h);

bs_overlay_id_t bs_win_ovl_slot_create(bs_window_overlay_host_t *host, const bs_overlay_desc_t *desc);
void            bs_win_ovl_slot_destroy(bs_window_overlay_host_t *host, bs_overlay_id_t id);
void           *bs_win_ovl_slot_get_metal_layer(const bs_window_overlay_host_t *host, bs_overlay_id_t id);
int             bs_win_ovl_slot_present_iosurface(bs_window_overlay_host_t *host, bs_overlay_id_t id,
                                                  void *iosurface_ref, uint32_t w, uint32_t h);
int             bs_win_ovl_slot_update_hud(bs_window_overlay_host_t *host, bs_overlay_id_t id,
                                           const bs_window_hud_snapshot_t *snap);
void            bs_win_ovl_slot_set_visible(bs_window_overlay_host_t *host, bs_overlay_id_t id, uint32_t visible);
void            bs_win_ovl_slot_set_anchor(bs_window_overlay_host_t *host, bs_overlay_id_t id, uint32_t anchor);
void            bs_win_ovl_slot_set_custom_rect(bs_window_overlay_host_t *host, bs_overlay_id_t id,
                                                float x, float y, float w, float h);
void            bs_win_ovl_slot_set_opacity(bs_window_overlay_host_t *host, bs_overlay_id_t id, float opacity);
void            bs_win_ovl_slot_set_interactive(bs_window_overlay_host_t *host, bs_overlay_id_t id, uint32_t interactive);
uint32_t        bs_win_ovl_any_interactive(const bs_window_overlay_host_t *host);
void            bs_win_ovl_get_picture_rect(const bs_window_overlay_host_t *host, bs_window_rect_t *out_rect);
bs_overlay_id_t bs_win_ovl_first_metal_id(const bs_window_overlay_host_t *host);
void            bs_win_ovl_clear_interactive_silent(bs_window_overlay_host_t *host);

#ifdef __cplusplus
}
#endif

#endif /* BS_WINDOW_OVERLAY_INTERNAL_H */
