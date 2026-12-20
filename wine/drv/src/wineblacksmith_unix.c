/*
 * Blacksmith/wine/drv/src/wineblacksmith_unix.c
 * Thin Wine 11.23 UnixLib graphics driver entry point (wineblacksmith.so).
 * Registers Blacksmith's display/cursor callbacks and Forge GDI window surface
 * bridge via __wine_set_user_driver().
 */
#include "bs_drv_display.h"
#include "bs_drv_gdi_bridge.h"
#include "bs_drv_input.h"

#include "wine/unixlib.h"

#include <stdio.h>
#include <stdlib.h>

static BOOL bs_drv_unix_process_events(DWORD mask) {
    bs_drv_sync_cursor_info();
    return bs_drv_process_events(mask);
}

static const struct user_driver_funcs g_blacksmith_driver_funcs = {
    .pSetCursor             = bs_drv_set_cursor,
    .pClipCursor            = bs_drv_clip_cursor,
    .pChangeDisplaySettings = bs_drv_change_display_settings,
    .pUpdateDisplayDevices  = bs_drv_update_display_devices,
    .pDestroyWindow         = bs_drv_destroy_window,
    .pProcessEvents        = bs_drv_unix_process_events,
    .pSetWindowText        = bs_drv_set_window_text,
    .pCreateWindowSurface  = bs_drv_create_window_surface,
    .pWindowPosChanged     = bs_drv_window_pos_changed,
};

static NTSTATUS unix_init(void *args) {
    (void)args;
    __wine_set_user_driver(&g_blacksmith_driver_funcs, WINE_GDI_DRIVER_VERSION);
    bs_drv_input_init_wake();
    bs_drv_gdi_register_hw_input_sink(bs_drv_input_inject_batch);
    bs_drv_gdi_register_cmd_wake_cb(bs_drv_input_on_cmd_wake);
    const char *e = getenv("BS_WINEDRV_LOG");
    if (e && e[0] && e[0] != '0') {
        fprintf(stderr, "wineblacksmith: registered Forge GDI + display user driver v0x%x\n",
                WINE_GDI_DRIVER_VERSION);
    }
    return STATUS_SUCCESS;
}

__attribute__((visibility("default")))
const unixlib_entry_t __wine_unix_call_funcs[] = {
    unix_init,
};

__attribute__((visibility("default")))
const unixlib_entry_t __wine_unix_call_wow64_funcs[] = {
    unix_init,
};
