/*
 * Blacksmith/core/src/bs_core.m
 * Plain Objective-C MRC (-std=c23 -fno-objc-arc) Metal 4 composition lifecycle for
 * Blacksmith Core Lanes 1-6 (core_sync, core_resource, core_shader, core_command,
 * core_polish, core_display). Zero C++, zero ARC, zero legacy HAL/slot/bs_mem shims.
 */
#include "bs_core.h"
#include "bs_core_sync_lane.h"
#include "bs_core_resource_lane.h"
#include "bs_core_shader_lane.h"
#include "bs_core_command_lane.h"
#include "bs_core_polish_lane.h"
#include "bs_core_display_lane.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "bs_bellows_lock.h"

#define BS_CORE_PATH_MAX 1024u

typedef struct bs_core_cfg {
    const char *pso_cache_path;
    char        pso_cache_path_store[BS_CORE_PATH_MAX];
    uint32_t    pso_cache_epoch;
    const char *capture_dir;
    const char *data_dir;
    const char *logs_dir;
    const char *home_dir;
    const char *snap_path;
    uint64_t    snap_frame;
    uint64_t    pass_timing_frame;
    uint32_t    nibbler_lag_thresh_ms;
    uint8_t     no_specialize;
    uint8_t     no_inc_flush;
    uint8_t     pso_stats;
    uint8_t     pso_timing;
    uint8_t     no_icb;
    uint8_t     strict_comp_barriers;
    uint8_t     enc_stats_enable;
    uint8_t     pass_timing_enable;
    uint8_t     prof_precise;
    uint8_t     commit_feedback;
    uint8_t     strict_core;
    uint8_t     pso_cache_path_too_long;
} bs_core_cfg_t;

struct bs_core {
    bs_core_done_cb_t    done_cb;
    void                *done_ctx;
    bs_core_fault_cb_t   fault_cb;
    void                *fault_ctx;
    bs_core_present_cb_t present_cb;
    void                *present_ctx;

    bs_lock_t            caps_lock;
    bs_core_caps_t       caps;
    bs_core_cfg_t        cfg;

    id<MTLDevice>        device;
    id<MTL4CommandQueue> queue;
    bs_lock_t       queue_lock;

    bs_core_cmd_enc_t   *primary_enc;
    volatile int         stop_requested;
    bs_core_stats_t      stats;

    bs_mem_t            *host_mem;
    bs_nibbler_t        *nibbler;
    uint8_t              owns_nibbler;
    bs_core_sync_t      *sync;
    bs_core_res_t       *res;
    bs_core_shader_t    *shader;
    bs_core_cmd_t       *cmd;
    bs_core_polish_t    *polish;
    bs_core_display_t   *display;
};

static const char *bs_core_env_str(const char *primary, const char *legacy) {
    const char *v = primary ? bs_os_getenv(primary) : NULL;
    if (!v && legacy) v = bs_os_getenv(legacy);
    return v;
}

static uint8_t bs_core_env_nonzero(const char *primary, const char *legacy) {
    const char *v = bs_core_env_str(primary, legacy);
    return (v != NULL && v[0] != '\0' && v[0] != '0') ? 1u : 0u;
}

static uint8_t bs_core_env_present(const char *primary, const char *legacy) {
    return (bs_core_env_str(primary, legacy) != NULL) ? 1u : 0u;
}

static uint8_t bs_core_env_eq1(const char *primary, const char *legacy) {
    const char *v = bs_core_env_str(primary, legacy);
    return (v != NULL && v[0] == '1') ? 1u : 0u;
}

static void core_adopt_pso_cache_path(bs_core_t *c, const bs_core_create_info_t *info) {
    c->cfg.pso_cache_epoch = info ? info->pso_cache_epoch : 0u;
    const char *src = NULL;
    if (info && info->pso_cache_path && info->pso_cache_path[0]) {
        src = info->pso_cache_path;
    } else {
        src = bs_core_env_str("BS_CORE_PSO_CACHE_PATH", "MTLF_CORE_PSO_CACHE_PATH");
        if (!src || !src[0]) return;
    }
    size_t len = strlen(src);
    if (len >= sizeof(c->cfg.pso_cache_path_store)) {
        c->cfg.pso_cache_path_too_long = 1u;
        return;
    }
    (void)bs_mem_copy(c->host_mem, c->cfg.pso_cache_path_store,
                      sizeof(c->cfg.pso_cache_path_store), src, len + 1u);
    c->cfg.pso_cache_path = c->cfg.pso_cache_path_store;
}

typedef uint8_t (*bs_core_flag_fn_t)(const char *, const char *);

typedef struct bs_core_str_spec {
    const char *primary;
    const char *legacy;
    size_t      off;
} bs_core_str_spec_t;

typedef struct bs_core_flag_spec {
    const char       *primary;
    const char       *legacy;
    bs_core_flag_fn_t parse;
    size_t            off;
} bs_core_flag_spec_t;

static void bs_core_load_config(bs_core_t *c, const bs_core_create_info_t *info) {
    static const bs_core_str_spec_t kStrSpecs[] = {
        { "BS_NIBBLER_DIR",    "BS_CAPTURE_DIR",      offsetof(bs_core_cfg_t, capture_dir) },
        { "BS_DATA_DIR",       "BLACKSMITH_DATA_DIR", offsetof(bs_core_cfg_t, data_dir)    },
        { "BLACKSMITH_LOGS_DIR", NULL,                offsetof(bs_core_cfg_t, logs_dir)    },
        { "HOME",              NULL,                  offsetof(bs_core_cfg_t, home_dir)    },
        { "BS_CORE_SNAP_PATH", "MTLF_CORE_SNAP_PATH", offsetof(bs_core_cfg_t, snap_path)   },
    };
    static const bs_core_flag_spec_t kFlagSpecs[] = {
        { "BS_CORE_NO_SPECIALIZE",        "MTLF_CORE_NO_SPECIALIZE",        bs_core_env_nonzero, offsetof(bs_core_cfg_t, no_specialize)        },
        { "BS_CORE_NO_PSO_INC_FLUSH",     "MTLF_CORE_NO_PSO_INC_FLUSH",     bs_core_env_nonzero, offsetof(bs_core_cfg_t, no_inc_flush)         },
        { "BS_CORE_PSO_STATS",            "MTLF_CORE_PSO_STATS",            bs_core_env_nonzero, offsetof(bs_core_cfg_t, pso_stats)            },
        { "BS_CORE_PSO_TIMING",           "MTLF_CORE_PSO_TIMING",           bs_core_env_nonzero, offsetof(bs_core_cfg_t, pso_timing)           },
        { "BS_CORE_NO_ICB",               "MTLF_CORE_NO_ICB",               bs_core_env_present, offsetof(bs_core_cfg_t, no_icb)               },
        { "BS_CORE_STRICT_COMP_BARRIERS", "MTLF_CORE_STRICT_COMP_BARRIERS", bs_core_env_eq1,     offsetof(bs_core_cfg_t, strict_comp_barriers) },
        { "BS_CORE_ENC_STATS",            "MTLF_CORE_ENC_STATS",            bs_core_env_present, offsetof(bs_core_cfg_t, enc_stats_enable)     },
        { "BS_CORE_PASS_TIMING",          "MTLF_CORE_PASS_TIMING",          bs_core_env_present, offsetof(bs_core_cfg_t, pass_timing_enable)   },
        { "BS_CORE_PROF_PRECISE",         "MTLF_CORE_PROF_PRECISE",         bs_core_env_eq1,     offsetof(bs_core_cfg_t, prof_precise)         },
        { "BS_CORE_COMMIT_FEEDBACK",      "MTLF_CORE_COMMIT_FEEDBACK",      bs_core_env_eq1,     offsetof(bs_core_cfg_t, commit_feedback)      },
        { "BS_CORE_STRICT",               NULL,                             bs_core_env_eq1,     offsetof(bs_core_cfg_t, strict_core)          },
    };

    (void)bs_mem_zero(c->host_mem, &c->cfg, sizeof(c->cfg));
    core_adopt_pso_cache_path(c, info);
    uint8_t *cfg_bytes = (uint8_t *)&c->cfg;
    for (size_t i = 0u; i < sizeof(kStrSpecs) / sizeof(kStrSpecs[0]); i++) {
        const char *val = bs_core_env_str(kStrSpecs[i].primary, kStrSpecs[i].legacy);
        (void)bs_mem_copy(NULL, cfg_bytes + kStrSpecs[i].off, sizeof(val), &val, sizeof(val));
    }
    for (size_t i = 0u; i < sizeof(kFlagSpecs) / sizeof(kFlagSpecs[0]); i++) {
        cfg_bytes[kFlagSpecs[i].off] = kFlagSpecs[i].parse(kFlagSpecs[i].primary,
                                                           kFlagSpecs[i].legacy);
    }

    const char *lag_s = bs_core_env_str("BS_NIBBLER_LAG_THRESH_MS", NULL);
    c->cfg.nibbler_lag_thresh_ms = (lag_s && lag_s[0]) ? (uint32_t)strtoul(lag_s, NULL, 10) : 0u;

    const char *sf = bs_core_env_str("BS_CORE_SNAP_FRAME", "MTLF_CORE_SNAP_FRAME");
    c->cfg.snap_frame = (sf && sf[0]) ? strtoull(sf, NULL, 10) : 300ull;
    const char *tf = bs_core_env_str("BS_CORE_PASS_TIMING_FRAME", "MTLF_CORE_PASS_TIMING_FRAME");
    uint64_t def_pt_frame = (c->cfg.capture_dir && c->cfg.capture_dir[0]) ? 250ull : 200ull;
    c->cfg.pass_timing_frame = (tf && tf[0]) ? strtoull(tf, NULL, 10) : def_pt_frame;
    if (c->cfg.pass_timing_frame == 0ull) c->cfg.pass_timing_frame = 1ull;
}

static void populate_caps(bs_core_t *c) {
    if (!c || !c->res) return;
    uint32_t fx_flags = 0u;
    core_polish_populate_caps(c->device, &fx_flags);
    core_resource_or_cap_flags(c->res, fx_flags);
    bs_core_resource_get_contract_v1()->get_caps(c->res, &c->caps);
}

static int core_init_nibbler(bs_core_t *c, const bs_core_create_info_t *info) {
    if (!c) return BS_CORE_ERR_INVALID;
    c->nibbler      = NULL;
    c->owns_nibbler = 0u;
    core_cmd_diag_nibbler_cfg_t ncfg;
    (void)bs_mem_zero(NULL, &ncfg, sizeof(ncfg));
    ncfg.external_nibbler       = info ? info->nibbler : NULL;
    ncfg.device_name            = (c->device && c->device.name) ? c->device.name.UTF8String : NULL;
    ncfg.capture_dir            = c->cfg.capture_dir;
    ncfg.data_dir               = c->cfg.data_dir;
    ncfg.logs_dir               = c->cfg.logs_dir;
    ncfg.home_dir               = c->cfg.home_dir;
    ncfg.req_mode               = info ? info->nibbler_mode : 0u;
    ncfg.lag_thresh_override_ms = c->cfg.nibbler_lag_thresh_ms;
    ncfg.strict_core            = c->cfg.strict_core;
    ncfg.cb                     = info ? info->contract_cb : NULL;
    ncfg.cb_ctx                 = info ? info->contract_ctx : NULL;
    c->nibbler = core_cmd_diag_init_nibbler(&ncfg, &c->owns_nibbler);
    return c->nibbler ? BS_CORE_OK : BS_CORE_ERR_DEVICE;
}

static void core_destroy_nibbler(bs_core_t *c) {
    if (!c) return;
    bs_nibbler_t *nib = c->nibbler;
    uint8_t owns      = c->owns_nibbler;
    c->nibbler        = NULL;
    c->owns_nibbler   = 0u;
    core_cmd_diag_destroy_nibbler(nib, owns);
}

static uint64_t core_host_mem_bytes_cb(void *ctx) {
    const bs_mem_t *mem = (const bs_mem_t *)ctx;
    if (!mem) return 0ull;
    bs_mem_host_stats_t hs;
    bs_mem_host_get_stats(mem, &hs);
    return hs.host_bytes_live;
}

static int core_init_cmd_lane(bs_core_t *c) {
    core_cmd_cfg_t cmd_cfg;
    (void)bs_mem_zero(NULL, &cmd_cfg, sizeof(cmd_cfg));
    cmd_cfg.cap_flags              = c->caps.flags;
    cmd_cfg.hw_scope               = c->caps.hw_scope;
    cmd_cfg.enc_stats_enable       = c->cfg.enc_stats_enable;
    cmd_cfg.pass_timing_enable     = c->cfg.pass_timing_enable;
    cmd_cfg.prof_precise           = c->cfg.prof_precise;
    cmd_cfg.pass_timing_frame      = c->cfg.pass_timing_frame;
    cmd_cfg.capture_dir            = c->cfg.capture_dir;
    cmd_cfg.no_icb                 = c->cfg.no_icb;
    cmd_cfg.strict_comp_barriers   = c->cfg.strict_comp_barriers;
    cmd_cfg.commit_feedback        = c->cfg.commit_feedback;
    cmd_cfg.stop_flag              = &c->stop_requested;
    cmd_cfg.queue_lock             = &c->queue_lock;
    cmd_cfg.done_cb                = c->done_cb;
    cmd_cfg.done_ctx               = c->done_ctx;
    cmd_cfg.fault_cb               = c->fault_cb;
    cmd_cfg.fault_ctx              = c->fault_ctx;
    cmd_cfg.stat_draws_encoded     = &c->stats.draws_encoded;
    cmd_cfg.stat_passes_opened     = &c->stats.passes_opened;
    cmd_cfg.stat_passes_coalesced  = &c->stats.passes_coalesced;
    cmd_cfg.stat_drops_no_pso      = &c->stats.draws_dropped_no_pso;
    cmd_cfg.stat_drops_no_cpso     = &c->stats.dispatches_dropped_no_cpso;
    cmd_cfg.stat_standin_fallbacks = &c->stats.standin_fallbacks;
    cmd_cfg.stat_last_done_n       = &c->stats.last_done_n;
    c->cmd = core_cmd_create(c->device, c->queue, c->sync, c->res, c->shader,
                             c->nibbler, &cmd_cfg, NULL);
    if (!c->cmd) return BS_CORE_ERR_DEVICE;
    uint32_t enc_stats = (c->cfg.enc_stats_enable ||
                          bs_core_env_present("BS_CORE_ENC_STATS", "MTLF_CORE_ENC_STATS")) ? 1u : 0u;
    c->primary_enc = core_cmd_enc_create(c->cmd, enc_stats);
    if (!c->primary_enc) return BS_CORE_ERR_DEVICE;
    core_cmd_set_primary_enc(c->cmd, c->primary_enc);
    return BS_CORE_OK;
}

static int core_init_display_lane(bs_core_t *c, const bs_core_create_info_t *info) {
    core_display_cfg_t dcfg;
    (void)bs_mem_zero(NULL, &dcfg, sizeof(dcfg));
    dcfg.metal_layer               = info ? info->metal_layer               : NULL;
    dcfg.overlay_metal_layer       = info ? info->overlay_metal_layer       : NULL;
    dcfg.disable_vsync             = info ? info->disable_vsync             : 0u;
    dcfg.max_present_hz            = info ? info->max_present_hz            : 0u;
    dcfg.overlay_max_hz            = info ? info->overlay_max_hz            : 60u;
    dcfg.commit_feedback           = c->cfg.commit_feedback;
    dcfg.snap_path                 = c->cfg.snap_path;
    dcfg.snap_frame                = c->cfg.snap_frame;
    dcfg.stop_flag                 = &c->stop_requested;
    dcfg.queue_lock                = &c->queue_lock;
    dcfg.done_cb                   = c->done_cb;
    dcfg.done_ctx                  = c->done_ctx;
    dcfg.fault_cb                  = c->fault_cb;
    dcfg.fault_ctx                 = c->fault_ctx;
    dcfg.present_cb                = c->present_cb;
    dcfg.present_ctx               = c->present_ctx;
    dcfg.present_surface_cb        = info ? info->present_surface_cb        : NULL;
    dcfg.present_surface_ctx       = info ? info->present_surface_ctx       : NULL;
    dcfg.overlay_needs_present_cb  = info ? info->overlay_needs_present_cb  : NULL;
    dcfg.overlay_needs_present_ctx = info ? info->overlay_needs_present_ctx : NULL;
    dcfg.overlay_set_visible_cb    = info ? info->overlay_set_visible_cb    : NULL;
    dcfg.overlay_set_visible_ctx   = info ? info->overlay_set_visible_ctx   : NULL;
    dcfg.host_mem_bytes_cb         = core_host_mem_bytes_cb;
    dcfg.host_mem_bytes_ctx        = c->host_mem;
    dcfg.stat_present_flips        = &c->stats.present_flips;
    dcfg.stat_present_copies       = &c->stats.present_copies;
    dcfg.stat_frames_committed     = &c->stats.frames_committed;
    dcfg.stat_overlay_presents     = &c->stats.overlay_presents;
    dcfg.stat_last_done_n          = &c->stats.last_done_n;
    dcfg.stat_passes_opened        = &c->stats.passes_opened;
    dcfg.stat_passes_coalesced     = &c->stats.passes_coalesced;
    dcfg.stat_draws_encoded        = &c->stats.draws_encoded;
    dcfg.stat_standin_fallbacks    = &c->stats.standin_fallbacks;
    c->display = core_display_create(c->device, c->queue, c->sync, c->res, c->shader,
                                     c->cmd, c->nibbler, &dcfg);
    if (!c->display) return BS_CORE_ERR_DEVICE;
    core_cmd_drawable_ops_t dops = core_display_cmd_drawable_ops(c->display);
    core_cmd_set_drawable_ops(c->cmd, &dops);
    return BS_CORE_OK;
}

static void core_sparse_post_cb(void *ctx) {
    bs_core_t *c = (bs_core_t *)ctx;
    if (c && c->cmd) core_cmd_enc_note_resource_state(core_cmd_primary_enc(c->cmd));
}

static void core_res_zero_dim_cb(void *ctx, int is_tex, uint32_t w, uint32_t h, const char *op) {
    bs_core_t *c = (bs_core_t *)ctx;
    if (!c) return;
    uint32_t det = is_tex
        ? BS_CORE_MALF_DETAIL(BS_CORE_MALF_ZERO_TEX, (w & 0x3FFFu) | ((h & 0x3FFFu) << 14))
        : BS_CORE_MALF_DETAIL(BS_CORE_MALF_ZERO_BUF, 0u);
    core_cmd_diag_report(c->nibbler, NULL, BS_CORE_CONTRACT_MALFORMED_STATE, 0u, 0u, det, op);
}

static void core_audit_teardown(bs_core_t *c) {
    if (!c || !c->nibbler || bs_nibbler_get_mode(c->nibbler) != BS_NIBBLER_CAPTURE) return;
    if (c->res) core_resource_reap_retired(c->res, UINT64_MAX);
    core_cmd_teardown_health_t th;
    (void)bs_mem_zero(NULL, &th, sizeof(th));
    if (c->res) {
        bs_core_res_health_t rh;
        core_resource_get_health(c->res, &rh);
        for (uint32_t i = 0u; i < 20u; i++) th.live_by_kind[i] = rh.live_by_kind[i];
        core_resource_scan_live_ranges(c->res, th.first_slot, th.last_slot);
    }
    core_cmd_diag_audit_teardown(c->nibbler, &th);
    bs_core_flush_contracts(c);
}

bs_core_t *bs_core_create(const bs_core_create_info_t *info) {
    bs_core_t *c = (bs_core_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*c));
    if (!c) return NULL;
    c->caps_lock  = (bs_lock_t)BS_LOCK_INIT;
    c->queue_lock = (bs_lock_t)BS_LOCK_INIT;
    c->host_mem   = bs_mem_host_ctx_create();
    if (!c->host_mem) {
        bs_core_destroy(c);
        return NULL;
    }

    bs_core_load_config(c, info);
    if (info) {
        c->done_cb     = info->done_cb;
        c->done_ctx    = info->done_ctx;
        c->fault_cb    = info->fault_cb;
        c->fault_ctx   = info->fault_ctx;
        c->present_cb  = info->present_cb;
        c->present_ctx = info->present_ctx;
    }

    @autoreleasepool {
        c->device = MTLCreateSystemDefaultDevice();
        if (!c->device) {
            bs_core_destroy(c);
            return NULL;
        }
        c->queue = [c->device newMTL4CommandQueue];
        if (!c->queue) {
            bs_core_destroy(c);
            return NULL;
        }
        if (core_init_nibbler(c, info) != BS_CORE_OK) {
            bs_core_destroy(c);
            return NULL;
        }
        if (c->cfg.pso_cache_path_too_long) {
            bs_nibbler_fault(c->nibbler, "core.runtime", BS_NIB_LEVEL_WARN,
                             "pso_cache_path_too_long", __func__, 0u, 0u,
                             BS_NIB_FMT_U32, "max_bytes", BS_CORE_PATH_MAX);
        }
        c->sync = core_sync_create(c->device, c->nibbler, c->done_cb, c->done_ctx);
        c->res  = c->sync ? core_resource_create(c->device, c->queue, c->sync, c->nibbler) : NULL;
        if (c->res) {
            populate_caps(c);
            if (info && info->uma_pool_base && info->uma_pool_bytes > 0u) {
                bs_core_resource_get_contract_v1()->set_uma_pool(c->res, info->uma_pool_base,
                                                                 info->uma_pool_bytes);
            }
        }
        core_shader_cfg_t sh_cfg = {
            c->cfg.pso_cache_path, c->cfg.pso_cache_epoch,
            c->cfg.no_specialize, c->cfg.pso_timing,
            c->cfg.no_inc_flush, c->cfg.pso_stats,
            c->caps.hw_scope
        };
        c->shader = c->res ? core_shader_create(c->device, c->res, c->nibbler, &sh_cfg) : NULL;
        c->polish = c->shader ? core_polish_create(c->device, c->sync, c->res, c->shader, c->nibbler) : NULL;
        if (!c->sync || !c->res || !c->shader || !c->polish ||
            core_init_cmd_lane(c) != BS_CORE_OK ||
            core_init_display_lane(c, info) != BS_CORE_OK) {
            bs_core_destroy(c);
            return NULL;
        }
        core_resource_set_sparse_hooks(c->res, &c->queue_lock, core_sparse_post_cb, c);
        core_resource_set_zero_dim_cb(c->res, core_res_zero_dim_cb, c);
    }
    return c;
}

void bs_core_destroy(bs_core_t *c) {
    if (!c) return;
    @autoreleasepool {
        if (c->display) (void)bs_core_display_get_contract_v1()->capture_end(c->display);
        bs_core_request_stop(c);
        if (c->primary_enc) core_cmd_enc_close_encoders(c->primary_enc);
        if (c->display) core_display_drain_probe(c->display, 1);
        if (c->cmd) core_cmd_set_drawable_ops(c->cmd, NULL);
        if (c->display) {
            core_display_destroy(c->display);
            c->display = NULL;
        }
        if (c->shader) core_shader_shutdown_pool(c->shader);
        if (c->primary_enc) {
            if (c->cmd) core_cmd_set_primary_enc(c->cmd, NULL);
            core_cmd_enc_destroy(c->primary_enc);
            c->primary_enc = NULL;
        }
        if (c->res) {
            core_resource_set_zero_dim_cb(c->res, NULL, NULL);
            core_resource_set_sparse_hooks(c->res, NULL, NULL, NULL);
        }
        if (c->cmd) {
            core_cmd_destroy(c->cmd);
            c->cmd = NULL;
        }
        if (c->polish) {
            core_polish_destroy(c->polish);
            c->polish = NULL;
        }
        core_audit_teardown(c);
        if (c->shader) {
            core_shader_destroy(c->shader);
            c->shader = NULL;
        }
        if (c->res) {
            core_resource_destroy(c->res);
            c->res = NULL;
        }
        if (c->sync) {
            core_sync_destroy(c->sync);
            c->sync = NULL;
        }
        core_destroy_nibbler(c);
        if (c->host_mem) {
            bs_mem_host_ctx_destroy(c->host_mem);
            c->host_mem = NULL;
        }
        if (c->queue) {
            [c->queue release];
            c->queue = nil;
        }
        if (c->device) {
            [c->device release];
            c->device = nil;
        }
    }
    bs_mem_host_free(NULL, c);
}

void bs_core_get_caps(const bs_core_t *c, bs_core_caps_t *out_caps) {
    if (!c || !out_caps) return;
    bs_core_t *mc = (bs_core_t *)c;
    bs_lock_lock(&mc->caps_lock);
    (void)bs_mem_copy(NULL, out_caps, sizeof(*out_caps), &c->caps, sizeof(c->caps));
    bs_lock_unlock(&mc->caps_lock);
}

int bs_core_apply_temper_fence(bs_core_t *c, const bs_temper_profile_t *profile) {
    if (!c || !c->res || !profile) return BS_CORE_ERR_INVALID;
    int rc = core_resource_apply_temper_fence(c->res, profile);
    if (rc == BS_CORE_OK) {
        bs_core_caps_t updated;
        bs_core_resource_get_contract_v1()->get_caps(c->res, &updated);
        bs_lock_lock(&c->caps_lock);
        (void)bs_mem_copy(NULL, &c->caps, sizeof(c->caps), &updated, sizeof(updated));
        bs_lock_unlock(&c->caps_lock);
        if (c->shader)  core_shader_apply_temper_fence(c->shader, profile);
        if (c->cmd)     core_cmd_apply_temper_fence(c->cmd, updated.flags, &updated.hw_scope);
        if (c->display) core_display_apply_temper_fence(c->display, profile);
        if (c->nibbler && profile->chip_name[0] != '\0') {
            bs_nibbler_set_gpu_label(c->nibbler, profile->chip_name);
        }
    }
    return rc;
}

void bs_core_request_stop(bs_core_t *c) {
    if (!c) return;
    __atomic_store_n(&c->stop_requested, 1, __ATOMIC_SEQ_CST);
    if (c->sync) bs_core_sync_get_contract_v1()->request_stop(c->sync);
    if (c->shader) bs_core_shader_get_contract_v1()->request_stop(c->shader);
}

void bs_core_get_stats(const bs_core_t *c, bs_core_stats_t *out_stats) {
    if (!c || !out_stats) return;
    (void)bs_mem_zero(NULL, out_stats, sizeof(*out_stats));
    out_stats->last_done_n = c->sync ? bs_core_sync_get_contract_v1()->done_serial(c->sync) : 0ull;
    if (c->res) {
        bs_core_res_health_t rh;
        bs_core_resource_get_contract_v1()->get_health(c->res, &rh);
        out_stats->live_objects            += rh.live_objects;
        out_stats->residency_commits       += rh.residency_commits;
        out_stats->objects_retired         += rh.objects_retired;
        out_stats->assets_installed        += rh.assets_installed;
        out_stats->stale_installs_rejected += rh.stale_installs_rejected;
    }
    bs_core_shader_build_stats_t sbst;
    (void)bs_mem_zero(NULL, &sbst, sizeof(sbst));
    if (c->shader) bs_core_shader_get_contract_v1()->get_build_stats(c->shader, &sbst);
    out_stats->frames_committed           = __atomic_load_n(&c->stats.frames_committed, __ATOMIC_ACQUIRE);
    out_stats->present_flips              = __atomic_load_n(&c->stats.present_flips, __ATOMIC_ACQUIRE);
    out_stats->present_copies             = __atomic_load_n(&c->stats.present_copies, __ATOMIC_ACQUIRE);
    out_stats->overlay_presents           = __atomic_load_n(&c->stats.overlay_presents, __ATOMIC_ACQUIRE);
    out_stats->passes_opened              = __atomic_load_n(&c->stats.passes_opened, __ATOMIC_ACQUIRE);
    out_stats->passes_coalesced           = __atomic_load_n(&c->stats.passes_coalesced, __ATOMIC_ACQUIRE);
    out_stats->standin_fallbacks          = __atomic_load_n(&c->stats.standin_fallbacks, __ATOMIC_ACQUIRE);
    out_stats->draws_encoded              = __atomic_load_n(&c->stats.draws_encoded, __ATOMIC_ACQUIRE);
    out_stats->lib_compile_failed         = __atomic_load_n(&c->stats.lib_compile_failed, __ATOMIC_ACQUIRE) + sbst.lib_compile_failed;
    out_stats->pso_compile_failed         = __atomic_load_n(&c->stats.pso_compile_failed, __ATOMIC_ACQUIRE) + sbst.pso_compile_failed;
    out_stats->mesh_pso_compile_failed    = __atomic_load_n(&c->stats.mesh_pso_compile_failed, __ATOMIC_ACQUIRE) + sbst.mesh_pso_compile_failed;
    out_stats->cpso_compile_failed        = __atomic_load_n(&c->stats.cpso_compile_failed, __ATOMIC_ACQUIRE) + sbst.cpso_compile_failed;
    out_stats->draws_dropped_no_pso       = __atomic_load_n(&c->stats.draws_dropped_no_pso, __ATOMIC_ACQUIRE);
    out_stats->dispatches_dropped_no_cpso = __atomic_load_n(&c->stats.dispatches_dropped_no_cpso, __ATOMIC_ACQUIRE);
    out_stats->pso_archive_hits           = __atomic_load_n(&c->stats.pso_archive_hits, __ATOMIC_ACQUIRE) + sbst.archive_hits;
    out_stats->pso_archive_misses         = __atomic_load_n(&c->stats.pso_archive_misses, __ATOMIC_ACQUIRE) + sbst.archive_misses;
    out_stats->pso_archive_shards_loaded  = sbst.archive_shards_loaded;
    out_stats->pso_archive_shards_retired = sbst.archive_shards_retired;
    core_cmd_diag_fill_stats(c->nibbler, out_stats);
}

void bs_core_flush_contracts(bs_core_t *c) {
    if (!c) return;
    if (c->display) core_display_drain_probe(c->display, 1);
    if (c->nibbler) bs_nibbler_flush(c->nibbler);
}

int bs_core_attach_display(bs_core_t *c, const bs_core_display_attach_t *info) {
    if (!c || !c->display || !info) return BS_CORE_ERR_INVALID;
    core_display_attach_cfg_t acfg;
    (void)bs_mem_zero(NULL, &acfg, sizeof(acfg));
    acfg.metal_layer               = info->metal_layer;
    acfg.overlay_metal_layer       = info->overlay_metal_layer;
    acfg.disable_vsync             = info->disable_vsync;
    acfg.max_present_hz            = info->max_present_hz;
    acfg.overlay_max_hz            = info->overlay_max_hz;
    acfg.present_surface_cb        = info->present_surface_cb;
    acfg.present_surface_ctx       = info->present_surface_ctx;
    acfg.overlay_needs_present_cb  = info->overlay_needs_present_cb;
    acfg.overlay_needs_present_ctx = info->overlay_needs_present_ctx;
    acfg.overlay_set_visible_cb    = info->overlay_set_visible_cb;
    acfg.overlay_set_visible_ctx   = info->overlay_set_visible_ctx;
    return core_display_attach_layers(c->display, &acfg);
}

int bs_core_detach_display(bs_core_t *c) {
    if (!c || !c->display) return BS_CORE_ERR_INVALID;
    return core_display_detach_layers(c->display);
}

int bs_core_query_layer_extent(bs_core_t *c, uint32_t *out_w, uint32_t *out_h) {
    if (!c || !c->display || !out_w || !out_h) return 0;
    return core_display_query_layer_extent(c->display, out_w, out_h);
}

void bs_core_set_nibbler_mode(bs_core_t *c, uint32_t mode) {
    if (c && c->nibbler) bs_nibbler_set_mode(c->nibbler, mode);
}

uint32_t bs_core_get_nibbler_mode(const bs_core_t *c) {
    return (c && c->nibbler) ? bs_nibbler_get_mode(c->nibbler) : BS_NIBBLER_OFF;
}

bs_nibbler_t *bs_core_get_nibbler(bs_core_t *c) {
    return c ? c->nibbler : NULL;
}

struct bs_core_sync *bs_core_get_sync_lane(bs_core_t *c) {
    return c ? c->sync : NULL;
}

struct bs_core_res *bs_core_get_res_lane(bs_core_t *c) {
    return c ? c->res : NULL;
}

struct bs_core_shader *bs_core_get_shader_lane(bs_core_t *c) {
    return c ? c->shader : NULL;
}

struct bs_core_cmd *bs_core_get_cmd_lane(bs_core_t *c) {
    return c ? c->cmd : NULL;
}

struct bs_core_polish *bs_core_get_polish_lane(bs_core_t *c) {
    return c ? c->polish : NULL;
}

struct bs_core_display *bs_core_get_display_lane(bs_core_t *c) {
    return c ? c->display : NULL;
}
