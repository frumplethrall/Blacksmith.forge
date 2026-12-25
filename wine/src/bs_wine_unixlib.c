/*
 * Blacksmith/wine/src/bs_wine_unixlib.c
 * Thin native macOS ARM64 Wine UnixLib boundary (bs_forge_ingress.so).
 *
 * Isolates Wine's process-global __wine_unix_call_funcs[] table from the
 * zero-global Blacksmith libraries. When windowed=1 is requested from a
 * non-main Wine thread, creation runs safely on macOS Thread 0 via
 * CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ...) +
 * CFRunLoopWakeUp() (never dispatch_get_main_queue()).
 */
#include "bs_wine_abi.h"
#include "bs_shopkeep_ingress.h"
#include "bs_bellows_futex.h"
#include "bs_bellows_mem_ops.h"

#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define BS_WINE_CURSOR_MAX_BYTES        (BS_INGRESS_CURSOR_MAX_DIM * BS_INGRESS_CURSOR_MAX_DIM * 4u)
#define BS_WINE_RT_STOPPING_BIT         (1ull << 63)
#define BS_WINE_RT_REG_MASK             0x7FFFFFFFull
#define BS_WINE_RT_WAITER_SHIFT         32u
#define BS_WINE_RT_WAITER_ONE           (1ull << BS_WINE_RT_WAITER_SHIFT)
#define BS_WINE_RT_WAITER_MASK          (0x7FFFFFFFull << BS_WINE_RT_WAITER_SHIFT)
#define BS_WINE_STOP_RUNLOOP_TIMEOUT_MS 1500u
#define BS_WINE_STOP_DRAIN_TIMEOUT_MS   3000u
#define BS_WINE_UNLOAD_DRAIN_TIMEOUT_MS 500u
#define BS_WINE_WAITER_DRAIN_TIMEOUT_MS 150u
#define BS_WINE_GUEST_USABLE_FLOOR      0x00010000ull
#define BS_WINE_GUEST_USABLE_CEILING    0xFFFE0000ull
#define BS_WINE_GUEST_PROBE_ADDR        0x00100000ull
#define BS_WINE_GUEST_LIMIT_4G          0x100000000ull

typedef void *(*bs_wine_guest_u64_ptr_fn_t)(uint64_t addr);

typedef struct bs_wine_unix_state {
    pthread_mutex_t  mtx;
    bs_ingress_rt_t *rt;
    uint64_t         rt_refs;  /* atomic: bit63=stopping, bits0..30=reg_inflight, bits32..62=waiters */
    int              stopping_in_progress; /* atomic: 1 while unix_stop_impl is tearing down rt */
    int              starting_in_progress; /* atomic: 1 while unix_start/upgrade runs unlocked */
    bs_waitword_t    stop_ww;
    int              windowed;
    uint32_t         win_mode;
    int              has_pending_cursor;
    uint32_t         pending_cur_mode;
    uint32_t         pending_cur_w;
    uint32_t         pending_cur_h;
    uint32_t         pending_cur_hx;
    uint32_t         pending_cur_hy;
    uint8_t          pending_cur_rgba[BS_WINE_CURSOR_MAX_BYTES];
    int                        has_pending_clip;
    uint32_t                   pending_clip_mode;
    bs_wine_hw_input_sink_fn_t hw_input_sink;
    bs_wine_cmd_wake_fn_t      cmd_wake_cb;
    int                        dedicated_waiter_active;
    bs_wine_guest_u64_ptr_fn_t guest_u64_ptr_fn;
    uint64_t                   guest_win_base;
    int                        guest_ptr_inited;
} bs_wine_unix_state_t;

/* Single Wine-mandated process boundary state */
static bs_wine_unix_state_t g_wine_unix = {
    .mtx     = PTHREAD_MUTEX_INITIALIZER,
    .rt_refs = BS_WINE_RT_STOPPING_BIT,
    .stop_ww = BS_WAITWORD_INIT,
};

typedef struct wine_main_sync {
    bs_waitword_t ww;
    int           done;
    int           state; /* atomic: 0=pending, 1=claimed_by_block, 2=cancelled_by_caller */
    uint32_t      refs;  /* atomic refcount: caller + CFRunLoop block */
} wine_main_sync_t;

static int wine_main_sync_pred(void *p) {
    const wine_main_sync_t *ms = (const wine_main_sync_t *)p;
    return (__atomic_load_n(&ms->done, __ATOMIC_ACQUIRE) != 0) ? 1 : 0;
}

static void wine_main_sync_unref(wine_main_sync_t *ms) {
    if (__atomic_sub_fetch(&ms->refs, 1u, __ATOMIC_ACQ_REL) == 0u) {
        bs_mem_host_free(NULL, ms);
    }
}

/* Marshal `fn` onto Thread 0's CFRunLoop with an optional bounded timeout.
 * Returns 1 if `fn` executed to completion, or 0 if timed out / RunLoop unavailable
 * (in which case the queued block is atomically cancelled and will never run `fn`). */
static int run_sync_on_main_runloop_timeout(void (^fn)(void), uint32_t timeout_ms) {
    if (pthread_main_np()) {
        fn();
        return 1;
    }
    CFRunLoopRef rl = CFRunLoopGetMain();
    if (!rl) return 0;
    wine_main_sync_t *ms = (wine_main_sync_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*ms));
    if (!ms) return 0;
    ms->refs = 2u; /* caller + queued CFRunLoop block */

    CFRunLoopPerformBlock(rl, kCFRunLoopCommonModes, ^{
        int exp = 0;
        if (__atomic_compare_exchange_n(&ms->state, &exp, 1, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            fn();
            __atomic_store_n(&ms->done, 1, __ATOMIC_RELEASE);
            bs_waitword_wake_one(&ms->ww);
        }
        wine_main_sync_unref(ms);
    });
    CFRunLoopWakeUp(rl);

    int wrc = bs_waitword_wait(&ms->ww, wine_main_sync_pred, ms, timeout_ms);
    int ran = 1;
    if (wrc != BS_FUTEX_OK) {
        int exp = 0;
        if (__atomic_compare_exchange_n(&ms->state, &exp, 2, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            ran = 0; /* Cancelled before Thread 0 started executing `fn`. */
        } else {
            /* Block already claimed execution right at timeout boundary; wait for completion. */
            (void)bs_waitword_wait(&ms->ww, wine_main_sync_pred, ms, BS_FUTEX_INFINITE);
        }
    }
    wine_main_sync_unref(ms);
    return ran;
}

static void unix_rt_release_kind(int is_waiter) {
    uint64_t delta = is_waiter ? BS_WINE_RT_WAITER_ONE : 1ull;
    uint64_t next  = __atomic_sub_fetch(&g_wine_unix.rt_refs, delta, __ATOMIC_ACQ_REL);
    if ((next & BS_WINE_RT_STOPPING_BIT) != 0ull) {
        if ((!is_waiter && (next & BS_WINE_RT_REG_MASK) == 0ull) ||
            (is_waiter  && (next & BS_WINE_RT_WAITER_MASK) == 0ull)) {
            bs_waitword_wake_all(&g_wine_unix.stop_ww);
        }
    }
}

static bs_ingress_rt_t *unix_rt_acquire_kind(int is_waiter) {
    uint64_t delta = is_waiter ? BS_WINE_RT_WAITER_ONE : 1ull;
    uint64_t mask  = is_waiter ? BS_WINE_RT_WAITER_MASK : BS_WINE_RT_REG_MASK;
    uint64_t cur   = __atomic_load_n(&g_wine_unix.rt_refs, __ATOMIC_ACQUIRE);
    for (;;) {
        if ((cur & BS_WINE_RT_STOPPING_BIT) != 0ull) return NULL;
        if ((cur & mask) == mask) return NULL;
        if (__atomic_compare_exchange_n(&g_wine_unix.rt_refs, &cur, cur + delta,
                                        1, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            break;
        }
    }
    bs_ingress_rt_t *rt = __atomic_load_n(&g_wine_unix.rt, __ATOMIC_ACQUIRE);
    if (!rt) {
        unix_rt_release_kind(is_waiter);
        return NULL;
    }
    return rt;
}

static int unix_rt_try_add_reg_ref_locked(void) {
    uint64_t cur = __atomic_load_n(&g_wine_unix.rt_refs, __ATOMIC_ACQUIRE);
    for (;;) {
        if ((cur & BS_WINE_RT_STOPPING_BIT) != 0ull) return 0;
        if ((cur & BS_WINE_RT_REG_MASK) == BS_WINE_RT_REG_MASK) return 0;
        if (__atomic_compare_exchange_n(&g_wine_unix.rt_refs, &cur, cur + 1ull,
                                        1, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            return 1;
        }
    }
}

static int unix_rt_reg_idle_pred(void *p) {
    const bs_wine_unix_state_t *st = (const bs_wine_unix_state_t *)p;
    uint64_t v = __atomic_load_n(&st->rt_refs, __ATOMIC_ACQUIRE);
    return ((v & BS_WINE_RT_REG_MASK) == 0ull) ? 1 : 0;
}

static int unix_rt_waiter_idle_pred(void *p) {
    const bs_wine_unix_state_t *st = (const bs_wine_unix_state_t *)p;
    uint64_t v = __atomic_load_n(&st->rt_refs, __ATOMIC_ACQUIRE);
    return ((v & BS_WINE_RT_WAITER_MASK) == 0ull) ? 1 : 0;
}

static int unix_not_busy_pred(void *p) {
    const bs_wine_unix_state_t *st = (const bs_wine_unix_state_t *)p;
    return (__atomic_load_n(&st->stopping_in_progress, __ATOMIC_ACQUIRE) == 0 &&
            __atomic_load_n(&st->starting_in_progress, __ATOMIC_ACQUIRE) == 0) ? 1 : 0;
}

static int unix_not_starting_pred(void *p) {
    const bs_wine_unix_state_t *st = (const bs_wine_unix_state_t *)p;
    return (__atomic_load_n(&st->starting_in_progress, __ATOMIC_ACQUIRE) == 0) ? 1 : 0;
}

typedef void (*bs_np_overlay_install_fn_t)(void);

/* Ensure Steam's gameoverlayrenderer.dylib + NotProton's overlay-shim.dylib are loaded on
 * Thread 0 before bs_window_create() initializes NSApplication and bs_core_create() creates
 * Metal 3/4 queues. Idempotent with lsteamclient.so via RTLD_NOLOAD so both SteamAPI games
 * and non-SteamAPI games (e.g. Quake II RTX) get Steam Overlay + Steam FPS/Performance Monitor. */
static void wine_ensure_steam_overlay(void) {
    const char *inserts = getenv("STEAM_DYLD_INSERT_LIBRARIES");
    if (!inserts || !inserts[0]) return;

    const char *shim = getenv("NOTPROTON_OVERLAY_SHIM");
    void *h_shim = NULL;
    if (shim && shim[0]) {
        void *already = dlopen(shim, RTLD_NOW | RTLD_NOLOAD);
        if (already) {
            dlclose(already);
        } else {
            h_shim = dlopen(shim, RTLD_NOW);
        }
    }

    size_t len = strlen(inserts);
    char *buf = (char *)bs_mem_host_alloc(NULL, len + 1u, 1u);
    if (!buf) return;
    (void)bs_mem_copy(NULL, buf, len + 1u, inserts, len);
    buf[len] = '\0';

    char *p = buf;
    while (*p) {
        char *sep = strchr(p, ':');
        if (sep) *sep = '\0';
        if (*p) {
            void *already = dlopen(p, RTLD_NOW | RTLD_NOLOAD);
            if (already) {
                dlclose(already);
            } else {
                (void)dlopen(p, RTLD_NOW);
            }
        }
        if (!sep) break;
        p = sep + 1;
    }
    bs_mem_host_free(NULL, buf);

    if (h_shim) {
        void *sym = dlsym(h_shim, "np_overlay_shim_install");
        if (sym) {
            bs_np_overlay_install_fn_t install_fn = NULL;
            (void)bs_mem_copy(NULL, &install_fn, sizeof(install_fn), &sym, sizeof(sym));
            install_fn();
        }
    }
}

static void wow64_ensure_guest_ptr(void) {
    if (__atomic_load_n(&g_wine_unix.guest_ptr_inited, __ATOMIC_ACQUIRE) != 0) return;
    void *sym = dlsym(RTLD_DEFAULT, "__wine_guest_u64_ptr");
    bs_wine_guest_u64_ptr_fn_t fn = NULL;
    uint64_t win_base = 0ull;
    if (sym) {
        (void)bs_mem_copy(NULL, &fn, sizeof(fn), &sym, sizeof(sym));
        uint64_t probed = (uint64_t)(uintptr_t)fn(BS_WINE_GUEST_PROBE_ADDR);
        if (probed > BS_WINE_GUEST_PROBE_ADDR) {
            win_base = probed - BS_WINE_GUEST_PROBE_ADDR;
        }
    }
    __atomic_store_n(&g_wine_unix.guest_u64_ptr_fn, fn, __ATOMIC_RELAXED);
    __atomic_store_n(&g_wine_unix.guest_win_base, win_base, __ATOMIC_RELAXED);
    __atomic_store_n(&g_wine_unix.guest_ptr_inited, 1, __ATOMIC_RELEASE);
}

static void *wow64_guest_u64_ptr(uint64_t addr) {
    if (!addr) return NULL;
    wow64_ensure_guest_ptr();
    bs_wine_guest_u64_ptr_fn_t fn = __atomic_load_n(&g_wine_unix.guest_u64_ptr_fn, __ATOMIC_RELAXED);
    return fn ? fn(addr) : (void *)(uintptr_t)addr;
}

static uint64_t wow64_translate_u64(uint64_t addr) {
    return (uint64_t)(uintptr_t)wow64_guest_u64_ptr(addr);
}

static int wow64_host_to_guest32(uint64_t host_ptr, uint64_t *out_guest) {
    if (!out_guest) return 0;
    if (!host_ptr) {
        *out_guest = 0ull;
        return 1;
    }
    wow64_ensure_guest_ptr();
    uint64_t base = __atomic_load_n(&g_wine_unix.guest_win_base, __ATOMIC_RELAXED);
    if (base != 0ull) {
        if (host_ptr < base + BS_WINE_GUEST_USABLE_FLOOR ||
            host_ptr >= base + BS_WINE_GUEST_USABLE_CEILING) {
            return 0;
        }
        uint64_t g = host_ptr - base;
        if (wow64_translate_u64(g) != host_ptr) return 0;
        *out_guest = g;
        return 1;
    }
    if (host_ptr >= BS_WINE_GUEST_LIMIT_4G) return 0;
    *out_guest = host_ptr;
    return 1;
}

typedef struct unix_cursor_replay {
    int                           has_cur;
    bs_ingress_disp_cursor_t      cur;
    uint8_t                       rgba[BS_WINE_CURSOR_MAX_BYTES];
    int                           has_clip;
    bs_ingress_disp_cursor_clip_t clip;
} unix_cursor_replay_t;

static void unix_build_create_info(const bs_wine_start_args_t *cfg, int is_wow64,
                                   bs_ingress_create_info_t *ci) {
    (void)bs_mem_zero(NULL, ci, sizeof(*ci));
    ci->abi_version        = cfg->abi_version ? cfg->abi_version : BS_INGRESS_ABI_VERSION;
    ci->windowed           = cfg->windowed;
    ci->width              = cfg->width;
    ci->height             = cfg->height;
    ci->disable_vsync      = cfg->disable_vsync;
    ci->async_workers      = cfg->async_workers;
    ci->enable_profile     = cfg->enable_profile;
    ci->uma_pool_bytes     = cfg->uma_pool_bytes;
    ci->window_title       = cfg->window_title[0]       ? cfg->window_title       : NULL;
    ci->display_state_path = cfg->display_state_path[0] ? cfg->display_state_path : NULL;
    ci->pso_cache_path     = cfg->pso_cache_path[0]     ? cfg->pso_cache_path     : NULL;
    if (cfg->external_uma_ptr != 0ull) {
        ci->external_uma_pool = is_wow64 ? wow64_guest_u64_ptr(cfg->external_uma_ptr)
                                         : (void *)(uintptr_t)cfg->external_uma_ptr;
    }
    if (ci->windowed == BS_INGRESS_WINDOW_FULL) {
        const char *fs_env  = getenv("BLACKSMITH_FULLSCREEN");
        const char *win_env = getenv("BLACKSMITH_WINDOWED");
        if (fs_env && fs_env[0] == '1' && (!win_env || win_env[0] != '1')) {
            ci->start_fullscreen = 1u;
        }
    }
}

static void unix_store_pending_cursor_locked(const bs_ingress_disp_cursor_t *c) {
    g_wine_unix.has_pending_cursor = 1;
    g_wine_unix.pending_cur_mode   = c->mode;
    g_wine_unix.pending_cur_w      = 0u;
    g_wine_unix.pending_cur_h      = 0u;
    g_wine_unix.pending_cur_hx     = 0u;
    g_wine_unix.pending_cur_hy     = 0u;
    if (c->mode == BS_INGRESS_CURSOR_MODE_CUSTOM && c->rgba_ptr &&
        c->width > 0u && c->height > 0u &&
        c->width <= BS_INGRESS_CURSOR_MAX_DIM && c->height <= BS_INGRESS_CURSOR_MAX_DIM) {
        g_wine_unix.pending_cur_w  = c->width;
        g_wine_unix.pending_cur_h  = c->height;
        g_wine_unix.pending_cur_hx = c->hotspot_x;
        g_wine_unix.pending_cur_hy = c->hotspot_y;
        (void)bs_mem_copy(NULL, g_wine_unix.pending_cur_rgba, sizeof(g_wine_unix.pending_cur_rgba),
                          (const void *)(uintptr_t)c->rgba_ptr,
                          (uint64_t)c->width * (uint64_t)c->height * 4u);
    }
}

static unix_cursor_replay_t *unix_take_pending_cursor_locked(void) {
    if (!g_wine_unix.has_pending_cursor && !g_wine_unix.has_pending_clip) return NULL;
    unix_cursor_replay_t *out =
        (unix_cursor_replay_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*out));
    if (!out) return NULL;
    if (g_wine_unix.has_pending_cursor) {
        out->has_cur       = 1;
        out->cur.mode      = g_wine_unix.pending_cur_mode;
        out->cur.width     = g_wine_unix.pending_cur_w;
        out->cur.height    = g_wine_unix.pending_cur_h;
        out->cur.hotspot_x = g_wine_unix.pending_cur_hx;
        out->cur.hotspot_y = g_wine_unix.pending_cur_hy;
        if (out->cur.mode == BS_INGRESS_CURSOR_MODE_CUSTOM &&
            out->cur.width > 0u && out->cur.height > 0u &&
            out->cur.width <= BS_INGRESS_CURSOR_MAX_DIM &&
            out->cur.height <= BS_INGRESS_CURSOR_MAX_DIM) {
            size_t nb = (size_t)out->cur.width * (size_t)out->cur.height * 4u;
            (void)bs_mem_copy(NULL, out->rgba, sizeof(out->rgba), g_wine_unix.pending_cur_rgba, nb);
            out->cur.rgba_ptr = (uint64_t)(uintptr_t)out->rgba;
        }
        g_wine_unix.has_pending_cursor = 0;
    }
    if (g_wine_unix.has_pending_clip) {
        out->has_clip  = 1;
        out->clip.mode = g_wine_unix.pending_clip_mode;
        g_wine_unix.has_pending_clip = 0;
    }
    return out;
}

static void unix_dispatch_cursor_replay(bs_ingress_rt_t *rt, unix_cursor_replay_t *rep) {
    if (rep->has_cur) {
        (void)bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_SET_CURSOR, &rep->cur);
    }
    if (rep->has_clip) {
        (void)bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_SET_CURSOR_CLIP, &rep->clip);
    }
    bs_mem_host_free(NULL, rep);
    unix_rt_release_kind(0);
}

static uint32_t unix_window_mode_rank(uint32_t mode) {
    if (mode == BS_INGRESS_WINDOW_FULL)     return 2u;
    if (mode == BS_INGRESS_WINDOW_GDI_ONLY) return 1u;
    return 0u;
}

static uint32_t unix_upgrade_existing_locked(bs_ingress_rt_t *existing,
                                             const bs_ingress_create_info_t *ci) {
    if (!unix_rt_try_add_reg_ref_locked()) {
        pthread_mutex_unlock(&g_wine_unix.mtx);
        return 1u;
    }
    uint32_t cur_mode  = __atomic_load_n(&g_wine_unix.win_mode, __ATOMIC_ACQUIRE);
    int promoting_full = (ci->windowed == BS_INGRESS_WINDOW_FULL &&
                          cur_mode != BS_INGRESS_WINDOW_FULL) ? 1 : 0;
    __atomic_store_n(&g_wine_unix.starting_in_progress, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_wine_unix.mtx);

    int upg_rc = BS_INGRESS_OK;
    if (promoting_full) {
        bs_ingress_create_info_t ci_copy = *ci;
        __block int blk_rc = BS_INGRESS_ERR_FAILED;
        (void)run_sync_on_main_runloop_timeout(^{
            wine_ensure_steam_overlay();
            blk_rc = bs_ingress_rt_upgrade(existing, &ci_copy);
        }, BS_FUTEX_INFINITE);
        upg_rc = blk_rc;
    } else {
        upg_rc = bs_ingress_rt_upgrade(existing, ci);
    }

    pthread_mutex_lock(&g_wine_unix.mtx);
    __atomic_store_n(&g_wine_unix.starting_in_progress, 0, __ATOMIC_RELEASE);
    if (upg_rc != BS_INGRESS_OK || g_wine_unix.rt != existing) {
        pthread_mutex_unlock(&g_wine_unix.mtx);
        bs_waitword_wake_all(&g_wine_unix.stop_ww);
        unix_rt_release_kind(0);
        return 1u;
    }

    cur_mode = __atomic_load_n(&g_wine_unix.win_mode, __ATOMIC_ACQUIRE);
    if (unix_window_mode_rank(ci->windowed) > unix_window_mode_rank(cur_mode)) {
        cur_mode = ci->windowed;
        __atomic_store_n(&g_wine_unix.win_mode, cur_mode, __ATOMIC_RELEASE);
        g_wine_unix.windowed = 1;
    }
    unix_cursor_replay_t *rep = (cur_mode == BS_INGRESS_WINDOW_FULL)
                                    ? unix_take_pending_cursor_locked() : NULL;
    pthread_mutex_unlock(&g_wine_unix.mtx);
    bs_waitword_wake_all(&g_wine_unix.stop_ww);

    if (rep) {
        unix_dispatch_cursor_replay(existing, rep);
    } else {
        unix_rt_release_kind(0);
    }
    return 0u;
}

static void unix_cmd_wake_trampoline(void *user_ctx) {
    (void)user_ctx;
    bs_wine_cmd_wake_fn_t cb = __atomic_load_n(&g_wine_unix.cmd_wake_cb, __ATOMIC_ACQUIRE);
    if (cb) cb();
}

static uint32_t unix_start_impl(void *p_args, int is_wow64) {
    void *args_host = (is_wow64 && p_args)
                          ? wow64_guest_u64_ptr((uint64_t)(uintptr_t)p_args)
                          : p_args;
    bs_wine_start_args_t cfg;
    if (args_host) (void)bs_mem_copy(NULL, &cfg, sizeof(cfg), args_host, sizeof(cfg));
    else (void)bs_mem_zero(NULL, &cfg, sizeof(cfg));

    bs_ingress_create_info_t ci;
    unix_build_create_info(&cfg, is_wow64, &ci);

    pthread_mutex_lock(&g_wine_unix.mtx);
    while (!unix_not_busy_pred(&g_wine_unix)) {
        pthread_mutex_unlock(&g_wine_unix.mtx);
        (void)bs_waitword_wait(&g_wine_unix.stop_ww, unix_not_busy_pred,
                               &g_wine_unix, BS_FUTEX_INFINITE);
        pthread_mutex_lock(&g_wine_unix.mtx);
    }
    if (g_wine_unix.rt) {
        return unix_upgrade_existing_locked(g_wine_unix.rt, &ci);
    }
    __atomic_store_n(&g_wine_unix.starting_in_progress, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_wine_unix.mtx);

    __block bs_ingress_rt_t *created = NULL;
    if (ci.windowed) {
        bs_ingress_create_info_t ci_copy = ci;
        (void)run_sync_on_main_runloop_timeout(^{
            if (ci_copy.windowed == BS_INGRESS_WINDOW_FULL) {
                wine_ensure_steam_overlay();
            }
            created = bs_ingress_rt_create(&ci_copy);
        }, BS_FUTEX_INFINITE);
    } else {
        created = bs_ingress_rt_create(&ci);
    }

    pthread_mutex_lock(&g_wine_unix.mtx);
    unix_cursor_replay_t *rep = (created && ci.windowed == BS_INGRESS_WINDOW_FULL)
                                    ? unix_take_pending_cursor_locked() : NULL;
    __atomic_store_n(&g_wine_unix.rt, created, __ATOMIC_RELEASE);
    g_wine_unix.windowed = (created && ci.windowed) ? 1 : 0;
    __atomic_store_n(&g_wine_unix.win_mode,
                     created ? ci.windowed : BS_INGRESS_WINDOW_HEADLESS, __ATOMIC_RELEASE);
    if (created) {
        if (__atomic_load_n(&g_wine_unix.cmd_wake_cb, __ATOMIC_ACQUIRE) != NULL) {
            bs_ingress_rt_set_cmd_wake_cb(created, unix_cmd_wake_trampoline, NULL);
        }
        __atomic_store_n(&g_wine_unix.rt_refs, rep ? 1ull : 0ull, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&g_wine_unix.starting_in_progress, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_wine_unix.mtx);
    bs_waitword_wake_all(&g_wine_unix.stop_ww);

    if (rep) {
        unix_dispatch_cursor_replay(created, rep);
    }
    return created ? 0u : 1u;
}

static uint32_t unix_start(void *p_args) {
    return unix_start_impl(p_args, 0);
}

static uint32_t wow64_unix_start(void *p_args) {
    return unix_start_impl(p_args, 1);
}

#define WOW64_OFF_NONE           0xFFFFu
#define WOW64_SCRATCH_MAX_BYTES  64u
#define WOW64_PATRON_STACK_BYTES 512u
#define WOW64_PATRON_HEAP_MAX    65536u

enum wow64_spec_kind {
    WOW64_SPEC_IN_PTRS     = 0u,
    WOW64_SPEC_OUT_PTR     = 1u,
    WOW64_SPEC_PATRON_CALL = 2u,
};

typedef struct wow64_ptr_spec {
    uint16_t struct_size;
    uint16_t ptr_off[2];
    uint16_t out_off;
    uint8_t  kind;
} wow64_ptr_spec_t;

_Static_assert(sizeof(bs_ingress_gdi_flush_t)    <= WOW64_SCRATCH_MAX_BYTES, "wow64 scratch cap");
_Static_assert(sizeof(bs_ingress_patron_call_t)  <= WOW64_SCRATCH_MAX_BYTES, "patron call cap");
_Static_assert(sizeof(bs_ingress_patron_batch_t) <= WOW64_SCRATCH_MAX_BYTES, "patron batch cap");

static const wow64_ptr_spec_t kWow64PtrSpecs[BS_INGRESS_OP_PATRON_BATCH + 1u] = {
    [BS_INGRESS_OP_DISP_DRAIN_CMDS] = {
        (uint16_t)sizeof(bs_ingress_disp_drain_t),
        { (uint16_t)offsetof(bs_ingress_disp_drain_t, out_cmds_ptr), WOW64_OFF_NONE },
        (uint16_t)offsetof(bs_ingress_disp_drain_t, out_count), WOW64_SPEC_IN_PTRS
    },
    [BS_INGRESS_OP_DISP_SET_CURSOR] = {
        (uint16_t)sizeof(bs_ingress_disp_cursor_t),
        { (uint16_t)offsetof(bs_ingress_disp_cursor_t, rgba_ptr), WOW64_OFF_NONE },
        WOW64_OFF_NONE, WOW64_SPEC_IN_PTRS
    },
    [BS_INGRESS_OP_CORE_GET_UMA] = {
        (uint16_t)sizeof(bs_ingress_uma_info_t),
        { (uint16_t)offsetof(bs_ingress_uma_info_t, out_base_ptr), WOW64_OFF_NONE },
        WOW64_OFF_NONE, WOW64_SPEC_OUT_PTR
    },
    [BS_INGRESS_OP_CORE_SET_UMA] = {
        (uint16_t)sizeof(bs_ingress_uma_info_t),
        { (uint16_t)offsetof(bs_ingress_uma_info_t, out_base_ptr), WOW64_OFF_NONE },
        WOW64_OFF_NONE, WOW64_SPEC_IN_PTRS
    },
    [BS_INGRESS_OP_GDI_FLUSH] = {
        (uint16_t)sizeof(bs_ingress_gdi_flush_t),
        { (uint16_t)offsetof(bs_ingress_gdi_flush_t, pixels_ptr), WOW64_OFF_NONE },
        WOW64_OFF_NONE, WOW64_SPEC_IN_PTRS
    },
    [BS_INGRESS_OP_POSTFX_REG_STAGE] = {
        (uint16_t)sizeof(bs_ingress_postfx_reg_stage_t),
        { (uint16_t)offsetof(bs_ingress_postfx_reg_stage_t, desc_ptr), WOW64_OFF_NONE },
        (uint16_t)offsetof(bs_ingress_postfx_reg_stage_t, out_stage_id), WOW64_SPEC_IN_PTRS
    },
    [BS_INGRESS_OP_POSTFX_UPD_PARAMS] = {
        (uint16_t)sizeof(bs_ingress_postfx_upd_params_t),
        { (uint16_t)offsetof(bs_ingress_postfx_upd_params_t, params_ptr), WOW64_OFF_NONE },
        WOW64_OFF_NONE, WOW64_SPEC_IN_PTRS
    },
    [BS_INGRESS_OP_POSTFX_UPLOAD_LUT] = {
        (uint16_t)sizeof(bs_ingress_postfx_upload_lut_t),
        { (uint16_t)offsetof(bs_ingress_postfx_upload_lut_t, data_ptr), WOW64_OFF_NONE },
        (uint16_t)offsetof(bs_ingress_postfx_upload_lut_t, out_lut_id), WOW64_SPEC_IN_PTRS
    },
    [BS_INGRESS_OP_POSTFX_REG_CUSTOM] = {
        (uint16_t)sizeof(bs_ingress_postfx_reg_custom_t),
        { (uint16_t)offsetof(bs_ingress_postfx_reg_custom_t, func_name_ptr),
          (uint16_t)offsetof(bs_ingress_postfx_reg_custom_t, air_bytes_ptr) },
        (uint16_t)offsetof(bs_ingress_postfx_reg_custom_t, out_custom_fn_id), WOW64_SPEC_IN_PTRS
    },
    [BS_INGRESS_OP_POSTFX_EXECUTE] = {
        (uint16_t)sizeof(bs_ingress_postfx_execute_t),
        { (uint16_t)offsetof(bs_ingress_postfx_execute_t, ids_ptr),
          (uint16_t)offsetof(bs_ingress_postfx_execute_t, frame_ptr) },
        WOW64_OFF_NONE, WOW64_SPEC_IN_PTRS
    },
    [BS_INGRESS_OP_POSTFX_GET_STATS] = {
        (uint16_t)sizeof(bs_ingress_postfx_stats_t),
        { (uint16_t)offsetof(bs_ingress_postfx_stats_t, out_stats_ptr), WOW64_OFF_NONE },
        WOW64_OFF_NONE, WOW64_SPEC_IN_PTRS
    },
    [BS_INGRESS_OP_OVERLAY_CREATE] = {
        (uint16_t)sizeof(bs_ingress_overlay_create_t),
        { (uint16_t)offsetof(bs_ingress_overlay_create_t, name_ptr), WOW64_OFF_NONE },
        (uint16_t)offsetof(bs_ingress_overlay_create_t, out_overlay_id), WOW64_SPEC_IN_PTRS
    },
    [BS_INGRESS_OP_OVERLAY_UPLOAD_BGRA] = {
        (uint16_t)sizeof(bs_ingress_overlay_upload_bgra_t),
        { (uint16_t)offsetof(bs_ingress_overlay_upload_bgra_t, pixels_ptr), WOW64_OFF_NONE },
        WOW64_OFF_NONE, WOW64_SPEC_IN_PTRS
    },
    [BS_INGRESS_OP_PATRON_CALL] = {
        (uint16_t)sizeof(bs_ingress_patron_call_t),
        { (uint16_t)offsetof(bs_ingress_patron_call_t, in_ptr),
          (uint16_t)offsetof(bs_ingress_patron_call_t, out_ptr) },
        (uint16_t)offsetof(bs_ingress_patron_call_t, out_len),
        WOW64_SPEC_PATRON_CALL
    },
    [BS_INGRESS_OP_PATRON_BATCH] = {
        (uint16_t)sizeof(bs_ingress_patron_batch_t),
        { (uint16_t)offsetof(bs_ingress_patron_batch_t, stream_ptr), WOW64_OFF_NONE },
        WOW64_OFF_NONE, WOW64_SPEC_IN_PTRS
    },
};

static int wow64_dispatch_out_ptr(bs_ingress_rt_t *rt, uint32_t op, void *payload,
                                  const wow64_ptr_spec_t *spec) {
    uint64_t scratch[WOW64_SCRATCH_MAX_BYTES / sizeof(uint64_t)];
    uint8_t *buf = (uint8_t *)scratch;
    (void)bs_mem_copy(NULL, buf, sizeof(scratch), payload, spec->struct_size);

    int rc = bs_ingress_dispatch(rt, op, buf);
    if (rc != BS_INGRESS_OK) {
        (void)bs_mem_copy(NULL, payload, spec->struct_size, buf, spec->struct_size);
        return rc;
    }

    uint64_t host_ptr = 0ull;
    uint64_t guest_ptr = 0ull;
    (void)bs_mem_copy(NULL, &host_ptr, sizeof(host_ptr), buf + spec->ptr_off[0], sizeof(host_ptr));
    if (!wow64_host_to_guest32(host_ptr, &guest_ptr)) {
        (void)bs_mem_zero(NULL, buf + spec->ptr_off[0],
                          (size_t)spec->struct_size - (size_t)spec->ptr_off[0]);
        (void)bs_mem_copy(NULL, payload, spec->struct_size, buf, spec->struct_size);
        return BS_INGRESS_ERR_FAILED;
    }

    (void)bs_mem_copy(NULL, buf + spec->ptr_off[0], sizeof(guest_ptr), &guest_ptr, sizeof(guest_ptr));
    (void)bs_mem_copy(NULL, payload, spec->struct_size, buf, spec->struct_size);
    return BS_INGRESS_OK;
}

static int wow64_dispatch_in_ptrs(bs_ingress_rt_t *rt, uint32_t op, void *payload,
                                  const wow64_ptr_spec_t *spec) {
    uint64_t scratch[WOW64_SCRATCH_MAX_BYTES / sizeof(uint64_t)];
    uint8_t *buf = (uint8_t *)scratch;
    (void)bs_mem_copy(NULL, buf, sizeof(scratch), payload, spec->struct_size);

    for (uint32_t i = 0u; i < 2u; i++) {
        uint16_t off = spec->ptr_off[i];
        if (off == WOW64_OFF_NONE) continue;
        uint64_t raw = 0ull;
        (void)bs_mem_copy(NULL, &raw, sizeof(raw), buf + off, sizeof(raw));
        uint64_t xlat = wow64_translate_u64(raw);
        (void)bs_mem_copy(NULL, buf + off, sizeof(xlat), &xlat, sizeof(xlat));
    }

    int rc = bs_ingress_dispatch(rt, op, buf);
    if (spec->out_off != WOW64_OFF_NONE) {
        (void)bs_mem_copy(NULL, (uint8_t *)payload + spec->out_off, sizeof(uint32_t),
                          buf + spec->out_off, sizeof(uint32_t));
    }
    return rc;
}

static int wow64_patron_prep_in(bs_ingress_patron_call_t *pc, uint32_t in_mask,
                                uint64_t *stack_in, uint8_t **out_heap_in) {
    if (in_mask == 0u || pc->in_ptr == 0ull || pc->in_len < sizeof(uint64_t)) {
        return BS_INGRESS_OK;
    }
    uint8_t *copy_dst = NULL;
    if (pc->in_len <= WOW64_PATRON_STACK_BYTES) {
        copy_dst = (uint8_t *)stack_in;
    } else if (pc->in_len <= WOW64_PATRON_HEAP_MAX) {
        *out_heap_in = (uint8_t *)bs_mem_host_alloc(NULL, pc->in_len, 8u);
        if (!*out_heap_in) return BS_INGRESS_ERR_NOMEM;
        copy_dst = *out_heap_in;
    } else {
        return BS_INGRESS_ERR_INVALID;
    }
    (void)bs_mem_copy(NULL, copy_dst, pc->in_len, (const void *)(uintptr_t)pc->in_ptr, pc->in_len);
    for (uint32_t bit = 0u; bit < 16u; bit++) {
        if ((in_mask & (1u << bit)) == 0u) continue;
        uint32_t off = bit * (uint32_t)sizeof(uint64_t);
        if (off + (uint32_t)sizeof(uint64_t) > pc->in_len) break;
        uint64_t raw = 0ull;
        (void)bs_mem_copy(NULL, &raw, sizeof(raw), copy_dst + off, sizeof(raw));
        uint64_t xlat = wow64_translate_u64(raw);
        (void)bs_mem_copy(NULL, copy_dst + off, sizeof(xlat), &xlat, sizeof(xlat));
    }
    pc->in_ptr = (uint64_t)(uintptr_t)copy_dst;
    return BS_INGRESS_OK;
}

static int wow64_patron_finish_out(int rc, uint32_t out_mask, uint32_t out_cap,
                                   uint32_t *io_out_len, uint8_t *out_scratch, void *guest_out) {
    if (rc != BS_INGRESS_OK) {
        (void)bs_mem_zero(NULL, guest_out, out_cap);
        *io_out_len = 0u;
        return rc;
    }
    uint32_t copy_len = (*io_out_len <= out_cap) ? *io_out_len : out_cap;
    for (uint32_t bit = 0u; bit < 16u; bit++) {
        if ((out_mask & (1u << bit)) == 0u) continue;
        uint32_t off = bit * (uint32_t)sizeof(uint64_t);
        if (off + (uint32_t)sizeof(uint64_t) > copy_len) break;
        uint64_t host_ptr = 0ull;
        uint64_t guest_ptr = 0ull;
        (void)bs_mem_copy(NULL, &host_ptr, sizeof(host_ptr), out_scratch + off, sizeof(host_ptr));
        if (!wow64_host_to_guest32(host_ptr, &guest_ptr)) {
            (void)bs_mem_zero(NULL, guest_out, out_cap);
            *io_out_len = 0u;
            return BS_INGRESS_ERR_FAILED;
        }
        (void)bs_mem_copy(NULL, out_scratch + off, sizeof(guest_ptr), &guest_ptr, sizeof(guest_ptr));
    }
    if (copy_len > 0u) {
        (void)bs_mem_copy(NULL, guest_out, out_cap, out_scratch, copy_len);
    }
    *io_out_len = copy_len;
    return BS_INGRESS_OK;
}

static int wow64_dispatch_patron_call(bs_ingress_rt_t *rt, void *payload) {
    bs_ingress_patron_call_t pc;
    (void)bs_mem_copy(NULL, &pc, sizeof(pc), payload, sizeof(pc));
    pc.in_ptr  = wow64_translate_u64(pc.in_ptr);
    pc.out_ptr = wow64_translate_u64(pc.out_ptr);

    uint32_t in_mask  = pc.ptr_mask & 0xFFFFu;
    uint32_t out_mask = (pc.ptr_mask >> 16u) & 0xFFFFu;
    uint64_t stack_in[WOW64_PATRON_STACK_BYTES / sizeof(uint64_t)];
    uint64_t stack_out[WOW64_PATRON_STACK_BYTES / sizeof(uint64_t)];
    uint8_t *heap_in  = NULL;
    uint8_t *heap_out = NULL;

    int prep_rc = wow64_patron_prep_in(&pc, in_mask, stack_in, &heap_in);
    if (prep_rc != BS_INGRESS_OK) return prep_rc;

    void *guest_out = NULL;
    uint8_t *out_scratch = NULL;
    if (out_mask != 0u && pc.out_ptr != 0ull && pc.out_cap >= sizeof(uint64_t)) {
        if (pc.out_cap <= WOW64_PATRON_STACK_BYTES) {
            out_scratch = (uint8_t *)stack_out;
        } else if (pc.out_cap <= WOW64_PATRON_HEAP_MAX) {
            heap_out = (uint8_t *)bs_mem_host_alloc(NULL, pc.out_cap, 8u);
            if (!heap_out) {
                if (heap_in) bs_mem_host_free(NULL, heap_in);
                return BS_INGRESS_ERR_NOMEM;
            }
            out_scratch = heap_out;
        } else {
            if (heap_in) bs_mem_host_free(NULL, heap_in);
            return BS_INGRESS_ERR_INVALID;
        }
        (void)bs_mem_zero(NULL, out_scratch, pc.out_cap);
        guest_out  = (void *)(uintptr_t)pc.out_ptr;
        pc.out_ptr = (uint64_t)(uintptr_t)out_scratch;
    }

    int rc = bs_ingress_dispatch(rt, BS_INGRESS_OP_PATRON_CALL, &pc);
    if (heap_in) bs_mem_host_free(NULL, heap_in);
    if (out_scratch) {
        rc = wow64_patron_finish_out(rc, out_mask, pc.out_cap, &pc.out_len, out_scratch, guest_out);
        if (heap_out) bs_mem_host_free(NULL, heap_out);
    }
    (void)bs_mem_copy(NULL, (uint8_t *)payload + offsetof(bs_ingress_patron_call_t, out_len),
                      sizeof(pc.out_len), &pc.out_len, sizeof(pc.out_len));
    return rc;
}

static int wow64_dispatch_payload(bs_ingress_rt_t *rt, uint32_t op, void *payload) {
    static constexpr uint32_t kSpecCount =
        (uint32_t)(sizeof(kWow64PtrSpecs) / sizeof(kWow64PtrSpecs[0]));
    if (!payload || op >= kSpecCount || kWow64PtrSpecs[op].struct_size == 0u) {
        return bs_ingress_dispatch(rt, op, payload);
    }
    const wow64_ptr_spec_t *spec = &kWow64PtrSpecs[op];
    if (spec->struct_size > WOW64_SCRATCH_MAX_BYTES) return BS_INGRESS_ERR_INVALID;
    if (spec->kind == WOW64_SPEC_OUT_PTR)     return wow64_dispatch_out_ptr(rt, op, payload, spec);
    if (spec->kind == WOW64_SPEC_PATRON_CALL) return wow64_dispatch_patron_call(rt, payload);
    return wow64_dispatch_in_ptrs(rt, op, payload, spec);
}

static uint32_t unix_dispatch_impl(void *p_args, int is_wow64) {
    bs_wine_dispatch_args_t *da = (bs_wine_dispatch_args_t *)(
        (is_wow64 && p_args) ? wow64_guest_u64_ptr((uint64_t)(uintptr_t)p_args) : p_args);
    if (!da) return 1u;
    int is_waiter = (da->op == BS_INGRESS_OP_DISP_WAIT_CMDS) ? 1 : 0;
    bs_ingress_rt_t *rt = unix_rt_acquire_kind(is_waiter);
    if (!rt) {
        da->out_status = BS_INGRESS_ERR_INVALID;
        return 1u;
    }
    void *payload = is_wow64 ? wow64_guest_u64_ptr(da->args_ptr) : (void *)(uintptr_t)da->args_ptr;
    if (is_waiter) {
        bs_ingress_disp_wait_t *dw = (bs_ingress_disp_wait_t *)payload;
        bs_ingress_disp_wait_t dw_copy;
        bs_ingress_disp_wait_t *dispatch_dw = dw;
        if (is_wow64 && dw) {
            dw_copy = *dw;
            dw_copy.out_cmds_ptr = wow64_translate_u64(dw->out_cmds_ptr);
            dispatch_dw = &dw_copy;
        }
        __atomic_store_n(&g_wine_unix.dedicated_waiter_active, 1, __ATOMIC_RELEASE);
        da->out_status = bs_ingress_dispatch(rt, da->op, dispatch_dw);
        unix_rt_release_kind(1);
        if (da->out_status == BS_INGRESS_OK && dispatch_dw &&
            dispatch_dw->out_count > 0u && dispatch_dw->out_cmds_ptr) {
            bs_wine_hw_input_sink_fn_t sink =
                __atomic_load_n(&g_wine_unix.hw_input_sink, __ATOMIC_ACQUIRE);
            if (sink) {
                (void)sink((const void *)(uintptr_t)dispatch_dw->out_cmds_ptr,
                           dispatch_dw->out_count);
                dispatch_dw->out_count = 0u;
            }
        }
        if (is_wow64 && dw) dw->out_count = dw_copy.out_count;
        return 0u;
    }
    if (da->op == BS_INGRESS_OP_DISP_WAKE) {
        __atomic_store_n(&g_wine_unix.dedicated_waiter_active, 0, __ATOMIC_RELEASE);
    }
    da->out_status = is_wow64 ? wow64_dispatch_payload(rt, da->op, payload)
                              : bs_ingress_dispatch(rt, da->op, payload);
    unix_rt_release_kind(0);
    return 0u;
}

static uint32_t unix_dispatch(void *p_args) {
    return unix_dispatch_impl(p_args, 0);
}

static uint32_t wow64_unix_dispatch(void *p_args) {
    return unix_dispatch_impl(p_args, 1);
}

__attribute__((visibility("default")))
void bs_wine_unixlib_set_hw_input_sink(bs_wine_hw_input_sink_fn_t sink) {
    __atomic_store_n(&g_wine_unix.hw_input_sink, sink, __ATOMIC_RELEASE);
}

__attribute__((visibility("default")))
void bs_wine_unixlib_set_cmd_wake_cb(bs_wine_cmd_wake_fn_t cb) {
    __atomic_store_n(&g_wine_unix.cmd_wake_cb, cb, __ATOMIC_RELEASE);
    pthread_mutex_lock(&g_wine_unix.mtx);
    if (g_wine_unix.rt) {
        bs_ingress_rt_set_cmd_wake_cb(g_wine_unix.rt, cb ? unix_cmd_wake_trampoline : NULL, NULL);
    }
    pthread_mutex_unlock(&g_wine_unix.mtx);
}

__attribute__((visibility("default")))
int bs_wine_unixlib_has_dedicated_waiter(void) {
    return __atomic_load_n(&g_wine_unix.dedicated_waiter_active, __ATOMIC_ACQUIRE);
}

static int unix_dispatch_or_cache_cursor(uint32_t op, void *args) {
    if (!args) return BS_INGRESS_ERR_INVALID;
    pthread_mutex_lock(&g_wine_unix.mtx);
    bs_ingress_rt_t *rt = g_wine_unix.rt;
    uint32_t mode = __atomic_load_n(&g_wine_unix.win_mode, __ATOMIC_ACQUIRE);
    if (!rt || mode != BS_INGRESS_WINDOW_FULL) {
        if (op == BS_INGRESS_OP_DISP_SET_CURSOR) {
            unix_store_pending_cursor_locked((const bs_ingress_disp_cursor_t *)args);
        } else {
            g_wine_unix.has_pending_clip  = 1;
            g_wine_unix.pending_clip_mode = ((const bs_ingress_disp_cursor_clip_t *)args)->mode;
        }
        pthread_mutex_unlock(&g_wine_unix.mtx);
        return BS_INGRESS_OK;
    }
    int acquired = unix_rt_try_add_reg_ref_locked();
    pthread_mutex_unlock(&g_wine_unix.mtx);
    if (!acquired) return BS_INGRESS_ERR_INVALID;
    int rc = bs_ingress_dispatch(rt, op, args);
    unix_rt_release_kind(0);
    return rc;
}

__attribute__((visibility("default")))
int bs_wine_unixlib_ensure_and_dispatch(uint32_t op, void *args, uint32_t default_windowed) {
    /* Shot 77: Cursor updates before Vulkan/GDI runtime startup must cache without
     * prematurely creating a runtime, then replay automatically on unix_start(). */
    if (op == BS_INGRESS_OP_DISP_SET_CURSOR || op == BS_INGRESS_OP_DISP_SET_CURSOR_CLIP) {
        return unix_dispatch_or_cache_cursor(op, args);
    }

    bs_ingress_rt_t *rt = unix_rt_acquire_kind(0);
    uint32_t cur_mode = __atomic_load_n(&g_wine_unix.win_mode, __ATOMIC_ACQUIRE);
    if (!rt || unix_window_mode_rank(default_windowed) > unix_window_mode_rank(cur_mode)) {
        if (rt) unix_rt_release_kind(0);
        bs_wine_start_args_t sa;
        (void)bs_mem_zero(NULL, &sa, sizeof(sa));
        sa.abi_version   = BS_INGRESS_ABI_VERSION;
        sa.windowed      = default_windowed;
        sa.async_workers = 2u;
        if (unix_start(&sa) != 0u) return BS_INGRESS_ERR_FAILED;
        rt = unix_rt_acquire_kind(0);
        if (!rt) return BS_INGRESS_ERR_FAILED;
    }
    int rc = bs_ingress_dispatch(rt, op, args);
    unix_rt_release_kind(0);
    return rc;
}

static uint32_t unix_stop_impl(uint32_t drain_timeout_ms) {
    pthread_mutex_lock(&g_wine_unix.mtx);
    if (!g_wine_unix.rt &&
        __atomic_load_n(&g_wine_unix.starting_in_progress, __ATOMIC_ACQUIRE) != 0 &&
        !pthread_main_np()) {
        pthread_mutex_unlock(&g_wine_unix.mtx);
        (void)bs_waitword_wait(&g_wine_unix.stop_ww, unix_not_starting_pred,
                               &g_wine_unix, drain_timeout_ms);
        pthread_mutex_lock(&g_wine_unix.mtx);
    }
    bs_ingress_rt_t *rt = g_wine_unix.rt;
    int was_windowed    = g_wine_unix.windowed;
    if (!rt) {
        pthread_mutex_unlock(&g_wine_unix.mtx);
        return 0u;
    }
    __atomic_store_n(&g_wine_unix.stopping_in_progress, 1, __ATOMIC_RELEASE);
    __atomic_fetch_or(&g_wine_unix.rt_refs, BS_WINE_RT_STOPPING_BIT, __ATOMIC_ACQ_REL);
    __atomic_store_n(&g_wine_unix.rt, NULL, __ATOMIC_RELEASE);
    __atomic_store_n(&g_wine_unix.dedicated_waiter_active, 0, __ATOMIC_RELEASE);
    g_wine_unix.windowed = 0;
    __atomic_store_n(&g_wine_unix.win_mode, BS_INGRESS_WINDOW_HEADLESS, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_wine_unix.mtx);

    /* Unblock any dedicated display-command waiter and drain non-blocking dispatches
     * outside g_wine_unix.mtx so concurrent callers never deadlock behind mtx. */
    (void)bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_WAKE, NULL);
    int drain_rc = bs_waitword_wait(&g_wine_unix.stop_ww, unix_rt_reg_idle_pred,
                                    &g_wine_unix, drain_timeout_ms);

    if (drain_rc == BS_FUTEX_OK) {
        int waiter_rc = bs_waitword_wait(&g_wine_unix.stop_ww, unix_rt_waiter_idle_pred,
                                         &g_wine_unix, BS_WINE_WAITER_DRAIN_TIMEOUT_MS);
        if (waiter_rc != BS_FUTEX_OK) {
            bs_ingress_rt_shutdown_non_appkit(rt);
        } else if (was_windowed) {
            int ran = run_sync_on_main_runloop_timeout(^{
                bs_ingress_rt_destroy(rt);
            }, BS_WINE_STOP_RUNLOOP_TIMEOUT_MS);
            if (!ran) {
                bs_ingress_rt_shutdown_non_appkit(rt);
            }
        } else {
            bs_ingress_rt_destroy(rt);
        }
    }

    pthread_mutex_lock(&g_wine_unix.mtx);
    __atomic_store_n(&g_wine_unix.stopping_in_progress, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_wine_unix.mtx);
    bs_waitword_wake_all(&g_wine_unix.stop_ww);
    return 0u;
}

static uint32_t unix_stop(void *p_args) {
    (void)p_args;
    return unix_stop_impl(BS_WINE_STOP_DRAIN_TIMEOUT_MS);
}

__attribute__((destructor))
static void bs_wine_unixlib_on_unload(void) {
    (void)unix_stop_impl(BS_WINE_UNLOAD_DRAIN_TIMEOUT_MS);
}

typedef uint32_t (*bs_wine_unixlib_entry_t)(void *args);

__attribute__((visibility("default")))
const bs_wine_unixlib_entry_t __wine_unix_call_funcs[] = {
    unix_start,
    unix_dispatch,
    unix_stop,
};

__attribute__((visibility("default")))
const bs_wine_unixlib_entry_t __wine_unix_call_wow64_funcs[] = {
    wow64_unix_start,
    wow64_unix_dispatch,
    unix_stop,
};
