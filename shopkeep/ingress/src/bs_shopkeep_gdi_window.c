/*
 * Blacksmith/shopkeep/ingress/src/bs_shopkeep_gdi_window.c
 * Sealed pure-C23 host binding Forge "gdi.v1" surfaces to native macOS
 * bs_surface_window_t desktop windows and routing native window/input events
 * straight into Forge's event bus (bs_forge_dispatch_event -> "display.v1").
 *
 * ZERO Metal, Objective-C, AppKit, Win32, Vulkan, Direct3D, or Wine headers;
 * ZERO mutable globals.
 */
#include "bs_shopkeep_gdi_window.h"
#include "bs_bellows_futex.h"
#include "bs_bellows_mem_ops.h"
#include "bs_window_surface.h"
#include "bs_window.h"

#include "bs_bellows_lock.h"

typedef struct bs_gdi_win_entry {
    bs_gdi_window_host_t *host;         /* Immutable for lifetime of host */
    uint32_t              in_use;       /* 1 while occupied (including while closing) */
    uint32_t              closing;      /* 1 while draining/destroying slot */
    uint32_t              win_draining; /* 1 while detaching/destroying win */
    uint32_t              win_ops;      /* Active unlocked callers using win */
    uint32_t              surface_id;
    uint32_t              hwnd;
    uint32_t              width;
    uint32_t              height;
    uint32_t              visible;
    bs_surface_window_t  *win;
} bs_gdi_win_entry_t;

struct bs_gdi_window_host {
    bs_forge_t              *forge;
    p_display_service_v1_t *disp;
    p_gdi_service_v1_t     *gdi;
    bs_surface_app_loop_t  *app_loop;
    uint32_t                 windowed;
    uint32_t                 destroying;
    uint32_t                 visible_win_count;
    uint32_t                 active_hwnd;
    uint32_t                 active_w;
    uint32_t                 active_h;
    uint32_t                 vk_hwnd_count;
    uint32_t                 vk_hwnd_next;
    uint32_t                 vk_hwnds[P_GDI_MAX_SURFACES];
    bs_lock_t                lock;
    bs_waitword_t            win_ww;
    bs_mem_t                *mem;
    bs_gdi_win_entry_t       entries[P_GDI_MAX_SURFACES];
};

static int gdi_host_win_ops_idle_pred(void *p) {
    const bs_gdi_win_entry_t *e = (const bs_gdi_win_entry_t *)p;
    return (__atomic_load_n(&e->win_ops, __ATOMIC_ACQUIRE) == 0u) ? 1 : 0;
}

static void clear_entry_locked(bs_gdi_win_entry_t *e) {
    e->in_use       = 0u;
    e->closing      = 0u;
    e->win_draining = 0u;
    e->win_ops      = 0u;
    e->surface_id   = 0u;
    e->hwnd         = 0u;
    e->width        = 0u;
    e->height       = 0u;
    e->visible      = 0u;
    e->win          = NULL;
}

static uint32_t gdi_host_dec_visible_locked(bs_gdi_window_host_t *host, bs_gdi_win_entry_t *e) {
    if (e->visible) {
        e->visible = 0u;
        if (host->visible_win_count > 0u) host->visible_win_count--;
    }
    return host->visible_win_count;
}

static void gdi_host_wait_win_ops_locked(bs_gdi_window_host_t *host, bs_gdi_win_entry_t *e) {
    while (__atomic_load_n(&e->win_ops, __ATOMIC_ACQUIRE) > 0u) {
        bs_lock_unlock(&host->lock);
        (void)bs_waitword_wait(&host->win_ww, gdi_host_win_ops_idle_pred, e, BS_FUTEX_INFINITE);
        bs_lock_lock(&host->lock);
    }
}

static void gdi_host_release_win(bs_gdi_window_host_t *host, bs_gdi_win_entry_t *e) {
    if (!host || !e) return;
    bs_lock_lock(&host->lock);
    uint32_t rem = __atomic_sub_fetch(&e->win_ops, 1u, __ATOMIC_ACQ_REL);
    if (rem == 0u && (e->closing || e->win_draining)) {
        bs_waitword_wake_all(&host->win_ww);
    }
    bs_lock_unlock(&host->lock);
}

static int is_vk_hwnd_locked(const bs_gdi_window_host_t *host, uint32_t hwnd) {
    if (!host || hwnd == 0u) return 0;
    for (uint32_t i = 0u; i < host->vk_hwnd_count; i++) {
        if (host->vk_hwnds[i] == hwnd) return 1;
    }
    return 0;
}

static bs_gdi_win_entry_t *find_entry_locked(bs_gdi_window_host_t *host, uint32_t surface_id) {
    if (!host || surface_id == 0u) return NULL;
    for (uint32_t i = 0u; i < P_GDI_MAX_SURFACES; i++) {
        if (host->entries[i].in_use && !host->entries[i].closing &&
            host->entries[i].surface_id == surface_id) {
            return &host->entries[i];
        }
    }
    return NULL;
}

static bs_gdi_win_entry_t *alloc_entry_locked(bs_gdi_window_host_t *host) {
    for (uint32_t i = 0u; i < P_GDI_MAX_SURFACES; i++) {
        if (!host->entries[i].in_use) return &host->entries[i];
    }
    return NULL;
}

static void gdi_host_ensure_active_target(bs_gdi_window_host_t *host, uint32_t hwnd,
                                          uint32_t width, uint32_t height, int emit_resize) {
    if (!host || !host->disp || hwnd == 0u) return;
    int need_surface = 0;
    int need_dims    = 0;

    bs_lock_lock(&host->lock);
    if (host->active_hwnd != hwnd) {
        host->active_hwnd = hwnd;
        host->active_w    = width;
        host->active_h    = height;
        need_surface      = 1;
        need_dims         = (width > 0u && height > 0u);
    } else if (width > 0u && height > 0u &&
               (host->active_w != width || host->active_h != height)) {
        host->active_w = width;
        host->active_h = height;
        need_dims      = 1;
    }
    bs_lock_unlock(&host->lock);

    if (need_surface && host->disp->on_surface) {
        host->disp->on_surface(host->disp->ctx, hwnd, BS_DISPLAY_FACT_GDI);
    }
    if (need_dims && host->disp->on_swapchain) {
        host->disp->on_swapchain(host->disp->ctx, width, height);
    }
    if (emit_resize && need_dims && host->forge) {
        bs_window_event_t rev = { BS_WINDOW_EVENT_RESIZE, width, height, 0u };
        (void)bs_forge_dispatch_event(host->forge, BS_FORGE_EVENT_WINDOW, &rev, (uint32_t)sizeof(rev));
    }
}

static void gdi_host_on_window_event(void *user_ctx, const bs_surface_window_event_t *ev) {
    bs_gdi_win_entry_t *e = (bs_gdi_win_entry_t *)user_ctx;
    if (!e || !e->host || !e->host->forge || !ev) return;
    bs_gdi_window_host_t *host = e->host;

    uint32_t hwnd = 0u, w = 0u, h = 0u;
    bs_lock_lock(&host->lock);
    if (!e->in_use || e->closing) {
        bs_lock_unlock(&host->lock);
        return;
    }
    hwnd = e->hwnd;
    if (ev->width > 0u && ev->height > 0u) {
        e->width  = ev->width;
        e->height = ev->height;
    }
    w = e->width;
    h = e->height;
    bs_lock_unlock(&host->lock);

    uint32_t win_type = 0u;
    switch (ev->event_type) {
        case BS_SURFACE_WIN_EVENT_RESIZE: win_type = BS_WINDOW_EVENT_RESIZE; break;
        case BS_SURFACE_WIN_EVENT_CLOSE:  win_type = BS_WINDOW_EVENT_CLOSE;  break;
        case BS_SURFACE_WIN_EVENT_FOCUS:  win_type = BS_WINDOW_EVENT_FOCUS;  break;
        default: return;
    }

    gdi_host_ensure_active_target(host, hwnd, w, h, (win_type != BS_WINDOW_EVENT_RESIZE) ? 1 : 0);

    bs_window_event_t fev;
    fev.event_type = win_type;
    fev.w          = w;
    fev.h          = h;
    fev.flags      = ev->flags;
    (void)bs_forge_dispatch_event(host->forge, BS_FORGE_EVENT_WINDOW, &fev, (uint32_t)sizeof(fev));
}

static void gdi_host_on_input_event(void *user_ctx, const bs_surface_input_event_t *ev) {
    bs_gdi_win_entry_t *e = (bs_gdi_win_entry_t *)user_ctx;
    if (!e || !e->host || !e->host->forge || !ev) return;
    bs_gdi_window_host_t *host = e->host;

    uint32_t hwnd = 0u, w = 0u, h = 0u;
    bs_lock_lock(&host->lock);
    if (!e->in_use || e->closing) {
        bs_lock_unlock(&host->lock);
        return;
    }
    hwnd = e->hwnd;
    w    = e->width;
    h    = e->height;
    bs_lock_unlock(&host->lock);

    uint32_t in_type = 0u;
    switch (ev->event_type) {
        case BS_SURFACE_INPUT_KEYDOWN:    in_type = BS_INPUT_EVENT_KEYDOWN;    break;
        case BS_SURFACE_INPUT_KEYUP:      in_type = BS_INPUT_EVENT_KEYUP;      break;
        case BS_SURFACE_INPUT_MOUSEMOVE:  in_type = BS_INPUT_EVENT_MOUSEMOVE;  break;
        case BS_SURFACE_INPUT_MOUSEDOWN:  in_type = BS_INPUT_EVENT_MOUSEDOWN;  break;
        case BS_SURFACE_INPUT_MOUSEUP:    in_type = BS_INPUT_EVENT_MOUSEUP;    break;
        case BS_SURFACE_INPUT_MOUSEWHEEL: in_type = BS_INPUT_EVENT_MOUSEWHEEL; break;
        default: return;
    }

    gdi_host_ensure_active_target(host, hwnd, w, h, 1);

    bs_input_event_t fev;
    fev.event_type = in_type;
    fev.code       = ev->code;
    fev.x          = ev->x;
    fev.y          = ev->y;
    (void)bs_forge_dispatch_event(host->forge, BS_FORGE_EVENT_INPUT, &fev, (uint32_t)sizeof(fev));
}

static void gdi_host_present_sink(void *sink_ctx, uint32_t surface_id, uint32_t hwnd,
                                  uint32_t width, uint32_t height, uint32_t pitch,
                                  const void *bgra_pixels) {
    (void)hwnd;
    bs_gdi_window_host_t *host = (bs_gdi_window_host_t *)sink_ctx;
    if (!host || !bgra_pixels || width == 0u || height == 0u) return;

    bs_gdi_win_entry_t  *held = NULL;
    bs_surface_window_t *win  = NULL;
    bs_lock_lock(&host->lock);
    bs_gdi_win_entry_t *e = find_entry_locked(host, surface_id);
    if (e && e->win) {
        __atomic_fetch_add(&e->win_ops, 1u, __ATOMIC_ACQ_REL);
        held = e;
        win  = e->win;
    }
    bs_lock_unlock(&host->lock);

    if (win) {
        (void)bs_surface_window_present_bgra(win, width, height, pitch, bgra_pixels);
        gdi_host_release_win(host, held);
    }
}

static int map_gdi_rc(int rc) {
    if (rc == P_GDI_OK)          return BS_INGRESS_OK;
    if (rc == P_GDI_ERR_INVALID) return BS_INGRESS_ERR_INVALID;
    if (rc == P_GDI_ERR_FULL)    return BS_INGRESS_ERR_FULL;
    if (rc == P_GDI_ERR_NOMEM)   return BS_INGRESS_ERR_NOMEM;
    return BS_INGRESS_ERR_FAILED;
}

bs_gdi_window_host_t *bs_gdi_window_host_create(bs_forge_t *forge,
                                                p_display_service_v1_t *disp,
                                                p_gdi_service_v1_t *gdi,
                                                uint32_t windowed) {
    if (!gdi || !gdi->surface_create || !gdi->surface_destroy) return NULL;
    bs_mem_t *mem = NULL;
    bs_gdi_window_host_t *host = (bs_gdi_window_host_t *)bs_mem_host_calloc(mem, 1u, sizeof(*host));
    if (!host) return NULL;
    host->mem      = mem;
    host->lock     = (bs_lock_t)BS_LOCK_INIT;
    host->win_ww   = (bs_waitword_t)BS_WAITWORD_INIT;
    host->forge    = forge;
    host->disp     = disp;
    host->gdi      = gdi;
    host->windowed = windowed ? 1u : 0u;
    if (host->windowed) {
        host->app_loop = bs_surface_app_loop_create();
        if (!host->app_loop) {
            bs_mem_host_free(host->mem, host);
            return NULL;
        }
    }
    for (uint32_t i = 0u; i < P_GDI_MAX_SURFACES; i++) {
        host->entries[i].host = host;
    }
    if (gdi->set_present_sink) {
        gdi->set_present_sink(gdi->ctx, gdi_host_present_sink, host);
    }
    return host;
}

void bs_gdi_window_host_destroy(bs_gdi_window_host_t *host) {
    if (!host) return;
    if (host->gdi && host->gdi->set_present_sink) {
        host->gdi->set_present_sink(host->gdi->ctx, NULL, NULL);
    }
    if (host->app_loop) {
        bs_surface_app_loop_cancel_pending(host->app_loop);
    }

    bs_surface_window_t *to_destroy[P_GDI_MAX_SURFACES];
    uint32_t n = 0u;
    bs_lock_lock(&host->lock);
    host->destroying = 1u;
    host->windowed   = 0u;
    int progress;
    do {
        progress = 0;
        for (uint32_t i = 0u; i < P_GDI_MAX_SURFACES; i++) {
            bs_gdi_win_entry_t *e = &host->entries[i];
            if (!e->in_use || e->closing) continue;
            e->closing = 1u;
            progress   = 1;
            (void)gdi_host_dec_visible_locked(host, e);
            if (e->win && n < P_GDI_MAX_SURFACES) {
                to_destroy[n++] = e->win;
                e->win = NULL;
            }
            gdi_host_wait_win_ops_locked(host, e);
        }
    } while (progress);
    bs_lock_unlock(&host->lock);

    for (uint32_t i = 0u; i < n; i++) {
        bs_surface_window_destroy(to_destroy[i]);
    }

    if (host->app_loop) {
        bs_surface_app_loop_destroy(host->app_loop);
        host->app_loop = NULL;
    }

    bs_lock_lock(&host->lock);
    for (uint32_t i = 0u; i < P_GDI_MAX_SURFACES; i++) {
        clear_entry_locked(&host->entries[i]);
    }
    bs_lock_unlock(&host->lock);

    bs_mem_host_free(host->mem, host);
}

int bs_gdi_window_host_create_surface(bs_gdi_window_host_t *host, bs_ingress_gdi_create_t *arg) {
    if (!host || !arg || arg->width == 0u || arg->height == 0u) return BS_INGRESS_ERR_INVALID;

    bs_lock_lock(&host->lock);
    uint32_t dead = host->destroying;
    bs_lock_unlock(&host->lock);
    if (dead) return BS_INGRESS_ERR_INVALID;

    uint32_t sid = 0u;
    int grc = host->gdi->surface_create(host->gdi->ctx, arg->hwnd, arg->width, arg->height, &sid);
    if (grc != P_GDI_OK || sid == 0u) return map_gdi_rc(grc);

    bs_lock_lock(&host->lock);
    if (host->destroying) {
        bs_lock_unlock(&host->lock);
        host->gdi->surface_destroy(host->gdi->ctx, sid);
        return BS_INGRESS_ERR_INVALID;
    }
    bs_gdi_win_entry_t *e = alloc_entry_locked(host);
    if (!e) {
        bs_lock_unlock(&host->lock);
        host->gdi->surface_destroy(host->gdi->ctx, sid);
        return BS_INGRESS_ERR_FULL;
    }
    int vk_claimed        = is_vk_hwnd_locked(host, arg->hwnd);
    uint32_t windowed_now = host->windowed;
    e->host         = host;
    e->in_use       = 1u;
    e->closing      = 0u;
    e->win_draining = 0u;
    e->win_ops      = 0u;
    e->surface_id   = sid;
    e->hwnd         = arg->hwnd;
    e->width        = arg->width;
    e->height       = arg->height;
    e->win          = NULL;
    bs_lock_unlock(&host->lock);

    if (windowed_now && arg->native_window && !vk_claimed) {
        bs_surface_window_create_info_t wci;
        (void)bs_mem_zero(host->mem, &wci, sizeof(wci));
        wci.x               = arg->x;
        wci.y               = arg->y;
        wci.width           = arg->width;
        wci.height          = arg->height;
        wci.visible         = arg->visible ? 1u : 0u;
        wci.title           = arg->title[0] ? arg->title : NULL;
        wci.on_window_event = gdi_host_on_window_event;
        wci.on_input_event  = gdi_host_on_input_event;
        wci.user_ctx        = e;
        bs_surface_window_t *win = bs_surface_window_create(&wci);
        if (!win) {
            bs_lock_lock(&host->lock);
            clear_entry_locked(e);
            bs_lock_unlock(&host->lock);
            host->gdi->surface_destroy(host->gdi->ctx, sid);
            return BS_INGRESS_ERR_FAILED;
        }
        int destroy_late = 0;
        int ensure_loop  = 0;
        bs_surface_app_loop_t *loop = NULL;
        bs_lock_lock(&host->lock);
        if (!e->in_use || e->closing || e->surface_id != sid ||
            host->destroying || !host->windowed || is_vk_hwnd_locked(host, arg->hwnd)) {
            destroy_late = 1;
        } else {
            e->win = win;
            if (arg->visible) {
                e->visible = 1u;
                host->visible_win_count++;
                ensure_loop = 1;
                loop = host->app_loop;
            }
        }
        bs_lock_unlock(&host->lock);
        if (destroy_late) {
            bs_surface_window_destroy(win);
        } else if (ensure_loop && loop) {
            bs_surface_app_loop_ensure(loop);
        }
    }

    arg->out_surface_id = sid;
    return BS_INGRESS_OK;
}

int bs_gdi_window_host_resize_surface(bs_gdi_window_host_t *host, const bs_ingress_gdi_resize_t *arg) {
    if (!host || !host->gdi || !host->gdi->surface_resize ||
        !arg || arg->surface_id == 0u || arg->width == 0u || arg->height == 0u) {
        return BS_INGRESS_ERR_INVALID;
    }
    int grc = host->gdi->surface_resize(host->gdi->ctx, arg->surface_id, arg->width, arg->height);
    if (grc == P_GDI_OK) {
        bs_lock_lock(&host->lock);
        bs_gdi_win_entry_t *e = find_entry_locked(host, arg->surface_id);
        if (e) {
            e->width  = arg->width;
            e->height = arg->height;
        }
        bs_lock_unlock(&host->lock);
    }
    return map_gdi_rc(grc);
}

int bs_gdi_window_host_flush_surface(bs_gdi_window_host_t *host, const bs_ingress_gdi_flush_t *arg) {
    if (!host || !host->gdi || !host->gdi->surface_flush ||
        !arg || arg->surface_id == 0u || !arg->pixels_ptr || arg->byte_len == 0u) {
        return BS_INGRESS_ERR_INVALID;
    }
    p_gdi_flush_desc_t desc;
    (void)bs_mem_zero(host->mem, &desc, sizeof(desc));
    desc.dirty.left   = arg->dirty_left;
    desc.dirty.top    = arg->dirty_top;
    desc.dirty.right  = arg->dirty_right;
    desc.dirty.bottom = arg->dirty_bottom;
    desc.src_width    = arg->src_width;
    desc.src_height   = arg->src_height;
    desc.src_pitch    = arg->src_pitch;
    desc.flags        = arg->flags;

    int grc = host->gdi->surface_flush(host->gdi->ctx, arg->surface_id, &desc,
                                       (const void *)(uintptr_t)arg->pixels_ptr, arg->byte_len);
    return map_gdi_rc(grc);
}

int bs_gdi_window_host_blit_surface(bs_gdi_window_host_t *host, const bs_ingress_gdi_blit_t *arg) {
    if (!host || !host->gdi || !host->gdi->surface_blit ||
        !arg || arg->dst_surface_id == 0u || arg->src_surface_id == 0u) {
        return BS_INGRESS_ERR_INVALID;
    }
    p_gdi_blit_desc_t desc;
    (void)bs_mem_zero(host->mem, &desc, sizeof(desc));
    desc.dst_x       = arg->dst_x;
    desc.dst_y       = arg->dst_y;
    desc.src_x       = arg->src_x;
    desc.src_y       = arg->src_y;
    desc.width       = arg->width;
    desc.height      = arg->height;
    desc.mode        = arg->mode;
    desc.const_alpha = (arg->const_alpha > 255u) ? 255u : (uint8_t)arg->const_alpha;

    int grc = host->gdi->surface_blit(host->gdi->ctx, arg->dst_surface_id, arg->src_surface_id, &desc);
    return map_gdi_rc(grc);
}

int bs_gdi_window_host_set_title(bs_gdi_window_host_t *host, const bs_ingress_gdi_title_t *arg) {
    if (!host || !arg || arg->surface_id == 0u) return BS_INGRESS_ERR_INVALID;

    char safe_title[256];
    (void)bs_mem_copy(host->mem, safe_title, sizeof(safe_title), arg->title, sizeof(safe_title) - 1u);
    safe_title[sizeof(safe_title) - 1u] = '\0';

    bs_gdi_win_entry_t  *held = NULL;
    bs_surface_window_t *win  = NULL;
    int found = 0;
    bs_lock_lock(&host->lock);
    bs_gdi_win_entry_t *e = find_entry_locked(host, arg->surface_id);
    if (e) {
        found = 1;
        if (e->win) {
            __atomic_fetch_add(&e->win_ops, 1u, __ATOMIC_ACQ_REL);
            held = e;
            win  = e->win;
        }
    }
    bs_lock_unlock(&host->lock);

    if (!found) return BS_INGRESS_ERR_INVALID;
    if (!win) return BS_INGRESS_OK;
    int rc = (bs_surface_window_set_title(win, safe_title) == BS_SURFACE_WIN_OK)
        ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
    gdi_host_release_win(host, held);
    return rc;
}

int bs_gdi_window_host_set_frame(bs_gdi_window_host_t *host, const bs_ingress_gdi_frame_t *arg) {
    if (!host || !arg || arg->surface_id == 0u) return BS_INGRESS_ERR_INVALID;

    bs_gdi_win_entry_t    *held = NULL;
    bs_surface_window_t   *win  = NULL;
    bs_surface_app_loop_t *loop = NULL;
    int found        = 0;
    int ensure_loop  = 0;
    int cancel_loop  = 0;
    int vis_delta    = 0;
    uint32_t prev_w  = 0u, prev_h = 0u;
    uint32_t want_vis = arg->visible ? 1u : 0u;
    bs_lock_lock(&host->lock);
    loop = host->app_loop;
    bs_gdi_win_entry_t *e = find_entry_locked(host, arg->surface_id);
    if (e) {
        found  = 1;
        prev_w = e->width;
        prev_h = e->height;
        if (e->win) {
            __atomic_fetch_add(&e->win_ops, 1u, __ATOMIC_ACQ_REL);
            held = e;
            win  = e->win;
            if (want_vis && !e->visible) {
                e->visible = 1u;
                host->visible_win_count++;
                vis_delta   = 1;
                ensure_loop = 1;
            } else if (!want_vis && e->visible) {
                vis_delta = -1;
                if (gdi_host_dec_visible_locked(host, e) == 0u) cancel_loop = 1;
            } else if (want_vis) {
                ensure_loop = 1;
            }
        }
        if (arg->width > 0u && arg->height > 0u) {
            e->width  = arg->width;
            e->height = arg->height;
        }
    }
    bs_lock_unlock(&host->lock);
    if (!found) return BS_INGRESS_ERR_INVALID;
    if (!win) return BS_INGRESS_OK;
    int rc = (bs_surface_window_set_frame(win, arg->x, arg->y, arg->width, arg->height,
                                          arg->visible) == BS_SURFACE_WIN_OK)
        ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
    if (rc != BS_INGRESS_OK) {
        bs_lock_lock(&host->lock);
        if (held->in_use && !held->closing && held->surface_id == arg->surface_id) {
            if (vis_delta > 0 && held->visible) {
                (void)gdi_host_dec_visible_locked(host, held);
            } else if (vis_delta < 0 && !held->visible) {
                held->visible = 1u;
                host->visible_win_count++;
            }
            held->width  = prev_w;
            held->height = prev_h;
        }
        bs_lock_unlock(&host->lock);
    } else if (cancel_loop && loop) {
        bs_surface_app_loop_cancel_pending(loop);
    } else if (ensure_loop && loop) {
        bs_surface_app_loop_ensure(loop);
    }
    gdi_host_release_win(host, held);
    return rc;
}

int bs_gdi_window_host_destroy_surface(bs_gdi_window_host_t *host, const bs_ingress_gdi_destroy_t *arg) {
    if (!host || !arg || arg->surface_id == 0u) return BS_INGRESS_ERR_INVALID;

    bs_gdi_win_entry_t    *closing_entry = NULL;
    bs_surface_window_t   *win           = NULL;
    bs_surface_app_loop_t *loop          = NULL;
    int cancel_loop = 0;
    bs_lock_lock(&host->lock);
    loop = host->app_loop;
    bs_gdi_win_entry_t *e = find_entry_locked(host, arg->surface_id);
    if (e) {
        uint32_t closing_hwnd = e->hwnd;
        e->closing = 1u; /* Keep in_use=1 until bs_surface_window_destroy finishes draining */
        if (e->visible && gdi_host_dec_visible_locked(host, e) == 0u) {
            cancel_loop = 1;
        }
        if (host->active_hwnd == closing_hwnd) {
            host->active_hwnd = 0u;
            host->active_w    = 0u;
            host->active_h    = 0u;
        }
        win    = e->win;
        e->win = NULL;
        gdi_host_wait_win_ops_locked(host, e);
        closing_entry = e;
    }
    bs_lock_unlock(&host->lock);

    if (cancel_loop && loop) {
        bs_surface_app_loop_cancel_pending(loop);
    }
    if (win) bs_surface_window_destroy(win);

    if (closing_entry) {
        bs_lock_lock(&host->lock);
        clear_entry_locked(closing_entry);
        bs_lock_unlock(&host->lock);
    }
    int grc = host->gdi->surface_destroy(host->gdi->ctx, arg->surface_id);
    return map_gdi_rc(grc);
}

int bs_gdi_window_host_get_info(bs_gdi_window_host_t *host, bs_ingress_gdi_info_t *arg) {
    if (!host || !host->gdi || !host->gdi->surface_get_info || !arg || arg->surface_id == 0u) {
        return BS_INGRESS_ERR_INVALID;
    }
    p_gdi_surface_info_t info;
    (void)bs_mem_zero(host->mem, &info, sizeof(info));
    int grc = host->gdi->surface_get_info(host->gdi->ctx, arg->surface_id, &info);
    if (grc != P_GDI_OK) return map_gdi_rc(grc);
    arg->out_hwnd        = info.hwnd;
    arg->out_width       = info.width;
    arg->out_height      = info.height;
    arg->out_tex_id      = info.tex_id.raw;
    arg->out_flush_count = info.flush_count;
    return BS_INGRESS_OK;
}

void bs_gdi_window_host_claim_vk_hwnd(bs_gdi_window_host_t *host, uint32_t hwnd) {
    if (!host || hwnd == 0u) return;

    bs_surface_window_t   *to_destroy[P_GDI_MAX_SURFACES];
    bs_surface_app_loop_t *loop = NULL;
    uint32_t n = 0u;
    int cancel_loop = 0;

    bs_lock_lock(&host->lock);
    loop = host->app_loop;
    if (!is_vk_hwnd_locked(host, hwnd)) {
        if (host->vk_hwnd_count < P_GDI_MAX_SURFACES) {
            host->vk_hwnds[host->vk_hwnd_count++] = hwnd;
        } else {
            host->vk_hwnds[host->vk_hwnd_next] = hwnd;
            host->vk_hwnd_next = (host->vk_hwnd_next + 1u) % P_GDI_MAX_SURFACES;
        }
    }
    if (host->active_hwnd == hwnd) {
        host->active_hwnd = 0u;
        host->active_w    = 0u;
        host->active_h    = 0u;
    }
    int progress;
    do {
        progress = 0;
        for (uint32_t i = 0u; i < P_GDI_MAX_SURFACES; i++) {
            bs_gdi_win_entry_t *e = &host->entries[i];
            if (e->in_use && !e->closing && e->hwnd == hwnd && e->win) {
                progress = 1;
                if (e->visible && gdi_host_dec_visible_locked(host, e) == 0u) {
                    cancel_loop = 1;
                }
                if (n < P_GDI_MAX_SURFACES) to_destroy[n++] = e->win;
                e->win          = NULL;
                e->win_draining = 1u;
                gdi_host_wait_win_ops_locked(host, e);
                e->win_draining = 0u;
            }
        }
    } while (progress);
    bs_lock_unlock(&host->lock);

    if (cancel_loop && loop) {
        bs_surface_app_loop_cancel_pending(loop);
    }
    for (uint32_t i = 0u; i < n; i++) {
        bs_surface_window_destroy(to_destroy[i]);
    }
}

int bs_gdi_window_host_set_windowed(bs_gdi_window_host_t *host, uint32_t windowed) {
    if (!host) return BS_INGRESS_ERR_INVALID;
    uint32_t want = windowed ? 1u : 0u;
    if (want) {
        bs_lock_lock(&host->lock);
        if (host->destroying) {
            bs_lock_unlock(&host->lock);
            return BS_INGRESS_ERR_INVALID;
        }
        if (host->app_loop) {
            host->windowed = 1u;
            bs_lock_unlock(&host->lock);
            return BS_INGRESS_OK;
        }
        bs_lock_unlock(&host->lock);

        bs_surface_app_loop_t *created = bs_surface_app_loop_create();
        if (!created) return BS_INGRESS_ERR_NOMEM;

        bs_lock_lock(&host->lock);
        if (host->destroying) {
            bs_lock_unlock(&host->lock);
            bs_surface_app_loop_destroy(created);
            return BS_INGRESS_ERR_INVALID;
        }
        if (!host->app_loop) {
            host->app_loop = created;
            created        = NULL;
        }
        host->windowed = 1u;
        bs_lock_unlock(&host->lock);
        if (created) bs_surface_app_loop_destroy(created);
        return BS_INGRESS_OK;
    }

    bs_surface_window_t   *to_destroy[P_GDI_MAX_SURFACES];
    bs_surface_app_loop_t *loop = NULL;
    uint32_t n = 0u;

    bs_lock_lock(&host->lock);
    host->windowed = 0u;
    loop           = host->app_loop;
    int progress;
    do {
        progress = 0;
        for (uint32_t i = 0u; i < P_GDI_MAX_SURFACES && host->windowed == 0u; i++) {
            bs_gdi_win_entry_t *e = &host->entries[i];
            if (e->in_use && !e->closing && e->win) {
                progress = 1;
                (void)gdi_host_dec_visible_locked(host, e);
                if (n < P_GDI_MAX_SURFACES) to_destroy[n++] = e->win;
                e->win          = NULL;
                e->win_draining = 1u;
                gdi_host_wait_win_ops_locked(host, e);
                e->win_draining = 0u;
            }
        }
    } while (progress && host->windowed == 0u);
    bs_lock_unlock(&host->lock);

    if (loop) bs_surface_app_loop_cancel_pending(loop);
    for (uint32_t i = 0u; i < n; i++) {
        bs_surface_window_destroy(to_destroy[i]);
    }
    return BS_INGRESS_OK;
}
