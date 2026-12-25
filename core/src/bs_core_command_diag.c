/*
 * Blacksmith/core/src/bs_core_command_diag.c
 * Core Lane 4 (core_command), Layer 4.0a: pure-C23 Metal 4 contract diagnostics,
 * pass-signature mismatch validation, teardown leak auditor, and bit-packed detail
 * decoders emitting directly into libbs_nibbler.a.
 *
 * ZERO Objective-C, ZERO Metal headers, ZERO C++, ZERO bs_core_t, ZERO mutable globals.
 */
#include "bs_core_command_lane.h"
#include "bs_bellows_mem_ops.h"

#include <stdio.h>

enum core_diag_cbkt {
    CORE_DIAG_CBKT_NONE     = 0u,
    CORE_DIAG_CBKT_STALE    = 1u,
    CORE_DIAG_CBKT_OOB      = 2u,
    CORE_DIAG_CBKT_ARGBUF   = 3u,
    CORE_DIAG_CBKT_DROP     = 4u,
    CORE_DIAG_CBKT_MANIFEST = 5u,
    CORE_DIAG_CBKT_UNBOUND  = 6u,
    CORE_DIAG_CBKT_OUTPUT   = 7u
};

static const char *const kTexKindNames[11] = {
    "none", "1D", "1DArray", "2D", "2DArray", "2DMS",
    "Cube", "CubeArray", "3D", "2DMSArray", "TexBuf"
};
static const char *const kTexDtypeNames[4]      = { "any", "float", "uint", "sint" };
static const char *const kUnboundKindNames[3]   = { "buf", "tex", "smp" };
static const char *const kArgbufKindNames[8]    = {
    "buf", "tex", "smp", "raw_u64", "vft", "as", "ift", "tensor"
};
static const char *const kStorageMisuseNames[4] = {
    "memoryless_readback", "memoryless_blit", "memoryless_bind", "not_resident"
};
static const char *const kPassAttNames[11] = {
    "color0", "color1", "color2", "color3", "color4", "color5", "color6", "color7",
    "depth", "stencil", "samples"
};
static const char *const kStageNames[4]   = { "none", "render", "compute", "blit" };
static const char *const kLoadOpNames[4]  = { "dont_care", "load", "clear", "load3" };
static const char *const kStoreOpNames[4] = { "dont_care", "store", "msaa_res", "store_res" };

/* ---- Metal-specific E-core bit-packed detail decoders (called on E-core only via BS_NIB_FMT_CUSTOM) ---- */
static void fmt_mtl_argbuf_stale(uint32_t code, uint32_t d, char *out, size_t cap) {
    (void)code;
    uint32_t kind = (d >> 24) & 0xFFu;
    (void)snprintf(out, cap, "argbuf_kind=%s byte_off=%u",
                   (kind < 8u) ? kArgbufKindNames[kind] : "unknown", d & 0xFFFFFFu);
}

static void fmt_mtl_wrong_tex_kind(uint32_t code, uint32_t d, char *out, size_t cap) {
    (void)code;
    uint32_t got = (d >> 8) & 0xFFu, req = d & 0xFFu;
    (void)snprintf(out, cap, "tex(%u) got=%s req=%s", (d >> 16) & 0xFFFFu,
                   (got < 11u) ? kTexKindNames[got] : "?", (req < 11u) ? kTexKindNames[req] : "?");
}

static void fmt_mtl_wrong_tex_dtype(uint32_t code, uint32_t d, char *out, size_t cap) {
    (void)code;
    uint32_t got = (d >> 8) & 0xFFu, req = d & 0xFFu;
    (void)snprintf(out, cap, "tex(%u) got=%s req=%s", (d >> 16) & 0xFFFFu,
                   (got < 4u) ? kTexDtypeNames[got] : "?", (req < 4u) ? kTexDtypeNames[req] : "?");
}

static void fmt_mtl_pass_pso_mismatch(uint32_t code, uint32_t d, char *out, size_t cap) {
    (void)code;
    uint32_t att = (d >> 24) & 0xFFu;
    (void)snprintf(out, cap, "att=%s pass=%u pso=%u",
                   (att < 11u) ? kPassAttNames[att] : "att", (d >> 12) & 0xFFFu, d & 0xFFFu);
}

static void fmt_mtl_unbound_slot(uint32_t code, uint32_t d, char *out, size_t cap) {
    (void)code;
    uint32_t kind = (d >> 8) & 0xFFu;
    (void)snprintf(out, cap, "%s(%u)", (kind < 3u) ? kUnboundKindNames[kind] : "res", d & 0xFFu);
}

static void fmt_mtl_storage_misuse(uint32_t code, uint32_t d, char *out, size_t cap) {
    (void)code;
    uint32_t kind = (d >> 24) & 0xFFu;
    (void)snprintf(out, cap, "kind=%s slot=%u",
                   (kind < 4u) ? kStorageMisuseNames[kind] : "storage", d & 0xFFFFFFu);
}

static void fmt_mtl_unsynced_hazard(uint32_t code, uint32_t d, char *out, size_t cap) {
    (void)code;
    (void)snprintf(out, cap, "writer=%s reader=%s bind=%u",
                   kStageNames[(d >> 24) & 3u], kStageNames[(d >> 16) & 3u], d & 0xFFFFu);
}

static void fmt_mtl_output_sanity(uint32_t code, uint32_t d, char *out, size_t cap) {
    (void)code;
    uint32_t kind = (d >> 20) & 0xFu;
    (void)snprintf(out, cap, "affected=%u%% type=%s mtl_fmt=%u (%s)",
                   (d >> 24) & 0x7Fu, (kind < 11u) ? kTexKindNames[kind] : "?",
                   (d >> 8) & 0xFFFu, (d & 1u) ? "PRESENT" : "gpu-written");
}

static void fmt_mtl_uninit_res(uint32_t code, uint32_t d, char *out, size_t cap) {
    (void)code;
    (void)snprintf(out, cap, "private_%s bind=%u (never written)",
                   ((d >> 16) & 1u) ? "buf" : "tex", d & 0xFFFFu);
}

static void fmt_mtl_empty_pass(uint32_t code, uint32_t d, char *out, size_t cap) {
    (void)code;
    char c_str[32], d_str[32];
    if ((d >> 13) & 1u) (void)snprintf(c_str, sizeof(c_str), "none");
    else (void)snprintf(c_str, sizeof(c_str), "%s/%s", kLoadOpNames[(d >> 4) & 3u], kStoreOpNames[(d >> 6) & 3u]);
    if (!((d >> 12) & 1u)) (void)snprintf(d_str, sizeof(d_str), "none");
    else (void)snprintf(d_str, sizeof(d_str), "%s/%s", kLoadOpNames[(d >> 8) & 3u], kStoreOpNames[(d >> 10) & 3u]);
    (void)snprintf(out, cap, "c0=%s depth=%s extra=%u (0 draws, no clear/resolve)", c_str, d_str, d & 0xFu);
}

typedef void (*malf_sub_fmt_fn_t)(uint32_t p, char *out, size_t cap);

static void fmt_malf_viewport(uint32_t p, char *out, size_t cap) {
    uint32_t fl = p & 0x1Fu;
    char reasons[96];
    reasons[0] = '\0';
    size_t pos = 0u;
    static const struct { uint32_t bit; const char *tag; } kVpFlags[5] = {
        { 0x01u, "nan_inf" }, { 0x02u, "w<=0" }, { 0x04u, "h<=0" },
        { 0x08u, "znear_oob" }, { 0x10u, "zfar_oob" }
    };
    for (uint32_t i = 0u; i < 5u; i++) {
        if ((fl & kVpFlags[i].bit) != 0u) {
            int n = snprintf(reasons + pos, sizeof(reasons) - pos, "%s%s", pos ? " " : "", kVpFlags[i].tag);
            if (n > 0 && pos + (size_t)n < sizeof(reasons)) pos += (size_t)n;
        }
    }
    uint32_t a10 = (p >> 8) & 0x3FFu, b10 = (p >> 18) & 0x3FFu;
    if ((fl & 0x06u) != 0u) {
        int wi = (p & 0x20u) ? -(int)a10 : (int)a10;
        int hi = (p & 0x40u) ? -(int)b10 : (int)b10;
        (void)snprintf(out, cap, "viewport(%s w=%d h=%d)", reasons[0] ? reasons : "bad", wi, hi);
    } else if ((fl & 0x18u) != 0u) {
        double zn = ((int)a10 - 512) / 100.0, zf = ((int)b10 - 512) / 100.0;
        (void)snprintf(out, cap, "viewport(%s z=[%.2f..%.2f])", reasons[0] ? reasons : "z_oob", zn, zf);
    } else {
        (void)snprintf(out, cap, "viewport(%s)", reasons[0] ? reasons : "bad");
    }
}

static void fmt_malf_bias(uint32_t p, char *o, size_t c)         { (void)snprintf(o, c, "depth_bias(non_finite mask=0x%x)", p & 7u); }
static void fmt_malf_blend(uint32_t p, char *o, size_t c)        { (void)snprintf(o, c, "blend_color(non_finite rgba_mask=0x%x)", p & 0xFu); }
static void fmt_malf_ib_oob(uint32_t p, char *o, size_t c)       { (void)snprintf(o, c, "ib_oob(byte_off=%u)", p); }
static void fmt_malf_zero_buf(uint32_t p, char *o, size_t c)     { (void)p; (void)snprintf(o, c, "buffer(byte_size=0)"); }
static void fmt_malf_zero_tex(uint32_t p, char *o, size_t c)     { (void)snprintf(o, c, "texture(zero_dim %ux%u)", p & 0x3FFFu, (p >> 14) & 0x3FFFu); }
static void fmt_malf_inline_mt(uint32_t p, char *o, size_t c)    { (void)snprintf(o, c, "inline_bytes(empty bind=%u)", p & 0xFFu); }
static void fmt_malf_depth_bounds(uint32_t p, char *o, size_t c) { (void)snprintf(o, c, "depth_bounds(invalid mask=0x%x)", p & 0x1Fu); }
static void fmt_malf_color_map(uint32_t p, char *o, size_t c)      { (void)snprintf(o, c, "color_map(invalid code=0x%x)", p); }
static void fmt_malf_suspend_resume(uint32_t p, char *o, size_t c) { (void)snprintf(o, c, "suspend_resume(rule_code=%u)", p); }
static void fmt_malf_hex(uint32_t p, char *o, size_t c)            { (void)snprintf(o, c, "detail=0x%x", p); }

static const malf_sub_fmt_fn_t kMalfSubFmtFns[11] = {
    fmt_malf_hex, fmt_malf_viewport, fmt_malf_bias, fmt_malf_blend,
    fmt_malf_ib_oob, fmt_malf_zero_buf, fmt_malf_zero_tex, fmt_malf_inline_mt,
    fmt_malf_depth_bounds, fmt_malf_color_map, fmt_malf_suspend_resume
};

static void fmt_mtl_malformed_state(uint32_t code, uint32_t d, char *out, size_t cap) {
    (void)code;
    uint32_t kind = (d >> 28) & 0xFu;
    if (kind > 0u && kind < 11u) kMalfSubFmtFns[kind](d & 0x0FFFFFFFu, out, cap);
    else (void)snprintf(out, cap, "detail=0x%x", d);
}

typedef struct core_fault_desc {
    const char                *reason;
    bs_nibbler_level_t             level;
    uint8_t                    bucket;
    uint8_t                    fmt_kind;
    const char                *detail_tag;
    bs_nibbler_detail_fmt_cb_t custom_fmt;
} core_fault_desc_t;

static const core_fault_desc_t kCoreFaults[BS_CORE_CONTRACT_COUNT] = {
    { "none",              BS_NIB_LEVEL_INFO,  CORE_DIAG_CBKT_NONE,     BS_NIB_FMT_HEX,    NULL,                 NULL }, /* 0 */
    { "stale_buf_slot",    BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_STALE,    BS_NIB_FMT_U32,    "bind_idx",           NULL }, /* 1 */
    { "stale_tex_slot",    BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_STALE,    BS_NIB_FMT_U32,    "bind_idx",           NULL }, /* 2 */
    { "stale_smp_slot",    BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_STALE,    BS_NIB_FMT_U32,    "bind_idx",           NULL }, /* 3 */
    { "stale_res_slot",    BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_STALE,    BS_NIB_FMT_U32,    "bind_idx",           NULL }, /* 4 */
    { "oob_binding",       BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_OOB,      BS_NIB_FMT_U32,    "bind_idx",           NULL }, /* 5 */
    { "argbuf_oob",        BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_ARGBUF,   BS_NIB_FMT_U32,    "byte_off",           NULL }, /* 6 */
    { "argbuf_stale_slot", BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_ARGBUF,   BS_NIB_FMT_CUSTOM, NULL,                 fmt_mtl_argbuf_stale }, /* 7 */
    { "drop_no_pass",      BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_DROP,     BS_NIB_FMT_U32,    "no_pass_work",       NULL }, /* 8 */
    { "drop_bad_ib",       BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_DROP,     BS_NIB_FMT_U32,    "byte_off",           NULL }, /* 9 */
    { "drop_bad_indirect", BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_DROP,     BS_NIB_FMT_U32,    "byte_off",           NULL }, /* 10 */
    { "drop_zero_work",    BS_NIB_LEVEL_WARN,  CORE_DIAG_CBKT_DROP,     BS_NIB_FMT_U32,    "zero_work_arg",      NULL }, /* 11 */
    { "wrong_tex_kind",    BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_MANIFEST, BS_NIB_FMT_CUSTOM, NULL,                 fmt_mtl_wrong_tex_kind }, /* 12 */
    { "unbound_req_slot",  BS_NIB_LEVEL_WARN,  CORE_DIAG_CBKT_UNBOUND,  BS_NIB_FMT_CUSTOM, NULL,                 fmt_mtl_unbound_slot }, /* 13 */
    { "drop_no_pso",       BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_DROP,     BS_NIB_FMT_U32,    "no_pso_fallback",    NULL }, /* 14 */
    { "wrong_tex_dtype",   BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_MANIFEST, BS_NIB_FMT_CUSTOM, NULL,                 fmt_mtl_wrong_tex_dtype }, /* 15 */
    { "pass_pso_mismatch", BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_MANIFEST, BS_NIB_FMT_CUSTOM, NULL,                 fmt_mtl_pass_pso_mismatch }, /* 16 */
    { "malformed_state",   BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_OOB,      BS_NIB_FMT_CUSTOM, NULL,                 fmt_mtl_malformed_state }, /* 17 */
    { "empty_pass",        BS_NIB_LEVEL_WARN,  CORE_DIAG_CBKT_DROP,     BS_NIB_FMT_CUSTOM, NULL,                 fmt_mtl_empty_pass }, /* 18 */
    { "empty_commit",      BS_NIB_LEVEL_WARN,  CORE_DIAG_CBKT_DROP,     BS_NIB_FMT_U32,    "empty_commit_encs",  NULL }, /* 19 */
    { "all_guard_draw",    BS_NIB_LEVEL_WARN,  CORE_DIAG_CBKT_DROP,     BS_NIB_FMT_HEX,    "all_guard_req_mask", NULL }, /* 20 */
    { "uninit_resource",   BS_NIB_LEVEL_WARN,  CORE_DIAG_CBKT_STALE,    BS_NIB_FMT_CUSTOM, NULL,                 fmt_mtl_uninit_res }, /* 21 */
    { "station_lag",       BS_NIB_LEVEL_WARN,  CORE_DIAG_CBKT_NONE,     BS_NIB_FMT_U32,    "dur_us",             NULL }, /* 22 */
    { "pipeline_thrash",   BS_NIB_LEVEL_WARN,  CORE_DIAG_CBKT_NONE,     BS_NIB_FMT_HEX,    NULL,                 NULL }, /* 23 */
    { "leak_growth",       BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_NONE,     BS_NIB_FMT_HEX,    NULL,                 NULL }, /* 24 */
    { "retire_stall",      BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_NONE,     BS_NIB_FMT_HEX,    NULL,                 NULL }, /* 25 */
    { "teardown_leak",     BS_NIB_LEVEL_WARN,  CORE_DIAG_CBKT_NONE,     BS_NIB_FMT_HEX,    NULL,                 NULL }, /* 26 */
    { "cpu_spike",         BS_NIB_LEVEL_WARN,  CORE_DIAG_CBKT_NONE,     BS_NIB_FMT_U32,    "cpu_pct",            NULL }, /* 27 */
    { "storage_misuse",    BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_STALE,    BS_NIB_FMT_CUSTOM, NULL,                 fmt_mtl_storage_misuse }, /* 28 */
    { "unsynced_hazard",   BS_NIB_LEVEL_WARN,  CORE_DIAG_CBKT_MANIFEST, BS_NIB_FMT_CUSTOM, NULL,                 fmt_mtl_unsynced_hazard }, /* 29 */
    { "gpu_fault",         BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_MANIFEST, BS_NIB_FMT_U32,    "mtl_err",            NULL }, /* 30 */
    { "output_nan",        BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_OUTPUT,   BS_NIB_FMT_CUSTOM, NULL,                 fmt_mtl_output_sanity }, /* 31 */
    { "output_inf",        BS_NIB_LEVEL_ERROR, CORE_DIAG_CBKT_OUTPUT,   BS_NIB_FMT_CUSTOM, NULL,                 fmt_mtl_output_sanity }, /* 32 */
    { "output_all_zero",   BS_NIB_LEVEL_WARN,  CORE_DIAG_CBKT_OUTPUT,   BS_NIB_FMT_CUSTOM, NULL,                 fmt_mtl_output_sanity }  /* 33 */
};
static_assert(sizeof(kCoreFaults) / sizeof(kCoreFaults[0]) == BS_CORE_CONTRACT_COUNT,
              "kCoreFaults size mismatch");

bs_nibbler_t *core_cmd_diag_init_nibbler(const core_cmd_diag_nibbler_cfg_t *cfg, uint8_t *out_owns) {
    if (out_owns) *out_owns = 0u;
    if (!cfg) return NULL;

    char gpu_label[128];
    const char *dn = (cfg->device_name && cfg->device_name[0]) ? cfg->device_name : "Apple Silicon GPU";
    (void)snprintf(gpu_label, sizeof(gpu_label), "%s (Metal 4)", dn);

    int has_cap_dir  = (cfg->capture_dir && cfg->capture_dir[0] != '\0') ? 1 : 0;
    int has_cb       = (cfg->cb != NULL) ? 1 : 0;
    int want_capture = (cfg->req_mode == BS_NIBBLER_CAPTURE || has_cap_dir ||
                        has_cb || cfg->strict_core) ? 1 : 0;

    bs_nibbler_t *nib = NULL;
    uint8_t owns = 0u;
    if (cfg->external_nibbler) {
        nib = cfg->external_nibbler;
        bs_nibbler_set_gpu_label(nib, gpu_label);
    } else {
        bs_nibbler_create_desc_t nd;
        (void)bs_mem_zero(NULL, &nd, sizeof(nd));
        nd.mem                    = NULL;
        nd.initial_mode           = BS_NIBBLER_OFF;
        nd.lag_thresh_override_ms = cfg->lag_thresh_override_ms;
        nd.allow_auto_log         = (!has_cap_dir && !has_cb &&
                                     (!want_capture || cfg->req_mode == BS_NIBBLER_CAPTURE)) ? 1u : 0u;
        nd.capture_dir            = cfg->capture_dir;
        nd.data_dir               = cfg->data_dir;
        nd.logs_dir               = cfg->logs_dir;
        nd.home_dir               = cfg->home_dir;
        nd.gpu_label              = gpu_label;
        nd.cb                     = cfg->cb;
        nd.cb_ctx                 = cfg->cb_ctx;
        nib = bs_nibbler_create(&nd);
        if (!nib) return NULL;
        owns = 1u;
    }

    if (want_capture) {
        bs_nibbler_set_mode(nib, BS_NIBBLER_CAPTURE);
        if (bs_nibbler_get_mode(nib) != BS_NIBBLER_CAPTURE) {
            if (owns) bs_nibbler_destroy(nib);
            return NULL;
        }
    } else if (cfg->req_mode == BS_NIBBLER_PROFILE &&
               bs_nibbler_get_mode(nib) == BS_NIBBLER_OFF) {
        bs_nibbler_set_mode(nib, BS_NIBBLER_PROFILE);
    }
    if (out_owns) *out_owns = owns;
    return nib;
}

void core_cmd_diag_destroy_nibbler(bs_nibbler_t *nib, uint8_t owns) {
    if (nib && owns) bs_nibbler_destroy(nib);
}

void core_cmd_diag_fill_stats(bs_nibbler_t *nib, bs_core_stats_t *out_stats) {
    if (!nib || !out_stats) return;
    bs_nibbler_stats_t nst;
    (void)bs_mem_zero(NULL, &nst, sizeof(nst));
    bs_nibbler_get_stats(nib, "core.contract", &nst);
    out_stats->contract_violations        = nst.total_emitted;
    out_stats->contract_stale_res         = nst.bucket_counts[CORE_DIAG_CBKT_STALE];
    out_stats->contract_oob_bind          = nst.bucket_counts[CORE_DIAG_CBKT_OOB];
    out_stats->contract_argbuf_bad        = nst.bucket_counts[CORE_DIAG_CBKT_ARGBUF];
    out_stats->contract_drops             = nst.bucket_counts[CORE_DIAG_CBKT_DROP];
    out_stats->contract_manifest_mismatch = nst.bucket_counts[CORE_DIAG_CBKT_MANIFEST];
    out_stats->contract_unbound_slots     = nst.bucket_counts[CORE_DIAG_CBKT_UNBOUND];
    out_stats->contract_station_lag       = nst.station_lags + nst.thrash_alerts;
    out_stats->contract_leaks             = nst.leak_alerts;
}

BS_NIBBLE_COLD_ATTR
void core_cmd_diag_report(bs_nibbler_t *nib, uint64_t *viol_cnt,
                          uint32_t code, uint32_t slot, uint32_t gen,
                          uint32_t detail_u, const char *op) {
    if (!nib || bs_nibbler_get_mode(nib) != BS_NIBBLER_CAPTURE ||
        code == BS_CORE_CONTRACT_NONE || code >= BS_CORE_CONTRACT_COUNT) {
        return;
    }
    if (viol_cnt) (*viol_cnt)++;
    const core_fault_desc_t *fd = &kCoreFaults[code];
    if (fd->custom_fmt) {
        bs_nibbler_fault_custom(nib, "core.contract", fd->level, fd->bucket, code,
                                fd->reason, op, slot, gen, fd->custom_fmt, detail_u);
    } else {
        bs_nibbler_fault_ex(nib, "core.contract", fd->level, fd->bucket, code,
                            fd->reason, op, slot, gen, fd->fmt_kind, fd->detail_tag, detail_u);
    }
}

BS_NIBBLE_COLD_ATTR
void core_cmd_diag_report_manifest_fail(bs_nibbler_t *nib, uint64_t *viol_cnt,
                                        const bs_core_pso_manifest_t *mf,
                                        const core_cmd_manifest_diff_t *diff,
                                        uint32_t pso_slot, uint32_t pso_gen,
                                        const char *op) {
    if (!nib || !diff) return;
    uint32_t nch = (diff->tex_chunks <= CORE_SH_MANIFEST_TEX_CHUNKS)
                       ? diff->tex_chunks : CORE_SH_MANIFEST_TEX_CHUNKS;
    for (uint32_t ch = 0u; ch < nch; ch++) {
        uint32_t base = ch * 32u;
        uint32_t mm = diff->tex_mismatch[ch];
        while (mm != 0u && mf && diff->bound_tk) {
            uint32_t lo = (uint32_t)__builtin_ctz(mm);
            mm &= (mm - 1u);
            uint32_t got = (uint32_t)bs_nibble128_get(&diff->bound_tk[ch], lo);
            uint32_t req = (uint32_t)bs_nibble128_get(&mf->req_tk[ch], lo);
            core_cmd_diag_report(nib, viol_cnt, BS_CORE_CONTRACT_WRONG_TEX_KIND,
                                 pso_slot, pso_gen, ((base + lo) << 16) | (got << 8) | req, op);
        }
        uint32_t dmm = diff->dtype_mismatch[ch];
        while (dmm != 0u && mf && diff->bound_dt) {
            uint32_t lo = (uint32_t)__builtin_ctz(dmm);
            dmm &= (dmm - 1u);
            uint32_t got = (uint32_t)bs_nibble2b64_get(&diff->bound_dt[ch], lo);
            uint32_t req = (uint32_t)bs_nibble2b64_get(&mf->req_dt[ch], lo);
            core_cmd_diag_report(nib, viol_cnt, BS_CORE_CONTRACT_WRONG_TEX_DTYPE,
                                 pso_slot, pso_gen, ((base + lo) << 16) | (got << 8) | req, op);
        }
        uint32_t mt = diff->miss_tex[ch];
        while (mt != 0u) {
            uint32_t lo = (uint32_t)__builtin_ctz(mt);
            mt &= (mt - 1u);
            core_cmd_diag_report(nib, viol_cnt, BS_CORE_CONTRACT_UNBOUND_SLOT,
                                 pso_slot, pso_gen, (1u << 8) | (base + lo), op);
        }
    }
    uint32_t miss_buf = diff->miss_buf_mask;
    while (miss_buf != 0u) {
        uint32_t idx = (uint32_t)__builtin_ctz(miss_buf);
        miss_buf &= (miss_buf - 1u);
        core_cmd_diag_report(nib, viol_cnt, BS_CORE_CONTRACT_UNBOUND_SLOT, pso_slot, pso_gen, idx, op);
    }
    uint32_t miss_smp = diff->miss_smp_mask;
    while (miss_smp != 0u) {
        uint32_t idx = (uint32_t)__builtin_ctz(miss_smp);
        miss_smp &= (miss_smp - 1u);
        core_cmd_diag_report(nib, viol_cnt, BS_CORE_CONTRACT_UNBOUND_SLOT, pso_slot, pso_gen, (2u << 8) | idx, op);
    }
    if (diff->all_guard && mf) {
        uint32_t tex_any = mf->req_tex_mask[0] | mf->req_tex_mask[1] |
                           mf->req_tex_mask[2] | mf->req_tex_mask[3];
        core_cmd_diag_report(nib, viol_cnt, BS_CORE_CONTRACT_ALL_GUARD_DRAW,
                             pso_slot, pso_gen, tex_any | mf->req_buf_mask, op);
    }
}

BS_NIBBLE_COLD_ATTR
int core_cmd_diag_check_pass_sig_cold(bs_nibbler_t *nib, uint64_t *viol_cnt,
                                      const bs_pass_sig_t *pass_sig,
                                      const bs_pass_sig_t *pso_sig,
                                      uint32_t pso_slot, uint32_t pso_gen,
                                      const char *op) {
    if (!nib || !pass_sig || !pso_sig || !pass_sig->valid || !pso_sig->valid) return 0;
    int bad = 0;
    if (pso_sig->sample_count != pass_sig->sample_count) {
        uint32_t det = (10u << 24) | ((uint32_t)(pass_sig->sample_count & 0xFFFu) << 12) |
                       (uint32_t)(pso_sig->sample_count & 0xFFFu);
        core_cmd_diag_report(nib, viol_cnt, BS_CORE_CONTRACT_PASS_PSO_MISMATCH, pso_slot, pso_gen, det, op);
        bad = 1;
    }
    if (!pso_sig->no_rast) {
        for (uint32_t i = 0u; i < BS_CORE_MAX_COLOR_ATTS; i++) {
            if (pass_sig->color_fmts[i] != pso_sig->color_fmts[i]) {
                uint32_t det = (i << 24) | ((uint32_t)(pass_sig->color_fmts[i] & 0xFFFu) << 12) |
                               (uint32_t)(pso_sig->color_fmts[i] & 0xFFFu);
                core_cmd_diag_report(nib, viol_cnt, BS_CORE_CONTRACT_PASS_PSO_MISMATCH, pso_slot, pso_gen, det, op);
                bad = 1;
            }
        }
    }
    if (pso_sig->depth_fmt != 0u && pass_sig->depth_fmt != pso_sig->depth_fmt) {
        uint32_t det = (8u << 24) | ((uint32_t)(pass_sig->depth_fmt & 0xFFFu) << 12) |
                       (uint32_t)(pso_sig->depth_fmt & 0xFFFu);
        core_cmd_diag_report(nib, viol_cnt, BS_CORE_CONTRACT_PASS_PSO_MISMATCH, pso_slot, pso_gen, det, op);
        bad = 1;
    }
    if (pso_sig->stencil_fmt != 0u && pass_sig->stencil_fmt != pso_sig->stencil_fmt) {
        uint32_t det = (9u << 24) | ((uint32_t)(pass_sig->stencil_fmt & 0xFFFu) << 12) |
                       (uint32_t)(pso_sig->stencil_fmt & 0xFFFu);
        core_cmd_diag_report(nib, viol_cnt, BS_CORE_CONTRACT_PASS_PSO_MISMATCH, pso_slot, pso_gen, det, op);
        bad = 1;
    }
    return bad;
}

static void core_merge_slot_range(uint32_t f, uint32_t l, uint32_t *out_f, uint32_t *out_l) {
    if (f == 0u) return;
    if (*out_f == 0u || f < *out_f) *out_f = f;
    if (l > *out_l) *out_l = l;
}

BS_NIBBLE_COLD_ATTR
void core_cmd_diag_audit_teardown(bs_nibbler_t *nib, const core_cmd_teardown_health_t *th) {
    if (!nib || bs_nibbler_get_mode(nib) != BS_NIBBLER_CAPTURE || !th) return;
    static const struct { uint8_t metric_id; uint8_t kind; } kTeardownAudit[7] = {
        { BS_NIB_METRIC_TEX,  BS_CORE_SLOT_TEXTURE },
        { BS_NIB_METRIC_BUF,  BS_CORE_SLOT_BUFFER },
        { BS_NIB_METRIC_SMP,  BS_CORE_SLOT_SAMPLER },
        { BS_NIB_METRIC_PSO,  BS_CORE_SLOT_PSO },
        { BS_NIB_METRIC_LIB,  BS_CORE_SLOT_LIBRARY },
        { BS_NIB_METRIC_HEAP, BS_CORE_SLOT_HEAP },
        { BS_NIB_METRIC_AS,   BS_CORE_SLOT_ACCEL_STRUCT }
    };
    uint32_t pso_sum = th->live_by_kind[BS_CORE_SLOT_PSO] + th->live_by_kind[BS_CORE_SLOT_COMPUTE_PSO] +
                       th->live_by_kind[BS_CORE_SLOT_TILE_PSO] + th->live_by_kind[BS_CORE_SLOT_ML_PSO];
    for (uint32_t i = 0u; i < 7u; i++) {
        uint32_t kind  = kTeardownAudit[i].kind;
        uint32_t cnt   = (kTeardownAudit[i].metric_id == BS_NIB_METRIC_PSO) ? pso_sum : th->live_by_kind[kind];
        uint32_t first = th->first_slot[kind];
        uint32_t last  = th->last_slot[kind];
        if (kTeardownAudit[i].metric_id == BS_NIB_METRIC_PSO) {
            core_merge_slot_range(th->first_slot[BS_CORE_SLOT_COMPUTE_PSO],
                                  th->last_slot[BS_CORE_SLOT_COMPUTE_PSO], &first, &last);
        }
        if (cnt > 0u) {
            bs_nibbler_emit_teardown_leak(nib, "core.contract",
                                          kTeardownAudit[i].metric_id, cnt, first, last);
        }
    }
    bs_nibbler_request_summary(nib, BS_NIB_SUMMARY_TEARDOWN);
}

BS_NIBBLE_COLD_ATTR
void core_cmd_diag_flush_enc_counters(bs_nibbler_t *nib, const core_cmd_enc_counters_t *cur,
                                      core_cmd_enc_counters_t *prev) {
    if (!nib || !cur || !prev || bs_nibbler_get_mode(nib) != BS_NIBBLER_CAPTURE) return;
    static const struct { const char *name; size_t off; } kEncCnts[15] = {
        { "arg_writes",         offsetof(core_cmd_enc_counters_t, arg_writes) },
        { "arg_skips",          offsetof(core_cmd_enc_counters_t, arg_skips) },
        { "state_skips",        offsetof(core_cmd_enc_counters_t, state_skips) },
        { "barriers_frag",      offsetof(core_cmd_enc_counters_t, barriers_frag) },
        { "barriers_vtx",       offsetof(core_cmd_enc_counters_t, barriers_vtx) },
        { "barriers_comp",      offsetof(core_cmd_enc_counters_t, barriers_comp) },
        { "barriers_intra",     offsetof(core_cmd_enc_counters_t, barriers_intra) },
        { "blit_encs",          offsetof(core_cmd_enc_counters_t, blit_encs) },
        { "comp_encs",          offsetof(core_cmd_enc_counters_t, comp_encs) },
        { "blit_range_flushes", offsetof(core_cmd_enc_counters_t, blit_range_flushes) },
        { "comp_ops",           offsetof(core_cmd_enc_counters_t, comp_ops) },
        { "icb_hits",           offsetof(core_cmd_enc_counters_t, icb_hits) },
        { "icb_misses",         offsetof(core_cmd_enc_counters_t, icb_misses) },
        { "argbuf_batches",     offsetof(core_cmd_enc_counters_t, argbuf_batches) },
        { "argbuf_entries",     offsetof(core_cmd_enc_counters_t, argbuf_entries) }
    };
    const uint8_t *cb = (const uint8_t *)cur;
    uint8_t *pb       = (uint8_t *)prev;
    for (uint32_t i = 0u; i < 15u; i++) {
        uint64_t cv = 0ull, pv = 0ull;
        (void)bs_mem_copy(NULL, &cv, sizeof(cv), cb + kEncCnts[i].off, sizeof(cv));
        (void)bs_mem_copy(NULL, &pv, sizeof(pv), pb + kEncCnts[i].off, sizeof(pv));
        if (cv > pv) {
            bs_nibbler_add_counter(nib, "core.command", kEncCnts[i].name, cv - pv);
            (void)bs_mem_copy(NULL, pb + kEncCnts[i].off, sizeof(cv), &cv, sizeof(cv));
        }
    }
}
