/*
 * Blacksmith/shopkeep/host/src/bs_shopkeep_host_hud.c
 * Native Blacksmith Profiler HUD telemetry sampler (5 Hz monotonic update,
 * event-driven waitword worker, zero polling timers, 100% bs_mem, zero mutable globals).
 */
#include "bs_shopkeep_host_hud.h"

#include "bs_abi_version.h"
#include "bs_core.h"
#include "bs_forge.h"
#include "bs_bellows_futex.h"
#include "bs_bellows_lock.h"
#include "bs_nibbler.h"
#include "bs_bellows_os.h"
#include "bs_window_overlay.h"
#include "bs_forge_display_contract.h"

#include <stdio.h>
#include <strings.h>

#define BS_HUD_UPDATE_INTERVAL_NS 200000000ull /* 200 ms (~5 Hz) */

static constexpr uint32_t kHudPosCycle[6] = {
    BS_OVERLAY_ANCHOR_TOP_LEFT,
    BS_OVERLAY_ANCHOR_TOP_CENTER,
    BS_OVERLAY_ANCHOR_TOP_RIGHT,
    BS_OVERLAY_ANCHOR_CENTER_RIGHT,
    BS_OVERLAY_ANCHOR_BOTTOM_RIGHT,
    BS_OVERLAY_ANCHOR_BOTTOM_LEFT,
};

typedef struct hud_pos_alias {
    char     name[16];
    uint32_t cycle_idx;
} hud_pos_alias_t;

static constexpr hud_pos_alias_t kHudPosAliases[] = {
    { "tl",           0u }, { "top-left",     0u }, { "top_left",     0u },
    { "tc",           1u }, { "top-center",   1u }, { "top_center",   1u }, { "center-top",   1u },
    { "tr",           2u }, { "top-right",    2u }, { "top_right",    2u },
    { "cr",           3u }, { "center-right", 3u }, { "center_right", 3u }, { "right",        3u },
    { "br",           4u }, { "bottom-right", 4u }, { "bottom_right", 4u }, { "lower-right",  4u },
    { "bl",           5u }, { "bottom-left",  5u }, { "bottom_left",  5u }, { "lower-left",   5u },
};

static uint32_t hud_parse_pos_idx(const char *pos_str) {
    if (!pos_str || !pos_str[0]) return 0u;
    for (uint32_t i = 0u; i < (uint32_t)(sizeof(kHudPosAliases) / sizeof(kHudPosAliases[0])); i++) {
        if (strcasecmp(pos_str, kHudPosAliases[i].name) == 0) return kHudPosAliases[i].cycle_idx;
    }
    return 0u;
}

struct bs_host_hud {
    bs_mem_t                       *host_mem;
    bs_window_t                    *win;
    bs_core_t                      *core;
    bs_nibbler_t                   *nibbler;
    struct bs_core_display         *disp;
    bs_forge_display_contract_v1_t  disp_vt;
    bs_os_thread_t                 *worker;
    bs_waitword_t                   wake_ww;
    bs_waitword_t                   slot_ww;
    bs_lock_t        lock;
    bs_overlay_id_t  slot_id;
    bs_overlay_id_t  pending_slot_id;
    uint32_t         slot_creating;
    uint8_t          worker_spawn_failed;
    uint32_t         destroying;
    uint32_t         has_work;
    uint32_t         visible;
    uint32_t         pos_idx;
    uint32_t         ncpu;
    uint32_t         temper_overridden;
    uint64_t         last_update_ns;
    uint64_t         pending_now_ns;
    uint64_t         prev_cpu_us;
    uint64_t         prev_wall_ns;
    char             gpu_name[64];
    char             cpu_name[64];
    char             temper_tag[64];
    char             driver_tag[64];
    char             renderer_tag[32];
    char             upscaler_tag[32];
};

static void hud_format_cores(const bs_temper_profile_t *tp, char *out, size_t cap) {
    if (!out || cap == 0u) return;
    out[0] = '\0';
    if (!tp) return;
    size_t pos = 0u;
    const struct { uint32_t count; char tag; } tiers[3] = {
        { tp->super_cores, 'S' },
        { tp->perf_cores,  'P' },
        { tp->eff_cores,   'E' },
    };
    for (uint32_t i = 0u; i < 3u; i++) {
        if (tiers[i].count == 0u) continue;
        int n = snprintf(out + pos, cap - pos, "%s%u%c",
                         (pos > 0u) ? "+" : "", tiers[i].count, tiers[i].tag);
        if (n > 0 && (size_t)n < (cap - pos)) pos += (size_t)n;
    }
    if (pos == 0u && tp->total_physical_cpus > 0u) {
        (void)snprintf(out, cap, "%uC", tp->total_physical_cpus);
    }
}

static void hud_format_temper_tag(const bs_temper_profile_t *tp, char *out, size_t cap) {
    if (!out || cap == 0u) return;
    out[0] = '\0';
    if (!tp) return;
    const char *chip = tp->chip_name[0] ? tp->chip_name : "Apple Silicon";
    char cores[24];
    hud_format_cores(tp, cores, sizeof(cores));
    uint32_t ram_gb = (uint32_t)((tp->phys_mem_bytes + (512ull << 20)) >> 30);

    size_t pos = 0u;
    int n = 0;
    if (tp->is_overridden) {
        n = snprintf(out, cap, "%s [TEMPER]", chip);
    } else if (tp->model_id[0] != '\0') {
        n = snprintf(out, cap, "%s (%s)", chip, tp->model_id);
    } else {
        n = snprintf(out, cap, "%s", chip);
    }
    if (n > 0 && (size_t)n < cap) pos = (size_t)n;
    if (tp->apple_gpu_family > 0u && pos < cap) {
        n = snprintf(out + pos, cap - pos, " · Apple%u", tp->apple_gpu_family);
        if (n > 0 && (size_t)n < (cap - pos)) pos += (size_t)n;
    }
    if (cores[0] != '\0' && pos < cap) {
        n = snprintf(out + pos, cap - pos, " · %s", cores);
        if (n > 0 && (size_t)n < (cap - pos)) pos += (size_t)n;
    }
    if (ram_gb > 0u && pos < cap) {
        (void)snprintf(out + pos, cap - pos, " · %uGB", ram_gb);
    }
}

static int hud_slot_ready_pred(void *p) {
    const bs_host_hud_t *h = (const bs_host_hud_t *)p;
    return (__atomic_load_n(&h->slot_creating, __ATOMIC_ACQUIRE) == 0u ||
            __atomic_load_n(&h->destroying, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
}

static bs_overlay_id_t hud_ensure_slot(bs_host_hud_t *h) {
    if (!h || !h->win) return 0u;
    uint32_t created_pos = 0u;
    bs_window_t *win = NULL;
    for (;;) {
        bs_lock_lock(&h->lock);
        if (__atomic_load_n(&h->destroying, __ATOMIC_ACQUIRE) != 0u) {
            bs_lock_unlock(&h->lock);
            return 0u;
        }
        if (h->slot_id != 0u) {
            bs_overlay_id_t existing = h->slot_id;
            bs_lock_unlock(&h->lock);
            return existing;
        }
        if (__atomic_load_n(&h->slot_creating, __ATOMIC_ACQUIRE) != 0u) {
            bs_lock_unlock(&h->lock);
            (void)bs_waitword_wait(&h->slot_ww, hud_slot_ready_pred, h, 2000u);
            continue;
        }
        __atomic_store_n(&h->slot_creating, 1u, __ATOMIC_RELEASE);
        created_pos = h->pos_idx % 6u;
        win = h->win;
        bs_lock_unlock(&h->lock);
        break;
    }

    bs_overlay_desc_t desc;
    (void)bs_mem_zero(h->host_mem, &desc, sizeof(desc));
    desc.kind    = BS_OVERLAY_KIND_HUD;
    desc.anchor  = kHudPosCycle[created_pos];
    desc.z_order = 200;
    desc.name    = "blacksmith_hud";
    bs_overlay_id_t id = bs_window_overlay_create(win, &desc);

    bs_lock_lock(&h->lock);
    h->slot_id = id;
    __atomic_store_n(&h->slot_creating, 0u, __ATOMIC_RELEASE);
    uint32_t cur_vis = __atomic_load_n(&h->visible, __ATOMIC_ACQUIRE);
    uint32_t cur_pos = h->pos_idx % 6u;
    bs_lock_unlock(&h->lock);
    bs_waitword_wake_all(&h->slot_ww);

    if (id != 0u) {
        if (cur_pos != created_pos) {
            bs_window_overlay_set_anchor(win, id, kHudPosCycle[cur_pos]);
        }
        if (!cur_vis) {
            bs_window_overlay_set_visible(win, id, 0u);
        }
    }
    return id;
}

static void hud_build_snapshot(bs_host_hud_t *h, const bs_core_live_perf_t *lp,
                               float cpu_pct, uint32_t ram_mb,
                               bs_window_hud_snapshot_t *snap) {
    char rtag[32];
    char utag[32];
    char gname[64];
    char cname[64];
    char ttag[64];
    char dtag[64];
    bs_lock_lock(&h->lock);
    uint32_t t_over = h->temper_overridden;
    (void)bs_mem_copy(h->host_mem, rtag,  sizeof(rtag),  h->renderer_tag, sizeof(rtag));
    (void)bs_mem_copy(h->host_mem, utag,  sizeof(utag),  h->upscaler_tag, sizeof(utag));
    (void)bs_mem_copy(h->host_mem, gname, sizeof(gname), h->gpu_name,     sizeof(gname));
    (void)bs_mem_copy(h->host_mem, cname, sizeof(cname), h->cpu_name,     sizeof(cname));
    (void)bs_mem_copy(h->host_mem, ttag,  sizeof(ttag),  h->temper_tag,   sizeof(ttag));
    (void)bs_mem_copy(h->host_mem, dtag,  sizeof(dtag),  h->driver_tag,   sizeof(dtag));
    bs_lock_unlock(&h->lock);
    rtag[sizeof(rtag) - 1u]   = '\0';
    utag[sizeof(utag) - 1u]   = '\0';
    gname[sizeof(gname) - 1u] = '\0';
    cname[sizeof(cname) - 1u] = '\0';
    ttag[sizeof(ttag) - 1u]   = '\0';
    dtag[sizeof(dtag) - 1u]   = '\0';

    (void)bs_mem_zero(h->host_mem, snap, sizeof(*snap));
    const char *gpu_lbl = (t_over && gname[0]) ? gname
                        : (lp->gpu_name[0] ? lp->gpu_name
                                           : (gname[0] ? gname : "Apple Silicon GPU"));
    snprintf(snap->gpu_name, sizeof(snap->gpu_name), "%s", gpu_lbl);
    snprintf(snap->cpu_name, sizeof(snap->cpu_name), "%s", cname);
    snprintf(snap->temper_tag, sizeof(snap->temper_tag), "%s", ttag);
    snap->temper_overridden = t_over;
    snprintf(snap->renderer_tag, sizeof(snap->renderer_tag), "%s",
             rtag[0] ? rtag : ("Blacksmith Core " BS_VER_STRING));
    uint32_t nmode = bs_core_get_nibbler_mode(h->core);
    if (nmode == BS_NIBBLER_CAPTURE) {
        snprintf(snap->driver_tag, sizeof(snap->driver_tag), "%s · NIB", dtag);
    } else {
        snprintf(snap->driver_tag, sizeof(snap->driver_tag), "%s", dtag);
    }
    snprintf(snap->upscaler_tag, sizeof(snap->upscaler_tag), "%s",
             utag[0] ? utag : (lp->is_edr ? "EDR" : "Native"));
    snap->render_w     = lp->render_w;
    snap->render_h     = lp->render_h;
    snap->fps_active   = lp->fps_active;
    snap->fps_avg      = lp->fps_avg;
    snap->fps_1pct_low = lp->fps_1pct_low;
    snap->fps_min      = lp->fps_min;
    snap->frame_ms     = lp->frame_ms;
    snap->gpu_ms       = lp->gpu_ms;
    snap->cpu_pct      = cpu_pct;
    snap->vram_mb      = (uint32_t)(lp->gpu_allocated_bytes / (1024ull * 1024ull));
    snap->ram_mb       = ram_mb;
    uint32_t gc = (lp->sample_count <= BS_HUD_GRAPH_SAMPLES) ? lp->sample_count : BS_HUD_GRAPH_SAMPLES;
    snap->graph_count = gc;
    if (gc > 0u) {
        (void)bs_mem_copy(h->host_mem, snap->graph_ms, sizeof(snap->graph_ms),
                          lp->graph_ms, (uint64_t)gc * sizeof(float));
    }
}

static void hud_push_snapshot(bs_host_hud_t *h, bs_overlay_id_t slot_id, uint64_t now_ns) {
    if (!h || !h->win || !h->core || slot_id == 0u) return;

    bs_core_live_perf_t lp;
    if (h->disp && h->disp_vt.get_live_perf) h->disp_vt.get_live_perf(h->disp, &lp);
    else                                     (void)bs_mem_zero(h->host_mem, &lp, sizeof(lp));

    /* Sample process CPU & RAM via single-owner BS_NIBBLER Engine outside h->lock */
    bs_nibbler_proc_metrics_t pm;
    bs_nibbler_sample_proc_metrics(&pm);
    uint64_t cur_cpu_us = pm.cpu_time_us;
    uint32_t ram_mb     = (uint32_t)(pm.phys_footprint_bytes / (1024ull * 1024ull));

    bs_lock_lock(&h->lock);
    uint64_t prev_cpu_us  = h->prev_cpu_us;
    uint64_t prev_wall_ns = h->prev_wall_ns;
    uint32_t ncpu         = h->ncpu;
    if (now_ns >= h->prev_wall_ns) {
        h->prev_cpu_us  = cur_cpu_us;
        h->prev_wall_ns = now_ns;
    }
    bs_lock_unlock(&h->lock);

    float cpu_pct = 0.0f;
    if (prev_wall_ns != 0ull && now_ns > prev_wall_ns && cur_cpu_us >= prev_cpu_us) {
        double dt_us = (double)(now_ns - prev_wall_ns) * 1e-3;
        double dc_us = (double)(cur_cpu_us - prev_cpu_us);
        double denom = dt_us * (double)(ncpu > 0u ? ncpu : 1u);
        if (denom > 1.0) {
            cpu_pct = (float)(100.0 * dc_us / denom);
            if (cpu_pct > 100.0f) cpu_pct = 100.0f;
            if (cpu_pct < 0.0f) cpu_pct = 0.0f;
        }
    }

    bs_window_hud_snapshot_t snap;
    hud_build_snapshot(h, &lp, cpu_pct, ram_mb, &snap);
    if (h->nibbler) bs_nibbler_publish_hud_snapshot(h->nibbler, &snap);
    (void)bs_window_overlay_update_hud(h->win, slot_id, &snap);
}

static int hud_worker_has_event(void *ctx) {
    bs_host_hud_t *h = (bs_host_hud_t *)ctx;
    return (__atomic_load_n(&h->has_work, __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&h->destroying, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
}

static void hud_worker_main(void *ctx) {
    bs_host_hud_t *h = (bs_host_hud_t *)ctx;
    if (!h) return;
    bs_os_thread_set_qos(BS_OS_QOS_UTILITY, 0);
    for (;;) {
        (void)bs_waitword_wait(&h->wake_ww, hud_worker_has_event, h, BS_FUTEX_INFINITE);
        bs_lock_lock(&h->lock);
        uint32_t dead = __atomic_load_n(&h->destroying, __ATOMIC_ACQUIRE);
        if (dead) {
            __atomic_store_n(&h->has_work, 0u, __ATOMIC_RELEASE);
            bs_lock_unlock(&h->lock);
            return;
        }
        uint32_t work = __atomic_load_n(&h->has_work, __ATOMIC_ACQUIRE);
        __atomic_store_n(&h->has_work, 0u, __ATOMIC_RELEASE);
        uint32_t vis = __atomic_load_n(&h->visible, __ATOMIC_ACQUIRE);
        bs_overlay_id_t slot_id = (h->pending_slot_id != 0u) ? h->pending_slot_id : h->slot_id;
        uint64_t now_ns = h->pending_now_ns;
        bs_lock_unlock(&h->lock);

        if (work && vis && slot_id != 0u) {
            hud_push_snapshot(h, slot_id, now_ns);
        }
    }
}

static void hud_schedule_snapshot(bs_host_hud_t *h, bs_overlay_id_t slot_id, uint64_t now_ns) {
    if (!h || slot_id == 0u) return;
    int run_inline = 0;
    int do_wake = 0;
    bs_lock_lock(&h->lock);
    if (__atomic_load_n(&h->destroying, __ATOMIC_ACQUIRE) == 0u) {
        if (!h->worker && !h->worker_spawn_failed) {
            h->worker = bs_os_thread_spawn(hud_worker_main, h);
            if (!h->worker) h->worker_spawn_failed = 1u;
        }
        if (!h->worker) {
            run_inline = 1;
        } else {
            h->pending_slot_id = slot_id;
            h->pending_now_ns  = now_ns;
            __atomic_store_n(&h->has_work, 1u, __ATOMIC_RELEASE);
            do_wake = 1;
        }
    }
    bs_lock_unlock(&h->lock);
    if (do_wake) {
        bs_waitword_wake_one(&h->wake_ww);
    } else if (run_inline) {
        hud_push_snapshot(h, slot_id, now_ns);
    }
}

bs_host_hud_t *bs_host_hud_create(bs_mem_t *host_mem, bs_window_t *win,
                                  bs_core_t *core, bs_nibbler_t *nibbler,
                                  const bs_temper_profile_t *temper,
                                  int start_visible,
                                  const char *initial_pos_str,
                                  const char *initial_renderer_tag) {
    if (!win || !core) return NULL;
    bs_host_hud_t *h = (bs_host_hud_t *)bs_mem_host_calloc(host_mem, 1u, sizeof(*h));
    if (!h) return NULL;
    h->host_mem = host_mem;
    h->win      = win;
    h->core     = core;
    h->nibbler  = nibbler;
    h->disp     = bs_core_get_display_lane(core);
    (void)bs_forge_display_resolve_v1(&h->disp_vt);
    h->lock     = (bs_lock_t)BS_LOCK_INIT;
    h->wake_ww  = (bs_waitword_t)BS_WAITWORD_INIT;
    h->slot_ww  = (bs_waitword_t)BS_WAITWORD_INIT;
    h->visible  = start_visible ? 1u : 0u;
    h->pos_idx  = hud_parse_pos_idx(initial_pos_str);
    snprintf(h->renderer_tag, sizeof(h->renderer_tag), "%s",
             (initial_renderer_tag && initial_renderer_tag[0])
                 ? initial_renderer_tag : ("Blacksmith Core " BS_VER_STRING));

    if (!temper) {
        h->ncpu = bs_os_logical_cpu_count();
        if (bs_os_cpu_brand(h->cpu_name, sizeof(h->cpu_name)) != 0) {
            snprintf(h->cpu_name, sizeof(h->cpu_name), "Apple Silicon");
        }
        char os_ver[32];
        (void)bs_mem_zero(host_mem, os_ver, sizeof(os_ver));
        if (bs_os_product_version(os_ver, sizeof(os_ver)) == 0) {
            snprintf(h->driver_tag, sizeof(h->driver_tag),
                     "Blacksmith " BS_VER_STRING " · macOS %s", os_ver);
        } else {
            snprintf(h->driver_tag, sizeof(h->driver_tag),
                     "Blacksmith " BS_VER_STRING " · Metal 4");
        }
    }

    if (h->visible) {
        if (bs_core_get_nibbler_mode(core) == BS_NIBBLER_OFF) {
            bs_core_set_nibbler_mode(core, BS_NIBBLER_PROFILE);
        }
        (void)hud_ensure_slot(h);
    }
    if (temper) {
        bs_host_hud_apply_temper(h, temper);
    }
    return h;
}

void bs_host_hud_set_tags(bs_host_hud_t *hud,
                          const char *renderer_tag,
                          const char *upscaler_tag) {
    if (!hud) return;
    bs_lock_lock(&hud->lock);
    if (renderer_tag) {
        snprintf(hud->renderer_tag, sizeof(hud->renderer_tag), "%s", renderer_tag);
    }
    if (upscaler_tag) {
        snprintf(hud->upscaler_tag, sizeof(hud->upscaler_tag), "%s", upscaler_tag);
    }
    bs_lock_unlock(&hud->lock);
}

void bs_host_hud_apply_temper(bs_host_hud_t *hud, const bs_temper_profile_t *profile) {
    if (!hud || !profile) return;
    bs_lock_lock(&hud->lock);
    hud->ncpu = (profile->total_logical_cpus > 0u) ? profile->total_logical_cpus
                                                   : bs_os_logical_cpu_count();
    if (profile->chip_name[0] != '\0') {
        snprintf(hud->gpu_name, sizeof(hud->gpu_name), "%s", profile->chip_name);
        snprintf(hud->cpu_name, sizeof(hud->cpu_name), "%s", profile->chip_name);
    }
    hud->temper_overridden = profile->is_overridden ? 1u : 0u;
    hud_format_temper_tag(profile, hud->temper_tag, sizeof(hud->temper_tag));
    if (profile->os_version[0] != '\0') {
        snprintf(hud->driver_tag, sizeof(hud->driver_tag),
                 "Blacksmith " BS_VER_STRING " · macOS %s", profile->os_version);
    } else {
        snprintf(hud->driver_tag, sizeof(hud->driver_tag),
                 "Blacksmith " BS_VER_STRING " · Metal 4");
    }
    uint32_t vis            = __atomic_load_n(&hud->visible, __ATOMIC_ACQUIRE);
    bs_overlay_id_t slot_id = hud->slot_id;
    bs_lock_unlock(&hud->lock);

    if (hud->nibbler) {
        bs_core_live_perf_t lp;
        (void)bs_mem_zero(hud->host_mem, &lp, sizeof(lp));
        bs_window_hud_snapshot_t init_snap;
        hud_build_snapshot(hud, &lp, 0.0f, 0u, &init_snap);
        bs_nibbler_publish_hud_snapshot(hud->nibbler, &init_snap);
    }
    if (vis && slot_id != 0u) {
        hud_schedule_snapshot(hud, slot_id, bs_forge_now_ns());
    }
}

void bs_host_hud_stop_async(bs_host_hud_t *hud) {
    if (!hud) return;
    bs_lock_lock(&hud->lock);
    __atomic_store_n(&hud->destroying, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&hud->visible, 0u, __ATOMIC_RELEASE);
    bs_os_thread_t *thr = hud->worker;
    hud->worker = NULL;
    bs_lock_unlock(&hud->lock);
    bs_waitword_wake_all(&hud->slot_ww);
    if (thr) {
        bs_waitword_wake_all(&hud->wake_ww);
        bs_os_thread_join(thr);
    }
}

void bs_host_hud_destroy(bs_host_hud_t *hud) {
    if (!hud) return;
    bs_host_hud_stop_async(hud);
    bs_lock_lock(&hud->lock);
    bs_overlay_id_t slot_id = hud->slot_id;
    bs_window_t    *win     = hud->win;
    hud->slot_id            = 0u;
    bs_lock_unlock(&hud->lock);

    if (slot_id != 0u && win) {
        bs_window_overlay_destroy(win, slot_id);
    }
    bs_mem_t *hm = hud->host_mem;
    bs_mem_host_free(hm, hud);
}

void bs_host_hud_destroy_non_appkit(bs_host_hud_t *hud) {
    if (!hud) return;
    bs_host_hud_stop_async(hud);
    bs_lock_lock(&hud->lock);
    hud->slot_id = 0u;
    bs_lock_unlock(&hud->lock);
    bs_mem_t *hm = hud->host_mem;
    bs_mem_host_free(hm, hud);
}

void bs_host_hud_on_present(bs_host_hud_t *hud) {
    if (!hud) return;
    if (__atomic_load_n(&hud->visible, __ATOMIC_ACQUIRE) == 0u ||
        __atomic_load_n(&hud->destroying, __ATOMIC_ACQUIRE) != 0u) return;
    uint64_t now_ns = bs_forge_now_ns();
    uint64_t last   = __atomic_load_n(&hud->last_update_ns, __ATOMIC_ACQUIRE);
    if (last != 0ull && (now_ns <= last || (now_ns - last) < BS_HUD_UPDATE_INTERVAL_NS)) return;

    bs_overlay_id_t slot_id = 0u;
    int do_update = 0;
    bs_lock_lock(&hud->lock);
    uint32_t vis      = __atomic_load_n(&hud->visible, __ATOMIC_ACQUIRE);
    uint32_t dead     = __atomic_load_n(&hud->destroying, __ATOMIC_ACQUIRE);
    uint64_t cur_last = __atomic_load_n(&hud->last_update_ns, __ATOMIC_ACQUIRE);
    if (vis && !dead && hud->slot_id != 0u &&
        (cur_last == 0ull || (now_ns > cur_last && (now_ns - cur_last) >= BS_HUD_UPDATE_INTERVAL_NS))) {
        __atomic_store_n(&hud->last_update_ns, now_ns, __ATOMIC_RELEASE);
        slot_id   = hud->slot_id;
        do_update = 1;
    }
    bs_lock_unlock(&hud->lock);

    if (do_update) {
        hud_schedule_snapshot(hud, slot_id, now_ns);
    }
}

static void hud_apply_toggle(bs_host_hud_t *hud, uint32_t target_on_mode) {
    uint64_t now_ns   = bs_forge_now_ns();
    uint32_t cur_mode = bs_core_get_nibbler_mode(hud->core);
    bs_lock_lock(&hud->lock);
    uint32_t cur_vis   = __atomic_load_n(&hud->visible, __ATOMIC_ACQUIRE);
    uint32_t next_vis  = (cur_vis != 0u || cur_mode != BS_NIBBLER_OFF) ? 0u : 1u;
    uint32_t next_mode = next_vis ? target_on_mode : BS_NIBBLER_OFF;
    __atomic_store_n(&hud->visible, next_vis, __ATOMIC_RELEASE);
    bs_overlay_id_t slot_id = hud->slot_id;
    if (next_vis) __atomic_store_n(&hud->last_update_ns, now_ns, __ATOMIC_RELEASE);
    bs_lock_unlock(&hud->lock);

    bs_core_set_nibbler_mode(hud->core, next_mode);
    if (next_vis) {
        slot_id = hud_ensure_slot(hud);
        if (slot_id != 0u) {
            bs_window_overlay_set_visible(hud->win, slot_id, 1u);
            hud_schedule_snapshot(hud, slot_id, now_ns);
        }
    } else if (slot_id != 0u) {
        bs_window_overlay_set_visible(hud->win, slot_id, 0u);
    }
}

void bs_host_hud_on_hotkey(bs_host_hud_t *hud, uint32_t hotkey_id) {
    if (!hud) return;
    if (hotkey_id == BS_WINDOW_HOTKEY_HUD_TOGGLE) {
        hud_apply_toggle(hud, BS_NIBBLER_PROFILE);
    } else if (hotkey_id == BS_WINDOW_HOTKEY_NIBBLER_CAPTURE) {
        hud_apply_toggle(hud, BS_NIBBLER_CAPTURE);
    } else if (hotkey_id == BS_WINDOW_HOTKEY_HUD_CYCLE_POS) {
        bs_lock_lock(&hud->lock);
        uint32_t vis = __atomic_load_n(&hud->visible, __ATOMIC_ACQUIRE);
        if (!vis) {
            bs_lock_unlock(&hud->lock);
            return;
        }
        hud->pos_idx            = (hud->pos_idx + 1u) % 6u;
        uint32_t anchor         = kHudPosCycle[hud->pos_idx];
        bs_overlay_id_t slot_id = hud->slot_id;
        bs_lock_unlock(&hud->lock);

        if (slot_id == 0u) slot_id = hud_ensure_slot(hud);
        if (slot_id != 0u) {
            bs_window_overlay_set_anchor(hud->win, slot_id, anchor);
        }
    } else if (hotkey_id == BS_WINDOW_HOTKEY_HUD_RESET) {
        if (hud->disp && hud->disp_vt.reset_live_perf) hud->disp_vt.reset_live_perf(hud->disp);
        uint64_t now_ns = bs_forge_now_ns();
        bs_lock_lock(&hud->lock);
        uint32_t vis            = __atomic_load_n(&hud->visible, __ATOMIC_ACQUIRE);
        bs_overlay_id_t slot_id = hud->slot_id;
        int do_push             = (vis && slot_id != 0u) ? 1 : 0;
        __atomic_store_n(&hud->last_update_ns, do_push ? now_ns : 0ull, __ATOMIC_RELEASE);
        bs_lock_unlock(&hud->lock);

        if (do_push) {
            hud_schedule_snapshot(hud, slot_id, now_ns);
        }
    }
}
