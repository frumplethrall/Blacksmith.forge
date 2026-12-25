/*
 * Blacksmith/core/src/bs_core_display_commit.m
 * Core Lane 6 (core_display, Layer 6.3): plain Objective-C (-std=c23 -fno-objc-arc).
 *
 * Owns ordered multi-encoder Metal 4 graphics & async-compute queue commits,
 * MTLSharedEvent completion signaling, GPU commit-feedback telemetry, Nibbler
 * frame-sample watchdogs, cross-queue event ops, and drawable-ops DI provider.
 */
#include "bs_core_display_internal.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <dispatch/dispatch.h>
#include "bs_bellows_lock.h"
#include "bs_bellows_os.h"
#include <stddef.h>
#include <stdint.h>

#define CORE_DISP_STACK_COMMIT_MAX 16u

static bs_lock_t *disp_qlock(bs_core_display_t *d) {
    return d->cfg.queue_lock ? d->cfg.queue_lock : &d->local_queue_lock;
}

static void disp_wait_drawable_timed(bs_core_display_t *d, id<CAMetalDrawable> dr) {
    if (!d || !dr) return;
    uint64_t t0 = d->nibbler ? bs_nibbler_station_begin(d->nibbler) : 0ull;
    [d->queue waitForDrawable:dr];
    if (__builtin_expect(t0 != 0ull, 0)) {
        bs_nibbler_station_end(d->nibbler, "core.contract", "drawable_wait",
                               4000u, t0, 0u, 0u, __func__);
    }
}

/* ============================================================================
 * Drawable-Ops DI Table (injected into core_command so Lane 4 never calls Lane 6)
 * ============================================================================ */

static id<MTLTexture> NS_RETURNS_RETAINED disp_copy_acquire_tex_cb(void *ctx) {
    bs_core_display_t *d = (bs_core_display_t *)ctx;
    if (!d || !d->cb_gate) return nil;
    id<MTLTexture> tex = nil;
    bs_lock_lock(&d->drawable_lock);
    if (d->cur_drawable) tex = [d->cur_drawable.texture retain];
    bs_lock_unlock(&d->drawable_lock);
    if (tex) return tex;

    CAMetalLayer *mlayer = nil;
    bs_lock_lock(&d->cb_gate->lock);
    if (!d->cb_gate->stopped && d->metal_layer) mlayer = [d->metal_layer retain];
    bs_lock_unlock(&d->cb_gate->lock);
    if (!mlayer) return nil;

    id<CAMetalDrawable> dr = core_disp_next_drawable(d, mlayer, __func__);
    id<CAMetalDrawable> owned = dr ? [dr retain] : nil;
    [mlayer release];
    bs_lock_lock(&d->drawable_lock);
    if (!d->cur_drawable && owned) {
        d->cur_drawable = owned;
        owned = nil;
    }
    if (d->cur_drawable) tex = [d->cur_drawable.texture retain];
    bs_lock_unlock(&d->drawable_lock);
    [owned release];
    return tex;
}

static id<MTLTexture> NS_RETURNS_RETAINED disp_copy_cur_tex_cb(void *ctx) {
    bs_core_display_t *d = (bs_core_display_t *)ctx;
    if (!d) return nil;
    bs_lock_lock(&d->drawable_lock);
    id<MTLTexture> tex = d->cur_drawable ? [d->cur_drawable.texture retain] : nil;
    bs_lock_unlock(&d->drawable_lock);
    return tex;
}

static id<MTLTexture> NS_RETURNS_RETAINED disp_copy_last_presented_tex_cb(void *ctx) {
    bs_core_display_t *d = (bs_core_display_t *)ctx;
    if (!d) return nil;
    bs_lock_lock(&d->perf_lock);
    id<MTLTexture> tex = d->last_presented_tex ? [d->last_presented_tex retain] : nil;
    bs_lock_unlock(&d->perf_lock);
    return tex;
}

static void disp_wait_drawable_cb(void *ctx) {
    bs_core_display_t *d = (bs_core_display_t *)ctx;
    if (!d || !d->queue) return;
    bs_lock_lock(&d->drawable_lock);
    id<CAMetalDrawable> dr = d->cur_drawable ? [d->cur_drawable retain] : nil;
    bs_lock_unlock(&d->drawable_lock);
    if (dr) {
        [d->queue waitForDrawable:dr];
        [dr release];
    }
}

core_cmd_drawable_ops_t core_display_cmd_drawable_ops(bs_core_display_t *disp) {
    return (core_cmd_drawable_ops_t){
        .copy_acquire_tex        = disp_copy_acquire_tex_cb,
        .copy_cur_tex            = disp_copy_cur_tex_cb,
        .copy_last_presented_tex = disp_copy_last_presented_tex_cb,
        .wait_drawable           = disp_wait_drawable_cb,
        .ctx                     = disp,
    };
}

/* ============================================================================
 * Commit Feedback, Async Compute Queue & Watchdog Telemetry
 * ============================================================================ */

static void disp_report_feedback_dwell(bs_core_display_t *d, id<MTL4CommitFeedback> fb,
                                       double commit_ts, uint64_t commit_fn, int record_gpu_ms) {
    if (!d || !fb) return;
    double g0 = fb.GPUStartTime, g1 = fb.GPUEndTime;
    int valid_exec = (g1 > g0 && (g1 - g0) < 10.0) ? 1 : 0;
    if (valid_exec && record_gpu_ms) {
        float exec_ms = (float)((g1 - g0) * 1000.0);
        bs_lock_lock(&d->perf_lock);
        d->perf_gpu_ms = (d->perf_gpu_ms <= 0.0f) ? exec_ms : (d->perf_gpu_ms * 0.75f + exec_ms * 0.25f);
        bs_lock_unlock(&d->perf_lock);
    }
    if (!core_disp_inspect_capture_on(d)) return;
    uint32_t fn = (uint32_t)commit_fn;
    if (commit_ts > 0.0 && g0 > commit_ts && (g0 - commit_ts) < 10.0) {
        bs_nibbler_emit_station(d->nibbler, "core.contract", "gpu_queue_wait", 8000u,
                                (uint64_t)((g0 - commit_ts) * 1e6), fn, 0u, __func__);
    }
    if (valid_exec) {
        bs_nibbler_emit_station(d->nibbler, "core.contract", "gpu_exec_dwell", 12000u,
                                (uint64_t)((g1 - g0) * 1e6), fn, 0u, __func__);
    }
}

static MTL4CommitOptions *NS_RETURNS_RETAINED disp_make_commit_options(
    bs_core_display_t *d, uint64_t frame_n, int is_gfx) {
    if (!d || !d->cb_gate) return nil;
    int cap_on = core_disp_inspect_capture_on(d);
    if (!d->cfg.fault_cb && !d->cfg.commit_feedback && !cap_on) return nil;

    double commit_ts = cap_on ? ((double)bs_os_uptime_ns() * 1e-9) : 0.0;
    uint64_t commit_fn = frame_n;
    int record_gpu_ms = is_gfx;
    core_disp_cb_gate_t *gate = d->cb_gate;
    MTL4CommitOptions *co = [[MTL4CommitOptions alloc] init];
    if (!co) return nil;
    core_disp_cb_gate_retain(gate);
    [co addFeedbackHandler:^(id<MTL4CommitFeedback> fb) {
        @autoreleasepool {
            NSError *err = fb.error;
            core_cmd_fault_cb_t fcb = NULL;
            void *fctx = NULL;
            bs_lock_lock(&gate->lock);
            bs_core_display_t *gd = (!gate->stopped) ? gate->disp : NULL;
            if (gd && !core_disp_inspect_is_stopped(gd)) {
                if (err) {
                    fcb  = gd->cfg.fault_cb;
                    fctx = gd->cfg.fault_ctx;
                    if (core_disp_inspect_capture_on(gd)) {
                        core_cmd_diag_report(gd->nibbler, NULL, BS_CORE_CONTRACT_GPU_FAULT,
                                             (uint32_t)commit_fn, 0u, (uint32_t)err.code,
                                             "disp_make_commit_options");
                    }
                } else {
                    disp_report_feedback_dwell(gd, fb, commit_ts, commit_fn, record_gpu_ms);
                }
            }
            bs_lock_unlock(&gate->lock);
            if (fcb) fcb(fctx, (uint32_t)err.code);
        }
        core_disp_cb_gate_release(gate);
    }];
    return co;
}

static id<MTL4CommandQueue> NS_RETURNS_NOT_RETAINED disp_ensure_compute_queue(bs_core_display_t *d) {
    if (!d || !d->device) return nil;
    if (__atomic_load_n(&d->compute_ready, __ATOMIC_ACQUIRE) != 0u) return d->compute_queue;
    bs_lock_lock(&d->compute_queue_lock);
    if (!d->compute_ready) {
        id<MTL4CommandQueue> q = [d->device newMTL4CommandQueue];
        id<MTLSharedEvent> ev  = (q && d->sync) ? core_sync_ensure_compute_event(d->sync) : nil;
        if (q && ev) {
            if (d->res) core_resource_attach_queue(d->res, q);
            d->compute_queue = q; /* transfers +1 */
            __atomic_store_n(&d->compute_ready, 1u, __ATOMIC_RELEASE);
        } else {
            [q release];
        }
    }
    id<MTL4CommandQueue> out_q = d->compute_queue;
    bs_lock_unlock(&d->compute_queue_lock);
    return out_q;
}

static void disp_maybe_sample_watchdog(bs_core_display_t *d, uint64_t frame_n) {
    if (__builtin_expect(!d || !bs_nibbler_wants_frame_sample(d->nibbler, frame_n), 1)) return;
    bs_core_res_health_t h;
    bs_mem_zero(NULL, &h, sizeof(h));
    if (d->res) core_resource_get_health(d->res, &h);
    bs_core_live_perf_t lp;
    bs_mem_zero(NULL, &lp, sizeof(lp));
    core_disp_vt_get_live_perf(d, &lp);
    uint32_t flip_iso = 0u;
    for (uint32_t i = 0u; i < CORE_DISP_FLIP_MAG_SLOTS; i++) {
        if (d->flip_iosurf[i]) flip_iso++;
    }
    bs_nibbler_frame_sample_t ws;
    bs_mem_zero(NULL, &ws, sizeof(ws));
    ws.frame_n           = frame_n;
    ws.host_live_bytes   = d->cfg.host_mem_bytes_cb ? d->cfg.host_mem_bytes_cb(d->cfg.host_mem_bytes_ctx) : 0ull;
    ws.gpu_alloc_bytes   = lp.gpu_allocated_bytes;
    ws.passes_opened     = d->cfg.stat_passes_opened     ? __atomic_load_n(d->cfg.stat_passes_opened, __ATOMIC_RELAXED) : 0ull;
    ws.passes_coalesced  = d->cfg.stat_passes_coalesced  ? __atomic_load_n(d->cfg.stat_passes_coalesced, __ATOMIC_RELAXED) : 0ull;
    ws.draws_encoded     = d->cfg.stat_draws_encoded     ? __atomic_load_n(d->cfg.stat_draws_encoded, __ATOMIC_RELAXED) : 0ull;
    ws.standin_fallbacks = d->cfg.stat_standin_fallbacks ? __atomic_load_n(d->cfg.stat_standin_fallbacks, __ATOMIC_RELAXED) : 0ull;
    ws.assets_installed  = h.assets_installed;
    ws.fps_active        = lp.fps_active;
    ws.fps_avg           = lp.fps_avg;
    ws.fps_1pct_low      = lp.fps_1pct_low;
    ws.fps_min           = lp.fps_min;
    float win_peak_ms = lp.frame_ms;
    for (uint32_t i = 0u; i < lp.sample_count && i < BS_CORE_PERF_RING_CAP; i++) {
        if (lp.graph_ms[i] > win_peak_ms) win_peak_ms = lp.graph_ms[i];
    }
    ws.frame_ms       = lp.frame_ms;
    ws.gpu_ms         = lp.gpu_ms;
    ws.peak_frame_ms  = win_peak_ms;
    ws.render_w       = lp.render_w;
    ws.render_h       = lp.render_h;
    ws.live_tex       = h.live_by_kind[BS_CORE_SLOT_TEXTURE];
    ws.live_buf       = h.live_by_kind[BS_CORE_SLOT_BUFFER];
    ws.live_smp       = h.live_by_kind[BS_CORE_SLOT_SAMPLER];
    ws.live_pso       = h.live_by_kind[BS_CORE_SLOT_PSO] + h.live_by_kind[BS_CORE_SLOT_COMPUTE_PSO] +
                        h.live_by_kind[BS_CORE_SLOT_TILE_PSO] + h.live_by_kind[BS_CORE_SLOT_ML_PSO];
    ws.live_lib       = h.live_by_kind[BS_CORE_SLOT_LIBRARY];
    ws.live_heap      = h.live_by_kind[BS_CORE_SLOT_HEAP];
    ws.live_as        = h.live_by_kind[BS_CORE_SLOT_ACCEL_STRUCT];
    ws.live_iosurf    = h.live_iosurf_tex + flip_iso;
    ws.retire_pending = h.retire_pending;
    ws.retire_ovf     = h.retire_ovf;
    ws.residency_live = h.residency_live;
    bs_nibbler_emit_frame(d->nibbler, "core.contract", &ws);
    core_disp_inspect_probe_written_tex(d);
}

/* ============================================================================
 * Frame Completion Signaling & Multi-Encoder Graphics/Compute Commits
 * ============================================================================ */

static void disp_signal_frame_locked(bs_core_display_t *d, uint64_t frame_n,
                                     int had_cmdbuf, int had_drawable,
                                     int rb_pending, int32_t fidx,
                                     bs_core_sync_done_cb_t *out_fast_cb,
                                     void **out_fast_ctx) {
    if (!d->sync) return;
    const bs_core_sync_contract_v1_t *svt = bs_core_sync_get_contract_v1();
    id<MTLSharedEvent> sev = core_sync_graphics_event(d->sync);
    MTLSharedEventListener *listener = core_sync_event_listener(d->sync);
    uint64_t last_sub = svt->submitted_serial(d->sync);

    if (!had_cmdbuf && !had_drawable && fidx < 0 && !rb_pending &&
        frame_n > last_sub && svt->done_serial(d->sync) >= last_sub) {
        core_sync_note_graphics_submitted(d->sync, frame_n);
        if (sev && frame_n > sev.signaledValue) sev.signaledValue = frame_n;
        if (core_sync_mark_done(d->sync, frame_n)) {
            if (out_fast_cb)  *out_fast_cb  = d->cfg.done_cb;
            if (out_fast_ctx) *out_fast_ctx = d->cfg.done_ctx;
        }
        return;
    }
    if (frame_n <= last_sub) {
        if (fidx >= 0 && fidx < (int32_t)CORE_DISP_FLIP_MAG_SLOTS) {
            __atomic_store_n(&d->flip_busy[fidx], 0u, __ATOMIC_RELEASE);
        }
        return;
    }
    core_sync_note_graphics_submitted(d->sync, frame_n);
    uint32_t mag_gen = __atomic_load_n(&d->flip_mag_gen, __ATOMIC_ACQUIRE);
    int has_chamber = (fidx >= 0 && fidx < (int32_t)CORE_DISP_FLIP_MAG_SLOTS &&
                       d->flip_mag[fidx] && d->present_dispatch_q && sev && listener &&
                       (d->cfg.present_surface_cb != NULL ||
                        (d->metal_layer && d->present_mtl_queue)));
    if (has_chamber) {
        __atomic_fetch_add(&d->present_inflight, 1u, __ATOMIC_RELAXED);
    } else if (fidx >= 0 && fidx < (int32_t)CORE_DISP_FLIP_MAG_SLOTS) {
        __atomic_store_n(&d->flip_busy[fidx], 0u, __ATOMIC_RELEASE);
    }

    int need_listener = (d->cfg.done_cb != NULL || has_chamber);
    if (need_listener && sev && listener && d->cb_gate) {
        core_disp_cb_gate_t *gate = d->cb_gate;
        core_disp_cb_gate_retain(gate);
        [sev notifyListener:listener
                    atValue:frame_n
                      block:^(id<MTLSharedEvent> ev, uint64_t val) {
            @autoreleasepool {
                (void)ev;
                bs_core_sync_done_cb_t cb = NULL;
                void *cb_ctx = NULL;
                dispatch_queue_t pres_q = NULL;
                bs_lock_lock(&gate->lock);
                bs_core_display_t *gd = (!gate->stopped) ? gate->disp : NULL;
                if (gd) {
                    if (gd->sync && core_sync_mark_done(gd->sync, val)) {
                        cb     = gd->cfg.done_cb;
                        cb_ctx = gd->cfg.done_ctx;
                    }
                    if (has_chamber && __atomic_load_n(&gd->flip_mag_gen, __ATOMIC_ACQUIRE) == mag_gen) {
                        if (core_disp_inspect_is_stopped(gd)) {
                            __atomic_store_n(&gd->flip_busy[fidx], 0u, __ATOMIC_RELEASE);
                            core_disp_inflight_dec(gd);
                        } else {
                            int32_t prev = __atomic_exchange_n(&gd->latest_ready_idx, fidx, __ATOMIC_ACQ_REL);
                            if (prev >= 0 && prev < (int32_t)CORE_DISP_FLIP_MAG_SLOTS) {
                                __atomic_store_n(&gd->flip_busy[prev], 0u, __ATOMIC_RELEASE);
                                core_disp_inflight_dec(gd);
                            }
                            if (__atomic_exchange_n(&gd->presenter_scheduled, 1u, __ATOMIC_ACQ_REL) == 0u &&
                                gd->present_dispatch_q) {
                                pres_q = gd->present_dispatch_q;
                                dispatch_retain(pres_q);
                            }
                        }
                    }
                }
                bs_lock_unlock(&gate->lock);
                if (cb) cb(cb_ctx, val);
                if (pres_q) {
                    core_disp_cb_gate_retain(gate);
                    dispatch_async_f(pres_q, gate, core_disp_drain_latest_cb);
                    dispatch_release(pres_q);
                }
            }
            core_disp_cb_gate_release(gate);
        }];
    }
    if (sev) [d->queue signalEvent:sev value:frame_n];
}

static int32_t disp_take_pending_flip_locked(bs_core_display_t *d, uint64_t frame_n) {
    if (d->flip_pending_idx < 0 || d->flip_pending_idx >= (int32_t)CORE_DISP_FLIP_MAG_SLOTS) return -1;
    if (d->mailbox_pending_frame != 0ull && d->mailbox_pending_frame == frame_n) {
        int32_t fidx             = d->flip_pending_idx;
        d->mailbox_pending_frame = 0ull;
        d->flip_pending_idx      = -1;
        return fidx;
    }
    if (d->mailbox_pending_frame < frame_n) {
        int32_t stale            = d->flip_pending_idx;
        d->mailbox_pending_frame = 0ull;
        d->flip_pending_idx      = -1;
        __atomic_store_n(&d->flip_busy[stale], 0u, __ATOMIC_RELEASE);
    }
    return -1;
}

static uint32_t disp_collect_ready_cbs(bs_core_cmd_enc_t *const *encoders, uint32_t encoder_count,
                                       uint64_t frame_n, id<MTL4CommandBuffer> *out_cbs,
                                       bs_core_cmd_enc_t **out_encs, uint64_t *out_ops) {
    uint32_t cb_count = 0u;
    uint64_t ops = 0ull;
    for (uint32_t i = 0u; i < encoder_count; i++) {
        bs_core_cmd_enc_t *e = encoders ? encoders[i] : NULL;
        if (!e) continue;
        ops += core_cmd_enc_take_unfolded_ops(e);
        id<MTL4CommandBuffer> cb = core_cmd_enc_take_ready_cb(e, frame_n);
        if (cb) {
            out_cbs[cb_count]  = cb;
            out_encs[cb_count] = e;
            cb_count++;
        }
    }
    *out_ops = ops;
    return cb_count;
}

static int disp_validate_stitch_batch(bs_core_display_t *d,
                                      bs_core_cmd_enc_t *const *encs,
                                      uint32_t cb_count, uint64_t frame_n) {
    int open_chain = 0;
    int bad = 0;
    uint64_t prev_hash = 0ull;
    for (uint32_t i = 0u; i < cb_count; i++) {
        core_cmd_stitch_state_t st;
        core_cmd_enc_get_stitch_state(encs[i], &st);
        if (st.has_violation) bad = 1;
        if (open_chain) {
            if (!st.starts_resuming) {
                core_cmd_diag_report(d->nibbler, NULL, BS_CORE_CONTRACT_MALFORMED_STATE,
                                     i, (uint32_t)frame_n,
                                     BS_CORE_MALF_DETAIL(BS_CORE_MALF_SUSPEND_RESUME, 6u),
                                     __func__);
                open_chain = 0;
                bad = 1;
            } else if (prev_hash != 0ull && st.first_resuming_hash != prev_hash) {
                core_cmd_diag_report(d->nibbler, NULL, BS_CORE_CONTRACT_MALFORMED_STATE,
                                     i, (uint32_t)frame_n,
                                     BS_CORE_MALF_DETAIL(BS_CORE_MALF_SUSPEND_RESUME, 9u),
                                     __func__);
                bad = 1;
            }
        } else if (st.starts_resuming) {
            core_cmd_diag_report(d->nibbler, NULL, BS_CORE_CONTRACT_MALFORMED_STATE,
                                 i, (uint32_t)frame_n,
                                 BS_CORE_MALF_DETAIL(BS_CORE_MALF_SUSPEND_RESUME, 7u),
                                 __func__);
            bad = 1;
        }
        if (st.ends_suspending) {
            open_chain = 1;
            prev_hash  = st.last_suspending_hash;
        } else if (st.starts_resuming) {
            open_chain = 0;
            prev_hash  = 0ull;
        }
    }
    if (open_chain) {
        core_cmd_diag_report(d->nibbler, NULL, BS_CORE_CONTRACT_MALFORMED_STATE,
                             cb_count, (uint32_t)frame_n,
                             BS_CORE_MALF_DETAIL(BS_CORE_MALF_SUSPEND_RESUME, 8u),
                             __func__);
        bad = 1;
    }
    return bad;
}

static void disp_finish_commit_snapshot(bs_core_display_t *d, id<MTLTexture> snap,
                                        const char *snap_path, uint64_t frame_n) {
    if (!snap) return;
    int snap_rc = core_disp_inspect_write_mtl_tex(d, snap, snap_path);
    if (snap_rc != BS_CORE_OK) {
        bs_nibbler_fault(d->nibbler, "core.display", BS_NIB_LEVEL_ERROR,
                         "commit_snapshot_write_fail", __func__, (uint32_t)frame_n, 0u,
                         BS_NIB_FMT_I32, "rc", (uint32_t)snap_rc);
    }
    [snap release];
}

static void disp_commit_oom_cleanup(bs_core_display_t *d, uint32_t encoder_count, uint64_t frame_n) {
    bs_nibbler_fault(d->nibbler, "core.display", BS_NIB_LEVEL_ERROR,
                     "commit_scratch_oom", __func__, encoder_count, (uint32_t)frame_n,
                     BS_NIB_FMT_U32, "enc_cnt", encoder_count);
    bs_core_sync_done_cb_t fast_cb = NULL;
    void *fast_ctx = NULL;
    id<CAMetalDrawable> drop_dr = nil;
    bs_lock_t *qlk = disp_qlock(d);
    bs_lock_lock(qlk);
    bs_lock_lock(&d->drawable_lock);
    drop_dr         = d->cur_drawable;
    d->cur_drawable = nil;
    bs_lock_unlock(&d->drawable_lock);
    int32_t fidx = disp_take_pending_flip_locked(d, frame_n);
    if (fidx >= 0 && fidx < (int32_t)CORE_DISP_FLIP_MAG_SLOTS) {
        __atomic_store_n(&d->flip_busy[fidx], 0u, __ATOMIC_RELEASE);
    }
    disp_signal_frame_locked(d, frame_n, 0, 0, 0, -1, &fast_cb, &fast_ctx);
    bs_lock_unlock(qlk);
    [drop_dr release];
    if (fast_cb) fast_cb(fast_ctx, frame_n);
}

static id<CAMetalDrawable> NS_RETURNS_RETAINED disp_take_cur_drawable(bs_core_display_t *d) {
    bs_lock_lock(&d->drawable_lock);
    id<CAMetalDrawable> dr = d->cur_drawable;
    d->cur_drawable = nil;
    bs_lock_unlock(&d->drawable_lock);
    return dr;
}

void core_disp_vt_commit_encoders(bs_core_display_t *d, bs_core_cmd_enc_t *const *encoders,
                                  uint32_t encoder_count, uint64_t frame_n) {
    if (!d) return;
    @autoreleasepool {
        if (d->sync) core_resource_reap_retired(d->res, bs_core_sync_get_contract_v1()->poll_done(d->sync));

        id<MTL4CommandBuffer>  stack_cbs[CORE_DISP_STACK_COMMIT_MAX];
        bs_core_cmd_enc_t     *stack_encs[CORE_DISP_STACK_COMMIT_MAX];
        id<MTL4CommandBuffer> *cbs_ptr  = stack_cbs;
        bs_core_cmd_enc_t    **encs_ptr = stack_encs;
        if (encoder_count > CORE_DISP_STACK_COMMIT_MAX) {
            cbs_ptr  = (id<MTL4CommandBuffer> *)bs_mem_host_alloc(NULL, (uint64_t)encoder_count * sizeof(*cbs_ptr), 16u);
            encs_ptr = (bs_core_cmd_enc_t **)bs_mem_host_alloc(NULL, (uint64_t)encoder_count * sizeof(*encs_ptr), 16u);
            if (!cbs_ptr || !encs_ptr) {
                bs_mem_host_free(NULL, cbs_ptr);
                bs_mem_host_free(NULL, encs_ptr);
                disp_commit_oom_cleanup(d, encoder_count, frame_n);
                return;
            }
        }

        uint64_t commit_ops = 0ull;
        uint32_t cb_count = disp_collect_ready_cbs(encoders, encoder_count, frame_n,
                                                   cbs_ptr, encs_ptr, &commit_ops);
        int had_cmdbuf = (cb_count > 0u);
        core_resource_commit_residency_if_dirty(d->res);
        MTL4CommitOptions *co = had_cmdbuf ? disp_make_commit_options(d, frame_n, 1) : nil;

        id<CAMetalDrawable> present_dr = nil;
        bs_core_sync_done_cb_t fast_cb = NULL;
        void *fast_ctx = NULL;
        bs_lock_t *qlk = disp_qlock(d);
        bs_lock_lock(qlk);
        present_dr = disp_take_cur_drawable(d);
        int had_drawable = (present_dr != nil);
        bs_core_cmd_enc_t *prim = core_cmd_primary_enc(d->cmd);
        int rb_pending = prim ? core_cmd_enc_rb_pending(prim) : 0;
        if (__builtin_expect(core_disp_inspect_capture_on(d) && encoder_count > 0u &&
                             commit_ops == 0ull && !had_drawable && !rb_pending, 0)) {
            core_cmd_diag_report(d->nibbler, NULL, BS_CORE_CONTRACT_EMPTY_COMMIT,
                                 encoder_count, (uint32_t)frame_n, cb_count, __func__);
        }

        uint64_t last_sub = d->sync ? bs_core_sync_get_contract_v1()->submitted_serial(d->sync) : 0ull;
        uint64_t eff_n    = (had_cmdbuf && frame_n <= last_sub) ? (last_sub + 1ull) : frame_n;
        if (eff_n != frame_n) {
            bs_nibbler_fault(d->nibbler, "core.display", BS_NIB_LEVEL_WARN,
                             "commit_nonmonotonic_frame", __func__,
                             (uint32_t)frame_n, (uint32_t)last_sub,
                             BS_NIB_FMT_U32, "eff_frame", (uint32_t)eff_n);
        }

        if (had_cmdbuf) {
            int stitch_bad = disp_validate_stitch_batch(d, encs_ptr, cb_count, eff_n);
            if (!stitch_bad) {
                if (present_dr) disp_wait_drawable_timed(d, present_dr);
                if (co) [d->queue commit:cbs_ptr count:(NSUInteger)cb_count options:co];
                else    [d->queue commit:cbs_ptr count:(NSUInteger)cb_count];
            }
            for (uint32_t i = 0u; i < cb_count; i++) {
                core_cmd_enc_mark_slot_committed(encs_ptr[i], stitch_bad ? 0ull : eff_n);
            }
        }
        if (present_dr) [d->queue signalDrawable:present_dr];

        int32_t fidx = disp_take_pending_flip_locked(d, frame_n);
        disp_signal_frame_locked(d, eff_n, had_cmdbuf, had_drawable, rb_pending, fidx,
                                 &fast_cb, &fast_ctx);
        if (d->cfg.stat_frames_committed) {
            __atomic_fetch_add(d->cfg.stat_frames_committed, 1ull, __ATOMIC_RELAXED);
        }
        if (d->sync && d->cfg.stat_last_done_n) {
            __atomic_store_n(d->cfg.stat_last_done_n,
                             bs_core_sync_get_contract_v1()->done_serial(d->sync), __ATOMIC_RELAXED);
        }

        id<MTLTexture> snap = nil;
        const char *snap_path = d->cfg.snap_path;
        if (__builtin_expect(d->snap_tex != nil && snap_path != NULL, 0)) {
            snap        = d->snap_tex; /* transfers +1 */
            d->snap_tex = nil;
        }
        bs_lock_unlock(qlk);

        if (present_dr) { [present_dr present]; [present_dr release]; }
        [co release];
        if (fast_cb) fast_cb(fast_ctx, eff_n);
        if (cbs_ptr != stack_cbs) {
            bs_mem_host_free(NULL, cbs_ptr);
            bs_mem_host_free(NULL, encs_ptr);
        }
        core_disp_inspect_poll_probe(d);
        disp_maybe_sample_watchdog(d, eff_n);
        core_disp_pump_overlay(d);
        disp_finish_commit_snapshot(d, snap, snap_path, eff_n);
    }
}

static int disp_queue_event_op(bs_core_display_t *d, uint32_t queue_id,
                               bs_event_id event_id, uint64_t value, int is_wait) {
    if (!d || !d->sync || !BS_EVENT_ID_IS_VALID(event_id) ||
        (queue_id != BS_CORE_QUEUE_GRAPHICS && queue_id != BS_CORE_QUEUE_COMPUTE)) {
        return BS_CORE_ERR_INVALID;
    }
    id<MTLEvent> ev = core_sync_copy_event(d->sync, event_id, NULL);
    if (!ev) return BS_CORE_ERR_INVALID;
    id<MTL4CommandQueue> q = nil;
    bs_lock_t *lk = NULL;
    if (queue_id == BS_CORE_QUEUE_COMPUTE) {
        q  = disp_ensure_compute_queue(d);
        lk = &d->compute_queue_lock;
    } else {
        q  = d->queue;
        lk = disp_qlock(d);
    }
    if (!q || !lk) {
        [ev release];
        return BS_CORE_ERR_DEVICE;
    }
    bs_lock_lock(lk);
    if (is_wait) [q waitForEvent:ev value:value];
    else         [q signalEvent:ev value:value];
    bs_lock_unlock(lk);
    [ev release];
    return BS_CORE_OK;
}

int core_disp_vt_queue_signal_event(bs_core_display_t *d, uint32_t queue_id,
                                    bs_event_id event_id, uint64_t value) {
    return disp_queue_event_op(d, queue_id, event_id, value, 0);
}

int core_disp_vt_queue_wait_event(bs_core_display_t *d, uint32_t queue_id,
                                  bs_event_id event_id, uint64_t value) {
    return disp_queue_event_op(d, queue_id, event_id, value, 1);
}

int core_disp_vt_commit_on_queue(bs_core_display_t *d, uint32_t queue_id,
                                 bs_core_cmd_enc_t *const *encoders, uint32_t encoder_count,
                                 uint64_t frame_n) {
    if (!d) return BS_CORE_ERR_INVALID;
    if (queue_id == BS_CORE_QUEUE_GRAPHICS) {
        core_disp_vt_commit_encoders(d, encoders, encoder_count, frame_n);
        return BS_CORE_OK;
    }
    if (queue_id != BS_CORE_QUEUE_COMPUTE || !disp_ensure_compute_queue(d)) {
        return BS_CORE_ERR_INVALID;
    }
    @autoreleasepool {
        if (d->sync) core_resource_reap_retired(d->res, bs_core_sync_get_contract_v1()->poll_done(d->sync));
        id<MTL4CommandBuffer>  stack_cbs[CORE_DISP_STACK_COMMIT_MAX];
        bs_core_cmd_enc_t     *stack_encs[CORE_DISP_STACK_COMMIT_MAX];
        id<MTL4CommandBuffer> *cbs_ptr  = stack_cbs;
        bs_core_cmd_enc_t    **encs_ptr = stack_encs;
        if (encoder_count > CORE_DISP_STACK_COMMIT_MAX) {
            cbs_ptr  = (id<MTL4CommandBuffer> *)bs_mem_host_alloc(NULL, (uint64_t)encoder_count * sizeof(*cbs_ptr), 16u);
            encs_ptr = (bs_core_cmd_enc_t **)bs_mem_host_alloc(NULL, (uint64_t)encoder_count * sizeof(*encs_ptr), 16u);
            if (!cbs_ptr || !encs_ptr) {
                bs_mem_host_free(NULL, cbs_ptr);
                bs_mem_host_free(NULL, encs_ptr);
                return BS_CORE_ERR_DEVICE;
            }
        }
        uint64_t commit_ops = 0ull;
        uint32_t cb_count = disp_collect_ready_cbs(encoders, encoder_count, frame_n,
                                                   cbs_ptr, encs_ptr, &commit_ops);
        if (__builtin_expect(core_disp_inspect_capture_on(d) && encoder_count > 0u && commit_ops == 0ull, 0)) {
            core_cmd_diag_report(d->nibbler, NULL, BS_CORE_CONTRACT_EMPTY_COMMIT,
                                 encoder_count, (uint32_t)frame_n, cb_count, __func__);
        }
        MTL4CommitOptions *co = nil;
        if (cb_count > 0u) {
            core_resource_commit_residency_if_dirty(d->res);
            co = disp_make_commit_options(d, frame_n, 0);
        }
        bs_lock_lock(&d->compute_queue_lock);
        if (cb_count > 0u && d->compute_queue) {
            if (co) [d->compute_queue commit:cbs_ptr count:(NSUInteger)cb_count options:co];
            else    [d->compute_queue commit:cbs_ptr count:(NSUInteger)cb_count];
            uint64_t comp_seq = 0ull;
            id<MTLSharedEvent> cev = d->sync ? core_sync_ensure_compute_event(d->sync) : nil;
            if (cev) {
                comp_seq = core_sync_next_compute_serial(d->sync);
                [d->compute_queue signalEvent:cev value:comp_seq];
            }
            for (uint32_t i = 0u; i < cb_count; i++) {
                core_cmd_enc_signal_profiler_async(encs_ptr[i], d->compute_queue);
                core_cmd_enc_mark_slot_committed_compute(encs_ptr[i], comp_seq);
            }
        }
        bs_lock_unlock(&d->compute_queue_lock);
        [co release];
        if (cbs_ptr != stack_cbs) {
            bs_mem_host_free(NULL, cbs_ptr);
            bs_mem_host_free(NULL, encs_ptr);
        }
    }
    return BS_CORE_OK;
}
