/*
 * Blacksmith/nibbler/contract/bs_nibbler.h
 * Single-Source-of-Truth Pure-C23 BS_NIBBLER Observability & Contract Engine.
 *
 * Layer 0.5 Foundation Engine:
 *   - ZERO higher-layer domain names, graphics-API, OS-UI, runtime, or getenv() dependencies
 *   - ZERO registration ceremony, ZERO boilerplate tables/wrappers in callers
 *   - ZERO mutable globals (Gate A6); ZERO static inline functions (Gate A7)
 *   - 100% bs_bellows_mem_ops.h memory ownership (Gate A21); 0 polling/pthread_mutex/cond (Gate A11)
 *
 * Architecture:
 *   - Hot/render/present/hotkey threads NEVER touch FILE *, fwrite, fflush, snprintf,
 *     getcwd, mkdir, or Mach task_info. They only push fixed 64B binary records into
 *     one lock-free MPSC ring with edge-triggered bs_waitword_t wakeup.
 *   - ONE E-core (QOS_CLASS_UTILITY) thread exclusively owns FILE *log_fp, dynamic
 *     (domain, reason) & (domain, station) tables, built-in BS_NIB_FMT_* detail codecs,
 *     12-metric leak/retire/thrash/CPU watchdogs, Mach process sampling, periodic
 *     [HEALTH] snapshots, and session summaries.
 */
#ifndef BS_NIBBLER_H
#define BS_NIBBLER_H

#include "bs_abi_hud_snapshot.h"
#include "bs_bellows_mem_ops.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_NIBBLE128_MAX_SLOTS            32u
#define BS_NIBBLER_MAX_BUCKETS            12u
#define BS_NIBBLER_LEAK_METRICS           12u
#define BS_NIBBLER_LEAK_WINDOW_DEFAULT_MS 1000u
#define BS_NIBBLER_LEAK_WINDOW_NO_FLOOR   UINT32_MAX

/* Canonical Nibbler severity levels (owned solely by Nibbler). */
typedef enum bs_nibbler_level {
    BS_NIB_LEVEL_ERROR = 0u,
    BS_NIB_LEVEL_WARN  = 1u,
    BS_NIB_LEVEL_INFO  = 2u
} bs_nibbler_level_t;

/* Canonical leak/live metric indices (shared by frame samples and teardown audits). */
enum bs_nibbler_metric_id {
    BS_NIB_METRIC_HOST_MB   = 0u,
    BS_NIB_METRIC_GPU_MB    = 1u,
    BS_NIB_METRIC_RSS_MB    = 2u,
    BS_NIB_METRIC_TEX       = 3u,
    BS_NIB_METRIC_BUF       = 4u,
    BS_NIB_METRIC_SMP       = 5u,
    BS_NIB_METRIC_PSO       = 6u,
    BS_NIB_METRIC_LIB       = 7u,
    BS_NIB_METRIC_HEAP      = 8u,
    BS_NIB_METRIC_AS        = 9u,
    BS_NIB_METRIC_IOSURF    = 10u,
    BS_NIB_METRIC_RESIDENCY = 11u
};

/* Built-in E-core detail formatters (0 = default hex; zero formatter boilerplate in callers). */
enum bs_nibbler_fmt_kind {
    BS_NIB_FMT_HEX      = 0u, /* "<tag>=0x%x" (default tag="detail") */
    BS_NIB_FMT_U32      = 1u, /* "<tag>=%u" */
    BS_NIB_FMT_I32      = 2u, /* "<tag>=%d" */
    BS_NIB_FMT_U16_PAIR = 3u, /* "<tag>=(%u,%u)" (hi16, lo16) */
    BS_NIB_FMT_HI8_LO24 = 4u, /* "<tag>=(%u,%u)" (hi8, lo24) */
    BS_NIB_FMT_STR_U32  = 5u, /* "%s" or "%s (0x%x)" (tag is .rodata label) */
    BS_NIB_FMT_CUSTOM   = 6u, /* Caller-supplied E-core-only bs_nibbler_detail_fmt_cb_t */
    BS_NIB_FMT_COUNT    = 7u
};

/* Built-in Nibbler watchdog & lag event codes delivered in bs_nibbler_event_t::code. */
enum bs_nibbler_builtin_code {
    BS_NIB_BUILTIN_STATION_LAG     = 0x10000u,
    BS_NIB_BUILTIN_LEAK_GROWTH     = 0x10001u,
    BS_NIB_BUILTIN_RETIRE_STALL    = 0x10002u,
    BS_NIB_BUILTIN_PIPELINE_THRASH = 0x10003u,
    BS_NIB_BUILTIN_CPU_SPIKE       = 0x10004u,
    BS_NIB_BUILTIN_TEARDOWN_LEAK   = 0x10005u,
    /* Resource re-creation outcomes, passed to bs_nibbler_emit_recreate (reason/level owned by Nibbler) */
    BS_NIB_BUILTIN_RECREATE_LOST      = 0x10006u, /* WARN: new backing, prior contents dropped */
    BS_NIB_BUILTIN_RECREATE_COPIED    = 0x10007u, /* INFO: new backing, prior contents copied across */
    BS_NIB_BUILTIN_RECREATE_EVICTED   = 0x10008u, /* WARN: written resource re-backed after eviction, contents gone */
    BS_NIB_BUILTIN_RECREATE_TRANSIENT = 0x10009u  /* INFO: transient backing made persistent, nothing to keep */
};

/* Engine-wide BS_NIBBLER runtime observability mode (Ctrl+Cmd+H / Ctrl+Cmd+L). */
enum bs_nibbler_mode {
    BS_NIBBLER_OFF     = 0u, /* 0% overhead: HUD off, 0 reflection, 0 E-core logging */
    BS_NIBBLER_PROFILE = 1u, /* Low-impact Profiler HUD (FPS, Memory, FrameTime) only */
    BS_NIBBLER_CAPTURE = 2u  /* Profiler HUD + full BS_NIBBLER contracts/dwell/leak logging */
};

/* Summary reason codes carried inside control records. */
enum bs_nibbler_summary_reason {
    BS_NIB_SUMMARY_TOGGLE_OFF = 1u,
    BS_NIB_SUMMARY_TEARDOWN   = 2u,
    BS_NIB_SUMMARY_MANUAL     = 3u
};

#if defined(__clang__) && defined(__aarch64__)
#define BS_NIBBLE_COLD_ATTR __attribute__((cold, noinline, preserve_most))
#else
#define BS_NIBBLE_COLD_ATTR __attribute__((cold, noinline))
#endif

/* 32 x 4-bit nibble state + 32 x 4-bit active/required mask (128 + 128 bits = 32 bytes). */
typedef struct bs_nibble128 {
    uint64_t val[2];  /* val[0]: slots 0..15, val[1]: slots 16..31 (4 bits/slot, kind 1..15) */
    uint64_t mask[2]; /* 0xF in each active/required slot nibble, 0x0 for wildcard/inactive */
} bs_nibble128_t;

void     bs_nibble128_reset(bs_nibble128_t *n);
void     bs_nibble128_set(bs_nibble128_t *n, uint32_t slot, uint8_t kind);
uint8_t  bs_nibble128_get(const bs_nibble128_t *n, uint32_t slot);
uint32_t bs_nibble128_mismatch_mask(const bs_nibble128_t *bound, const bs_nibble128_t *req);
uint32_t bs_nibble128_unbound_mask(const bs_nibble128_t *bound, const bs_nibble128_t *req);

/* 32 x 2-bit data-type state + 32 x 2-bit active/required mask (64 + 64 bits = 16 bytes). */
typedef struct bs_nibble2b64 {
    uint64_t val;  /* 2 bits/slot across slots 0..31 (0 = wildcard/none, 1..3 = dtype) */
    uint64_t mask; /* 0x3 in each active/required slot, 0x0 for wildcard/inactive */
} bs_nibble2b64_t;

void     bs_nibble2b64_reset(bs_nibble2b64_t *n);
void     bs_nibble2b64_set(bs_nibble2b64_t *n, uint32_t slot, uint8_t kind);
uint8_t  bs_nibble2b64_get(const bs_nibble2b64_t *n, uint32_t slot);
uint32_t bs_nibble2b64_mismatch_mask(const bs_nibble2b64_t *bound, const bs_nibble2b64_t *req);

/* Opaque BS_NIBBLER Engine handle (body & bs_waitword_t strictly in .c). */
typedef struct bs_nibbler bs_nibbler_t;

typedef struct bs_nibbler_event {
    uint32_t    code;     /* Caller-supplied code (or BS_NIB_BUILTIN_*) */
    uint32_t    slot;     /* First-seen offending slot/id */
    uint32_t    gen;      /* First-seen offending gen */
    uint32_t    detail_u; /* Bit-packed diagnostic detail */
    uint64_t    count;    /* Lossless coalesced count for this batch */
    const char *domain;   /* Domain tag (e.g. "core.contract") */
    const char *op;       /* Entry-point function symbol (__func__ or API name) */
    const char *reason;   /* Machine-readable reason tag */
} bs_nibbler_event_t;

typedef void (*bs_nibbler_event_cb_t)(void *user_ctx, const bs_nibbler_event_t *ev);
typedef void (*bs_nibbler_detail_fmt_cb_t)(uint32_t code, uint32_t detail_u,
                                           char *out_buf, size_t out_cap);

typedef struct bs_nibbler_create_desc {
    bs_mem_t              *mem;                    /* Optional unified bs_mem owner (NULL=host alloc) */
    uint32_t               initial_mode;           /* BS_NIBBLER_OFF / PROFILE / CAPTURE */
    uint32_t               lag_thresh_override_ms; /* 0 = use per-station defaults */
    uint32_t               heartbeat_interval_ms;  /* 0 = default 2000 ms */
    uint32_t               allow_auto_log;         /* 1 = auto <cwd>/Blacksmith/Nibbler/Nibbler_*.nibble */
    uint32_t               disable_log;            /* 0 = stderr + .nibble archive; 1 = cb/stats only */
    uint32_t               leak_window_min_ms;     /* 0 = default 1000 ms floor; UINT32_MAX = no floor */
    const char            *capture_dir;            /* Explicit dir -> <dir>/nibbler.nibble (optional) */
    const char            *data_dir;               /* Optional <GameDir>/Blacksmith root -> <dir>/Nibbler/Nibbler_*.nibble */
    const char            *home_dir;               /* Fallback ~/Library/Logs/Blacksmith/Nibbler/ (optional) */
    const char            *gpu_label;              /* Optional GPU name label for session header */
    bs_nibbler_event_cb_t  cb;                     /* Optional E-core event observer callback */
    void                  *cb_ctx;
    const char            *logs_dir;               /* Optional Universal Config Logs/ root -> <dir>/Nibbler/ */
} bs_nibbler_create_desc_t;

typedef struct bs_nibbler_frame_sample {
    uint64_t frame_n;
    uint64_t host_live_bytes;
    uint64_t gpu_alloc_bytes;
    uint64_t passes_opened;
    uint64_t passes_coalesced;
    uint64_t draws_encoded;
    uint64_t standin_fallbacks;
    uint64_t assets_installed;
    float    fps_active;
    float    fps_avg;
    float    fps_1pct_low;
    float    fps_min;
    float    frame_ms;
    float    gpu_ms;
    float    peak_frame_ms; /* True single-frame peak in window (0 = fallback to frame_ms) */
    uint32_t render_w;
    uint32_t render_h;
    uint32_t live_tex;
    uint32_t live_buf;
    uint32_t live_smp;
    uint32_t live_pso;
    uint32_t live_lib;
    uint32_t live_heap;
    uint32_t live_as;
    uint32_t live_iosurf;
    uint32_t retire_pending;
    uint32_t retire_ovf;
    uint32_t residency_live;
    uint32_t _pad;
} bs_nibbler_frame_sample_t;

typedef struct bs_nibbler_stats {
    uint64_t total_emitted;
    uint64_t total_drained;
    uint64_t log_lines_emitted;
    uint64_t ring_overflows;
    uint64_t station_lags;
    uint64_t leak_alerts;
    uint64_t thrash_alerts;
    uint64_t bucket_counts[BS_NIBBLER_MAX_BUCKETS];
    uint64_t station_drops; /* Non-lag stations dropped when MPSC ring was full */
    uint64_t counter_drops; /* Counter records dropped when MPSC ring was full */
} bs_nibbler_stats_t;

typedef struct bs_nibbler_station_stats {
    uint64_t samples;
    uint64_t sum_us;
    uint64_t max_us;
    uint64_t lag_hits;
    uint64_t p50_us; /* HDR-lite 64-bucket median latency in microseconds */
    uint64_t p95_us; /* HDR-lite 64-bucket 95th percentile latency in microseconds */
    uint64_t p99_us; /* HDR-lite 64-bucket 99th percentile latency in microseconds */
} bs_nibbler_station_stats_t;

typedef struct bs_nibbler_counter_stats {
    uint64_t total;
    uint64_t updates;
    uint64_t max_delta;
} bs_nibbler_counter_stats_t;

typedef struct bs_nibbler_proc_metrics {
    uint64_t cpu_time_us;          /* Cumulative user + system CPU microseconds */
    uint64_t resident_bytes;       /* Mach resident_size */
    uint64_t phys_footprint_bytes; /* Mach phys_footprint (Activity Monitor RAM) */
} bs_nibbler_proc_metrics_t;

/* Engine lifecycle */
bs_nibbler_t *bs_nibbler_create(const bs_nibbler_create_desc_t *desc);
void          bs_nibbler_destroy(bs_nibbler_t *nib);
void          bs_nibbler_set_gpu_label(bs_nibbler_t *nib, const char *gpu_label);

/* Live 3-mode observability control & flush barrier */
void     bs_nibbler_set_mode(bs_nibbler_t *nib, uint32_t mode);
uint32_t bs_nibbler_get_mode(const bs_nibbler_t *nib);
void     bs_nibbler_flush(bs_nibbler_t *nib);
uint64_t bs_nibbler_now_ns(void);

/* Lock-free hot-path fault emitters (zero registration, zero locks/I/O/snprintf).
 * String pointers (domain, reason, op, detail_tag) MUST have static lifetime (.rodata). */
BS_NIBBLE_COLD_ATTR
void bs_nibbler_fault(bs_nibbler_t *nib, const char *domain, bs_nibbler_level_t level,
                      const char *reason, const char *op, uint32_t slot, uint32_t gen,
                      uint32_t fmt_kind, const char *detail_tag, uint32_t detail_u);

BS_NIBBLE_COLD_ATTR
void bs_nibbler_fault_ex(bs_nibbler_t *nib, const char *domain, bs_nibbler_level_t level,
                         uint8_t bucket, uint32_t code, const char *reason, const char *op,
                         uint32_t slot, uint32_t gen, uint32_t fmt_kind,
                         const char *detail_tag, uint32_t detail_u);

BS_NIBBLE_COLD_ATTR
void bs_nibbler_fault_custom(bs_nibbler_t *nib, const char *domain, bs_nibbler_level_t level,
                             uint8_t bucket, uint32_t code, const char *reason, const char *op,
                             uint32_t slot, uint32_t gen, bs_nibbler_detail_fmt_cb_t fmt_fn,
                             uint32_t detail_u);

/* Single-owner station dwell timers & direct duration emitter (0 overhead when OFF) */
uint64_t bs_nibbler_station_begin(const bs_nibbler_t *nib);

BS_NIBBLE_COLD_ATTR
void bs_nibbler_station_end(bs_nibbler_t *nib, const char *domain, const char *station,
                            uint32_t default_thresh_us, uint64_t t0_ns,
                            uint32_t slot, uint32_t gen, const char *op);

BS_NIBBLE_COLD_ATTR
void bs_nibbler_emit_station(bs_nibbler_t *nib, const char *domain, const char *station,
                             uint32_t default_thresh_us, uint64_t dur_us,
                             uint32_t slot, uint32_t gen, const char *op);

/* Lock-free named counter accumulator (0 overhead when OFF; static .rodata domain & name) */
BS_NIBBLE_COLD_ATTR
void bs_nibbler_add_counter(bs_nibbler_t *nib, const char *domain,
                            const char *name, uint64_t delta);

/* Frame health/leak/thrash/CPU watchdog & teardown audit emitters */
int bs_nibbler_wants_frame_sample(const bs_nibbler_t *nib, uint64_t frame_n);

BS_NIBBLE_COLD_ATTR
void bs_nibbler_emit_frame(bs_nibbler_t *nib, const char *domain,
                           const bs_nibbler_frame_sample_t *sample);

BS_NIBBLE_COLD_ATTR
void bs_nibbler_emit_teardown_leak(bs_nibbler_t *nib, const char *domain, uint32_t metric_id,
                                   uint32_t live_count, uint32_t first_slot, uint32_t last_slot);

/* Resource re-creation report (CAPTURE only): code is a BS_NIB_BUILTIN_RECREATE_* outcome; any other
 * code (e.g. 0 for a first creation) records nothing. Nibbler supplies the reason tag, level and
 * "dims=(w,h)" detail. op must have static lifetime (__func__). */
BS_NIBBLE_COLD_ATTR
void bs_nibbler_emit_recreate(bs_nibbler_t *nib, const char *domain, uint32_t code, const char *op,
                              uint32_t slot, uint32_t gen, uint32_t width, uint32_t height);
BS_NIBBLE_COLD_ATTR
void bs_nibbler_request_summary(bs_nibbler_t *nib, uint32_t reason_code);

/* Seqlock HUD snapshot: write-only publish + lock-free pull (returns 1 if valid snapshot copied) */
void bs_nibbler_publish_hud_snapshot(bs_nibbler_t *nib, const bs_hud_snapshot_t *snap);
int  bs_nibbler_read_hud_snapshot(const bs_nibbler_t *nib, bs_hud_snapshot_t *out_snap);

/* Read-only snapshots (domain == NULL aggregates all domains) & process metrics */
void bs_nibbler_get_stats(const bs_nibbler_t *nib, const char *domain,
                          bs_nibbler_stats_t *out_stats);
void bs_nibbler_get_station_stats(const bs_nibbler_t *nib, const char *domain,
                                  const char *station, bs_nibbler_station_stats_t *out_stats);
void bs_nibbler_get_counter_stats(const bs_nibbler_t *nib, const char *domain,
                                  const char *name, bs_nibbler_counter_stats_t *out_stats);
void bs_nibbler_sample_proc_metrics(bs_nibbler_proc_metrics_t *out_metrics);

/* Crash-safe PKZIP 2.0 `.nibble` archive writer & reader (DEFLATE + STORE fallback). */
typedef struct bs_nibbler_archive bs_nibbler_archive_t;

typedef struct bs_nibbler_archive_entry {
    char     name[256];
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint32_t crc32;
    uint16_t method;
    uint16_t _pad;
} bs_nibbler_archive_entry_t;

bs_nibbler_archive_t *bs_nibbler_archive_open(bs_mem_t *mem, const char *path);
int                   bs_nibbler_archive_add_bytes(bs_nibbler_archive_t *ar,
                                                   const char *entry_name,
                                                   const void *data, size_t len);
int                   bs_nibbler_archive_add_file(bs_nibbler_archive_t *ar,
                                                  const char *entry_name,
                                                  const char *src_path);
int                   bs_nibbler_archive_ingest_dir(bs_nibbler_archive_t *ar,
                                                    const char *prefix,
                                                    const char *src_dir, int delete_src);
int                   bs_nibbler_archive_commit(bs_nibbler_archive_t *ar);
void                  bs_nibbler_archive_close(bs_nibbler_archive_t *ar);

bs_nibbler_archive_t *bs_nibbler_archive_read_open(bs_mem_t *mem, const char *path);
uint32_t              bs_nibbler_archive_entry_count(const bs_nibbler_archive_t *ar);
int                   bs_nibbler_archive_entry_info(const bs_nibbler_archive_t *ar,
                                                    uint32_t idx,
                                                    bs_nibbler_archive_entry_t *out);
int                   bs_nibbler_archive_extract(const bs_nibbler_archive_t *ar,
                                                 const char *entry_name,
                                                 bs_mem_t *mem,
                                                 void **out_data, size_t *out_len);
void                  bs_nibbler_archive_read_close(bs_nibbler_archive_t *ar);

/* Session-bound `.nibble` archive helpers (exported via blacksmith.bsmith). */
int bs_nibbler_archive_write_session_entry(bs_nibbler_t *nib, const char *entry_name,
                                           const void *data, size_t len);
int bs_nibbler_archive_ingest_session_dir(bs_nibbler_t *nib, const char *prefix,
                                          const char *src_dir, int delete_src,
                                          char *out_archive_path, size_t out_cap);
int bs_nibbler_archive_get_session_path(const bs_nibbler_t *nib,
                                        char *out_path, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* BS_NIBBLER_H */
