/*
 * Blacksmith/nibbler/src/bs_nibbler_emit.c
 * Layer 1 E-Core Session `.nibble` Archive Owner, Table-Driven Detail Codecs & Domain Stats Interning.
 *
 * Sole owner of session `.nibble` archive lifecycle and `nibble128.log` stream buffer
 * (`archive_lock` synchronizes external Patron frame ingests with E-core log flushes).
 * ZERO direct OS/POSIX calls (all OS ops routed via bellows/contract/bs_bellows_os.h);
 * ZERO higher-layer headers/names/getenv(); 100% bs_bellows_mem_ops.h; all fns <= 75L.
 */
#include "bs_nibbler_internal.h"
#include "bs_abi_version.h"

#include <stdio.h>
#include <string.h>

static const char *const kMetricNames[BS_NIBBLER_LEAK_METRICS] = {
    "host_mb", "gpu_mb", "rss_mb", "tex", "buf", "smp",
    "pso", "lib", "heap", "as", "iosurf", "residency"
};

static const char *const kThrashNames[4] = {
    "pass_break", "asset_churn", "standin", "icb_miss"
};

static const char *const kSummaryReasons[4] = {
    "end", "toggle_off", "teardown", "manual"
};

uint32_t bs_nib_hist_bucket(uint64_t val_us) {
    if (val_us < 4ull) return (uint32_t)val_us;
    uint32_t msb = 63u - (uint32_t)__builtin_clzll(val_us);
    uint32_t sub = (uint32_t)((val_us >> (msb - 1u)) & 1ull);
    uint32_t b   = (msb << 1) | sub;
    return (b < BS_NIB_HIST_BUCKETS) ? b : (BS_NIB_HIST_BUCKETS - 1u);
}

static uint64_t nib_hist_bucket_hi_us(uint32_t b) {
    if (b < 4u) return (uint64_t)b;
    uint32_t msb = b >> 1;
    uint32_t sub = b & 1u;
    if (msb >= 62u) return UINT64_MAX;
    uint64_t step = 1ull << (msb - 1u);
    return (1ull << msb) + ((uint64_t)(sub + 1u) * step) - 1ull;
}

uint64_t bs_nib_hist_percentile_us(const uint64_t *buckets, uint64_t total,
                                   uint64_t max_us, uint32_t pct) {
    if (!buckets || total == 0ull || pct == 0u) return 0ull;
    if (pct > 100u) pct = 100u;
    uint64_t target = (total * (uint64_t)pct + 99ull) / 100ull;
    if (target == 0ull) target = 1ull;
    uint64_t acc = 0ull;
    for (uint32_t b = 0u; b < BS_NIB_HIST_BUCKETS; b++) {
        acc += buckets[b];
        if (acc >= target) {
            uint64_t hi = nib_hist_bucket_hi_us(b);
            return (hi > max_us) ? max_us : hi;
        }
    }
    return max_us;
}

const char *bs_nib_metric_name(uint32_t metric_id) {
    return (metric_id < BS_NIBBLER_LEAK_METRICS) ? kMetricNames[metric_id] : "res";
}

uint64_t bs_nibbler_now_ns(void) {
    return bs_os_uptime_ns();
}

bs_nib_dom_stats_t *bs_nib_intern_dom_stats(bs_nibbler_t *nib, const char *domain) {
    if (!nib || !domain || domain[0] == '\0') return nullptr;
    uint32_t n = atomic_load_explicit(&nib->dom_count, memory_order_acquire);
    for (uint32_t i = 0u; i < n; i++) {
        const char *dn = nib->dom_stats[i].name;
        if (dn == domain || (dn && strcmp(dn, domain) == 0)) return &nib->dom_stats[i];
    }
    bs_lock_lock(&nib->ctl_lock);
    n = atomic_load_explicit(&nib->dom_count, memory_order_relaxed);
    for (uint32_t i = 0u; i < n; i++) {
        const char *dn = nib->dom_stats[i].name;
        if (dn == domain || (dn && strcmp(dn, domain) == 0)) {
            bs_lock_unlock(&nib->ctl_lock);
            return &nib->dom_stats[i];
        }
    }
    bs_nib_dom_stats_t *out = nullptr;
    if (n < BS_NIB_MAX_DOMAINS) {
        nib->dom_stats[n].name = domain;
        atomic_store_explicit(&nib->dom_count, n + 1u, memory_order_release);
        out = &nib->dom_stats[n];
    }
    bs_lock_unlock(&nib->ctl_lock);
    return out;
}

/* ---- Table-driven built-in BS_NIB_FMT_* detail formatters (0 switch, 0 else-if ladders) ---- */
typedef void (*nib_fmt_fn_t)(uint32_t code, uint32_t detail_u, bs_nib_detail_src_t src,
                             char *out, size_t cap);

static void nib_fmt_hex(uint32_t code, uint32_t d, bs_nib_detail_src_t src, char *o, size_t c) {
    (void)code;
    const char *t = (src.tag && src.tag[0] != '\0') ? src.tag : "detail";
    (void)snprintf(o, c, "%s=0x%x", t, d);
}

static void nib_fmt_u32(uint32_t code, uint32_t d, bs_nib_detail_src_t src, char *o, size_t c) {
    (void)code;
    const char *t = (src.tag && src.tag[0] != '\0') ? src.tag : "val";
    (void)snprintf(o, c, "%s=%u", t, d);
}

static void nib_fmt_i32(uint32_t code, uint32_t d, bs_nib_detail_src_t src, char *o, size_t c) {
    (void)code;
    const char *t = (src.tag && src.tag[0] != '\0') ? src.tag : "val";
    (void)snprintf(o, c, "%s=%d", t, (int32_t)d);
}

static void nib_fmt_u16_pair(uint32_t code, uint32_t d, bs_nib_detail_src_t src, char *o, size_t c) {
    (void)code;
    const char *t = (src.tag && src.tag[0] != '\0') ? src.tag : "pair";
    (void)snprintf(o, c, "%s=(%u,%u)", t, (d >> 16) & 0xFFFFu, d & 0xFFFFu);
}

static void nib_fmt_hi8_lo24(uint32_t code, uint32_t d, bs_nib_detail_src_t src, char *o, size_t c) {
    (void)code;
    const char *t = (src.tag && src.tag[0] != '\0') ? src.tag : "pair";
    (void)snprintf(o, c, "%s=(%u,%u)", t, (d >> 24) & 0xFFu, d & 0x00FFFFFFu);
}

static void nib_fmt_str_u32(uint32_t code, uint32_t d, bs_nib_detail_src_t src, char *o, size_t c) {
    (void)code;
    if (!src.tag || src.tag[0] == '\0') {
        (void)snprintf(o, c, "detail=0x%x", d);
    } else if (d == 0u) {
        (void)snprintf(o, c, "%s", src.tag);
    } else {
        (void)snprintf(o, c, "%s (0x%x)", src.tag, d);
    }
}

static void nib_fmt_custom(uint32_t code, uint32_t d, bs_nib_detail_src_t src, char *o, size_t c) {
    if (src.fn) src.fn(code, d, o, c);
}

static void nib_fmt_bi_lag(uint32_t code, uint32_t d, bs_nib_detail_src_t src, char *o, size_t c) {
    (void)code;
    const char *st = (src.tag && src.tag[0] != '\0') ? src.tag : "station";
    (void)snprintf(o, c, "station=%s dur=%.2fms", st, (double)d / 1000.0);
}

static void nib_fmt_bi_leak(uint32_t code, uint32_t d, bs_nib_detail_src_t src, char *o, size_t c) {
    (void)code; (void)src;
    (void)snprintf(o, c, "res=%s live=%u (5x monotonic)", bs_nib_metric_name(d >> 24), d & 0xFFFFFFu);
}

static void nib_fmt_bi_retire(uint32_t code, uint32_t d, bs_nib_detail_src_t src, char *o, size_t c) {
    (void)code; (void)src;
    (void)snprintf(o, c, "retire_pending=%u ovf=%u", d & 0xFFFFu, (d >> 16) & 0xFFFFu);
}

static void nib_fmt_bi_thrash(uint32_t code, uint32_t d, bs_nib_detail_src_t src, char *o, size_t c) {
    (void)code; (void)src;
    uint32_t k = d >> 24;
    const char *kn = (k < 4u) ? kThrashNames[k] : "thrash";
    (void)snprintf(o, c, "kind=%s count=%u/60f", kn, d & 0xFFFFFFu);
}

static void nib_fmt_bi_teardown(uint32_t code, uint32_t d, bs_nib_detail_src_t src, char *o, size_t c) {
    (void)code; (void)src;
    (void)snprintf(o, c, "res=%s live=%u", bs_nib_metric_name(d >> 24), d & 0xFFFFFFu);
}

static const nib_fmt_fn_t kNibFmtTable[BS_NIB_FMT_INT_COUNT] = {
    nib_fmt_hex,
    nib_fmt_u32,
    nib_fmt_i32,
    nib_fmt_u16_pair,
    nib_fmt_hi8_lo24,
    nib_fmt_str_u32,
    nib_fmt_custom,
    nib_fmt_bi_lag,
    nib_fmt_bi_leak,
    nib_fmt_bi_retire,
    nib_fmt_bi_thrash,
    nib_fmt_bi_teardown
};

static void nib_fmt_elapsed(const bs_nibbler_t *nib, uint64_t now_ns, char *buf, size_t cap) {
    uint64_t start = nib ? nib->wd.session_start_ns : 0ull;
    uint64_t dt_ms = (start != 0ull && now_ns >= start) ? ((now_ns - start) / 1000000ull) : 0ull;
    (void)snprintf(buf, cap, "+%02llu:%02llu.%03llu",
                   (unsigned long long)(dt_ms / 60000ull),
                   (unsigned long long)((dt_ms / 1000ull) % 60ull),
                   (unsigned long long)(dt_ms % 1000ull));
}

#define BS_NIB_LOG_BUF_INIT  16384u
#define BS_NIB_LOG_BUF_MAX   (32u * 1024u * 1024u)

static void nib_copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    dst[0] = '\0';
    if (!src || src[0] == '\0') return;
    size_t len = strlen(src);
    if (len >= cap) len = cap - 1u;
    (void)bs_mem_copy(nullptr, dst, cap, src, len);
    dst[len] = '\0';
}

static void nib_sanitize_json_str(const char *src, char *dst, size_t cap) {
    if (!dst || cap == 0u) return;
    size_t pos = 0u;
    if (src) {
        for (const unsigned char *p = (const unsigned char *)src; *p != 0u && pos + 1u < cap; p++) {
            unsigned char c = *p;
            dst[pos++] = (c < 0x20u || c == '"' || c == '\\') ? ' ' : (char)c;
        }
    }
    dst[pos] = '\0';
}

static int nib_try_auto_log_dir(const char *nib_dir, const char *ts, char *out, size_t cap) {
    if (!nib_dir || nib_dir[0] == '\0') return 0;
    if (bs_os_mkdir_p(nib_dir) != 0 || !bs_os_path_writable(nib_dir)) return 0;
    int n = snprintf(out, cap, "%s/Nibbler_%s.nibble", nib_dir, ts);
    if (n <= 0 || (size_t)n >= cap) return 0;
    if (!bs_os_path_exists(out)) return 1;
    for (uint32_t seq = 2u; seq <= 99u; seq++) {
        n = snprintf(out, cap, "%s/Nibbler_%s_%02u.nibble", nib_dir, ts, seq);
        if (n > 0 && (size_t)n < cap && !bs_os_path_exists(out)) return 1;
    }
    return 1;
}

static int nib_resolve_log_path(const bs_nibbler_t *nib, char *out, size_t cap) {
    out[0] = '\0';
    if (nib->capture_dir[0] != '\0') {
        (void)bs_os_mkdir_p(nib->capture_dir);
        (void)snprintf(out, cap, "%s/nibbler.nibble", nib->capture_dir);
        return 1;
    }
    if (!nib->allow_auto_log) return 0;

    char ts[32];
    if (bs_os_format_local_time(ts, sizeof(ts), "%Y%m%d_%H%M%S") != 0) {
        (void)snprintf(ts, sizeof(ts), "00000000_000000");
    }
    char nib_dir[BS_NIB_PATH_CAP];
    if (nib->data_dir[0] != '\0') {
        size_t dlen = strlen(nib->data_dir);
        while (dlen > 1u && nib->data_dir[dlen - 1u] == '/') dlen--;
        int n = snprintf(nib_dir, sizeof(nib_dir), "%.*s/Nibbler", (int)dlen, nib->data_dir);
        if (n > 0 && (size_t)n < sizeof(nib_dir) && nib_try_auto_log_dir(nib_dir, ts, out, cap)) return 1;
    }
    if (nib->logs_dir[0] != '\0') {
        size_t llen = strlen(nib->logs_dir);
        while (llen > 1u && nib->logs_dir[llen - 1u] == '/') llen--;
        int n = snprintf(nib_dir, sizeof(nib_dir), "%.*s/Nibbler", (int)llen, nib->logs_dir);
        if (n > 0 && (size_t)n < sizeof(nib_dir) && nib_try_auto_log_dir(nib_dir, ts, out, cap)) return 1;
    }
    char cwd[BS_NIB_PATH_CAP];
    if (bs_os_getcwd(cwd, sizeof(cwd)) == 0 && cwd[0] != '\0') {
        int n = snprintf(nib_dir, sizeof(nib_dir), "%s/Blacksmith/Nibbler", cwd);
        if (n > 0 && (size_t)n < sizeof(nib_dir) && nib_try_auto_log_dir(nib_dir, ts, out, cap)) return 1;
    }
    if (nib->home_dir[0] != '\0') {
        int n = snprintf(nib_dir, sizeof(nib_dir), "%s/Library/Logs/Blacksmith/Nibbler", nib->home_dir);
        if (n > 0 && (size_t)n < sizeof(nib_dir) && nib_try_auto_log_dir(nib_dir, ts, out, cap)) return 1;
    }
    return 0;
}

static const char *nib_level_tag(bs_nibbler_level_t level) {
    static const char *const kTags[3] = { "ERROR", "WARN", "INFO" };
    return ((uint32_t)level < 3u) ? kTags[(uint32_t)level] : "ERROR";
}

static void nib_write_stderr_line(const char *line, size_t len, bs_nibbler_level_t level) {
    if (!line || len == 0u) return;
    (void)bs_os_file_write(nullptr, line, len);
    if (level == BS_NIB_LEVEL_ERROR) bs_os_file_flush(nullptr);
}

static void nib_append_log_bytes(bs_nibbler_t *nib, const char *data, size_t len, int add_nl) {
    if (!nib || nib->disable_log || !data || len == 0u) return;
    bs_lock_lock(&nib->archive_lock);
    if (!nib->session_ar) {
        bs_lock_unlock(&nib->archive_lock);
        return;
    }
    size_t extra = add_nl ? 1u : 0u;
    size_t need = nib->log_len + len + extra;
    if (need <= BS_NIB_LOG_BUF_MAX) {
        if (need > nib->log_cap) {
            size_t ncap = (nib->log_cap == 0u) ? BS_NIB_LOG_BUF_INIT : nib->log_cap;
            while (ncap < need) {
                ncap = (ncap < (BS_NIB_LOG_BUF_MAX / 2u)) ? (ncap * 2u) : BS_NIB_LOG_BUF_MAX;
            }
            uint8_t *nb = (uint8_t *)bs_mem_host_realloc(nib->mem, nib->log_buf, (uint64_t)ncap, 16u);
            if (nb) {
                nib->log_buf = nb;
                nib->log_cap = ncap;
            }
        }
        if (nib->log_buf && need <= nib->log_cap) {
            (void)bs_mem_copy(nib->mem, nib->log_buf + nib->log_len, nib->log_cap - nib->log_len, data, len);
            nib->log_len += len;
            if (add_nl) nib->log_buf[nib->log_len++] = (uint8_t)'\n';
            nib->log_dirty = 1u;
        }
    }
    bs_lock_unlock(&nib->archive_lock);
}

static void nib_write_raw_note(bs_nibbler_t *nib, const char *text) {
    if (!nib || nib->disable_log || !text || text[0] == '\0') return;
    size_t len = strlen(text);
    nib_append_log_bytes(nib, text, len, (text[len - 1u] != '\n') ? 1 : 0);
}

static void nib_flush_locked(bs_nibbler_t *nib, int force) {
    if (!nib->session_ar) return;
    if (force || nib->log_dirty) {
        if (nib->log_buf && nib->log_len > 0u) {
            (void)bs_nibbler_archive_add_bytes(nib->session_ar, "nibble128.log",
                                               nib->log_buf, nib->log_len);
        }
        (void)bs_nibbler_archive_commit(nib->session_ar);
        nib->log_dirty = 0u;
    }
}

static bs_nibbler_archive_t *nib_open_session_archive(const bs_nibbler_t *nib,
                                                      char *path, size_t path_cap) {
    int busy = 0;
    bs_nibbler_archive_t *ar = bs_nib_archive_open_locked(nib->mem, path, &busy);
    if (ar || !busy) return ar;

    size_t stem_len = strlen(path);
    if (stem_len > 7u && strcmp(path + stem_len - 7u, ".nibble") == 0) stem_len -= 7u;
    uint32_t pid = bs_os_pid();
    char cand[BS_NIB_PATH_CAP];
    for (uint32_t seq = 1u; seq <= 99u; seq++) {
        int n = (seq == 1u)
                    ? snprintf(cand, sizeof(cand), "%.*s_%u.nibble", (int)stem_len, path, pid)
                    : snprintf(cand, sizeof(cand), "%.*s_%u_%02u.nibble", (int)stem_len, path, pid, seq);
        if (n <= 0 || (size_t)n >= sizeof(cand)) return nullptr;
        busy = 0;
        ar = bs_nib_archive_open_locked(nib->mem, cand, &busy);
        if (ar) {
            nib_copy_str(path, path_cap, cand);
            return ar;
        }
        if (!busy) return nullptr;
    }
    return nullptr;
}

static void nib_snapshot_gpu_label(bs_nibbler_t *nib, char *out, size_t cap) {
    if (!out || cap == 0u) return;
    out[0] = '\0';
    if (!nib) return;
    bs_lock_lock(&nib->ctl_lock);
    nib_copy_str(out, cap, nib->gpu_label[0] ? nib->gpu_label : "Apple Silicon GPU");
    bs_lock_unlock(&nib->ctl_lock);
}

void bs_nib_emit_open_log(bs_nibbler_t *nib) {
    if (!nib || nib->disable_log || nib->session_ar) return;
    char path[BS_NIB_PATH_CAP];
    if (!nib_resolve_log_path(nib, path, sizeof(path))) return;

    bs_nibbler_archive_t *ar = nib_open_session_archive(nib, path, sizeof(path));
    if (!ar) {
        char warn_buf[BS_NIB_PATH_CAP + 128u];
        int n = snprintf(warn_buf, sizeof(warn_buf),
                         "[BLACKSMITH WARN] [nibbler] bs_nibbler_emit.c:%u %s: failed to open session archive '%s' (stderr-only)\n",
                         (unsigned)__LINE__, __func__, path);
        if (n > 0) {
            size_t len = ((size_t)n < sizeof(warn_buf)) ? (size_t)n : (sizeof(warn_buf) - 1u);
            nib_write_stderr_line(warn_buf, len, BS_NIB_LEVEL_WARN);
        }
        return;
    }

    char wall[32], gpu_lbl[96], gpu_esc[128], man[384];
    if (bs_os_format_local_time(wall, sizeof(wall), "%Y-%m-%dT%H:%M:%S") != 0) {
        (void)snprintf(wall, sizeof(wall), "unknown");
    }
    nib_snapshot_gpu_label(nib, gpu_lbl, sizeof(gpu_lbl));
    nib_sanitize_json_str(gpu_lbl, gpu_esc, sizeof(gpu_esc));
    int mn = snprintf(man, sizeof(man),
                      "{\"schema\":1,\"format\":\"nibble\",\"kind\":\"session\",\"bs_version\":\"%s\",\"abi_gen\":%u,\"gpu\":\"%s\",\"started\":\"%s\"}\n",
                      BS_VER_STRING, BS_ABI_GEN, gpu_esc, wall);
    if (mn > 0 && (size_t)mn < sizeof(man)) {
        (void)bs_nibbler_archive_add_bytes(ar, "manifest.json", man, (size_t)mn);
    }

    bs_lock_lock(&nib->archive_lock);
    nib->session_ar = ar;
    nib_copy_str(nib->session_ar_path, sizeof(nib->session_ar_path), path);
    nib->log_len   = 0u;
    nib->log_dirty = 0u;
    bs_lock_unlock(&nib->archive_lock);
}

void bs_nib_emit_close_log(bs_nibbler_t *nib) {
    if (!nib) return;
    bs_lock_lock(&nib->archive_lock);
    if (nib->session_ar) {
        nib_flush_locked(nib, 0);
        bs_nibbler_archive_close(nib->session_ar);
        nib->session_ar         = nullptr;
        nib->session_ar_path[0] = '\0';
        nib->log_len            = 0u;
        nib->log_dirty          = 0u;
    }
    bs_lock_unlock(&nib->archive_lock);
}

void bs_nib_emit_flush_log(bs_nibbler_t *nib, int force) {
    if (!nib) return;
    bs_lock_lock(&nib->archive_lock);
    nib_flush_locked(nib, force);
    bs_lock_unlock(&nib->archive_lock);
}

void bs_nib_emit_fault_line(bs_nibbler_t *nib, const bs_nib_fault_ent_t *fe,
                            uint64_t delta, int is_distinct) {
    if (!nib || !fe) return;
    const char *reason = (fe->reason && fe->reason[0] != '\0') ? fe->reason : "contract";
    const char *dname  = (fe->domain && fe->domain[0] != '\0') ? fe->domain : "nibbler";
    const char *op     = (fe->last_op && fe->last_op[0] != '\0') ? fe->last_op : "unknown";
    char det[192], ts[24], line_buf[640];
    det[0] = '\0';
    uint8_t fk = (fe->last_fmt_kind < BS_NIB_FMT_INT_COUNT) ? fe->last_fmt_kind : (uint8_t)BS_NIB_FMT_HEX;
    kNibFmtTable[fk](fe->last_code, fe->last_detail, fe->last_detail_src, det, sizeof(det));
    if (det[0] == '\0') (void)snprintf(det, sizeof(det), "detail=0x%x", fe->last_detail);
    nib_fmt_elapsed(nib, bs_nibbler_now_ns(), ts, sizeof(ts));

    const char *tag = nib_level_tag(fe->level);
    int n = 0;
    if (is_distinct && delta == 1ull && fe->total_seen == 1ull) {
        n = snprintf(line_buf, sizeof(line_buf),
                     "[BLACKSMITH %s] [%s] nibbler:%u %s: [%s] %s (slot=%u gen=%u %s)\n",
                     tag, dname, fe->last_code, op, ts, reason, fe->last_slot, fe->last_gen, det);
    } else {
        n = snprintf(line_buf, sizeof(line_buf),
                     "[BLACKSMITH %s] [%s] nibbler:%u %s: [%s] %s: %llux total (+%llux) (slot=%u gen=%u %s)\n",
                     tag, dname, fe->last_code, op, ts, reason,
                     (unsigned long long)fe->total_seen, (unsigned long long)delta,
                     fe->last_slot, fe->last_gen, det);
    }
    if (n > 0) {
        size_t len = ((size_t)n < sizeof(line_buf)) ? (size_t)n : (sizeof(line_buf) - 1u);
        if (len > 0u && line_buf[len - 1u] != '\n') line_buf[len - 1u] = '\n';
        nib_write_stderr_line(line_buf, len, fe->level);
        if (nib->session_ar) {
            nib_append_log_bytes(nib, line_buf, len, 0);
            if (fe->level == BS_NIB_LEVEL_ERROR) bs_nib_emit_flush_log(nib, 0);
        }
    }
    atomic_fetch_add_explicit(&nib->log_lines_emitted, 1ull, memory_order_relaxed);
}

void bs_nib_emit_header(bs_nibbler_t *nib) {
    if (!nib || !nib->session_ar || nib->wd.header_written) return;
    nib->wd.header_written = 1u;
    char wall[32];
    if (bs_os_format_local_time(wall, sizeof(wall), "%Y-%m-%d %H:%M:%S") != 0) {
        (void)snprintf(wall, sizeof(wall), "unknown");
    }
    char cwd[BS_NIB_PATH_CAP];
    if (bs_os_getcwd(cwd, sizeof(cwd)) != 0) cwd[0] = '\0';

    char lim[96];
    if (nib->lag_thresh_override_ms > 0u) {
        (void)snprintf(lim, sizeof(lim), "all stations=%ums (override)", nib->lag_thresh_override_ms);
    } else {
        (void)snprintf(lim, sizeof(lim), "dynamic per-station thresholds");
    }
    char gpu_lbl[96], buf[1536];
    nib_snapshot_gpu_label(nib, gpu_lbl, sizeof(gpu_lbl));
    (void)snprintf(buf, sizeof(buf),
                   "========================================================================\n"
                   "BS_NIBBLER CAPTURE SESSION STARTED  %s\n"
                   "  GPU      : %s\n"
                   "  CWD      : %s\n"
                   "  Archive  : %s\n"
                   "  Limits   : %s\n"
                   "  Controls : Ctrl+Cmd+L / Ctrl+Cmd+H stops capture & writes summary\n"
                   "========================================================================",
                   wall, gpu_lbl,
                   cwd[0] ? cwd : "(unknown)",
                   nib->session_ar_path[0] ? nib->session_ar_path : "(stderr)", lim);
    nib_write_raw_note(nib, buf);
}

static void nib_fmt_win_stations(bs_nibbler_t *nib, char *out, size_t cap) {
    size_t pos = 0u;
    out[0] = '\0';
    uint32_t sc = atomic_load_explicit(&nib->station_count, memory_order_relaxed);
    for (uint32_t i = 0u; i < sc; i++) {
        bs_nib_station_ent_t *s = &nib->stations[i];
        uint64_t n = s->win_samples;
        if (n == 0ull) continue;
        double avg_ms = (double)s->win_sum_us / ((double)n * 1000.0);
        double max_ms = (double)s->win_max_us / 1000.0;
        int wr = (s->win_lags > 0ull)
                     ? snprintf(out + pos, cap - pos, "%s%s(%llux avg=%.2f max=%.2fms %llu!)",
                                pos ? " | " : "", s->name,
                                (unsigned long long)n, avg_ms, max_ms, (unsigned long long)s->win_lags)
                     : snprintf(out + pos, cap - pos, "%s%s(%llux avg=%.2f max=%.2fms)",
                                pos ? " | " : "", s->name, (unsigned long long)n, avg_ms, max_ms);
        if (wr > 0 && pos + (size_t)wr < cap) pos += (size_t)wr;
        s->win_samples = 0ull; s->win_sum_us = 0ull; s->win_max_us = 0ull; s->win_lags = 0ull;
        s->win_peak_op = nullptr;
    }
}

static void nib_fmt_win_counters(bs_nibbler_t *nib, char *out, size_t cap) {
    size_t pos = 0u;
    out[0] = '\0';
    if (!nib->counters) return;
    uint32_t cc = atomic_load_explicit(&nib->counter_count, memory_order_relaxed);
    for (uint32_t i = 0u; i < cc; i++) {
        bs_nib_counter_ent_t *c = &nib->counters[i];
        if (c->win_updates == 0ull) continue;
        int wr = snprintf(out + pos, cap - pos, "%s%s=%llu",
                          pos ? " " : "", c->name, (unsigned long long)c->win_val);
        if (wr > 0 && pos + (size_t)wr < cap) pos += (size_t)wr;
        c->win_val     = 0ull;
        c->win_updates = 0ull;
    }
}

static void nib_fmt_win_faults(bs_nibbler_t *nib, char *out, size_t cap) {
    size_t pos = 0u;
    out[0] = '\0';
    for (uint32_t i = 0u; i < nib->fault_count; i++) {
        bs_nib_fault_ent_t *fe = &nib->faults[i];
        uint64_t cnt = fe->win_seen;
        if (cnt == 0ull) continue;
        fe->win_seen = 0ull;
        if (fe->is_builtin_lag) continue; /* Lags already shown in stat(win) */
        const char *op = (fe->last_op && fe->last_op[0]) ? fe->last_op : "?";
        int wr = snprintf(out + pos, cap - pos, "%s%s.%s(%llux @%s)",
                          pos ? " | " : "", fe->domain ? fe->domain : "dom",
                          fe->reason ? fe->reason : "fault", (unsigned long long)cnt, op);
        if (wr > 0 && pos + (size_t)wr < cap) pos += (size_t)wr;
    }
}

void bs_nib_emit_heartbeat(bs_nibbler_t *nib, const bs_nibbler_frame_sample_t *s,
                           uint64_t now_ns, uint64_t rss_bytes, uint32_t cpu_pct) {
    if (!nib || !nib->session_ar || !s) return;
    const bs_nib_watchdog_t *w = &nib->wd;
    uint64_t d_pass = (w->has_baseline && s->passes_opened >= w->last_passes_opened)
                          ? (s->passes_opened - w->last_passes_opened) : 0ull;
    uint64_t d_coal = (w->has_baseline && s->passes_coalesced >= w->last_passes_coalesced)
                          ? (s->passes_coalesced - w->last_passes_coalesced) : 0ull;
    uint64_t d_draw = (w->has_baseline && s->draws_encoded >= w->last_draws_encoded)
                          ? (s->draws_encoded - w->last_draws_encoded) : 0ull;
    uint64_t d_std  = (w->has_baseline && s->standin_fallbacks >= w->last_standin_fallbacks)
                          ? (s->standin_fallbacks - w->last_standin_fallbacks) : 0ull;
    uint64_t d_frm  = (w->has_baseline && s->frame_n > w->last_sample_frame)
                          ? (s->frame_n - w->last_sample_frame) : 1ull;
    char ts[24], st_line[768], cnt_line[512], flt_line[512], out[2560];
    nib_fmt_elapsed(nib, now_ns, ts, sizeof(ts));
    nib_fmt_win_stations(nib, st_line, sizeof(st_line));
    nib_fmt_win_counters(nib, cnt_line, sizeof(cnt_line));
    nib_fmt_win_faults(nib, flt_line, sizeof(flt_line));
    int n = snprintf(out, sizeof(out),
                     "[%s] [HEALTH] f=%llu %ux%u fps=%.1f (avg=%.1f 1%%low=%.1f min=%.1f) frame=%.2fms gpu=%.2fms cpu=%u%%\n"
                     "  mem      : gpu=%lluMB rss=%lluMB host=%lluMB retire_q=%u(ovf=%u) residency=%u\n"
                     "  live     : tex=%u buf=%u smp=%u pso=%u lib=%u heap=%u as=%u iosurf=%u\n"
                     "  work(60f): passes=%llu(coal=%llu %.1f/f) draws=%llu(%.1f/f) standin=%llu\n"
                     "  stat(win): %s",
                     ts, (unsigned long long)s->frame_n, s->render_w, s->render_h,
                     s->fps_active, s->fps_avg, s->fps_1pct_low, s->fps_min, s->frame_ms, s->gpu_ms, cpu_pct,
                     (unsigned long long)(s->gpu_alloc_bytes >> 20), (unsigned long long)(rss_bytes >> 20),
                     (unsigned long long)(s->host_live_bytes >> 20), s->retire_pending, s->retire_ovf, s->residency_live,
                     s->live_tex, s->live_buf, s->live_smp, s->live_pso,
                     s->live_lib, s->live_heap, s->live_as, s->live_iosurf,
                     (unsigned long long)d_pass, (unsigned long long)d_coal, (double)d_pass / (double)d_frm,
                     (unsigned long long)d_draw, (double)d_draw / (double)d_frm, (unsigned long long)d_std,
                     st_line[0] ? st_line : "(no station samples in window)");
    size_t pos = (n > 0 && (size_t)n < sizeof(out)) ? (size_t)n : (sizeof(out) - 1u);
    if (cnt_line[0] != '\0' && pos < sizeof(out)) {
        int m = snprintf(out + pos, sizeof(out) - pos, "\n  counters : %s", cnt_line);
        if (m > 0 && pos + (size_t)m < sizeof(out)) pos += (size_t)m;
    }
    if (flt_line[0] != '\0' && pos < sizeof(out)) {
        (void)snprintf(out + pos, sizeof(out) - pos, "\n  faults   : %s", flt_line);
    }
    nib_write_raw_note(nib, out);
}

static uint32_t nib_collect_sorted_stations(const bs_nibbler_t *nib, uint32_t *order) {
    uint32_t sc = atomic_load_explicit(&nib->station_count, memory_order_relaxed);
    uint32_t cnt = 0u;
    for (uint32_t i = 0u; i < sc && i < BS_NIB_MAX_STATIONS; i++) {
        if (nib->stations[i].sess_samples > 0ull) order[cnt++] = i;
    }
    for (uint32_t i = 1u; i < cnt; i++) {
        uint32_t idx = order[i];
        uint64_t key = nib->stations[idx].sess_sum_us;
        uint32_t j = i;
        while (j > 0u && nib->stations[order[j - 1u]].sess_sum_us < key) {
            order[j] = order[j - 1u];
            j--;
        }
        order[j] = idx;
    }
    return cnt;
}

static void nib_emit_summary_stations(bs_nibbler_t *nib) {
    uint32_t order[BS_NIB_MAX_STATIONS];
    uint32_t cnt = nib_collect_sorted_stations(nib, order);
    if (cnt == 0u) return;
    char line[320];
    (void)snprintf(line, sizeof(line),
                   "  Station Dwell Table:\n"
                   "    %-22s %9s %9s %8s %8s %8s %8s %8s %7s  %s",
                   "station", "samples", "sum_ms", "avg_ms", "p50_ms",
                   "p95_ms", "p99_ms", "max_ms", ">thresh", "peak_symbol");
    nib_write_raw_note(nib, line);
    for (uint32_t k = 0u; k < cnt; k++) {
        const bs_nib_station_ent_t *s = &nib->stations[order[k]];
        double sum_ms = (double)s->sess_sum_us / 1000.0;
        double avg_ms = sum_ms / (double)s->sess_samples;
        double p50_ms = (double)bs_nib_hist_percentile_us(s->sess_hist, s->sess_samples, s->sess_max_us, 50u) / 1000.0;
        double p95_ms = (double)bs_nib_hist_percentile_us(s->sess_hist, s->sess_samples, s->sess_max_us, 95u) / 1000.0;
        double p99_ms = (double)bs_nib_hist_percentile_us(s->sess_hist, s->sess_samples, s->sess_max_us, 99u) / 1000.0;
        const char *pop = (s->sess_peak_op && s->sess_peak_op[0]) ? s->sess_peak_op : "-";
        (void)snprintf(line, sizeof(line),
                       "    %-22s %9llu %9.2f %8.3f %8.3f %8.3f %8.3f %8.3f %7llu  %s",
                       s->name, (unsigned long long)s->sess_samples, sum_ms, avg_ms,
                       p50_ms, p95_ms, p99_ms, (double)s->sess_max_us / 1000.0,
                       (unsigned long long)s->sess_lags, pop);
        nib_write_raw_note(nib, line);
    }
}

static uint32_t nib_collect_sorted_counters(const bs_nibbler_t *nib, uint32_t *order) {
    if (!nib->counters) return 0u;
    uint32_t cc = atomic_load_explicit(&nib->counter_count, memory_order_relaxed);
    uint32_t cnt = 0u;
    for (uint32_t i = 0u; i < cc && i < BS_NIB_MAX_COUNTERS; i++) {
        if (nib->counters[i].sess_updates > 0ull) order[cnt++] = i;
    }
    for (uint32_t i = 1u; i < cnt; i++) {
        uint32_t idx = order[i];
        uint64_t key = nib->counters[idx].sess_val;
        uint32_t j = i;
        while (j > 0u && nib->counters[order[j - 1u]].sess_val < key) {
            order[j] = order[j - 1u];
            j--;
        }
        order[j] = idx;
    }
    return cnt;
}

static void nib_emit_summary_counters(bs_nibbler_t *nib, uint64_t frames) {
    uint32_t order[BS_NIB_MAX_COUNTERS];
    uint32_t cnt = nib_collect_sorted_counters(nib, order);
    if (cnt == 0u) return;
    char line[256];
    (void)snprintf(line, sizeof(line),
                   "  Counters Table:\n    %-16s %-24s %12s %10s %9s %10s",
                   "domain", "counter", "total", "/frame", "updates", "max_delta");
    nib_write_raw_note(nib, line);
    double fdiv = (frames > 0ull) ? (double)frames : 1.0;
    for (uint32_t k = 0u; k < cnt; k++) {
        const bs_nib_counter_ent_t *c = &nib->counters[order[k]];
        double per_f = (frames > 0ull) ? ((double)c->sess_val / fdiv) : 0.0;
        (void)snprintf(line, sizeof(line),
                       "    %-16s %-24s %12llu %10.2f %9llu %10llu",
                       c->domain ? c->domain : "nibbler", c->name ? c->name : "counter",
                       (unsigned long long)c->sess_val, per_f,
                       (unsigned long long)c->sess_updates, (unsigned long long)c->sess_max_delta);
        nib_write_raw_note(nib, line);
    }
}

static void nib_fmt_seen_ops(const bs_nib_fault_ent_t *fe, char *buf, size_t cap) {
    size_t pos = 0u;
    buf[0] = '\0';
    for (uint32_t i = 0u; i < fe->seen_op_count; i++) {
        if (!fe->seen_ops[i]) continue;
        int n = snprintf(buf + pos, cap - pos, "%s%s", pos ? ", " : "", fe->seen_ops[i]);
        if (n > 0 && pos + (size_t)n < cap) pos += (size_t)n;
    }
    if (fe->seen_op_more && pos + 5u < cap) (void)snprintf(buf + pos, cap - pos, ", ...");
}

static void nib_emit_summary_violations(bs_nibbler_t *nib) {
    uint64_t grand = 0ull;
    char line[384];
    for (uint32_t i = 0u; i < nib->fault_count; i++) grand += nib->faults[i].session_seen;
    (void)snprintf(line, sizeof(line), "  Contract Violations (total=%llu):", (unsigned long long)grand);
    nib_write_raw_note(nib, line);
    if (grand == 0ull) {
        nib_write_raw_note(nib, "    (none - 0 contract violations)");
    } else {
        for (uint32_t i = 0u; i < nib->fault_count; i++) {
            const bs_nib_fault_ent_t *fe = &nib->faults[i];
            if (fe->session_seen == 0ull) continue;
            const char *lvl = (fe->level == BS_NIB_LEVEL_ERROR) ? "ERROR" : "WARN ";
            char ops[192];
            nib_fmt_seen_ops(fe, ops, sizeof(ops));
            (void)snprintf(line, sizeof(line), "    [%s] %-14s %-20s : %-8llu [fn: %s]",
                           lvl, fe->domain ? fe->domain : "dom", fe->reason ? fe->reason : "fault",
                           (unsigned long long)fe->session_seen, ops[0] ? ops : "unknown");
            nib_write_raw_note(nib, line);
        }
    }
    if (nib->wd.teardown_any) {
        nib_write_raw_note(nib, "  Teardown Live Slots (still live at destroy):");
        for (uint32_t m = 0u; m < BS_NIBBLER_LEAK_METRICS; m++) {
            if (nib->wd.td_live[m] == 0u) continue;
            (void)snprintf(line, sizeof(line), "    %-10s : live=%u slots=[%u..%u]",
                           bs_nib_metric_name(m), nib->wd.td_live[m],
                           nib->wd.td_first[m], nib->wd.td_last[m]);
            nib_write_raw_note(nib, line);
        }
    }
}

void bs_nib_emit_summary(bs_nibbler_t *nib, uint32_t reason_code) {
    if (!nib || !nib->session_ar) return;
    const bs_nib_watchdog_t *w = &nib->wd;
    uint64_t now_ns = bs_nibbler_now_ns();
    double dur_s = (w->session_start_ns && now_ns >= w->session_start_ns)
                       ? ((double)(now_ns - w->session_start_ns) / 1e9) : 0.0;
    uint64_t frames = (w->has_baseline && w->last_sample_frame >= w->start_frame_n)
                          ? (w->last_sample_frame - w->start_frame_n) : 0ull;
    uint64_t t_pass = (w->has_baseline && w->last_passes_opened >= w->start_passes_opened)
                          ? (w->last_passes_opened - w->start_passes_opened) : 0ull;
    uint64_t t_coal = (w->has_baseline && w->last_passes_coalesced >= w->start_passes_coalesced)
                          ? (w->last_passes_coalesced - w->start_passes_coalesced) : 0ull;
    uint64_t t_draw = (w->has_baseline && w->last_draws_encoded >= w->start_draws_encoded)
                          ? (w->last_draws_encoded - w->start_draws_encoded) : 0ull;
    uint64_t t_std  = (w->has_baseline && w->last_standin_fallbacks >= w->start_standin_fallbacks)
                          ? (w->last_standin_fallbacks - w->start_standin_fallbacks) : 0ull;
    const char *rstr = (reason_code < 4u) ? kSummaryReasons[reason_code] : "end";

    uint64_t ovf = 0ull;
    uint32_t dn  = atomic_load_explicit(&nib->dom_count, memory_order_acquire);
    for (uint32_t i = 0u; i < dn; i++) {
        ovf += atomic_load_explicit(&nib->dom_stats[i].overflow_total, memory_order_relaxed);
    }
    uint64_t st_drops  = atomic_load_explicit(&nib->station_drops, memory_order_relaxed);
    uint64_t cnt_drops = atomic_load_explicit(&nib->counter_drops, memory_order_relaxed);

    char hdr[1152];
    (void)snprintf(hdr, sizeof(hdr),
                   "========================================================================\n"
                   "BS_NIBBLER CAPTURE SESSION SUMMARY (reason=%s, dur=%.1fs, frames=%llu, %ux%u)\n"
                   "  Performance : avg_fps=%.1f  1%%low=%.1f  min_fps=%.1f  peak_frame=%.2fms  peak_gpu=%.2fms\n"
                   "  Peak Memory : gpu=%uMB  rss=%uMB  host=%uMB  peak_live: tex=%u buf=%u smp=%u pso=%u lib=%u heap=%u as=%u iosurf=%u\n"
                   "  Totals      : passes=%llu (coal=%llu)  draws=%llu  standin=%llu\n"
                   "  Ring        : cap=%u  overflows=%llu  station_drops=%llu  counter_drops=%llu",
                   rstr, dur_s, (unsigned long long)frames, w->last_render_w, w->last_render_h,
                   w->last_fps_avg, w->last_fps_1pct_low, w->last_fps_min, w->peak_frame_ms, w->peak_gpu_ms,
                   w->peak_metrics[BS_NIB_METRIC_GPU_MB], w->peak_metrics[BS_NIB_METRIC_RSS_MB],
                   w->peak_metrics[BS_NIB_METRIC_HOST_MB], w->peak_metrics[BS_NIB_METRIC_TEX],
                   w->peak_metrics[BS_NIB_METRIC_BUF], w->peak_metrics[BS_NIB_METRIC_SMP],
                   w->peak_metrics[BS_NIB_METRIC_PSO], w->peak_metrics[BS_NIB_METRIC_LIB],
                   w->peak_metrics[BS_NIB_METRIC_HEAP], w->peak_metrics[BS_NIB_METRIC_AS],
                   w->peak_metrics[BS_NIB_METRIC_IOSURF],
                   (unsigned long long)t_pass, (unsigned long long)t_coal,
                   (unsigned long long)t_draw, (unsigned long long)t_std,
                   (unsigned)BS_NIB_RING_CAP, (unsigned long long)ovf,
                   (unsigned long long)st_drops, (unsigned long long)cnt_drops);
    nib_write_raw_note(nib, hdr);
    nib_emit_summary_stations(nib);
    nib_emit_summary_counters(nib, frames);
    nib_emit_summary_violations(nib);
    nib_write_raw_note(nib, "========================================================================");
    bs_nib_emit_flush_log(nib, 1);
}

int bs_nibbler_archive_get_session_path(const bs_nibbler_t *nib, char *out_path, size_t cap) {
    if (out_path && cap > 0u) out_path[0] = '\0';
    if (!nib || !out_path || cap == 0u) return -1;
    bs_lock_t *lk = (bs_lock_t *)(uintptr_t)&nib->archive_lock;
    bs_lock_lock(lk);
    int has = (nib->session_ar && nib->session_ar_path[0] != '\0') ? 1 : 0;
    if (has) nib_copy_str(out_path, cap, nib->session_ar_path);
    bs_lock_unlock(lk);
    return has ? 0 : -1;
}

static int nib_session_readd_and_commit_locked(bs_nibbler_t *nib, int op_rc) {
    int log_rc = 0;
    if (nib->log_buf && nib->log_len > 0u) {
        log_rc = bs_nibbler_archive_add_bytes(nib->session_ar, "nibble128.log",
                                              nib->log_buf, nib->log_len);
    }
    int crc = bs_nibbler_archive_commit(nib->session_ar);
    if (log_rc == 0 && crc == 0) nib->log_dirty = 0u;
    if (op_rc != 0) return op_rc;
    if (log_rc != 0) return log_rc;
    return crc;
}

int bs_nibbler_archive_write_session_entry(bs_nibbler_t *nib, const char *entry_name,
                                           const void *data, size_t len) {
    if (!nib || !entry_name || entry_name[0] == '\0') return -1;
    bs_lock_lock(&nib->archive_lock);
    if (!nib->session_ar) {
        bs_lock_unlock(&nib->archive_lock);
        return -1;
    }
    bs_nib_archive_drop_tail(nib->session_ar, "nibble128.log");
    int rc = bs_nibbler_archive_add_bytes(nib->session_ar, entry_name, data, len);
    rc = nib_session_readd_and_commit_locked(nib, rc);
    bs_lock_unlock(&nib->archive_lock);
    return rc;
}

int bs_nibbler_archive_ingest_session_dir(bs_nibbler_t *nib, const char *prefix,
                                          const char *src_dir, int delete_src,
                                          char *out_archive_path, size_t out_cap) {
    if (out_archive_path && out_cap > 0u) out_archive_path[0] = '\0';
    if (!nib || !src_dir || src_dir[0] == '\0') return -1;
    bs_lock_lock(&nib->archive_lock);
    if (!nib->session_ar) {
        bs_lock_unlock(&nib->archive_lock);
        return -1;
    }
    bs_nib_archive_drop_tail(nib->session_ar, "nibble128.log");
    int rc = bs_nibbler_archive_ingest_dir(nib->session_ar, prefix, src_dir, delete_src);
    rc = nib_session_readd_and_commit_locked(nib, rc);
    if (rc == 0 && out_archive_path && out_cap > 0u && nib->session_ar_path[0] != '\0') {
        nib_copy_str(out_archive_path, out_cap, nib->session_ar_path);
    }
    bs_lock_unlock(&nib->archive_lock);
    return rc;
}
