/*
 * Blacksmith/shopkeep/host/src/bs_shopkeep_host_hud.h
 * Private telemetry collector and Profiler HUD overlay controller owned by bs_host_t.
 * Pure C23, 100% bs_mem, zero timers/polling, parameterized renderer/upscaler tags.
 */
#ifndef BS_SHOPKEEP_HOST_HUD_H
#define BS_SHOPKEEP_HOST_HUD_H

#include "bs_core.h"
#include "bs_abi_temper.h"
#include "bs_bellows_mem_ops.h"
#include "bs_nibbler.h"
#include "bs_window.h"

#include <stdint.h>

typedef struct bs_host_hud bs_host_hud_t;

bs_host_hud_t *bs_host_hud_create(bs_mem_t *host_mem, bs_window_t *win,
                                  bs_core_t *core, bs_nibbler_t *nibbler,
                                  const bs_temper_profile_t *temper,
                                  int start_visible,
                                  const char *initial_pos_str,
                                  const char *initial_renderer_tag);
void           bs_host_hud_stop_async(bs_host_hud_t *hud);
void           bs_host_hud_destroy(bs_host_hud_t *hud);
void           bs_host_hud_destroy_non_appkit(bs_host_hud_t *hud);
void           bs_host_hud_set_tags(bs_host_hud_t *hud,
                                    const char *renderer_tag,
                                    const char *upscaler_tag);
void           bs_host_hud_apply_temper(bs_host_hud_t *hud,
                                        const bs_temper_profile_t *profile);

/* Called on game present (throttled to ~5 Hz via monotonic clock, 0 ns overhead when hidden). */
void           bs_host_hud_on_present(bs_host_hud_t *hud);

/* Handles Ctrl+Cmd+H (PROFILE/OFF), Ctrl+Cmd+L (CAPTURE/OFF), Ctrl+Cmd+Shift+H (reset),
 * and Ctrl+Cmd+P (move HUD only when ON). */
void           bs_host_hud_on_hotkey(bs_host_hud_t *hud, uint32_t hotkey_id);

#endif /* BS_SHOPKEEP_HOST_HUD_H */
