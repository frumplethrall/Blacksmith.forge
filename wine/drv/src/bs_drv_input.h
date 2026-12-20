/*
 * Blacksmith/wine/drv/src/bs_drv_input.h
 * Sealed Wine 11.23 input consumer for wineblacksmith.so.
 * Drains Forge "display.v1" commands (BS_INGRESS_OP_DISP_DRAIN_CMDS) during
 * Wine's pProcessEvents pump and delivers them to the active Win32 HWND.
 *
 * ZERO Metal, Objective-C, AppKit, or Forge internal headers.
 */
#ifndef BS_DRV_INPUT_H
#define BS_DRV_INPUT_H

#include "ntstatus.h"
#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "ntgdi.h"
#include "ntuser.h"
#include "wine/gdi_driver.h"
#include "bs_abi_display_cmd_wire.h"

void     bs_drv_input_init_wake(void);
void     bs_drv_input_shutdown_wake(void);
void     bs_drv_input_ensure_queue_fd(void);
void     bs_drv_input_on_cmd_wake(void);
void     bs_drv_input_apply_cmd(const bs_display_cmd_t *cmd, HWND *active_hwnd);
uint32_t bs_drv_input_inject_batch(const void *cmds_ptr, uint32_t count);
BOOL     bs_drv_process_events(DWORD mask);

#endif /* BS_DRV_INPUT_H */
