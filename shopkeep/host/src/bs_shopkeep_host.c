/*
 * Blacksmith/shopkeep/host/src/bs_shopkeep_host.c
 * Sealed Pure-C23 Wine/Vulkan-Free Blacksmith Forge Composition Root.
 *
 * Owns the canonical native macOS runtime stack (bs_window + bs_core + bs_forge
 * + bs_host_hud + "host.window.v1"), fenced callback quiescing, and strict
 * reverse-DAG teardown. Zero Wine/FEX/Vulkan/GDI/Win32 dependencies; zero globals.
 */
#include "bs_shopkeep_host.h"
#include "bs_shopkeep_host_hud.h"
#include "bs_shopkeep_host_plugin.h"
#include "bs_shopkeep_host_policy.h"
#include "bs_shopkeep_host_postfx.h"
#include "bs_shopkeep_config.h"
#include "bs_shopkeep_hotkeys.h"
#include "bs_shopkeep_version.h"

#include "bs_anvil.h"
#include "bs_bellows_futex.h"
#include "bs_bellows_lock.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"
#include "bs_smelter.h"
#include "bs_core_command_contract.h"
#include "bs_core_memory_contract.h"
#include "bs_core_polish_contract.h"
#include "bs_core_resource_contract.h"
#include "bs_core_sync_contract.h"
#include "bs_forge_audio_contract.h"
#include "bs_forge_config_contract.h"
#include "bs_forge_frame_contract.h"
#include "bs_forge_shader_contract.h"
#include "bs_forge_temper_contract.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

_Static_assert(sizeof(bs_host_frame_service_v1_t) == sizeof(bs_forge_frame_service_v1_t) &&
               offsetof(bs_host_frame_service_v1_t, anvil) == offsetof(bs_forge_frame_service_v1_t, anvil) &&
               offsetof(bs_host_frame_service_v1_t, cmd) == offsetof(bs_forge_frame_service_v1_t, cmd) &&
               offsetof(bs_host_frame_service_v1_t, vt) == offsetof(bs_forge_frame_service_v1_t, vt),
               "bs_host_frame_service_v1_t must match bs_forge_frame_service_v1_t ABI layout");

struct bs_host {
    bs_mem_t                   *host_mem;
    bs_nibbler_t               *nibbler;
    bs_window_t                *win;
    bs_core_t                   *core;
    bs_anvil_t                   *anvil;
    bs_forge_frame_contract_v1_t  frame_vt;
    bs_host_frame_service_v1_t    frame_svc;
    bs_smelter_ctx_t             *smelter;
    bs_forge_shader_contract_v1_t shader_vt;
    bs_forge_shader_service_v1_t  shader_svc;
    bs_forge_t                   *forge;
    bs_host_hud_t              *hud;
    bs_host_plugins_t          *plugins;
    bs_host_policy_t           *policy;
    bs_display_metrics_t        disp_metrics;
    bs_lock_t                   win_promote_lock;
    bs_lock_t                   uma_op_lock;
    bs_lock_t                   uma_lock;
    uint8_t                    *uma_pool;
    uint32_t                    uma_pool_bytes;
    uint8_t                     uma_pool_owned;
    char                        renderer_tag[32];
    bs_lock_t                   title_lock;
    char                        game_title[128];
    char                        active_patron[48];
    uint8_t                     active_patron_explicit;
    uint8_t                     active_patron_rank; /* 1 = driver.vk, 2 = higher-level driver.* */
    int                         quit_requested;

    /* Teardown quiesce barrier for live Window/Core callbacks */
    int                         tearing_down;
    uint32_t                    cb_inflight;
    bs_waitword_t               cb_ww;

    /* Optional post-dispatch / hotkey observers */
    bs_host_post_event_cb_t     on_post_event;
    bs_host_hotkey_cb_t         on_hotkey;
    void                       *event_user_ctx;

    /* Optional isolated Steam Overlay channel */
    bs_overlay_id_t             steam_overlay_id;
    int (*steam_overlay_needs_present)(void);
    uint8_t                     ovl_seen_active;
    uint8_t                     ovl_probe_cached;
    uint64_t                    ovl_last_probe_ns;
    uint64_t                    ovl_inactive_since_ns;

    bs_host_window_service_v1_t win_svc;
    bs_forge_audio_contract_v1_t audio_vt;
    bs_forge_audio_service_v1_t  audio_svc;
    bs_config_paths_t            config_paths;
    bs_forge_config_contract_v1_t config_vt;
    bs_forge_config_service_v1_t  config_svc;

    /* Dynamic Nibbler / HUD hotkeys with live mtime hot-reload */
    bs_lock_t                       hotkeys_lock;
    bs_window_hotkey_table_t        hotkeys;
    bs_window_patron_hotkey_table_t patron_hk_defaults;
    bs_window_patron_hotkey_table_t patron_hk_overrides;
    bs_window_patron_hotkey_table_t patron_hotkeys;
    char                            hotkeys_path[512];
    int64_t                  hotkeys_mtime;
    uint64_t                 hotkeys_size;
    uint64_t                 hotkeys_last_poll_ns;
};

static int host_cb_idle_pred(void *p) {
    const bs_host_t *h = (const bs_host_t *)p;
    return (__atomic_load_n(&h->cb_inflight, __ATOMIC_SEQ_CST) == 0u) ? 1 : 0;
}

static int host_cb_enter(bs_host_t *h) {
    if (!h) return 0;
    if (__atomic_load_n(&h->tearing_down, __ATOMIC_ACQUIRE) != 0) return 0;
    __atomic_fetch_add(&h->cb_inflight, 1u, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&h->tearing_down, __ATOMIC_SEQ_CST) != 0) {
        if (__atomic_sub_fetch(&h->cb_inflight, 1u, __ATOMIC_SEQ_CST) == 0u) {
            bs_waitword_wake_all(&h->cb_ww);
        }
        return 0;
    }
    return 1;
}

static void host_cb_leave(bs_host_t *h) {
    if (__atomic_sub_fetch(&h->cb_inflight, 1u, __ATOMIC_SEQ_CST) == 0u) {
        if (__atomic_load_n(&h->tearing_down, __ATOMIC_SEQ_CST) != 0) {
            bs_waitword_wake_all(&h->cb_ww);
        }
    }
}

static int host_dispatch_fenced(bs_host_t *h, uint32_t kind, const void *body, uint32_t len) {
    if (!body || !host_cb_enter(h)) return BS_FORGE_OK;
    int rc = BS_FORGE_OK;
    if (h->forge) {
        rc = bs_forge_dispatch_event(h->forge, kind, body, len);
        if (h->on_post_event) {
            h->on_post_event(h->event_user_ctx, kind, body, len, rc);
        }
    }
    host_cb_leave(h);
    return rc;
}

static int host_on_win_event(void *user_ctx, const bs_window_event_t *ev) {
    bs_host_t *h = (bs_host_t *)user_ctx;
    if (!ev) return BS_WINDOW_OK;
    if (ev->event_type == BS_WINDOW_EVENT_CLOSE && host_cb_enter(h)) {
        __atomic_store_n(&h->quit_requested, 1, __ATOMIC_RELEASE);
        if (h->win) bs_window_post_quit(h->win);
        host_cb_leave(h);
    }
    int rc = host_dispatch_fenced(h, BS_FORGE_EVENT_WINDOW, ev, (uint32_t)sizeof(*ev));
    return (rc == BS_FORGE_OK || rc == BS_FORGE_CONSUMED) ? BS_WINDOW_OK : BS_WINDOW_ERR_DROPPED;
}

static int host_on_input_event(void *user_ctx, const bs_input_event_t *ev) {
    bs_host_t *h = (bs_host_t *)user_ctx;
    if (h && ev && host_cb_enter(h)) {
        if (h->forge) {
            bs_host_postfx_on_input(
                h->nibbler,
                (const bs_forge_polish_service_v1_t *)bs_forge_lookup_service(
                    h->forge, BS_FORGE_SERVICE_POLISH_V1),
                ev);
        }
        host_cb_leave(h);
    }
    int rc = host_dispatch_fenced(h, BS_FORGE_EVENT_INPUT, ev, (uint32_t)sizeof(*ev));
    return (rc == BS_FORGE_OK || rc == BS_FORGE_CONSUMED) ? BS_WINDOW_OK : BS_WINDOW_ERR_DROPPED;
}

static int host_on_gamepad_event(void *user_ctx, const bs_gamepad_event_t *ev) {
    int rc = host_dispatch_fenced((bs_host_t *)user_ctx, BS_FORGE_EVENT_GAMEPAD, ev, (uint32_t)sizeof(*ev));
    return (rc == BS_FORGE_OK || rc == BS_FORGE_CONSUMED) ? BS_WINDOW_OK : BS_WINDOW_ERR_DROPPED;
}

static bs_window_t *host_load_win(const bs_host_t *h) {
    return h ? __atomic_load_n(&h->win, __ATOMIC_ACQUIRE) : NULL;
}

static bs_host_hud_t *host_load_hud(const bs_host_t *h) {
    return h ? __atomic_load_n(&h->hud, __ATOMIC_ACQUIRE) : NULL;
}

static void host_copy_patron_hk_tbl(bs_window_patron_hotkey_table_t *dst,
                                    const bs_window_patron_hotkey_table_t *src) {
    (void)bs_mem_copy(NULL, dst, sizeof(*dst), src, sizeof(*src));
}

static void host_rebuild_patron_hotkeys_locked(bs_host_t *h) {
    host_copy_patron_hk_tbl(&h->patron_hotkeys, &h->patron_hk_defaults);
    bs_shopkeep_hotkeys_merge_patron_overrides(&h->patron_hotkeys, &h->patron_hk_overrides);
}

static void host_poll_hotkeys_reload(bs_host_t *h, bs_window_t *win) {
    if (!h || !win) return;
    uint64_t now_ns  = bs_os_uptime_ns();
    uint64_t last_ns = __atomic_load_n(&h->hotkeys_last_poll_ns, __ATOMIC_RELAXED);
    if (last_ns != 0ull && now_ns >= last_ns && (now_ns - last_ns) < 2000000000ull) return;
    if (!__atomic_compare_exchange_n(&h->hotkeys_last_poll_ns, &last_ns, now_ns,
                                     0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        return;
    }
    char path[512];
    int64_t prev_mtime = 0;
    uint64_t prev_size = 0u;
    bs_lock_lock(&h->hotkeys_lock);
    (void)bs_mem_copy(NULL, path, sizeof(path), h->hotkeys_path, sizeof(path));
    prev_mtime = h->hotkeys_mtime;
    prev_size  = h->hotkeys_size;
    bs_lock_unlock(&h->hotkeys_lock);
    if (!path[0]) return;

    bs_os_stat_t st;
    int exists = (bs_os_stat(path, &st) == 0 && !st.is_dir);
    if (!exists) {
        if (prev_mtime == 0 && prev_size == 0u) return;
        bs_window_hotkey_table_t defs;
        bs_window_patron_hotkey_table_t ptbl;
        bs_shopkeep_hotkeys_defaults(&defs);
        bs_lock_lock(&h->hotkeys_lock);
        h->hotkeys       = defs;
        h->hotkeys_mtime = 0;
        h->hotkeys_size  = 0u;
        bs_shopkeep_hotkeys_patron_table_init(&h->patron_hk_overrides);
        host_rebuild_patron_hotkeys_locked(h);
        host_copy_patron_hk_tbl(&ptbl, &h->patron_hotkeys);
        bs_lock_unlock(&h->hotkeys_lock);
        bs_window_set_hotkeys(win, &defs);
        bs_window_set_patron_hotkeys(win, &ptbl);
        return;
    }
    if (st.mtime_sec == prev_mtime && st.byte_size == prev_size) return;

    bs_window_hotkey_table_t tbl;
    bs_window_patron_hotkey_table_t povr, ptbl;
    if (bs_shopkeep_hotkeys_load_file(path, &tbl) != BS_HOTKEYS_OK) return;
    if (bs_shopkeep_hotkeys_load_patron_file(path, &povr) != BS_HOTKEYS_OK) {
        bs_shopkeep_hotkeys_patron_table_init(&povr);
    }
    bs_lock_lock(&h->hotkeys_lock);
    h->hotkeys       = tbl;
    h->hotkeys_mtime = st.mtime_sec;
    h->hotkeys_size  = st.byte_size;
    host_copy_patron_hk_tbl(&h->patron_hk_overrides, &povr);
    host_rebuild_patron_hotkeys_locked(h);
    host_copy_patron_hk_tbl(&ptbl, &h->patron_hotkeys);
    bs_lock_unlock(&h->hotkeys_lock);
    bs_window_set_hotkeys(win, &tbl);
    bs_window_set_patron_hotkeys(win, &ptbl);
}

static void host_on_core_present(void *user_ctx, uint64_t flip_count) {
    bs_host_t *h = (bs_host_t *)user_ctx;
    if (!host_cb_enter(h)) return;
    bs_window_t *win = host_load_win(h);
    bs_host_hud_t *hud = host_load_hud(h);
    if (win) {
        bs_window_notify_present(win, flip_count);
        host_poll_hotkeys_reload(h, win);
    }
    if (hud) bs_host_hud_on_present(hud);
    host_cb_leave(h);
}

static void host_on_win_hotkey(void *user_ctx, uint32_t hotkey_id) {
    bs_host_t *h = (bs_host_t *)user_ctx;
    if (!host_cb_enter(h)) return;
    bs_host_hud_t *hud = host_load_hud(h);
    if (hud) bs_host_hud_on_hotkey(hud, hotkey_id);
    if (h->on_hotkey) h->on_hotkey(h->event_user_ctx, hotkey_id);
    host_cb_leave(h);
    (void)host_dispatch_fenced(h, BS_FORGE_EVENT_HOTKEY, &hotkey_id, (uint32_t)sizeof(hotkey_id));
}

static void host_on_win_patron_hotkey(void *user_ctx, const bs_patron_hotkey_event_t *ev) {
    bs_host_t *h = (bs_host_t *)user_ctx;
    if (!h || !ev) return;
    (void)host_dispatch_fenced(h, BS_FORGE_EVENT_PATRON_HOTKEY, ev, (uint32_t)sizeof(*ev));
}

static void host_on_present_surface(void *user_ctx, void *iosurface_ref,
                                    uint32_t w, uint32_t h_px, uint32_t is_edr) {
    bs_host_t *h = (bs_host_t *)user_ctx;
    if (!host_cb_enter(h)) return;
    bs_window_t *win = host_load_win(h);
    if (win) bs_window_present_iosurface(win, iosurface_ref, w, h_px, is_edr);
    host_cb_leave(h);
}

static void host_on_overlay_set_visible(void *user_ctx, uint32_t visible) {
    bs_host_t *h = (bs_host_t *)user_ctx;
    if (!host_cb_enter(h)) return;
    bs_window_t *win = host_load_win(h);
    if (win && h->steam_overlay_id != 0u) {
        bs_window_overlay_set_visible(win, h->steam_overlay_id, visible ? 1u : 0u);
    }
    host_cb_leave(h);
}

static int host_overlay_needs_present(void *user_ctx) {
    bs_host_t *h = (bs_host_t *)user_ctx;
    if (!host_cb_enter(h)) return 0;
    uint64_t now_ns = bs_forge_now_ns();
    bs_window_t *win = host_load_win(h);
    int any_inter = (win && bs_window_overlay_any_interactive(win)) ? 1 : 0;
    int needs = 0;
    if (h->steam_overlay_needs_present) {
        /* Throttle Steam's BOverlayNeedsPresent() off-render: 5 Hz idle (cuts Thread-0 IPC lock
         * contention by 3x), 15 Hz while active, immediate on Shift+Tab interactive open. */
        uint64_t probe_dt = (any_inter || h->ovl_probe_cached) ? 66000000ull : 200000000ull;
        if (h->ovl_last_probe_ns == 0ull || (now_ns - h->ovl_last_probe_ns) >= probe_dt ||
            (any_inter && !h->ovl_probe_cached)) {
            h->ovl_last_probe_ns = now_ns;
            h->ovl_probe_cached  = h->steam_overlay_needs_present() ? 1u : 0u;
        }
        needs = (int)h->ovl_probe_cached;
    }
    if (win && h->steam_overlay_id != 0u && h->steam_overlay_needs_present) {
        if (any_inter) {
            if (needs) {
                h->ovl_seen_active       = 1u;
                h->ovl_inactive_since_ns = 0ull;
            } else if (h->ovl_seen_active) {
                if (h->ovl_inactive_since_ns == 0ull) {
                    h->ovl_inactive_since_ns = now_ns;
                } else if ((now_ns - h->ovl_inactive_since_ns) >= 300000000ull) {
                    h->ovl_seen_active       = 0u;
                    h->ovl_inactive_since_ns = 0ull;
                    bs_window_overlay_set_interactive(win, h->steam_overlay_id, 0u);
                }
            }
        } else {
            h->ovl_seen_active       = 0u;
            h->ovl_inactive_since_ns = 0ull;
        }
    }
    int ret = h->steam_overlay_needs_present ? (needs || any_inter) : any_inter;
    host_cb_leave(h);
    return ret;
}

/* ---- Published "host.window.v1" Tell-Don't-Ask Service Methods ---- */

static int host_svc_has_window(const void *ctx) {
    return host_load_win((const bs_host_t *)ctx) ? 1 : 0;
}

static void host_svc_get_metrics(const void *ctx, bs_display_metrics_t *out) {
    const bs_host_t *h = (const bs_host_t *)ctx;
    if (!out) return;
    if (h) *out = h->disp_metrics;
    else (void)bs_mem_zero(NULL, out, sizeof(*out));
}

static void host_svc_set_fullscreen(void *ctx, uint32_t enable) {
    bs_window_t *win = host_load_win((const bs_host_t *)ctx);
    if (win) bs_window_set_fullscreen(win, enable);
}

static void host_svc_set_rel_hint(void *ctx, int hint) {
    bs_window_t *win = host_load_win((const bs_host_t *)ctx);
    if (win) bs_window_set_relative_hint(win, hint);
}

static void host_svc_set_cursor(void *ctx, const bs_cursor_snapshot_t *snap) {
    bs_window_t *win = host_load_win((const bs_host_t *)ctx);
    if (win && snap) bs_window_set_cursor(win, snap);
}

static void host_svc_set_cursor_clip(void *ctx, uint32_t mode) {
    bs_window_t *win = host_load_win((const bs_host_t *)ctx);
    if (win) bs_window_set_cursor_clip(win, mode);
}

static void host_svc_get_cursor_dbg(const void *ctx, bs_cursor_debug_state_t *out) {
    bs_window_t *win = host_load_win((const bs_host_t *)ctx);
    if (!out) return;
    if (win) bs_window_get_cursor_debug_state(win, out);
    else (void)bs_mem_zero(NULL, out, sizeof(*out));
}

static void host_svc_ensure_loop(void *ctx) {
    bs_window_t *win = host_load_win((const bs_host_t *)ctx);
    if (win) bs_window_ensure_app_loop(win);
}

static void host_svc_request_quit(void *ctx) {
    bs_host_request_quit((bs_host_t *)ctx);
}

static void host_copy_cstr(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    if (!src || !src[0]) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    (void)bs_mem_copy(NULL, dst, cap, src, n);
    dst[n] = '\0';
}

static void host_format_window_title_locked(const bs_host_t *h, char *out, size_t cap) {
    if (!out || cap == 0u) return;
    if (!h) { (void)snprintf(out, cap, "Blacksmith " BS_VER_STRING); return; }
    if (h->game_title[0] && h->active_patron[0]) {
        (void)snprintf(out, cap, "%s — Running on %s · Blacksmith " BS_VER_STRING,
                       h->game_title, h->active_patron);
    } else if (h->active_patron[0]) {
        (void)snprintf(out, cap, "Blacksmith " BS_VER_STRING " — Running on %s",
                       h->active_patron);
    } else if (h->game_title[0]) {
        (void)snprintf(out, cap, "%s — Blacksmith " BS_VER_STRING, h->game_title);
    } else {
        (void)snprintf(out, cap, "Blacksmith " BS_VER_STRING);
    }
}

static void host_sync_title_and_hud(bs_host_t *h) {
    if (!h) return;
    char title_buf[256];
    char patron_buf[48];
    bs_lock_lock(&h->title_lock);
    host_format_window_title_locked(h, title_buf, sizeof(title_buf));
    host_copy_cstr(patron_buf, sizeof(patron_buf), h->active_patron);
    bs_lock_unlock(&h->title_lock);

    bs_window_t *win = host_load_win(h);
    if (win) bs_window_set_title(win, title_buf);
    bs_host_hud_t *hud = host_load_hud(h);
    if (hud && patron_buf[0]) bs_host_hud_set_tags(hud, patron_buf, NULL);
}

static void host_register_patron_hotkeys(bs_host_t *h, const char *stem,
                                         const bs_patron_hotkey_spec_t *hk) {
    if (!h || !stem || !stem[0] || !hk || hk->count == 0u) return;
    uint32_t cnt = (hk->count <= BS_PATRON_HOTKEY_MAX_PER) ? hk->count : BS_PATRON_HOTKEY_MAX_PER;
    bs_window_patron_hotkey_table_t snap;
    bs_lock_lock(&h->hotkeys_lock);
    for (uint32_t i = 0u; i < cnt; i++) {
        const bs_patron_hotkey_decl_t *d = &hk->items[i];
        if (!d->action_id[0]) continue;
        int found = 0;
        for (uint32_t j = 0u; j < h->patron_hk_defaults.count; j++) {
            bs_patron_hotkey_entry_t *e = &h->patron_hk_defaults.entries[j];
            if (strcmp(e->patron_stem, stem) == 0 && strcmp(e->action_id, d->action_id) == 0) {
                e->bind = d->default_bind;
                found = 1;
                break;
            }
        }
        if (!found && h->patron_hk_defaults.count < BS_PATRON_HOTKEY_TABLE_MAX) {
            bs_patron_hotkey_entry_t *e = &h->patron_hk_defaults.entries[h->patron_hk_defaults.count++];
            host_copy_cstr(e->patron_stem, sizeof(e->patron_stem), stem);
            host_copy_cstr(e->action_id, sizeof(e->action_id), d->action_id);
            e->bind = d->default_bind;
        }
    }
    host_rebuild_patron_hotkeys_locked(h);
    host_copy_patron_hk_tbl(&snap, &h->patron_hotkeys);
    bs_lock_unlock(&h->hotkeys_lock);
    bs_window_t *win = host_load_win(h);
    if (win) bs_window_set_patron_hotkeys(win, &snap);
}

static void host_on_plugin_loaded(void *ctx, const bs_patron_manifest_t *m,
                                  const bs_patron_hotkey_spec_t *hk) {
    bs_host_t *h = (bs_host_t *)ctx;
    if (!h || !m || !m->stem[0]) return;
    if (hk && hk->count > 0u) host_register_patron_hotkeys(h, m->stem, hk);
    uint8_t rank = 0u;
    for (uint32_t i = 0u; i < m->provides_count; i++) {
        const char *cap = m->provides[i];
        if (strncmp(cap, "driver.", 7u) != 0) continue;
        if (strcmp(cap, "driver.display") == 0 || strcmp(cap, "driver.gdi") == 0) continue;
        uint8_t cand = (strcmp(cap, "driver.vk") == 0) ? 1u : 2u;
        if (cand > rank) rank = cand;
    }
    if (rank == 0u) return;

    char tag[48];
    if (m->version[0]) (void)snprintf(tag, sizeof(tag), "%s %s", m->stem, m->version);
    else               host_copy_cstr(tag, sizeof(tag), m->stem);

    int changed = 0;
    bs_lock_lock(&h->title_lock);
    if (!h->active_patron_explicit && rank >= h->active_patron_rank) {
        host_copy_cstr(h->active_patron, sizeof(h->active_patron), tag);
        host_copy_cstr(h->renderer_tag, sizeof(h->renderer_tag), tag);
        h->active_patron_rank = rank;
        changed = 1;
    }
    bs_lock_unlock(&h->title_lock);
    if (changed) host_sync_title_and_hud(h);
}

static void host_svc_set_hud_tags(void *ctx, const char *renderer_tag, const char *upscaler_tag) {
    bs_host_t *h = (bs_host_t *)ctx;
    if (!h) return;
    if (renderer_tag && renderer_tag[0]) {
        bs_lock_lock(&h->title_lock);
        host_copy_cstr(h->active_patron, sizeof(h->active_patron), renderer_tag);
        host_copy_cstr(h->renderer_tag, sizeof(h->renderer_tag), renderer_tag);
        h->active_patron_explicit = 1u;
        bs_lock_unlock(&h->title_lock);
        host_sync_title_and_hud(h);
    }
    bs_host_hud_t *hud = host_load_hud(h);
    if (hud && upscaler_tag) bs_host_hud_set_tags(hud, NULL, upscaler_tag);
}

static void host_svc_set_window_title(void *ctx, const char *game_title) {
    bs_host_set_window_title((bs_host_t *)ctx, game_title);
}

static void host_svc_set_active_patron(void *ctx, const char *patron_name,
                                       const char *patron_version) {
    bs_host_set_active_patron((bs_host_t *)ctx, patron_name, patron_version);
}

static bs_overlay_id_t host_svc_ovl_create(void *ctx, const bs_overlay_desc_t *desc) {
    bs_window_t *win = host_load_win((const bs_host_t *)ctx);
    return (win && desc) ? bs_window_overlay_create(win, desc) : 0u;
}

static void host_svc_ovl_destroy(void *ctx, bs_overlay_id_t id) {
    bs_window_t *win = host_load_win((const bs_host_t *)ctx);
    if (win && id != 0u) bs_window_overlay_destroy(win, id);
}

static void host_svc_ovl_set_visible(void *ctx, bs_overlay_id_t id, uint32_t visible) {
    bs_window_t *win = host_load_win((const bs_host_t *)ctx);
    if (win && id != 0u) bs_window_overlay_set_visible(win, id, visible);
}

static void host_svc_ovl_set_interactive(void *ctx, bs_overlay_id_t id, uint32_t interactive) {
    bs_window_t *win = host_load_win((const bs_host_t *)ctx);
    if (win && id != 0u) bs_window_overlay_set_interactive(win, id, interactive);
}

static void host_svc_ovl_set_anchor(void *ctx, bs_overlay_id_t id, uint32_t anchor) {
    bs_window_t *win = host_load_win((const bs_host_t *)ctx);
    if (win && id != 0u) bs_window_overlay_set_anchor(win, id, anchor);
}

static void host_svc_ovl_set_custom_rect(void *ctx, bs_overlay_id_t id,
                                         float x, float y, float w, float h_pt) {
    bs_window_t *win = host_load_win((const bs_host_t *)ctx);
    if (win && id != 0u) bs_window_overlay_set_custom_rect(win, id, x, y, w, h_pt);
}

static void host_svc_ovl_set_opacity(void *ctx, bs_overlay_id_t id, float opacity) {
    bs_window_t *win = host_load_win((const bs_host_t *)ctx);
    if (win && id != 0u) bs_window_overlay_set_opacity(win, id, opacity);
}

static void host_svc_get_picture_rect(const void *ctx, bs_window_rect_t *out_rect) {
    bs_window_t *win = host_load_win((const bs_host_t *)ctx);
    if (!out_rect) return;
    if (win) bs_window_get_picture_rect(win, out_rect);
    else (void)bs_mem_zero(NULL, out_rect, sizeof(*out_rect));
}

static int host_svc_ovl_present(void *ctx, bs_overlay_id_t id,
                                void *iosurface_ref, uint32_t w, uint32_t h_px) {
    bs_window_t *win = host_load_win((const bs_host_t *)ctx);
    if (!win || id == 0u || !iosurface_ref) return BS_WINDOW_ERR_INVALID;
    return bs_window_overlay_present_iosurface(win, id, iosurface_ref, w, h_px);
}

static void *host_svc_ovl_get_layer(void *ctx, bs_overlay_id_t id) {
    bs_window_t *win = host_load_win((const bs_host_t *)ctx);
    return (win && id != 0u) ? bs_window_overlay_get_metal_layer(win, id) : NULL;
}

static int host_svc_ovl_any_interactive(const void *ctx) {
    bs_window_t *win = host_load_win((const bs_host_t *)ctx);
    return win ? bs_window_overlay_any_interactive(win) : 0;
}

static int host_svc_get_gamepad_state(const void *ctx, uint32_t player_index,
                                      bs_gamepad_state_t *out_state) {
    bs_window_t *win = host_load_win((const bs_host_t *)ctx);
    if (!out_state) return BS_WINDOW_ERR_INVALID;
    (void)bs_mem_zero(NULL, out_state, sizeof(*out_state));
    return win ? bs_window_get_gamepad_state(win, player_index, out_state)
               : BS_WINDOW_ERR_INVALID;
}

static int host_svc_set_gamepad_rumble(void *ctx, uint32_t player_index,
                                       float low_freq, float high_freq, uint32_t duration_ms) {
    bs_window_t *win = host_load_win((const bs_host_t *)ctx);
    return win ? bs_window_set_gamepad_rumble(win, player_index, low_freq, high_freq, duration_ms)
               : BS_WINDOW_ERR_INVALID;
}

static void host_svc_present_game_iosurface(void *ctx, void *iosurface_ref,
                                            uint32_t w, uint32_t h_px, uint32_t is_edr) {
    bs_window_t *win = host_load_win((const bs_host_t *)ctx);
    if (win && iosurface_ref) {
        bs_window_present_iosurface(win, iosurface_ref, w, h_px, is_edr);
    }
}

static void host_init_win_svc(bs_host_t *h) {
    h->win_svc.size                      = (uint32_t)sizeof(h->win_svc);
    h->win_svc.abi_version               = BS_HOST_WINDOW_ABI_V1;
    h->win_svc.ctx                       = h;
    h->win_svc.has_window                = host_svc_has_window;
    h->win_svc.get_display_metrics       = host_svc_get_metrics;
    h->win_svc.set_fullscreen            = host_svc_set_fullscreen;
    h->win_svc.set_relative_hint         = host_svc_set_rel_hint;
    h->win_svc.set_cursor                = host_svc_set_cursor;
    h->win_svc.set_cursor_clip           = host_svc_set_cursor_clip;
    h->win_svc.get_cursor_debug_state    = host_svc_get_cursor_dbg;
    h->win_svc.ensure_app_loop           = host_svc_ensure_loop;
    h->win_svc.request_quit              = host_svc_request_quit;
    h->win_svc.set_hud_tags              = host_svc_set_hud_tags;
    h->win_svc.overlay_create            = host_svc_ovl_create;
    h->win_svc.overlay_destroy           = host_svc_ovl_destroy;
    h->win_svc.overlay_set_visible       = host_svc_ovl_set_visible;
    h->win_svc.overlay_set_interactive   = host_svc_ovl_set_interactive;
    h->win_svc.overlay_set_anchor        = host_svc_ovl_set_anchor;
    h->win_svc.overlay_set_custom_rect   = host_svc_ovl_set_custom_rect;
    h->win_svc.overlay_set_opacity       = host_svc_ovl_set_opacity;
    h->win_svc.overlay_present_iosurface = host_svc_ovl_present;
    h->win_svc.overlay_get_metal_layer   = host_svc_ovl_get_layer;
    h->win_svc.overlay_any_interactive   = host_svc_ovl_any_interactive;
    h->win_svc.get_picture_rect          = host_svc_get_picture_rect;
    h->win_svc.get_gamepad_state         = host_svc_get_gamepad_state;
    h->win_svc.set_gamepad_rumble        = host_svc_set_gamepad_rumble;
    h->win_svc.present_game_iosurface    = host_svc_present_game_iosurface;
    h->win_svc.set_window_title          = host_svc_set_window_title;
    h->win_svc.set_active_patron         = host_svc_set_active_patron;
}

static int host_create_window_and_layers(bs_host_t *h, const bs_host_create_info_t *cfg,
                                         bs_window_t **out_win, void **out_layer,
                                         void **out_ovl_layer, int *out_iso) {
    *out_win = NULL; *out_layer = NULL; *out_ovl_layer = NULL; *out_iso = 0;
    if (cfg->window_mode == BS_HOST_WINDOW_HEADLESS) return BS_FORGE_OK;

    char composed_title[256];
    bs_lock_lock(&h->title_lock);
    if (cfg->window_title && cfg->window_title[0]) {
        host_copy_cstr(h->game_title, sizeof(h->game_title), cfg->window_title);
    }
    host_format_window_title_locked(h, composed_title, sizeof(composed_title));
    bs_lock_unlock(&h->title_lock);

    bs_window_create_info_t wci;
    (void)bs_mem_zero(h->host_mem, &wci, sizeof(wci));
    wci.width              = cfg->width;
    wci.height             = cfg->height;
    wci.title              = composed_title;
    wci.display_state_path = cfg->display_state_path;
    wci.on_window_event    = host_on_win_event;
    wci.on_input_event     = host_on_input_event;
    wci.on_gamepad_event   = host_on_gamepad_event;
    wci.user_ctx           = h;
    wci.start_fullscreen   = cfg->start_fullscreen;
    wci.disable_raw_mouse  = bs_forge_env_bool("BS_RAW_MOUSE", 1) ? 0u : 1u;
    wci.target_display     = cfg->target_display;
    bs_window_t *win = bs_window_create(&wci);
    if (!win) return BS_FORGE_ERR_NOMEM;
    bs_window_bind_display_metrics(win, &h->disp_metrics);
    *out_win = win;

    if (cfg->window_mode == BS_HOST_WINDOW_EXTERNAL_PRESENT) {
        return BS_FORGE_OK;
    }

    int iso = cfg->enable_steam_overlay_isolation
                  ? bs_forge_env_bool("BLACKSMITH_ISOLATE_OVERLAY", 0)
                  : 0;
    if (!iso) {
        *out_layer = bs_window_get_metal_layer(win);
        return BS_FORGE_OK;
    }
    *out_iso = 1;
    h->steam_overlay_needs_present = (int (*)(void))bs_os_dl_sym_default("BOverlayNeedsPresent");
    int (*steam_ovl_enabled)(void) = (int (*)(void))bs_os_dl_sym_default("IsOverlayEnabled");
    int has_ext = (h->steam_overlay_needs_present != NULL) ||
                  (steam_ovl_enabled && steam_ovl_enabled()) ||
                  bs_forge_env_bool("BLACKSMITH_FORCE_OVERLAY_CHANNEL", 0);
    if (has_ext) {
        bs_overlay_desc_t od;
        (void)bs_mem_zero(h->host_mem, &od, sizeof(od));
        od.kind    = BS_OVERLAY_KIND_METAL_LAYER;
        od.anchor  = BS_OVERLAY_ANCHOR_FULL_PICTURE;
        od.z_order = 100;
        od.name    = "steam_overlay";
        h->steam_overlay_id = bs_window_overlay_create(win, &od);
        if (h->steam_overlay_id != 0u) {
            /* Keep overlay CAMetalLayer hidden while idle -> 0 WindowServer SID:0x0 faults. */
            bs_window_overlay_set_visible(win, h->steam_overlay_id, 0u);
            *out_ovl_layer = bs_window_overlay_get_metal_layer(win, h->steam_overlay_id);
        }
    }
    return BS_FORGE_OK;
}

static void host_init_hotkeys_for_window(bs_host_t *h, bs_window_t *win) {
    char path[512];
    path[0] = '\0';
    bs_window_hotkey_table_t tbl;
    bs_window_patron_hotkey_table_t povr, ptbl;
    bs_shopkeep_hotkeys_defaults(&tbl);
    bs_shopkeep_hotkeys_patron_table_init(&povr);
    int64_t mtime = 0;
    uint64_t fsz  = 0u;

    if (bs_shopkeep_hotkeys_resolve_path(NULL, path, sizeof(path)) == BS_HOTKEYS_OK) {
        if (bs_shopkeep_hotkeys_load_file(path, &tbl) == BS_HOTKEYS_OK) {
            (void)bs_shopkeep_hotkeys_load_patron_file(path, &povr);
            bs_os_stat_t st;
            if (bs_os_stat(path, &st) == 0 && !st.is_dir) {
                mtime = st.mtime_sec;
                fsz   = st.byte_size;
            }
        }
    } else {
        (void)bs_shopkeep_hotkeys_default_save_path(NULL, path, sizeof(path));
    }

    bs_lock_lock(&h->hotkeys_lock);
    if (!h->hotkeys_path[0]) {
        h->hotkeys       = tbl;
        h->hotkeys_mtime = mtime;
        h->hotkeys_size  = fsz;
        host_copy_patron_hk_tbl(&h->patron_hk_overrides, &povr);
        host_rebuild_patron_hotkeys_locked(h);
        size_t n = strlen(path);
        if (n >= sizeof(h->hotkeys_path)) n = sizeof(h->hotkeys_path) - 1u;
        if (n > 0u) (void)bs_mem_copy(NULL, h->hotkeys_path, sizeof(h->hotkeys_path), path, n);
        h->hotkeys_path[n] = '\0';
    } else {
        tbl = h->hotkeys;
    }
    host_copy_patron_hk_tbl(&ptbl, &h->patron_hotkeys);
    bs_lock_unlock(&h->hotkeys_lock);
    __atomic_store_n(&h->hotkeys_last_poll_ns, bs_os_uptime_ns(), __ATOMIC_RELEASE);
    bs_window_set_hotkeys(win, &tbl);
    bs_window_set_patron_hotkeys(win, &ptbl);
}

static void host_attach_window_hud(bs_host_t *h, bs_window_t *win, const char *renderer_tag) {
    if (!h || !win || !h->core) return;
    int show_hud        = bs_forge_env_bool("BLACKSMITH_HUD", 0);
    const char *hud_pos = bs_forge_env_path("BLACKSMITH_HUD_POS");
    const char *tag     = (renderer_tag && renderer_tag[0]) ? renderer_tag
                                                            : (h->renderer_tag[0] ? h->renderer_tag : NULL);
    const bs_temper_profile_t *tp = bs_host_get_temper_profile(h);
    bs_host_hud_t *hud  = bs_host_hud_create(h->host_mem, win, h->core, h->nibbler, tp,
                                             show_hud, hud_pos, tag);
    if (tp && tp->chip_name[0] != '\0') {
        bs_window_set_gpu_label(win, tp->chip_name);
        bs_window_publish_display_state(win, &h->disp_metrics);
    }
    __atomic_store_n(&h->hud, hud, __ATOMIC_RELEASE);
    host_init_hotkeys_for_window(h, win);
    bs_window_set_hotkey_cb(win, host_on_win_hotkey, h);
    bs_window_set_patron_hotkey_cb(win, host_on_win_patron_hotkey, h);
}

static int host_init_core(bs_host_t *h, const bs_host_create_info_t *cfg,
                          void *layer, void *ovl_layer, int use_iso) {
    bs_core_create_info_t cci;
    (void)bs_mem_zero(h->host_mem, &cci, sizeof(cci));
    cci.metal_layer     = layer;
    cci.disable_vsync   = cfg->disable_vsync;
    cci.pso_cache_path  = cfg->pso_cache_path;
    cci.pso_cache_epoch = cfg->pso_cache_epoch;
    cci.present_cb      = host_on_core_present;
    cci.present_ctx     = h;
    cci.nibbler         = h->nibbler;
    if (use_iso) {
        cci.present_surface_cb  = host_on_present_surface;
        cci.present_surface_ctx = h;
        cci.max_present_hz      = bs_forge_env_u32("BLACKSMITH_PRESENT_MAX_HZ", 0u);
    }
    if (ovl_layer) {
        cci.overlay_metal_layer       = ovl_layer;
        cci.overlay_needs_present_cb  = host_overlay_needs_present;
        cci.overlay_needs_present_ctx = h;
        cci.overlay_set_visible_cb    = host_on_overlay_set_visible;
        cci.overlay_set_visible_ctx   = h;
        cci.overlay_max_hz            = 60u;
    }
    h->core = bs_core_create(&cci);
    if (!h->core) return BS_FORGE_ERR_NOMEM;

    if (cfg->external_uma_pool != NULL) {
        return bs_host_set_external_uma_pool(h, cfg->external_uma_pool, cfg->uma_pool_bytes);
    }
    if (cfg->uma_pool_bytes > 0u) {
        return bs_host_ensure_uma_pool(h, cfg->uma_pool_bytes);
    }
    return BS_FORGE_OK;
}

static int host_init_spine_doorways(bs_host_t *h) {
    bs_anvil_deps_t ad;
    (void)bs_mem_zero(h->host_mem, &ad, sizeof(ad));
    ad.res       = bs_core_get_res_lane(h->core);
    ad.mem_vt    = bs_core_memory_get_contract_v1();
    ad.cmd       = bs_core_get_cmd_lane(h->core);
    ad.cmd_vt    = bs_core_cmd_get_contract_v1();
    ad.polish    = bs_core_get_polish_lane(h->core);
    ad.polish_vt = bs_core_polish_get_contract_v1();
    ad.nibbler   = h->nibbler;
    ad.host_mem  = h->host_mem;
    const bs_temper_profile_t *tp = bs_host_get_temper_profile(h);
    bs_core_caps_t caps;
    (void)bs_mem_zero(h->host_mem, &caps, sizeof(caps));
    bs_core_get_caps(h->core, &caps);
    uint32_t max_surf = (tp && tp->max_tex_dim_2d > 0u)
                            ? tp->max_tex_dim_2d : caps.hw_scope.max_tex_dim_2d;
    if (max_surf > 0u) {
        h->disp_metrics.max_surface_w = max_surf;
        h->disp_metrics.max_surface_h = max_surf;
    }
    bs_anvil_cfg_t acfg;
    (void)bs_mem_zero(h->host_mem, &acfg, sizeof(acfg));
    acfg.max_tile_mem_bytes = (tp && tp->max_tile_mem_bytes > 0u)
                                  ? tp->max_tile_mem_bytes : caps.hw_scope.max_tile_mem_bytes;
    acfg.max_color_bpp_per_sample = (tp && tp->max_color_bpp_per_sample > 0u)
                                        ? tp->max_color_bpp_per_sample
                                        : caps.hw_scope.max_color_bpp_per_sample;
    h->anvil     = bs_anvil_create(&ad, &acfg);
    if (!h->anvil || bs_forge_frame_resolve_v1(&h->frame_vt) != 0) return BS_FORGE_ERR_NOMEM;
    h->frame_svc.size        = (uint32_t)sizeof(h->frame_svc);
    h->frame_svc.abi_version = BS_HOST_FRAME_ABI_V1;
    h->frame_svc.anvil       = h->anvil;
    h->frame_svc.cmd         = ad.cmd;
    h->frame_svc.vt          = &h->frame_vt;

    bs_smelter_deps_t sdeps;
    (void)bs_mem_zero(h->host_mem, &sdeps, sizeof(sdeps));
    sdeps.mem     = h->host_mem;
    sdeps.nibbler = h->nibbler;
    h->smelter    = bs_smelter_ctx_create(&sdeps);
    if (!h->smelter || bs_forge_shader_resolve_v1(&h->shader_vt) != 0) return BS_FORGE_ERR_NOMEM;
    h->shader_svc.size        = (uint32_t)sizeof(h->shader_svc);
    h->shader_svc.abi_version = BS_FORGE_SHADER_CONTRACT_ABI_V1;
    h->shader_svc.shader      = bs_core_get_shader_lane(h->core);
    h->shader_svc.smelter     = h->smelter;
    h->shader_svc.vt          = &h->shader_vt;
    return BS_FORGE_OK;
}

static void host_register_builtin_caps(bs_host_t *h) {
    if (!h || !h->forge) return;
    void *pol_svc = bs_forge_lookup_service(h->forge, BS_FORGE_SERVICE_POLISH_V1);
    if (!pol_svc) return;
    const bs_cap_desc_v1_t baselines[2] = {
        { (uint32_t)sizeof(bs_cap_desc_v1_t), BS_CAP_DOMAIN_POLISH,
          "polish.metalfx", "metalfx.builtin.4.0", BS_CAP_VERSION(4u, 0u, 0u),
          BS_CAP_PRIO_BUILTIN, BS_FORGE_POLISH_CONTRACT_ABI_V1, 0u, pol_svc },
        { (uint32_t)sizeof(bs_cap_desc_v1_t), BS_CAP_DOMAIN_POLISH,
          "polish.postfx", "postfx.builtin.1.0", BS_CAP_VERSION(1u, 0u, 0u),
          BS_CAP_PRIO_BUILTIN, BS_FORGE_POLISH_CONTRACT_ABI_V1, 0u, pol_svc },
    };
    for (uint32_t i = 0u; i < 2u; i++) {
        (void)bs_forge_register_capability(h->forge, 0u, &baselines[i]);
    }
}

static void host_autoload_plugins(bs_host_t *h, const bs_host_create_info_t *cfg) {
    const char *patrons_dir = (cfg->patrons_dir && cfg->patrons_dir[0])
                                  ? cfg->patrons_dir
                                  : bs_forge_env_path("BLACKSMITH_PATRONS_DIR");
    const char *conf_path = (cfg->patrons_conf_path && cfg->patrons_conf_path[0])
                                ? cfg->patrons_conf_path
                                : bs_forge_env_path("BLACKSMITH_PATRONS_CONF");
    if (conf_path && conf_path[0]) {
        (void)bs_host_load_authority_file(h, conf_path);
    } else if (patrons_dir && patrons_dir[0]) {
        char sib_conf[512];
        sib_conf[0] = '\0';
        size_t dn = strlen(patrons_dir);
        while (dn > 1u && patrons_dir[dn - 1u] == '/') dn--;
        if (dn + 16u < sizeof(sib_conf)) {
            (void)bs_mem_copy(NULL, sib_conf, sizeof(sib_conf), patrons_dir, dn);
            (void)bs_mem_copy(NULL, sib_conf + dn, sizeof(sib_conf) - dn, "/../patrons.conf", 17u);
            if (bs_os_path_exists(sib_conf)) (void)bs_host_load_authority_file(h, sib_conf);
        }
        if (!bs_os_path_exists(sib_conf)) {
            const char *cdir = bs_shopkeep_config_get_dir(&h->config_paths, BS_CONFIG_DIR_CONFIG);
            if (cdir && cdir[0] &&
                snprintf(sib_conf, sizeof(sib_conf), "%s/patrons.conf", cdir) < (int)sizeof(sib_conf) &&
                bs_os_path_exists(sib_conf)) {
                (void)bs_host_load_authority_file(h, sib_conf);
            }
        }
    }
    if (patrons_dir && patrons_dir[0]) {
        (void)bs_host_load_patrons_dir(h, patrons_dir, NULL);
    }
    const char *casts_dir = (cfg->casts_dir && cfg->casts_dir[0])
                                ? cfg->casts_dir
                                : bs_forge_env_path("BLACKSMITH_CASTS_DIR");
    if (casts_dir && casts_dir[0]) {
        (void)bs_host_load_casts_dir(h, casts_dir, NULL);
    }
}

static int host_init_forge(bs_host_t *h, const bs_host_create_info_t *cfg) {
    bs_forge_create_info_t fci;
    (void)bs_mem_zero(h->host_mem, &fci, sizeof(fci));
    fci.core            = h->core;
    fci.async_workers   = cfg->async_workers;
    fci.enable_profile   = cfg->enable_profile ? 1 : 0;
    fci.temper_override  = cfg->temper_override;
    fci.win_gpu_override = (cfg->win_gpu_override && cfg->win_gpu_override[0])
                               ? cfg->win_gpu_override
                               : (h->config_paths.win_gpu_temper[0] ? h->config_paths.win_gpu_temper : NULL);
    h->forge = bs_forge_create(&fci);
    if (!h->forge) return BS_FORGE_ERR_NOMEM;
    if (host_init_spine_doorways(h) != BS_FORGE_OK) return BS_FORGE_ERR_NOMEM;
    if (h->win) host_attach_window_hud(h, h->win, cfg->renderer_tag);
    return BS_FORGE_OK;
}

static bs_nibbler_t *host_init_nibbler(bs_host_t *h) {
    const char *cap_dir  = bs_forge_env_path("BS_NIBBLER_DIR");
    if (!cap_dir) cap_dir = bs_forge_env_path("BS_CAPTURE_DIR");
    const char *data_dir = bs_forge_env_path("BS_DATA_DIR");
    if (!data_dir) data_dir = bs_forge_env_path("BLACKSMITH_DATA_DIR");
    const char *home_dir = bs_forge_env_path("HOME");
    uint32_t lag_ms      = bs_forge_env_u32("BS_NIBBLER_LAG_THRESH_MS", 0u);
    int strict_core      = bs_forge_env_bool("BS_CORE_STRICT", 0);
    bs_nibbler_create_desc_t nd;
    (void)bs_mem_zero(h->host_mem, &nd, sizeof(nd));
    nd.mem                    = h->host_mem;
    nd.initial_mode           = BS_NIBBLER_OFF; /* Core registers domain 0 & GPU label before activation */
    nd.lag_thresh_override_ms = lag_ms;
    nd.allow_auto_log         = (!cap_dir && !strict_core) ? 1u : 0u;
    nd.capture_dir            = cap_dir;
    nd.data_dir               = data_dir;
    nd.logs_dir               = bs_shopkeep_config_get_dir(&h->config_paths, BS_CONFIG_DIR_LOGS);
    nd.home_dir               = home_dir;
    return bs_nibbler_create(&nd);
}

void bs_host_get_version(bs_version_info_t *out) {
    if (!out) return;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    out->size           = (uint32_t)sizeof(*out);
    out->ver.maturity   = BS_VER_MATURITY;
    out->ver.abi        = BS_VER_ABI;
    out->ver.feature    = BS_VER_FEATURE;
    out->ver.fix        = BS_VER_FIX;
    out->abi_gen        = BS_ABI_GEN;
    out->support_window = BS_ABI_SUPPORT_WINDOW;
    host_copy_cstr(out->text, sizeof(out->text), BS_VER_STRING);
}

void bs_host_set_window_title(bs_host_t *h, const char *game_title) {
    if (!h) return;
    bs_lock_lock(&h->title_lock);
    host_copy_cstr(h->game_title, sizeof(h->game_title), game_title);
    bs_lock_unlock(&h->title_lock);
    host_sync_title_and_hud(h);
}

void bs_host_set_active_patron(bs_host_t *h, const char *patron_name,
                               const char *patron_version) {
    if (!h || !patron_name || !patron_name[0]) return;
    char tag[48];
    if (patron_version && patron_version[0]) {
        (void)snprintf(tag, sizeof(tag), "%s %s", patron_name, patron_version);
    } else {
        host_copy_cstr(tag, sizeof(tag), patron_name);
    }
    bs_lock_lock(&h->title_lock);
    host_copy_cstr(h->active_patron, sizeof(h->active_patron), tag);
    host_copy_cstr(h->renderer_tag, sizeof(h->renderer_tag), tag);
    h->active_patron_explicit = 1u;
    bs_lock_unlock(&h->title_lock);
    host_sync_title_and_hud(h);
}

static const bs_config_paths_t *host_cfg_get_paths(const void *ctx) {
    return ctx ? &((const bs_host_t *)ctx)->config_paths : NULL;
}

static const char *host_cfg_get_dir(const void *ctx, bs_config_dir_kind_t kind) {
    return ctx ? bs_shopkeep_config_get_dir(&((const bs_host_t *)ctx)->config_paths, kind) : "";
}

static int host_cfg_format_display(const void *ctx, const char *abs_path, char *out, size_t cap) {
    const bs_config_paths_t *p = ctx ? &((const bs_host_t *)ctx)->config_paths : NULL;
    return bs_shopkeep_config_format_display(p, abs_path, out, cap);
}

static void host_init_config_doorway(bs_host_t *h, const bs_host_create_info_t *cfg) {
    bs_config_paths_t ov;
    (void)bs_mem_zero(h->host_mem, &ov, sizeof(ov));
    if (cfg && cfg->patrons_dir && cfg->patrons_dir[0]) {
        host_copy_cstr(ov.dirs[BS_CONFIG_DIR_PATRONS], sizeof(ov.dirs[0]), cfg->patrons_dir);
    }
    if (cfg && cfg->casts_dir && cfg->casts_dir[0]) {
        host_copy_cstr(ov.dirs[BS_CONFIG_DIR_CASTS], sizeof(ov.dirs[0]), cfg->casts_dir);
    }
    (void)bs_shopkeep_config_resolve(&ov, &h->config_paths);
    h->config_vt.size           = (uint32_t)sizeof(h->config_vt);
    h->config_vt.abi_version    = BS_FORGE_CONFIG_CONTRACT_ABI_V1;
    h->config_vt.get_paths      = host_cfg_get_paths;
    h->config_vt.get_dir        = host_cfg_get_dir;
    h->config_vt.format_display = host_cfg_format_display;
    h->config_svc.size          = (uint32_t)sizeof(h->config_svc);
    h->config_svc.abi_version   = BS_FORGE_CONFIG_CONTRACT_ABI_V1;
    h->config_svc.ctx           = h;
    h->config_svc.paths         = &h->config_paths;
    h->config_svc.vt            = &h->config_vt;
}

bs_host_t *bs_host_create(const bs_host_create_info_t *info) {
    bs_host_create_info_t cfg;
    (void)bs_mem_zero(NULL, &cfg, sizeof(cfg));
    if (info) {
        size_t copy_sz = (info->size > 0u && info->size < (uint32_t)sizeof(cfg))
                             ? (size_t)info->size : sizeof(cfg);
        (void)bs_mem_copy(NULL, &cfg, sizeof(cfg), info, copy_sz);
    }
    if (cfg.abi_version != 0u && cfg.abi_version != BS_HOST_ABI_VERSION) return NULL;

    bs_mem_t *host_mem = NULL;
    bs_host_t *h = (bs_host_t *)bs_mem_host_calloc(host_mem, 1u, sizeof(*h));
    if (!h) return NULL;
    h->host_mem         = host_mem;
    h->win_promote_lock = (bs_lock_t)BS_LOCK_INIT;
    h->uma_op_lock      = (bs_lock_t)BS_LOCK_INIT;
    h->uma_lock         = (bs_lock_t)BS_LOCK_INIT;
    h->title_lock     = (bs_lock_t)BS_LOCK_INIT;
    h->hotkeys_lock   = (bs_lock_t)BS_LOCK_INIT;
    bs_shopkeep_hotkeys_defaults(&h->hotkeys);
    bs_shopkeep_hotkeys_patron_table_init(&h->patron_hk_defaults);
    bs_shopkeep_hotkeys_patron_table_init(&h->patron_hk_overrides);
    bs_shopkeep_hotkeys_patron_table_init(&h->patron_hotkeys);
    h->cb_ww          = (bs_waitword_t)BS_WAITWORD_INIT;
    h->on_post_event  = cfg.on_post_event;
    h->on_hotkey      = cfg.on_hotkey;
    h->event_user_ctx = cfg.event_user_ctx;
    if (cfg.renderer_tag && cfg.renderer_tag[0]) {
        host_copy_cstr(h->renderer_tag, sizeof(h->renderer_tag), cfg.renderer_tag);
        host_copy_cstr(h->active_patron, sizeof(h->active_patron), cfg.renderer_tag);
        h->active_patron_explicit = 1u;
    }

    h->disp_metrics.display_w      = cfg.width  ? cfg.width  : 1920u;
    h->disp_metrics.display_h      = cfg.height ? cfg.height : 1080u;
    h->disp_metrics.refresh_hz     = 60u;
    h->disp_metrics.window_w       = h->disp_metrics.display_w;
    h->disp_metrics.window_h       = h->disp_metrics.display_h;
    h->disp_metrics.max_surface_w  = 16384u;
    h->disp_metrics.max_surface_h  = 16384u;
    h->disp_metrics.vsync_disabled = cfg.disable_vsync ? 1u : 0u;
    h->disp_metrics.headless       = (cfg.window_mode == BS_HOST_WINDOW_HEADLESS) ? 1u : 0u;

    host_init_config_doorway(h, &cfg);
    h->nibbler = host_init_nibbler(h);
    if (!h->nibbler) goto fail;

    void *layer = NULL, *ovl_layer = NULL;
    bs_window_t *win = NULL;
    int use_iso = 0;
    if (host_create_window_and_layers(h, &cfg, &win, &layer, &ovl_layer, &use_iso) != BS_FORGE_OK) goto fail;
    __atomic_store_n(&h->win, win, __ATOMIC_RELEASE);
    if (host_init_core(h, &cfg, layer, ovl_layer, use_iso) != BS_FORGE_OK) goto fail;
    if (host_init_forge(h, &cfg) != BS_FORGE_OK) goto fail;
    h->plugins = bs_host_plugins_create(h->host_mem, host_on_plugin_loaded, h);
    if (!h->plugins) goto fail;
    h->policy = bs_host_policy_create(h->host_mem);
    if (!h->policy) goto fail;

    host_init_win_svc(h);
    if (bs_forge_audio_resolve_v1(&h->audio_vt) != BS_FORGE_OK) goto fail;
    h->audio_svc.size        = (uint32_t)sizeof(h->audio_svc);
    h->audio_svc.abi_version = BS_FORGE_AUDIO_CONTRACT_ABI_V1;
    h->audio_svc.vt          = &h->audio_vt;
    if (bs_forge_register_host_service(h->forge, BS_HOST_SERVICE_WINDOW_V1, &h->win_svc) != BS_FORGE_OK ||
        bs_forge_register_host_service(h->forge, BS_HOST_SERVICE_FRAME_V1, &h->frame_svc) != BS_FORGE_OK ||
        bs_forge_register_host_service(h->forge, BS_FORGE_SERVICE_SHADER_V1, &h->shader_svc) != BS_FORGE_OK ||
        bs_forge_register_host_service(h->forge, BS_FORGE_SERVICE_AUDIO_V1, &h->audio_svc) != BS_FORGE_OK ||
        bs_forge_register_host_service(h->forge, BS_FORGE_SERVICE_CONFIG_V1, &h->config_svc) != BS_FORGE_OK) {
        goto fail;
    }
    bs_host_postfx_apply_env(
        h->host_mem,
        h->nibbler,
        (const bs_forge_polish_service_v1_t *)bs_forge_lookup_service(
            h->forge, BS_FORGE_SERVICE_POLISH_V1));
    host_register_builtin_caps(h);
    host_autoload_plugins(h, &cfg);
    return h;

fail:
    bs_host_destroy(h);
    return NULL;
}

static int host_fence_callbacks_ex(bs_host_t *h, uint32_t timeout_ms) {
    if (!h) return 1;
    __atomic_store_n(&h->tearing_down, 1, __ATOMIC_SEQ_CST);
    bs_window_t *win = host_load_win(h);
    if (win) bs_window_set_hotkey_cb(win, NULL, NULL);
    if (h->core) bs_core_request_stop(h->core);
    (void)bs_waitword_wait(&h->cb_ww, host_cb_idle_pred, h, timeout_ms);
    return host_cb_idle_pred(h);
}

void bs_host_fence_callbacks(bs_host_t *h, uint32_t timeout_ms) {
    (void)host_fence_callbacks_ex(h, timeout_ms);
}

static void host_detach_uma_pool_op_locked(bs_host_t *h) {
    if (!h) return;
    bs_lock_lock(&h->uma_lock);
    uint8_t *old_ptr   = h->uma_pool;
    uint32_t old_bytes = h->uma_pool_bytes;
    uint8_t  old_owned = h->uma_pool_owned;
    h->uma_pool        = NULL;
    h->uma_pool_bytes  = 0u;
    h->uma_pool_owned  = 0u;
    bs_lock_unlock(&h->uma_lock);

    if (!old_ptr) return;
    if (h->core) {
        const bs_core_resource_contract_v1_t *rvt = bs_core_resource_get_contract_v1();
        const bs_core_sync_contract_v1_t     *svt = bs_core_sync_get_contract_v1();
        bs_core_res_t  *res  = bs_core_get_res_lane(h->core);
        bs_core_sync_t *sync = bs_core_get_sync_lane(h->core);
        if (rvt && rvt->set_uma_pool && res) rvt->set_uma_pool(res, NULL, 0u);
        if (svt && svt->wait_idle && sync)   (void)svt->wait_idle(sync, 5000u);
    }
    if (old_owned) {
        bs_mem_host_vm_free(NULL, old_ptr, (uint64_t)old_bytes);
    }
}

static void host_detach_uma_pool(bs_host_t *h) {
    if (!h) return;
    bs_lock_lock(&h->uma_op_lock);
    host_detach_uma_pool_op_locked(h);
    bs_lock_unlock(&h->uma_op_lock);
}

static void host_destroy_forge_and_core(bs_host_t *h, int allow_appkit) {
    if (h->forge) {
        bs_forge_destroy(h->forge);
        h->forge = NULL;
    }
    if (h->anvil) {
        bs_anvil_destroy(h->anvil, 0ull);
        h->anvil = NULL;
    }
    if (h->smelter) {
        bs_smelter_ctx_destroy(h->smelter);
        h->smelter = NULL;
    }
    bs_host_hud_t *hud = __atomic_exchange_n(&h->hud, NULL, __ATOMIC_ACQ_REL);
    if (hud) {
        if (allow_appkit) {
            bs_host_hud_destroy(hud);
        } else {
            bs_host_hud_destroy_non_appkit(hud);
        }
    }
    host_detach_uma_pool(h);
    if (h->core) {
        bs_core_destroy(h->core);
        h->core = NULL;
    }
}

void bs_host_destroy(bs_host_t *h) {
    if (!h) return;
    bs_host_fence_callbacks(h, BS_FUTEX_INFINITE);
    host_destroy_forge_and_core(h, 1);
    bs_window_t *win = __atomic_exchange_n(&h->win, NULL, __ATOMIC_ACQ_REL);
    if (win) {
        if (h->steam_overlay_id != 0u) {
            bs_window_overlay_destroy(win, h->steam_overlay_id);
            h->steam_overlay_id = 0u;
        }
        bs_window_destroy(win);
    }
    /* Strict reverse-DAG order: dlclose plugins, then tear down shared BS_NIBBLER Engine last. */
    if (h->plugins) {
        bs_host_plugins_destroy(h->plugins);
        h->plugins = NULL;
    }
    if (h->policy) {
        bs_host_policy_destroy(h->policy);
        h->policy = NULL;
    }
    if (h->nibbler) {
        bs_nibbler_destroy(h->nibbler);
        h->nibbler = NULL;
    }
    bs_mem_host_free(h->host_mem, h);
}

void bs_host_shutdown_non_appkit(bs_host_t *h) {
    if (!h) return;
    if (!host_fence_callbacks_ex(h, 250u)) {
        bs_host_hud_t *hud = __atomic_exchange_n(&h->hud, NULL, __ATOMIC_ACQ_REL);
        if (hud) bs_host_hud_stop_async(hud);
        return;
    }
    host_destroy_forge_and_core(h, 0);
    if (h->nibbler) {
        bs_nibbler_destroy(h->nibbler);
        h->nibbler = NULL;
    }
}

int bs_host_register_contract(bs_host_t *h, const bs_forge_services_contract_v1_t *abi) {
    return (h && h->forge) ? bs_forge_register_contract(h->forge, abi) : BS_FORGE_ERR_INVALID;
}

int bs_host_load_plugin(bs_host_t *h, const char *dylib_path, uint32_t *out_subsys_id) {
    if (!h || !h->forge || !h->plugins) return BS_FORGE_ERR_INVALID;
    return bs_host_plugins_load(h->plugins, h->forge, dylib_path, out_subsys_id);
}

int bs_host_load_patrons_dir(bs_host_t *h, const char *dir_path, uint32_t *out_loaded) {
    if (out_loaded) *out_loaded = 0u;
    if (!h || !h->forge || !h->plugins) return BS_FORGE_ERR_INVALID;
    return bs_host_plugins_load_dir(h->plugins, h->forge, dir_path, h->policy, out_loaded);
}

int bs_host_load_casts_dir(bs_host_t *h, const char *dir_path, uint32_t *out_loaded) {
    if (out_loaded) *out_loaded = 0u;
    if (!h || !h->forge || !h->plugins) return BS_FORGE_ERR_INVALID;
    return bs_host_plugins_load_dir(h->plugins, h->forge, dir_path, NULL, out_loaded);
}

int bs_host_load_authority_file(bs_host_t *h, const char *conf_path) {
    if (!h || !h->forge || !h->policy) return BS_FORGE_ERR_INVALID;
    int rc = bs_host_policy_load_file(h->policy, conf_path);
    if (rc == BS_FORGE_OK) bs_host_policy_apply_to_forge(h->policy, h->forge);
    return rc;
}

int bs_host_set_patron_authority(bs_host_t *h,
                                 const char *const *ordered_patrons, uint32_t count) {
    if (!h || !h->forge || !h->policy) return BS_FORGE_ERR_INVALID;
    int rc = bs_host_policy_set_ordered(h->policy, ordered_patrons, count);
    if (rc == BS_FORGE_OK) bs_host_policy_apply_to_forge(h->policy, h->forge);
    return rc;
}

int bs_host_is_patron_disabled(const bs_host_t *h, const char *patron_name) {
    if (!h || !h->policy) return 0;
    return bs_host_policy_is_disabled(h->policy, patron_name);
}

void *bs_host_lookup_service(bs_host_t *h, const char *service_name) {
    return (h && h->forge) ? bs_forge_lookup_service(h->forge, service_name) : NULL;
}

int bs_host_resolve_capability(bs_host_t *h, uint32_t domain, const char *cap_name,
                               bs_cap_info_v1_t *out_info) {
    return (h && h->forge)
               ? bs_forge_resolve_capability(h->forge, domain, cap_name, out_info)
               : BS_FORGE_ERR_INVALID;
}

uint32_t bs_host_list_capabilities(bs_host_t *h, uint32_t domain, const char *cap_name_or_null,
                                   bs_cap_info_v1_t *out_items, uint32_t max_items) {
    return (h && h->forge)
               ? bs_forge_list_capabilities(h->forge, domain, cap_name_or_null, out_items, max_items)
               : 0u;
}

void bs_host_request_quit(bs_host_t *h) {
    if (!h) return;
    __atomic_store_n(&h->quit_requested, 1, __ATOMIC_RELEASE);
    bs_window_t *win = host_load_win(h);
    if (win) bs_window_post_quit(win);
}

typedef struct host_run_worker_ctx {
    bs_host_t          *host;
    bs_host_run_desc_t  desc;
    int                 result_rc;
} host_run_worker_ctx_t;

static int host_run_tick_loop(bs_host_t *h, const bs_host_run_desc_t *desc) {
    uint64_t frame = 0ull;
    uint64_t prev_ns = bs_forge_now_ns();
    int rc = BS_FORGE_OK;
    while (__atomic_load_n(&h->quit_requested, __ATOMIC_ACQUIRE) == 0) {
        if (desc->max_frames > 0ull && frame >= desc->max_frames) break;
        uint64_t now_ns = bs_forge_now_ns();
        double dt_sec = (now_ns > prev_ns) ? ((double)(now_ns - prev_ns) * 1e-9) : 0.0;
        prev_ns = now_ns;
        int trc = desc->tick_fn(h, desc->user_ctx, frame, dt_sec);
        frame++;
        if (trc != 0) {
            rc = (trc < 0) ? trc : BS_FORGE_OK;
            break;
        }
    }
    return rc;
}

static void host_run_worker_main(void *arg) {
    host_run_worker_ctx_t *w = (host_run_worker_ctx_t *)arg;
    bs_os_thread_set_qos(BS_OS_QOS_USER_INTERACTIVE, 0);
    w->result_rc = host_run_tick_loop(w->host, &w->desc);
    bs_host_request_quit(w->host);
}

int bs_host_run(bs_host_t *h, const bs_host_run_desc_t *desc) {
    if (!h || !desc || !desc->tick_fn) return BS_FORGE_ERR_INVALID;
    __atomic_store_n(&h->quit_requested, 0, __ATOMIC_RELEASE);
    bs_window_t *win = host_load_win(h);
    if (!win) {
        return host_run_tick_loop(h, desc);
    }
    host_run_worker_ctx_t w = { h, *desc, BS_FORGE_OK };
    bs_os_thread_t *th = bs_os_thread_spawn(host_run_worker_main, &w);
    if (!th) {
        return BS_FORGE_ERR_NOMEM;
    }
    bs_window_run_loop(win);
    __atomic_store_n(&h->quit_requested, 1, __ATOMIC_RELEASE);
    bs_os_thread_join(th);
    return w.result_rc;
}

bs_forge_t *bs_host_get_forge(bs_host_t *h) { return h ? h->forge : NULL; }
bs_core_t *bs_host_get_core(bs_host_t *h) { return h ? h->core : NULL; }
bs_nibbler_t *bs_host_get_nibbler(bs_host_t *h) { return h ? h->nibbler : NULL; }
struct bs_anvil *bs_host_get_anvil(bs_host_t *h) { return h ? h->anvil : NULL; }
const bs_display_metrics_t *bs_host_get_display_metrics(const bs_host_t *h) { return h ? &h->disp_metrics : NULL; }

void *bs_host_get_uma_pool(const bs_host_t *h, uint32_t *out_bytes) {
    if (!h) {
        if (out_bytes) *out_bytes = 0u;
        return NULL;
    }
    bs_host_t *mh = (bs_host_t *)h;
    bs_lock_lock(&mh->uma_lock);
    void *ptr      = mh->uma_pool;
    uint32_t bytes = mh->uma_pool_bytes;
    bs_lock_unlock(&mh->uma_lock);
    if (out_bytes) *out_bytes = bytes;
    return ptr;
}

int bs_host_ensure_uma_pool(bs_host_t *h, uint32_t byte_len) {
    uint32_t page_mask = bs_os_page_size() - 1u;
    if (!h || !h->core || byte_len == 0u || byte_len > UINT32_MAX - page_mask) {
        return BS_FORGE_ERR_INVALID;
    }
    bs_lock_lock(&h->uma_op_lock);
    bs_lock_lock(&h->uma_lock);
    int exists = (h->uma_pool != NULL && h->uma_pool_bytes > 0u) ? 1 : 0;
    bs_lock_unlock(&h->uma_lock);
    if (exists) {
        bs_lock_unlock(&h->uma_op_lock);
        return BS_FORGE_OK;
    }
    const bs_core_resource_contract_v1_t *rvt = bs_core_resource_get_contract_v1();
    bs_core_res_t *res = bs_core_get_res_lane(h->core);
    if (!rvt || !rvt->set_uma_pool || !res) {
        bs_lock_unlock(&h->uma_op_lock);
        return BS_FORGE_ERR_INVALID;
    }
    uint64_t aligned64 = 0ull;
    void *p = bs_mem_host_vm_alloc(NULL, (uint64_t)byte_len, &aligned64);
    if (!p || aligned64 == 0ull || aligned64 > (uint64_t)UINT32_MAX) {
        if (p && aligned64 > 0ull) bs_mem_host_vm_free(NULL, p, aligned64);
        bs_lock_unlock(&h->uma_op_lock);
        return BS_FORGE_ERR_NOMEM;
    }
    rvt->set_uma_pool(res, (const uint8_t *)p, (uint32_t)aligned64);
    bs_lock_lock(&h->uma_lock);
    h->uma_pool       = (uint8_t *)p;
    h->uma_pool_bytes = (uint32_t)aligned64;
    h->uma_pool_owned = 1u;
    bs_lock_unlock(&h->uma_lock);
    bs_lock_unlock(&h->uma_op_lock);
    return BS_FORGE_OK;
}

int bs_host_set_external_uma_pool(bs_host_t *h, void *base, uint32_t byte_len) {
    if (!h || !h->core) return BS_FORGE_ERR_INVALID;
    uint32_t page_mask = bs_os_page_size() - 1u;
    if (base != NULL) {
        if (byte_len == 0u || (((uintptr_t)base & (uintptr_t)page_mask) != 0u) ||
            ((byte_len & page_mask) != 0u)) {
            return BS_FORGE_ERR_INVALID;
        }
    } else if (byte_len != 0u) {
        return BS_FORGE_ERR_INVALID;
    }
    const bs_core_resource_contract_v1_t *rvt = bs_core_resource_get_contract_v1();
    bs_core_res_t *res = bs_core_get_res_lane(h->core);
    if (!rvt || !rvt->set_uma_pool || !res) return BS_FORGE_ERR_INVALID;

    bs_lock_lock(&h->uma_op_lock);
    host_detach_uma_pool_op_locked(h);
    if (base) {
        rvt->set_uma_pool(res, (const uint8_t *)base, byte_len);
        bs_lock_lock(&h->uma_lock);
        h->uma_pool       = (uint8_t *)base;
        h->uma_pool_bytes = byte_len;
        h->uma_pool_owned = 0u;
        bs_lock_unlock(&h->uma_lock);
    }
    bs_lock_unlock(&h->uma_op_lock);
    return BS_FORGE_OK;
}

int bs_host_enable_window(bs_host_t *h, const bs_host_create_info_t *info) {
    if (!h || !h->core || !info) return BS_FORGE_ERR_INVALID;
    if (host_load_win(h) != NULL) return BS_FORGE_OK;

    bs_host_create_info_t cfg;
    (void)bs_mem_zero(NULL, &cfg, sizeof(cfg));
    size_t copy_sz = (info->size > 0u && info->size < (uint32_t)sizeof(cfg))
                         ? (size_t)info->size : sizeof(cfg);
    (void)bs_mem_copy(NULL, &cfg, sizeof(cfg), info, copy_sz);
    if (cfg.abi_version != 0u && cfg.abi_version != BS_HOST_ABI_VERSION) return BS_FORGE_ERR_INVALID;
    if (cfg.window_mode == BS_HOST_WINDOW_HEADLESS) return BS_FORGE_ERR_INVALID;

    bs_lock_lock(&h->win_promote_lock);
    if (host_load_win(h) != NULL) {
        bs_lock_unlock(&h->win_promote_lock);
        return BS_FORGE_OK;
    }
    bs_display_metrics_t prev_metrics = h->disp_metrics;
    if (cfg.width > 0u)  { h->disp_metrics.display_w = cfg.width;  h->disp_metrics.window_w = cfg.width;  }
    if (cfg.height > 0u) { h->disp_metrics.display_h = cfg.height; h->disp_metrics.window_h = cfg.height; }
    __atomic_store_n(&h->disp_metrics.vsync_disabled, cfg.disable_vsync ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&h->disp_metrics.headless, 0u, __ATOMIC_RELEASE);

    bs_window_t *win = NULL;
    void *layer = NULL, *ovl_layer = NULL;
    int use_iso = 0;
    int rc = host_create_window_and_layers(h, &cfg, &win, &layer, &ovl_layer, &use_iso);
    if (rc != BS_FORGE_OK || !win) {
        h->disp_metrics = prev_metrics;
        bs_lock_unlock(&h->win_promote_lock);
        return (rc != BS_FORGE_OK) ? rc : BS_FORGE_ERR_NOMEM;
    }

    if (cfg.window_mode != BS_HOST_WINDOW_EXTERNAL_PRESENT) {
        bs_core_display_attach_t da;
        (void)bs_mem_zero(NULL, &da, sizeof(da));
        da.metal_layer   = layer;
        da.disable_vsync = cfg.disable_vsync;
        if (use_iso) {
            da.present_surface_cb  = host_on_present_surface;
            da.present_surface_ctx = h;
            da.max_present_hz      = bs_forge_env_u32("BLACKSMITH_PRESENT_MAX_HZ", 0u);
        }
        if (ovl_layer) {
            da.overlay_metal_layer       = ovl_layer;
            da.overlay_needs_present_cb  = host_overlay_needs_present;
            da.overlay_needs_present_ctx = h;
            da.overlay_set_visible_cb    = host_on_overlay_set_visible;
            da.overlay_set_visible_ctx   = h;
            da.overlay_max_hz            = 60u;
        }
        if (bs_core_attach_display(h->core, &da) != BS_CORE_OK) {
            if (h->steam_overlay_id != 0u) {
                bs_window_overlay_destroy(win, h->steam_overlay_id);
                h->steam_overlay_id = 0u;
            }
            bs_window_destroy(win);
            h->disp_metrics = prev_metrics;
            bs_lock_unlock(&h->win_promote_lock);
            return BS_FORGE_ERR_INVALID;
        }
    }
    __atomic_store_n(&h->win, win, __ATOMIC_RELEASE);
    bs_lock_unlock(&h->win_promote_lock);
    host_attach_window_hud(h, win, cfg.renderer_tag);
    bs_window_ensure_app_loop(win);
    return BS_FORGE_OK;
}

int bs_host_attach_external_layer(bs_host_t *h, void *metal_layer, uint32_t disable_vsync) {
    if (!h || !h->core) return BS_FORGE_ERR_INVALID;
    bs_lock_lock(&h->win_promote_lock);
    if (host_load_win(h) != NULL) {
        bs_lock_unlock(&h->win_promote_lock);
        return BS_FORGE_ERR_INVALID;
    }
    if (!metal_layer) {
        int rc = bs_core_detach_display(h->core);
        if (rc == BS_CORE_OK) {
            __atomic_store_n(&h->disp_metrics.headless, 1u, __ATOMIC_RELEASE);
        }
        bs_lock_unlock(&h->win_promote_lock);
        return (rc == BS_CORE_OK) ? BS_FORGE_OK : BS_FORGE_ERR_INVALID;
    }
    bs_core_display_attach_t da;
    (void)bs_mem_zero(NULL, &da, sizeof(da));
    da.metal_layer   = metal_layer;
    da.disable_vsync = disable_vsync ? 1u : 0u;
    int rc = bs_core_attach_display(h->core, &da);
    if (rc == BS_CORE_OK) {
        uint32_t lw = 0u, lh = 0u;
        if (bs_core_query_layer_extent(h->core, &lw, &lh)) {
            h->disp_metrics.display_w = lw;
            h->disp_metrics.display_h = lh;
            h->disp_metrics.window_w  = lw;
            h->disp_metrics.window_h  = lh;
        }
        __atomic_store_n(&h->disp_metrics.vsync_disabled, disable_vsync ? 1u : 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&h->disp_metrics.headless, 0u, __ATOMIC_RELEASE);
    }
    bs_lock_unlock(&h->win_promote_lock);
    return (rc == BS_CORE_OK) ? BS_FORGE_OK : BS_FORGE_ERR_INVALID;
}

int bs_host_query_layer_extent(bs_host_t *h, uint32_t *out_w, uint32_t *out_h) {
    if (!h || !h->core || !out_w || !out_h) return 0;
    return bs_core_query_layer_extent(h->core, out_w, out_h);
}

int bs_host_inject_input(bs_host_t *h, const bs_input_event_t *ev) {
    if (!h || !ev) return BS_FORGE_ERR_INVALID;
    if (host_cb_enter(h)) {
        if (h->forge) {
            bs_host_postfx_on_input(
                h->nibbler,
                (const bs_forge_polish_service_v1_t *)bs_forge_lookup_service(
                    h->forge, BS_FORGE_SERVICE_POLISH_V1),
                ev);
        }
        host_cb_leave(h);
    }
    return host_dispatch_fenced(h, BS_FORGE_EVENT_INPUT, ev, (uint32_t)sizeof(*ev));
}

int bs_host_inject_gamepad(bs_host_t *h, const bs_gamepad_event_t *ev) {
    if (!h || !ev) return BS_FORGE_ERR_INVALID;
    return host_dispatch_fenced(h, BS_FORGE_EVENT_GAMEPAD, ev, (uint32_t)sizeof(*ev));
}

void bs_host_ensure_app_loop(bs_host_t *h) {
    bs_window_t *win = host_load_win(h);
    if (win) bs_window_ensure_app_loop(win);
}

const bs_host_window_service_v1_t *bs_host_lookup_window_v1(const bs_forge_services_v1_t *svc) {
    return bs_forge_lookup_window_v1(svc);
}

const bs_host_frame_service_v1_t *bs_host_lookup_frame_v1(const bs_forge_services_v1_t *svc) {
    if (!svc || !svc->lookup_service || !svc->host_ctx) return NULL;
    const bs_host_frame_service_v1_t *fs = (const bs_host_frame_service_v1_t *)svc->lookup_service(
        svc->host_ctx, BS_HOST_SERVICE_FRAME_V1);
    if (!fs || fs->abi_version != BS_HOST_FRAME_ABI_V1 ||
        fs->size < (uint32_t)sizeof(bs_host_frame_service_v1_t) ||
        !fs->anvil || !fs->cmd || !fs->vt) {
        return NULL;
    }
    return fs;
}

const bs_temper_profile_t *bs_host_get_temper_profile(const bs_host_t *h) {
    if (!h || !h->forge) return NULL;
    const bs_forge_temper_service_v1_t *ts =
        (const bs_forge_temper_service_v1_t *)bs_forge_lookup_service(
            h->forge, BS_FORGE_SERVICE_TEMPER_V1);
    return (ts && ts->abi_version == BS_FORGE_TEMPER_CONTRACT_ABI_V1) ? ts->profile : NULL;
}

const bs_config_paths_t *bs_host_get_config_paths(const bs_host_t *h) {
    return h ? &h->config_paths : NULL;
}

int bs_host_set_hotkeys(bs_host_t *h, const bs_window_hotkey_table_t *table) {
    if (!h) return BS_FORGE_ERR_INVALID;
    bs_window_hotkey_table_t tbl;
    if (table && table->size == (uint32_t)sizeof(tbl)) tbl = *table;
    else bs_shopkeep_hotkeys_defaults(&tbl);
    bs_lock_lock(&h->hotkeys_lock);
    h->hotkeys = tbl;
    bs_lock_unlock(&h->hotkeys_lock);
    bs_window_t *win = host_load_win(h);
    if (win) bs_window_set_hotkeys(win, &tbl);
    return BS_FORGE_OK;
}

int bs_host_load_hotkeys_file(bs_host_t *h, const char *conf_path) {
    if (!h || !conf_path || !conf_path[0]) return BS_FORGE_ERR_INVALID;
    bs_window_hotkey_table_t tbl;
    bs_window_patron_hotkey_table_t povr, ptbl;
    int rc = bs_shopkeep_hotkeys_load_file(conf_path, &tbl);
    if (rc != BS_HOTKEYS_OK) {
        return (rc == BS_HOTKEYS_ERR_NOENT) ? BS_FORGE_ERR_NOENT : BS_FORGE_ERR_INVALID;
    }
    if (bs_shopkeep_hotkeys_load_patron_file(conf_path, &povr) != BS_HOTKEYS_OK) {
        bs_shopkeep_hotkeys_patron_table_init(&povr);
    }
    bs_os_stat_t st;
    (void)bs_mem_zero(h->host_mem, &st, sizeof(st));
    int64_t mtime = 0;
    uint64_t fsz  = 0u;
    if (bs_os_stat(conf_path, &st) == 0 && !st.is_dir) {
        mtime = st.mtime_sec;
        fsz   = st.byte_size;
    }
    bs_lock_lock(&h->hotkeys_lock);
    h->hotkeys       = tbl;
    h->hotkeys_mtime = mtime;
    h->hotkeys_size  = fsz;
    host_copy_patron_hk_tbl(&h->patron_hk_overrides, &povr);
    host_rebuild_patron_hotkeys_locked(h);
    host_copy_patron_hk_tbl(&ptbl, &h->patron_hotkeys);
    size_t n = strlen(conf_path);
    if (n >= sizeof(h->hotkeys_path)) n = sizeof(h->hotkeys_path) - 1u;
    if (n > 0u) (void)bs_mem_copy(NULL, h->hotkeys_path, sizeof(h->hotkeys_path), conf_path, n);
    h->hotkeys_path[n] = '\0';
    bs_lock_unlock(&h->hotkeys_lock);
    __atomic_store_n(&h->hotkeys_last_poll_ns, bs_os_uptime_ns(), __ATOMIC_RELEASE);
    bs_window_t *win = host_load_win(h);
    if (win) {
        bs_window_set_hotkeys(win, &tbl);
        bs_window_set_patron_hotkeys(win, &ptbl);
    }
    return BS_FORGE_OK;
}
