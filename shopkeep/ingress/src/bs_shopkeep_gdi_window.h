/*
 * Blacksmith/shopkeep/ingress/src/bs_shopkeep_gdi_window.h
 * Private sealed pure-C11 host encapsulating the mapping between Forge "gdi.v1"
 * surfaces and native macOS bs_surface_window_t desktop windows.
 *
 * ZERO Metal, Objective-C, AppKit, Win32, Vulkan, Direct3D, or Wine headers;
 * ZERO static inline functions; ZERO raw bs_surface_window_t* leaks.
 */
#ifndef BS_SHOPKEEP_GDI_WINDOW_H
#define BS_SHOPKEEP_GDI_WINDOW_H

#include "bs_forge.h"
#include "bs_abi_patron_services.h"
#include "bs_shopkeep_ingress.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bs_gdi_window_host bs_gdi_window_host_t;

bs_gdi_window_host_t *bs_gdi_window_host_create(bs_forge_t *forge,
                                                p_display_service_v1_t *disp,
                                                p_gdi_service_v1_t *gdi,
                                                uint32_t windowed);
void                  bs_gdi_window_host_destroy(bs_gdi_window_host_t *host);

int bs_gdi_window_host_create_surface(bs_gdi_window_host_t *host, bs_ingress_gdi_create_t *arg);
int bs_gdi_window_host_resize_surface(bs_gdi_window_host_t *host, const bs_ingress_gdi_resize_t *arg);
int bs_gdi_window_host_flush_surface(bs_gdi_window_host_t *host, const bs_ingress_gdi_flush_t *arg);
int bs_gdi_window_host_blit_surface(bs_gdi_window_host_t *host, const bs_ingress_gdi_blit_t *arg);
int bs_gdi_window_host_set_title(bs_gdi_window_host_t *host, const bs_ingress_gdi_title_t *arg);
int bs_gdi_window_host_set_frame(bs_gdi_window_host_t *host, const bs_ingress_gdi_frame_t *arg);
int bs_gdi_window_host_destroy_surface(bs_gdi_window_host_t *host, const bs_ingress_gdi_destroy_t *arg);
int bs_gdi_window_host_get_info(bs_gdi_window_host_t *host, bs_ingress_gdi_info_t *arg);

/* Claim a Win32 HWND for Vulkan presentation: destroys any existing native macOS
 * GDI window for that HWND and suppresses future native GDI window creation on it. */
void bs_gdi_window_host_claim_vk_hwnd(bs_gdi_window_host_t *host, uint32_t hwnd);

/* Toggle native per-HWND GDI NSWindow creation at runtime (e.g. promoting HEADLESS
 * to GDI_ONLY, or disabling GDI NSWindows when upgrading to FULL mode). Enabling
 * lazily allocates the AppKit app-loop owner; disabling closes active native GDI
 * windows and cancels pending startup without destroying GPU surfaces. */
int bs_gdi_window_host_set_windowed(bs_gdi_window_host_t *host, uint32_t windowed);

#ifdef __cplusplus
}
#endif

#endif /* BS_SHOPKEEP_GDI_WINDOW_H */
