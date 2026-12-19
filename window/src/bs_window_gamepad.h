/*
 * Blacksmith/window/src/bs_window_gamepad.h
 * Sealed Pure-C23 opaque hardware GameController (GCController) & CoreHaptics
 * gamepad engine internal to libbs_window.a.
 *
 * ZERO ObjC, GameController, CoreHaptics, Metal, Forge, or Wine types in this header.
 */
#ifndef BS_WINDOW_GAMEPAD_H
#define BS_WINDOW_GAMEPAD_H

#include "bs_window.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bs_gamepad bs_gamepad_t;

typedef struct bs_gamepad_deps {
    bs_gamepad_event_cb_t on_event;
    void                 *ctx;
} bs_gamepad_deps_t;

bs_gamepad_t *bs_gamepad_create(const bs_gamepad_deps_t *deps);
void          bs_gamepad_destroy(bs_gamepad_t *gp);
int           bs_gamepad_get_state(const bs_gamepad_t *gp, uint32_t player_index,
                                   bs_gamepad_state_t *out_state);
int           bs_gamepad_set_rumble(bs_gamepad_t *gp, uint32_t player_index,
                                    float low_freq, float high_freq, uint32_t duration_ms);

#ifdef __cplusplus
}
#endif

#endif /* BS_WINDOW_GAMEPAD_H */
