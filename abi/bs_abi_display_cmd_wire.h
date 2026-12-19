/*
 * Blacksmith/abi/bs_abi_display_cmd_wire.h
 * Pure-C23 wire command protocol shared across Wine, Display Patron & Shopkeep (abi/, Rev 25).
 *
 * ZERO functions, ZERO state, ZERO Metal/OS/AppKit/Win32/Vulkan/Forge headers.
 * Includes ONLY C standard headers (<stdint.h>).
 */
#ifndef BS_ABI_DISPLAY_CMD_WIRE_H
#define BS_ABI_DISPLAY_CMD_WIRE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_DISPLAY_SDL_REL_UNKNOWN  0xFFFFFFFFu

/* Surface environment facts passed across ingress/display on_surface() */
#define BS_DISPLAY_FACT_WINEMAC     0x1u
#define BS_DISPLAY_FACT_SDL         0x2u
#define BS_DISPLAY_FACT_HEADLESS    0x4u
#define BS_DISPLAY_FACT_GDI         0x8u

/* Key-state bits for BS_DISPLAY_OP_POST_KEY (cmd.y) */
#define BS_DISPLAY_KEYSTATE_DOWN       0x1u
#define BS_DISPLAY_KEYSTATE_UP         0x2u
#define BS_DISPLAY_KEYSTATE_GENERIC_UP 0x4u

enum bs_display_op {
    BS_DISPLAY_OP_ATTACH         = 1u,
    BS_DISPLAY_OP_SEND_KEY       = 2u,
    BS_DISPLAY_OP_POST_KEY       = 3u,
    BS_DISPLAY_OP_SEND_MOUSE     = 4u,
    BS_DISPLAY_OP_CURSOR_TO      = 5u,
    BS_DISPLAY_OP_POST_INPUT     = 6u,
    BS_DISPLAY_OP_POST_INPUT_RAW = 7u,
    BS_DISPLAY_OP_POST_WHEEL     = 8u,
    BS_DISPLAY_OP_POST_TOP       = 9u,
    BS_DISPLAY_OP_SET_FOREGROUND = 10u,
    BS_DISPLAY_OP_SET_FOCUS      = 11u,
    BS_DISPLAY_OP_GHOST          = 12u,
    BS_DISPLAY_OP_SEND_RAW_MOUSE = 13u, /* x=raw_dx, y=raw_dy (unaccelerated hardware counts) */
};

typedef struct bs_display_cmd {
    uint32_t op; /* BS_DISPLAY_OP_* */
    uint32_t a;
    uint32_t b;
    uint32_t c;
    int32_t  x;
    int32_t  y;
} bs_display_cmd_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_ABI_DISPLAY_CMD_WIRE_H */
