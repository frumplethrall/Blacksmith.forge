/*
 * Blacksmith/wine/drv/src/bs_drv_gdi_bridge.h
 * Sealed Wine-GDI-to-Forge bridge for wineblacksmith.so.
 * Routes Wine 11.23 window_surface + window title/pos hooks to
 * bs_forge_ingress.so exclusively through bs_wine_unixlib_ensure_and_dispatch().
 *
 * ZERO Metal, Objective-C, AppKit, or Forge internal headers.
 */
#ifndef BS_DRV_GDI_BRIDGE_H
#define BS_DRV_GDI_BRIDGE_H

#include "ntstatus.h"
#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "ntgdi.h"
#include "ntuser.h"
#include "wine/gdi_driver.h"

BOOL bs_drv_create_window_surface(HWND hwnd, BOOL layered, const RECT *surface_rect,
                                  struct window_surface **surface);
void bs_drv_set_window_text(HWND hwnd, LPCWSTR text);
void bs_drv_window_pos_changed(HWND hwnd, HWND insert_after, HWND owner_hint, UINT swp_flags,
                               const struct window_rects *rects, struct window_surface *surface);
void bs_drv_destroy_window(HWND hwnd);

/* Internal helpers shared with bs_drv_input.c (hidden visibility in wineblacksmith.so). */
int  bs_drv_gdi_has_active_surfaces(void);
int  bs_drv_gdi_dispatch_ingress(uint32_t op, void *args);
void bs_drv_gdi_register_hw_input_sink(uint32_t (*sink)(const void *cmds, uint32_t count));
void bs_drv_gdi_register_cmd_wake_cb(void (*cb)(void));
int  bs_drv_gdi_has_dedicated_waiter(void);
int  bs_drv_gdi_get_window_origin(HWND hwnd, int32_t *out_x, int32_t *out_y);

#endif /* BS_DRV_GDI_BRIDGE_H */
