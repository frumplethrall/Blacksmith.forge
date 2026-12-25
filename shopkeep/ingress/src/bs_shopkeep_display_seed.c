/*
 * Blacksmith/shopkeep/ingress/src/bs_shopkeep_display_seed.c
 * Tiny one-shot Shopkeep launcher helper for Steam / NotProton:
 * Publishes <prefix>.display (exact live macOS monitor modes) BEFORE Wine boots
 * so wineblacksmith.drv sees real display capabilities during early Win32 startup.
 */
#include "bs_window.h"
#include "bs_bellows_mem_ops.h"

#include <stdio.h>

int main(int argc, char **argv) {
    if (argc < 2 || !argv[1][0]) return 1;
    char disp_path[528];
    int n = snprintf(disp_path, sizeof(disp_path), "%s.display", argv[1]);
    if (n < 0 || (size_t)n >= sizeof(disp_path)) return 1;

    uint32_t w = 1920u, h = 1080u, hz = 60u;
    bs_window_query_main_display(&w, &h, &hz);

    bs_display_metrics_t m;
    (void)bs_mem_zero(NULL, &m, sizeof(m));
    m.display_w      = w;
    m.display_h      = h;
    m.refresh_hz     = hz;
    m.window_w       = w;
    m.window_h       = h;
    m.max_surface_w  = 16384u;
    m.max_surface_h  = 16384u;
    m.vsync_disabled = 1u;
    bs_window_publish_display_state_to_path(disp_path, &m);
    return 0;
}
