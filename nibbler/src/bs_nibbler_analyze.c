/*
 * Blacksmith/nibbler/src/bs_nibbler_analyze.c
 * Layer 1 E-Core-Only Dynamic Analytics Engine & Single-Owner Mach Process Metrics Sampler.
 *
 * Processes ALL binary records from the unified MPSC ring strictly on the E-core thread:
 *   - Zero-registration dynamic (domain, reason) & (domain, station) interning
 *   - 16-key distinct dedup + log-10 milestones + explicit offending symbol tracking
 *   - Per-station rolling & session histograms + built-in lag alerts
 *   - Built-in 12-metric x 5-window leak, retire-stall, thrash, CPU-spike & teardown watchdogs
 *   - 128-slot lock-free atomic overflow table draining (100% lossless)
 *
 * Strict Layer 1 -> Layer 0 DAG (calls bs_nibbler_emit.c only; zero upward calls).
 */
#include "bs_nibbler_internal.h"

#include <string.h>

void bs_nibbler_sample_proc_metrics(bs_nibbler_proc_metrics_t *out) {
    if (!out) return;
    bs_os_proc_metrics_t om;
    bs_os_sample_proc_metrics(&om);
    out->cpu_time_us          = om.cpu_time_us;
    out->resident_bytes       = om.resident_bytes;
    out->phys_footprint_bytes = om.phys_footprint_bytes;
}

static int nib_cstr_eq(const char *a, const char *b) {
    if (a == b) return 1;
    if (!a || !b) return 0;
    return (strcmp(a, b) == 0) ? 1 : 0;
}

static bs_nib_fault_ent_t *nib_intern_fault(bs_nibbler_t *nib, const char *domain,
                                            const char *reason, bs_nibbler_level_t level,
                                            uint8_t is_builtin_lag) {
    if (!nib->faults) return nullptr;
    const char *dom = (domain && domain[0] != '\0') ? domain : "nibbler";
    const char *rsn = (reason && reason[0] != '\0') ? reason : "contract";
    for (uint32_t i = 0u; i < nib->fault_count; i++) {
        if (nib_cstr_eq(nib->faults[i].domain, dom) && nib_cstr_eq(nib->faults[i].reason, rsn)) {
            return &nib->faults[i];
        }
    }
    if (nib->fault_count < BS_NIB_MAX_FAULTS) {
        bs_nib_fault_ent_t *fe = &nib->faults[nib->fault_count++];
        (void)bs_mem_zero(nullptr, fe, sizeof(*fe));
        fe->domain         = dom;
        fe->reason         = rsn;
        fe->level          = level;
        fe->is_builtin_lag = is_builtin_lag;
        return fe;
    }
    return &nib->faults[BS_NIB_MAX_FAULTS - 1u];
}

static bs_nib_station_ent_t *nib_intern_station(bs_nibbler_t *nib, const char *domain,
                                                const char *name, uint32_t default_thresh_us) {
    if (!nib->stations) return nullptr;
    const char *dom = (domain && domain[0] != '\0') ? domain : "nibbler";
    const char *stn = (name && name[0] != '\0') ? name : "station";
    uint32_t sc = atomic_load_explicit(&nib->station_count, memory_order_relaxed);
    for (uint32_t i = 0u; i < sc; i++) {
        if (nib_cstr_eq(nib->stations[i].domain, dom) && nib_cstr_eq(nib->stations[i].name, stn)) {
            return &nib->stations[i];
        }
    }
    if (sc < BS_NIB_MAX_STATIONS) {
        bs_nib_station_ent_t *s = &nib->stations[sc];
        (void)bs_mem_zero(nullptr, s, sizeof(*s));
        s->domain            = dom;
        s->name              = stn;
        s->default_thresh_us = default_thresh_us;
        atomic_store_explicit(&nib->station_count, sc + 1u, memory_order_release);
        return s;
    }
    return nullptr;
}

static bs_nib_counter_ent_t *nib_intern_counter(bs_nibbler_t *nib, const char *domain,
                                                const char *name) {
    if (!nib->counters || !name || name[0] == '\0') return nullptr;
    const char *dom = (domain && domain[0] != '\0') ? domain : "nibbler";
    uint32_t cc = atomic_load_explicit(&nib->counter_count, memory_order_relaxed);
    for (uint32_t i = 0u; i < cc; i++) {
        if (nib_cstr_eq(nib->counters[i].domain, dom) && nib_cstr_eq(nib->counters[i].name, name)) {
            return &nib->counters[i];
        }
    }
    if (cc < BS_NIB_MAX_COUNTERS) {
        bs_nib_counter_ent_t *c = &nib->counters[cc];
        (void)bs_mem_zero(nullptr, c, sizeof(*c));
        c->domain = dom;
        c->name   = name;
        atomic_store_explicit(&nib->counter_count, cc + 1u, memory_order_release);
        return c;
    }
    return nullptr;
}

static int nib_record_seen_key(bs_nib_fault_ent_t *fe, uint32_t s, uint32_t g,
                               uint32_t d, const char *tag) {
    for (uint32_t i = 0u; i < fe->seen_count; i++) {
        if (fe->seen_keys[i].slot == s && fe->seen_keys[i].gen == g &&
            fe->seen_keys[i].detail == d && fe->seen_keys[i].tag == tag) {
            return 0;
        }
    }
    if (fe->seen_count < BS_NIB_SEEN_CAP) {
        fe->seen_keys[fe->seen_count++] = (bs_nib_seen_key_t){ s, g, d, tag };
        return 1;
    }
    return 0;
}

static void nib_record_seen_op(bs_nib_fault_ent_t *fe, const char *op) {
    if (!op || op[0] == '\0') return;
    for (uint32_t i = 0u; i < fe->seen_op_count; i++) {
        if (nib_cstr_eq(fe->seen_ops[i], op)) return;
    }
    if (fe->seen_op_count < BS_NIB_SEEN_OPS_CAP) fe->seen_ops[fe->seen_op_count++] = op;
    else fe->seen_op_more = 1u;
}

static void nib_reset_session_state(bs_nibbler_t *nib) {
    (void)bs_mem_zero(nullptr, &nib->wd, sizeof(nib->wd));
    atomic_store_explicit(&nib->last_frame_pushed, 0ull, memory_order_release);
    for (uint32_t i = 0u; i < nib->fault_count; i++) {
        bs_nib_fault_ent_t *fe = &nib->faults[i];
        fe->session_seen      = 0ull;
        fe->win_seen          = 0ull;
        fe->seen_count        = 0u;
        fe->seen_op_count     = 0u;
        fe->seen_op_more      = 0u;
        fe->next_milestone    = fe->total_seen + 1ull;
        fe->last_logged_total = fe->total_seen;
    }
    uint32_t sc = atomic_load_explicit(&nib->station_count, memory_order_relaxed);
    for (uint32_t i = 0u; i < sc; i++) {
        bs_nib_station_ent_t *s = &nib->stations[i];
        s->sess_samples = 0ull; s->sess_sum_us = 0ull; s->sess_max_us = 0ull; s->sess_lags = 0ull;
        s->win_samples  = 0ull; s->win_sum_us  = 0ull; s->win_max_us  = 0ull; s->win_lags  = 0ull;
        s->sess_peak_op = nullptr; s->win_peak_op = nullptr;
        (void)bs_mem_zero(nullptr, s->sess_hist, sizeof(s->sess_hist));
    }
    uint32_t cc = atomic_load_explicit(&nib->counter_count, memory_order_relaxed);
    for (uint32_t i = 0u; i < cc && nib->counters; i++) {
        bs_nib_counter_ent_t *c = &nib->counters[i];
        c->sess_val = 0ull; c->sess_updates = 0ull; c->sess_max_delta = 0ull;
        c->win_val  = 0ull; c->win_updates  = 0ull;
    }
}

typedef struct nib_fault_args {
    const char         *domain;
    const char         *reason;
    const char         *op;
    bs_nibbler_level_t      level;
    uint8_t             fmt_kind;
    uint8_t             is_builtin_lag;
    uint32_t            code;
    uint32_t            slot;
    uint32_t            gen;
    uint32_t            detail_u;
    bs_nib_detail_src_t detail_src;
    uint64_t            count;
} nib_fault_args_t;

static void nib_consume_fault(bs_nibbler_t *nib, const nib_fault_args_t *a) {
    if (!a || a->count == 0ull) return;
    bs_nib_fault_ent_t *fe = nib_intern_fault(nib, a->domain, a->reason, a->level, a->is_builtin_lag);
    if (!fe) return;
    const char *safe_op = (a->op && a->op[0] != '\0')
                              ? a->op
                              : ((fe->has_sample && fe->last_op) ? fe->last_op : "unknown");
    const char *key_tag = (a->fmt_kind == BS_NIB_FMT_STR_U32 || a->fmt_kind == BS_NIB_FMT_BI_LAG)
                              ? a->detail_src.tag : nullptr;
    int log_distinct = nib_record_seen_key(fe, a->slot, a->gen, a->detail_u, key_tag);
    nib_record_seen_op(fe, safe_op);

    fe->last_code       = a->code;
    fe->last_slot       = a->slot;
    fe->last_gen        = a->gen;
    fe->last_detail     = a->detail_u;
    fe->last_detail_src = a->detail_src;
    fe->last_fmt_kind   = a->fmt_kind;
    fe->last_op         = safe_op;
    fe->has_sample      = 1u;
    if (fe->next_milestone == 0ull) fe->next_milestone = 1ull;
    fe->total_seen   += a->count;
    fe->session_seen += a->count;
    fe->win_seen     += a->count;

    if (nib->cb) {
        bs_nibbler_event_t ev;
        ev.code     = a->code;
        ev.slot     = a->slot;
        ev.gen      = a->gen;
        ev.detail_u = a->detail_u;
        ev.count    = a->count;
        ev.domain   = fe->domain;
        ev.op       = safe_op;
        ev.reason   = fe->reason;
        nib->cb(nib->cb_ctx, &ev);
    }
    if (!nib->disable_log) {
        int hit_ms = (fe->total_seen >= fe->next_milestone) ? 1 : 0;
        if (hit_ms || log_distinct) {
            uint64_t delta = fe->total_seen - fe->last_logged_total;
            bs_nib_emit_fault_line(nib, fe, delta, log_distinct);
            fe->last_logged_total = fe->total_seen;
            while (fe->next_milestone <= fe->total_seen && fe->next_milestone < 1000000000000ull) {
                fe->next_milestone *= 10ull;
            }
        }
    }
    atomic_fetch_add_explicit(&nib->total_drained, a->count, memory_order_relaxed);
}

static void nib_emit_builtin(bs_nibbler_t *nib, const char *domain, bs_nibbler_level_t level,
                             uint32_t builtin_code, const char *reason, const char *op,
                             uint32_t slot, uint32_t gen, uint8_t fmt_kind,
                             const char *tag, uint32_t detail_u, uint8_t alert_kind) {
    bs_nib_dom_stats_t *ds = bs_nib_intern_dom_stats(nib, domain);
    if (ds) {
        atomic_fetch_add_explicit(&ds->ring_emitted, 1ull, memory_order_relaxed);
        if (alert_kind == 1u) atomic_fetch_add_explicit(&ds->station_lags, 1ull, memory_order_relaxed);
        else if (alert_kind == 2u) atomic_fetch_add_explicit(&ds->leak_alerts, 1ull, memory_order_relaxed);
        else if (alert_kind == 3u) atomic_fetch_add_explicit(&ds->thrash_alerts, 1ull, memory_order_relaxed);
    }
    nib_fault_args_t fa;
    fa.domain         = domain;
    fa.reason         = reason;
    fa.op             = op;
    fa.level          = level;
    fa.fmt_kind       = fmt_kind;
    fa.is_builtin_lag = (alert_kind == 1u) ? 1u : 0u;
    fa.code           = builtin_code;
    fa.slot           = slot;
    fa.gen            = gen;
    fa.detail_u       = detail_u;
    fa.detail_src.tag = tag;
    fa.count          = 1ull;
    nib_consume_fault(nib, &fa);
}

static void nib_handle_fault(bs_nibbler_t *nib, const bs_nib_rec_t *rec) {
    nib_fault_args_t fa;
    fa.domain         = rec->domain;
    fa.reason         = rec->reason;
    fa.op             = rec->op;
    fa.level          = (bs_nibbler_level_t)rec->level;
    fa.fmt_kind       = rec->fmt_kind;
    fa.is_builtin_lag = (rec->fmt_kind == BS_NIB_FMT_BI_LAG) ? 1u : 0u;
    fa.code           = (uint32_t)rec->aux_u64;
    fa.slot           = rec->slot;
    fa.gen            = rec->gen;
    fa.detail_u       = rec->detail_u;
    fa.detail_src     = rec->detail;
    fa.count          = 1ull;
    nib_consume_fault(nib, &fa);
}

static void nib_handle_station(bs_nibbler_t *nib, const bs_nib_rec_t *rec) {
    uint32_t def_thresh = (uint32_t)(rec->aux_u64 >> 32);
    uint64_t dur_us     = (uint64_t)(rec->aux_u64 & 0xFFFFFFFFull);
    bs_nib_station_ent_t *s = nib_intern_station(nib, rec->domain, rec->reason, def_thresh);
    if (!s) return;

    uint64_t thresh_us = (nib->lag_thresh_override_ms > 0u)
                             ? ((uint64_t)nib->lag_thresh_override_ms * 1000ull)
                             : (uint64_t)def_thresh;
    int is_lag = (thresh_us > 0ull && dur_us > thresh_us) ? 1 : 0;
    uint32_t hb = bs_nib_hist_bucket(dur_us);
    atomic_fetch_add_explicit(&s->tot_samples, 1ull, memory_order_relaxed);
    atomic_fetch_add_explicit(&s->tot_sum_us, dur_us, memory_order_relaxed);
    atomic_fetch_add_explicit(&s->tot_hist[hb], 1ull, memory_order_relaxed);
    uint64_t prev_mx = atomic_load_explicit(&s->tot_max_us, memory_order_relaxed);
    if (dur_us > prev_mx) atomic_store_explicit(&s->tot_max_us, dur_us, memory_order_relaxed);
    s->sess_samples++;
    s->sess_sum_us += dur_us;
    s->sess_hist[hb]++;
    if (dur_us >= s->sess_max_us) {
        s->sess_max_us = dur_us;
        if (rec->op && rec->op[0] != '\0') s->sess_peak_op = rec->op;
    }
    s->win_samples++;
    s->win_sum_us += dur_us;
    if (dur_us >= s->win_max_us) {
        s->win_max_us = dur_us;
        if (rec->op && rec->op[0] != '\0') s->win_peak_op = rec->op;
    }
    if (is_lag) {
        atomic_fetch_add_explicit(&s->tot_lags, 1ull, memory_order_relaxed);
        s->sess_lags++;
        s->win_lags++;
        nib_emit_builtin(nib, s->domain, BS_NIB_LEVEL_WARN, BS_NIB_BUILTIN_STATION_LAG,
                         "station_lag", rec->op, rec->slot, rec->gen, BS_NIB_FMT_BI_LAG,
                         s->name, (uint32_t)dur_us, 1u);
    }
}

static void nib_check_leaks(bs_nibbler_t *nib, const char *domain, const bs_nibbler_frame_sample_t *s,
                            uint64_t rss_bytes, uint64_t now_ns) {
    bs_nib_watchdog_t *w = &nib->wd;
    uint32_t cur[BS_NIBBLER_LEAK_METRICS] = {
        (uint32_t)(s->host_live_bytes >> 20), (uint32_t)(s->gpu_alloc_bytes >> 20),
        (uint32_t)(rss_bytes >> 20), s->live_tex, s->live_buf, s->live_smp,
        s->live_pso, s->live_lib, s->live_heap, s->live_as, s->live_iosurf, s->residency_live
    };
    for (uint32_t i = 0u; i < BS_NIBBLER_LEAK_METRICS; i++) {
        if (cur[i] > w->peak_metrics[i]) w->peak_metrics[i] = cur[i];
    }
    int check_growth = (!w->has_baseline || nib->leak_window_min_ns == 0ull ||
                        (now_ns >= w->last_leak_check_ns &&
                         (now_ns - w->last_leak_check_ns) >= nib->leak_window_min_ns)) ? 1 : 0;
    if (check_growth) {
        for (uint32_t i = 0u; i < BS_NIBBLER_LEAK_METRICS; i++) {
            if (!w->has_baseline) {
                w->prev_metrics[i] = cur[i];
                w->grow_streak[i]  = 0u;
                continue;
            }
            if (cur[i] > w->prev_metrics[i]) {
                if (w->grow_streak[i] < BS_NIB_LEAK_STREAK) w->grow_streak[i]++;
                if (w->grow_streak[i] >= BS_NIB_LEAK_STREAK) {
                    nib_emit_builtin(nib, domain, BS_NIB_LEVEL_ERROR, BS_NIB_BUILTIN_LEAK_GROWTH,
                                     "leak_growth", "watchdog", (uint32_t)s->frame_n, 0u,
                                     BS_NIB_FMT_BI_LEAK, nullptr, (i << 24) | (cur[i] & 0xFFFFFFu), 2u);
                }
            } else {
                w->grow_streak[i] = 0u;
            }
            w->prev_metrics[i] = cur[i];
        }
        w->last_leak_check_ns = now_ns;
    }
    if (s->retire_pending > 256u || s->retire_ovf > 0u) {
        if (w->retire_stall_streak < 2u) w->retire_stall_streak++;
        if (w->retire_stall_streak >= 2u) {
            uint32_t ovf  = (s->retire_ovf > 0xFFFFu) ? 0xFFFFu : s->retire_ovf;
            uint32_t pend = (s->retire_pending > 0xFFFFu) ? 0xFFFFu : s->retire_pending;
            nib_emit_builtin(nib, domain, BS_NIB_LEVEL_ERROR, BS_NIB_BUILTIN_RETIRE_STALL,
                             "retire_stall", "watchdog", (uint32_t)s->frame_n, 0u,
                             BS_NIB_FMT_BI_RETIRE, nullptr, (ovf << 16) | pend, 2u);
        }
    } else {
        w->retire_stall_streak = 0u;
    }
}

static uint32_t nib_check_thrash_cpu(bs_nibbler_t *nib, const char *domain,
                                     const bs_nibbler_frame_sample_t *s,
                                     uint64_t now_ns, uint64_t cur_cpu_us) {
    bs_nib_watchdog_t *w = &nib->wd;
    uint64_t d_pass = (s->passes_opened >= w->last_passes_opened) ? (s->passes_opened - w->last_passes_opened) : 0ull;
    uint64_t d_coal = (s->passes_coalesced >= w->last_passes_coalesced) ? (s->passes_coalesced - w->last_passes_coalesced) : 0ull;
    uint64_t d_draw = (s->draws_encoded >= w->last_draws_encoded) ? (s->draws_encoded - w->last_draws_encoded) : 0ull;
    uint64_t d_std  = (s->standin_fallbacks >= w->last_standin_fallbacks) ? (s->standin_fallbacks - w->last_standin_fallbacks) : 0ull;
    uint64_t d_ast  = (s->assets_installed >= w->last_assets_installed) ? (s->assets_installed - w->last_assets_installed) : 0ull;

    if (d_std > 60ull) {
        uint32_t cnt = (d_std > 0xFFFFFFull) ? 0xFFFFFFu : (uint32_t)d_std;
        nib_emit_builtin(nib, domain, BS_NIB_LEVEL_WARN, BS_NIB_BUILTIN_PIPELINE_THRASH,
                         "pipeline_thrash", "watchdog", (uint32_t)s->frame_n, 0u,
                         BS_NIB_FMT_BI_THRASH, nullptr, (2u << 24) | cnt, 3u);
    }
    if (d_pass > 12000ull && d_coal * 4ull < d_pass) {
        uint32_t cnt = (d_pass > 0xFFFFFFull) ? 0xFFFFFFu : (uint32_t)d_pass;
        nib_emit_builtin(nib, domain, BS_NIB_LEVEL_WARN, BS_NIB_BUILTIN_PIPELINE_THRASH,
                         "pipeline_thrash", "watchdog", (uint32_t)s->frame_n, 0u,
                         BS_NIB_FMT_BI_THRASH, nullptr, (0u << 24) | cnt, 3u);
    }
    if (d_ast > 6000ull) {
        uint32_t cnt = (d_ast > 0xFFFFFFull) ? 0xFFFFFFu : (uint32_t)d_ast;
        nib_emit_builtin(nib, domain, BS_NIB_LEVEL_WARN, BS_NIB_BUILTIN_PIPELINE_THRASH,
                         "pipeline_thrash", "watchdog", (uint32_t)s->frame_n, 0u,
                         BS_NIB_FMT_BI_THRASH, nullptr, (1u << 24) | cnt, 3u);
    }
    uint32_t cpu_pct = 0u;
    if (now_ns > w->last_sample_ns && cur_cpu_us >= w->last_cpu_us) {
        uint64_t dt_us = (now_ns - w->last_sample_ns) / 1000ull;
        if (dt_us > 0ull) cpu_pct = (uint32_t)(((cur_cpu_us - w->last_cpu_us) * 100ull) / dt_us);
        if (dt_us >= 250000ull && d_draw == 0ull && d_pass == 0ull && cpu_pct > 50u) {
            nib_emit_builtin(nib, domain, BS_NIB_LEVEL_WARN, BS_NIB_BUILTIN_CPU_SPIKE,
                             "cpu_spike", "watchdog", (uint32_t)s->frame_n, 0u,
                             BS_NIB_FMT_U32, "cpu_pct", cpu_pct, 3u);
        }
    }
    return cpu_pct;
}

static void nib_handle_frame(bs_nibbler_t *nib, const bs_nib_rec_t *rec) {
    uint64_t fseq = rec->aux_u64;
    bs_nib_frame_slot_t *fs = &nib->frame_ring[fseq & BS_NIB_FRAME_RING_MASK];
    uint64_t want = (fseq + 1ull) << 1;
    if (atomic_load_explicit(&fs->ready_seq, memory_order_acquire) != want) return;
    bs_nibbler_frame_sample_t s;
    (void)bs_mem_copy(nullptr, &s, sizeof(s), &fs->data, sizeof(s));
    atomic_thread_fence(memory_order_acquire);
    if (atomic_load_explicit(&fs->ready_seq, memory_order_relaxed) != want) return;
    if (s.frame_n == 0ull) return;

    bs_nib_watchdog_t *w = &nib->wd;
    if (w->has_baseline && s.frame_n <= w->last_sample_frame) return;
    const char *dom = (rec->domain && rec->domain[0] != '\0') ? rec->domain : "nibbler";
    uint64_t now_ns = bs_nibbler_now_ns();
    bs_nibbler_proc_metrics_t pm;
    bs_nibbler_sample_proc_metrics(&pm);
    nib_check_leaks(nib, dom, &s, pm.resident_bytes, now_ns);
    uint32_t cpu_pct = w->has_baseline ? nib_check_thrash_cpu(nib, dom, &s, now_ns, pm.cpu_time_us) : 0u;
    if (!w->has_baseline) {
        w->start_frame_n           = s.frame_n;
        w->start_passes_opened     = s.passes_opened;
        w->start_passes_coalesced  = s.passes_coalesced;
        w->start_draws_encoded     = s.draws_encoded;
        w->start_standin_fallbacks = s.standin_fallbacks;
    }
    w->last_fps_avg = s.fps_avg; w->last_fps_1pct_low = s.fps_1pct_low; w->last_fps_min = s.fps_min;
    w->last_render_w = s.render_w; w->last_render_h = s.render_h;
    float fpeak = (s.peak_frame_ms > s.frame_ms) ? s.peak_frame_ms : s.frame_ms;
    if (fpeak    > w->peak_frame_ms) w->peak_frame_ms = fpeak;
    if (s.gpu_ms > w->peak_gpu_ms)   w->peak_gpu_ms   = s.gpu_ms;
    if (w->last_heartbeat_ns == 0ull || (now_ns >= w->last_heartbeat_ns &&
                                         (now_ns - w->last_heartbeat_ns) >= nib->heartbeat_interval_ns)) {
        bs_nib_emit_heartbeat(nib, &s, now_ns, pm.resident_bytes, cpu_pct);
        w->last_heartbeat_ns = now_ns;
    }
    w->has_baseline = 1u; w->last_sample_frame = s.frame_n; w->last_sample_ns = now_ns;
    w->last_cpu_us = pm.cpu_time_us; w->last_passes_opened = s.passes_opened;
    w->last_passes_coalesced = s.passes_coalesced; w->last_draws_encoded = s.draws_encoded;
    w->last_standin_fallbacks = s.standin_fallbacks; w->last_assets_installed = s.assets_installed;
}

static void nib_handle_teardown(bs_nibbler_t *nib, const bs_nib_rec_t *rec) {
    uint32_t mid = (uint32_t)rec->aux_u64;
    uint32_t cnt = rec->detail_u;
    if (mid >= BS_NIBBLER_LEAK_METRICS || cnt == 0u) return;
    const char *dom = (rec->domain && rec->domain[0] != '\0') ? rec->domain : "nibbler";
    nib->wd.td_live[mid]  = cnt;
    nib->wd.td_first[mid] = rec->slot;
    nib->wd.td_last[mid]  = rec->gen;
    nib->wd.teardown_any  = 1u;
    nib_emit_builtin(nib, dom, BS_NIB_LEVEL_WARN, BS_NIB_BUILTIN_TEARDOWN_LEAK,
                     "teardown_leak", "teardown", rec->slot, rec->gen, BS_NIB_FMT_BI_TEARDOWN,
                     nullptr, (mid << 24) | (cnt & 0xFFFFFFu), 2u);
}

/* Reason tag & level per BS_NIB_BUILTIN_RECREATE_* outcome (indexed by code - RECREATE_LOST). */
static const struct { const char *reason; bs_nibbler_level_t level; } kNibRecreate[4] = {
    { "recreate_contents_lost",   BS_NIB_LEVEL_WARN },
    { "recreate_contents_copied", BS_NIB_LEVEL_INFO },
    { "recreate_after_evict",     BS_NIB_LEVEL_WARN },
    { "recreate_from_transient",  BS_NIB_LEVEL_INFO },
};
_Static_assert(BS_NIB_BUILTIN_RECREATE_TRANSIENT - BS_NIB_BUILTIN_RECREATE_LOST + 1u == 4u,
               "kNibRecreate must cover every BS_NIB_BUILTIN_RECREATE_* code");

static void nib_handle_recreate(bs_nibbler_t *nib, const bs_nib_rec_t *rec) {
    uint32_t code = (uint32_t)rec->aux_u64;
    if (code < BS_NIB_BUILTIN_RECREATE_LOST || code > BS_NIB_BUILTIN_RECREATE_TRANSIENT) return;
    uint32_t k = code - BS_NIB_BUILTIN_RECREATE_LOST;
    nib_emit_builtin(nib, rec->domain, kNibRecreate[k].level, code, kNibRecreate[k].reason, rec->op,
                     rec->slot, rec->gen, BS_NIB_FMT_U16_PAIR, "dims", rec->detail_u, 0u);
}

static void nib_handle_control(bs_nibbler_t *nib, const bs_nib_rec_t *rec) {
    if (rec->detail_u == BS_NIB_CTRL_SESSION_START) {
        if (nib->wd.session_start_ns == 0ull) nib->wd.session_start_ns = bs_nibbler_now_ns();
        bs_nib_emit_open_log(nib);
        bs_nib_emit_header(nib);
        bs_nib_emit_flush_log(nib, 1);
    } else if (rec->detail_u == BS_NIB_CTRL_SUMMARY) {
        uint32_t rsn = (uint32_t)rec->aux_u64;
        bs_nib_analyze_flush_suppressed(nib);
        bs_nib_emit_summary(nib, rsn);
        if (rsn == BS_NIB_SUMMARY_TOGGLE_OFF) {
            if (nib->capture_dir[0] == '\0') bs_nib_emit_close_log(nib);
            nib_reset_session_state(nib);
        }
    }
}

static void nib_handle_counter(bs_nibbler_t *nib, const bs_nib_rec_t *rec) {
    uint64_t delta = rec->aux_u64;
    if (delta == 0ull) return;
    bs_nib_counter_ent_t *c = nib_intern_counter(nib, rec->domain, rec->reason);
    if (!c) return;
    atomic_fetch_add_explicit(&c->tot_val, delta, memory_order_relaxed);
    atomic_fetch_add_explicit(&c->tot_updates, 1ull, memory_order_relaxed);
    uint64_t prev_mx = atomic_load_explicit(&c->tot_max_delta, memory_order_relaxed);
    if (delta > prev_mx) atomic_store_explicit(&c->tot_max_delta, delta, memory_order_relaxed);
    c->sess_val += delta;
    c->sess_updates++;
    if (delta > c->sess_max_delta) c->sess_max_delta = delta;
    c->win_val += delta;
    c->win_updates++;
}

typedef void (*nib_rec_handler_fn_t)(bs_nibbler_t *nib, const bs_nib_rec_t *rec);

static const nib_rec_handler_fn_t kNibRecHandlers[BS_NIB_TAG_COUNT] = {
    nullptr,             /* 0: NONE */
    nib_handle_fault,    /* 1: FAULT */
    nib_handle_station,  /* 2: STATION */
    nib_handle_frame,    /* 3: FRAME */
    nib_handle_teardown, /* 4: TEARDOWN */
    nib_handle_control,  /* 5: CONTROL */
    nib_handle_recreate, /* 6: RECREATE */
    nib_handle_counter   /* 7: COUNTER */
};

void bs_nib_analyze_record(bs_nibbler_t *nib, const bs_nib_rec_t *rec) {
    if (!nib || !rec || rec->tag >= BS_NIB_TAG_COUNT) return;
    if (kNibRecHandlers[rec->tag]) kNibRecHandlers[rec->tag](nib, rec);
}

static void nib_drain_ovf_slot(bs_nibbler_t *nib, uint32_t idx) {
    bs_nib_ovf_slot_t *os = &nib->ovf_table[idx];
    if (atomic_load_explicit(&os->state, memory_order_acquire) != 2u) return;
    uint64_t tot = atomic_load_explicit(&os->overflow_total, memory_order_acquire);
    uint64_t ovf = tot - os->overflow_drained;
    if (ovf == 0ull) return;
    os->overflow_drained = tot;

    uint32_t s = 0u, g = 0u, d = 0u;
    const char *op = "unknown";
    uint32_t st = atomic_load_explicit(&os->sample_state, memory_order_acquire);
    while (st == 1u) {
        bs_os_thread_yield();
        st = atomic_load_explicit(&os->sample_state, memory_order_acquire);
    }
    if (st == 2u) {
        s = os->sample_slot; g = os->sample_gen; d = os->sample_detail;
        if (os->sample_op) op = os->sample_op;
        atomic_store_explicit(&os->sample_state, 0u, memory_order_release);
    }
    nib_fault_args_t fa;
    fa.domain         = os->domain;
    fa.reason         = os->reason;
    fa.op             = op;
    fa.level          = (bs_nibbler_level_t)os->level;
    fa.fmt_kind       = os->fmt_kind;
    fa.is_builtin_lag = (os->fmt_kind == BS_NIB_FMT_BI_LAG) ? 1u : 0u;
    fa.code           = os->code;
    fa.slot           = s;
    fa.gen            = g;
    fa.detail_u       = d;
    fa.detail_src     = os->detail;
    fa.count          = ovf;
    nib_consume_fault(nib, &fa);
}

void bs_nib_analyze_drain_overflows(bs_nibbler_t *nib, int drain_all) {
    if (!nib || !nib->ovf_table) return;
    uint64_t lo = atomic_exchange_explicit(&nib->pending_ovf_lo, 0ull, memory_order_seq_cst);
    uint64_t hi = atomic_exchange_explicit(&nib->pending_ovf_hi, 0ull, memory_order_seq_cst);
    if (drain_all) {
        for (uint32_t i = 0u; i < BS_NIB_OVF_CAP; i++) nib_drain_ovf_slot(nib, i);
        return;
    }
    while (lo != 0ull) {
        uint32_t bit = (uint32_t)__builtin_ctzll(lo);
        lo &= (lo - 1ull);
        nib_drain_ovf_slot(nib, bit);
    }
    while (hi != 0ull) {
        uint32_t bit = (uint32_t)__builtin_ctzll(hi);
        hi &= (hi - 1ull);
        nib_drain_ovf_slot(nib, 64u + bit);
    }
}

void bs_nib_analyze_flush_suppressed(bs_nibbler_t *nib) {
    if (!nib || nib->disable_log) return;
    for (uint32_t i = 0u; i < nib->fault_count; i++) {
        bs_nib_fault_ent_t *fe = &nib->faults[i];
        if (fe->total_seen > fe->last_logged_total) {
            uint64_t delta = fe->total_seen - fe->last_logged_total;
            bs_nib_emit_fault_line(nib, fe, delta, 0);
            fe->last_logged_total = fe->total_seen;
        }
    }
    bs_nib_emit_flush_log(nib, 1);
}
