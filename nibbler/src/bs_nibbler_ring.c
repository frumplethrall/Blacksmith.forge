/*
 * Blacksmith/nibbler/src/bs_nibbler_ring.c
 * Layer 2 BS_NIBBLER Lifecycle, Zero-Registration Lock-Free MPSC Ring & E-Core Loop.
 *
 * ZERO higher-layer headers/names/getenv(); ZERO mutable globals (Gate A6);
 * 100% bs_bellows_mem_ops.h (Gate A21); 0 polling/pthread_mutex/cond (Gate A11); all fns <= 75L.
 */
#include "bs_nibbler_internal.h"

#include <string.h>

static void nib_copy_cstr(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    dst[0] = '\0';
    if (!src || src[0] == '\0') return;
    size_t len = strlen(src);
    if (len >= cap) len = cap - 1u;
    (void)bs_mem_copy(nullptr, dst, cap, src, len);
    dst[len] = '\0';
}

static int nib_str_eq(const char *a, const char *b) {
    if (a == b) return 1;
    if (!a || !b) return 0;
    return (strcmp(a, b) == 0) ? 1 : 0;
}

static int nib_has_work_or_stop(void *ctx) {
    bs_nibbler_t *nib = (bs_nibbler_t *)ctx;
    if (atomic_load_explicit(&nib->wake_flag, memory_order_acquire) != 0ull) return 1;
    if (nib->ring_rpos_local < atomic_load_explicit(&nib->ring_wpos, memory_order_acquire)) return 1;
    if (atomic_load_explicit(&nib->ctrl_pending_mask, memory_order_acquire) != 0u) return 1;
    if (atomic_load_explicit(&nib->pending_frame_seq, memory_order_acquire) != 0ull) return 1;
    if (atomic_load_explicit(&nib->td_ovf_mask, memory_order_acquire) != 0u) return 1;
    if (atomic_load_explicit(&nib->stop, memory_order_acquire) != 0u) return 1;
    uint64_t req  = atomic_load_explicit(&nib->flush_req_seq, memory_order_acquire);
    uint64_t done = atomic_load_explicit(&nib->flush_done_seq, memory_order_acquire);
    return (req > done) ? 1 : 0;
}

typedef struct nib_flush_wait {
    bs_nibbler_t *nib;
    uint64_t      target;
} nib_flush_wait_t;

static int nib_flush_reached(void *ctx) {
    const nib_flush_wait_t *w = (const nib_flush_wait_t *)ctx;
    return (atomic_load_explicit(&w->nib->flush_done_seq, memory_order_acquire) >= w->target ||
            atomic_load_explicit(&w->nib->stop, memory_order_acquire) != 0u) ? 1 : 0;
}

static void nib_drain_ring(bs_nibbler_t *nib, int wait_inflight) {
    uint64_t r = nib->ring_rpos_local;
    uint32_t batch = 0u;
    for (;;) {
        uint64_t w = atomic_load_explicit(&nib->ring_wpos, memory_order_acquire);
        if (r >= w) break;
        bs_nib_rec_t *rec = &nib->ring[r & BS_NIB_RING_MASK];
        if (atomic_load_explicit(&rec->ready_seq, memory_order_acquire) != r + 1ull) {
            bs_os_thread_yield();
            if (!wait_inflight) break;
            continue;
        }
        bs_nib_rec_t local;
        local.domain   = rec->domain;
        local.reason   = rec->reason;
        local.op       = rec->op;
        local.detail   = rec->detail;
        local.slot     = rec->slot;
        local.gen      = rec->gen;
        local.detail_u = rec->detail_u;
        local.tag      = rec->tag;
        local.level    = rec->level;
        local.fmt_kind = rec->fmt_kind;
        local.bucket   = rec->bucket;
        local.aux_u64  = rec->aux_u64;
        r++;
        nib->ring_rpos_local = r;
        if (++batch >= BS_NIB_RPOS_BATCH) {
            atomic_store_explicit(&nib->ring_rpos, r, memory_order_release);
            batch = 0u;
        }
        bs_nib_analyze_record(nib, &local);
    }
    if (batch > 0u) atomic_store_explicit(&nib->ring_rpos, r, memory_order_release);
}

static void nib_drain_fallbacks(bs_nibbler_t *nib) {
    uint32_t cmask = atomic_exchange_explicit(&nib->ctrl_pending_mask, 0u, memory_order_acq_rel);
    if ((cmask & BS_NIB_CTRL_PEND_START) != 0u) {
        bs_nib_rec_t rec;
        (void)bs_mem_zero(nullptr, &rec, sizeof(rec));
        rec.tag = BS_NIB_TAG_CONTROL; rec.detail_u = BS_NIB_CTRL_SESSION_START; rec.op = "session_start";
        bs_nib_analyze_record(nib, &rec);
    }
    uint64_t pfseq = atomic_exchange_explicit(&nib->pending_frame_seq, 0ull, memory_order_acq_rel);
    if (pfseq != 0ull) {
        bs_nib_rec_t rec;
        (void)bs_mem_zero(nullptr, &rec, sizeof(rec));
        rec.domain  = atomic_load_explicit(&nib->pending_frame_dom, memory_order_acquire);
        rec.op      = "frame";
        rec.tag     = BS_NIB_TAG_FRAME;
        rec.aux_u64 = pfseq - 1ull;
        bs_nib_analyze_record(nib, &rec);
    }
    uint32_t tmask = atomic_exchange_explicit(&nib->td_ovf_mask, 0u, memory_order_acq_rel);
    for (uint32_t m = 0u; tmask != 0u && m < BS_NIBBLER_LEAK_METRICS; m++) {
        if ((tmask & (1u << m)) == 0u) continue;
        bs_nib_rec_t rec;
        (void)bs_mem_zero(nullptr, &rec, sizeof(rec));
        rec.domain   = atomic_load_explicit(&nib->td_ovf_dom[m], memory_order_acquire);
        rec.op       = "teardown";
        rec.slot     = atomic_load_explicit(&nib->td_ovf_first[m], memory_order_acquire);
        rec.gen      = atomic_load_explicit(&nib->td_ovf_last[m], memory_order_acquire);
        rec.detail_u = atomic_load_explicit(&nib->td_ovf_live[m], memory_order_acquire);
        rec.tag      = BS_NIB_TAG_TEARDOWN;
        rec.aux_u64  = (uint64_t)m;
        bs_nib_analyze_record(nib, &rec);
    }
    if ((cmask & BS_NIB_CTRL_PEND_SUMMARY) != 0u) {
        bs_nib_rec_t rec;
        (void)bs_mem_zero(nullptr, &rec, sizeof(rec));
        rec.tag      = BS_NIB_TAG_CONTROL;
        rec.detail_u = BS_NIB_CTRL_SUMMARY;
        rec.aux_u64  = (uint64_t)atomic_load_explicit(&nib->pending_summary_reason, memory_order_acquire);
        rec.op       = "summary";
        bs_nib_analyze_record(nib, &rec);
    }
}

static void nib_ecore_main(void *ctx) {
    bs_nibbler_t *nib = (bs_nibbler_t *)ctx;
    bs_os_thread_set_qos(BS_OS_QOS_UTILITY, 0);
    for (;;) {
        (void)bs_waitword_wait(&nib->ww, nib_has_work_or_stop, nib, BS_FUTEX_INFINITE);
        (void)atomic_exchange_explicit(&nib->wake_flag, 0ull, memory_order_seq_cst);
        uint64_t fseq  = atomic_load_explicit(&nib->flush_req_seq, memory_order_acquire);
        uint64_t fdone = atomic_load_explicit(&nib->flush_done_seq, memory_order_relaxed);
        int stopping   = (atomic_load_explicit(&nib->stop, memory_order_acquire) != 0u) ? 1 : 0;
        int want_sync  = (fseq > fdone || stopping) ? 1 : 0;
        nib_drain_ring(nib, want_sync);
        bs_nib_analyze_drain_overflows(nib, want_sync);
        nib_drain_fallbacks(nib);
        bs_nib_emit_flush_log(nib, (fseq > fdone) ? 1 : 0);
        if (fseq > fdone) {
            atomic_store_explicit(&nib->flush_done_seq, fseq, memory_order_release);
            bs_waitword_wake_all(&nib->flush_ww);
        }
        if (stopping) {
            nib_drain_ring(nib, 1);
            bs_nib_analyze_drain_overflows(nib, 1);
            nib_drain_fallbacks(nib);
            bs_nib_analyze_flush_suppressed(nib);
            bs_nib_emit_close_log(nib);
            uint64_t fin = atomic_load_explicit(&nib->flush_req_seq, memory_order_acquire);
            atomic_store_explicit(&nib->flush_done_seq, fin, memory_order_release);
            bs_waitword_wake_all(&nib->flush_ww);
            break;
        }
    }
}

static void nib_signal_wake(bs_nibbler_t *nib) {
    if (atomic_load_explicit(&nib->wake_flag, memory_order_seq_cst) == 0ull) {
        if (atomic_exchange_explicit(&nib->wake_flag, 1ull, memory_order_seq_cst) == 0ull) {
            bs_waitword_wake_one(&nib->ww);
        }
    }
}

static int nib_ring_push(bs_nibbler_t *nib, const bs_nib_rec_t *src, int wake_now) {
    uint64_t r = atomic_load_explicit(&nib->ring_rpos, memory_order_acquire);
    uint64_t w = atomic_load_explicit(&nib->ring_wpos, memory_order_relaxed);
    for (uint32_t attempt = 0u; attempt < 32u; attempt++) {
        if (w - r >= BS_NIB_RING_CAP) {
            r = atomic_load_explicit(&nib->ring_rpos, memory_order_acquire);
            if (w - r >= BS_NIB_RING_CAP) return 0;
        }
        if (atomic_compare_exchange_weak_explicit(&nib->ring_wpos, &w, w + 1ull,
                                                  memory_order_acq_rel, memory_order_relaxed)) {
            bs_nib_rec_t *rec = &nib->ring[w & BS_NIB_RING_MASK];
            rec->domain   = src->domain;
            rec->reason   = src->reason;
            rec->op       = src->op;
            rec->detail   = src->detail;
            rec->slot     = src->slot;
            rec->gen      = src->gen;
            rec->detail_u = src->detail_u;
            rec->tag      = src->tag;
            rec->level    = src->level;
            rec->fmt_kind = src->fmt_kind;
            rec->bucket   = src->bucket;
            rec->aux_u64  = src->aux_u64;
            atomic_store_explicit(&rec->ready_seq, w + 1ull, memory_order_release);
            uint64_t next_w = w + 1ull;
            uint64_t pend   = (next_w >= r) ? (next_w - r) : 0ull;
            if (wake_now || (pend >= BS_NIB_STATION_WAKE_BATCH &&
                             ((next_w & (BS_NIB_STATION_WAKE_BATCH - 1u)) == 0ull ||
                              pend >= (BS_NIB_RING_CAP / 2u)))) {
                nib_signal_wake(nib);
            }
            return 1;
        }
    }
    return 0;
}

static bs_nib_ovf_slot_t *nib_claim_ovf_slot(bs_nibbler_t *nib, const bs_nib_rec_t *src,
                                             uint32_t *out_idx) {
    uint64_t h1 = bs_hash_fnv64_cstr(BS_HASH_FNV64_SEED, src->domain, 64u);
    uint64_t h2 = bs_hash_fnv64_cstr(BS_HASH_FNV64_SEED, src->reason, 64u);
    uint64_t h  = bs_hash_combine64(h1, h2);
    uint32_t idx0 = (uint32_t)(h & BS_NIB_OVF_MASK);
    for (uint32_t probe = 0u; probe < BS_NIB_OVF_CAP; probe++) {
        uint32_t idx = (idx0 + probe) & BS_NIB_OVF_MASK;
        bs_nib_ovf_slot_t *cand = &nib->ovf_table[idx];
        uint32_t st = atomic_load_explicit(&cand->state, memory_order_acquire);
        if (st == 0u) {
            uint32_t exp = 0u;
            if (atomic_compare_exchange_strong_explicit(&cand->state, &exp, 1u,
                                                        memory_order_acq_rel, memory_order_acquire)) {
                cand->domain   = src->domain;
                cand->reason   = src->reason;
                cand->level    = src->level;
                cand->fmt_kind = src->fmt_kind;
                cand->bucket   = src->bucket;
                cand->code     = (uint32_t)src->aux_u64;
                cand->detail   = src->detail;
                atomic_store_explicit(&cand->state, 2u, memory_order_release);
                *out_idx = idx;
                return cand;
            }
            st = exp;
        }
        while (st == 1u) {
            bs_os_thread_yield();
            st = atomic_load_explicit(&cand->state, memory_order_acquire);
        }
        if (st == 2u && nib_str_eq(cand->domain, src->domain) && nib_str_eq(cand->reason, src->reason)) {
            *out_idx = idx;
            return cand;
        }
    }
    *out_idx = BS_NIB_OVF_CAP - 1u;
    return &nib->ovf_table[BS_NIB_OVF_CAP - 1u];
}

static void nib_record_overflow(bs_nibbler_t *nib, const bs_nib_rec_t *src) {
    if (!nib->ovf_table) return;
    uint32_t idx = 0u;
    bs_nib_ovf_slot_t *os = nib_claim_ovf_slot(nib, src, &idx);
    uint32_t sexp = 0u;
    if (atomic_load_explicit(&os->sample_state, memory_order_relaxed) == 0u &&
        atomic_compare_exchange_strong_explicit(&os->sample_state, &sexp, 1u,
                                                memory_order_acq_rel, memory_order_relaxed)) {
        os->sample_slot = src->slot; os->sample_gen = src->gen;
        os->sample_detail = src->detail_u; os->sample_op = src->op;
        atomic_store_explicit(&os->sample_state, 2u, memory_order_release);
    }
    atomic_fetch_add_explicit(&os->overflow_total, 1ull, memory_order_seq_cst);
    _Atomic uint64_t *mask = (idx < 64u) ? &nib->pending_ovf_lo : &nib->pending_ovf_hi;
    uint64_t bit = 1ull << (idx & 63u);
    if ((atomic_load_explicit(mask, memory_order_seq_cst) & bit) == 0ull) {
        (void)atomic_fetch_or_explicit(mask, bit, memory_order_seq_cst);
    }
    nib_signal_wake(nib);
}

static int nib_ensure_thread_locked(bs_nibbler_t *nib) {
    if (nib->thread) return 1;
    nib->thread = bs_os_thread_spawn(nib_ecore_main, nib);
    if (!nib->thread) return 0;
    atomic_store_explicit(&nib->thread_started, 1u, memory_order_release);
    return 1;
}

static void nib_apply_create_desc(bs_nibbler_t *nib, const bs_nibbler_create_desc_t *desc,
                                  uint32_t *out_init_mode) {
    *out_init_mode = BS_NIBBLER_OFF;
    if (!desc) return;
    *out_init_mode = (desc->initial_mode <= BS_NIBBLER_CAPTURE) ? desc->initial_mode : BS_NIBBLER_OFF;
    nib->lag_thresh_override_ms = desc->lag_thresh_override_ms;
    if (desc->heartbeat_interval_ms > 0u) {
        nib->heartbeat_interval_ns = (uint64_t)desc->heartbeat_interval_ms * 1000000ull;
    }
    if (desc->leak_window_min_ms == BS_NIBBLER_LEAK_WINDOW_NO_FLOOR) {
        nib->leak_window_min_ns = 0ull;
    } else if (desc->leak_window_min_ms > 0u) {
        nib->leak_window_min_ns = (uint64_t)desc->leak_window_min_ms * 1000000ull;
    }
    nib->allow_auto_log = desc->allow_auto_log ? 1u : 0u;
    nib->disable_log    = desc->disable_log ? 1u : 0u;
    nib->cb             = desc->cb;
    nib->cb_ctx         = desc->cb_ctx;
    nib_copy_cstr(nib->capture_dir, sizeof(nib->capture_dir), desc->capture_dir);
    nib_copy_cstr(nib->data_dir, sizeof(nib->data_dir), desc->data_dir);
    nib_copy_cstr(nib->logs_dir, sizeof(nib->logs_dir), desc->logs_dir);
    nib_copy_cstr(nib->home_dir, sizeof(nib->home_dir), desc->home_dir);
    nib_copy_cstr(nib->gpu_label, sizeof(nib->gpu_label), desc->gpu_label);
}

bs_nibbler_t *bs_nibbler_create(const bs_nibbler_create_desc_t *desc) {
    bs_mem_t *mem = desc ? desc->mem : nullptr;
    bs_nibbler_t *nib = (bs_nibbler_t *)bs_mem_host_alloc(mem, (uint64_t)sizeof(bs_nibbler_t), 64u);
    if (!nib) return nullptr;
    (void)bs_mem_zero(mem, nib, sizeof(*nib));
    nib->mem = mem;
    nib->ovf_table = (bs_nib_ovf_slot_t *)bs_mem_host_alloc(
        mem, (uint64_t)BS_NIB_OVF_CAP * sizeof(bs_nib_ovf_slot_t), 64u);
    nib->faults = (bs_nib_fault_ent_t *)bs_mem_host_calloc(
        mem, BS_NIB_MAX_FAULTS, sizeof(bs_nib_fault_ent_t));
    nib->stations = (bs_nib_station_ent_t *)bs_mem_host_calloc(
        mem, BS_NIB_MAX_STATIONS, sizeof(bs_nib_station_ent_t));
    nib->counters = (bs_nib_counter_ent_t *)bs_mem_host_calloc(
        mem, BS_NIB_MAX_COUNTERS, sizeof(bs_nib_counter_ent_t));
    if (!nib->ovf_table || !nib->faults || !nib->stations || !nib->counters) {
        bs_nibbler_destroy(nib);
        return nullptr;
    }
    (void)bs_mem_zero(mem, nib->ovf_table, (size_t)BS_NIB_OVF_CAP * sizeof(bs_nib_ovf_slot_t));
    nib->ctl_lock              = (bs_lock_t)BS_LOCK_INIT;
    nib->archive_lock          = (bs_lock_t)BS_LOCK_INIT;
    nib->hud_lock              = (bs_lock_t)BS_LOCK_INIT;
    nib->ww                    = (bs_waitword_t)BS_WAITWORD_INIT;
    nib->flush_ww              = (bs_waitword_t)BS_WAITWORD_INIT;
    nib->heartbeat_interval_ns = 2000000000ull;
    nib->leak_window_min_ns    = (uint64_t)BS_NIBBLER_LEAK_WINDOW_DEFAULT_MS * 1000000ull;

    uint32_t init_mode = BS_NIBBLER_OFF;
    nib_apply_create_desc(nib, desc, &init_mode);
    atomic_store_explicit(&nib->mode, (init_mode == BS_NIBBLER_PROFILE) ? BS_NIBBLER_PROFILE : BS_NIBBLER_OFF,
                          memory_order_release);
    if (init_mode == BS_NIBBLER_CAPTURE) {
        bs_nibbler_set_mode(nib, BS_NIBBLER_CAPTURE);
        if (bs_nibbler_get_mode(nib) != BS_NIBBLER_CAPTURE) {
            bs_nibbler_destroy(nib);
            return nullptr;
        }
    }
    return nib;
}

void bs_nibbler_destroy(bs_nibbler_t *nib) {
    if (!nib) return;
    atomic_store_explicit(&nib->mode, BS_NIBBLER_OFF, memory_order_release);
    if (nib->thread) {
        atomic_store_explicit(&nib->stop, 1u, memory_order_release);
        bs_waitword_wake_one(&nib->ww);
        bs_os_thread_join(nib->thread);
        nib->thread = nullptr;
        atomic_store_explicit(&nib->thread_started, 0u, memory_order_release);
    }
    bs_nib_emit_close_log(nib);
    bs_mem_t *mem = nib->mem;
    if (nib->log_buf)   bs_mem_host_free(mem, nib->log_buf);
    if (nib->ovf_table) bs_mem_host_free(mem, nib->ovf_table);
    if (nib->faults)    bs_mem_host_free(mem, nib->faults);
    if (nib->stations)  bs_mem_host_free(mem, nib->stations);
    if (nib->counters)  bs_mem_host_free(mem, nib->counters);
    bs_mem_host_free(mem, nib);
}

void bs_nibbler_set_gpu_label(bs_nibbler_t *nib, const char *gpu_label) {
    if (!nib || !gpu_label || gpu_label[0] == '\0') return;
    bs_lock_lock(&nib->ctl_lock);
    nib_copy_cstr(nib->gpu_label, sizeof(nib->gpu_label), gpu_label);
    bs_lock_unlock(&nib->ctl_lock);
}

void bs_nibbler_set_mode(bs_nibbler_t *nib, uint32_t mode) {
    if (!nib) return;
    if (mode > BS_NIBBLER_CAPTURE) mode = BS_NIBBLER_OFF;
    int do_flush = 0;

    bs_lock_lock(&nib->ctl_lock);
    uint32_t prev = atomic_load_explicit(&nib->mode, memory_order_acquire);
    if (mode == BS_NIBBLER_CAPTURE) {
        if (nib_ensure_thread_locked(nib)) {
            atomic_store_explicit(&nib->mode, BS_NIBBLER_CAPTURE, memory_order_release);
            if (prev != BS_NIBBLER_CAPTURE) {
                bs_nib_rec_t rec;
                (void)bs_mem_zero(nullptr, &rec, sizeof(rec));
                rec.tag = BS_NIB_TAG_CONTROL; rec.detail_u = BS_NIB_CTRL_SESSION_START; rec.op = "session_start";
                if (!nib_ring_push(nib, &rec, 1)) {
                    (void)atomic_fetch_or_explicit(&nib->ctrl_pending_mask, BS_NIB_CTRL_PEND_START, memory_order_release);
                    nib_signal_wake(nib);
                }
                do_flush = 1;
            }
        }
    } else {
        atomic_store_explicit(&nib->mode, mode, memory_order_release);
        if (prev == BS_NIBBLER_CAPTURE && nib->thread) {
            bs_nib_rec_t rec;
            (void)bs_mem_zero(nullptr, &rec, sizeof(rec));
            rec.tag = BS_NIB_TAG_CONTROL; rec.detail_u = BS_NIB_CTRL_SUMMARY;
            rec.aux_u64 = BS_NIB_SUMMARY_TOGGLE_OFF; rec.op = "toggle_off";
            if (!nib_ring_push(nib, &rec, 1)) {
                atomic_store_explicit(&nib->pending_summary_reason, BS_NIB_SUMMARY_TOGGLE_OFF, memory_order_release);
                (void)atomic_fetch_or_explicit(&nib->ctrl_pending_mask, BS_NIB_CTRL_PEND_SUMMARY, memory_order_release);
                nib_signal_wake(nib);
            }
            do_flush = 1;
        }
    }
    bs_lock_unlock(&nib->ctl_lock);
    if (do_flush) bs_nibbler_flush(nib);
}

uint32_t bs_nibbler_get_mode(const bs_nibbler_t *nib) {
    if (!nib) return BS_NIBBLER_OFF;
    return atomic_load_explicit(&nib->mode, memory_order_acquire);
}

void bs_nibbler_flush(bs_nibbler_t *nib) {
    if (!nib || atomic_load_explicit(&nib->thread_started, memory_order_acquire) == 0u) return;
    uint64_t target = atomic_fetch_add_explicit(&nib->flush_req_seq, 1ull, memory_order_acq_rel) + 1ull;
    nib_signal_wake(nib);
    bs_waitword_wake_one(&nib->ww);
    nib_flush_wait_t fw = { nib, target };
    (void)bs_waitword_wait(&nib->flush_ww, nib_flush_reached, &fw, 5000u);
}

static void nib_emit_fault_core(bs_nibbler_t *nib, const char *domain, bs_nibbler_level_t level,
                                uint8_t bucket, uint32_t code, const char *reason, const char *op,
                                uint32_t slot, uint32_t gen, uint8_t fmt_kind,
                                bs_nib_detail_src_t detail, uint32_t detail_u) {
    if (!nib || atomic_load_explicit(&nib->mode, memory_order_acquire) != BS_NIBBLER_CAPTURE) return;
    const char *dom = (domain && domain[0] != '\0') ? domain : "nibbler";
    const char *rsn = (reason && reason[0] != '\0') ? reason : "contract";
    bs_nib_dom_stats_t *ds = bs_nib_intern_dom_stats(nib, dom);

    bs_nib_rec_t rec;
    rec.domain   = dom;
    rec.reason   = rsn;
    rec.op       = op;
    rec.detail   = detail;
    rec.slot     = slot;
    rec.gen      = gen;
    rec.detail_u = detail_u;
    rec.tag      = BS_NIB_TAG_FAULT;
    rec.level    = (uint8_t)level;
    rec.fmt_kind = fmt_kind;
    rec.bucket   = bucket;
    rec.aux_u64  = (uint64_t)code;

    if (nib_ring_push(nib, &rec, 1)) {
        if (ds) {
            atomic_fetch_add_explicit(&ds->ring_emitted, 1ull, memory_order_relaxed);
            if (bucket < BS_NIBBLER_MAX_BUCKETS) {
                atomic_fetch_add_explicit(&ds->bucket_counts[bucket], 1ull, memory_order_relaxed);
            }
        }
    } else {
        if (ds) {
            atomic_fetch_add_explicit(&ds->overflow_total, 1ull, memory_order_relaxed);
            if (bucket < BS_NIBBLER_MAX_BUCKETS) {
                atomic_fetch_add_explicit(&ds->bucket_counts[bucket], 1ull, memory_order_relaxed);
            }
        }
        nib_record_overflow(nib, &rec);
    }
}

BS_NIBBLE_COLD_ATTR
void bs_nibbler_fault(bs_nibbler_t *nib, const char *domain, bs_nibbler_level_t level,
                      const char *reason, const char *op, uint32_t slot, uint32_t gen,
                      uint32_t fmt_kind, const char *detail_tag, uint32_t detail_u) {
    uint8_t fk = (fmt_kind < BS_NIB_FMT_CUSTOM) ? (uint8_t)fmt_kind : (uint8_t)BS_NIB_FMT_HEX;
    bs_nib_detail_src_t dsrc;
    dsrc.tag = detail_tag;
    nib_emit_fault_core(nib, domain, level, BS_NIB_NO_BUCKET, 0u, reason, op, slot, gen, fk, dsrc, detail_u);
}

BS_NIBBLE_COLD_ATTR
void bs_nibbler_fault_ex(bs_nibbler_t *nib, const char *domain, bs_nibbler_level_t level,
                         uint8_t bucket, uint32_t code, const char *reason, const char *op,
                         uint32_t slot, uint32_t gen, uint32_t fmt_kind,
                         const char *detail_tag, uint32_t detail_u) {
    uint8_t fk = (fmt_kind < BS_NIB_FMT_CUSTOM) ? (uint8_t)fmt_kind : (uint8_t)BS_NIB_FMT_HEX;
    bs_nib_detail_src_t dsrc;
    dsrc.tag = detail_tag;
    nib_emit_fault_core(nib, domain, level, bucket, code, reason, op, slot, gen, fk, dsrc, detail_u);
}

BS_NIBBLE_COLD_ATTR
void bs_nibbler_fault_custom(bs_nibbler_t *nib, const char *domain, bs_nibbler_level_t level,
                             uint8_t bucket, uint32_t code, const char *reason, const char *op,
                             uint32_t slot, uint32_t gen, bs_nibbler_detail_fmt_cb_t fmt_fn,
                             uint32_t detail_u) {
    bs_nib_detail_src_t dsrc;
    uint8_t fk = BS_NIB_FMT_HEX;
    if (fmt_fn) {
        dsrc.fn = fmt_fn;
        fk      = BS_NIB_FMT_CUSTOM;
    } else {
        dsrc.tag = nullptr;
    }
    nib_emit_fault_core(nib, domain, level, bucket, code, reason, op, slot, gen, fk, dsrc, detail_u);
}

uint64_t bs_nibbler_station_begin(const bs_nibbler_t *nib) {
    if (!nib || atomic_load_explicit(&nib->mode, memory_order_acquire) != BS_NIBBLER_CAPTURE) return 0ull;
    return bs_nibbler_now_ns();
}

BS_NIBBLE_COLD_ATTR
void bs_nibbler_station_end(bs_nibbler_t *nib, const char *domain, const char *station,
                            uint32_t default_thresh_us, uint64_t t0_ns,
                            uint32_t slot, uint32_t gen, const char *op) {
    if (!t0_ns || !nib || atomic_load_explicit(&nib->mode, memory_order_acquire) != BS_NIBBLER_CAPTURE) return;
    uint64_t now = bs_nibbler_now_ns();
    uint64_t dur_us = (now > t0_ns) ? ((now - t0_ns) / 1000ull) : 0ull;
    bs_nibbler_emit_station(nib, domain, station, default_thresh_us, dur_us, slot, gen, op);
}

BS_NIBBLE_COLD_ATTR
void bs_nibbler_emit_station(bs_nibbler_t *nib, const char *domain, const char *station,
                             uint32_t default_thresh_us, uint64_t dur_us,
                             uint32_t slot, uint32_t gen, const char *op) {
    if (!nib || atomic_load_explicit(&nib->mode, memory_order_acquire) != BS_NIBBLER_CAPTURE) return;
    const char *dom = (domain && domain[0] != '\0') ? domain : "nibbler";
    const char *stn = (station && station[0] != '\0') ? station : "station";
    uint32_t dur_u32 = (dur_us > UINT32_MAX) ? UINT32_MAX : (uint32_t)dur_us;

    bs_nib_rec_t rec;
    rec.domain     = dom;
    rec.reason     = stn;
    rec.op         = op;
    rec.detail.tag = nullptr;
    rec.slot       = slot;
    rec.gen        = gen;
    rec.detail_u   = 0u;
    rec.tag        = BS_NIB_TAG_STATION;
    rec.level      = (uint8_t)BS_NIB_LEVEL_INFO;
    rec.fmt_kind   = (uint8_t)BS_NIB_FMT_HEX;
    rec.bucket     = BS_NIB_NO_BUCKET;
    rec.aux_u64    = ((uint64_t)default_thresh_us << 32) | (uint64_t)dur_u32;

    uint64_t thresh_us = (nib->lag_thresh_override_ms > 0u)
                             ? ((uint64_t)nib->lag_thresh_override_ms * 1000ull)
                             : (uint64_t)default_thresh_us;
    int wake_now = (thresh_us > 0ull && dur_us > thresh_us) ? 1 : 0;

    if (!nib_ring_push(nib, &rec, wake_now)) {
        if (wake_now) {
            bs_nib_dom_stats_t *ds = bs_nib_intern_dom_stats(nib, dom);
            if (ds) {
                atomic_fetch_add_explicit(&ds->overflow_total, 1ull, memory_order_relaxed);
                atomic_fetch_add_explicit(&ds->station_lags, 1ull, memory_order_relaxed);
            }
            rec.tag        = BS_NIB_TAG_FAULT;
            rec.reason     = "station_lag";
            rec.level      = (uint8_t)BS_NIB_LEVEL_WARN;
            rec.fmt_kind   = (uint8_t)BS_NIB_FMT_BI_LAG;
            rec.bucket     = BS_NIB_NO_BUCKET;
            rec.detail.tag = stn;
            rec.detail_u   = dur_u32;
            rec.aux_u64    = (uint64_t)BS_NIB_BUILTIN_STATION_LAG;
            nib_record_overflow(nib, &rec);
        } else {
            atomic_fetch_add_explicit(&nib->station_drops, 1ull, memory_order_relaxed);
        }
    }
}

BS_NIBBLE_COLD_ATTR
void bs_nibbler_add_counter(bs_nibbler_t *nib, const char *domain,
                            const char *name, uint64_t delta) {
    if (!nib || delta == 0ull || !name || name[0] == '\0') return;
    if (atomic_load_explicit(&nib->mode, memory_order_acquire) != BS_NIBBLER_CAPTURE) return;
    const char *dom = (domain && domain[0] != '\0') ? domain : "nibbler";
    bs_nib_rec_t rec;
    rec.domain     = dom;
    rec.reason     = name;
    rec.op         = nullptr;
    rec.detail.tag = nullptr;
    rec.slot       = 0u;
    rec.gen        = 0u;
    rec.detail_u   = 0u;
    rec.tag        = BS_NIB_TAG_COUNTER;
    rec.level      = (uint8_t)BS_NIB_LEVEL_INFO;
    rec.fmt_kind   = (uint8_t)BS_NIB_FMT_U32;
    rec.bucket     = BS_NIB_NO_BUCKET;
    rec.aux_u64    = delta;
    if (!nib_ring_push(nib, &rec, 0)) {
        atomic_fetch_add_explicit(&nib->counter_drops, 1ull, memory_order_relaxed);
    }
}

int bs_nibbler_wants_frame_sample(const bs_nibbler_t *nib, uint64_t frame_n) {
    if (!nib || frame_n == 0ull) return 0;
    if (atomic_load_explicit(&nib->mode, memory_order_acquire) != BS_NIBBLER_CAPTURE) return 0;
    uint64_t last = atomic_load_explicit(&nib->last_frame_pushed, memory_order_relaxed);
    return (last == 0ull || (frame_n > last && (frame_n - last) >= (uint64_t)BS_NIB_WATCHDOG_FRAMES)) ? 1 : 0;
}

BS_NIBBLE_COLD_ATTR
void bs_nibbler_emit_frame(bs_nibbler_t *nib, const char *domain,
                           const bs_nibbler_frame_sample_t *sample) {
    if (!nib || !sample || sample->frame_n == 0ull) return;
    if (atomic_load_explicit(&nib->mode, memory_order_acquire) != BS_NIBBLER_CAPTURE) return;
    uint64_t last = atomic_load_explicit(&nib->last_frame_pushed, memory_order_relaxed);
    if (last != 0ull && sample->frame_n <= last) return;
    if (!atomic_compare_exchange_strong_explicit(&nib->last_frame_pushed, &last, sample->frame_n,
                                                 memory_order_acq_rel, memory_order_relaxed)) {
        return;
    }
    uint64_t fseq = atomic_fetch_add_explicit(&nib->frame_wseq, 1ull, memory_order_acq_rel);
    bs_nib_frame_slot_t *fs = &nib->frame_ring[fseq & BS_NIB_FRAME_RING_MASK];
    /* 2-phase seqlock: odd=(fseq<<1)|1 prevents copy hoisting; even=(fseq+1)<<1 publishes. */
    (void)atomic_exchange_explicit(&fs->ready_seq, (fseq << 1) | 1ull, memory_order_acq_rel);
    (void)bs_mem_copy(nullptr, &fs->data, sizeof(fs->data), sample, sizeof(*sample));
    atomic_store_explicit(&fs->ready_seq, (fseq + 1ull) << 1, memory_order_release);

    bs_nib_rec_t rec;
    (void)bs_mem_zero(nullptr, &rec, sizeof(rec));
    rec.domain  = (domain && domain[0] != '\0') ? domain : "nibbler";
    rec.op      = "frame";
    rec.slot    = (uint32_t)sample->frame_n;
    rec.tag     = BS_NIB_TAG_FRAME;
    rec.aux_u64 = fseq;
    if (!nib_ring_push(nib, &rec, 1)) {
        atomic_store_explicit(&nib->pending_frame_dom, rec.domain, memory_order_release);
        atomic_store_explicit(&nib->pending_frame_seq, fseq + 1ull, memory_order_release);
        nib_signal_wake(nib);
    }
}

BS_NIBBLE_COLD_ATTR
void bs_nibbler_emit_teardown_leak(bs_nibbler_t *nib, const char *domain, uint32_t metric_id,
                                   uint32_t live_count, uint32_t first_slot, uint32_t last_slot) {
    if (!nib || live_count == 0u || metric_id >= BS_NIBBLER_LEAK_METRICS) return;
    if (atomic_load_explicit(&nib->mode, memory_order_acquire) != BS_NIBBLER_CAPTURE) return;
    bs_nib_rec_t rec;
    (void)bs_mem_zero(nullptr, &rec, sizeof(rec));
    rec.domain   = (domain && domain[0] != '\0') ? domain : "nibbler";
    rec.op       = "teardown";
    rec.slot     = first_slot;
    rec.gen      = last_slot;
    rec.detail_u = live_count;
    rec.tag      = BS_NIB_TAG_TEARDOWN;
    rec.aux_u64  = (uint64_t)metric_id;
    if (!nib_ring_push(nib, &rec, 1)) {
        atomic_store_explicit(&nib->td_ovf_dom[metric_id], rec.domain, memory_order_release);
        atomic_store_explicit(&nib->td_ovf_first[metric_id], first_slot, memory_order_release);
        atomic_store_explicit(&nib->td_ovf_last[metric_id], last_slot, memory_order_release);
        atomic_store_explicit(&nib->td_ovf_live[metric_id], live_count, memory_order_release);
        (void)atomic_fetch_or_explicit(&nib->td_ovf_mask, 1u << metric_id, memory_order_release);
        nib_signal_wake(nib);
    }
}

BS_NIBBLE_COLD_ATTR
void bs_nibbler_emit_recreate(bs_nibbler_t *nib, const char *domain, uint32_t code, const char *op,
                              uint32_t slot, uint32_t gen, uint32_t width, uint32_t height) {
    if (!nib || code < BS_NIB_BUILTIN_RECREATE_LOST || code > BS_NIB_BUILTIN_RECREATE_TRANSIENT) return;
    if (atomic_load_explicit(&nib->mode, memory_order_acquire) != BS_NIBBLER_CAPTURE) return;
    static const struct { const char *reason; uint8_t level; } kRecrOvf[4] = {
        { "recreate_contents_lost",   (uint8_t)BS_NIB_LEVEL_WARN },
        { "recreate_contents_copied", (uint8_t)BS_NIB_LEVEL_INFO },
        { "recreate_after_evict",     (uint8_t)BS_NIB_LEVEL_WARN },
        { "recreate_from_transient",  (uint8_t)BS_NIB_LEVEL_INFO },
    };
    uint32_t sw = (width > 0xFFFFu) ? 0xFFFFu : width;
    uint32_t sh = (height > 0xFFFFu) ? 0xFFFFu : height;
    bs_nib_rec_t rec;
    (void)bs_mem_zero(nullptr, &rec, sizeof(rec));
    rec.domain   = (domain && domain[0] != '\0') ? domain : "nibbler";
    rec.op       = op ? op : "recreate";
    rec.slot     = slot;
    rec.gen      = gen;
    rec.detail_u = (sw << 16) | sh;
    rec.tag      = BS_NIB_TAG_RECREATE;
    rec.aux_u64  = (uint64_t)code;
    if (!nib_ring_push(nib, &rec, 1)) {
        uint32_t k = code - BS_NIB_BUILTIN_RECREATE_LOST;
        rec.reason     = kRecrOvf[k].reason;
        rec.level      = kRecrOvf[k].level;
        rec.fmt_kind   = (uint8_t)BS_NIB_FMT_U16_PAIR;
        rec.bucket     = BS_NIB_NO_BUCKET;
        rec.detail.tag = "dims";
        nib_record_overflow(nib, &rec);
    }
}

BS_NIBBLE_COLD_ATTR
void bs_nibbler_request_summary(bs_nibbler_t *nib, uint32_t reason_code) {
    if (!nib || atomic_load_explicit(&nib->thread_started, memory_order_acquire) == 0u) return;
    bs_nib_rec_t rec;
    (void)bs_mem_zero(nullptr, &rec, sizeof(rec));
    rec.tag      = BS_NIB_TAG_CONTROL;
    rec.detail_u = BS_NIB_CTRL_SUMMARY;
    rec.aux_u64  = (uint64_t)reason_code;
    rec.op       = "summary";
    if (!nib_ring_push(nib, &rec, 1)) {
        atomic_store_explicit(&nib->pending_summary_reason, reason_code, memory_order_release);
        (void)atomic_fetch_or_explicit(&nib->ctrl_pending_mask, BS_NIB_CTRL_PEND_SUMMARY, memory_order_release);
        nib_signal_wake(nib);
    }
}

void bs_nibbler_get_stats(const bs_nibbler_t *nib, const char *domain,
                          bs_nibbler_stats_t *out_stats) {
    if (!out_stats) return;
    (void)bs_mem_zero(nullptr, out_stats, sizeof(*out_stats));
    if (!nib) return;
    uint32_t n = atomic_load_explicit(&nib->dom_count, memory_order_acquire);
    for (uint32_t i = 0u; i < n; i++) {
        const bs_nib_dom_stats_t *ds = &nib->dom_stats[i];
        if (domain && domain[0] != '\0' && !nib_str_eq(ds->name, domain)) continue;
        uint64_t re = atomic_load_explicit(&ds->ring_emitted, memory_order_acquire);
        uint64_t oe = atomic_load_explicit(&ds->overflow_total, memory_order_acquire);
        out_stats->total_emitted  += re + oe;
        out_stats->ring_overflows += oe;
        out_stats->station_lags   += atomic_load_explicit(&ds->station_lags, memory_order_acquire);
        out_stats->leak_alerts    += atomic_load_explicit(&ds->leak_alerts, memory_order_acquire);
        out_stats->thrash_alerts  += atomic_load_explicit(&ds->thrash_alerts, memory_order_acquire);
        for (uint32_t b = 0u; b < BS_NIBBLER_MAX_BUCKETS; b++) {
            out_stats->bucket_counts[b] += atomic_load_explicit(&ds->bucket_counts[b], memory_order_acquire);
        }
    }
    out_stats->total_drained     = atomic_load_explicit(&nib->total_drained, memory_order_acquire);
    out_stats->log_lines_emitted = atomic_load_explicit(&nib->log_lines_emitted, memory_order_acquire);
    out_stats->station_drops     = atomic_load_explicit(&nib->station_drops, memory_order_acquire);
    out_stats->counter_drops     = atomic_load_explicit(&nib->counter_drops, memory_order_acquire);
}

void bs_nibbler_get_station_stats(const bs_nibbler_t *nib, const char *domain,
                                  const char *station, bs_nibbler_station_stats_t *out_stats) {
    if (!out_stats) return;
    (void)bs_mem_zero(nullptr, out_stats, sizeof(*out_stats));
    if (!nib || !nib->stations || !station || station[0] == '\0') return;
    uint32_t sc = atomic_load_explicit(&nib->station_count, memory_order_acquire);
    for (uint32_t i = 0u; i < sc; i++) {
        const bs_nib_station_ent_t *s = &nib->stations[i];
        if (domain && domain[0] != '\0' && !nib_str_eq(s->domain, domain)) continue;
        if (!nib_str_eq(s->name, station)) continue;
        out_stats->samples  = atomic_load_explicit(&s->tot_samples, memory_order_acquire);
        out_stats->sum_us   = atomic_load_explicit(&s->tot_sum_us, memory_order_acquire);
        out_stats->max_us   = atomic_load_explicit(&s->tot_max_us, memory_order_acquire);
        out_stats->lag_hits = atomic_load_explicit(&s->tot_lags, memory_order_acquire);
        uint64_t hist[BS_NIB_HIST_BUCKETS];
        for (uint32_t b = 0u; b < BS_NIB_HIST_BUCKETS; b++) {
            hist[b] = atomic_load_explicit(&s->tot_hist[b], memory_order_acquire);
        }
        out_stats->p50_us = bs_nib_hist_percentile_us(hist, out_stats->samples, out_stats->max_us, 50u);
        out_stats->p95_us = bs_nib_hist_percentile_us(hist, out_stats->samples, out_stats->max_us, 95u);
        out_stats->p99_us = bs_nib_hist_percentile_us(hist, out_stats->samples, out_stats->max_us, 99u);
        return;
    }
}

void bs_nibbler_get_counter_stats(const bs_nibbler_t *nib, const char *domain,
                                  const char *name, bs_nibbler_counter_stats_t *out_stats) {
    if (!out_stats) return;
    (void)bs_mem_zero(nullptr, out_stats, sizeof(*out_stats));
    if (!nib || !nib->counters || !name || name[0] == '\0') return;
    uint32_t cc = atomic_load_explicit(&nib->counter_count, memory_order_acquire);
    for (uint32_t i = 0u; i < cc; i++) {
        const bs_nib_counter_ent_t *c = &nib->counters[i];
        if (domain && domain[0] != '\0' && !nib_str_eq(c->domain, domain)) continue;
        if (!nib_str_eq(c->name, name)) continue;
        out_stats->total     = atomic_load_explicit(&c->tot_val, memory_order_acquire);
        out_stats->updates   = atomic_load_explicit(&c->tot_updates, memory_order_acquire);
        out_stats->max_delta = atomic_load_explicit(&c->tot_max_delta, memory_order_acquire);
        return;
    }
}

void bs_nibbler_publish_hud_snapshot(bs_nibbler_t *nib, const bs_hud_snapshot_t *snap) {
    if (!nib || !snap) return;
    bs_lock_lock(&nib->hud_lock);
    uint32_t seq = atomic_load_explicit(&nib->hud_seq, memory_order_relaxed);
    uint32_t odd = (seq == 0u) ? 1u : (seq + 1u);
    if ((odd & 1u) == 0u) odd++;
    atomic_store_explicit(&nib->hud_seq, odd, memory_order_release);
    atomic_thread_fence(memory_order_seq_cst);
    (void)bs_mem_copy(nullptr, &nib->hud_snap, sizeof(nib->hud_snap), snap, sizeof(*snap));
    uint32_t even = odd + 1u;
    if (even == 0u) even = 2u;
    atomic_store_explicit(&nib->hud_seq, even, memory_order_release);
    bs_lock_unlock(&nib->hud_lock);
}

int bs_nibbler_read_hud_snapshot(const bs_nibbler_t *nib, bs_hud_snapshot_t *out_snap) {
    if (!out_snap) return 0;
    (void)bs_mem_zero(nullptr, out_snap, sizeof(*out_snap));
    if (!nib) return 0;
    for (uint32_t attempt = 0u; attempt < 64u; attempt++) {
        uint32_t s1 = atomic_load_explicit(&nib->hud_seq, memory_order_acquire);
        if (s1 == 0u) return 0;
        if ((s1 & 1u) != 0u) {
            bs_os_thread_yield();
            continue;
        }
        (void)bs_mem_copy(nullptr, out_snap, sizeof(*out_snap),
                          &nib->hud_snap, sizeof(nib->hud_snap));
        atomic_thread_fence(memory_order_acquire);
        uint32_t s2 = atomic_load_explicit(&nib->hud_seq, memory_order_acquire);
        if (s1 == s2) return 1;
    }
    (void)bs_mem_zero(nullptr, out_snap, sizeof(*out_snap));
    return 0;
}

/* Standard-ABI adapters for BS_NIBBLE_COLD_ATTR (preserve_most) tap functions */
static void nib_vt_fault(bs_nibbler_t *nib, const char *domain, bs_nibbler_level_t level,
                         const char *reason, const char *op, uint32_t slot, uint32_t gen,
                         uint32_t fmt_kind, const char *detail_tag, uint32_t detail_u) {
    bs_nibbler_fault(nib, domain, level, reason, op, slot, gen, fmt_kind, detail_tag, detail_u);
}

static void nib_vt_fault_ex(bs_nibbler_t *nib, const char *domain, bs_nibbler_level_t level,
                            uint8_t bucket, uint32_t code, const char *reason, const char *op,
                            uint32_t slot, uint32_t gen, uint32_t fmt_kind,
                            const char *detail_tag, uint32_t detail_u) {
    bs_nibbler_fault_ex(nib, domain, level, bucket, code, reason, op, slot, gen,
                        fmt_kind, detail_tag, detail_u);
}

static void nib_vt_fault_custom(bs_nibbler_t *nib, const char *domain, bs_nibbler_level_t level,
                                uint8_t bucket, uint32_t code, const char *reason, const char *op,
                                uint32_t slot, uint32_t gen, bs_nibbler_detail_fmt_cb_t fmt_fn,
                                uint32_t detail_u) {
    bs_nibbler_fault_custom(nib, domain, level, bucket, code, reason, op, slot, gen,
                            fmt_fn, detail_u);
}

static void nib_vt_station_end(bs_nibbler_t *nib, const char *domain, const char *station,
                               uint32_t default_thresh_us, uint64_t t0_ns,
                               uint32_t slot, uint32_t gen, const char *op) {
    bs_nibbler_station_end(nib, domain, station, default_thresh_us, t0_ns, slot, gen, op);
}

static void nib_vt_emit_station(bs_nibbler_t *nib, const char *domain, const char *station,
                                uint32_t default_thresh_us, uint64_t dur_us,
                                uint32_t slot, uint32_t gen, const char *op) {
    bs_nibbler_emit_station(nib, domain, station, default_thresh_us, dur_us, slot, gen, op);
}

static void nib_vt_emit_frame(bs_nibbler_t *nib, const char *domain,
                              const bs_nibbler_frame_sample_t *sample) {
    bs_nibbler_emit_frame(nib, domain, sample);
}

static void nib_vt_emit_teardown_leak(bs_nibbler_t *nib, const char *domain, uint32_t metric_id,
                                      uint32_t live_count, uint32_t first_slot, uint32_t last_slot) {
    bs_nibbler_emit_teardown_leak(nib, domain, metric_id, live_count, first_slot, last_slot);
}

static void nib_vt_emit_recreate(bs_nibbler_t *nib, const char *domain, uint32_t code, const char *op,
                                 uint32_t slot, uint32_t gen, uint32_t width, uint32_t height) {
    bs_nibbler_emit_recreate(nib, domain, code, op, slot, gen, width, height);
}

static void nib_vt_request_summary(bs_nibbler_t *nib, uint32_t reason_code) {
    bs_nibbler_request_summary(nib, reason_code);
}

static void nib_vt_add_counter(bs_nibbler_t *nib, const char *domain,
                               const char *name, uint64_t delta) {
    bs_nibbler_add_counter(nib, domain, name, delta);
}

static const bs_nibbler_tap_contract_v1_t kNibTapContractV1 = {
    .abi_version          = BS_NIBBLER_TAP_CONTRACT_ABI_V1,
    .struct_size          = (uint32_t)sizeof(bs_nibbler_tap_contract_v1_t),
    .get_mode             = bs_nibbler_get_mode,
    .station_begin        = bs_nibbler_station_begin,
    .fault                = nib_vt_fault,
    .fault_ex             = nib_vt_fault_ex,
    .fault_custom         = nib_vt_fault_custom,
    .station_end          = nib_vt_station_end,
    .emit_station         = nib_vt_emit_station,
    .wants_frame_sample   = bs_nibbler_wants_frame_sample,
    .emit_frame           = nib_vt_emit_frame,
    .emit_teardown_leak   = nib_vt_emit_teardown_leak,
    .emit_recreate        = nib_vt_emit_recreate,
    .request_summary      = nib_vt_request_summary,
    .flush                = bs_nibbler_flush,
    .publish_hud_snapshot = bs_nibbler_publish_hud_snapshot,
    .read_hud_snapshot    = bs_nibbler_read_hud_snapshot,
    .add_counter          = nib_vt_add_counter,
};

const bs_nibbler_tap_contract_v1_t *bs_nibbler_get_tap_contract_v1(void) {
    return &kNibTapContractV1;
}
