/*
 * Blacksmith/nibbler/src/bs_nibbler_internal.h
 * Private internal definitions for the BS_NIBBLER Engine.
 *
 * Strict acyclic internal DAG:
 *   Layer 0: bs_nibbler_match.c   (pure bit-pack matchers)
 *   Layer 0: bs_nibbler_archive.c (PKZIP 2.0 crash-safe `.nibble` writer/reader)
 *   Layer 1: bs_nibbler_emit.c    (E-core session `.nibble` owner, domain stats intern, BS_NIB_FMT_*)
 *   Layer 1: bs_nibbler_analyze.c (E-core dynamic fault/station tables, histograms, watchdogs, dedup)
 *   Layer 2: bs_nibbler_ring.c    (lifecycle, mode control, lock-free MPSC ring, 128-slot overflow)
 */
#ifndef BS_NIBBLER_INTERNAL_H
#define BS_NIBBLER_INTERNAL_H

#include "bs_nibbler_contract.h"
#include "bs_bellows_futex.h"
#include "bs_bellows_hash.h"
#include "bs_bellows_lock.h"
#include "bs_bellows_os.h"

#include <stdatomic.h>

#define BS_NIB_PATH_CAP         1024u

#define BS_NIB_RING_CAP         4096u
#define BS_NIB_RING_MASK        (BS_NIB_RING_CAP - 1u)
#define BS_NIB_FRAME_RING_CAP   16u
#define BS_NIB_FRAME_RING_MASK  (BS_NIB_FRAME_RING_CAP - 1u)
#define BS_NIB_OVF_CAP          128u
#define BS_NIB_OVF_MASK         (BS_NIB_OVF_CAP - 1u)
#define BS_NIB_MAX_DOMAINS      32u
#define BS_NIB_MAX_FAULTS       512u
#define BS_NIB_MAX_STATIONS     64u
#define BS_NIB_MAX_COUNTERS     128u
#define BS_NIB_HIST_BUCKETS     64u
#define BS_NIB_SEEN_CAP         16u
#define BS_NIB_SEEN_OPS_CAP        4u
#define BS_NIB_RPOS_BATCH          64u
#define BS_NIB_STATION_WAKE_BATCH  128u
#define BS_NIB_WATCHDOG_FRAMES     60u
#define BS_NIB_LEAK_STREAK      5u
#define BS_NIB_NO_BUCKET        0xFFu

/* Unified MPSC ring record tag (dispatched via static const table in bs_nibbler_analyze.c). */
enum bs_nib_rec_tag {
    BS_NIB_TAG_NONE     = 0u,
    BS_NIB_TAG_FAULT    = 1u,
    BS_NIB_TAG_STATION  = 2u,
    BS_NIB_TAG_FRAME    = 3u,
    BS_NIB_TAG_TEARDOWN = 4u,
    BS_NIB_TAG_CONTROL  = 5u,
    BS_NIB_TAG_RECREATE = 6u,
    BS_NIB_TAG_COUNTER  = 7u,
    BS_NIB_TAG_COUNT    = 8u
};

enum bs_nib_ctrl_op {
    BS_NIB_CTRL_SESSION_START = 1u,
    BS_NIB_CTRL_SUMMARY       = 2u
};

#define BS_NIB_CTRL_PEND_START   (1u << 0)
#define BS_NIB_CTRL_PEND_SUMMARY (1u << 1)

/* Internal extension of enum bs_nibbler_fmt_kind for built-in Nibbler watchdog/lag formatters. */
enum bs_nib_fmt_internal {
    BS_NIB_FMT_BI_LAG      = BS_NIB_FMT_COUNT + 0u,
    BS_NIB_FMT_BI_LEAK     = BS_NIB_FMT_COUNT + 1u,
    BS_NIB_FMT_BI_RETIRE   = BS_NIB_FMT_COUNT + 2u,
    BS_NIB_FMT_BI_THRASH   = BS_NIB_FMT_COUNT + 3u,
    BS_NIB_FMT_BI_TEARDOWN = BS_NIB_FMT_COUNT + 4u,
    BS_NIB_FMT_INT_COUNT   = BS_NIB_FMT_COUNT + 5u
};

/* Type-safe C23 union avoiding function-pointer <-> object-pointer casts. */
typedef union bs_nib_detail_src {
    const char                *tag;
    bs_nibbler_detail_fmt_cb_t fn;
} bs_nib_detail_src_t;

/* Fixed 64-byte unified binary record inside the lock-free MPSC ring. */
typedef struct bs_nib_rec {
    _Alignas(64) _Atomic uint64_t ready_seq; /* 8B: 0 initially; producer stores ticket+1 */
    const char                   *domain;    /* 8B: .rodata domain tag */
    const char                   *reason;    /* 8B: .rodata fault reason OR station name */
    const char                   *op;        /* 8B: .rodata __func__ or API symbol */
    bs_nib_detail_src_t           detail;    /* 8B: .rodata detail tag OR custom fmt fn */
    uint32_t                      slot;      /* 4B */
    uint32_t                      gen;       /* 4B */
    uint32_t                      detail_u;  /* 4B */
    uint8_t                       tag;       /* 1B: enum bs_nib_rec_tag */
    uint8_t                       level;     /* 1B: bs_nibbler_level_t */
    uint8_t                       fmt_kind;  /* 1B: enum bs_nibbler_fmt_kind / internal */
    uint8_t                       bucket;    /* 1B: 0..11 or BS_NIB_NO_BUCKET */
    uint64_t                      aux_u64;   /* 8B: code / (thresh<<32|dur) / fseq / metric / ctrl */
} bs_nib_rec_t;
_Static_assert(sizeof(bs_nib_rec_t) == 64u, "bs_nib_rec_t must fit in 1 cache line (64B)");

/* Lock-free per-domain atomic counters (interned lazily, read lock-free). */
typedef struct bs_nib_dom_stats {
    _Alignas(64) const char *name;
    _Atomic uint64_t         ring_emitted;
    _Atomic uint64_t         overflow_total;
    _Atomic uint64_t         station_lags;
    _Atomic uint64_t         leak_alerts;
    _Atomic uint64_t         thrash_alerts;
    _Atomic uint64_t         bucket_counts[BS_NIBBLER_MAX_BUCKETS];
} bs_nib_dom_stats_t;

/* 128-slot lock-free atomic overflow coalescing table (100% lossless under 1M+ 4T storms). */
typedef struct bs_nib_ovf_slot {
    _Alignas(64) _Atomic uint32_t state;            /* 0=empty, 1=claiming, 2=ready */
    uint8_t                       level;
    uint8_t                       fmt_kind;
    uint8_t                       bucket;
    uint8_t                       _pad;
    uint32_t                      code;
    const char                   *domain;
    const char                   *reason;
    bs_nib_detail_src_t           detail;
    _Atomic uint64_t              overflow_total;
    uint64_t                      overflow_drained; /* E-core-only */
    _Atomic uint32_t              sample_state;     /* 0=empty, 1=writing, 2=ready */
    uint32_t                      sample_slot;
    uint32_t                      sample_gen;
    uint32_t                      sample_detail;
    const char                   *sample_op;
} bs_nib_ovf_slot_t;

typedef struct bs_nib_seen_key {
    uint32_t    slot;
    uint32_t    gen;
    uint32_t    detail;
    const char *tag;
} bs_nib_seen_key_t;

/* E-core-only dynamically interned per-(domain, reason) fault entry. */
typedef struct bs_nib_fault_ent {
    const char         *domain;
    const char         *reason;
    bs_nibbler_level_t  level;
    uint8_t             is_builtin_lag;
    uint8_t             last_fmt_kind;
    uint8_t             has_sample;
    uint8_t             seen_op_more;
    uint32_t            last_code;
    uint32_t            last_slot;
    uint32_t            last_gen;
    uint32_t            last_detail;
    bs_nib_detail_src_t last_detail_src;
    const char         *last_op;
    uint64_t            total_seen;
    uint64_t            session_seen;
    uint64_t            win_seen;
    uint64_t            last_logged_total;
    uint64_t            next_milestone;
    uint32_t            seen_count;
    uint32_t            seen_op_count;
    const char         *seen_ops[BS_NIB_SEEN_OPS_CAP];
    bs_nib_seen_key_t   seen_keys[BS_NIB_SEEN_CAP];
} bs_nib_fault_ent_t;

/* Dynamically interned per-(domain, station) histogram (E-core writes atomics; lock-free reads). */
typedef struct bs_nib_station_ent {
    const char      *domain;
    const char      *name;
    uint32_t         default_thresh_us;
    uint32_t         _pad;
    _Atomic uint64_t tot_samples;
    _Atomic uint64_t tot_sum_us;
    _Atomic uint64_t tot_max_us;
    _Atomic uint64_t tot_lags;
    uint64_t         sess_samples;
    uint64_t         sess_sum_us;
    uint64_t         sess_max_us;
    uint64_t         sess_lags;
    uint64_t         win_samples;
    uint64_t         win_sum_us;
    uint64_t         win_max_us;
    uint64_t         win_lags;
    const char      *sess_peak_op;
    const char      *win_peak_op;
    _Atomic uint64_t tot_hist[BS_NIB_HIST_BUCKETS];
    uint64_t         sess_hist[BS_NIB_HIST_BUCKETS];
} bs_nib_station_ent_t;

/* Dynamically interned per-(domain, counter) accumulator (E-core writes atomics; lock-free reads). */
typedef struct bs_nib_counter_ent {
    const char      *domain;
    const char      *name;
    _Atomic uint64_t tot_val;
    _Atomic uint64_t tot_updates;
    _Atomic uint64_t tot_max_delta;
    uint64_t         sess_val;
    uint64_t         sess_updates;
    uint64_t         sess_max_delta;
    uint64_t         win_val;
    uint64_t         win_updates;
} bs_nib_counter_ent_t;

typedef struct bs_nib_frame_slot {
    _Atomic uint64_t          ready_seq;
    bs_nibbler_frame_sample_t data;
} bs_nib_frame_slot_t;

/* E-core-only watchdog & session analytics state (ZERO locks needed — single consumer thread). */
typedef struct bs_nib_watchdog {
    uint64_t session_start_ns;
    uint64_t last_heartbeat_ns;
    uint64_t last_leak_check_ns;
    uint64_t last_sample_frame;
    uint64_t last_sample_ns;
    uint64_t last_cpu_us;
    uint64_t start_frame_n;
    uint64_t start_passes_opened;
    uint64_t start_passes_coalesced;
    uint64_t start_draws_encoded;
    uint64_t start_standin_fallbacks;
    uint64_t last_passes_opened;
    uint64_t last_passes_coalesced;
    uint64_t last_draws_encoded;
    uint64_t last_standin_fallbacks;
    uint64_t last_assets_installed;
    float    last_fps_avg;
    float    last_fps_1pct_low;
    float    last_fps_min;
    float    peak_frame_ms;
    float    peak_gpu_ms;
    uint32_t last_render_w;
    uint32_t last_render_h;
    uint32_t peak_metrics[BS_NIBBLER_LEAK_METRICS];
    uint32_t prev_metrics[BS_NIBBLER_LEAK_METRICS];
    uint8_t  grow_streak[BS_NIBBLER_LEAK_METRICS];
    uint8_t  retire_stall_streak;
    uint8_t  has_baseline;
    uint8_t  header_written;
    uint8_t  teardown_any;
    uint32_t td_live[BS_NIBBLER_LEAK_METRICS];
    uint32_t td_first[BS_NIBBLER_LEAK_METRICS];
    uint32_t td_last[BS_NIBBLER_LEAK_METRICS];
} bs_nib_watchdog_t;

struct bs_nibbler {
    bs_mem_t              *mem;
    bs_lock_t              ctl_lock; /* Protects cold domain-name interning & lazy thread start ONLY */
    _Atomic uint32_t       mode;     /* enum bs_nibbler_mode */
    uint32_t               lag_thresh_override_ms;
    uint64_t               heartbeat_interval_ns;
    uint64_t               leak_window_min_ns;
    uint32_t               allow_auto_log;
    uint32_t               disable_log;
    bs_nibbler_event_cb_t  cb;
    void                  *cb_ctx;
    char                   capture_dir[BS_NIB_PATH_CAP];
    char                   data_dir[BS_NIB_PATH_CAP];
    char                   logs_dir[BS_NIB_PATH_CAP];
    char                   home_dir[BS_NIB_PATH_CAP];
    char                   gpu_label[96];

    /* Session `.nibble` archive state (E-core owns open/close; archive_lock synchronizes writes/ingests) */
    bs_lock_t              archive_lock;
    bs_nibbler_archive_t  *session_ar;
    char                   session_ar_path[BS_NIB_PATH_CAP];
    uint8_t               *log_buf;
    size_t                 log_len;
    size_t                 log_cap;
    uint8_t                log_dirty;

    /* Lock-free wait/wake & MPSC binary ring */
    bs_waitword_t                 ww;
    bs_waitword_t                 flush_ww;
    _Alignas(64) _Atomic uint64_t ring_wpos;
    _Alignas(64) _Atomic uint64_t ring_rpos;
    _Alignas(64) _Atomic uint64_t frame_wseq;
    _Alignas(64) _Atomic uint64_t last_frame_pushed;
    _Alignas(64) _Atomic uint64_t wake_flag;
    _Alignas(64) _Atomic uint64_t flush_req_seq;
    _Atomic uint64_t              flush_done_seq;
    _Atomic uint32_t              stop;
    _Atomic uint64_t              total_drained;
    _Atomic uint64_t              log_lines_emitted;
    _Atomic uint64_t              station_drops;
    _Atomic uint64_t              counter_drops;
    _Alignas(64) _Atomic uint64_t pending_ovf_lo;
    _Atomic uint64_t              pending_ovf_hi;
    _Atomic uint32_t              ctrl_pending_mask;
    _Atomic uint32_t              pending_summary_reason;
    _Atomic uint64_t              pending_frame_seq;
    _Atomic(const char *)         pending_frame_dom;
    _Atomic uint32_t              td_ovf_mask;
    _Atomic uint32_t              td_ovf_live[BS_NIBBLER_LEAK_METRICS];
    _Atomic uint32_t              td_ovf_first[BS_NIBBLER_LEAK_METRICS];
    _Atomic uint32_t              td_ovf_last[BS_NIBBLER_LEAK_METRICS];
    _Atomic(const char *)         td_ovf_dom[BS_NIBBLER_LEAK_METRICS];
    uint64_t                      ring_rpos_local; /* E-core consumer-only */

    /* Dynamic lock-free domain stats, overflow table, and E-core fault/station/counter tables */
    _Atomic uint32_t              dom_count;
    _Atomic uint32_t              station_count;
    _Atomic uint32_t              counter_count;
    uint32_t                      fault_count;     /* E-core-only */
    bs_nib_dom_stats_t            dom_stats[BS_NIB_MAX_DOMAINS];
    bs_nib_ovf_slot_t            *ovf_table;       /* BS_NIB_OVF_CAP entries */
    bs_nib_fault_ent_t           *faults;          /* BS_NIB_MAX_FAULTS entries */
    bs_nib_station_ent_t         *stations;        /* BS_NIB_MAX_STATIONS entries */
    bs_nib_counter_ent_t         *counters;        /* BS_NIB_MAX_COUNTERS entries */

    /* Seqlock-protected HUD snapshot (write-only publish; lock-free pull by core_display) */
    bs_lock_t                     hud_lock;
    _Alignas(64) _Atomic uint32_t hud_seq; /* 0=unpublished, odd=writer active, even=quiescent */
    bs_hud_snapshot_t             hud_snap;

    bs_nib_watchdog_t             wd;
    bs_nib_frame_slot_t           frame_ring[BS_NIB_FRAME_RING_CAP];
    _Alignas(64) bs_nib_rec_t     ring[BS_NIB_RING_CAP];

    bs_os_thread_t               *thread;
    _Atomic uint32_t              thread_started;
};

/* Layer 0: bs_nibbler_archive.c (crash-safe PKZIP 2.0 `.nibble` archive writer/reader) */
bs_nibbler_archive_t *bs_nib_archive_open_locked(bs_mem_t *mem, const char *path, int *out_busy);
void bs_nib_archive_drop_tail(bs_nibbler_archive_t *ar, const char *entry_name);

/* Layer 1: bs_nibbler_emit.c (domain stats interning, histograms, E-core log I/O & formatters) */
uint32_t            bs_nib_hist_bucket(uint64_t val_us);
uint64_t            bs_nib_hist_percentile_us(const uint64_t *buckets, uint64_t total,
                                              uint64_t max_us, uint32_t pct);
const char         *bs_nib_metric_name(uint32_t metric_id);
bs_nib_dom_stats_t *bs_nib_intern_dom_stats(bs_nibbler_t *nib, const char *domain);
void                bs_nib_emit_open_log(bs_nibbler_t *nib);
void                bs_nib_emit_close_log(bs_nibbler_t *nib);
void                bs_nib_emit_flush_log(bs_nibbler_t *nib, int force);
void                bs_nib_emit_fault_line(bs_nibbler_t *nib, const bs_nib_fault_ent_t *fe,
                                           uint64_t delta, int is_distinct);
void                bs_nib_emit_header(bs_nibbler_t *nib);
void                bs_nib_emit_heartbeat(bs_nibbler_t *nib, const bs_nibbler_frame_sample_t *s,
                                          uint64_t now_ns, uint64_t rss_bytes, uint32_t cpu_pct);
void                bs_nib_emit_summary(bs_nibbler_t *nib, uint32_t reason_code);

/* Layer 1: bs_nibbler_analyze.c (E-core record dispatch, dynamic tables, histograms & watchdogs) */
void bs_nib_analyze_record(bs_nibbler_t *nib, const bs_nib_rec_t *rec);
void bs_nib_analyze_drain_overflows(bs_nibbler_t *nib, int drain_all);
void bs_nib_analyze_flush_suppressed(bs_nibbler_t *nib);

#endif /* BS_NIBBLER_INTERNAL_H */
