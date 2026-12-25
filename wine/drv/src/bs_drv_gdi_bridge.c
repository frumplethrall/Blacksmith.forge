/*
 * Blacksmith/wine/drv/src/bs_drv_gdi_bridge.c
 * Sealed Wine 11.23 GDI Window Surface -> Blacksmith Forge ("gdi.v1") bridge.
 *
 * Resolves bs_wine_unixlib_ensure_and_dispatch() from bs_forge_ingress.so via
 * dlopen/dlsym (zero Metal, AppKit, ObjC, or Forge internal headers).
 * Maintains one stable Forge surface (and native macOS NSWindow) per HWND
 * across window resizes so Win32 windows resize smoothly without recreation.
 */
#include "bs_drv_gdi_bridge.h"
#include "bs_drv_input.h"

#include "bs_abi_ingress_wire.h"
#include "bs_bellows_mem_ops.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BS_DRV_MAX_HWNDS 256u

typedef struct bs_drv_hwnd_slot {
    uint32_t in_use;
    uint32_t gen;
    HWND     hwnd;
    uint32_t surface_id;
    uint32_t surface_refs;
    uint32_t destroyed;
    uint32_t has_pos;
    uint32_t width;
    uint32_t height;
    uint32_t surf_w;
    uint32_t surf_h;
    int32_t  x;
    int32_t  y;
    uint32_t visible;
    uint32_t is_overlay;
    char     title[256];
} bs_drv_hwnd_slot_t;

struct bs_window_surface {
    struct window_surface header;
    uint32_t              surface_id;
    uint32_t              is_overlay;
    uint32_t              slot_gen;
};

typedef struct bs_drv_bridge_state {
    pthread_mutex_t                      lock;
    bs_ingress_unix_dispatch_fn_t        dispatch_fn;
    bs_ingress_set_hw_input_sink_fn_t    set_sink_fn;
    bs_ingress_set_cmd_wake_cb_fn_t      set_wake_fn;
    bs_ingress_has_dedicated_waiter_fn_t has_waiter_fn;
    bs_ingress_hw_input_sink_fn_t        pending_sink;
    bs_ingress_cmd_wake_fn_t             pending_wake;
    int                               trace_state; /* 0=unchecked, 1=disabled, 2=enabled */
    FILE                             *trace_fp;
    int                               win_mode_cached;
    uint32_t                          win_mode;
    uint32_t                          next_gen;
    bs_drv_hwnd_slot_t                slots[BS_DRV_MAX_HWNDS];
} bs_drv_bridge_state_t;

/* Single Wine driver module state (mirrors Wine's process-global user driver) */
static bs_drv_bridge_state_t g_bridge = {
    .lock = PTHREAD_MUTEX_INITIALIZER,
};

__attribute__((destructor))
static void drv_bridge_on_unload(void) {
    pthread_mutex_lock(&g_bridge.lock);
    bs_ingress_set_hw_input_sink_fn_t set_sink = g_bridge.set_sink_fn;
    bs_ingress_set_cmd_wake_cb_fn_t   set_wake = g_bridge.set_wake_fn;
    g_bridge.pending_sink = NULL;
    g_bridge.pending_wake = NULL;
    if (g_bridge.trace_fp) {
        fclose(g_bridge.trace_fp);
        g_bridge.trace_fp = NULL;
    }
    __atomic_store_n(&g_bridge.trace_state, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_bridge.lock);
    if (set_wake) set_wake(NULL);
    if (set_sink) set_sink(NULL);
    bs_drv_input_shutdown_wake();
}

static void drv_trace_line(const char *fmt, ...) {
    int st = __atomic_load_n(&g_bridge.trace_state, __ATOMIC_ACQUIRE);
    if (st == 1) return;
    pthread_mutex_lock(&g_bridge.lock);
    if (g_bridge.trace_state == 0) {
        const char *path = getenv("P_GDI_TRACE");
        if (path && path[0]) {
            g_bridge.trace_fp = fopen(path, "a");
            if (g_bridge.trace_fp) setvbuf(g_bridge.trace_fp, NULL, _IONBF, 0);
        }
        __atomic_store_n(&g_bridge.trace_state, g_bridge.trace_fp ? 2 : 1, __ATOMIC_RELEASE);
    }
    if (g_bridge.trace_fp) {
        va_list ap;
        va_start(ap, fmt);
        vfprintf(g_bridge.trace_fp, fmt, ap);
        va_end(ap);
        fputc('\n', g_bridge.trace_fp);
    }
    pthread_mutex_unlock(&g_bridge.lock);
}

static uint32_t drv_default_window_mode(void) {
    if (__atomic_load_n(&g_bridge.win_mode_cached, __ATOMIC_ACQUIRE)) {
        return __atomic_load_n(&g_bridge.win_mode, __ATOMIC_RELAXED);
    }
    const char *hl = getenv("P_GDI_HEADLESS");
    const char *vk_hl = getenv("MTLF_VK_HEADLESS");
    uint32_t mode = BS_INGRESS_WINDOW_GDI_ONLY;
    if ((hl && hl[0] && hl[0] != '0') || (vk_hl && vk_hl[0] && vk_hl[0] != '0')) {
        mode = BS_INGRESS_WINDOW_HEADLESS;
    }
    __atomic_store_n(&g_bridge.win_mode, mode, __ATOMIC_RELAXED);
    __atomic_store_n(&g_bridge.win_mode_cached, 1, __ATOMIC_RELEASE);
    return mode;
}

static void *open_ingress_library(void) {
    void *h = NULL;
    const char *env_so = getenv("BS_UNIXLIB_PATH");
    if (env_so && env_so[0]) {
        h = dlopen(env_so, RTLD_NOLOAD | RTLD_LAZY);
        if (!h) h = dlopen(env_so, RTLD_NOW | RTLD_LOCAL);
    }
    if (!h) h = dlopen(BS_INGRESS_UNIX_SO_NAME, RTLD_NOLOAD | RTLD_LAZY);
    if (!h) {
        Dl_info di;
        if (dladdr((const void *)open_ingress_library, &di) && di.dli_fname) {
            char candidate[1024];
            const char *slash = strrchr(di.dli_fname, '/');
            if (slash) {
                size_t dir_len = (size_t)(slash - di.dli_fname);
                if (dir_len + 32u < sizeof(candidate)) {
                    (void)bs_mem_copy(NULL, candidate, sizeof(candidate), di.dli_fname, dir_len);
                    snprintf(candidate + dir_len, sizeof(candidate) - dir_len, "/%s", BS_INGRESS_UNIX_SO_NAME);
                    h = dlopen(candidate, RTLD_NOW | RTLD_LOCAL);
                }
            }
        }
    }
    if (!h) {
        const char *dllpath = getenv("WINEDLLPATH");
        if (dllpath && dllpath[0]) {
            char copy[2048];
            snprintf(copy, sizeof(copy), "%s", dllpath);
            char *saveptr = NULL;
            for (char *tok = strtok_r(copy, ":", &saveptr); tok && !h; tok = strtok_r(NULL, ":", &saveptr)) {
                char cand1[1024], cand2[1024];
                snprintf(cand1, sizeof(cand1), "%s/%s", tok, BS_INGRESS_UNIX_SO_NAME);
                h = dlopen(cand1, RTLD_NOW | RTLD_LOCAL);
                if (!h) {
                    snprintf(cand2, sizeof(cand2), "%s/aarch64-unix/%s", tok, BS_INGRESS_UNIX_SO_NAME);
                    h = dlopen(cand2, RTLD_NOW | RTLD_LOCAL);
                }
            }
        }
    }
    return h;
}

static bs_ingress_unix_dispatch_fn_t resolve_ingress_dispatch(void) {
    pthread_mutex_lock(&g_bridge.lock);
    bs_ingress_unix_dispatch_fn_t fn = g_bridge.dispatch_fn;
    pthread_mutex_unlock(&g_bridge.lock);
    if (fn) return fn;

    void *h = open_ingress_library();
    if (!h) return NULL;
    bs_ingress_unix_dispatch_fn_t        disp  = (bs_ingress_unix_dispatch_fn_t)dlsym(h, BS_INGRESS_UNIX_SYM_DISPATCH);
    bs_ingress_set_hw_input_sink_fn_t    ssink = (bs_ingress_set_hw_input_sink_fn_t)dlsym(h, BS_INGRESS_UNIX_SYM_SET_SINK);
    bs_ingress_set_cmd_wake_cb_fn_t      swake = (bs_ingress_set_cmd_wake_cb_fn_t)dlsym(h, BS_INGRESS_UNIX_SYM_SET_WAKE);
    bs_ingress_has_dedicated_waiter_fn_t hwait = (bs_ingress_has_dedicated_waiter_fn_t)dlsym(h, BS_INGRESS_UNIX_SYM_HAS_WAITER);
    if (!disp) return NULL;

    bs_ingress_hw_input_sink_fn_t pending_sink = NULL;
    bs_ingress_cmd_wake_fn_t      pending_wake = NULL;
    int installed = 0;

    pthread_mutex_lock(&g_bridge.lock);
    if (!g_bridge.dispatch_fn) {
        g_bridge.dispatch_fn   = disp;
        g_bridge.set_sink_fn   = ssink;
        g_bridge.set_wake_fn   = swake;
        g_bridge.has_waiter_fn = hwait;
        pending_sink           = g_bridge.pending_sink;
        pending_wake           = g_bridge.pending_wake;
        installed              = 1;
    }
    fn = g_bridge.dispatch_fn;
    pthread_mutex_unlock(&g_bridge.lock);

    if (installed) {
        if (ssink && pending_sink) ssink(pending_sink);
        if (swake && pending_wake) swake(pending_wake);
    }
    return fn;
}

static int ingress_call(uint32_t op, void *args) {
    bs_ingress_unix_dispatch_fn_t fn = resolve_ingress_dispatch();
    if (!fn) return BS_INGRESS_ERR_FAILED;
    return fn(op, args, drv_default_window_mode());
}

static bs_drv_hwnd_slot_t *find_hwnd_locked(HWND hwnd) {
    if (!hwnd) return NULL;
    for (uint32_t i = 0u; i < BS_DRV_MAX_HWNDS; i++) {
        if (g_bridge.slots[i].in_use && !g_bridge.slots[i].destroyed &&
            g_bridge.slots[i].hwnd == hwnd) {
            return &g_bridge.slots[i];
        }
    }
    return NULL;
}

static bs_drv_hwnd_slot_t *find_hwnd_by_gen_locked(HWND hwnd, uint32_t gen) {
    if (!hwnd || gen == 0u) return NULL;
    for (uint32_t i = 0u; i < BS_DRV_MAX_HWNDS; i++) {
        if (g_bridge.slots[i].in_use && g_bridge.slots[i].hwnd == hwnd &&
            g_bridge.slots[i].gen == gen) {
            return &g_bridge.slots[i];
        }
    }
    return NULL;
}

static bs_drv_hwnd_slot_t *find_or_alloc_hwnd_locked(HWND hwnd) {
    bs_drv_hwnd_slot_t *s = find_hwnd_locked(hwnd);
    if (s) return s;
    bs_drv_hwnd_slot_t *reclaim = NULL;
    for (uint32_t i = 0u; i < BS_DRV_MAX_HWNDS; i++) {
        if (!g_bridge.slots[i].in_use) { s = &g_bridge.slots[i]; break; }
        if (!reclaim && !g_bridge.slots[i].destroyed &&
            g_bridge.slots[i].surface_id == 0u && g_bridge.slots[i].surface_refs == 0u) {
            reclaim = &g_bridge.slots[i];
        }
    }
    if (!s) s = reclaim;
    if (!s) return NULL;
    (void)bs_mem_zero(NULL, s, sizeof(*s));
    uint32_t gen = ++g_bridge.next_gen;
    if (gen == 0u) gen = ++g_bridge.next_gen;
    s->in_use = 1u;
    s->gen    = gen;
    s->hwnd   = hwnd;
    return s;
}

static void utf16_to_utf8(LPCWSTR src, char *dst, size_t dst_cap) {
    if (!dst || dst_cap == 0u) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t out = 0u;
    for (size_t i = 0u; src[i] != 0; i++) {
        uint32_t cp = (uint32_t)src[i];
        if (cp >= 0xD800u && cp <= 0xDBFFu) {
            uint32_t lo = (uint32_t)src[i + 1u];
            if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                i++;
            } else {
                cp = 0xFFFDu;
            }
        } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
            cp = 0xFFFDu;
        }
        if (cp < 0x80u) {
            if (out + 1u >= dst_cap) break;
            dst[out++] = (char)cp;
        } else if (cp < 0x800u) {
            if (out + 2u >= dst_cap) break;
            dst[out++] = (char)(0xC0u | (cp >> 6));
            dst[out++] = (char)(0x80u | (cp & 0x3Fu));
        } else if (cp < 0x10000u) {
            if (out + 3u >= dst_cap) break;
            dst[out++] = (char)(0xE0u | (cp >> 12));
            dst[out++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            dst[out++] = (char)(0x80u | (cp & 0x3Fu));
        } else {
            if (out + 4u >= dst_cap) break;
            dst[out++] = (char)(0xF0u | (cp >> 18));
            dst[out++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
            dst[out++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            dst[out++] = (char)(0x80u | (cp & 0x3Fu));
        }
    }
    dst[out] = '\0';
}

static void bs_surface_set_clip(struct window_surface *surface, const RECT *rects, UINT count) {
    (void)surface; (void)rects; (void)count;
}

static BOOL bs_surface_flush(struct window_surface *window_surface, const RECT *rect, const RECT *dirty,
                             const BITMAPINFO *color_info, const void *color_bits, BOOL shape_changed,
                             const BITMAPINFO *shape_info, const void *shape_bits) {
    (void)rect; (void)shape_changed; (void)shape_info; (void)shape_bits;
    if (!window_surface || !color_info || !color_bits) return FALSE;
    struct bs_window_surface *ws = (struct bs_window_surface *)window_surface;
    if (ws->surface_id == 0u) return FALSE;

    int32_t raw_w = (int32_t)color_info->bmiHeader.biWidth;
    int32_t raw_h = (int32_t)color_info->bmiHeader.biHeight;
    uint32_t w = (raw_w > 0) ? (uint32_t)raw_w : 0u;
    uint32_t h = (raw_h < 0) ? (uint32_t)(-(int64_t)raw_h) : (uint32_t)raw_h;
    if (w == 0u || h == 0u) return FALSE;

    uint64_t min_pitch = (uint64_t)w * 4ull;
    uint64_t min_bytes = min_pitch * (uint64_t)h;
    if (min_pitch > UINT32_MAX || min_bytes > UINT32_MAX) return FALSE;
    uint32_t pitch = (uint32_t)min_pitch;
    if ((uint64_t)color_info->bmiHeader.biSizeImage >= min_bytes) {
        pitch = color_info->bmiHeader.biSizeImage / h;
    }

    uint32_t vis_w = w, vis_h = h;
    int need_resize = 0, alive = 0;
    pthread_mutex_lock(&g_bridge.lock);
    bs_drv_hwnd_slot_t *s = find_hwnd_by_gen_locked(window_surface->hwnd, ws->slot_gen);
    if (s && !s->destroyed && s->surface_id == ws->surface_id) {
        alive = 1;
        if (!ws->is_overlay) {
            if (s->width > 0u && s->width < vis_w)   vis_w = s->width;
            if (s->height > 0u && s->height < vis_h) vis_h = s->height;
            if (s->surf_w != vis_w || s->surf_h != vis_h) need_resize = 1;
        }
    }
    pthread_mutex_unlock(&g_bridge.lock);
    if (!alive) return FALSE;

    if (ws->is_overlay) {
        bs_ingress_overlay_upload_bgra_t up;
        (void)bs_mem_zero(NULL, &up, sizeof(up));
        up.overlay_id = ws->surface_id;
        up.width      = w;
        up.height     = h;
        up.src_pitch  = pitch;
        up.bottom_up  = (raw_h > 0) ? 1u : 0u;
        up.pixels_ptr = (uint64_t)(uintptr_t)color_bits;
        int rc = ingress_call(BS_INGRESS_OP_OVERLAY_UPLOAD_BGRA, &up);
        drv_trace_line("OVL_FLUSH id=%u hwnd=%p %ux%u rc=%d",
                       ws->surface_id, (void *)window_surface->hwnd, w, h, rc);
        return (rc == BS_INGRESS_OK) ? TRUE : FALSE;
    }

    if (need_resize) {
        bs_ingress_gdi_resize_t rs = { ws->surface_id, vis_w, vis_h, 0u };
        if (ingress_call(BS_INGRESS_OP_GDI_RESIZE, &rs) == BS_INGRESS_OK) {
            pthread_mutex_lock(&g_bridge.lock);
            s = find_hwnd_by_gen_locked(window_surface->hwnd, ws->slot_gen);
            if (s && !s->destroyed && s->surface_id == ws->surface_id) { s->surf_w = vis_w; s->surf_h = vis_h; }
            pthread_mutex_unlock(&g_bridge.lock);
        }
    }

    bs_ingress_gdi_flush_t fl;
    (void)bs_mem_zero(NULL, &fl, sizeof(fl));
    fl.surface_id = ws->surface_id;
    if (!need_resize && dirty && dirty->right > dirty->left && dirty->bottom > dirty->top) {
        int32_t dl = (dirty->left > 0) ? (int32_t)dirty->left : 0;
        int32_t dt = (dirty->top  > 0) ? (int32_t)dirty->top  : 0;
        int32_t dr = (dirty->right  < (LONG)vis_w) ? (int32_t)dirty->right  : (int32_t)vis_w;
        int32_t db = (dirty->bottom < (LONG)vis_h) ? (int32_t)dirty->bottom : (int32_t)vis_h;
        if (dr <= dl || db <= dt) return TRUE;
        fl.dirty_left = dl; fl.dirty_top = dt; fl.dirty_right = dr; fl.dirty_bottom = db;
    }
    const uint8_t *src_ptr = (const uint8_t *)color_bits;
    if (raw_h > 0 && vis_h < h) src_ptr += (size_t)(h - vis_h) * (size_t)pitch;
    fl.src_width  = vis_w;
    fl.src_height = vis_h;
    fl.src_pitch  = pitch;
    fl.flags      = P_GDI_FLUSH_PRESENT;
    if (raw_h > 0) fl.flags |= P_GDI_FLUSH_BOTTOM_UP;
    if (!window_surface->alpha_mask) fl.flags |= P_GDI_FLUSH_OPAQUE_ALPHA;
    uint64_t flush_bytes = (uint64_t)pitch * (uint64_t)vis_h;
    if (flush_bytes > UINT32_MAX) return FALSE;
    fl.byte_len   = (uint32_t)flush_bytes;
    fl.pixels_ptr = (uint64_t)(uintptr_t)src_ptr;

    int rc = ingress_call(BS_INGRESS_OP_GDI_FLUSH, &fl);
    drv_trace_line("FLUSH id=%u hwnd=%p %ux%u (dib %ux%u) dirty=(%d,%d,%d,%d) rc=%d",
                   ws->surface_id, (void *)window_surface->hwnd, vis_w, vis_h, w, h,
                   fl.dirty_left, fl.dirty_top, fl.dirty_right, fl.dirty_bottom, rc);
    return (rc == BS_INGRESS_OK) ? TRUE : FALSE;
}

static void drv_destroy_ingress_surface(HWND hwnd, uint32_t sid, uint32_t is_ovl) {
    if (sid == 0u) return;
    if (is_ovl) {
        bs_ingress_handle_arg_t ha = { sid };
        int rc = ingress_call(BS_INGRESS_OP_OVERLAY_DESTROY, &ha);
        drv_trace_line("OVL_DESTROY id=%u hwnd=%p rc=%d", sid, (void *)hwnd, rc);
    } else {
        bs_ingress_gdi_destroy_t ds = { sid, 0u };
        int rc = ingress_call(BS_INGRESS_OP_GDI_DESTROY, &ds);
        drv_trace_line("DESTROY id=%u hwnd=%p rc=%d", sid, (void *)hwnd, rc);
    }
}

static void bs_surface_destroy(struct window_surface *window_surface) {
    if (!window_surface) return;
    struct bs_window_surface *ws = (struct bs_window_surface *)window_surface;
    if (ws->surface_id == 0u) return;
    uint32_t destroy_sid = 0u;
    uint32_t destroy_ovl = 0u;

    pthread_mutex_lock(&g_bridge.lock);
    bs_drv_hwnd_slot_t *s = ws->slot_gen
                                ? find_hwnd_by_gen_locked(window_surface->hwnd, ws->slot_gen)
                                : find_hwnd_locked(window_surface->hwnd);
    if (s && s->surface_id == ws->surface_id) {
        if (s->surface_refs > 0u) s->surface_refs--;
        if (s->surface_refs == 0u) {
            destroy_sid = s->surface_id;
            destroy_ovl = s->is_overlay;
            if (s->destroyed) {
                (void)bs_mem_zero(NULL, s, sizeof(*s));
            } else {
                s->surface_id = 0u;
                s->is_overlay = 0u;
                s->surf_w = 0u;
                s->surf_h = 0u;
            }
        }
    }
    pthread_mutex_unlock(&g_bridge.lock);

    drv_destroy_ingress_surface(window_surface->hwnd, destroy_sid, destroy_ovl);
}

static const struct window_surface_funcs g_bs_surface_funcs = {
    .size     = sizeof(struct bs_window_surface),
    .set_clip = bs_surface_set_clip,
    .flush    = bs_surface_flush,
    .destroy  = bs_surface_destroy,
};

static uint32_t drv_create_ingress_surface(HWND hwnd, BOOL layered, uint32_t width, uint32_t height,
                                           uint32_t init_w, uint32_t init_h, int32_t x, int32_t y,
                                           uint32_t vis, const char *title, uint32_t *out_is_ovl) {
    *out_is_ovl = 0u;
    LONG exstyle = NtUserGetWindowLongW(hwnd, GWL_EXSTYLE);
    if (layered && (exstyle & WS_EX_TOPMOST) != 0) {
        bs_ingress_overlay_create_t ocr;
        (void)bs_mem_zero(NULL, &ocr, sizeof(ocr));
        ocr.kind        = BS_INGRESS_OVERLAY_KIND_CPU_BGRA;
        ocr.anchor      = 8u; /* BS_OVERLAY_ANCHOR_CUSTOM_RECT */
        ocr.z_order     = 120;
        ocr.width       = width;
        ocr.height      = height;
        ocr.interactive = ((exstyle & WS_EX_TRANSPARENT) == 0) ? 1u : 0u;
        ocr.name_ptr    = (uint64_t)(uintptr_t)(title[0] ? title : "win32_layered");
        if (ingress_call(BS_INGRESS_OP_OVERLAY_CREATE, &ocr) == BS_INGRESS_OK && ocr.out_overlay_id != 0u) {
            *out_is_ovl = 1u;
            bs_ingress_overlay_rect_t rr = { ocr.out_overlay_id, 0u, (float)x, (float)y, (float)width, (float)height };
            (void)ingress_call(BS_INGRESS_OP_OVERLAY_SET_RECT, &rr);
            drv_trace_line("OVL_CREATE id=%u hwnd=%p %ux%u", ocr.out_overlay_id, (void *)hwnd, width, height);
            return ocr.out_overlay_id;
        }
    }
    bs_ingress_gdi_create_t cr;
    (void)bs_mem_zero(NULL, &cr, sizeof(cr));
    cr.hwnd          = (uint32_t)(uintptr_t)hwnd;
    cr.width         = init_w;
    cr.height        = init_h;
    cr.x             = x;
    cr.y             = y;
    cr.visible       = vis;
    cr.native_window = (drv_default_window_mode() != BS_INGRESS_WINDOW_HEADLESS) ? 1u : 0u;
    if (title[0]) snprintf(cr.title, sizeof(cr.title), "%s", title);

    int rc = ingress_call(BS_INGRESS_OP_GDI_CREATE, &cr);
    drv_trace_line("CREATE id=%u hwnd=%p %ux%u title='%s' rc=%d",
                   cr.out_surface_id, (void *)hwnd, init_w, init_h, cr.title, rc);
    return (rc == BS_INGRESS_OK) ? cr.out_surface_id : 0u;
}

static struct window_surface *drv_alloc_dib_surface(HWND hwnd, const RECT *surface_rect,
                                                    uint32_t width, uint32_t height) {
    uint64_t img_bytes = (uint64_t)width * (uint64_t)height * 4ull;
    if (img_bytes == 0ull || img_bytes > UINT32_MAX) return NULL;
    char bmi_buf[sizeof(BITMAPINFOHEADER) + 256u * sizeof(RGBQUAD)];
    BITMAPINFO *info = (BITMAPINFO *)bmi_buf;
    (void)bs_mem_zero(NULL, info, sizeof(bmi_buf));
    info->bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    info->bmiHeader.biWidth       = (LONG)width;
    info->bmiHeader.biHeight      = -(LONG)height; /* Top-down BGRA */
    info->bmiHeader.biPlanes      = 1;
    info->bmiHeader.biBitCount    = 32;
    info->bmiHeader.biCompression = BI_RGB;
    info->bmiHeader.biSizeImage   = (DWORD)img_bytes;

    void *bits = NULL;
    HBITMAP bitmap = NtGdiCreateDIBSection(0, NULL, 0, info, DIB_RGB_COLORS, 0, 0, 0, &bits);
    if (!bitmap) return NULL;

    struct window_surface *ws_base = window_surface_create(&g_bs_surface_funcs, hwnd, surface_rect, info, bitmap);
    if (!ws_base) {
        NtGdiDeleteObjectApp(bitmap);
        return NULL;
    }
    return ws_base;
}

BOOL bs_drv_create_window_surface(HWND hwnd, BOOL layered, const RECT *surface_rect,
                                  struct window_surface **surface) {
    if (!hwnd || !surface_rect || !surface) return FALSE;
    /* Never spawn a fullscreen native macOS window for Wine's background desktop HWND. */
    if (hwnd == NtUserGetDesktopWindow()) return FALSE;
    bs_drv_input_ensure_queue_fd();

    /* Reuse existing driver surface when geometry already matches */
    if (*surface && (*surface)->funcs == &g_bs_surface_funcs) {
        return TRUE;
    }

    int32_t raw_w = (int32_t)(surface_rect->right - surface_rect->left);
    int32_t raw_h = (int32_t)(surface_rect->bottom - surface_rect->top);
    uint32_t width  = (raw_w > 0) ? (uint32_t)raw_w : 1u;
    uint32_t height = (raw_h > 0) ? (uint32_t)raw_h : 1u;

    struct window_surface *ws_base = drv_alloc_dib_surface(hwnd, surface_rect, width, height);
    if (!ws_base) return FALSE;

    uint32_t slot_gen = 0u, existing_sid = 0u, existing_ovl = 0u;
    uint32_t init_w = width, init_h = height;
    char cached_title[256];
    int32_t cached_x = (int32_t)surface_rect->left;
    int32_t cached_y = (int32_t)surface_rect->top;
    uint32_t cached_vis = (drv_default_window_mode() != BS_INGRESS_WINDOW_HEADLESS) ? 1u : 0u;
    cached_title[0] = '\0';

    pthread_mutex_lock(&g_bridge.lock);
    bs_drv_hwnd_slot_t *s = find_or_alloc_hwnd_locked(hwnd);
    if (!s) {
        pthread_mutex_unlock(&g_bridge.lock);
        window_surface_release(ws_base);
        return FALSE;
    }
    slot_gen     = s->gen;
    existing_sid = s->surface_id;
    existing_ovl = s->is_overlay;
    if (s->width > 0u && s->width < init_w)   init_w = s->width;
    if (s->height > 0u && s->height < init_h) init_h = s->height;
    if (s->title[0]) snprintf(cached_title, sizeof(cached_title), "%s", s->title);
    if (s->has_pos) { cached_x = s->x; cached_y = s->y; cached_vis = s->visible; }
    if (existing_sid != 0u) s->surface_refs++;
    pthread_mutex_unlock(&g_bridge.lock);

    uint32_t sid = existing_sid, is_ovl = existing_ovl;
    if (sid != 0u) {
        if (is_ovl) {
            bs_ingress_overlay_rect_t rr = { sid, 0u, (float)cached_x, (float)cached_y, (float)width, (float)height };
            (void)ingress_call(BS_INGRESS_OP_OVERLAY_SET_RECT, &rr);
        } else {
            bs_ingress_gdi_resize_t rs = { sid, init_w, init_h, 0u };
            int rc = ingress_call(BS_INGRESS_OP_GDI_RESIZE, &rs);
            drv_trace_line("RESIZE id=%u hwnd=%p %ux%u rc=%d", sid, (void *)hwnd, init_w, init_h, rc);
        }
        pthread_mutex_lock(&g_bridge.lock);
        s = find_hwnd_by_gen_locked(hwnd, slot_gen);
        if (s && s->surface_id == sid) { s->surf_w = is_ovl ? width : init_w; s->surf_h = is_ovl ? height : init_h; }
        pthread_mutex_unlock(&g_bridge.lock);
    } else {
        uint32_t new_ovl = 0u;
        uint32_t new_sid = drv_create_ingress_surface(hwnd, layered, width, height, init_w, init_h,
                                                      cached_x, cached_y, cached_vis, cached_title, &new_ovl);
        if (new_sid == 0u) { window_surface_release(ws_base); return FALSE; }
        uint32_t orphan_sid = 0u, orphan_ovl = 0u;
        int aborted = 0;
        pthread_mutex_lock(&g_bridge.lock);
        s = find_hwnd_by_gen_locked(hwnd, slot_gen);
        if (!s || s->destroyed) {
            orphan_sid = new_sid; orphan_ovl = new_ovl; aborted = 1;
        } else if (s->surface_id != 0u) {
            sid = s->surface_id; is_ovl = s->is_overlay; s->surface_refs++;
            orphan_sid = new_sid; orphan_ovl = new_ovl;
        } else {
            sid = new_sid; is_ovl = new_ovl;
            s->surface_id = sid; s->is_overlay = is_ovl; s->surface_refs++;
            s->surf_w = is_ovl ? width : init_w; s->surf_h = is_ovl ? height : init_h;
            if (s->width == 0u)  s->width  = init_w;
            if (s->height == 0u) s->height = init_h;
        }
        pthread_mutex_unlock(&g_bridge.lock);
        drv_destroy_ingress_surface(hwnd, orphan_sid, orphan_ovl);
        if (aborted) { window_surface_release(ws_base); return FALSE; }
    }

    struct bs_window_surface *ws = (struct bs_window_surface *)ws_base;
    ws->surface_id = sid;
    ws->is_overlay = is_ovl;
    ws->slot_gen   = slot_gen;

    if (*surface) window_surface_release(*surface);
    *surface = ws_base;
    return TRUE;
}

void bs_drv_set_window_text(HWND hwnd, LPCWSTR text) {
    if (!hwnd || hwnd == NtUserGetDesktopWindow()) return;
    int is_child = ((NtUserGetWindowLongW(hwnd, GWL_STYLE) & WS_CHILD) != 0) ? 1 : 0;
    char utf8[256];
    utf16_to_utf8(text, utf8, sizeof(utf8));

    uint32_t sid = 0u, is_ovl = 0u;
    pthread_mutex_lock(&g_bridge.lock);
    bs_drv_hwnd_slot_t *s = is_child ? find_hwnd_locked(hwnd) : find_or_alloc_hwnd_locked(hwnd);
    if (s) {
        snprintf(s->title, sizeof(s->title), "%s", utf8);
        sid    = s->surface_id;
        is_ovl = s->is_overlay;
    }
    pthread_mutex_unlock(&g_bridge.lock);

    if (sid != 0u && !is_ovl) {
        bs_ingress_gdi_title_t tl;
        (void)bs_mem_zero(NULL, &tl, sizeof(tl));
        tl.surface_id = sid;
        snprintf(tl.title, sizeof(tl.title), "%s", utf8);
        int rc = ingress_call(BS_INGRESS_OP_GDI_SET_TITLE, &tl);
        drv_trace_line("TITLE id=%u hwnd=%p title='%s' rc=%d", sid, (void *)hwnd, utf8, rc);
    }
}

void bs_drv_window_pos_changed(HWND hwnd, HWND insert_after, HWND owner_hint, UINT swp_flags,
                               const struct window_rects *rects, struct window_surface *surface) {
    (void)insert_after; (void)owner_hint; (void)surface;
    if (!hwnd || !rects || hwnd == NtUserGetDesktopWindow()) return;
    bs_drv_input_ensure_queue_fd();

    LONG style = NtUserGetWindowLongW(hwnd, GWL_STYLE);
    int is_child = ((style & WS_CHILD) != 0) ? 1 : 0;
    int32_t x = (int32_t)rects->visible.left;
    int32_t y = (int32_t)rects->visible.top;
    int32_t rw = (int32_t)(rects->visible.right - rects->visible.left);
    int32_t rh = (int32_t)(rects->visible.bottom - rects->visible.top);
    uint32_t w = (rw > 0) ? (uint32_t)rw : 1u;
    uint32_t h = (rh > 0) ? (uint32_t)rh : 1u;
    uint32_t visible = ((style & WS_VISIBLE) != 0) ? 1u : 0u;
    if (swp_flags & SWP_HIDEWINDOW) visible = 0u;
    else if (swp_flags & SWP_SHOWWINDOW) visible = 1u;

    uint32_t sid = 0u, is_ovl = 0u;
    pthread_mutex_lock(&g_bridge.lock);
    bs_drv_hwnd_slot_t *s = is_child ? find_hwnd_locked(hwnd) : find_or_alloc_hwnd_locked(hwnd);
    if (s) {
        s->has_pos = 1u;
        s->x       = x;
        s->y       = y;
        s->width   = w;
        s->height  = h;
        s->visible = visible;
        sid        = s->surface_id;
        is_ovl     = s->is_overlay;
    }
    pthread_mutex_unlock(&g_bridge.lock);

    if (sid != 0u) {
        if (is_ovl) {
            bs_ingress_overlay_rect_t rr = { sid, 0u, (float)x, (float)y, (float)w, (float)h };
            bs_ingress_overlay_flag_t vf = { sid, visible };
            (void)ingress_call(BS_INGRESS_OP_OVERLAY_SET_RECT, &rr);
            (void)ingress_call(BS_INGRESS_OP_OVERLAY_SET_VISIBLE, &vf);
        } else {
            bs_ingress_gdi_frame_t fr = { sid, x, y, w, h, visible };
            int rc = ingress_call(BS_INGRESS_OP_GDI_SET_FRAME, &fr);
            drv_trace_line("FRAME id=%u hwnd=%p (%d,%d,%ux%u) vis=%u rc=%d",
                           sid, (void *)hwnd, x, y, w, h, visible, rc);
        }
    }
}

void bs_drv_destroy_window(HWND hwnd) {
    if (!hwnd) return;
    uint32_t destroy_sid = 0u, destroy_ovl = 0u;

    pthread_mutex_lock(&g_bridge.lock);
    bs_drv_hwnd_slot_t *s = find_hwnd_locked(hwnd);
    if (s) {
        if (s->surface_refs > 0u) {
            s->destroyed = 1u;
        } else {
            destroy_sid = s->surface_id;
            destroy_ovl = s->is_overlay;
            (void)bs_mem_zero(NULL, s, sizeof(*s));
        }
    }
    pthread_mutex_unlock(&g_bridge.lock);

    drv_destroy_ingress_surface(hwnd, destroy_sid, destroy_ovl);
}

int bs_drv_gdi_has_active_surfaces(void) {
    int count = 0;
    pthread_mutex_lock(&g_bridge.lock);
    for (uint32_t i = 0u; i < BS_DRV_MAX_HWNDS; i++) {
        if (g_bridge.slots[i].in_use && !g_bridge.slots[i].destroyed &&
            g_bridge.slots[i].surface_id != 0u) {
            count = 1;
            break;
        }
    }
    pthread_mutex_unlock(&g_bridge.lock);
    return count;
}

int bs_drv_gdi_dispatch_ingress(uint32_t op, void *args) {
    return ingress_call(op, args);
}

void bs_drv_gdi_register_hw_input_sink(uint32_t (*sink)(const void *cmds, uint32_t count)) {
    pthread_mutex_lock(&g_bridge.lock);
    g_bridge.pending_sink = sink;
    bs_ingress_set_hw_input_sink_fn_t set_sink = g_bridge.set_sink_fn;
    pthread_mutex_unlock(&g_bridge.lock);
    if (set_sink) {
        set_sink(sink);
    } else {
        (void)resolve_ingress_dispatch();
    }
}

void bs_drv_gdi_register_cmd_wake_cb(void (*cb)(void)) {
    pthread_mutex_lock(&g_bridge.lock);
    g_bridge.pending_wake = cb;
    bs_ingress_set_cmd_wake_cb_fn_t set_wake = g_bridge.set_wake_fn;
    pthread_mutex_unlock(&g_bridge.lock);
    if (set_wake) set_wake(cb);
    else (void)resolve_ingress_dispatch();
}

int bs_drv_gdi_has_dedicated_waiter(void) {
    pthread_mutex_lock(&g_bridge.lock);
    bs_ingress_has_dedicated_waiter_fn_t fn = g_bridge.has_waiter_fn;
    pthread_mutex_unlock(&g_bridge.lock);
    return fn ? fn() : 0;
}

int bs_drv_gdi_get_window_origin(HWND hwnd, int32_t *out_x, int32_t *out_y) {
    if (!hwnd || !out_x || !out_y) return 0;
    int ok = 0;
    pthread_mutex_lock(&g_bridge.lock);
    bs_drv_hwnd_slot_t *s = find_hwnd_locked(hwnd);
    if (s && s->surface_id != 0u && !s->is_overlay) {
        *out_x = s->x;
        *out_y = s->y;
        ok = 1;
    }
    pthread_mutex_unlock(&g_bridge.lock);
    return ok;
}
