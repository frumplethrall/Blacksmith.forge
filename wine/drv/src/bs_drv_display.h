/*
 * Blacksmith/wine/drv/src/bs_drv_display.h
 * Display mode reporting (<MTLF_REGION>.display) and sealed in-process hardware
 * cursor export (BS_INGRESS_OP_DISP_SET_CURSOR) for wineblacksmith.so.
 */
#ifndef BS_DRV_DISPLAY_H
#define BS_DRV_DISPLAY_H

#include "ntstatus.h"
#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "ntgdi.h"
#include "ntuser.h"
#include "wine/gdi_driver.h"

UINT bs_drv_update_display_devices(const struct gdi_device_manager *device_manager, void *param);
LONG bs_drv_change_display_settings(LPDEVMODEW displays, LPCWSTR primary_name,
                                    HWND hwnd, DWORD flags, LPVOID lparam);
void bs_drv_set_cursor(HWND hwnd, HCURSOR handle);
BOOL bs_drv_clip_cursor(const RECT *clip, BOOL reset);
void bs_drv_sync_cursor_info(void);

#endif /* BS_DRV_DISPLAY_H */
