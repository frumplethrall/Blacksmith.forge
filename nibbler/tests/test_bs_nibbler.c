/*
 * Blacksmith/nibbler/tests/test_bs_nibbler.c
 * Pure-C23 standalone unit, 1M 4T storm, zero-registration multi-domain,
 * BS_NIB_FMT_* codec, station-timer, leak-watchdog, mode-toggle, resource re-creation, and session-report test suite.
 */
#include "bs_nibbler_contract.h"
#include "bs_bellows_futex.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include <dirent.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct nib_cap {
    _Atomic uint64_t calls;
    _Atomic uint64_t total_cnt;
    _Atomic uint64_t lag_cnt;
    _Atomic uint64_t leak_cnt;
    _Atomic uint64_t td_cnt;
    _Atomic uint64_t burst64_mask;
    _Atomic uint64_t recreate_cnt[4]; /* per BS_NIB_BUILTIN_RECREATE_* outcome */
} nib_cap_t;

static void test_cb(void *ctx, const bs_nibbler_event_t *ev) {
    nib_cap_t *c = (nib_cap_t *)ctx;
    if (!c || !ev) return;
    atomic_fetch_add_explicit(&c->calls, 1ull, memory_order_relaxed);
    atomic_fetch_add_explicit(&c->total_cnt, ev->count, memory_order_relaxed);
    if (ev->code == BS_NIB_BUILTIN_STATION_LAG) {
        atomic_fetch_add_explicit(&c->lag_cnt, ev->count, memory_order_relaxed);
    } else if (ev->code == BS_NIB_BUILTIN_LEAK_GROWTH) {
        atomic_fetch_add_explicit(&c->leak_cnt, ev->count, memory_order_relaxed);
    } else if (ev->code == BS_NIB_BUILTIN_TEARDOWN_LEAK) {
        atomic_fetch_add_explicit(&c->td_cnt, ev->count, memory_order_relaxed);
    } else if (ev->code >= BS_NIB_BUILTIN_RECREATE_LOST && ev->code <= BS_NIB_BUILTIN_RECREATE_TRANSIENT) {
        atomic_fetch_add_explicit(&c->recreate_cnt[ev->code - BS_NIB_BUILTIN_RECREATE_LOST], ev->count,
                                  memory_order_relaxed);
    }
    if (ev->slot >= 1000u && ev->slot < 1064u) {
        atomic_fetch_or_explicit(&c->burst64_mask, 1ull << (ev->slot - 1000u), memory_order_relaxed);
    }
}

static void test_fmt_custom(uint32_t code, uint32_t det, char *out, size_t cap) {
    (void)snprintf(out, cap, "custom_code%u(%u)", code, det);
}

static double now_ms(void) {
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    return (double)mach_absolute_time() * ((double)tb.numer / (double)tb.denom) * 1e-6;
}

typedef struct storm_arg {
    bs_nibbler_t *nib;
    uint32_t      tid;
    uint32_t      iters;
} storm_arg_t;

static const char *const kStormReasons[4] = {
    "stale_buf", "wrong_tex_kind", "unbound_slot", "drop_draw"
};

static void *storm_worker(void *p) {
    storm_arg_t *a = (storm_arg_t *)p;
    for (uint32_t i = 0u; i < a->iters; i++) {
        uint32_t idx = (a->tid + i) & 3u;
        bs_nibbler_fault_ex(a->nib, "dom.alpha", BS_NIB_LEVEL_WARN, (uint8_t)idx, idx + 1u,
                            kStormReasons[idx], "storm", 100u + (i & 0xFFFFu), a->tid + 1u,
                            BS_NIB_FMT_HEX, "det", i * 8u);
    }
    return nullptr;
}

typedef struct burst4_arg {
    bs_nibbler_t     *nib;
    _Atomic uint32_t *go;
    uint32_t          tid;
} burst4_arg_t;

static void *burst4_worker(void *p) {
    burst4_arg_t *a = (burst4_arg_t *)p;
    while (atomic_load_explicit(a->go, memory_order_acquire) == 0u) {}
    for (uint32_t i = 0u; i < 16u; i++) {
        uint32_t id = a->tid * 16u + i;
        bs_nibbler_fault(a->nib, "dom.alpha", BS_NIB_LEVEL_ERROR, "wrong_tex_kind",
                         "burst4", 1000u + id, 1u, BS_NIB_FMT_U32, "id", id);
    }
    return nullptr;
}

static void read_log_str(const char *ar_path, char *buf, size_t cap) {
    (void)bs_mem_zero(nullptr, buf, cap);
    if (!ar_path || !buf || cap == 0u) return;
    bs_nibbler_archive_t *rd = bs_nibbler_archive_read_open(nullptr, ar_path);
    if (!rd) return;
    void *man = nullptr;
    size_t man_n = 0u;
    int has_man = (bs_nibbler_archive_extract(rd, "manifest.json", nullptr, &man, &man_n) == 0 && man_n > 0u);
    bs_mem_host_free(nullptr, man);
    void *data = nullptr;
    size_t len = 0u;
    if (has_man && bs_nibbler_archive_extract(rd, "nibble128.log", nullptr, &data, &len) == 0 && data) {
        size_t cp = (len < cap - 1u) ? len : (cap - 1u);
        (void)bs_mem_copy(nullptr, buf, cap, data, cp);
        buf[cp] = '\0';
        bs_mem_host_free(nullptr, data);
    }
    bs_nibbler_archive_read_close(rd);
}

static int test_matchers(void) {
    bs_nibble128_t req, bound;
    bs_nibble128_reset(&req); bs_nibble128_reset(&bound);
    for (uint32_t s = 0u; s < BS_NIBBLE128_MAX_SLOTS; s++) {
        uint8_t k = (uint8_t)(1u + (s % 10u));
        bs_nibble128_set(&req, s, k);
        bs_nibble128_set(&bound, s, k);
        if (bs_nibble128_get(&bound, s) != k) return 1;
    }
    if (bs_nibble128_mismatch_mask(&bound, &req) != 0u ||
        bs_nibble128_unbound_mask(&bound, &req) != 0u) return 1;
    bs_nibble128_set(&bound, 3u, 15u);
    bs_nibble128_set(&bound, 27u, 1u);
    bs_nibble128_set(&bound, 19u, 0u);
    if (bs_nibble128_mismatch_mask(&bound, &req) != ((1u << 3) | (1u << 27)) ||
        bs_nibble128_unbound_mask(&bound, &req) != (1u << 19)) return 1;

    bs_nibble2b64_t r2, b2;
    bs_nibble2b64_reset(&r2); bs_nibble2b64_reset(&b2);
    for (uint32_t s = 0u; s < BS_NIBBLE128_MAX_SLOTS; s++) {
        uint8_t k = (uint8_t)(1u + (s % 3u));
        bs_nibble2b64_set(&r2, s, k); bs_nibble2b64_set(&b2, s, k);
        if (bs_nibble2b64_get(&b2, s) != k) return 1;
    }
    bs_nibble2b64_set(&b2, 5u, 2u);
    bs_nibble2b64_set(&b2, 31u, 1u);
    bs_nibble2b64_set(&b2, 10u, 0u);
    if (bs_nibble2b64_mismatch_mask(&b2, &r2) != ((1u << 5) | (1u << 31))) return 1;
    printf("[PASS] T1_T2_MATCHERS_128_AND_2B64\n");
    return 0;
}

static int test_storm_and_burst(void) {
    nib_cap_t cap;
    (void)bs_mem_zero(nullptr, &cap, sizeof(cap));
    bs_nibbler_create_desc_t cd;
    (void)bs_mem_zero(nullptr, &cd, sizeof(cd));
    cd.initial_mode = BS_NIBBLER_OFF;
    cd.disable_log  = 1u;
    cd.cb           = test_cb;
    cd.cb_ctx       = &cap;
    bs_nibbler_t *nib = bs_nibbler_create(&cd);
    if (!nib) return 1;

    /* Dormant OFF emits must drop with 0 events (zero registration required!) */
    bs_nibbler_fault(nib, "dom.alpha", BS_NIB_LEVEL_ERROR, "wrong_tex_kind", "off", 1u, 1u,
                     BS_NIB_FMT_HEX, nullptr, 1u);
    bs_nibbler_set_mode(nib, BS_NIBBLER_CAPTURE);
    bs_nibbler_fault(nib, "dom.beta", BS_NIB_LEVEL_ERROR, "bad_fmt", "beta_fn", 9u, 1u,
                     BS_NIB_FMT_HEX, "fmt", 0x55u);

    /* 4T simultaneous 64-key distinct burst -> 0 ring overflows */
    _Atomic uint32_t go = 0u;
    pthread_t bth[4];
    burst4_arg_t ba[4];
    for (uint32_t k = 0u; k < 4u; k++) {
        ba[k] = (burst4_arg_t){ nib, &go, k };
        pthread_create(&bth[k], nullptr, burst4_worker, &ba[k]);
    }
    atomic_store_explicit(&go, 1u, memory_order_release);
    for (uint32_t k = 0u; k < 4u; k++) pthread_join(bth[k], nullptr);
    bs_nibbler_flush(nib);
    bs_nibbler_stats_t st0, st1, stall;
    bs_nibbler_get_stats(nib, "dom.alpha", &st0);
    bs_nibbler_get_stats(nib, "dom.beta", &st1);
    bs_nibbler_get_stats(nib, nullptr, &stall);
    if (st0.total_emitted != 64ull || st0.ring_overflows != 0ull ||
        st1.total_emitted != 1ull || stall.total_emitted != 65ull ||
        atomic_load(&cap.burst64_mask) != UINT64_MAX) {
        fprintf(stderr, "[FAIL] burst/multidom: s0=%llu ovf=%llu s1=%llu all=%llu\n",
                (unsigned long long)st0.total_emitted, (unsigned long long)st0.ring_overflows,
                (unsigned long long)st1.total_emitted, (unsigned long long)stall.total_emitted);
        bs_nibbler_destroy(nib);
        return 1;
    }

    /* 1M 4-thread storm -> 100% lossless accounting via 128-slot lock-free overflow table */
    double t0 = now_ms();
    pthread_t sth[4];
    storm_arg_t sa[4];
    for (uint32_t k = 0u; k < 4u; k++) {
        sa[k] = (storm_arg_t){ nib, k, 250000u };
        pthread_create(&sth[k], nullptr, storm_worker, &sa[k]);
    }
    for (uint32_t k = 0u; k < 4u; k++) pthread_join(sth[k], nullptr);
    bs_nibbler_flush(nib);
    double dt = now_ms() - t0;
    bs_nibbler_get_stats(nib, "dom.alpha", &st0);
    uint64_t got = atomic_load(&cap.total_cnt);
    uint64_t bsum = st0.bucket_counts[0] + st0.bucket_counts[1] + st0.bucket_counts[2] + st0.bucket_counts[3];
    if (st0.total_emitted != 1000064ull || got != 1000065ull || bsum != 1000000ull) {
        fprintf(stderr, "[FAIL] 1M storm: em=%llu got=%llu bsum=%llu\n",
                (unsigned long long)st0.total_emitted, (unsigned long long)got, (unsigned long long)bsum);
        bs_nibbler_destroy(nib);
        return 1;
    }
    printf("[PASS] T3_T4_T5_ZERO_REG_MULTIDOMAIN_BURST_AND_1M_4T_STORM: 1,000,065 lossless in %.2f ms (ovf=%llu)\n",
           dt, (unsigned long long)st0.ring_overflows);
    bs_nibbler_destroy(nib);
    return 0;
}

static int test_stations_watchdog_and_report(void) {
    char dir[128], lpath[192], legacy_log[192];
    (void)snprintf(dir, sizeof(dir), "/tmp/bs_nib_eng_%u", (unsigned)getpid());
    mkdir(dir, 0755);
    (void)snprintf(lpath, sizeof(lpath), "%s/nibbler.nibble", dir);
    (void)snprintf(legacy_log, sizeof(legacy_log), "%s/nibble128.log", dir);
    unlink(lpath);
    unlink(legacy_log);

    nib_cap_t cap;
    (void)bs_mem_zero(nullptr, &cap, sizeof(cap));
    bs_nibbler_create_desc_t cd;
    (void)bs_mem_zero(nullptr, &cd, sizeof(cd));
    cd.initial_mode           = BS_NIBBLER_OFF;
    cd.lag_thresh_override_ms = 2u;
    cd.heartbeat_interval_ms  = 1u;
    cd.leak_window_min_ms     = BS_NIBBLER_LEAK_WINDOW_NO_FLOOR;
    cd.capture_dir            = dir;
    cd.gpu_label              = "Apple Test GPU";
    cd.cb                     = test_cb;
    cd.cb_ctx                 = &cap;
    bs_nibbler_t *nib = bs_nibbler_create(&cd);
    if (!nib) return 1;

    bs_nibbler_set_mode(nib, BS_NIBBLER_CAPTURE);

    /* Exercise built-in BS_NIB_FMT_* codecs + custom E-core formatter */
    bs_nibbler_fault_custom(nib, "dom.alpha", BS_NIB_LEVEL_ERROR, 2u, 7u, "wrong_tex_kind",
                            "draw_fn", 11u, 1u, test_fmt_custom, 77u);
    bs_nibbler_fault(nib, "dom.alpha", BS_NIB_LEVEL_WARN, "pair_test", "pair_fn", 12u, 1u,
                     BS_NIB_FMT_U16_PAIR, "dim", (1920u << 16) | 1080u);
    bs_nibbler_fault(nib, "dom.alpha", BS_NIB_LEVEL_WARN, "neg_test", "neg_fn", 13u, 1u,
                     BS_NIB_FMT_I32, "rc", (uint32_t)(int32_t)-13);
    bs_nibbler_fault(nib, "dom.alpha", BS_NIB_LEVEL_WARN, "str_test", "str_fn", 14u, 1u,
                     BS_NIB_FMT_STR_U32, "my_label", 0x2Au);

    /* Exercise both bs_nibbler_station_begin/end and bs_nibbler_emit_station */
    uint64_t t0 = bs_nibbler_station_begin(nib);
    bs_nibbler_station_end(nib, "dom.alpha", "scoped_op", 4000u, t0, 1u, 1u, "scoped_fn");
    bs_nibbler_emit_station(nib, "dom.alpha", "cpu_pass_dwell", 4000u, 500u, 1u, 1u, "pass");
    bs_nibbler_emit_station(nib, "dom.alpha", "cpu_pass_dwell", 4000u, 6500u, 2u, 1u, "pass_slow");

    /* 6 frame samples (frames 1, 61, 121, 181, 241, 301) with monotonic tex growth -> leak_growth */
    for (uint32_t i = 0u; i < 6u; i++) {
        bs_nibbler_frame_sample_t fs;
        (void)bs_mem_zero(nullptr, &fs, sizeof(fs));
        fs.frame_n       = 1ull + (uint64_t)i * 60ull;
        fs.fps_active    = 120.0f; fs.fps_avg = 119.5f; fs.fps_1pct_low = 100.0f; fs.fps_min = 95.0f;
        fs.frame_ms      = 8.3f;   fs.gpu_ms  = 2.1f;   fs.render_w = 1920u; fs.render_h = 1080u;
        fs.live_tex      = 10u + i;
        fs.passes_opened = 100ull * (uint64_t)(i + 1u);
        fs.draws_encoded = 1000ull * (uint64_t)(i + 1u);
        if (bs_nibbler_wants_frame_sample(nib, fs.frame_n)) {
            bs_nibbler_emit_frame(nib, "dom.alpha", &fs);
        }
    }
    bs_nibbler_emit_teardown_leak(nib, "dom.alpha", BS_NIB_METRIC_PSO, 54u, 10u, 63u);
    bs_nibbler_request_summary(nib, BS_NIB_SUMMARY_TEARDOWN);
    bs_nibbler_flush(nib);

    bs_nibbler_stats_t nst;
    bs_nibbler_get_stats(nib, "dom.alpha", &nst);
    bs_nibbler_station_stats_t sst, sst_sc;
    bs_nibbler_get_station_stats(nib, "dom.alpha", "cpu_pass_dwell", &sst);
    bs_nibbler_get_station_stats(nib, "dom.alpha", "scoped_op", &sst_sc);
    bs_nibbler_proc_metrics_t pm;
    bs_nibbler_sample_proc_metrics(&pm);

    char buf[8192];
    read_log_str(lpath, buf, sizeof(buf));
    int no_loose = !bs_os_path_exists(legacy_log);
    bs_nibbler_destroy(nib);
    unlink(lpath);
    rmdir(dir);

    int ok = (no_loose && sst.samples == 2ull && sst.sum_us == 7000ull && sst.max_us == 6500ull && sst.lag_hits == 1ull &&
              sst_sc.samples == 1ull && t0 != 0ull &&
              nst.station_lags == 1ull && nst.leak_alerts >= 2ull &&
              pm.resident_bytes > 0ull &&
              atomic_load(&cap.lag_cnt) == 1ull &&
              atomic_load(&cap.leak_cnt) >= 1ull &&
              atomic_load(&cap.td_cnt) == 1ull &&
              strstr(buf, "BS_NIBBLER CAPTURE SESSION STARTED") != nullptr &&
              strstr(buf, "Apple Test GPU") != nullptr &&
              strstr(buf, "custom_code7(77)") != nullptr &&
              strstr(buf, "dim=(1920,1080)") != nullptr &&
              strstr(buf, "rc=-13") != nullptr &&
              strstr(buf, "my_label (0x2a)") != nullptr &&
              strstr(buf, "station=cpu_pass_dwell dur=6.50ms") != nullptr &&
              strstr(buf, "res=tex live=15 (5x monotonic)") != nullptr &&
              strstr(buf, "[HEALTH]") != nullptr &&
              strstr(buf, "BS_NIBBLER CAPTURE SESSION SUMMARY") != nullptr &&
              strstr(buf, "Station Dwell Table:") != nullptr &&
              strstr(buf, "cpu_pass_dwell") != nullptr &&
              strstr(buf, "Contract Violations") != nullptr &&
              strstr(buf, "slots=[10..63]") != nullptr);
    if (!ok) {
        fprintf(stderr, "[FAIL] T7_T8_T9: smp=%llu max=%llu lag=%llu nst_lag=%llu nst_lk=%llu log=\n%s\n",
                (unsigned long long)sst.samples, (unsigned long long)sst.max_us,
                (unsigned long long)sst.lag_hits, (unsigned long long)nst.station_lags,
                (unsigned long long)nst.leak_alerts, buf);
        return 1;
    }
    printf("[PASS] T6_T7_T8_T9_FMT_CODECS_STATIONS_WATCHDOG_AND_ECORE_REPORT\n");
    return 0;
}

static int false_pred(void *p) { (void)p; return 0; }

static int test_leak_wall_time_floor(void) {
    /* 1. Default 1000 ms floor: 6 rapid 60f monotonic samples (<5 ms) -> 0 false leak alerts */
    nib_cap_t cap_def;
    (void)bs_mem_zero(nullptr, &cap_def, sizeof(cap_def));
    bs_nibbler_create_desc_t cd;
    (void)bs_mem_zero(nullptr, &cd, sizeof(cd));
    cd.initial_mode = BS_NIBBLER_CAPTURE;
    cd.disable_log  = 1u;
    cd.cb           = test_cb;
    cd.cb_ctx       = &cap_def;
    bs_nibbler_t *n1 = bs_nibbler_create(&cd);
    if (!n1) return 1;
    for (uint32_t i = 0u; i < 6u; i++) {
        bs_nibbler_frame_sample_t fs;
        (void)bs_mem_zero(nullptr, &fs, sizeof(fs));
        fs.frame_n = 1ull + (uint64_t)i * 60ull;
        fs.live_tex = 100u + i * 25u;
        bs_nibbler_emit_frame(n1, "dom.alpha", &fs);
    }
    bs_nibbler_flush(n1);
    uint64_t fp_leaks = atomic_load(&cap_def.leak_cnt);
    bs_nibbler_destroy(n1);
    if (fp_leaks != 0ull) {
        fprintf(stderr, "[FAIL] T11_LEAK_WALL_FLOOR: rapid burst tripped %llu false leak alerts\n",
                (unsigned long long)fp_leaks);
        return 1;
    }

    /* 2. Explicit 5 ms floor: 6 samples spaced 7 ms apart -> catches real sustained leak */
    nib_cap_t cap_real;
    (void)bs_mem_zero(nullptr, &cap_real, sizeof(cap_real));
    cd.leak_window_min_ms = 5u;
    cd.cb_ctx             = &cap_real;
    bs_nibbler_t *n2 = bs_nibbler_create(&cd);
    if (!n2) return 1;
    bs_waitword_t ww = BS_WAITWORD_INIT;
    for (uint32_t i = 0u; i < 6u; i++) {
        if (i > 0u) (void)bs_waitword_wait(&ww, false_pred, nullptr, 7u);
        bs_nibbler_frame_sample_t fs;
        (void)bs_mem_zero(nullptr, &fs, sizeof(fs));
        fs.frame_n = 1ull + (uint64_t)i * 60ull;
        fs.live_tex = 100u + i * 25u;
        bs_nibbler_emit_frame(n2, "dom.alpha", &fs);
        bs_nibbler_flush(n2);
    }
    uint64_t real_leaks = atomic_load(&cap_real.leak_cnt);
    bs_nibbler_destroy(n2);
    if (real_leaks == 0ull) {
        fprintf(stderr, "[FAIL] T11_LEAK_WALL_FLOOR: sustained 5x5ms leak missed\n");
        return 1;
    }
    printf("[PASS] T11_LEAK_WALL_TIME_FLOOR: rapid 500fps burst=0 FP, sustained leak=%llu caught!\n",
           (unsigned long long)real_leaks);
    return 0;
}

static int test_guards(void) {
    bs_nibbler_t *nib = bs_nibbler_create(nullptr);
    if (!nib) return 1;
    bs_nibbler_stats_t st;
    bs_nibbler_station_stats_t sst;
    bs_nibbler_get_stats(nullptr, "dom.none", &st);
    bs_nibbler_get_station_stats(nib, "dom.none", nullptr, &sst);
    /* OFF mode station_begin must return 0 */
    int rc = (bs_nibbler_get_mode(nullptr) == BS_NIBBLER_OFF &&
              bs_nibbler_station_begin(nib) == 0ull &&
              bs_nibbler_station_begin(nullptr) == 0ull &&
              st.total_emitted == 0ull && sst.samples == 0ull) ? 0 : 1;
    /* Clamped fmt_kind + NULL strings must never crash */
    bs_nibbler_set_mode(nib, BS_NIBBLER_CAPTURE);
    bs_nibbler_fault(nib, nullptr, BS_NIB_LEVEL_WARN, nullptr, nullptr, 0u, 0u, 99u, nullptr, 0x1u);
    bs_nibbler_fault_custom(nib, "dom.guard", BS_NIB_LEVEL_WARN, 0u, 1u, "null_fn", "guard_fn", 0u, 0u, nullptr, 0x2u);
    bs_nibbler_station_end(nib, "dom.guard", "st", 1000u, 0ull, 0u, 0u, "guard_fn");
    bs_nibbler_flush(nib);
    bs_nibbler_destroy(nib);
    if (rc == 0) printf("[PASS] T10_BOUNDARY_GUARDS\n");
    return rc;
}

static int test_data_dir_auto_log(void) {
    char base[256], data_dir[320], nib_dir[360], legacy_logs[360], found_ar[512], sess_path[512];
    (void)snprintf(base, sizeof(base), "/tmp/bs_nibbler_t12_%d", (int)getpid());
    (void)snprintf(data_dir, sizeof(data_dir), "%s/Blacksmith/", base);
    (void)snprintf(nib_dir, sizeof(nib_dir), "%s/Blacksmith/Nibbler", base);
    (void)snprintf(legacy_logs, sizeof(legacy_logs), "%s/Blacksmith/Logs", base);
    (void)bs_os_remove_tree(base);
    found_ar[0] = '\0';
    sess_path[0] = '\0';

    bs_nibbler_create_desc_t cd;
    (void)bs_mem_zero(nullptr, &cd, sizeof(cd));
    cd.initial_mode   = BS_NIBBLER_OFF;
    cd.allow_auto_log = 1u;
    cd.data_dir       = data_dir;
    cd.gpu_label      = "UnitTest GPU";
    bs_nibbler_t *nib = bs_nibbler_create(&cd);
    if (!nib) return 1;

    struct stat st;
    if (stat(nib_dir, &st) == 0) {
        fprintf(stderr, "[FAIL] T12_DATA_DIR_AUTO_LOG: Nibbler dir created while OFF\n");
        bs_nibbler_destroy(nib);
        return 1;
    }

    bs_nibbler_set_mode(nib, BS_NIBBLER_CAPTURE);
    bs_nibbler_fault(nib, "dom.alpha", BS_NIB_LEVEL_WARN, "stale_buf", "t12_op", 7u, 1u,
                     BS_NIB_FMT_HEX, "flags", 0x11u);
    bs_nibbler_flush(nib);
    int got_sp = (bs_nibbler_archive_get_session_path(nib, sess_path, sizeof(sess_path)) == 0);
    int wrote_ent = (bs_nibbler_archive_write_session_entry(nib, "frames/live_001/note.txt", "frame1", 6u) == 0);
    bs_nibbler_set_mode(nib, BS_NIBBLER_OFF);
    bs_nibbler_flush(nib);
    bs_nibbler_destroy(nib);

    DIR *dir = opendir(nib_dir);
    if (dir) {
        struct dirent *de;
        while ((de = readdir(dir)) != nullptr) {
            if (strncmp(de->d_name, "Nibbler_", 8u) == 0 && strstr(de->d_name, ".nibble") != nullptr) {
                (void)snprintf(found_ar, sizeof(found_ar), "%s/%s", nib_dir, de->d_name);
                break;
            }
        }
        closedir(dir);
    }
    int ok = 0;
    if (found_ar[0] != '\0' && got_sp && wrote_ent && strcmp(sess_path, found_ar) == 0 &&
        !bs_os_path_exists(legacy_logs)) {
        char buf[4096];
        read_log_str(found_ar, buf, sizeof(buf));
        bs_nibbler_archive_t *rd = bs_nibbler_archive_read_open(nullptr, found_ar);
        void *note = nullptr;
        size_t note_n = 0u;
        int has_note = (rd && bs_nibbler_archive_extract(rd, "frames/live_001/note.txt", nullptr, &note, &note_n) == 0 &&
                        note_n == 6u && strcmp((const char *)note, "frame1") == 0);
        bs_mem_host_free(nullptr, note);
        bs_nibbler_archive_read_close(rd);
        const char *uz_argv[4] = { "/usr/bin/unzip", "-t", found_ar, nullptr };
        int uz_rc = bs_os_run_quiet(uz_argv);
        ok = (has_note && uz_rc == 0 &&
              strstr(buf, "BS_NIBBLER CAPTURE SESSION STARTED") != nullptr &&
              strstr(buf, "BS_NIBBLER CAPTURE SESSION SUMMARY") != nullptr &&
              strstr(buf, "t12_op") != nullptr);
    }
    (void)bs_os_remove_tree(base);
    if (!ok) {
        fprintf(stderr, "[FAIL] T12_DATA_DIR_AUTO_LOG: expected <data_dir>/Nibbler/Nibbler_*.nibble with session log + frame entry\n");
        return 1;
    }
    printf("[PASS] T12_DATA_DIR_AUTO_LOG: <data_dir>/Nibbler/Nibbler_*.nibble created cleanly (lazy on CAPTURE, session ingest + unzip -t OK)\n");
    return 0;
}

static int test_session_reset_and_explicit_symbols(void) {
    char cdir[256], lpath[320];
    (void)snprintf(cdir, sizeof(cdir), "/tmp/bs_nibbler_t13_%d", (int)getpid());
    mkdir(cdir, 0755);
    (void)snprintf(lpath, sizeof(lpath), "%s/nibbler.nibble", cdir);
    unlink(lpath);

    bs_nibbler_create_desc_t cd;
    (void)bs_mem_zero(nullptr, &cd, sizeof(cd));
    cd.initial_mode          = BS_NIBBLER_OFF;
    cd.heartbeat_interval_ms = 1u;
    cd.capture_dir           = cdir;
    bs_nibbler_t *nib = bs_nibbler_create(&cd);
    if (!nib) return 1;

    /* Session 1: emit frame baseline at f=100, then toggle OFF */
    bs_nibbler_set_mode(nib, BS_NIBBLER_CAPTURE);
    bs_nibbler_frame_sample_t fs;
    (void)bs_mem_zero(nullptr, &fs, sizeof(fs));
    fs.frame_n = 100ull; fs.passes_opened = 1000ull; fs.assets_installed = 100ull;
    fs.frame_ms = 16.0f; fs.peak_frame_ms = 912.5f;
    bs_nibbler_emit_frame(nib, "dom.alpha", &fs);
    bs_nibbler_flush(nib);
    bs_nibbler_set_mode(nib, BS_NIBBLER_OFF);

    /* Session 2 (after 400-frame pause with +20,000 passes): must NOT false-fire pipeline_thrash! */
    bs_nibbler_set_mode(nib, BS_NIBBLER_CAPTURE);
    bs_nibbler_fault(nib, "dom.beta", BS_NIB_LEVEL_WARN, "stub_hit", "apiStubAlpha", 10u, 1u,
                     BS_NIB_FMT_HEX, "op", 0xAu);
    bs_nibbler_fault(nib, "dom.beta", BS_NIB_LEVEL_WARN, "stub_hit", "apiStubBeta", 11u, 1u,
                     BS_NIB_FMT_HEX, "op", 0xBu);
    bs_nibbler_emit_station(nib, "dom.beta", "beta_exec", 4000u, 2500ull, 1u, 0u, "beta_exec_run");
    fs.frame_n = 500ull; fs.passes_opened = 21000ull; fs.assets_installed = 9500ull;
    fs.frame_ms = 18.0f; fs.peak_frame_ms = 1450.25f;
    bs_nibbler_emit_frame(nib, "dom.alpha", &fs);
    bs_nibbler_flush(nib);
    bs_nibbler_set_mode(nib, BS_NIBBLER_OFF);
    bs_nibbler_destroy(nib);

    char buf[16384];
    read_log_str(lpath, buf, sizeof(buf));
    int ok = (buf[0] != '\0' &&
              strstr(buf, "pipeline_thrash") == nullptr &&
              strstr(buf, "beta_exec") != nullptr &&
              strstr(buf, "beta_exec_run") != nullptr &&
              strstr(buf, "apiStubAlpha") != nullptr &&
              strstr(buf, "apiStubBeta") != nullptr &&
              strstr(buf, "peak_frame=1450.25ms") != nullptr);
    unlink(lpath);
    rmdir(cdir);
    if (!ok) {
        fprintf(stderr, "[FAIL] T13_SESSION_RESET_AND_EXPLICIT_SYMBOLS\n");
        return 1;
    }
    printf("[PASS] T13_SESSION_RESET_AND_EXPLICIT_SYMBOLS: reset=clean, zero-reg stations + exact symbols + true peak_frame verified\n");
    return 0;
}

static int test_station_batch_wake_and_proc_metrics(void) {
    nib_cap_t cap;
    (void)bs_mem_zero(nullptr, &cap, sizeof(cap));
    bs_nibbler_create_desc_t cd;
    (void)bs_mem_zero(nullptr, &cd, sizeof(cd));
    cd.initial_mode = BS_NIBBLER_CAPTURE;
    cd.disable_log  = 1u;
    cd.cb           = test_cb;
    cd.cb_ctx       = &cap;
    bs_nibbler_t *nib = bs_nibbler_create(&cd);
    if (!nib) return 1;

    /* Part A: 100 sub-threshold stations (< watermark 128) drained cleanly on flush */
    for (uint32_t i = 0u; i < 100u; i++) {
        bs_nibbler_emit_station(nib, "dom.batch", "cpu_pass_dwell", 4000u, 25ull, i, 0u, "batch_sub");
    }
    bs_nibbler_flush(nib);

    /* Part B: 200 sub-threshold stations (> watermark 128, < ring cap 512) + 2 immediate lag hits */
    for (uint32_t i = 0u; i < 200u; i++) {
        bs_nibbler_emit_station(nib, "dom.batch", "cpu_pass_dwell", 4000u, 25ull, i, 0u, "batch_pass");
        if (i == 17u || i == 173u) {
            bs_nibbler_emit_station(nib, "dom.batch", "cpu_pass_dwell", 4000u, 9000ull, i, 0u, "batch_slow");
        }
    }
    bs_nibbler_flush(nib);

    bs_nibbler_station_stats_t sst;
    bs_nibbler_get_station_stats(nib, "dom.batch", "cpu_pass_dwell", &sst);
    bs_nibbler_stats_t nst;
    bs_nibbler_get_stats(nib, "dom.batch", &nst);
    bs_nibbler_destroy(nib);

    bs_nibbler_proc_metrics_t pm;
    bs_nibbler_sample_proc_metrics(&pm);

    int ok = (sst.samples == 302ull && sst.lag_hits == 2ull && sst.max_us == 9000ull &&
              atomic_load(&cap.lag_cnt) == 2ull && nst.ring_overflows == 0ull &&
              pm.resident_bytes > 0ull && pm.phys_footprint_bytes > 0ull && pm.cpu_time_us > 0ull);
    if (!ok) {
        fprintf(stderr, "[FAIL] T14_BATCH_WAKE_AND_PROC_METRICS: smp=%llu lag=%llu cb=%llu ovf=%llu rss=%llu phys=%llu cpu=%llu\n",
                (unsigned long long)sst.samples, (unsigned long long)sst.lag_hits,
                (unsigned long long)atomic_load(&cap.lag_cnt), (unsigned long long)nst.ring_overflows,
                (unsigned long long)pm.resident_bytes, (unsigned long long)pm.phys_footprint_bytes,
                (unsigned long long)pm.cpu_time_us);
        return 1;
    }
    printf("[PASS] T14_STATION_BATCH_WAKE_AND_PROC_METRICS: 302 stations (0 ovf, 2 immediate lags), proc_pid_rusage rss=%lluKB phys=%lluKB cpu=%lluus\n",
           (unsigned long long)(pm.resident_bytes / 1024ull),
           (unsigned long long)(pm.phys_footprint_bytes / 1024ull),
           (unsigned long long)pm.cpu_time_us);
    return 0;
}

static int test_thrash_asset_churn_label(void) {
    char cdir[128], lpath[192];
    snprintf(cdir, sizeof(cdir), "/tmp/bs_nib_t15_%d", (int)getpid());
    snprintf(lpath, sizeof(lpath), "%s/nibbler.nibble", cdir);
    (void)mkdir(cdir, 0755);
    unlink(lpath);
    bs_nibbler_create_desc_t cd;
    (void)bs_mem_zero(nullptr, &cd, sizeof(cd));
    cd.capture_dir  = cdir;
    cd.initial_mode = BS_NIBBLER_CAPTURE;
    bs_nibbler_t *nib = bs_nibbler_create(&cd);
    if (!nib) return 1;
    bs_nibbler_frame_sample_t fs;
    (void)bs_mem_zero(nullptr, &fs, sizeof(fs));
    fs.frame_n = 10ull; fs.assets_installed = 100ull; fs.frame_ms = 16.0f;
    bs_nibbler_emit_frame(nib, "dom.alpha", &fs);
    fs.frame_n = 70ull; fs.assets_installed = 7500ull; /* d_ast = 7400 > 6000 */
    bs_nibbler_emit_frame(nib, "dom.alpha", &fs);
    bs_nibbler_flush(nib);
    bs_nibbler_destroy(nib);
    char buf[8192];
    read_log_str(lpath, buf, sizeof(buf));
    int ok = (strstr(buf, "asset_churn") != nullptr && strstr(buf, "pso_recompile") == nullptr);
    unlink(lpath);
    rmdir(cdir);
    if (!ok) { fprintf(stderr, "[FAIL] T15_THRASH_ASSET_CHURN_LABEL\n"); return 1; }
    printf("[PASS] T15_THRASH_ASSET_CHURN_LABEL: d_ast>6000 reports asset_churn (not pso_recompile)\n");
    return 0;
}

/* T16: bs_nibbler_emit_recreate owns reason/level/detail for every outcome; CAPTURE only; bad codes dropped. */
static int test_resource_recreate(void) {
    char cdir[128], lpath[192];
    snprintf(cdir, sizeof(cdir), "/tmp/bs_nib_t16_%d", (int)getpid());
    snprintf(lpath, sizeof(lpath), "%s/nibbler.nibble", cdir);
    (void)mkdir(cdir, 0755);
    unlink(lpath);
    nib_cap_t cap;
    (void)bs_mem_zero(nullptr, &cap, sizeof(cap));
    bs_nibbler_create_desc_t cd;
    (void)bs_mem_zero(nullptr, &cd, sizeof(cd));
    cd.capture_dir  = cdir;
    cd.initial_mode = BS_NIBBLER_OFF;
    cd.cb           = test_cb;
    cd.cb_ctx       = &cap;
    bs_nibbler_t *nib = bs_nibbler_create(&cd);
    if (!nib) return 1;
    bs_nibbler_emit_recreate(nib, "dom.alpha", BS_NIB_BUILTIN_RECREATE_LOST, "off_fn", 1u, 1u, 8u, 8u);
    bs_nibbler_set_mode(nib, BS_NIBBLER_CAPTURE);
    bs_nibbler_emit_recreate(nib, "dom.alpha", BS_NIB_BUILTIN_RECREATE_LOST, "lost_fn", 41u, 3u, 16272u, 13248u);
    bs_nibbler_emit_recreate(nib, "dom.alpha", BS_NIB_BUILTIN_RECREATE_COPIED, "copy_fn", 42u, 2u, 64u, 32u);
    bs_nibbler_emit_recreate(nib, "dom.alpha", BS_NIB_BUILTIN_RECREATE_EVICTED, "evict_fn", 43u, 5u, 512u, 256u);
    bs_nibbler_emit_recreate(nib, "dom.alpha", BS_NIB_BUILTIN_RECREATE_TRANSIENT, "memless_fn", 44u, 2u, 16u, 16u);
    bs_nibbler_emit_recreate(nib, "dom.alpha", BS_NIB_BUILTIN_TEARDOWN_LEAK, "bad_fn", 45u, 1u, 1u, 1u);
    bs_nibbler_emit_recreate(nib, "dom.alpha", 0u, "first_create_fn", 47u, 1u, 1u, 1u);
    bs_nibbler_emit_recreate(nullptr, "dom.alpha", BS_NIB_BUILTIN_RECREATE_LOST, "null_fn", 46u, 1u, 1u, 1u);
    bs_nibbler_flush(nib);
    bs_nibbler_destroy(nib);
    char buf[8192];
    read_log_str(lpath, buf, sizeof(buf));
    unlink(lpath);
    rmdir(cdir);
    uint64_t c[4];
    for (uint32_t i = 0u; i < 4u; i++) c[i] = atomic_load(&cap.recreate_cnt[i]);
    int ok = (c[0] == 1ull && c[1] == 1ull && c[2] == 1ull && c[3] == 1ull &&
              atomic_load(&cap.td_cnt) == 0ull &&
              strstr(buf, "recreate_contents_lost") != nullptr && strstr(buf, "dims=(16272,13248)") != nullptr &&
              strstr(buf, "recreate_contents_copied") != nullptr && strstr(buf, "recreate_after_evict") != nullptr &&
              strstr(buf, "recreate_from_transient") != nullptr && strstr(buf, "lost_fn") != nullptr &&
              strstr(buf, "off_fn") == nullptr && strstr(buf, "bad_fn") == nullptr &&
              strstr(buf, "first_create_fn") == nullptr);
    if (!ok) {
        fprintf(stderr, "[FAIL] T16_RESOURCE_RECREATE: lost=%llu copied=%llu evicted=%llu transient=%llu log=\n%s\n",
                (unsigned long long)c[0], (unsigned long long)c[1], (unsigned long long)c[2],
                (unsigned long long)c[3], buf);
        return 1;
    }
    printf("[PASS] T16_RESOURCE_RECREATE: 4 outcomes -> Nibbler-owned reason/level + dims=(w,h); OFF mode, code 0 & bad code dropped\n");
    return 0;
}

typedef struct hud_writer_arg {
    const bs_nibbler_tap_contract_v1_t *tap;
    bs_nibbler_t                       *nib;
    _Atomic uint32_t                   *done;
} hud_writer_arg_t;

static void *hud_writer_thread(void *p) {
    hud_writer_arg_t *a = (hud_writer_arg_t *)p;
    for (uint32_t i = 1u; i <= 5000u; i++) {
        bs_hud_snapshot_t sn;
        (void)bs_mem_zero(nullptr, &sn, sizeof(sn));
        (void)snprintf(sn.gpu_name, sizeof(sn.gpu_name), "Apple M%u", i & 7u);
        sn.render_w    = 1920u + i;
        sn.render_h    = 1080u + i;
        sn.fps_active  = (float)i;
        sn.vram_mb     = i * 2u;
        sn.ram_mb      = i * 3u;
        sn.graph_count = 4u;
        for (uint32_t k = 0u; k < 4u; k++) sn.graph_ms[k] = (float)(i + k);
        a->tap->publish_hud_snapshot(a->nib, &sn);
    }
    atomic_store_explicit(a->done, 1u, memory_order_release);
    return nullptr;
}

/* T17: Sealed write-only tap contract v1 & tear-free seqlock HUD snapshot pull. */
static int test_tap_contract_and_hud_seqlock(void) {
    const bs_nibbler_tap_contract_v1_t *tap = bs_nibbler_get_tap_contract_v1();
    if (!tap || tap->abi_version != BS_NIBBLER_TAP_CONTRACT_ABI_V1 ||
        tap->struct_size != (uint32_t)sizeof(*tap) ||
        !tap->get_mode || !tap->station_begin || !tap->fault || !tap->fault_ex ||
        !tap->fault_custom || !tap->station_end || !tap->emit_station ||
        !tap->wants_frame_sample || !tap->emit_frame || !tap->emit_teardown_leak ||
        !tap->emit_recreate || !tap->request_summary || !tap->flush ||
        !tap->publish_hud_snapshot || !tap->read_hud_snapshot || !tap->add_counter) {
        fprintf(stderr, "[FAIL] T17_TAP_CONTRACT_HUD: incomplete tap contract vtable\n");
        return 1;
    }

    bs_nibbler_create_desc_t cd;
    (void)bs_mem_zero(nullptr, &cd, sizeof(cd));
    cd.initial_mode = BS_NIBBLER_CAPTURE;
    cd.disable_log  = 1u;
    bs_nibbler_t *nib = bs_nibbler_create(&cd);
    if (!nib) return 1;

    /* Unpublished HUD snapshot must return 0 and zero output; NULL handle must never fail host */
    bs_hud_snapshot_t out;
    if (tap->read_hud_snapshot(nib, &out) != 0 || tap->read_hud_snapshot(nullptr, &out) != 0) {
        bs_nibbler_destroy(nib);
        fprintf(stderr, "[FAIL] T17_TAP_CONTRACT_HUD: expected 0 before first HUD publish\n");
        return 1;
    }
    tap->publish_hud_snapshot(nullptr, &out);
    tap->fault(nib, "dom.tap", BS_NIB_LEVEL_WARN, "tap_vtable", __func__, 7u, 1u,
               BS_NIB_FMT_U32, "k", 42u);
    uint64_t t0 = tap->station_begin(nib);
    tap->station_end(nib, "dom.tap", "tap_st", 1000000u, t0, 0u, 0u, __func__);
    tap->flush(nib);

    bs_nibbler_stats_t st;
    bs_nibbler_get_stats(nib, "dom.tap", &st);
    if (st.total_emitted != 1ull) {
        bs_nibbler_destroy(nib);
        fprintf(stderr, "[FAIL] T17_TAP_CONTRACT_HUD: tap fault emitted=%llu expected 1\n",
                (unsigned long long)st.total_emitted);
        return 1;
    }

    /* Concurrent seqlock stress: reader must NEVER observe torn fields */
    _Atomic uint32_t done = 0u;
    hud_writer_arg_t arg = { tap, nib, &done };
    pthread_t th;
    if (pthread_create(&th, nullptr, hud_writer_thread, &arg) != 0) {
        bs_nibbler_destroy(nib);
        return 1;
    }
    uint64_t reads = 0ull, torn = 0ull;
    while (atomic_load_explicit(&done, memory_order_acquire) == 0u || reads < 64ull) {
        if (tap->read_hud_snapshot(nib, &out)) {
            uint32_t i = out.render_w - 1920u;
            if (out.render_h != 1080u + i || out.vram_mb != i * 2u || out.ram_mb != i * 3u ||
                out.graph_count != 4u || out.graph_ms[3] != (float)(i + 3u)) {
                torn++;
            }
            reads++;
        }
    }
    (void)pthread_join(th, nullptr);
    int last_ok = tap->read_hud_snapshot(nib, &out);
    bs_nibbler_destroy(nib);

    if (torn != 0ull || !last_ok || out.render_w != 1920u + 5000u || out.ram_mb != 15000u) {
        fprintf(stderr, "[FAIL] T17_TAP_CONTRACT_HUD: reads=%llu torn=%llu last_ok=%d w=%u\n",
                (unsigned long long)reads, (unsigned long long)torn, last_ok, out.render_w);
        return 1;
    }
    printf("[PASS] T17_TAP_CONTRACT_HUD: tap contract v1 verified; %llu concurrent seqlock HUD reads, 0 torn\n",
           (unsigned long long)reads);
    return 0;
}

/* T18: HDR-lite 64-bucket station percentiles (p50/p95/p99) & sum_ms DESC Pareto summary order. */
static int test_station_histograms_and_pareto(void) {
    char cdir[128], lpath[192];
    snprintf(cdir, sizeof(cdir), "/tmp/bs_nib_t18_%d", (int)getpid());
    snprintf(lpath, sizeof(lpath), "%s/nibbler.nibble", cdir);
    (void)mkdir(cdir, 0755);
    unlink(lpath);
    bs_nibbler_create_desc_t cd;
    (void)bs_mem_zero(nullptr, &cd, sizeof(cd));
    cd.capture_dir  = cdir;
    cd.initial_mode = BS_NIBBLER_CAPTURE;
    bs_nibbler_t *nib = bs_nibbler_create(&cd);
    if (!nib) return 1;

    for (uint32_t i = 0u; i < 95u; i++) bs_nibbler_emit_station(nib, "dom.perf", "fast_op", 0u, 10u, 0u, 0u, "fast");
    for (uint32_t i = 0u; i < 5u; i++)  bs_nibbler_emit_station(nib, "dom.perf", "fast_op", 0u, 1000u, 0u, 0u, "fast_pk");
    for (uint32_t i = 0u; i < 90u; i++) bs_nibbler_emit_station(nib, "dom.perf", "heavy_op", 0u, 200u, 0u, 0u, "hvy");
    for (uint32_t i = 0u; i < 9u; i++)  bs_nibbler_emit_station(nib, "dom.perf", "heavy_op", 0u, 2000u, 0u, 0u, "hvy_p95");
    bs_nibbler_emit_station(nib, "dom.perf", "heavy_op", 0u, 12000u, 0u, 0u, "hvy_max");
    bs_nibbler_request_summary(nib, BS_NIB_SUMMARY_MANUAL);
    bs_nibbler_flush(nib);

    bs_nibbler_station_stats_t sf, sh;
    bs_nibbler_get_station_stats(nib, "dom.perf", "fast_op", &sf);
    bs_nibbler_get_station_stats(nib, "dom.perf", "heavy_op", &sh);
    bs_nibbler_stats_t nst;
    bs_nibbler_get_stats(nib, nullptr, &nst);

    char buf[8192];
    read_log_str(lpath, buf, sizeof(buf));
    bs_nibbler_destroy(nib);
    unlink(lpath);
    rmdir(cdir);

    const char *tbl = strstr(buf, "Station Dwell Table:");
    const char *p_hvy = tbl ? strstr(tbl, "heavy_op") : nullptr;
    const char *p_fst = tbl ? strstr(tbl, "fast_op") : nullptr;
    int ok = (sf.samples == 100ull && sf.p50_us >= 8ull && sf.p50_us <= 15ull &&
              sf.p95_us >= 8ull && sf.p95_us <= 15ull &&
              sf.p99_us >= 768ull && sf.p99_us <= 1000ull && sf.p50_us <= sf.p95_us &&
              sf.p95_us <= sf.p99_us && sf.p99_us <= sf.max_us &&
              sh.samples == 100ull && sh.p50_us >= 192ull && sh.p50_us <= 255ull &&
              sh.p95_us >= 1536ull && sh.p95_us <= 2047ull && sh.max_us == 12000ull &&
              sh.p50_us <= sh.p95_us && sh.p95_us <= sh.p99_us && sh.p99_us <= sh.max_us &&
              nst.station_drops == 0ull && nst.counter_drops == 0ull &&
              strstr(buf, "sum_ms") != nullptr && strstr(buf, "p95_ms") != nullptr &&
              strstr(buf, "cap=4096") != nullptr && p_hvy && p_fst && p_hvy < p_fst);
    if (!ok) {
        fprintf(stderr, "[FAIL] T18_HIST_PARETO: fast(%llu,%llu,%llu,%llu) heavy(%llu,%llu,%llu,%llu) drops=%llu\n%s\n",
                (unsigned long long)sf.p50_us, (unsigned long long)sf.p95_us,
                (unsigned long long)sf.p99_us, (unsigned long long)sf.max_us,
                (unsigned long long)sh.p50_us, (unsigned long long)sh.p95_us,
                (unsigned long long)sh.p99_us, (unsigned long long)sh.max_us,
                (unsigned long long)nst.station_drops, buf);
        return 1;
    }
    printf("[PASS] T18_STATION_HISTOGRAMS_AND_PARETO: fast p50/95/99=%llu/%llu/%lluus, heavy=%llu/%llu/%lluus, sorted sum_ms DESC\n",
           (unsigned long long)sf.p50_us, (unsigned long long)sf.p95_us, (unsigned long long)sf.p99_us,
           (unsigned long long)sh.p50_us, (unsigned long long)sh.p95_us, (unsigned long long)sh.p99_us);
    return 0;
}

typedef struct cnt_worker_arg {
    bs_nibbler_t                       *nib;
    const bs_nibbler_tap_contract_v1_t *tap;
} cnt_worker_arg_t;

static void *counter_worker(void *p) {
    cnt_worker_arg_t *a = (cnt_worker_arg_t *)p;
    for (uint32_t i = 0u; i < 1000u; i++) {
        bs_nibbler_add_counter(a->nib, "dom.cnt", "hot_cnt", 3ull);
        a->tap->add_counter(a->nib, "dom.cnt", "hot_cnt", 5ull);
    }
    return nullptr;
}

/* T19: Multi-threaded lock-free named counters, OFF/PROFILE no-op, summary/heartbeat & reset. */
static int test_named_counters_and_reset(void) {
    char cdir[128], lpath[192];
    snprintf(cdir, sizeof(cdir), "/tmp/bs_nib_t19_%d", (int)getpid());
    snprintf(lpath, sizeof(lpath), "%s/nibbler.nibble", cdir);
    (void)mkdir(cdir, 0755);
    unlink(lpath);
    bs_nibbler_create_desc_t cd;
    (void)bs_mem_zero(nullptr, &cd, sizeof(cd));
    cd.capture_dir  = cdir;
    cd.initial_mode = BS_NIBBLER_OFF;
    bs_nibbler_t *nib = bs_nibbler_create(&cd);
    if (!nib) return 1;

    /* OFF & PROFILE modes + NULL/zero guards must drop silently */
    bs_nibbler_add_counter(nullptr, "dom.cnt", "hot_cnt", 99ull);
    bs_nibbler_add_counter(nib, "dom.cnt", "hot_cnt", 99ull);
    bs_nibbler_set_mode(nib, BS_NIBBLER_PROFILE);
    bs_nibbler_add_counter(nib, "dom.cnt", "hot_cnt", 99ull);
    bs_nibbler_set_mode(nib, BS_NIBBLER_CAPTURE);
    bs_nibbler_add_counter(nib, "dom.cnt", "hot_cnt", 0ull);
    bs_nibbler_add_counter(nib, "dom.cnt", nullptr, 5ull);

    const bs_nibbler_tap_contract_v1_t *tap = bs_nibbler_get_tap_contract_v1();
    cnt_worker_arg_t arg = { nib, tap };
    pthread_t th[4];
    for (uint32_t t = 0u; t < 4u; t++) (void)pthread_create(&th[t], nullptr, counter_worker, &arg);
    for (uint32_t t = 0u; t < 4u; t++) (void)pthread_join(th[t], nullptr);
    bs_nibbler_add_counter(nib, "dom.cnt", "small_cnt", 7ull);

    bs_nibbler_frame_sample_t fs;
    (void)bs_mem_zero(nullptr, &fs, sizeof(fs));
    fs.frame_n = 10ull; fs.frame_ms = 8.0f; fs.render_w = 1280u; fs.render_h = 720u;
    bs_nibbler_emit_frame(nib, "dom.cnt", &fs);
    bs_nibbler_request_summary(nib, BS_NIB_SUMMARY_MANUAL);
    bs_nibbler_flush(nib);

    bs_nibbler_counter_stats_t ch, cs;
    bs_nibbler_get_counter_stats(nib, "dom.cnt", "hot_cnt", &ch);
    bs_nibbler_get_counter_stats(nib, "dom.cnt", "small_cnt", &cs);
    bs_nibbler_stats_t nst;
    bs_nibbler_get_stats(nib, nullptr, &nst);

    /* Session toggle OFF -> CAPTURE resets session counters while lifetime totals persist */
    bs_nibbler_set_mode(nib, BS_NIBBLER_OFF);
    bs_nibbler_set_mode(nib, BS_NIBBLER_CAPTURE);
    bs_nibbler_add_counter(nib, "dom.cnt", "small_cnt", 11ull);
    bs_nibbler_flush(nib);
    bs_nibbler_counter_stats_t cs2;
    bs_nibbler_get_counter_stats(nib, "dom.cnt", "small_cnt", &cs2);

    char buf[16384];
    read_log_str(lpath, buf, sizeof(buf));
    bs_nibbler_destroy(nib);
    unlink(lpath);
    rmdir(cdir);

    const char *ctbl = strstr(buf, "Counters Table:");
    const char *p_hot = ctbl ? strstr(ctbl, "hot_cnt") : nullptr;
    const char *p_sml = ctbl ? strstr(ctbl, "small_cnt") : nullptr;
    int ok = (ch.total == 32000ull && ch.updates == 8000ull && ch.max_delta == 5ull &&
              cs.total == 7ull && cs.updates == 1ull && cs.max_delta == 7ull &&
              cs2.total == 18ull && cs2.updates == 2ull && cs2.max_delta == 11ull &&
              nst.counter_drops == 0ull &&
              strstr(buf, "counters :") != nullptr && p_hot && p_sml && p_hot < p_sml);
    if (!ok) {
        fprintf(stderr, "[FAIL] T19_NAMED_COUNTERS: hot(%llu,%llu,%llu) sml(%llu,%llu,%llu) sml2=%llu drops=%llu\n%s\n",
                (unsigned long long)ch.total, (unsigned long long)ch.updates, (unsigned long long)ch.max_delta,
                (unsigned long long)cs.total, (unsigned long long)cs.updates, (unsigned long long)cs.max_delta,
                (unsigned long long)cs2.total, (unsigned long long)nst.counter_drops, buf);
        return 1;
    }
    printf("[PASS] T19_NAMED_COUNTERS_AND_RESET: 4T 8000 updates -> total=32000 (0 drops), heartbeat+summary sorted DESC, toggle reset clean\n");
    return 0;
}

static int test_nibble_archive_roundtrip_and_unzip(void) {
    char root[256], ar_path[320], stage[320], sub[384], f1[448], f2[448];
    (void)snprintf(root, sizeof(root), "/tmp/bs_nib_ar_t20_%d", (int)getpid());
    (void)bs_os_remove_tree(root);
    (void)bs_os_mkdir_p(root);
    (void)snprintf(ar_path, sizeof(ar_path), "%s/live_001.nibble", root);
    (void)snprintf(stage, sizeof(stage), "%s/stage_frame", root);
    (void)snprintf(sub, sizeof(sub), "%s/shaders", stage);
    (void)snprintf(f1, sizeof(f1), "%s/report.txt", stage);
    (void)snprintf(f2, sizeof(f2), "%s/ps0.bin", sub);

    /* 1. Raw DEFLATE/INFLATE roundtrip */
    char raw_txt[4096];
    for (size_t i = 0u; i < sizeof(raw_txt); i++) raw_txt[i] = (char)('A' + (i % 26u));
    uint8_t comp[4096], dec[4096];
    size_t comp_n = 0u, dec_n = 0u;
    int ok = (bs_os_deflate_raw(raw_txt, sizeof(raw_txt), comp, sizeof(comp), &comp_n) == 0 &&
              comp_n > 0u && comp_n < 200u &&
              bs_os_inflate_raw(comp, comp_n, dec, sizeof(dec), &dec_n) == 0 &&
              dec_n == sizeof(raw_txt) &&
              bs_mem_cmp(raw_txt, dec, sizeof(raw_txt)) == 0);

    /* 2. Create archive, write compressible + PNG (STORE) + tail overwrite */
    static const uint8_t kFakePng[128] = { 0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au };
    bs_nibbler_archive_t *ar = bs_nibbler_archive_open(nullptr, ar_path);
    ok = ok && (ar != nullptr);
    if (ar) {
        ok = ok && (bs_nibbler_archive_add_bytes(ar, "manifest.json", "{\"v\":1}\n", 8u) == 0);
        ok = ok && (bs_nibbler_archive_add_bytes(ar, "frame.png", kFakePng, sizeof(kFakePng)) == 0);
        ok = ok && (bs_nibbler_archive_add_bytes(ar, "nibble128.log", raw_txt, sizeof(raw_txt)) == 0);
        ok = ok && (bs_nibbler_archive_commit(ar) == 0);
        /* Tail overwrite (in-place shrink with zero bloat) */
        const char *short_log = "updated tail log line\n";
        ok = ok && (bs_nibbler_archive_add_bytes(ar, "nibble128.log", short_log, strlen(short_log)) == 0);
        ok = ok && (bs_nibbler_archive_commit(ar) == 0);
        bs_nibbler_archive_close(ar);
    }

    /* 3. Re-open existing archive & recursively ingest temp dir with delete_src=1 */
    ok = ok && (bs_os_mkdir_p(sub) == 0);
    ok = ok && (bs_os_write_file_atomic(f1, raw_txt, sizeof(raw_txt)) == 0);
    ok = ok && (bs_os_write_file_atomic(f2, "AIRBIN", 6u) == 0);
    ar = bs_nibbler_archive_open(nullptr, ar_path);
    ok = ok && (ar != nullptr);
    if (ar) {
        ok = ok && (bs_nibbler_archive_ingest_dir(ar, "frames/live_001", stage, 1) == 0);
        bs_nibbler_archive_close(ar);
    }
    ok = ok && (!bs_os_path_exists(stage));

    /* 4. Read back, verify methods (DEFLATE vs STORE), exact bytes & CRC */
    bs_nibbler_archive_t *rd = bs_nibbler_archive_read_open(nullptr, ar_path);
    ok = ok && (rd != nullptr && bs_nibbler_archive_entry_count(rd) == 5u);
    int saw_defl = 0, saw_store_png = 0;
    if (rd) {
        for (uint32_t i = 0u; i < bs_nibbler_archive_entry_count(rd); i++) {
            bs_nibbler_archive_entry_t ei;
            if (bs_nibbler_archive_entry_info(rd, i, &ei) == 0) {
                if (strcmp(ei.name, "frames/live_001/report.txt") == 0 && ei.method == 8u && ei.comp_size < ei.uncomp_size) {
                    saw_defl = 1;
                }
                if (strcmp(ei.name, "frame.png") == 0 && ei.method == 0u && ei.comp_size == sizeof(kFakePng)) {
                    saw_store_png = 1;
                }
            }
        }
        void *d_log = nullptr, *d_rep = nullptr, *d_bin = nullptr;
        size_t l_log = 0u, l_rep = 0u, l_bin = 0u;
        ok = ok && (bs_nibbler_archive_extract(rd, "nibble128.log", nullptr, &d_log, &l_log) == 0 &&
                    l_log == strlen("updated tail log line\n") &&
                    strcmp((const char *)d_log, "updated tail log line\n") == 0);
        ok = ok && (bs_nibbler_archive_extract(rd, "frames/live_001/report.txt", nullptr, &d_rep, &l_rep) == 0 &&
                    l_rep == sizeof(raw_txt) && bs_mem_cmp(d_rep, raw_txt, sizeof(raw_txt)) == 0);
        ok = ok && (bs_nibbler_archive_extract(rd, "frames/live_001/shaders/ps0.bin", nullptr, &d_bin, &l_bin) == 0 &&
                    l_bin == 6u && bs_mem_cmp(d_bin, "AIRBIN", 6u) == 0);
        bs_mem_host_free(nullptr, d_log);
        bs_mem_host_free(nullptr, d_rep);
        bs_mem_host_free(nullptr, d_bin);
        bs_nibbler_archive_read_close(rd);
    }

    /* 5. Real macOS /usr/bin/unzip -t interoperability check */
    const char *unzip_argv[4] = { "/usr/bin/unzip", "-t", ar_path, nullptr };
    int uz_rc = bs_os_run_quiet(unzip_argv);
    ok = ok && saw_defl && saw_store_png && (uz_rc == 0);

    (void)bs_os_remove_tree(root);
    if (!ok) {
        fprintf(stderr, "[FAIL] T20_NIBBLE_ARCHIVE_ROUNDTRIP_AND_UNZIP: defl=%d png_store=%d unzip_rc=%d\n",
                saw_defl, saw_store_png, uz_rc);
        return 1;
    }
    printf("[PASS] T20_NIBBLE_ARCHIVE_ROUNDTRIP_AND_UNZIP: DEFLATE+STORE, tail overwrite, dir ingest+delete, unzip -t exit=0\n");
    return 0;
}

/* T21: Concurrent capture_dir sessions must NOT unlink/clobber a live nibbler.nibble archive. */
static int test_concurrent_capture_dir_no_clobber(void) {
    char cdir[256], primary[320];
    (void)snprintf(cdir, sizeof(cdir), "/tmp/bs_nib_t21_%d", (int)getpid());
    (void)snprintf(primary, sizeof(primary), "%s/nibbler.nibble", cdir);
    (void)bs_os_remove_tree(cdir);
    (void)bs_os_mkdir_p(cdir);

    bs_nibbler_create_desc_t cd;
    (void)bs_mem_zero(nullptr, &cd, sizeof(cd));
    cd.capture_dir  = cdir;
    cd.initial_mode = BS_NIBBLER_CAPTURE;

    /* Session 1 (live game) acquires <cdir>/nibbler.nibble and records frames */
    bs_nibbler_t *nib1 = bs_nibbler_create(&cd);
    if (!nib1) { (void)bs_os_remove_tree(cdir); return 1; }
    bs_nibbler_fault(nib1, "dom.s1", BS_NIB_LEVEL_WARN, "session1_marker", __func__, 1u, 1u, BS_NIB_FMT_U32, "k", 1u);
    bs_nibbler_frame_sample_t fs;
    (void)bs_mem_zero(nullptr, &fs, sizeof(fs));
    fs.render_w = 1920u; fs.render_h = 1080u; fs.frame_ms = 8.0f;
    fs.frame_n = 1ull;   bs_nibbler_emit_frame(nib1, "dom.s1", &fs);
    fs.frame_n = 61ull;  bs_nibbler_emit_frame(nib1, "dom.s1", &fs);
    bs_nibbler_flush(nib1);

    char p1[512] = {0}, p2[512] = {0}, p3[512] = {0};
    int got_p1 = (bs_nibbler_archive_get_session_path(nib1, p1, sizeof(p1)) == 0);

    /* Session 2 (concurrent short helper process) opens same capture_dir while Session 1 is live */
    bs_nibbler_t *nib2 = bs_nibbler_create(&cd);
    if (!nib2) { bs_nibbler_destroy(nib1); (void)bs_os_remove_tree(cdir); return 1; }
    bs_nibbler_fault(nib2, "dom.s2", BS_NIB_LEVEL_WARN, "session2_helper", __func__, 2u, 1u, BS_NIB_FMT_U32, "k", 2u);
    bs_nibbler_request_summary(nib2, BS_NIB_SUMMARY_TEARDOWN);
    bs_nibbler_flush(nib2);
    int got_p2 = (bs_nibbler_archive_get_session_path(nib2, p2, sizeof(p2)) == 0);
    bs_nibbler_destroy(nib2);

    /* Session 1 continues writing after Session 2 exits */
    bs_nibbler_fault(nib1, "dom.s1", BS_NIB_LEVEL_WARN, "session1_after_helper", __func__, 3u, 1u, BS_NIB_FMT_U32, "k", 3u);
    fs.frame_n = 181ull; bs_nibbler_emit_frame(nib1, "dom.s1", &fs);
    bs_nibbler_request_summary(nib1, BS_NIB_SUMMARY_TEARDOWN);
    bs_nibbler_flush(nib1);
    bs_nibbler_destroy(nib1);

    char buf1[16384], buf2[16384];
    read_log_str(p1, buf1, sizeof(buf1));
    read_log_str(p2, buf2, sizeof(buf2));
    const char *uz1[4] = { "/usr/bin/unzip", "-t", p1, nullptr };
    const char *uz2[4] = { "/usr/bin/unzip", "-t", p2, nullptr };
    int uz_ok = (bs_os_run_quiet(uz1) == 0 && bs_os_run_quiet(uz2) == 0);

    /* Session 3 after both closed must cleanly reclaim primary <cdir>/nibbler.nibble */
    bs_nibbler_t *nib3 = bs_nibbler_create(&cd);
    int got_p3 = (nib3 && bs_nibbler_archive_get_session_path(nib3, p3, sizeof(p3)) == 0);
    if (nib3) bs_nibbler_destroy(nib3);

    int ok = (got_p1 && got_p2 && got_p3 && uz_ok &&
              strcmp(p1, primary) == 0 &&
              strcmp(p2, primary) != 0 &&
              strstr(p2, "nibbler_") != nullptr &&
              strcmp(p3, primary) == 0 &&
              strstr(buf1, "session1_marker") != nullptr &&
              strstr(buf1, "session1_after_helper") != nullptr &&
              strstr(buf1, "frames=180") != nullptr &&
              strstr(buf2, "session2_helper") != nullptr &&
              strstr(buf2, "frames=0") != nullptr);
    (void)bs_os_remove_tree(cdir);
    if (!ok) {
        fprintf(stderr, "[FAIL] T21_CONCURRENT_CAPTURE_DIR_NO_CLOBBER: p1='%s' p2='%s' p3='%s'\n--- p1 ---\n%s\n--- p2 ---\n%s\n",
                p1, p2, p3, buf1, buf2);
        return 1;
    }
    printf("[PASS] T21_CONCURRENT_CAPTURE_DIR_NO_CLOBBER: primary preserved (frames=180), concurrent fallback='%s', post-close reclaim OK\n", p2);
    return 0;
}

/* T22: Non-tail .nibble entry replacement must compact cleanly (zero truncation/bloat)
 * and extract must reject tampered oversized uncomp_size headers. */
static int test_nibble_archive_nontail_replace_and_bounds(void) {
    char root[256], ar_path[320];
    (void)snprintf(root, sizeof(root), "/tmp/bs_nib_t22_%d", (int)getpid());
    (void)bs_os_remove_tree(root);
    (void)bs_os_mkdir_p(root);
    (void)snprintf(ar_path, sizeof(ar_path), "%s/nontail.nibble", root);

    const char *m1 = "{\"v\":1}\n";
    const char *m2 = "{\"v\":2,\"msg\":\"replaced_nontail_entry_payload\"}\n";
    const char *mid = "middle_payload_keep_intact_0123456789";
    const char *t1 = "initial_tail_log_line_0123456789\n";
    const char *t2 = "updated_tail_after_nontail_replace\n";

    bs_nibbler_archive_t *ar = bs_nibbler_archive_open(nullptr, ar_path);
    int ok = (ar != nullptr);
    if (ar) {
        ok = ok && (bs_nibbler_archive_add_bytes(ar, "manifest.json", m1, strlen(m1)) == 0);
        ok = ok && (bs_nibbler_archive_add_bytes(ar, "middle.bin", mid, strlen(mid)) == 0);
        ok = ok && (bs_nibbler_archive_add_bytes(ar, "nibble128.log", t1, strlen(t1)) == 0);
        ok = ok && (bs_nibbler_archive_commit(ar) == 0);
        /* Replace non-tail entry 0, then replace tail entry */
        ok = ok && (bs_nibbler_archive_add_bytes(ar, "manifest.json", m2, strlen(m2)) == 0);
        ok = ok && (bs_nibbler_archive_add_bytes(ar, "nibble128.log", t2, strlen(t2)) == 0);
        ok = ok && (bs_nibbler_archive_commit(ar) == 0);
        bs_nibbler_archive_close(ar);
    }

    const char *uz[4] = { "/usr/bin/unzip", "-t", ar_path, nullptr };
    int uz_rc = bs_os_run_quiet(uz);
    bs_nibbler_archive_t *rd = bs_nibbler_archive_read_open(nullptr, ar_path);
    ok = ok && (uz_rc == 0) && (rd != nullptr && bs_nibbler_archive_entry_count(rd) == 3u);
    if (rd) {
        void *dm = nullptr, *dmid = nullptr, *dt = nullptr;
        size_t lm = 0u, lmid = 0u, lt = 0u;
        ok = ok && (bs_nibbler_archive_extract(rd, "manifest.json", nullptr, &dm, &lm) == 0 &&
                    lm == strlen(m2) && strcmp((const char *)dm, m2) == 0);
        ok = ok && (bs_nibbler_archive_extract(rd, "middle.bin", nullptr, &dmid, &lmid) == 0 &&
                    lmid == strlen(mid) && strcmp((const char *)dmid, mid) == 0);
        ok = ok && (bs_nibbler_archive_extract(rd, "nibble128.log", nullptr, &dt, &lt) == 0 &&
                    lt == strlen(t2) && strcmp((const char *)dt, t2) == 0);
        bs_mem_host_free(nullptr, dm);
        bs_mem_host_free(nullptr, dmid);
        bs_mem_host_free(nullptr, dt);
        bs_nibbler_archive_read_close(rd);
    }

    /* Tamper CD uncomp_size of entry 0 to 0x7FFFFFFF (2 GiB) and confirm extract rejects it */
    size_t raw_sz = 0u;
    uint8_t *raw = (uint8_t *)bs_os_read_file_alloc(nullptr, ar_path, 65536u, &raw_sz);
    int bounds_ok = 0;
    if (raw && raw_sz > 64u) {
        for (size_t i = 0u; i + 46u <= raw_sz; i++) {
            if (raw[i] == 0x50u && raw[i + 1u] == 0x4Bu && raw[i + 2u] == 0x01u && raw[i + 3u] == 0x02u) {
                raw[i + 24u] = 0xFFu; raw[i + 25u] = 0xFFu; raw[i + 26u] = 0xFFu; raw[i + 27u] = 0x7Fu;
                break;
            }
        }
        if (bs_os_write_file_atomic(ar_path, raw, raw_sz) == 0) {
            bs_nibbler_archive_t *trd = bs_nibbler_archive_read_open(nullptr, ar_path);
            if (trd) {
                void *bad = nullptr;
                size_t bad_len = 0u;
                bounds_ok = (bs_nibbler_archive_extract(trd, "middle.bin", nullptr, &bad, &bad_len) != 0 &&
                             bad == nullptr);
                bs_mem_host_free(nullptr, bad);
                bs_nibbler_archive_read_close(trd);
            }
        }
    }
    bs_mem_host_free(nullptr, raw);
    (void)bs_os_remove_tree(root);
    if (!ok || !bounds_ok) {
        fprintf(stderr, "[FAIL] T22_ARCHIVE_NONTAIL_AND_BOUNDS: ok=%d uz_rc=%d bounds_ok=%d\n",
                ok, uz_rc, bounds_ok);
        return 1;
    }
    printf("[PASS] T22_ARCHIVE_NONTAIL_AND_BOUNDS: non-tail replace + tail rewrite + 2GiB guard OK\n");
    return 0;
}

typedef struct gpu_lbl_arg {
    bs_nibbler_t    *nib;
    _Atomic uint32_t stop;
} gpu_lbl_arg_t;

static void *gpu_lbl_writer(void *arg) {
    gpu_lbl_arg_t *a = (gpu_lbl_arg_t *)arg;
    uint32_t i = 0u;
    while (!atomic_load_explicit(&a->stop, memory_order_acquire)) {
        bs_nibbler_set_gpu_label(a->nib, (i++ & 1u) ? "Apple M5 Pro GPU-A" : "Apple M5 Pro GPU-B");
    }
    return nullptr;
}

/* T23: Concurrent bs_nibbler_set_gpu_label while E-core opens session & writes header. */
static int test_gpu_label_concurrent_race(void) {
    char cdir[256];
    (void)snprintf(cdir, sizeof(cdir), "/tmp/bs_nib_t23_%d", (int)getpid());
    (void)bs_os_remove_tree(cdir);
    (void)bs_os_mkdir_p(cdir);

    bs_nibbler_create_desc_t cd;
    (void)bs_mem_zero(nullptr, &cd, sizeof(cd));
    cd.capture_dir  = cdir;
    cd.initial_mode = BS_NIBBLER_OFF;
    bs_nibbler_t *nib = bs_nibbler_create(&cd);
    if (!nib) { (void)bs_os_remove_tree(cdir); return 1; }

    gpu_lbl_arg_t ga = { nib, 0u };
    pthread_t th;
    pthread_create(&th, nullptr, gpu_lbl_writer, &ga);
    for (int i = 0; i < 6; i++) {
        bs_nibbler_set_mode(nib, BS_NIBBLER_CAPTURE);
        bs_nibbler_fault(nib, "dom.t23", BS_NIB_LEVEL_WARN, "lbl_check", __func__, 1u, 1u, BS_NIB_FMT_U32, "i", (uint32_t)i);
        bs_nibbler_flush(nib);
        bs_nibbler_set_mode(nib, BS_NIBBLER_OFF);
    }
    atomic_store_explicit(&ga.stop, 1u, memory_order_release);
    pthread_join(th, nullptr);
    bs_nibbler_destroy(nib);
    (void)bs_os_remove_tree(cdir);
    printf("[PASS] T23_GPU_LABEL_CONCURRENT_SNAPSHOT\n");
    return 0;
}

typedef struct t24_storm_arg {
    bs_nibbler_t    *nib;
    _Atomic uint32_t stop;
} t24_storm_arg_t;

static void *t24_storm_worker(void *arg) {
    t24_storm_arg_t *a = (t24_storm_arg_t *)arg;
    uint32_t i = 0u;
    while (!atomic_load_explicit(&a->stop, memory_order_acquire)) {
        bs_nibbler_fault(a->nib, "dom.t24s", BS_NIB_LEVEL_WARN, "storm_fill",
                         __func__, i & 63u, 1u, BS_NIB_FMT_U32, "k", i);
        i++;
    }
    return nullptr;
}

/* T24: Recreate u16 saturation, session toggle last_frame_pushed reset, and
 * lossless CONTROL/TEARDOWN/RECREATE/FRAME delivery under saturated ring storm. */
static int test_ring_lossless_and_frame_reset(void) {
    char cdir[256], ar_path[512];
    (void)snprintf(cdir, sizeof(cdir), "/tmp/bs_nib_t24_%d", (int)getpid());
    (void)bs_os_remove_tree(cdir);
    (void)bs_os_mkdir_p(cdir);

    bs_nibbler_create_desc_t cd;
    (void)bs_mem_zero(nullptr, &cd, sizeof(cd));
    cd.capture_dir  = cdir;
    cd.initial_mode = BS_NIBBLER_CAPTURE;
    bs_nibbler_t *nib = bs_nibbler_create(&cd);
    if (!nib) { (void)bs_os_remove_tree(cdir); return 1; }

    /* 1. Session 1: high frame_n + >65535 recreate saturation */
    bs_nibbler_frame_sample_t fs;
    (void)bs_mem_zero(nullptr, &fs, sizeof(fs));
    fs.render_w = 1280u; fs.render_h = 720u; fs.frame_ms = 8.0f;
    fs.frame_n = 1ull;   bs_nibbler_emit_frame(nib, "dom.t24", &fs);
    fs.frame_n = 200ull; bs_nibbler_emit_frame(nib, "dom.t24", &fs);
    bs_nibbler_emit_recreate(nib, "dom.t24", BS_NIB_BUILTIN_RECREATE_LOST,
                             "sat_fn", 1u, 1u, 65536u, 70000u);
    bs_nibbler_flush(nib);

    /* Toggle OFF -> resets session state including last_frame_pushed */
    bs_nibbler_set_mode(nib, BS_NIBBLER_OFF);

    /* 2. Session 2: frame counter resets to 1..61, plus saturated-ring storm */
    bs_nibbler_set_mode(nib, BS_NIBBLER_CAPTURE);
    t24_storm_arg_t sa = { nib, 0u };
    pthread_t sth[4];
    for (int t = 0; t < 4; t++) pthread_create(&sth[t], nullptr, t24_storm_worker, &sa);

    for (uint64_t f = 1ull; f <= 61ull; f++) {
        fs.frame_n = f;
        fs.render_w = (uint32_t)f;
        fs.render_h = (uint32_t)f;
        bs_nibbler_emit_frame(nib, "dom.t24", &fs);
    }
    bs_nibbler_emit_teardown_leak(nib, "dom.t24", BS_NIB_METRIC_PSO, 7u, 10u, 16u);
    bs_nibbler_emit_recreate(nib, "dom.t24", BS_NIB_BUILTIN_RECREATE_EVICTED,
                             "storm_evict", 9u, 2u, 320u, 240u);
    bs_nibbler_request_summary(nib, BS_NIB_SUMMARY_MANUAL);

    atomic_store_explicit(&sa.stop, 1u, memory_order_release);
    for (int t = 0; t < 4; t++) pthread_join(sth[t], nullptr);
    bs_nibbler_flush(nib);

    ar_path[0] = '\0';
    int got_ar = (bs_nibbler_archive_get_session_path(nib, ar_path, sizeof(ar_path)) == 0);
    bs_nibbler_destroy(nib);

    char log_buf[32768];
    log_buf[0] = '\0';
    if (got_ar) read_log_str(ar_path, log_buf, sizeof(log_buf));

    int sat_ok    = (strstr(log_buf, "dims=(65535,65535)") != nullptr);
    int reset_ok  = (strstr(log_buf, "frames=60") != nullptr ||
                     strstr(log_buf, "61x61") != nullptr);
    int td_ok     = (strstr(log_buf, "teardown_leak") != nullptr);
    int evict_ok  = (strstr(log_buf, "recreate_after_evict") != nullptr);
    int sum_ok    = (strstr(log_buf, "CAPTURE SESSION SUMMARY (reason=manual") != nullptr);

    (void)bs_os_remove_tree(cdir);
    if (!got_ar || !sat_ok || !reset_ok || !td_ok || !evict_ok || !sum_ok) {
        fprintf(stderr, "[FAIL] T24_RING_LOSSLESS_AND_FRAME_RESET: ar=%d sat=%d reset=%d td=%d evict=%d sum=%d\n",
                got_ar, sat_ok, reset_ok, td_ok, evict_ok, sum_ok);
        return 1;
    }
    printf("[PASS] T24_RING_LOSSLESS_AND_FRAME_RESET: u16 sat, session frame reset, storm teardown/recreate/summary OK\n");
    return 0;
}

int main(void) {
    int fails = 0;
    fails += test_matchers();
    fails += test_storm_and_burst();
    fails += test_stations_watchdog_and_report();
    fails += test_leak_wall_time_floor();
    fails += test_guards();
    fails += test_data_dir_auto_log();
    fails += test_session_reset_and_explicit_symbols();
    fails += test_station_batch_wake_and_proc_metrics();
    fails += test_thrash_asset_churn_label();
    fails += test_resource_recreate();
    fails += test_tap_contract_and_hud_seqlock();
    fails += test_station_histograms_and_pareto();
    fails += test_named_counters_and_reset();
    fails += test_nibble_archive_roundtrip_and_unzip();
    fails += test_concurrent_capture_dir_no_clobber();
    fails += test_nibble_archive_nontail_replace_and_bounds();
    fails += test_gpu_label_concurrent_race();
    fails += test_ring_lossless_and_frame_reset();
    printf("TEST_BS_NIBBLER: fails=%d\n", fails);
    return fails ? 1 : 0;
}
