/*
 * Blacksmith/shopkeep/ingress/src/bs_shopkeep_ingress.c
 * Encapsulated Blacksmith C2 Runtime & FEX/Wine Ingress Orchestrator.
 *
 * Boots and wires:
 *   bs_window (optional Thread-0 AppKit NSWindow + CAMetalLayer)
 *   bs_core   (standalone pure-C11 Metal 4 HAL + parallel encoders)
 *   bs_forge  (host + P-core async worker pool)
 *   display.v1 + gdi.v1 + overlay.v1 + generic "guest.rpc.<name>" channels
 *   (discovered strictly through bs_host_resolve_capability / lookup_service)
 *
 * ZERO legacy Port, Store, Ring A/B, or bs_m*.bin transport. ZERO mutable globals.
 */
#include "bs_shopkeep_ingress.h"

#include "bs_core.h"
#include "bs_bellows_futex.h"
#include "bs_bellows_lock.h"
#include "bs_bellows_mem_ops.h"
#include "bs_forge.h"
#include "bs_shopkeep_host.h"
#include "bs_abi_guest_rpc.h"
#include "bs_abi_patron_services.h"
#include "bs_shopkeep_gdi_window.h"
#include "bs_abi_polish_types.h"
#include "bs_smelter.h"
#include "bs_forge_frame_contract.h"
#include "bs_forge_polish_contract.h"
#include "bs_forge_sync_contract.h"
#include "bs_nibbler.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BS_INGRESS_CMD_RING_CAP          2048u
#define BS_INGRESS_PRESENT_ACTIVE_NS     250000000ull /* 250 ms: actively presenting game frames */
#define BS_INGRESS_IDLE_MOVE_COALESCE_NS 16000000ull  /* 16 ms (~60 Hz) fallback when not presenting */

typedef struct ingress_patron_channel {
    uint32_t                ready; /* atomic: 1 once bound & safe for lock-free O(1) dispatch */
    uint32_t                abi_version;
    char                    cap_name[BS_INGRESS_PATRON_CAP_MAX];
    void                   *ctx;
    bs_guest_rpc_call_fn_t  call;
    bs_guest_rpc_batch_fn_t exec_batch;
} ingress_patron_channel_t;

_Static_assert(BS_INGRESS_CURSOR_MAX_DIM                == BS_CURSOR_MAX_DIM,                "cursor max dim parity");
_Static_assert((uint32_t)BS_INGRESS_CURSOR_MODE_HIDDEN == (uint32_t)BS_CURSOR_MODE_HIDDEN, "cursor mode HIDDEN parity");
_Static_assert((uint32_t)BS_INGRESS_CURSOR_MODE_CUSTOM == (uint32_t)BS_CURSOR_MODE_CUSTOM, "cursor mode CUSTOM parity");
_Static_assert((uint32_t)BS_INGRESS_CURSOR_MODE_SYSTEM == (uint32_t)BS_CURSOR_MODE_SYSTEM, "cursor mode SYSTEM parity");
_Static_assert((uint32_t)BS_INGRESS_CURSOR_CLIP_NONE   == (uint32_t)BS_CURSOR_CLIP_NONE,   "cursor clip NONE parity");
_Static_assert((uint32_t)BS_INGRESS_CURSOR_CLIP_WINDOW == (uint32_t)BS_CURSOR_CLIP_WINDOW, "cursor clip WINDOW parity");
_Static_assert((uint32_t)BS_INGRESS_CURSOR_CLIP_LOCK   == (uint32_t)BS_CURSOR_CLIP_LOCK,   "cursor clip LOCK parity");

struct bs_ingress_rt {
    bs_mem_t                          *host_mem;
    bs_host_t                         *host;
    bs_nibbler_t                      *nibbler;
    const bs_host_window_service_v1_t *win_svc;
    bs_core_t                         *core;
    const bs_forge_sync_service_v1_t   *sync_svc;
    const bs_forge_polish_service_v1_t *polish_svc;
    const bs_forge_frame_service_v1_t  *frame_svc;
    bs_forge_t                         *forge;
    p_display_service_v1_t            *disp;
    p_gdi_service_v1_t                *gdi;
    bs_gdi_window_host_t               *gdi_host;

    /* Per-instance Win32 display command queue (replaces legacy Ring B) */
    bs_lock_t                          cmd_lock;
    bs_waitword_t                      cmd_ww;
    bs_waitword_t                      wake_cb_ww;
    uint32_t                           wake_cb_inflight;
    uint64_t                           cmd_event_seq;
    uint64_t                           cmd_ring_drops;
    uint32_t                           ring_drop_logged;
    uint32_t                           gdi_windowed;
    uint64_t                           last_present_ns;
    uint64_t                           abs_move_last_wake_ns;
    int                                abs_move_sent_this_frame;
    int                                abs_move_pending;
    int                                cmd_wake_pending;
    int                                cmd_stop;
    bs_ingress_cmd_wake_cb_t           cmd_wake_cb;
    void                              *cmd_wake_ctx;
    bs_display_cmd_t                   cmd_ring[BS_INGRESS_CMD_RING_CAP];
    uint32_t                           cmd_head;
    uint32_t                           cmd_tail;
    uint32_t                           cmd_count;

    /* Bind-once O(1) generic Patron Guest RPC channel table */
    bs_lock_t                          patron_ch_lock;
    ingress_patron_channel_t           patron_channels[BS_INGRESS_MAX_PATRON_CHANNELS];

    uint32_t                           last_sdl_relative;
    uint32_t                           missing_cap_logged;
};

enum ingress_missing_cap_bit {
    INGRESS_MCAP_DISPLAY = 1u << 1,
    INGRESS_MCAP_GDI     = 1u << 2,
    INGRESS_MCAP_OVERLAY = 1u << 3,
    INGRESS_MCAP_PATRON  = 1u << 4,
};

static int ingress_missing_cap(bs_ingress_rt_t *rt, uint32_t bit,
                               const char *cap_name, uint32_t op_tag) {
    if (rt && rt->nibbler) {
        uint32_t prev = __atomic_fetch_or(&rt->missing_cap_logged, bit, __ATOMIC_RELAXED);
        if ((prev & bit) == 0u) {
            bs_nibbler_fault(rt->nibbler, "shopkeep.ingress", BS_NIB_LEVEL_ERROR,
                             "missing_patron_capability", cap_name, op_tag, bit,
                             BS_NIB_FMT_U32, "ingress_op", op_tag);
        }
    }
    return BS_INGRESS_ERR_MISSING_CAP;
}

static int ingress_wake_cb_idle_pred(void *p) {
    const bs_ingress_rt_t *rt = (const bs_ingress_rt_t *)p;
    return (__atomic_load_n(&rt->wake_cb_inflight, __ATOMIC_ACQUIRE) == 0u) ? 1 : 0;
}

static void ingress_cmd_signal_event(bs_ingress_rt_t *rt) {
    __atomic_fetch_add(&rt->cmd_event_seq, 1ull, __ATOMIC_RELEASE);
    bs_waitword_wake_all(&rt->cmd_ww);
    bs_lock_lock(&rt->cmd_lock);
    bs_ingress_cmd_wake_cb_t cb  = rt->cmd_wake_cb;
    void                    *ctx = rt->cmd_wake_ctx;
    if (cb) __atomic_fetch_add(&rt->wake_cb_inflight, 1u, __ATOMIC_ACQ_REL);
    bs_lock_unlock(&rt->cmd_lock);
    if (cb) {
        cb(ctx);
        if (__atomic_sub_fetch(&rt->wake_cb_inflight, 1u, __ATOMIC_ACQ_REL) == 0u) {
            bs_waitword_wake_all(&rt->wake_cb_ww);
        }
    }
}

static int ingress_is_presenting_locked(const bs_ingress_rt_t *rt, uint64_t now_ns) {
    return (rt->last_present_ns != 0ull && now_ns >= rt->last_present_ns &&
            (now_ns - rt->last_present_ns) < BS_INGRESS_PRESENT_ACTIVE_NS) ? 1 : 0;
}

static void ingress_on_post_event(void *user_ctx, uint32_t event_kind,
                                  const void *body, uint32_t len, int dispatch_rc) {
    bs_ingress_rt_t *rt = (bs_ingress_rt_t *)user_ctx;
    if (!rt || __atomic_load_n(&rt->cmd_stop, __ATOMIC_ACQUIRE) != 0) return;
    if (event_kind == BS_FORGE_EVENT_WINDOW) {
        bs_lock_lock(&rt->cmd_lock);
        rt->abs_move_pending = 0;
        bs_lock_unlock(&rt->cmd_lock);
        ingress_cmd_signal_event(rt);
        return;
    }
    if (event_kind != BS_FORGE_EVENT_INPUT || dispatch_rc == BS_FORGE_CONSUMED ||
        !body || len < (uint32_t)sizeof(bs_input_event_t)) {
        return;
    }
    const bs_input_event_t *ev = (const bs_input_event_t *)body;
    if (ev->event_type == BS_INPUT_EVENT_MOUSEMOVE) {
        /* While actively presenting, deliver at most 1 abs MOUSEMOVE per rendered frame
         * (0 ms latency on first move after idle/present; tail flushed on next on_present).
         * When not presenting (static GDI/menu), coalesce to ~60 Hz (16 ms). */
        int wake = 0;
        uint64_t now_ns = bs_forge_now_ns();
        bs_lock_lock(&rt->cmd_lock);
        if (ingress_is_presenting_locked(rt, now_ns)) {
            if (!rt->abs_move_sent_this_frame) {
                rt->abs_move_sent_this_frame = 1;
                rt->abs_move_last_wake_ns    = now_ns;
                rt->abs_move_pending         = 0;
                wake = 1;
            } else {
                rt->abs_move_pending = 1;
            }
        } else if (rt->abs_move_last_wake_ns == 0ull ||
                   now_ns >= rt->abs_move_last_wake_ns + BS_INGRESS_IDLE_MOVE_COALESCE_NS) {
            rt->abs_move_last_wake_ns = now_ns;
            rt->abs_move_pending      = 0;
            wake = 1;
        } else {
            rt->abs_move_pending = 1;
        }
        bs_lock_unlock(&rt->cmd_lock);
        if (wake) ingress_cmd_signal_event(rt);
    } else {
        bs_lock_lock(&rt->cmd_lock);
        rt->abs_move_pending = 0;
        bs_lock_unlock(&rt->cmd_lock);
        ingress_cmd_signal_event(rt);
    }
}

static void ingress_disp_cmd_sink(void *sink_ctx, const bs_display_cmd_t *cmd) {
    bs_ingress_rt_t *rt = (bs_ingress_rt_t *)sink_ctx;
    if (!rt || !cmd || __atomic_load_n(&rt->cmd_stop, __ATOMIC_ACQUIRE) != 0) return;
    int dropped = 0;
    bs_lock_lock(&rt->cmd_lock);
    if (rt->cmd_count < BS_INGRESS_CMD_RING_CAP) {
        rt->cmd_ring[rt->cmd_tail] = *cmd;
        rt->cmd_tail = (rt->cmd_tail + 1u) % BS_INGRESS_CMD_RING_CAP;
        rt->cmd_count++;
    } else {
        dropped = 1;
    }
    bs_lock_unlock(&rt->cmd_lock);
    if (dropped) {
        uint64_t total = __atomic_add_fetch(&rt->cmd_ring_drops, 1ull, __ATOMIC_RELAXED);
        if (rt->nibbler && __atomic_exchange_n(&rt->ring_drop_logged, 1u, __ATOMIC_RELAXED) == 0u) {
            bs_nibbler_fault(rt->nibbler, "shopkeep.ingress", BS_NIB_LEVEL_WARN,
                             "cmd_ring_overflow", __func__, (uint32_t)BS_INGRESS_CMD_RING_CAP,
                             (uint32_t)total, BS_NIB_FMT_U32, "cmd_op", cmd->op);
        }
    }
    ingress_cmd_signal_event(rt);
}

static void *ingress_resolve_provider(bs_host_t *host, uint32_t domain,
                                      const char *cap_name, const char *fallback_svc) {
    if (!host) return NULL;
    bs_cap_info_v1_t info;
    if (cap_name && bs_host_resolve_capability(host, domain, cap_name, &info) == BS_FORGE_OK &&
        info.service_ptr) {
        return info.service_ptr;
    }
    return fallback_svc ? bs_host_lookup_service(host, fallback_svc) : NULL;
}

static const p_overlay_service_v1_t *ingress_overlay(bs_ingress_rt_t *rt) {
    return rt ? (const p_overlay_service_v1_t *)ingress_resolve_provider(
                    rt->host, BS_CAP_DOMAIN_FEATURE, "feature.overlay", P_OVERLAY_SERVICE_NAME) : NULL;
}

bs_ingress_rt_t *bs_ingress_rt_create(const bs_ingress_create_info_t *info) {
    bs_ingress_create_info_t cfg;
    if (info) cfg = *info;
    else (void)bs_mem_zero(NULL, &cfg, sizeof(cfg));
    if (cfg.abi_version != 0u && cfg.abi_version != BS_INGRESS_ABI_VERSION) return NULL;

    bs_mem_t *host_mem = NULL;
    bs_ingress_rt_t *rt = (bs_ingress_rt_t *)bs_mem_host_calloc(host_mem, 1u, sizeof(*rt));
    if (!rt) return NULL;
    rt->host_mem          = host_mem;
    rt->cmd_lock          = (bs_lock_t)BS_LOCK_INIT;
    rt->cmd_ww            = (bs_waitword_t)BS_WAITWORD_INIT;
    rt->wake_cb_ww        = (bs_waitword_t)BS_WAITWORD_INIT;
    rt->patron_ch_lock    = (bs_lock_t)BS_LOCK_INIT;
    rt->gdi_windowed      = (cfg.windowed == BS_INGRESS_WINDOW_GDI_ONLY) ? 1u : 0u;
    rt->last_sdl_relative = BS_DISPLAY_SDL_REL_UNKNOWN;

    bs_host_create_info_t hci;
    (void)bs_mem_zero(rt->host_mem, &hci, sizeof(hci));
    hci.size                           = (uint32_t)sizeof(hci);
    hci.abi_version                    = BS_HOST_ABI_VERSION;
    hci.width                          = cfg.width;
    hci.height                         = cfg.height;
    hci.window_mode                    = (cfg.windowed == BS_INGRESS_WINDOW_FULL)
                                             ? BS_HOST_WINDOW_FULL : BS_HOST_WINDOW_HEADLESS;
    hci.start_fullscreen               = cfg.start_fullscreen;
    hci.disable_vsync                  = cfg.disable_vsync;
    hci.enable_profile                 = cfg.enable_profile;
    hci.async_workers                  = cfg.async_workers;
    hci.uma_pool_bytes                 = cfg.uma_pool_bytes;
    hci.external_uma_pool              = cfg.external_uma_pool;
    hci.enable_steam_overlay_isolation = 1u;
    const char *env_game               = bs_forge_env_path("BLACKSMITH_GAME_NAME");
    hci.window_title                   = (cfg.window_title && cfg.window_title[0])
                                             ? cfg.window_title : env_game;
    hci.renderer_tag                   = NULL;
    hci.display_state_path             = cfg.display_state_path;
    hci.pso_cache_path                 = cfg.pso_cache_path;
    hci.pso_cache_epoch                = BS_SMELTER_CACHE_EPOCH;
    hci.on_post_event                  = ingress_on_post_event;
    hci.event_user_ctx                 = rt;
    rt->host = bs_host_create(&hci);
    if (!rt->host) goto fail;

    rt->forge       = bs_host_get_forge(rt->host);
    rt->core        = bs_host_get_core(rt->host);
    rt->nibbler     = bs_host_get_nibbler(rt->host);
    rt->sync_svc    = (const bs_forge_sync_service_v1_t *)bs_host_lookup_service(
        rt->host, BS_FORGE_SERVICE_SYNC_V1);
    rt->polish_svc  = (const bs_forge_polish_service_v1_t *)bs_host_lookup_service(
        rt->host, BS_FORGE_SERVICE_POLISH_V1);
    rt->frame_svc   = (const bs_forge_frame_service_v1_t *)bs_host_lookup_service(
        rt->host, BS_FORGE_SERVICE_FRAME_V1);
    rt->win_svc     = (const bs_host_window_service_v1_t *)bs_host_lookup_service(
        rt->host, BS_HOST_SERVICE_WINDOW_V1);

    /* Resolve optional dynamically-loaded Patrons (0 Patrons is a valid boot state). */
    rt->disp = (p_display_service_v1_t *)ingress_resolve_provider(
        rt->host, BS_CAP_DOMAIN_DRIVER, "driver.display", P_DISPLAY_SERVICE_NAME);
    rt->gdi  = (p_gdi_service_v1_t *)ingress_resolve_provider(
        rt->host, BS_CAP_DOMAIN_DRIVER, "driver.gdi", P_GDI_SERVICE_NAME);

    if (rt->disp && rt->gdi) {
        rt->gdi_host = bs_gdi_window_host_create(rt->forge, rt->disp, rt->gdi,
                                                 cfg.windowed == BS_INGRESS_WINDOW_GDI_ONLY ? 1u : 0u);
        if (!rt->gdi_host) goto fail;
    }

    if (rt->disp && rt->disp->set_cmd_sink) {
        rt->disp->set_cmd_sink(rt->disp->ctx, ingress_disp_cmd_sink, rt);
    }
    bs_host_ensure_app_loop(rt->host);
    return rt;

fail:
    bs_ingress_rt_destroy(rt);
    return NULL;
}

int bs_ingress_rt_upgrade(bs_ingress_rt_t *rt, const bs_ingress_create_info_t *info) {
    if (!rt || !rt->host || !info) return BS_INGRESS_ERR_INVALID;
    if (info->abi_version != 0u && info->abi_version != BS_INGRESS_ABI_VERSION) {
        return BS_INGRESS_ERR_INVALID;
    }

    if (info->windowed == BS_INGRESS_WINDOW_FULL) {
        uint32_t prev_gdi_win = __atomic_load_n(&rt->gdi_windowed, __ATOMIC_ACQUIRE);
        if (rt->gdi_host) {
            (void)bs_gdi_window_host_set_windowed(rt->gdi_host, 0u);
            __atomic_store_n(&rt->gdi_windowed, 0u, __ATOMIC_RELEASE);
        }
        bs_host_create_info_t hci;
        (void)bs_mem_zero(rt->host_mem, &hci, sizeof(hci));
        hci.size                           = (uint32_t)sizeof(hci);
        hci.abi_version                    = BS_HOST_ABI_VERSION;
        hci.width                          = info->width;
        hci.height                         = info->height;
        hci.window_mode                    = BS_HOST_WINDOW_FULL;
        hci.start_fullscreen               = info->start_fullscreen;
        hci.disable_vsync                  = info->disable_vsync;
        hci.enable_steam_overlay_isolation = 1u;
        const char *env_game               = bs_forge_env_path("BLACKSMITH_GAME_NAME");
        hci.window_title                   = (info->window_title && info->window_title[0])
                                                 ? info->window_title : env_game;
        hci.renderer_tag                   = NULL;
        hci.display_state_path             = info->display_state_path;
        if (bs_host_enable_window(rt->host, &hci) != BS_FORGE_OK) {
            if (prev_gdi_win && rt->gdi_host &&
                bs_gdi_window_host_set_windowed(rt->gdi_host, 1u) == BS_INGRESS_OK) {
                __atomic_store_n(&rt->gdi_windowed, 1u, __ATOMIC_RELEASE);
            }
            return BS_INGRESS_ERR_FAILED;
        }
    } else if (info->windowed == BS_INGRESS_WINDOW_GDI_ONLY) {
        int has_full_win = (rt->win_svc && rt->win_svc->has_window &&
                            rt->win_svc->has_window(rt->win_svc->ctx)) ? 1 : 0;
        if (!has_full_win && rt->gdi_host) {
            int grc = bs_gdi_window_host_set_windowed(rt->gdi_host, 1u);
            if (grc != BS_INGRESS_OK) return grc;
            __atomic_store_n(&rt->gdi_windowed, 1u, __ATOMIC_RELEASE);
        }
    }

    if (info->external_uma_pool != NULL) {
        uint32_t cur_bytes = 0u;
        if (!bs_host_get_uma_pool(rt->host, &cur_bytes) || cur_bytes == 0u) {
            if (bs_host_set_external_uma_pool(rt->host, info->external_uma_pool,
                                              info->uma_pool_bytes) != BS_FORGE_OK) {
                return BS_INGRESS_ERR_INVALID;
            }
        }
    } else if (info->uma_pool_bytes > 0u) {
        if (bs_host_ensure_uma_pool(rt->host, info->uma_pool_bytes) != BS_FORGE_OK) {
            return BS_INGRESS_ERR_NOMEM;
        }
    }
    return BS_INGRESS_OK;
}

/*
 * Reverse dependency teardown DAG:
 *   1. Fence & detach all live callback sinks (tearing_down=1, hotkey_cb=NULL,
 *      disp cmd_sink=NULL, bs_core_request_stop) and drain in-flight callbacks.
 *   2. gdi_host  (detaches gdi present sink & drains GDI NSWindows while forge/gdi alive).
 *   3. forge     (shuts down dynamically loaded Patrons while core & bs_mem alive).
 *   4. hud       (destroys HUD overlay slot while win & core alive).
 *   5. core      (drains GPU/GCD queues & releases metal_layer while win alive).
 *   6. win       (destroys steam overlay + NSWindow + Thread-0 & raw_mouse while rt alive).
 *   7. rt        (frees host struct & host_mem after all callback threads are joined).
 */
void bs_ingress_rt_set_cmd_wake_cb(bs_ingress_rt_t *rt, bs_ingress_cmd_wake_cb_t cb, void *user_ctx) {
    if (!rt) return;
    bs_lock_lock(&rt->cmd_lock);
    int had_prev     = (rt->cmd_wake_cb != NULL) ? 1 : 0;
    rt->cmd_wake_cb  = cb;
    rt->cmd_wake_ctx = cb ? user_ctx : NULL;
    bs_lock_unlock(&rt->cmd_lock);
    if (had_prev) {
        (void)bs_waitword_wait(&rt->wake_cb_ww, ingress_wake_cb_idle_pred, rt, BS_FUTEX_INFINITE);
    }
}

static void ingress_fence_callbacks(bs_ingress_rt_t *rt, uint32_t cb_wait_ms) {
    __atomic_store_n(&rt->cmd_stop, 1, __ATOMIC_RELEASE);
    bs_lock_lock(&rt->cmd_lock);
    rt->cmd_wake_cb  = NULL;
    rt->cmd_wake_ctx = NULL;
    bs_lock_unlock(&rt->cmd_lock);
    bs_waitword_wake_all(&rt->cmd_ww);
    if (rt->disp && rt->disp->set_cmd_sink) {
        rt->disp->set_cmd_sink(rt->disp->ctx, NULL, NULL);
    }
    if (rt->host) {
        bs_host_fence_callbacks(rt->host, cb_wait_ms);
    }
    (void)bs_waitword_wait(&rt->wake_cb_ww, ingress_wake_cb_idle_pred, rt, cb_wait_ms);
}

static void ingress_clear_cached_ptrs(bs_ingress_rt_t *rt) {
    bs_lock_lock(&rt->patron_ch_lock);
    for (uint32_t i = 0u; i < BS_INGRESS_MAX_PATRON_CHANNELS; i++) {
        __atomic_store_n(&rt->patron_channels[i].ready, 0u, __ATOMIC_RELEASE);
        rt->patron_channels[i].ctx         = NULL;
        rt->patron_channels[i].call        = NULL;
        rt->patron_channels[i].exec_batch  = NULL;
        rt->patron_channels[i].abi_version = 0u;
        rt->patron_channels[i].cap_name[0] = '\0';
    }
    bs_lock_unlock(&rt->patron_ch_lock);
    rt->nibbler    = NULL;
    rt->forge      = NULL;
    rt->core       = NULL;
    rt->sync_svc   = NULL;
    rt->polish_svc = NULL;
    rt->frame_svc  = NULL;
    rt->win_svc    = NULL;
    rt->gdi        = NULL;
    rt->disp       = NULL;
}

void bs_ingress_rt_destroy(bs_ingress_rt_t *rt) {
    if (!rt) return;

    ingress_fence_callbacks(rt, BS_FUTEX_INFINITE);

    if (rt->gdi_host) {
        bs_gdi_window_host_destroy(rt->gdi_host);
        rt->gdi_host = NULL;
    }

    ingress_clear_cached_ptrs(rt);
    if (rt->host) {
        bs_host_destroy(rt->host);
        rt->host = NULL;
    }
    bs_mem_host_free(rt->host_mem, rt);
}

/* Safe process-exit fallback when Thread 0's CFRunLoop is already gone: flushes
 * Forge subsystems and Metal 4 GPU/PSO caches without touching AppKit off Thread 0. */
void bs_ingress_rt_shutdown_non_appkit(bs_ingress_rt_t *rt) {
    if (!rt) return;

    ingress_fence_callbacks(rt, 250u);
    if (rt->gdi && rt->gdi->set_present_sink) {
        rt->gdi->set_present_sink(rt->gdi->ctx, NULL, NULL);
    }
    ingress_clear_cached_ptrs(rt);
    if (rt->host) {
        bs_host_shutdown_non_appkit(rt->host);
    }
}

static uint32_t ingress_drain_cmds_now(bs_ingress_rt_t *rt, bs_display_cmd_t *dst,
                                       uint32_t max_cmds, int force_flush) {
    int do_flush = force_flush;
    if (!do_flush) {
        bs_lock_lock(&rt->cmd_lock);
        do_flush = (rt->abs_move_pending == 0) ? 1 : 0;
        bs_lock_unlock(&rt->cmd_lock);
    }
    if (do_flush && rt->disp && rt->disp->flush) {
        rt->disp->flush(rt->disp->ctx);
    }
    uint32_t drained = 0u;
    bs_lock_lock(&rt->cmd_lock);
    if (do_flush && rt->abs_move_pending) {
        rt->abs_move_pending      = 0;
        rt->abs_move_last_wake_ns = bs_forge_now_ns();
    }
    while (drained < max_cmds && rt->cmd_count > 0u) {
        dst[drained++] = rt->cmd_ring[rt->cmd_head];
        rt->cmd_head = (rt->cmd_head + 1u) % BS_INGRESS_CMD_RING_CAP;
        rt->cmd_count--;
    }
    bs_lock_unlock(&rt->cmd_lock);
    return drained;
}

/* Compute optional trailing coalesce timeout for buffered absolute moves.
 * Returns: 1 = flush immediately (tail move ready), 0 = sleep (out_coal_ms > 0 if paced). */
static int ingress_abs_move_wait_state(bs_ingress_rt_t *rt, uint32_t *out_coal_ms) {
    *out_coal_ms = 0u;
    int flush_now = 0;
    uint64_t now_ns = bs_forge_now_ns();
    bs_lock_lock(&rt->cmd_lock);
    if (ingress_is_presenting_locked(rt, now_ns)) {
        if (rt->abs_move_pending != 0) {
            /* Watchdog only: if game stops presenting mid-motion, flush tail move cleanly. */
            uint64_t rem_ns = (rt->last_present_ns + BS_INGRESS_PRESENT_ACTIVE_NS) - now_ns;
            uint32_t ms = (uint32_t)((rem_ns + 999999ull) / 1000000ull);
            *out_coal_ms = (ms > 0u) ? ms : 1u;
        }
    } else if (rt->abs_move_last_wake_ns != 0ull &&
               now_ns < rt->abs_move_last_wake_ns + BS_INGRESS_IDLE_MOVE_COALESCE_NS) {
        uint64_t rem_ns = (rt->abs_move_last_wake_ns + BS_INGRESS_IDLE_MOVE_COALESCE_NS) - now_ns;
        uint32_t ms = (uint32_t)((rem_ns + 999999ull) / 1000000ull);
        *out_coal_ms = (ms > 0u) ? ms : 1u;
    } else if (rt->abs_move_pending != 0) {
        rt->abs_move_pending      = 0;
        rt->abs_move_last_wake_ns = now_ns;
        flush_now = 1;
    } else {
        /* Idle: clear last_wake so the very next MOUSEMOVE wakes immediately with 0 ms latency. */
        rt->abs_move_last_wake_ns    = 0ull;
        rt->abs_move_sent_this_frame = 0;
    }
    bs_lock_unlock(&rt->cmd_lock);
    return flush_now;
}

typedef struct ingress_cmd_pred_ctx {
    bs_ingress_rt_t *rt;
    uint64_t         seen_seq;
} ingress_cmd_pred_ctx_t;

static int ingress_cmd_wait_pred(void *ctx) {
    const ingress_cmd_pred_ctx_t *p = (const ingress_cmd_pred_ctx_t *)ctx;
    return (__atomic_load_n(&p->rt->cmd_event_seq, __ATOMIC_ACQUIRE) != p->seen_seq) ||
           (__atomic_load_n(&p->rt->cmd_wake_pending, __ATOMIC_ACQUIRE) != 0) ||
           (__atomic_load_n(&p->rt->cmd_stop, __ATOMIC_ACQUIRE) != 0);
}

static uint32_t ingress_disp_wait_cmds(bs_ingress_rt_t *rt, bs_display_cmd_t *dst,
                                       uint32_t max_cmds, uint32_t timeout_ms) {
    int infinite = (timeout_ms == BS_FUTEX_INFINITE);
    uint64_t deadline_ms = (!infinite && timeout_ms > 0u) ? (bs_forge_now_ms() + (uint64_t)timeout_ms) : 0ull;
    for (;;) {
        uint64_t seen_seq = __atomic_load_n(&rt->cmd_event_seq, __ATOMIC_ACQUIRE);
        uint32_t drained = ingress_drain_cmds_now(rt, dst, max_cmds, 0);
        if (drained > 0u) return drained;
        if (__atomic_load_n(&rt->cmd_stop, __ATOMIC_ACQUIRE) != 0) return 0u;
        if (__atomic_exchange_n(&rt->cmd_wake_pending, 0, __ATOMIC_ACQ_REL) != 0) return 0u;
        if (!infinite && timeout_ms == 0u) return 0u;

        uint32_t coal_ms = 0u;
        if (ingress_abs_move_wait_state(rt, &coal_ms)) {
            uint32_t td = ingress_drain_cmds_now(rt, dst, max_cmds, 1);
            if (td > 0u) return td;
            continue;
        }

        uint32_t rem_ms = BS_FUTEX_INFINITE;
        if (!infinite) {
            uint64_t now_ms = bs_forge_now_ms();
            if (now_ms >= deadline_ms) return 0u;
            uint64_t diff = deadline_ms - now_ms;
            rem_ms = (diff > 0xFFFFFFFEull) ? 0xFFFFFFFEu : (uint32_t)diff;
        }
        int coal_clamped = (coal_ms > 0u && (infinite || coal_ms < rem_ms));
        if (coal_clamped) rem_ms = coal_ms;

        ingress_cmd_pred_ctx_t pctx = { rt, seen_seq };
        int wrc = bs_waitword_wait(&rt->cmd_ww, ingress_cmd_wait_pred, &pctx, rem_ms);
        if (wrc != BS_FUTEX_OK) {
            uint32_t td = ingress_drain_cmds_now(rt, dst, max_cmds, 0);
            if (td > 0u) return td;
            if (coal_clamped) continue;
            return 0u;
        }
    }
}

static int ingress_op_disp_surface(bs_ingress_rt_t *rt, void *args) {
    bs_ingress_disp_surface_t *a = (bs_ingress_disp_surface_t *)args;
    if (!a) return BS_INGRESS_ERR_INVALID;
    if (!rt->disp || !rt->disp->on_surface) {
        return ingress_missing_cap(rt, INGRESS_MCAP_DISPLAY, "driver.display", BS_INGRESS_OP_DISP_SURFACE);
    }
    if (rt->gdi_host && a->hwnd != 0u && (a->facts & BS_DISPLAY_FACT_GDI) == 0u) {
        bs_gdi_window_host_claim_vk_hwnd(rt->gdi_host, a->hwnd);
    }
    rt->disp->on_surface(rt->disp->ctx, a->hwnd, a->facts);
    return BS_INGRESS_OK;
}

static int ingress_op_disp_attach_layer(bs_ingress_rt_t *rt, void *args) {
    bs_ingress_disp_attach_layer_t *a = (bs_ingress_disp_attach_layer_t *)args;
    if (!a || !rt->host) return BS_INGRESS_ERR_INVALID;
    a->out_width  = 0u;
    a->out_height = 0u;
    if ((a->flags & BS_INGRESS_DISP_LAYER_FLAG_DETACH) != 0u) {
        int rc = bs_host_attach_external_layer(rt->host, NULL, 0u);
        return (rc == BS_FORGE_OK) ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
    }
    if (a->metal_layer_ptr != 0ull) {
        void *layer = (void *)(uintptr_t)a->metal_layer_ptr;
        int rc = bs_host_attach_external_layer(rt->host, layer, a->disable_vsync);
        if (rc != BS_FORGE_OK) return BS_INGRESS_ERR_FAILED;
    }
    (void)bs_host_query_layer_extent(rt->host, &a->out_width, &a->out_height);
    return BS_INGRESS_OK;
}

static int ingress_op_disp_swapchain(bs_ingress_rt_t *rt, void *args) {
    bs_ingress_disp_swapchain_t *a = (bs_ingress_disp_swapchain_t *)args;
    if (!a) return BS_INGRESS_ERR_INVALID;
    if (!rt->disp || !rt->disp->on_swapchain) {
        return ingress_missing_cap(rt, INGRESS_MCAP_DISPLAY, "driver.display", BS_INGRESS_OP_DISP_SWAPCHAIN);
    }
    rt->disp->on_swapchain(rt->disp->ctx, a->width, a->height);
    return BS_INGRESS_OK;
}

static int ingress_op_disp_present(bs_ingress_rt_t *rt, void *args) {
    bs_ingress_disp_present_t *a = (bs_ingress_disp_present_t *)args;
    if (!a) return BS_INGRESS_ERR_INVALID;
    if (!rt->disp || !rt->disp->on_present) {
        return ingress_missing_cap(rt, INGRESS_MCAP_DISPLAY, "driver.display", BS_INGRESS_OP_DISP_PRESENT);
    }
    if (rt->win_svc && rt->win_svc->set_relative_hint) {
        uint32_t prev_rel = __atomic_load_n(&rt->last_sdl_relative, __ATOMIC_ACQUIRE);
        if (a->sdl_relative != prev_rel) {
            __atomic_store_n(&rt->last_sdl_relative, a->sdl_relative, __ATOMIC_RELEASE);
            int hint = (a->sdl_relative == 1u) ? 1 : ((a->sdl_relative == 0u) ? 0 : -1);
            rt->win_svc->set_relative_hint(rt->win_svc->ctx, hint);
        }
    }
    uint64_t now_ns = bs_forge_now_ns();
    bs_lock_lock(&rt->cmd_lock);
    rt->last_present_ns = now_ns;
    if (rt->abs_move_pending) {
        rt->abs_move_pending         = 0;
        rt->abs_move_sent_this_frame = 1;
        rt->abs_move_last_wake_ns    = now_ns;
    } else {
        rt->abs_move_sent_this_frame = 0;
    }
    bs_lock_unlock(&rt->cmd_lock);
    /* on_present flushes any pending coalesced mouse move into cmd_ring and signals cmd_ww. */
    rt->disp->on_present(rt->disp->ctx, a->sdl_relative);
    return BS_INGRESS_OK;
}

static int ingress_op_disp_drain_cmds(bs_ingress_rt_t *rt, void *args) {
    bs_ingress_disp_drain_t *a = (bs_ingress_disp_drain_t *)args;
    if (!a || !a->out_cmds_ptr || a->max_cmds == 0u) return BS_INGRESS_ERR_INVALID;
    bs_display_cmd_t *dst = (bs_display_cmd_t *)(uintptr_t)a->out_cmds_ptr;
    a->out_count = ingress_drain_cmds_now(rt, dst, a->max_cmds, 1);
    return BS_INGRESS_OK;
}

static int ingress_op_disp_wait_cmds(bs_ingress_rt_t *rt, void *args) {
    bs_ingress_disp_wait_t *a = (bs_ingress_disp_wait_t *)args;
    if (!a || !a->out_cmds_ptr || a->max_cmds == 0u) return BS_INGRESS_ERR_INVALID;
    bs_display_cmd_t *dst = (bs_display_cmd_t *)(uintptr_t)a->out_cmds_ptr;
    a->out_count = ingress_disp_wait_cmds(rt, dst, a->max_cmds, a->timeout_ms);
    return BS_INGRESS_OK;
}

static int ingress_op_disp_wake(bs_ingress_rt_t *rt, void *args) {
    (void)args;
    __atomic_store_n(&rt->cmd_wake_pending, 1, __ATOMIC_RELEASE);
    bs_waitword_wake_all(&rt->cmd_ww);
    return BS_INGRESS_OK;
}

static int ingress_op_disp_inject_input(bs_ingress_rt_t *rt, void *args) {
    const bs_ingress_disp_input_t *a = (const bs_ingress_disp_input_t *)args;
    if (!a) return BS_INGRESS_ERR_INVALID;
    bs_input_event_t ev = { a->event_type, a->code, a->x, a->y };
    return (bs_host_inject_input(rt->host, &ev) >= 0) ? BS_INGRESS_OK : BS_INGRESS_ERR_FULL;
}

static int ingress_op_disp_set_cursor(bs_ingress_rt_t *rt, void *args) {
    const bs_ingress_disp_cursor_t *a = (const bs_ingress_disp_cursor_t *)args;
    if (!a) return BS_INGRESS_ERR_INVALID;
    if (rt->win_svc && rt->win_svc->set_cursor) {
        bs_cursor_snapshot_t snap = {};
        snap.mode      = a->mode;
        snap.width     = a->width;
        snap.height    = a->height;
        snap.hotspot_x = a->hotspot_x;
        snap.hotspot_y = a->hotspot_y;
        snap.rgba      = (const uint8_t *)(uintptr_t)a->rgba_ptr;
        rt->win_svc->set_cursor(rt->win_svc->ctx, &snap);
    }
    return BS_INGRESS_OK;
}

static int ingress_op_disp_set_cursor_clip(bs_ingress_rt_t *rt, void *args) {
    const bs_ingress_disp_cursor_clip_t *a = (const bs_ingress_disp_cursor_clip_t *)args;
    if (!a) return BS_INGRESS_ERR_INVALID;
    if (rt->win_svc && rt->win_svc->set_cursor_clip) {
        rt->win_svc->set_cursor_clip(rt->win_svc->ctx, a->mode);
    }
    return BS_INGRESS_OK;
}

static int ingress_op_disp_get_cursor_debug(bs_ingress_rt_t *rt, void *args) {
    bs_ingress_disp_cursor_debug_t *a = (bs_ingress_disp_cursor_debug_t *)args;
    if (!a) return BS_INGRESS_ERR_INVALID;
    (void)bs_mem_zero(rt->host_mem, a, sizeof(*a));
    if (rt->win_svc && rt->win_svc->get_cursor_debug_state) {
        bs_cursor_debug_state_t dbg;
        rt->win_svc->get_cursor_debug_state(rt->win_svc->ctx, &dbg);
        a->effective_mode        = dbg.effective_mode;
        a->width                 = dbg.width;
        a->height                = dbg.height;
        a->hotspot_x             = dbg.hotspot_x;
        a->hotspot_y             = dbg.hotspot_y;
        a->mouse_captured        = dbg.mouse_captured;
        a->os_cursor_hidden      = dbg.os_cursor_hidden;
        a->non_zero_alpha_pixels = dbg.non_zero_alpha_pixels;
        a->cursor_clip_mode      = dbg.cursor_clip_mode;
        a->cursor_warped_center  = dbg.cursor_warped_center;
        a->raw_mouse_active      = dbg.raw_mouse_active;
        a->raw_mouse_devices     = dbg.raw_mouse_devices;
    }
    return BS_INGRESS_OK;
}

static int ingress_op_core_wait_idle(bs_ingress_rt_t *rt, void *args) {
    bs_ingress_wait_idle_t *a = (bs_ingress_wait_idle_t *)args;
    uint32_t ms = a ? a->timeout_ms : 5000u;
    if (rt->sync_svc && rt->sync_svc->vt && rt->sync_svc->vt->wait_idle) {
        (void)rt->sync_svc->vt->wait_idle(rt->sync_svc->sync, ms);
    }
    return BS_INGRESS_OK;
}

static int ingress_op_core_get_stats(bs_ingress_rt_t *rt, void *args) {
    if (!args || !rt->core) return BS_INGRESS_ERR_INVALID;
    bs_core_get_stats(rt->core, (bs_core_stats_t *)args);
    return BS_INGRESS_OK;
}

static int ingress_op_core_get_uma(bs_ingress_rt_t *rt, void *args) {
    bs_ingress_uma_info_t *a = (bs_ingress_uma_info_t *)args;
    if (!a) return BS_INGRESS_ERR_INVALID;
    uint32_t uma_bytes = 0u;
    void *uma_ptr = bs_host_get_uma_pool(rt->host, &uma_bytes);
    a->out_base_ptr  = (uint64_t)(uintptr_t)uma_ptr;
    a->out_byte_size = uma_bytes;
    return uma_ptr ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static int ingress_op_core_set_uma(bs_ingress_rt_t *rt, void *args) {
    const bs_ingress_uma_info_t *a = (const bs_ingress_uma_info_t *)args;
    if (!a || !rt->host) return BS_INGRESS_ERR_INVALID;
    void *base = (void *)(uintptr_t)a->out_base_ptr;
    uint32_t len = a->out_byte_size;
    int rc = bs_host_set_external_uma_pool(rt->host, base, len);
    return (rc == BS_FORGE_OK) ? BS_INGRESS_OK : BS_INGRESS_ERR_INVALID;
}

static int ingress_op_core_done_frame(bs_ingress_rt_t *rt, void *args) {
    bs_ingress_frame_arg_t *a = (bs_ingress_frame_arg_t *)args;
    if (!a || !rt->sync_svc || !rt->sync_svc->vt || !rt->sync_svc->vt->poll_done) {
        return BS_INGRESS_ERR_INVALID;
    }
    a->frame_n = rt->sync_svc->vt->poll_done(rt->sync_svc->sync);
    return BS_INGRESS_OK;
}

static int ingress_op_core_wait_frame(bs_ingress_rt_t *rt, void *args) {
    bs_ingress_frame_arg_t *a = (bs_ingress_frame_arg_t *)args;
    if (!a || !rt->sync_svc || !rt->sync_svc->vt) return BS_INGRESS_ERR_INVALID;
    uint64_t target   = a->frame_n;
    uint32_t ms       = a->timeout_ms ? a->timeout_ms : 5000u;
    uint64_t pre_done = rt->sync_svc->vt->poll_done ? rt->sync_svc->vt->poll_done(rt->sync_svc->sync) : 0ull;
    uint64_t done_n   = bs_forge_sync_wait_frame_done(rt->sync_svc->sync, rt->sync_svc->vt, target, ms);
    uint64_t sub_n    = rt->sync_svc->vt->submitted_serial ? rt->sync_svc->vt->submitted_serial(rt->sync_svc->sync) : 0ull;
    uint32_t flags    = 0u;
    if (target > 0ull && sub_n >= target) flags |= BS_INGRESS_WAIT_FLAG_GPU_SUBMITTED;
    if (done_n > pre_done)                flags |= BS_INGRESS_WAIT_FLAG_PROGRESS;
    a->frame_n  = done_n;
    a->reserved = flags;
    return (target == 0ull || done_n >= target) ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static int ingress_op_gdi_create(bs_ingress_rt_t *rt, void *args) {
    return rt->gdi_host ? bs_gdi_window_host_create_surface(rt->gdi_host, (bs_ingress_gdi_create_t *)args)
                        : ingress_missing_cap(rt, INGRESS_MCAP_GDI, "driver.gdi", BS_INGRESS_OP_GDI_CREATE);
}
static int ingress_op_gdi_resize(bs_ingress_rt_t *rt, void *args) {
    return rt->gdi_host ? bs_gdi_window_host_resize_surface(rt->gdi_host, (const bs_ingress_gdi_resize_t *)args)
                        : ingress_missing_cap(rt, INGRESS_MCAP_GDI, "driver.gdi", BS_INGRESS_OP_GDI_RESIZE);
}
static int ingress_op_gdi_flush(bs_ingress_rt_t *rt, void *args) {
    return rt->gdi_host ? bs_gdi_window_host_flush_surface(rt->gdi_host, (const bs_ingress_gdi_flush_t *)args)
                        : ingress_missing_cap(rt, INGRESS_MCAP_GDI, "driver.gdi", BS_INGRESS_OP_GDI_FLUSH);
}
static int ingress_op_gdi_blit(bs_ingress_rt_t *rt, void *args) {
    return rt->gdi_host ? bs_gdi_window_host_blit_surface(rt->gdi_host, (const bs_ingress_gdi_blit_t *)args)
                        : ingress_missing_cap(rt, INGRESS_MCAP_GDI, "driver.gdi", BS_INGRESS_OP_GDI_BLIT);
}
static int ingress_op_gdi_set_title(bs_ingress_rt_t *rt, void *args) {
    return rt->gdi_host ? bs_gdi_window_host_set_title(rt->gdi_host, (const bs_ingress_gdi_title_t *)args)
                        : ingress_missing_cap(rt, INGRESS_MCAP_GDI, "driver.gdi", BS_INGRESS_OP_GDI_SET_TITLE);
}
static int ingress_op_gdi_set_frame(bs_ingress_rt_t *rt, void *args) {
    return rt->gdi_host ? bs_gdi_window_host_set_frame(rt->gdi_host, (const bs_ingress_gdi_frame_t *)args)
                        : ingress_missing_cap(rt, INGRESS_MCAP_GDI, "driver.gdi", BS_INGRESS_OP_GDI_SET_FRAME);
}
static int ingress_op_gdi_destroy(bs_ingress_rt_t *rt, void *args) {
    return rt->gdi_host ? bs_gdi_window_host_destroy_surface(rt->gdi_host, (const bs_ingress_gdi_destroy_t *)args)
                        : ingress_missing_cap(rt, INGRESS_MCAP_GDI, "driver.gdi", BS_INGRESS_OP_GDI_DESTROY);
}
static int ingress_op_gdi_get_info(bs_ingress_rt_t *rt, void *args) {
    return rt->gdi_host ? bs_gdi_window_host_get_info(rt->gdi_host, (bs_ingress_gdi_info_t *)args)
                        : ingress_missing_cap(rt, INGRESS_MCAP_GDI, "driver.gdi", BS_INGRESS_OP_GDI_GET_INFO);
}

static int ingress_op_postfx_reg_stage(bs_ingress_rt_t *rt, void *args) {
    bs_ingress_postfx_reg_stage_t *a = (bs_ingress_postfx_reg_stage_t *)args;
    if (!rt->polish_svc || !rt->polish_svc->vt || !rt->polish_svc->vt->pfx_register_stage ||
        !a || !a->desc_ptr) {
        return BS_INGRESS_ERR_INVALID;
    }
    return rt->polish_svc->vt->pfx_register_stage(
               rt->polish_svc->polish,
               (const bs_polish_pfx_stage_desc_t *)(uintptr_t)a->desc_ptr,
               &a->out_stage_id) == BS_CORE_OK
               ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static int ingress_op_postfx_unreg(bs_ingress_rt_t *rt, void *args) {
    const bs_ingress_handle_arg_t *a = (const bs_ingress_handle_arg_t *)args;
    if (!rt->polish_svc || !rt->polish_svc->vt || !rt->polish_svc->vt->pfx_unregister_stage || !a) {
        return BS_INGRESS_ERR_INVALID;
    }
    return rt->polish_svc->vt->pfx_unregister_stage(rt->polish_svc->polish, a->handle) == BS_CORE_OK
               ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static int ingress_op_postfx_set_en(bs_ingress_rt_t *rt, void *args) {
    const bs_ingress_postfx_set_en_t *a = (const bs_ingress_postfx_set_en_t *)args;
    if (!rt->polish_svc || !rt->polish_svc->vt || !rt->polish_svc->vt->pfx_set_stage_enabled || !a) {
        return BS_INGRESS_ERR_INVALID;
    }
    return rt->polish_svc->vt->pfx_set_stage_enabled(
               rt->polish_svc->polish, a->stage_id, a->enabled) == BS_CORE_OK
               ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static int ingress_op_postfx_upd_params(bs_ingress_rt_t *rt, void *args) {
    const bs_ingress_postfx_upd_params_t *a = (const bs_ingress_postfx_upd_params_t *)args;
    if (!rt->polish_svc || !rt->polish_svc->vt || !rt->polish_svc->vt->pfx_update_stage_params ||
        !a || !a->params_ptr) {
        return BS_INGRESS_ERR_INVALID;
    }
    return rt->polish_svc->vt->pfx_update_stage_params(
               rt->polish_svc->polish, a->stage_id,
               (const bs_polish_pfx_stage_params_t *)(uintptr_t)a->params_ptr) == BS_CORE_OK
               ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static int ingress_op_postfx_upload_lut(bs_ingress_rt_t *rt, void *args) {
    bs_ingress_postfx_upload_lut_t *a = (bs_ingress_postfx_upload_lut_t *)args;
    if (!rt->polish_svc || !rt->polish_svc->vt || !rt->polish_svc->vt->pfx_upload_lut3d ||
        !a || !a->data_ptr) {
        return BS_INGRESS_ERR_INVALID;
    }
    return rt->polish_svc->vt->pfx_upload_lut3d(
               rt->polish_svc->polish, a->dim,
               (const float *)(uintptr_t)a->data_ptr,
               a->is_rgba, &a->out_lut_id) == BS_CORE_OK
               ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static int ingress_op_postfx_destroy_lut(bs_ingress_rt_t *rt, void *args) {
    const bs_ingress_postfx_destroy_lut_t *a = (const bs_ingress_postfx_destroy_lut_t *)args;
    if (!rt->polish_svc || !rt->polish_svc->vt || !rt->polish_svc->vt->pfx_destroy_lut3d || !a) {
        return BS_INGRESS_ERR_INVALID;
    }
    return rt->polish_svc->vt->pfx_destroy_lut3d(
               rt->polish_svc->polish, a->lut_id, a->retire_frame) == BS_CORE_OK
               ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static int ingress_op_postfx_reg_custom(bs_ingress_rt_t *rt, void *args) {
    bs_ingress_postfx_reg_custom_t *a = (bs_ingress_postfx_reg_custom_t *)args;
    if (!rt->polish_svc || !rt->polish_svc->vt || !rt->polish_svc->vt->pfx_register_custom_point_op ||
        !a || !a->func_name_ptr || !a->air_bytes_ptr || a->air_len == 0u) {
        return BS_INGRESS_ERR_INVALID;
    }
    return rt->polish_svc->vt->pfx_register_custom_point_op(
               rt->polish_svc->polish,
               (const char *)(uintptr_t)a->func_name_ptr,
               (const void *)(uintptr_t)a->air_bytes_ptr,
               a->air_len,
               &a->out_custom_fn_id) == BS_CORE_OK
               ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static int ingress_op_postfx_execute(bs_ingress_rt_t *rt, void *args) {
    const bs_ingress_postfx_execute_t *a = (const bs_ingress_postfx_execute_t *)args;
    if (!rt->frame_svc || !rt->frame_svc->vt || !rt->frame_svc->cmd ||
        !rt->frame_svc->vt->enc_primary || !rt->frame_svc->vt->emit_polish_postfx ||
        !a || !a->ids_ptr || !a->frame_ptr) {
        return BS_INGRESS_ERR_INVALID;
    }
    struct bs_core_cmd_enc *ce = rt->frame_svc->vt->enc_primary(rt->frame_svc->cmd);
    if (!ce) return BS_INGRESS_ERR_INVALID;
    return rt->frame_svc->vt->emit_polish_postfx(
               rt->frame_svc->anvil, ce, a->phase,
               (const bs_anvil_polish_pfx_ids_t *)(uintptr_t)a->ids_ptr,
               (const bs_polish_pfx_frame_desc_t *)(uintptr_t)a->frame_ptr) == BS_ANVIL_OK
               ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static int ingress_op_postfx_get_stats(bs_ingress_rt_t *rt, void *args) {
    const bs_ingress_postfx_stats_t *a = (const bs_ingress_postfx_stats_t *)args;
    if (!rt->polish_svc || !rt->polish_svc->vt || !rt->polish_svc->vt->pfx_get_stats ||
        !a || !a->out_stats_ptr) {
        return BS_INGRESS_ERR_INVALID;
    }
    rt->polish_svc->vt->pfx_get_stats(
        rt->polish_svc->polish, (bs_polish_pfx_stats_t *)(uintptr_t)a->out_stats_ptr);
    return BS_INGRESS_OK;
}

static int ingress_op_overlay_create(bs_ingress_rt_t *rt, void *args) {
    bs_ingress_overlay_create_t *a = (bs_ingress_overlay_create_t *)args;
    if (!a) return BS_INGRESS_ERR_INVALID;
    const p_overlay_service_v1_t *overlay = ingress_overlay(rt);
    if (!overlay) return ingress_missing_cap(rt, INGRESS_MCAP_OVERLAY, "feature.overlay", BS_INGRESS_OP_OVERLAY_CREATE);
    if (!overlay->create_overlay || !rt->win_svc || !rt->win_svc->has_window ||
        !rt->win_svc->has_window(rt->win_svc->ctx)) {
        return BS_INGRESS_ERR_INVALID;
    }
    p_overlay_create_desc_t desc;
    (void)bs_mem_zero(rt->host_mem, &desc, sizeof(desc));
    desc.size = (uint32_t)sizeof(desc);
    if (a->kind == BS_OVERLAY_KIND_METAL_LAYER) desc.surface_kind = P_OVL_SURFACE_METAL_LAYER;
    else if (a->kind == BS_INGRESS_OVERLAY_KIND_CPU_BGRA) desc.surface_kind = P_OVL_SURFACE_CPU_BGRA;
    else desc.surface_kind = P_OVL_SURFACE_IOSURFACE_EXT;
    desc.anchor     = a->anchor;
    desc.z_order    = a->z_order;
    desc.width      = a->width;
    desc.height     = a->height;
    desc.input_mode = a->interactive ? P_OVL_INPUT_MODAL : P_OVL_INPUT_PASSTHROUGH;
    desc.opacity    = 1.0f;
    desc.name       = (const char *)(uintptr_t)a->name_ptr;
    int rc = overlay->create_overlay(overlay->ctx, &desc, NULL, NULL, &a->out_overlay_id);
    return (rc == P_OVL_OK) ? BS_INGRESS_OK : BS_INGRESS_ERR_FULL;
}

static int ingress_op_overlay_present_iosurf(bs_ingress_rt_t *rt, void *args) {
    const bs_ingress_overlay_present_iosurf_t *a = (const bs_ingress_overlay_present_iosurf_t *)args;
    if (!a || a->overlay_id == 0u || !a->iosurface_ref) return BS_INGRESS_ERR_INVALID;
    const p_overlay_service_v1_t *overlay = ingress_overlay(rt);
    if (!overlay) {
        return ingress_missing_cap(rt, INGRESS_MCAP_OVERLAY, "feature.overlay",
                                   BS_INGRESS_OP_OVERLAY_PRESENT_IOSURFACE);
    }
    if (!overlay->present_external_iosurface) return BS_INGRESS_ERR_INVALID;
    return overlay->present_external_iosurface(overlay->ctx, a->overlay_id,
                                               (void *)(uintptr_t)a->iosurface_ref,
                                               a->width, a->height) == P_OVL_OK
               ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static int ingress_op_overlay_set_interactive(bs_ingress_rt_t *rt, void *args) {
    const bs_ingress_overlay_flag_t *a = (const bs_ingress_overlay_flag_t *)args;
    if (!a || a->overlay_id == 0u) return BS_INGRESS_ERR_INVALID;
    const p_overlay_service_v1_t *overlay = ingress_overlay(rt);
    if (!overlay) {
        return ingress_missing_cap(rt, INGRESS_MCAP_OVERLAY, "feature.overlay",
                                   BS_INGRESS_OP_OVERLAY_SET_INTERACTIVE);
    }
    if (!overlay->set_input_mode) return BS_INGRESS_ERR_INVALID;
    uint32_t mode = a->flag ? P_OVL_INPUT_MODAL : P_OVL_INPUT_PASSTHROUGH;
    return (overlay->set_input_mode(overlay->ctx, a->overlay_id, mode) == P_OVL_OK)
               ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static int ingress_op_overlay_destroy(bs_ingress_rt_t *rt, void *args) {
    const bs_ingress_handle_arg_t *a = (const bs_ingress_handle_arg_t *)args;
    if (!a || a->handle == 0u) return BS_INGRESS_ERR_INVALID;
    const p_overlay_service_v1_t *overlay = ingress_overlay(rt);
    if (!overlay) return ingress_missing_cap(rt, INGRESS_MCAP_OVERLAY, "feature.overlay", BS_INGRESS_OP_OVERLAY_DESTROY);
    if (!overlay->destroy_overlay) return BS_INGRESS_ERR_INVALID;
    overlay->destroy_overlay(overlay->ctx, a->handle);
    return BS_INGRESS_OK;
}

static int ingress_op_overlay_set_visible(bs_ingress_rt_t *rt, void *args) {
    const bs_ingress_overlay_flag_t *a = (const bs_ingress_overlay_flag_t *)args;
    if (!a || a->overlay_id == 0u) return BS_INGRESS_ERR_INVALID;
    const p_overlay_service_v1_t *overlay = ingress_overlay(rt);
    if (!overlay) {
        return ingress_missing_cap(rt, INGRESS_MCAP_OVERLAY, "feature.overlay",
                                   BS_INGRESS_OP_OVERLAY_SET_VISIBLE);
    }
    if (!overlay->set_visible) return BS_INGRESS_ERR_INVALID;
    return (overlay->set_visible(overlay->ctx, a->overlay_id, a->flag ? 1u : 0u) == P_OVL_OK)
               ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static int ingress_op_overlay_upload_bgra(bs_ingress_rt_t *rt, void *args) {
    const bs_ingress_overlay_upload_bgra_t *a = (const bs_ingress_overlay_upload_bgra_t *)args;
    if (!a || a->overlay_id == 0u || !a->pixels_ptr) return BS_INGRESS_ERR_INVALID;
    const p_overlay_service_v1_t *overlay = ingress_overlay(rt);
    if (!overlay) {
        return ingress_missing_cap(rt, INGRESS_MCAP_OVERLAY, "feature.overlay",
                                   BS_INGRESS_OP_OVERLAY_UPLOAD_BGRA);
    }
    if (!overlay->upload_bgra_frame) return BS_INGRESS_ERR_INVALID;
    return (overlay->upload_bgra_frame(overlay->ctx, a->overlay_id,
                                       (const void *)(uintptr_t)a->pixels_ptr,
                                       a->width, a->height, a->src_pitch,
                                       a->bottom_up) == P_OVL_OK)
               ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static int ingress_op_overlay_set_rect(bs_ingress_rt_t *rt, void *args) {
    const bs_ingress_overlay_rect_t *a = (const bs_ingress_overlay_rect_t *)args;
    if (!a || a->overlay_id == 0u) return BS_INGRESS_ERR_INVALID;
    const p_overlay_service_v1_t *overlay = ingress_overlay(rt);
    if (!overlay) return ingress_missing_cap(rt, INGRESS_MCAP_OVERLAY, "feature.overlay", BS_INGRESS_OP_OVERLAY_SET_RECT);
    if (!overlay->set_custom_rect) return BS_INGRESS_ERR_INVALID;
    return (overlay->set_custom_rect(overlay->ctx, a->overlay_id,
                                     a->x, a->y, a->w, a->h) == P_OVL_OK)
               ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static const bs_guest_rpc_service_v1_t *ingress_resolve_guest_rpc(bs_host_t *host,
                                                                  const char *req_name,
                                                                  const char *prefixed,
                                                                  const char **out_matched_name) {
    if (out_matched_name) *out_matched_name = NULL;
    if (!host || !req_name || !req_name[0]) return NULL;
    void *svc = ingress_resolve_provider(host, BS_CAP_DOMAIN_ANY, req_name, NULL);
    if (svc) {
        if (out_matched_name) *out_matched_name = req_name;
        return (const bs_guest_rpc_service_v1_t *)svc;
    }
    if (prefixed && prefixed[0]) {
        svc = ingress_resolve_provider(host, BS_CAP_DOMAIN_ANY, prefixed, NULL);
        if (svc) {
            if (out_matched_name) *out_matched_name = prefixed;
            return (const bs_guest_rpc_service_v1_t *)svc;
        }
    }
    svc = bs_host_lookup_service(host, req_name);
    if (svc) {
        if (out_matched_name) *out_matched_name = req_name;
        return (const bs_guest_rpc_service_v1_t *)svc;
    }
    if (prefixed && prefixed[0]) {
        svc = bs_host_lookup_service(host, prefixed);
        if (svc) {
            if (out_matched_name) *out_matched_name = prefixed;
            return (const bs_guest_rpc_service_v1_t *)svc;
        }
    }
    return NULL;
}

static uint32_t ingress_find_patron_channel_locked(const bs_ingress_rt_t *rt,
                                                   const char *exact_name) {
    if (!exact_name || !exact_name[0]) return 0u;
    for (uint32_t i = 1u; i < BS_INGRESS_MAX_PATRON_CHANNELS; i++) {
        if (__atomic_load_n(&rt->patron_channels[i].ready, __ATOMIC_ACQUIRE) == 0u) continue;
        if (strcmp(rt->patron_channels[i].cap_name, exact_name) == 0) {
            return i;
        }
    }
    return 0u;
}

static int ingress_op_patron_bind(bs_ingress_rt_t *rt, void *args) {
    bs_ingress_patron_bind_t *a = (bs_ingress_patron_bind_t *)args;
    if (!a || !rt->host || a->cap_name[0] == '\0') return BS_INGRESS_ERR_INVALID;

    char req_name[BS_INGRESS_PATRON_CAP_MAX];
    size_t nlen = strnlen(a->cap_name, BS_INGRESS_PATRON_CAP_MAX - 1u);
    if (nlen == 0u) return BS_INGRESS_ERR_INVALID;
    (void)bs_mem_copy(rt->host_mem, req_name, sizeof(req_name), a->cap_name, nlen);
    req_name[nlen] = '\0';

    char prefixed[BS_INGRESS_PATRON_CAP_MAX];
    prefixed[0] = '\0';
    static constexpr size_t kPfxLen = sizeof(BS_GUEST_RPC_CAP_PREFIX) - 1u;
    if (strncmp(req_name, BS_GUEST_RPC_CAP_PREFIX, kPfxLen) != 0) {
        int pn = snprintf(prefixed, sizeof(prefixed), "%s%s", BS_GUEST_RPC_CAP_PREFIX, req_name);
        if (pn <= 0 || (size_t)pn >= sizeof(prefixed)) prefixed[0] = '\0';
    }

    bs_lock_lock(&rt->patron_ch_lock);
    uint32_t existing = ingress_find_patron_channel_locked(rt, req_name);
    if (existing != 0u) {
        a->out_channel_id  = existing;
        a->out_abi_version = rt->patron_channels[existing].abi_version;
        a->out_has_batch   = rt->patron_channels[existing].exec_batch ? 1u : 0u;
        bs_lock_unlock(&rt->patron_ch_lock);
        return BS_INGRESS_OK;
    }
    bs_lock_unlock(&rt->patron_ch_lock);

    const char *matched_name = NULL;
    const bs_guest_rpc_service_v1_t *rpc =
        ingress_resolve_guest_rpc(rt->host, req_name, prefixed, &matched_name);
    if (!rpc || !matched_name) {
        return ingress_missing_cap(rt, INGRESS_MCAP_PATRON, "guest.rpc", BS_INGRESS_OP_PATRON_BIND);
    }
    if (rpc->size < (uint32_t)sizeof(bs_guest_rpc_service_v1_t) ||
        rpc->abi_version != BS_GUEST_RPC_ABI_V1 || !rpc->call) {
        return BS_INGRESS_ERR_INVALID;
    }

    bs_lock_lock(&rt->patron_ch_lock);
    uint32_t slot = ingress_find_patron_channel_locked(rt, matched_name);
    if (slot == 0u) {
        for (uint32_t i = 1u; i < BS_INGRESS_MAX_PATRON_CHANNELS; i++) {
            if (__atomic_load_n(&rt->patron_channels[i].ready, __ATOMIC_ACQUIRE) == 0u) {
                slot = i;
                break;
            }
        }
        if (slot == 0u) {
            bs_lock_unlock(&rt->patron_ch_lock);
            return BS_INGRESS_ERR_FULL;
        }
        ingress_patron_channel_t *ch = &rt->patron_channels[slot];
        size_t slen = strlen(matched_name);
        (void)bs_mem_copy(rt->host_mem, ch->cap_name, sizeof(ch->cap_name), matched_name, slen + 1u);
        ch->abi_version = rpc->abi_version;
        ch->ctx         = rpc->ctx;
        ch->call        = rpc->call;
        ch->exec_batch  = rpc->exec_batch;
        __atomic_store_n(&ch->ready, 1u, __ATOMIC_RELEASE);
    }
    a->out_channel_id  = slot;
    a->out_abi_version = rt->patron_channels[slot].abi_version;
    a->out_has_batch   = rt->patron_channels[slot].exec_batch ? 1u : 0u;
    bs_lock_unlock(&rt->patron_ch_lock);
    return BS_INGRESS_OK;
}

static int ingress_op_patron_call(bs_ingress_rt_t *rt, void *args) {
    bs_ingress_patron_call_t *a = (bs_ingress_patron_call_t *)args;
    if (!a || a->channel_id == 0u || a->channel_id >= BS_INGRESS_MAX_PATRON_CHANNELS) {
        return BS_INGRESS_ERR_INVALID;
    }
    const ingress_patron_channel_t *ch = &rt->patron_channels[a->channel_id];
    if (__atomic_load_n(&ch->ready, __ATOMIC_ACQUIRE) == 0u || !ch->call) {
        return BS_INGRESS_ERR_INVALID;
    }
    uint32_t out_l = 0u;
    int rc = ch->call(ch->ctx, a->sub_op,
                      (const void *)(uintptr_t)a->in_ptr, a->in_len,
                      (void *)(uintptr_t)a->out_ptr, a->out_cap, &out_l);
    a->out_len = out_l;
    return (rc == BS_FORGE_OK) ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static int ingress_op_patron_batch(bs_ingress_rt_t *rt, void *args) {
    const bs_ingress_patron_batch_t *a = (const bs_ingress_patron_batch_t *)args;
    if (!a || a->channel_id == 0u || a->channel_id >= BS_INGRESS_MAX_PATRON_CHANNELS ||
        !a->stream_ptr || a->stream_bytes == 0u || a->stream_bytes > (16u * 1024u * 1024u)) {
        return BS_INGRESS_ERR_INVALID;
    }
    const ingress_patron_channel_t *ch = &rt->patron_channels[a->channel_id];
    if (__atomic_load_n(&ch->ready, __ATOMIC_ACQUIRE) == 0u || !ch->call) {
        return BS_INGRESS_ERR_INVALID;
    }
    const uint8_t *stream = (const uint8_t *)(uintptr_t)a->stream_ptr;
    if (ch->exec_batch) {
        int rc = ch->exec_batch(ch->ctx, stream, a->stream_bytes);
        return (rc == BS_FORGE_OK) ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
    }
    uint32_t off = 0u;
    while (off + (uint32_t)sizeof(bs_guest_rpc_batch_hdr_t) <= a->stream_bytes) {
        bs_guest_rpc_batch_hdr_t hdr;
        (void)bs_mem_copy(rt->host_mem, &hdr, sizeof(hdr), stream + off, sizeof(hdr));
        off += (uint32_t)sizeof(bs_guest_rpc_batch_hdr_t);
        if (hdr.payload_bytes > a->stream_bytes - off) return BS_INGRESS_ERR_INVALID;
        int rc = ch->call(ch->ctx, hdr.sub_op, stream + off, hdr.payload_bytes, NULL, 0u, NULL);
        if (rc != BS_FORGE_OK) return BS_INGRESS_ERR_FAILED;
        uint32_t step = (hdr.payload_bytes + (BS_GUEST_RPC_BATCH_HDR_ALIGN - 1u)) &
                        ~(BS_GUEST_RPC_BATCH_HDR_ALIGN - 1u);
        if (step > a->stream_bytes - off) break;
        off += step;
    }
    return BS_INGRESS_OK;
}

typedef int (*ingress_op_fn_t)(bs_ingress_rt_t *rt, void *args);

static const ingress_op_fn_t kIngressOps[BS_INGRESS_OP_PATRON_BATCH + 1u] = {
    [BS_INGRESS_OP_DISP_SURFACE]          = ingress_op_disp_surface,
    [BS_INGRESS_OP_DISP_SWAPCHAIN]        = ingress_op_disp_swapchain,
    [BS_INGRESS_OP_DISP_PRESENT]          = ingress_op_disp_present,
    [BS_INGRESS_OP_DISP_DRAIN_CMDS]       = ingress_op_disp_drain_cmds,
    [BS_INGRESS_OP_DISP_SET_CURSOR]       = ingress_op_disp_set_cursor,
    [BS_INGRESS_OP_DISP_GET_CURSOR_DEBUG] = ingress_op_disp_get_cursor_debug,
    [BS_INGRESS_OP_DISP_SET_CURSOR_CLIP]  = ingress_op_disp_set_cursor_clip,
    [BS_INGRESS_OP_DISP_WAIT_CMDS]        = ingress_op_disp_wait_cmds,
    [BS_INGRESS_OP_DISP_WAKE]             = ingress_op_disp_wake,
    [BS_INGRESS_OP_DISP_INJECT_INPUT]     = ingress_op_disp_inject_input,
    [BS_INGRESS_OP_CORE_WAIT_IDLE]    = ingress_op_core_wait_idle,
    [BS_INGRESS_OP_CORE_GET_STATS]    = ingress_op_core_get_stats,
    [BS_INGRESS_OP_CORE_GET_UMA]      = ingress_op_core_get_uma,
    [BS_INGRESS_OP_CORE_DONE_FRAME]   = ingress_op_core_done_frame,
    [BS_INGRESS_OP_CORE_WAIT_FRAME]   = ingress_op_core_wait_frame,
    [BS_INGRESS_OP_CORE_SET_UMA]      = ingress_op_core_set_uma,
    [BS_INGRESS_OP_DISP_ATTACH_LAYER] = ingress_op_disp_attach_layer,
    [BS_INGRESS_OP_GDI_CREATE]        = ingress_op_gdi_create,
    [BS_INGRESS_OP_GDI_RESIZE]        = ingress_op_gdi_resize,
    [BS_INGRESS_OP_GDI_FLUSH]         = ingress_op_gdi_flush,
    [BS_INGRESS_OP_GDI_BLIT]          = ingress_op_gdi_blit,
    [BS_INGRESS_OP_GDI_SET_TITLE]     = ingress_op_gdi_set_title,
    [BS_INGRESS_OP_GDI_SET_FRAME]     = ingress_op_gdi_set_frame,
    [BS_INGRESS_OP_GDI_DESTROY]       = ingress_op_gdi_destroy,
    [BS_INGRESS_OP_GDI_GET_INFO]      = ingress_op_gdi_get_info,
    [BS_INGRESS_OP_POSTFX_REG_STAGE]  = ingress_op_postfx_reg_stage,
    [BS_INGRESS_OP_POSTFX_UNREG]      = ingress_op_postfx_unreg,
    [BS_INGRESS_OP_POSTFX_SET_EN]     = ingress_op_postfx_set_en,
    [BS_INGRESS_OP_POSTFX_UPD_PARAMS] = ingress_op_postfx_upd_params,
    [BS_INGRESS_OP_POSTFX_UPLOAD_LUT] = ingress_op_postfx_upload_lut,
    [BS_INGRESS_OP_POSTFX_DESTROY_LUT]= ingress_op_postfx_destroy_lut,
    [BS_INGRESS_OP_POSTFX_REG_CUSTOM] = ingress_op_postfx_reg_custom,
    [BS_INGRESS_OP_POSTFX_EXECUTE]    = ingress_op_postfx_execute,
    [BS_INGRESS_OP_POSTFX_GET_STATS]  = ingress_op_postfx_get_stats,
    [BS_INGRESS_OP_OVERLAY_CREATE]            = ingress_op_overlay_create,
    [BS_INGRESS_OP_OVERLAY_PRESENT_IOSURFACE] = ingress_op_overlay_present_iosurf,
    [BS_INGRESS_OP_OVERLAY_SET_INTERACTIVE]   = ingress_op_overlay_set_interactive,
    [BS_INGRESS_OP_OVERLAY_DESTROY]           = ingress_op_overlay_destroy,
    [BS_INGRESS_OP_OVERLAY_SET_VISIBLE]       = ingress_op_overlay_set_visible,
    [BS_INGRESS_OP_OVERLAY_UPLOAD_BGRA]       = ingress_op_overlay_upload_bgra,
    [BS_INGRESS_OP_OVERLAY_SET_RECT]          = ingress_op_overlay_set_rect,
    [BS_INGRESS_OP_PATRON_BIND]               = ingress_op_patron_bind,
    [BS_INGRESS_OP_PATRON_CALL]               = ingress_op_patron_call,
    [BS_INGRESS_OP_PATRON_BATCH]              = ingress_op_patron_batch,
};

static constexpr uint32_t kIngressOpCount =
    (uint32_t)(sizeof(kIngressOps) / sizeof(kIngressOps[0]));

int bs_ingress_dispatch(bs_ingress_rt_t *rt, uint32_t op, void *args) {
    if (!rt || op >= kIngressOpCount) return BS_INGRESS_ERR_INVALID;
    ingress_op_fn_t fn = kIngressOps[op];
    return fn ? fn(rt, args) : BS_INGRESS_ERR_INVALID;
}
