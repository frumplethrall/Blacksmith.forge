/*
 * Blacksmith/core/src/bs_core_display.m
 * Core Lane 6 (core_display, Layer 6.4): plain Objective-C (-std=c23 -fno-objc-arc).
 *
 * Lane lifecycle (core_display_create / core_display_destroy) and pure-C23 const
 * contract vtable (bs_core_display_get_contract_v1). Strictly calls downward into
 * core_display_{commit,flip,inspect}.m and Lanes 1-4 (zero core_polish dependency).
 */
#include "bs_core_display_internal.h"
#include "bs_nibbler.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "bs_bellows_lock.h"
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

bs_core_display_t *core_display_create(id<MTLDevice> device, id<MTL4CommandQueue> queue,
                                       bs_core_sync_t *sync, bs_core_res_t *res,
                                       bs_core_shader_t *shader, bs_core_cmd_t *cmd,
                                       bs_nibbler_t *nibbler,
                                       const core_display_cfg_t *cfg) {
    if (!device || !queue || !sync || !res || !shader || !cmd) return NULL;
    bs_core_display_t *d = (bs_core_display_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*d));
    if (!d) return NULL;
    d->cb_gate = core_disp_cb_gate_create(d);
    if (!d->cb_gate) {
        bs_mem_host_free(NULL, d);
        return NULL;
    }
    d->device              = [device retain];
    d->queue               = [queue retain];
    d->sync                = sync;
    d->res                 = res;
    d->shader              = shader;
    d->cmd                 = cmd;
    d->nibbler             = nibbler;
    d->local_queue_lock    = (bs_lock_t)BS_LOCK_INIT;
    d->drawable_lock       = (bs_lock_t)BS_LOCK_INIT;
    d->perf_lock           = (bs_lock_t)BS_LOCK_INIT;
    d->compute_queue_lock  = (bs_lock_t)BS_LOCK_INIT;
    d->inflight_ww         = (bs_waitword_t)BS_WAITWORD_INIT;
    d->flip_pending_idx    = -1;
    d->displayed_idx       = -1;
    d->prev_displayed_idx  = -1;
    d->latest_ready_idx    = -1;
    if (cfg) (void)bs_mem_copy(NULL, &d->cfg, sizeof(d->cfg), cfg, sizeof(*cfg));
    if (d->cfg.overlay_max_hz == 0u) d->cfg.overlay_max_hz = 60u;
    core_disp_inspect_init(d);
    @autoreleasepool {
        const char *dn = device.name ? device.name.UTF8String : NULL;
        if (dn) snprintf(d->gpu_name, sizeof(d->gpu_name), "%s", dn);
        core_disp_flip_init_layers(d);
    }
    return d;
}

void core_display_apply_temper_fence(bs_core_display_t *d, const bs_temper_profile_t *profile) {
    if (!d || !profile) return;
    bs_lock_lock(&d->perf_lock);
    (void)bs_mem_copy(NULL, &d->temper_profile, sizeof(d->temper_profile), profile, sizeof(*profile));
    d->has_temper_fence = 1u;
    if (profile->chip_name[0] != '\0') {
        snprintf(d->gpu_name, sizeof(d->gpu_name), "%s", profile->chip_name);
    }
    bs_lock_unlock(&d->perf_lock);
}

void core_display_destroy(bs_core_display_t *d) {
    if (!d) return;
    @autoreleasepool {
        (void)core_disp_vt_capture_end(d);
        core_disp_inspect_destroy(d);
        core_disp_flip_teardown(d);
        [d->queue release];
        [d->device release];
        d->queue  = nil;
        d->device = nil;
    }
    core_disp_cb_gate_release(d->cb_gate);
    d->cb_gate = NULL;
    bs_mem_host_free(NULL, d);
}

int core_display_attach_layers(bs_core_display_t *d, const core_display_attach_cfg_t *cfg) {
    if (!d || !cfg || core_disp_inspect_is_stopped(d)) return BS_CORE_ERR_INVALID;
    if (!cfg->metal_layer && !cfg->present_surface_cb && !cfg->overlay_metal_layer) {
        return BS_CORE_ERR_INVALID;
    }
    bs_lock_t *qlk = d->cfg.queue_lock ? d->cfg.queue_lock : &d->local_queue_lock;
    bs_lock_lock(qlk);
    bs_lock_lock(&d->cb_gate->lock);
    if (d->cb_gate->stopped || d->cfg.present_surface_cb || d->overlay_metal_layer) {
        bs_lock_unlock(&d->cb_gate->lock);
        bs_lock_unlock(qlk);
        return BS_CORE_ERR_INVALID;
    }
    if (d->metal_layer) {
        int same = (cfg->metal_layer && d->metal_layer == (CAMetalLayer *)cfg->metal_layer) ? 1 : 0;
        bs_lock_unlock(&d->cb_gate->lock);
        bs_lock_unlock(qlk);
        return same ? BS_CORE_OK : BS_CORE_ERR_INVALID;
    }
    d->cfg.metal_layer               = cfg->metal_layer;
    d->cfg.overlay_metal_layer       = cfg->overlay_metal_layer;
    d->cfg.disable_vsync             = cfg->disable_vsync;
    d->cfg.max_present_hz            = cfg->max_present_hz;
    d->cfg.overlay_max_hz            = cfg->overlay_max_hz ? cfg->overlay_max_hz : 60u;
    d->cfg.present_surface_cb        = cfg->present_surface_cb;
    d->cfg.present_surface_ctx       = cfg->present_surface_ctx;
    d->cfg.overlay_needs_present_cb  = cfg->overlay_needs_present_cb;
    d->cfg.overlay_needs_present_ctx = cfg->overlay_needs_present_ctx;
    d->cfg.overlay_set_visible_cb    = cfg->overlay_set_visible_cb;
    d->cfg.overlay_set_visible_ctx   = cfg->overlay_set_visible_ctx;
    @autoreleasepool {
        core_disp_flip_init_layers(d);
    }
    bs_lock_unlock(&d->cb_gate->lock);
    bs_lock_unlock(qlk);
    return BS_CORE_OK;
}

int core_display_detach_layers(bs_core_display_t *d) {
    if (!d || core_disp_inspect_is_stopped(d)) return BS_CORE_ERR_INVALID;
    @autoreleasepool {
        core_disp_flip_detach_layer(d);
    }
    return BS_CORE_OK;
}

int core_display_query_layer_extent(bs_core_display_t *d, uint32_t *out_w, uint32_t *out_h) {
    if (!d || !out_w || !out_h || core_disp_inspect_is_stopped(d)) return 0;
    int ok = 0;
    @autoreleasepool {
        ok = core_disp_flip_query_layer_extent(d, out_w, out_h);
    }
    return ok;
}

static void core_disp_vt_drain_probe(bs_core_display_t *d) {
    if (!d) return;
    core_display_drain_probe(d, 1);
    if (d->nibbler) bs_nibbler_flush(d->nibbler);
}

static const bs_core_display_contract_v1_t kCoreDisplayContractV1 = {
    .size                     = (uint32_t)sizeof(bs_core_display_contract_v1_t),
    .abi_version              = BS_CORE_DISPLAY_CONTRACT_ABI_V1,
    .resize_layer             = core_disp_vt_resize_layer,
    .present_flip             = core_disp_vt_present_flip,
    .present_copy             = core_disp_vt_present_copy,
    .commit_encoders          = core_disp_vt_commit_encoders,
    .commit_on_queue          = core_disp_vt_commit_on_queue,
    .queue_signal_event       = core_disp_vt_queue_signal_event,
    .queue_wait_event         = core_disp_vt_queue_wait_event,
    .pump_overlay_metal_layer = core_disp_vt_pump_overlay_metal_layer,
    .get_live_perf            = core_disp_vt_get_live_perf,
    .reset_live_perf          = core_disp_vt_reset_live_perf,
    .capture_begin            = core_disp_vt_capture_begin,
    .capture_end              = core_disp_vt_capture_end,
    .inspect_texture          = core_disp_vt_inspect_texture,
    .snapshot_texture         = core_disp_vt_snapshot_texture,
    .drain_probe              = core_disp_vt_drain_probe,
    .drain_present            = core_disp_vt_drain_present,
};

const bs_core_display_contract_v1_t *bs_core_display_get_contract_v1(void) {
    return &kCoreDisplayContractV1;
}
