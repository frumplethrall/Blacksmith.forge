/*
 * Blacksmith/window/include/bs_window_surface.h
 * Sealed Pure-C11 Native macOS Desktop Bitmap Surface Window Public API.
 *
 * ZERO Metal, Objective-C, AppKit, Forge, GDI, Vulkan, Direct3D, or Wine
 * headers or types; ZERO static inline functions; ZERO raw OS handle leaks.
 *
 * Each bs_surface_window_t represents an independent native macOS desktop
 * window that presents top-down BGRA8 pixel frames and behaves like a normal
 * macOS window (move, resize, minimize, close, standard mouse/keyboard input)
 * without game cursor-capture or stopping the application loop on close.
 */
#ifndef BS_WINDOW_SURFACE_H
#define BS_WINDOW_SURFACE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bs_surface_window   bs_surface_window_t;
typedef struct bs_surface_app_loop bs_surface_app_loop_t;

enum bs_surface_window_status {
    BS_SURFACE_WIN_OK          =  0,
    BS_SURFACE_WIN_ERR_INVALID = -1,
    BS_SURFACE_WIN_ERR_NOMEM   = -2,
    BS_SURFACE_WIN_ERR_CLOSED  = -3,
};

enum bs_surface_window_event_type {
    BS_SURFACE_WIN_EVENT_RESIZE = 1u,
    BS_SURFACE_WIN_EVENT_MOVE   = 2u,
    BS_SURFACE_WIN_EVENT_CLOSE  = 3u,
    BS_SURFACE_WIN_EVENT_FOCUS  = 4u, /* flags: 1 = gained, 0 = lost */
};

enum bs_surface_input_event_type {
    BS_SURFACE_INPUT_KEYDOWN    = 1u, /* code=macKeyCode, x=isRepeat, y=utf16Char */
    BS_SURFACE_INPUT_KEYUP      = 2u, /* code=macKeyCode */
    BS_SURFACE_INPUT_MOUSEMOVE  = 3u, /* code=btnMask, x=clientX, y=clientY */
    BS_SURFACE_INPUT_MOUSEDOWN  = 4u, /* code=btn|(mask<<8), x=clientX, y=clientY */
    BS_SURFACE_INPUT_MOUSEUP    = 5u, /* code=btn|(mask<<8), x=clientX, y=clientY */
    BS_SURFACE_INPUT_MOUSEWHEEL = 6u, /* code=0, x=dx, y=dy*120 */
};

typedef struct bs_surface_window_event {
    uint32_t event_type; /* enum bs_surface_window_event_type */
    int32_t  x;          /* Desktop top-left X (for MOVE/RESIZE) */
    int32_t  y;          /* Desktop top-left Y (for MOVE/RESIZE) */
    uint32_t width;      /* Content width in points */
    uint32_t height;     /* Content height in points */
    uint32_t flags;
} bs_surface_window_event_t;

typedef struct bs_surface_input_event {
    uint32_t event_type; /* enum bs_surface_input_event_type */
    uint32_t code;
    int32_t  x;
    int32_t  y;
} bs_surface_input_event_t;

typedef void (*bs_surface_window_event_cb_t)(void *user_ctx, const bs_surface_window_event_t *ev);
typedef void (*bs_surface_input_event_cb_t)(void *user_ctx, const bs_surface_input_event_t *ev);

typedef struct bs_surface_window_create_info {
    int32_t                      x;        /* Initial desktop top-left X (0 = default/centered) */
    int32_t                      y;        /* Initial desktop top-left Y (0 = default/centered) */
    uint32_t                     width;    /* Content width (clamped to >= 16) */
    uint32_t                     height;   /* Content height (clamped to >= 16) */
    uint32_t                     visible;  /* 1 = show immediately, 0 = start hidden */
    uint32_t                     flags;    /* Reserved (must be 0) */
    const char                  *title;    /* UTF-8 window title (NULL -> "Window") */
    bs_surface_window_event_cb_t on_window_event;
    bs_surface_input_event_cb_t  on_input_event;
    void                        *user_ctx;
} bs_surface_window_create_info_t;

typedef struct bs_surface_window_state {
    int32_t  x;
    int32_t  y;
    uint32_t width;
    uint32_t height;
    uint32_t visible;
    uint32_t closed;
    uint32_t presented_width;
    uint32_t presented_height;
    uint64_t present_count;
    char     title[256];
} bs_surface_window_state_t;

bs_surface_window_t *bs_surface_window_create(const bs_surface_window_create_info_t *info);
void                 bs_surface_window_destroy(bs_surface_window_t *win);

int  bs_surface_window_present_bgra(bs_surface_window_t *win,
                                    uint32_t width, uint32_t height,
                                    uint32_t stride, const void *bgra_pixels);
int  bs_surface_window_set_title(bs_surface_window_t *win, const char *utf8_title);
int  bs_surface_window_set_frame(bs_surface_window_t *win,
                                 int32_t x, int32_t y,
                                 uint32_t width, uint32_t height,
                                 uint32_t visible);
int  bs_surface_window_request_close(bs_surface_window_t *win);
int  bs_surface_window_get_state(const bs_surface_window_t *win,
                                 bs_surface_window_state_t *out_state);

/* Opaque AppKit NSApp.run() lifecycle owner for desktop surface-window sessions
 * hosted inside a raw CFRunLoop process (e.g. BS_INGRESS_WINDOW_GDI_ONLY under Wine). */
bs_surface_app_loop_t *bs_surface_app_loop_create(void);
void                   bs_surface_app_loop_ensure(bs_surface_app_loop_t *loop);
void                   bs_surface_app_loop_cancel_pending(bs_surface_app_loop_t *loop);
void                   bs_surface_app_loop_destroy(bs_surface_app_loop_t *loop);

#ifdef __cplusplus
}
#endif

#endif /* BS_WINDOW_SURFACE_H */
