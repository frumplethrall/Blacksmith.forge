/*
 * Blacksmith/abi/bs_abi_window_types.h
 * Pure-C23 shared window, input, cursor, gamepad, and overlay POD types.
 *
 * Header-only abi/ facts (zero functions, zero state, zero Metal/AppKit/OS).
 * Shared across window/, Forge ("host.window.v1"), Patrons (display, overlay),
 * and Shopkeep so Patrons never include window/include/.
 */
#ifndef BS_ABI_WINDOW_TYPES_H
#define BS_ABI_WINDOW_TYPES_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum bs_window_status {
    BS_WINDOW_OK          =  0,
    BS_WINDOW_ERR_INVALID = -1,
    BS_WINDOW_ERR_DROPPED = -2,
};

enum bs_window_event_type {
    BS_WINDOW_EVENT_RESIZE = 1u,
    BS_WINDOW_EVENT_CLOSE  = 2u,
    BS_WINDOW_EVENT_FOCUS  = 3u, /* flags: 1 = gained, 0 = lost */
};

enum bs_input_event_type {
    BS_INPUT_EVENT_KEYDOWN        = 1u, /* code=macKeyCode, x=isRepeat, y=utf16Char */
    BS_INPUT_EVENT_KEYUP          = 2u, /* code=macKeyCode */
    BS_INPUT_EVENT_MOUSEMOVE      = 3u, /* code=btnMask, x=clientX, y=clientY */
    BS_INPUT_EVENT_MOUSEDOWN      = 4u, /* code=btn|(mask<<8)|capBit, x=clientX, y=clientY */
    BS_INPUT_EVENT_MOUSEUP        = 5u, /* code=btn|(mask<<8)|capBit, x=clientX, y=clientY */
    BS_INPUT_EVENT_MOUSEDELTA     = 6u, /* code=btnMask|0x80000000, x=dx, y=dy */
    BS_INPUT_EVENT_MOUSEWHEEL     = 7u, /* code=0, x=dx, y=dy*120 */
    BS_INPUT_EVENT_RAW_MOUSEDELTA = 8u, /* code=btnMask|0x80000000, x=raw_dx, y=raw_dy */
};

typedef struct bs_window_event {
    uint32_t event_type; /* BS_WINDOW_EVENT_* */
    uint32_t w;
    uint32_t h;
    uint32_t flags;
} bs_window_event_t;

typedef struct bs_input_event {
    uint32_t event_type; /* BS_INPUT_EVENT_* */
    uint32_t code;
    int32_t  x;
    int32_t  y;
} bs_input_event_t;

#define BS_GAMEPAD_MAX_PLAYERS 4u

enum bs_gamepad_button {
    BS_GAMEPAD_BTN_A          = (1u << 0),  /* South / Cross */
    BS_GAMEPAD_BTN_B          = (1u << 1),  /* East / Circle */
    BS_GAMEPAD_BTN_X          = (1u << 2),  /* West / Square */
    BS_GAMEPAD_BTN_Y          = (1u << 3),  /* North / Triangle */
    BS_GAMEPAD_BTN_DPAD_UP    = (1u << 4),
    BS_GAMEPAD_BTN_DPAD_DOWN  = (1u << 5),
    BS_GAMEPAD_BTN_DPAD_LEFT  = (1u << 6),
    BS_GAMEPAD_BTN_DPAD_RIGHT = (1u << 7),
    BS_GAMEPAD_BTN_L1         = (1u << 8),  /* Left shoulder */
    BS_GAMEPAD_BTN_R1         = (1u << 9),  /* Right shoulder */
    BS_GAMEPAD_BTN_L3         = (1u << 10), /* Left thumbstick click */
    BS_GAMEPAD_BTN_R3         = (1u << 11), /* Right thumbstick click */
    BS_GAMEPAD_BTN_START      = (1u << 12), /* Menu / Options */
    BS_GAMEPAD_BTN_SELECT     = (1u << 13), /* View / Share */
    BS_GAMEPAD_BTN_HOME       = (1u << 14), /* Guide / Home */
};

enum bs_gamepad_event_type {
    BS_GAMEPAD_EVENT_CONNECTED    = 1u,
    BS_GAMEPAD_EVENT_DISCONNECTED = 2u,
    BS_GAMEPAD_EVENT_STATE        = 3u,
};

typedef struct bs_gamepad_state {
    uint32_t player_index; /* 0..BS_GAMEPAD_MAX_PLAYERS-1 */
    uint32_t connected;    /* 1 if physical controller attached */
    uint32_t buttons;      /* Bitmask of enum bs_gamepad_button */
    uint32_t seq;          /* Monotonic change counter */
    int16_t  lx;           /* Left stick X [-32767..32767] */
    int16_t  ly;           /* Left stick Y [-32767..32767] (+Y up) */
    int16_t  rx;           /* Right stick X [-32767..32767] */
    int16_t  ry;           /* Right stick Y [-32767..32767] (+Y up) */
    uint16_t lt;           /* Left trigger [0..65535] */
    uint16_t rt;           /* Right trigger [0..65535] */
    char     name[64];     /* UTF-8 product/vendor display name */
} bs_gamepad_state_t;

typedef struct bs_gamepad_event {
    uint32_t           event_type;   /* enum bs_gamepad_event_type */
    uint32_t           player_index; /* 0..BS_GAMEPAD_MAX_PLAYERS-1 */
    bs_gamepad_state_t state;
} bs_gamepad_event_t;

enum bs_window_hotkey_id {
    BS_WINDOW_HOTKEY_HUD_TOGGLE      = 1u, /* Default: Ctrl+Cmd+H (low-impact Profiler HUD / OFF) */
    BS_WINDOW_HOTKEY_HUD_RESET       = 2u, /* Default: Ctrl+Cmd+Shift+H (reset live perf stats) */
    BS_WINDOW_HOTKEY_HUD_CYCLE_POS   = 3u, /* Default: Ctrl+Cmd+P (move Profiler HUD when ON) */
    BS_WINDOW_HOTKEY_NIBBLER_CAPTURE = 4u, /* Default: Ctrl+Cmd+L (Profiler HUD + full BS_NIBBLER / OFF) */
    BS_WINDOW_HOTKEY_FRAME_CAPTURE   = 5u, /* Default: Ctrl+Cmd+K (one-shot live frame capture -> live_NNN/) */
};

#define BS_WINDOW_HOTKEY_COUNT    5u
#define BS_WINDOW_KEYCODE_UNBOUND 0xFFFFu

enum bs_window_hotkey_mod {
    BS_WINDOW_MOD_NONE  = 0u,
    BS_WINDOW_MOD_CMD   = (1u << 0),
    BS_WINDOW_MOD_CTRL  = (1u << 1),
    BS_WINDOW_MOD_OPT   = (1u << 2),
    BS_WINDOW_MOD_SHIFT = (1u << 3),
};

typedef struct bs_window_hotkey_bind {
    uint16_t keycode;   /* macOS NSEvent virtual keyCode, or BS_WINDOW_KEYCODE_UNBOUND */
    uint16_t modifiers; /* Bitmask of enum bs_window_hotkey_mod */
} bs_window_hotkey_bind_t;

typedef struct bs_window_hotkey_table {
    uint32_t                size; /* sizeof(bs_window_hotkey_table_t) */
    bs_window_hotkey_bind_t bindings[BS_WINDOW_HOTKEY_COUNT]; /* index = hotkey_id - 1 */
} bs_window_hotkey_table_t;

#define BS_PATRON_HOTKEY_STEM_MAX   32u
#define BS_PATRON_HOTKEY_ACTION_MAX 32u
#define BS_PATRON_HOTKEY_LABEL_MAX  64u
#define BS_PATRON_HOTKEY_MAX_PER    16u
#define BS_PATRON_HOTKEY_TABLE_MAX  64u

typedef struct bs_patron_hotkey_event {
    uint32_t size; /* sizeof(bs_patron_hotkey_event_t) */
    char     patron_stem[BS_PATRON_HOTKEY_STEM_MAX];
    char     action_id[BS_PATRON_HOTKEY_ACTION_MAX];
} bs_patron_hotkey_event_t;

typedef struct bs_patron_hotkey_entry {
    char                    patron_stem[BS_PATRON_HOTKEY_STEM_MAX];
    char                    action_id[BS_PATRON_HOTKEY_ACTION_MAX];
    bs_window_hotkey_bind_t bind;
} bs_patron_hotkey_entry_t;

typedef struct bs_window_patron_hotkey_table {
    uint32_t                 size;  /* sizeof(bs_window_patron_hotkey_table_t) */
    uint32_t                 count; /* 0..BS_PATRON_HOTKEY_TABLE_MAX */
    bs_patron_hotkey_entry_t entries[BS_PATRON_HOTKEY_TABLE_MAX];
} bs_window_patron_hotkey_table_t;

#define BS_CURSOR_MAX_DIM 128u

enum bs_cursor_mode {
    BS_CURSOR_MODE_HIDDEN = 0u, /* Cursor hidden (e.g., FPS mouse look) */
    BS_CURSOR_MODE_CUSTOM = 1u, /* Custom straight-RGBA8888 bitmap cursor */
    BS_CURSOR_MODE_SYSTEM = 2u, /* macOS system arrow cursor */
};

enum bs_cursor_clip_mode {
    BS_CURSOR_CLIP_NONE   = 0u, /* No Win32 ClipCursor active */
    BS_CURSOR_CLIP_WINDOW = 1u, /* Win32 ClipCursor active (confined to window) */
    BS_CURSOR_CLIP_LOCK   = 2u, /* Win32 ClipCursor <=2x2 single-point lock */
};

typedef struct bs_cursor_snapshot {
    uint32_t       mode;      /* enum bs_cursor_mode */
    uint32_t       width;     /* 1..BS_CURSOR_MAX_DIM when mode == CUSTOM */
    uint32_t       height;    /* 1..BS_CURSOR_MAX_DIM when mode == CUSTOM */
    uint32_t       hotspot_x;
    uint32_t       hotspot_y;
    const uint8_t *rgba;      /* Straight RGBA8888 (width * height * 4 bytes) when mode == CUSTOM */
} bs_cursor_snapshot_t;

typedef struct bs_cursor_debug_state {
    uint32_t effective_mode;        /* Post-invariant active enum bs_cursor_mode */
    uint32_t width;
    uint32_t height;
    uint32_t hotspot_x;
    uint32_t hotspot_y;
    uint32_t mouse_captured;
    uint32_t os_cursor_hidden;
    uint32_t non_zero_alpha_pixels; /* Verified opaque/semi-opaque pixel count in active custom cursor */
    uint32_t cursor_clip_mode;      /* Active enum bs_cursor_clip_mode */
    uint32_t cursor_warped_center;  /* Center-warp count when locking relative cursor */
    uint32_t raw_mouse_active;      /* 1 when GCMouse raw hardware capture is active */
    uint32_t raw_mouse_devices;     /* Number of connected GCMouse hardware devices */
} bs_cursor_debug_state_t;

#define BS_WINDOW_MAX_OVERLAYS 16u

typedef uint32_t bs_overlay_id_t; /* 0 = invalid, 1..BS_WINDOW_MAX_OVERLAYS */

enum bs_overlay_kind {
    BS_OVERLAY_KIND_METAL_LAYER = 0u,
    BS_OVERLAY_KIND_IOSURFACE   = 1u,
    BS_OVERLAY_KIND_HUD         = 2u,
    BS_OVERLAY_KIND_COUNT       = 3u,
};

enum bs_overlay_anchor {
    BS_OVERLAY_ANCHOR_FULL_PICTURE = 0u, /* Matches aspect-fitted game picture rect */
    BS_OVERLAY_ANCHOR_TOP_LEFT     = 1u,
    BS_OVERLAY_ANCHOR_TOP_RIGHT    = 2u,
    BS_OVERLAY_ANCHOR_BOTTOM_LEFT  = 3u,
    BS_OVERLAY_ANCHOR_BOTTOM_RIGHT = 4u,
    BS_OVERLAY_ANCHOR_TOP_CENTER   = 5u,
    BS_OVERLAY_ANCHOR_CENTER_RIGHT = 6u,
    BS_OVERLAY_ANCHOR_CENTER_LEFT  = 7u,
    BS_OVERLAY_ANCHOR_CUSTOM_RECT  = 8u, /* Explicit top-left picture-relative rect */
    BS_OVERLAY_ANCHOR_COUNT        = 9u,
};

typedef struct bs_window_rect {
    float    x;             /* Picture origin X in top-left view points */
    float    y;             /* Picture origin Y in top-left view points */
    float    w;             /* Picture width in points */
    float    h;             /* Picture height in points */
    float    backing_scale; /* Retina backing scale (1.0 or 2.0) */
    uint32_t view_w;        /* Full host view width in points */
    uint32_t view_h;        /* Full host view height in points */
} bs_window_rect_t;

typedef struct bs_overlay_desc {
    uint32_t    kind;    /* enum bs_overlay_kind */
    uint32_t    anchor;  /* enum bs_overlay_anchor */
    int32_t     z_order; /* Higher draws above game (game = 0) */
    uint32_t    width;   /* Initial backing width (0 = auto/match game) */
    uint32_t    height;  /* Initial backing height (0 = auto/match game) */
    const char *name;    /* Optional diagnostic label */
} bs_overlay_desc_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_ABI_WINDOW_TYPES_H */
