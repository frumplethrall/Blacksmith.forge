/*
 * Blacksmith/core/src/bs_core_command_enc.m
 * Core Lane 4 (core_command), Layer 4.1: plain Objective-C (-std=c23 -fno-objc-arc)
 * Metal 4 command encoder ring (3-slot allocator/cmdbuf/argtable), Option A
 * binding/state shadow cache, barrier/hazard tracking, deferred uploads,
 * synchronous texture readback with refcounted feedback, and present blits.
 *
 * Strictly depends downward on core_command_{icb,diag}, core_shader, core_resource,
 * core_sync, and bs_core_profiler (zero bs_core_t, zero C++, zero ARC).
 */
#include "bs_core_command_internal.h"
#include "bs_bellows_hash.h"
#include "bs_bellows_os.h"

#include <stdio.h>

/* ============================================================================
 * Refcounted Async Callback Gate & Readback Feedback State
 * ============================================================================ */

core_cmd_cb_gate_t *core_cmd_cb_gate_create(bs_core_cmd_t *cmd) {
    core_cmd_cb_gate_t *g = (core_cmd_cb_gate_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*g));
    if (!g) return NULL;
    g->lock   = (bs_lock_t)BS_LOCK_INIT;
    g->refcnt = 1;
    g->cmd    = cmd;
    return g;
}

void core_cmd_cb_gate_retain(core_cmd_cb_gate_t *gate) {
    if (gate) (void)__atomic_fetch_add(&gate->refcnt, 1, __ATOMIC_RELAXED);
}

void core_cmd_cb_gate_release(core_cmd_cb_gate_t *gate) {
    if (gate && __atomic_sub_fetch(&gate->refcnt, 1, __ATOMIC_ACQ_REL) == 0) bs_mem_host_free(NULL, gate);
}

void core_cmd_cb_gate_close(core_cmd_cb_gate_t *gate) {
    if (!gate) return;
    bs_lock_lock(&gate->lock);
    gate->stopped = 1;
    gate->cmd     = NULL;
    bs_lock_unlock(&gate->lock);
}

static core_cmd_rb_fb_t *cmd_rb_fb_create(void) {
    core_cmd_rb_fb_t *fb = (core_cmd_rb_fb_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*fb));
    if (fb) fb->refcnt = 1;
    return fb;
}

static void cmd_rb_fb_retain(core_cmd_rb_fb_t *fb) {
    if (fb) (void)__atomic_fetch_add(&fb->refcnt, 1, __ATOMIC_RELAXED);
}

static void cmd_rb_fb_release(core_cmd_rb_fb_t *fb) {
    if (fb && __atomic_sub_fetch(&fb->refcnt, 1, __ATOMIC_ACQ_REL) == 0) bs_mem_host_free(NULL, fb);
}

/* ============================================================================
 * Deferred Upload Vector & Pending DS Resolve Helpers (Explicit MRC)
 * ============================================================================ */

static int cmd_def_uploads_push(core_cmd_def_upload_vec_t *v,
                                id<MTLTexture> tex, uint32_t tex_slot,
                                id<MTLBuffer> stg, uint32_t stg_off, uint32_t byte_len,
                                uint32_t w, uint32_t h, uint32_t bpr, uint32_t mip) {
    if (!v || !tex || !stg) return 0;
    if (v->count >= v->cap) {
        uint32_t new_cap = (v->cap == 0u) ? 16u : (v->cap * 2u);
        if (new_cap < v->cap) return 0;
        size_t bytes = (size_t)new_cap * sizeof(core_cmd_def_upload_t);
        core_cmd_def_upload_t *nd = (core_cmd_def_upload_t *)bs_mem_host_alloc(NULL, bytes, 16u);
        if (!nd) return 0;
        if (v->count > 0u) {
            size_t old_bytes = (size_t)v->count * sizeof(core_cmd_def_upload_t);
            (void)bs_mem_copy(NULL, nd, bytes, v->data, old_bytes);
        }
        bs_mem_host_free(NULL, v->data);
        v->data = nd;
        v->cap  = new_cap;
    }
    core_cmd_def_upload_t *dst = &v->data[v->count++];
    dst->tex      = [tex retain];
    dst->tex_slot = tex_slot;
    dst->stg      = [stg retain];
    dst->stg_off  = stg_off;
    dst->byte_len = byte_len;
    dst->w        = w;
    dst->h        = h;
    dst->bpr      = bpr;
    dst->mip      = mip;
    return 1;
}

static void cmd_def_uploads_clear(core_cmd_def_upload_vec_t *v) {
    if (!v) return;
    for (uint32_t i = 0u; i < v->count; i++) {
        [v->data[i].tex release];
        [v->data[i].stg release];
    }
    bs_mem_host_free(NULL, v->data);
    v->data  = NULL;
    v->count = 0u;
    v->cap   = 0u;
}

static void cmd_clear_pend_ds_res(core_cmd_pend_ds_resolve_t *pr) {
    if (!pr) return;
    [pr->d_tex release];
    [pr->s_tex release];
    [pr->res_tex release];
    (void)bs_mem_zero(NULL, pr, sizeof(*pr));
}

/* ============================================================================
 * Atomic Stage Flags, Diagnostics & Manifest Helpers
 * ============================================================================ */

int core_cmd_nibbler_capture_on(const bs_core_cmd_t *cmd) {
    return (cmd && cmd->nibbler && bs_nibbler_get_mode(cmd->nibbler) == BS_NIBBLER_CAPTURE) ? 1 : 0;
}

uint32_t core_cmd_enc_pending_load(const bs_core_cmd_enc_t *enc) {
    return enc ? __atomic_load_n(&enc->pending_stages, __ATOMIC_ACQUIRE) : 0u;
}

void core_cmd_enc_pending_or(bs_core_cmd_enc_t *enc, uint32_t bits) {
    if (enc && bits != 0u) (void)__atomic_fetch_or(&enc->pending_stages, bits, __ATOMIC_ACQ_REL);
}

void core_cmd_enc_pending_and_not(bs_core_cmd_enc_t *enc, uint32_t bits) {
    if (enc && bits != 0u) (void)__atomic_fetch_and(&enc->pending_stages, ~bits, __ATOMIC_ACQ_REL);
}

void core_cmd_enc_note_resource_state(bs_core_cmd_enc_t *enc) {
    core_cmd_enc_pending_or(enc, (uint32_t)MTLStageResourceState);
    if (enc && enc->cmd) {
        (void)__atomic_fetch_or(&enc->cmd->queue_pending_stages,
                                (uint32_t)MTLStageResourceState, __ATOMIC_ACQ_REL);
    }
}

void core_cmd_enc_note_present_swap(bs_core_cmd_enc_t *enc, bs_tex_id back_tex_id) {
    if (!enc || !BS_TEX_ID_IS_VALID(back_tex_id)) return;
    if (BS_TEX_ID_IS_VALID(enc->last_rt_only_tex) &&
        enc->last_rt_only_tex.raw == back_tex_id.raw) {
        enc->cross_frame_frag_swapped = 1u;
    }
}

void core_cmd_enc_report(bs_core_cmd_enc_t *enc, uint32_t code, uint32_t slot,
                         uint32_t gen, uint32_t detail_u, const char *op) {
    bs_nibbler_t *nib = (enc && enc->cmd) ? enc->cmd->nibbler : NULL;
    uint64_t *vc      = enc ? &enc->receipts.contract_violations : NULL;
    core_cmd_diag_report(nib, vc, code, slot, gen, detail_u, op);
}

/* ============================================================================
 * Readback Event Helpers & Slot Arg-Table Priming
 * ============================================================================ */

static int cmd_rb_val_done(const bs_core_cmd_enc_t *e, uint64_t v) {
    if (v == 0ull || !e) return 1;
    if (e->rb_ev && e->rb_ev.signaledValue >= v) return 1;
    if (e->rb_fb && __atomic_load_n(&e->rb_fb->fb_done_val, __ATOMIC_ACQUIRE) >= v) return 1;
    return 0;
}

static int cmd_wait_rb_ev(bs_core_cmd_t *cmd, bs_core_cmd_enc_t *e,
                          uint64_t target_val, uint32_t timeout_ms) {
    if (!e || target_val == 0ull) return BS_CORE_OK;
    if (cmd_rb_val_done(e, target_val)) return BS_CORE_OK;
    if (!cmd || !e->rb_ev) return BS_CORE_ERR_INVALID;
    uint64_t t0 = bs_nibbler_station_begin(cmd->nibbler);
    int rc = core_sync_wait_shared_event(e->rb_ev,
                                         cmd->sync ? core_sync_event_listener(cmd->sync) : nil,
                                         target_val, timeout_ms, cmd->cfg.stop_flag);
    if (__builtin_expect(t0 != 0ull, 0)) {
        bs_nibbler_station_end(cmd->nibbler, "core.contract", "gpu_wait_stall", 8000u, t0,
                               (uint32_t)target_val, 0u, __func__);
    }
    return (rc == BS_CORE_OK || cmd_rb_val_done(e, target_val)) ? BS_CORE_OK : rc;
}

int core_cmd_enc_rb_pending(const bs_core_cmd_enc_t *e) {
    if (!e) return 0;
    uint64_t val = __atomic_load_n(&e->rb_inflight_val, __ATOMIC_ACQUIRE);
    if (val == 0ull || !e->rb_ev) return 0;
    if (cmd_rb_val_done(e, val)) {
        bs_core_cmd_enc_t *me = (bs_core_cmd_enc_t *)e;
        (void)__atomic_compare_exchange_n(&me->rb_inflight_val, &val, 0ull, 1,
                                          __ATOMIC_RELEASE, __ATOMIC_RELAXED);
        return 0;
    }
    return 1;
}

static void cmd_enc_format_icb_stats(const bs_core_cmd_enc_t *e, char *buf, size_t cap) {
    if (!buf || cap == 0u) return;
    buf[0] = '\0';
    if (!e || !e->icb) return;
    core_cmd_icb_format_stats(e->icb, bs_core_profiler_done_slot(e->profiler), buf, cap);
}

static size_t cmd_align16(size_t n) {
    return (n + 15u) & ~(size_t)15u;
}

static int cmd_enc_alloc_shadow_tables(bs_core_cmd_t *cmd, bs_core_cmd_enc_t *e) {
    const bs_core_hw_scope_t *hs = &cmd->cfg.hw_scope;
    e->max_arg_buf_binds = hs->max_arg_buf_binds ? hs->max_arg_buf_binds : 31u;
    e->max_arg_tex_binds = hs->max_arg_tex_binds ? hs->max_arg_tex_binds : 128u;
    e->max_arg_smp_binds = hs->max_arg_smp_binds ? hs->max_arg_smp_binds : 16u;
    e->buf_word_count    = (e->max_arg_buf_binds + 31u) / 32u;
    e->tex_chunk_count   = (e->max_arg_tex_binds + 31u) / 32u;
    e->smp_word_count    = (e->max_arg_smp_binds + 31u) / 32u;
    size_t n = (size_t)CORE_CMD_MAX_IN_FLIGHT;
    size_t sz_ba = cmd_align16(n * e->max_arg_buf_binds * sizeof(uint64_t));
    size_t sz_bw = cmd_align16(n * e->buf_word_count    * sizeof(uint32_t));
    size_t sz_tr = cmd_align16(n * e->max_arg_tex_binds * sizeof(uint64_t));
    size_t sz_tc = cmd_align16(n * e->tex_chunk_count   * sizeof(uint32_t));
    size_t sz_tn = cmd_align16(n * e->tex_chunk_count   * sizeof(bs_nibble128_t));
    size_t sz_td = cmd_align16(n * e->tex_chunk_count   * sizeof(bs_nibble2b64_t));
    size_t sz_sr = cmd_align16(n * e->max_arg_smp_binds * sizeof(uint64_t));
    size_t sz_sw = cmd_align16(n * e->smp_word_count    * sizeof(uint32_t));
    uint8_t *p = (uint8_t *)bs_mem_host_calloc(
        NULL, 1u, sz_ba + 4u * sz_bw + sz_tr + 2u * sz_tc + sz_tn + sz_td + sz_sr + sz_sw);
    if (!p) return 0;
    e->at_shadow_slab = p;
    e->at_buf_addr = (uint64_t *)p;        p += sz_ba;
    e->at_buf_valid = (uint32_t *)p;       p += sz_bw;
    e->at_buf_real_mask = (uint32_t *)p;   p += sz_bw;
    e->at_buf_inline_mask = (uint32_t *)p; p += sz_bw;
    e->at_ext_buf_valid = (uint32_t *)p;   p += sz_bw;
    e->at_tex_rid = (uint64_t *)p;         p += sz_tr;
    e->at_tex_valid = (uint32_t *)p;       p += sz_tc;
    e->at_tex_real_mask = (uint32_t *)p;   p += sz_tc;
    e->at_tex_nibble = (bs_nibble128_t *)p;  p += sz_tn;
    e->at_tex_dtype = (bs_nibble2b64_t *)p;  p += sz_td;
    e->at_smp_rid = (uint64_t *)p;         p += sz_sr;
    e->at_smp_valid = (uint32_t *)p;
    return 1;
}

static void cmd_enc_free_shadow_tables(bs_core_cmd_enc_t *e) {
    bs_mem_host_free(NULL, e->at_shadow_slab);
    (void)bs_mem_zero(NULL, &e->at_shadow_slab,
                      (size_t)((uint8_t *)&e->at_tex_epoch_seen - (uint8_t *)&e->at_shadow_slab));
}

static void cmd_enc_reset_slot_arg_cache(bs_core_cmd_enc_t *e, uint32_t s) {
    /* Preserve at_buf_inline_mask[s]: arg_tables[s] is still in flight on the GPU and
     * keeps staging pointers until cmd_enc_reprime_inline_slots() re-primes them on wrap. */
    for (uint32_t w = 0u; w < e->buf_word_count; w++) {
        CMD_AT_BUF_WORD(e->at_buf_valid, e, s, w)     = 0u;
        CMD_AT_BUF_WORD(e->at_buf_real_mask, e, s, w) = 0u;
        CMD_AT_BUF_WORD(e->at_ext_buf_valid, e, s, w) = 0u;
    }
    for (uint32_t c = 0u; c < e->tex_chunk_count; c++) {
        CMD_AT_TEX_CHUNK(e->at_tex_valid, e, s, c)     = 0u;
        CMD_AT_TEX_CHUNK(e->at_tex_real_mask, e, s, c) = 0u;
        bs_nibble128_reset(&CMD_AT_TEX_CHUNK(e->at_tex_nibble, e, s, c));
        bs_nibble2b64_reset(&CMD_AT_TEX_CHUNK(e->at_tex_dtype, e, s, c));
    }
    for (uint32_t w = 0u; w < e->smp_word_count; w++) {
        CMD_AT_SMP_WORD(e->at_smp_valid, e, s, w) = 0u;
    }
    e->arg_table_dirty |= CORE_CMD_DIRTY_MANIFEST;
}

static void cmd_enc_fold_receipts(bs_core_cmd_enc_t *e) {
    if (!e || !e->cmd || !e->cmd->cfg.stat_draws_encoded) return;
    uint64_t tot = e->receipts.draws + e->receipts.draws_indexed +
                   e->receipts.draws_indirect + e->receipts.draws_mesh +
                   e->receipts.draws_mesh_indirect;
    uint64_t delta = tot - e->folded_draws;
    if (delta > 0ull) {
        __atomic_fetch_add(e->cmd->cfg.stat_draws_encoded, delta, __ATOMIC_RELAXED);
        e->folded_draws = tot;
    }
    if (__builtin_expect(core_cmd_nibbler_capture_on(e->cmd), 0)) {
        bs_core_icb_stats_t ist = { 0 };
        if (e->icb) core_cmd_icb_get_stats(e->icb, &ist);
        int is_p = (e == e->cmd->primary_enc);
        core_cmd_enc_counters_t cur = {
            e->enc_arg_writes, e->enc_arg_skips, e->enc_state_skips, e->enc_barriers_frag, e->enc_barriers_vtx,
            e->enc_barriers_comp, e->enc_barriers_intra, e->enc_blit_encs, e->enc_comp_encs, e->enc_blit_range_flushes,
            e->enc_comp_ops, ist.exec_batches, ist.cpu_batches,
            is_p ? __atomic_load_n(&e->cmd->stat_argbuf_batches, __ATOMIC_RELAXED) : 0ull,
            is_p ? __atomic_load_n(&e->cmd->stat_argbuf_entries, __ATOMIC_RELAXED) : 0ull };
        core_cmd_diag_flush_enc_counters(e->cmd->nibbler, &cur, &e->nib_prev_cnt);
    }
}

static void cmd_enc_prime_arg_tables(bs_core_cmd_t *cmd, bs_core_cmd_enc_t *enc) {
    if (!cmd || !enc || !cmd->res) return;
    uint64_t gaddr = core_resource_guard_buf_addr(cmd->res);
    MTLResourceID trid;
    trid._impl = core_resource_placeholder_tex_rid(cmd->res);
    MTLResourceID srid;
    srid._impl = core_resource_default_sampler_rid(cmd->res);
    if (gaddr == 0ull || trid._impl == 0ull || srid._impl == 0ull) return;
    for (uint32_t i = 0u; i < CORE_CMD_MAX_IN_FLIGHT; i++) {
        id<MTL4ArgumentTable> at = enc->arg_tables[i];
        if (!at) continue;
        uint64_t *brow = CMD_AT_BUF_ROW(enc, i);
        for (uint32_t b = 0u; b < enc->max_arg_buf_binds; b++) {
            [at setAddress:gaddr atIndex:b];
            brow[b] = gaddr;
        }
        uint64_t *trow = CMD_AT_TEX_ROW(enc, i);
        for (uint32_t t = 0u; t < enc->max_arg_tex_binds; t++) {
            [at setTexture:trid atIndex:t];
            trow[t] = trid._impl;
        }
        uint64_t *srow = CMD_AT_SMP_ROW(enc, i);
        for (uint32_t s = 0u; s < enc->max_arg_smp_binds; s++) {
            [at setSamplerState:srid atIndex:s];
            srow[s] = srid._impl;
        }
        for (uint32_t w = 0u; w < enc->buf_word_count; w++) {
            CMD_AT_BUF_WORD(enc->at_buf_inline_mask, enc, i, w) = 0u;
        }
        cmd_enc_reset_slot_arg_cache(enc, i);
    }
    enc->at_tex_epoch_seen = __atomic_load_n(&cmd->tex_bind_epoch, __ATOMIC_ACQUIRE);
}

/* ============================================================================
 * Encoder Create / Destroy
 * ============================================================================ */

static int cmd_enc_init_slots(bs_core_cmd_t *cmd, bs_core_cmd_enc_t *e) {
    if (!cmd_enc_alloc_shadow_tables(cmd, e)) return 0;
    NSError *err = nil;
    MTL4ArgumentTableDescriptor *atd = [[MTL4ArgumentTableDescriptor alloc] init];
    if (!atd) return 0;
    atd.maxBufferBindCount       = e->max_arg_buf_binds;
    atd.maxTextureBindCount      = e->max_arg_tex_binds;
    atd.maxSamplerStateBindCount = e->max_arg_smp_binds;
    atd.initializeBindings       = YES;

    int ok = 1;
    for (uint32_t i = 0u; i < CORE_CMD_MAX_IN_FLIGHT; i++) {
        e->allocators[i]   = [cmd->device newCommandAllocator];
        e->cmd_bufs[i]     = [cmd->device newCommandBuffer];
        e->arg_tables[i]   = [cmd->device newArgumentTableWithDescriptor:atd error:&err];
        e->slot_frame_n[i] = 0ull;
        if (!e->allocators[i] || !e->cmd_bufs[i] || !e->arg_tables[i]) {
            bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                             "enc_slot_metal4_init_fail", __func__, i, 0u,
                             BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
            ok = 0;
            break;
        }
    }
    [atd release];
    return ok;
}

bs_core_cmd_enc_t *core_cmd_enc_create(bs_core_cmd_t *cmd, uint32_t enc_stats_enable) {
    if (!cmd || !cmd->device) return NULL;
    bs_core_cmd_enc_t *e = (bs_core_cmd_enc_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*e));
    if (!e) return NULL;
    e->cmd                  = cmd;
    e->rb_fb                = cmd_rb_fb_create();
    e->icb                  = core_cmd_icb_create(cmd->device, cmd->sync, cmd->res,
                                                  cmd->nibbler, cmd->cfg.no_icb ? 1 : 0);
    e->strict_comp_barriers = cmd->cfg.strict_comp_barriers ? 1 : 0;
    if (!e->rb_fb || !e->icb) {
        core_cmd_enc_destroy(e);
        return NULL;
    }

    @autoreleasepool {
        e->mem_lane = core_resource_mem_lane_create(cmd->res);
        if (!e->mem_lane || !cmd_enc_init_slots(cmd, e)) {
            core_cmd_enc_destroy(e);
            return NULL;
        }
        cmd_enc_prime_arg_tables(cmd, e);
        e->reusable_pass_desc = [[MTL4RenderPassDescriptor alloc] init];
        e->reusable_color_map = [[MTLLogicalToPhysicalColorAttachmentMap alloc] init];
        if (!e->reusable_pass_desc || !e->reusable_color_map) {
            core_cmd_enc_destroy(e);
            return NULL;
        }
        e->enc_stats_enable = enc_stats_enable ? 1u : 0u;
        e->profiler = bs_core_profiler_create(cmd->device, cmd->cfg.capture_dir,
                                              cmd->cfg.pass_timing_enable ? 1 : 0,
                                              cmd->cfg.pass_timing_frame,
                                              (cmd->primary_enc == NULL) ? 1 : 0,
                                              cmd->cfg.prof_precise ? 1 : 0);
    }
    return e;
}

static void cmd_enc_log_stats(const bs_core_cmd_enc_t *e) {
    const bs_core_cmd_t *cmd = e->cmd;
    bs_core_icb_stats_t ist;
    (void)bs_mem_zero(NULL, &ist, sizeof(ist));
    if (e->icb) core_cmd_icb_get_stats(e->icb, &ist);
    uint64_t p_open = (cmd && cmd->cfg.stat_passes_opened) ? *cmd->cfg.stat_passes_opened : 0ull;
    uint64_t p_coal = (cmd && cmd->cfg.stat_passes_coalesced)
                          ? *cmd->cfg.stat_passes_coalesced : 0ull;
    bs_nibbler_fault(cmd ? cmd->nibbler : NULL, "core.command", BS_NIB_LEVEL_INFO,
                     "enc_teardown_stats", __func__, (uint32_t)p_open, (uint32_t)p_coal,
                     BS_NIB_FMT_U16_PAIR, "icb_cpu_batches",
                     (((uint32_t)ist.exec_batches & 0xFFFFu) << 16) | ((uint32_t)ist.cpu_batches & 0xFFFFu));
}

void core_cmd_enc_destroy(bs_core_cmd_enc_t *e) {
    if (!e) return;
    bs_core_cmd_t *cmd = e->cmd;
    @autoreleasepool {
        cmd_def_uploads_clear(&e->def_uploads);
        cmd_clear_pend_ds_res(&e->pend_ds_res);
        e->guard_addr = 0ull;
        core_cmd_enc_close_encoders(e);
        cmd_enc_fold_receipts(e);
        if (e->profiler) {
            char icb_str[384];
            cmd_enc_format_icb_stats(e, icb_str, sizeof(icb_str));
            bs_core_icb_stats_t ist;
            (void)bs_mem_zero(NULL, &ist, sizeof(ist));
            if (e->icb) core_cmd_icb_get_stats(e->icb, &ist);
            uint64_t done_n = (cmd && cmd->sync)
                                  ? bs_core_sync_get_contract_v1()->done_serial(cmd->sync) : 0ull;
            bs_core_profiler_destroy(e->profiler, done_n, icb_str, ist.cpu_batches);
            e->profiler = NULL;
        }
        if (e->enc_stats_enable) cmd_enc_log_stats(e);
        if (e->icb) { core_cmd_icb_destroy(e->icb); e->icb = NULL; }
        if (e->cmdbuf_open && e->cmd_bufs[e->cur_slot]) {
            [e->cmd_bufs[e->cur_slot] endCommandBuffer];
            e->cmdbuf_open = 0;
        }
        [e->rb_ev release]; e->rb_ev = nil;
        cmd_rb_fb_release(e->rb_fb); e->rb_fb = NULL;
        if (e->mem_lane) { core_resource_mem_lane_destroy(e->mem_lane); e->mem_lane = NULL; }
        core_cmd_enc_clear_pass_desc_refs(e);
        [e->reusable_pass_desc release]; e->reusable_pass_desc = nil;
        [e->reusable_color_map release]; e->reusable_color_map = nil;
        for (uint32_t i = 0u; i < CORE_CMD_MAX_IN_FLIGHT; i++) {
            [e->ml_arg_tables[i] release]; e->ml_arg_tables[i] = nil;
            [e->arg_tables[i] release];    e->arg_tables[i]    = nil;
            [e->cmd_bufs[i] release];      e->cmd_bufs[i]      = nil;
            [e->allocators[i] release];    e->allocators[i]    = nil;
        }
    }
    cmd_enc_free_shadow_tables(e);
    bs_mem_host_free(NULL, e);
}

/* ============================================================================
 * Recording Lifecycle & Command-Buffer Slot Ring
 * ============================================================================ */

void core_cmd_enc_begin(bs_core_cmd_enc_t *e) {
    if (e) core_cmd_enc_ensure_cmdbuf(e);
}

void core_cmd_enc_end(bs_core_cmd_enc_t *e) {
    if (!e) return;
    core_cmd_enc_close_encoders(e);
    cmd_enc_fold_receipts(e);
    if (e->cmdbuf_open) {
        [e->cmd_bufs[e->cur_slot] endCommandBuffer];
        e->cmdbuf_open  = 0;
        e->cmdbuf_ready = 1;
    }
}

void core_cmd_enc_get_receipts(const bs_core_cmd_enc_t *e, bs_core_enc_receipts_t *out) {
    if (!out) return;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    if (!e) return;
    (void)bs_mem_copy(NULL, out, sizeof(*out), &e->receipts, sizeof(*out));
    out->barriers_frag  = e->enc_barriers_frag;
    out->barriers_vtx   = e->enc_barriers_vtx;
    out->barriers_comp  = e->enc_barriers_comp;
    out->barriers_intra = e->enc_barriers_intra;
    out->blit_encs      = e->enc_blit_encs;
    out->comp_encs      = e->enc_comp_encs;
}

void core_cmd_enc_end_pass(bs_core_cmd_enc_t *e) {
    core_cmd_enc_close_encoders(e);
}

int core_cmd_enc_is_active(const bs_core_cmd_enc_t *e) {
    return (e && (e->cmdbuf_open || e->cmdbuf_ready)) ? 1 : 0;
}

uint64_t core_cmd_enc_take_unfolded_ops(bs_core_cmd_enc_t *e) {
    if (!e) return 0ull;
    uint64_t ops = e->receipts.passes_opened + e->receipts.draws + e->receipts.draws_indexed +
                   e->receipts.draws_indirect + e->receipts.draws_mesh +
                   e->receipts.draws_mesh_indirect + e->receipts.dispatches +
                   e->receipts.dispatches_indirect + e->receipts.blits + e->receipts.rt_builds;
    if (ops <= e->folded_ops) return 0ull;
    uint64_t delta = ops - e->folded_ops;
    e->folded_ops  = ops;
    return delta;
}

void core_cmd_enc_signal_profiler_async(bs_core_cmd_enc_t *e, id<MTL4CommandQueue> queue) {
    if (e && e->profiler && queue && bs_core_profiler_needs_dump(e->profiler)) {
        bs_core_profiler_signal_async(e->profiler, queue);
    }
}

void core_cmd_enc_begin_external_profiler_pass(bs_core_cmd_enc_t *e, id<MTL4CommandBuffer> cb,
                                               uint32_t kind, uint32_t c0, uint32_t c1,
                                               uint32_t dslot, uint32_t w, uint32_t h) {
    if (e && e->profiler && cb) {
        bs_core_profiler_begin_pass(e->profiler, cb, kind, c0, c1, 0u, dslot, w, h, 0u);
    }
}

void core_cmd_enc_end_external_profiler_pass(bs_core_cmd_enc_t *e, id<MTL4CommandBuffer> cb,
                                             uint32_t ops) {
    if (e && e->profiler && cb) {
        bs_core_profiler_end_pass(e->profiler, cb, ops);
    }
}

static void cmd_enc_maybe_dump_profiler(bs_core_cmd_enc_t *e, int force) {
    if (!e || !e->profiler || !bs_core_profiler_needs_dump(e->profiler)) return;
    if (!force && bs_core_profiler_is_window_active(e->profiler) && e->cmd && e->cmd->sync) {
        uint64_t df = bs_core_profiler_done_frame(e->profiler);
        if (df > 0ull) (void)bs_core_sync_get_contract_v1()->wait_frame(e->cmd->sync, df, 5000u);
    }
    char icb_str[384];
    cmd_enc_format_icb_stats(e, icb_str, sizeof(icb_str));
    bs_core_icb_stats_t ist;
    (void)bs_mem_zero(NULL, &ist, sizeof(ist));
    if (e->icb) core_cmd_icb_get_stats(e->icb, &ist);
    uint64_t done_n = (e->cmd && e->cmd->sync)
                          ? bs_core_sync_get_contract_v1()->done_serial(e->cmd->sync) : 0ull;
    bs_core_profiler_dump_if_ready(e->profiler, done_n, force, icb_str, ist.cpu_batches);
}

int core_cmd_enc_profile_frame(bs_core_cmd_enc_t *e, const char *out_path, uint32_t precise_disps) {
    if (!e || !e->cmd) return BS_CORE_ERR_INVALID;
    if (out_path && out_path[0] != '\0') {
        if (!e->profiler) {
            e->profiler = bs_core_profiler_create(e->cmd->device, NULL, 1, UINT64_MAX,
                                                  (e == e->cmd->primary_enc) ? 1 : 0,
                                                  precise_disps ? 1 : 0);
            if (!e->profiler) return BS_CORE_ERR_DEVICE;
        }
        return (bs_core_profiler_begin_window(e->profiler, out_path, precise_disps ? 1 : 0) == 0)
                   ? BS_CORE_OK : BS_CORE_ERR_INVALID;
    }
    if (!e->profiler || !bs_core_profiler_is_window_active(e->profiler)) return BS_CORE_OK;
    uint64_t done_n = 0ull;
    if (e->cmd->sync) {
        const bs_core_sync_contract_v1_t *svt = bs_core_sync_get_contract_v1();
        uint64_t df = bs_core_profiler_done_frame(e->profiler);
        if (bs_core_profiler_needs_dump(e->profiler) && df > 0ull) (void)svt->wait_frame(e->cmd->sync, df, 5000u);
        done_n = svt->done_serial(e->cmd->sync);
    }
    char icb_str[384];
    cmd_enc_format_icb_stats(e, icb_str, sizeof(icb_str));
    bs_core_icb_stats_t ist;
    (void)bs_mem_zero(NULL, &ist, sizeof(ist));
    if (e->icb) core_cmd_icb_get_stats(e->icb, &ist);
    bs_core_profiler_end_window(e->profiler, done_n, icb_str, ist.cpu_batches);
    return BS_CORE_OK;
}

static void cmd_enc_wait_slot_ready(bs_core_cmd_t *cmd, bs_core_cmd_enc_t *e, uint32_t s) {
    uint64_t alloc_wait_t0 = bs_nibbler_station_begin(cmd->nibbler);
    if (e->slot_rb_val[s] > 0ull && e->rb_ev) {
        int rb_rc = cmd_wait_rb_ev(cmd, e, e->slot_rb_val[s], 15000u);
        if (rb_rc != BS_CORE_OK) {
            bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                             "enc_rb_wait_timeout", __func__, s, (uint32_t)e->slot_rb_val[s],
                             BS_NIB_FMT_I32, "rc", (uint32_t)rb_rc);
        }
        e->slot_rb_val[s] = 0ull;
    }
    uint64_t wait_cn = e->slot_compute_n[s];
    if (wait_cn > 0ull) {
        int comp_rc = cmd->sync
                          ? bs_core_sync_get_contract_v1()->wait_compute(cmd->sync, wait_cn, 5000u)
                          : BS_CORE_ERR_INVALID;
        if (comp_rc != BS_CORE_OK) {
            bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                             "enc_comp_wait_timeout", __func__, s, (uint32_t)wait_cn,
                             BS_NIB_FMT_I32, "rc", (uint32_t)comp_rc);
        }
        e->slot_compute_n[s] = 0ull;
    }
    uint64_t wait_n = e->slot_frame_n[s];
    if (wait_n > 0ull && cmd->sync) {
        const bs_core_sync_contract_v1_t *svt = bs_core_sync_get_contract_v1();
        while (svt->wait_frame(cmd->sync, wait_n, 5000u) != BS_CORE_OK &&
               !(cmd->cfg.stop_flag && __atomic_load_n(cmd->cfg.stop_flag, __ATOMIC_ACQUIRE))) {}
        uint64_t done_n = svt->done_serial(cmd->sync);
        if (cmd->cfg.stat_last_done_n) {
            __atomic_store_n(cmd->cfg.stat_last_done_n, done_n, __ATOMIC_RELAXED);
        }
        core_resource_reap_retired(cmd->res, done_n);
    }
    if (__builtin_expect(alloc_wait_t0 != 0ull, 0)) {
        bs_nibbler_station_end(cmd->nibbler, "core.contract", "allocator_wait", 4000u,
                               alloc_wait_t0, s, (uint32_t)wait_n, __func__);
    }
}

static void cmd_enc_reprime_inline_slots(bs_core_cmd_enc_t *e, uint32_t s) {
    uint64_t gaddr = core_cmd_enc_guard_addr(e);
    if (gaddr == 0ull || !e->arg_tables[s]) return;
    uint64_t *brow = CMD_AT_BUF_ROW(e, s);
    for (uint32_t w = 0u; w < e->buf_word_count; w++) {
        uint32_t mask = CMD_AT_BUF_WORD(e->at_buf_inline_mask, e, s, w);
        if (mask == 0u) continue;
        while (mask != 0u) {
            uint32_t lo  = (uint32_t)__builtin_ctz(mask);
            uint32_t b   = w * 32u + lo;
            uint32_t bit = 1u << lo;
            mask &= mask - 1u;
            if (b < e->max_arg_buf_binds) {
                [e->arg_tables[s] setAddress:gaddr atIndex:b];
                brow[b] = gaddr;
            }
            CMD_AT_BUF_WORD(e->at_buf_valid, e, s, w)     &= ~bit;
            CMD_AT_BUF_WORD(e->at_buf_real_mask, e, s, w) &= ~bit;
        }
        CMD_AT_BUF_WORD(e->at_buf_inline_mask, e, s, w) = 0u;
    }
}

static void cmd_enc_seed_cb_pending(bs_core_cmd_t *cmd, bs_core_cmd_enc_t *e, uint64_t sub_n) {
    if (e != cmd->primary_enc) {
        uint32_t par_after = (uint32_t)(MTLStageFragment | MTLStageBlit | MTLStageDispatch |
                                        MTLStageAccelerationStructure | MTLStageResourceState);
        if ((cmd->cfg.cap_flags & BS_CORE_CAP_ML_ENCODER) != 0u) {
            par_after |= (uint32_t)MTLStageMachineLearning;
        }
        core_cmd_enc_pending_or(e, par_after | 0x80000000u);
        return;
    }
    uint32_t q_pend = __atomic_exchange_n(&cmd->queue_pending_stages, 0u, __ATOMIC_ACQ_REL);
    if (q_pend != 0u) {
        if ((q_pend & ~(uint32_t)MTLStageFragment) != 0u) e->cross_frame_frag_swapped = 0u;
        core_cmd_enc_pending_or(e, q_pend | 0x80000000u);
    }
    if (sub_n > 0ull) {
        core_cmd_enc_pending_or(e, (uint32_t)MTLStageFragment | 0x80000000u);
    }
}

void core_cmd_enc_ensure_cmdbuf(bs_core_cmd_enc_t *e) {
    if (!e || !e->cmd || __builtin_expect(e->cmdbuf_open, 1)) return;
    bs_core_cmd_t *cmd = e->cmd;

    if (__builtin_expect(e->profiler != NULL, 0)) cmd_enc_maybe_dump_profiler(e, 0);
    uint32_t s = e->cur_slot;
    cmd_enc_wait_slot_ready(cmd, e, s);
    if (__builtin_expect(e->profiler != NULL, 0)) cmd_enc_maybe_dump_profiler(e, 0);

    [e->allocators[s] reset];
    core_resource_mem_lane_reset_slice(e->mem_lane, s);
    cmd_enc_reprime_inline_slots(e, s);
    if (e->icb) core_cmd_icb_on_begin_slot(e->icb, s);

    id<MTLLogState> ls = __builtin_expect(core_shader_has_log_state(cmd->shader), 0)
                             ? core_shader_copy_log_state(cmd->shader) : nil;
    if (ls) {
        @autoreleasepool {
            MTL4CommandBufferOptions *cb_opts = [[MTL4CommandBufferOptions alloc] init];
            cb_opts.logState = ls;
            [e->cmd_bufs[s] beginCommandBufferWithAllocator:e->allocators[s] options:cb_opts];
            [cb_opts release];
        }
        [ls release];
    } else {
        [e->cmd_bufs[s] beginCommandBufferWithAllocator:e->allocators[s]];
    }
    e->cmdbuf_open     = 1;
    e->arg_table_dirty = CORE_CMD_DIRTY_ARGS | CORE_CMD_DIRTY_MANIFEST;
    (void)bs_mem_zero(NULL, &e->cb_trace[s], offsetof(core_cmd_cb_trace_t, disp));
    uint64_t sub_n = cmd->sync ? bs_core_sync_get_contract_v1()->submitted_serial(cmd->sync) : 0ull;
    cmd_enc_seed_cb_pending(cmd, e, sub_n);
    if (__builtin_expect(e->profiler != NULL, 0)) {
        bs_core_profiler_maybe_begin_frame(e->profiler, sub_n + 1ull);
    }
}

/* ============================================================================
 * Stage Masks, Ready CB Handoff & Pass Descriptor Cleanup
 * ============================================================================ */

MTLStages core_cmd_enc_render_stages(const bs_core_cmd_enc_t *e) {
    return (e && e->cmd && (e->cmd->cfg.cap_flags & BS_CORE_CAP_MESH))
        ? (MTLStageVertex | MTLStageFragment | MTLStageObject | MTLStageMesh)
        : (MTLStageVertex | MTLStageFragment);
}

MTLStages core_cmd_enc_pre_frag_stages(const bs_core_cmd_enc_t *e) {
    return (e && e->cmd && (e->cmd->cfg.cap_flags & BS_CORE_CAP_MESH))
        ? (MTLStageVertex | MTLStageObject | MTLStageMesh)
        : MTLStageVertex;
}

MTLRenderStages core_cmd_enc_arg_render_stages(const bs_core_cmd_enc_t *e) {
    return (e && e->cmd && (e->cmd->cfg.cap_flags & BS_CORE_CAP_MESH))
        ? (MTLRenderStageVertex | MTLRenderStageFragment | MTLRenderStageObject | MTLRenderStageMesh)
        : (MTLRenderStageVertex | MTLRenderStageFragment);
}

MTLMultisampleDepthResolveFilter core_cmd_enc_map_dres_filter(uint32_t m) {
    if (m == BS_CORE_DS_RESOLVE_MIN) return MTLMultisampleDepthResolveFilterMin;
    if (m == BS_CORE_DS_RESOLVE_MAX) return MTLMultisampleDepthResolveFilterMax;
    return MTLMultisampleDepthResolveFilterSample0;
}

id<MTL4CommandBuffer> NS_RETURNS_NOT_RETAINED core_cmd_enc_take_ready_cb(bs_core_cmd_enc_t *e,
                                                                         uint64_t frame_n) {
    if (!e) return nil;
    if (e->cmdbuf_open) {
        core_cmd_enc_close_encoders(e);
        [e->cmd_bufs[e->cur_slot] endCommandBuffer];
        e->cmdbuf_open  = 0;
        e->cmdbuf_ready = 1;
    }
    cmd_enc_fold_receipts(e);
    if (!e->cmdbuf_ready) return nil;
    if (e->profiler) bs_core_profiler_mark_committed(e->profiler, frame_n, e->cur_slot);
    return e->cmd_bufs[e->cur_slot];
}

void core_cmd_enc_mark_slot_committed(bs_core_cmd_enc_t *e, uint64_t frame_n) {
    if (!e) return;
    if (e->cmd && e != e->cmd->primary_enc) {
        uint32_t tail = (core_cmd_enc_pending_load(e) & ~0x80000000u) | e->render_consumed_comp_blit;
        if (tail == 0u) tail = (uint32_t)MTLStageFragment;
        (void)__atomic_fetch_or(&e->cmd->queue_pending_stages, tail, __ATOMIC_ACQ_REL);
    }
    uint32_t s = e->cur_slot;
    cmd_enc_reset_slot_arg_cache(e, s);
    e->slot_frame_n[s]   = frame_n;
    e->slot_compute_n[s] = 0ull;
    e->cmdbuf_ready      = 0;
    e->cur_slot          = (s + 1u) % CORE_CMD_MAX_IN_FLIGHT;
}

void core_cmd_enc_mark_slot_committed_compute(bs_core_cmd_enc_t *e, uint64_t compute_seq) {
    if (!e) return;
    uint32_t s = e->cur_slot;
    cmd_enc_reset_slot_arg_cache(e, s);
    e->slot_frame_n[s]   = 0ull;
    e->slot_compute_n[s] = compute_seq;
    e->cmdbuf_ready      = 0;
    e->cur_slot          = (s + 1u) % CORE_CMD_MAX_IN_FLIGHT;
}

void core_cmd_enc_queue_ds_resolve(bs_core_cmd_enc_t *e, id<MTLTexture> res_tex,
                                   NSUInteger r_lvl, NSUInteger r_slc,
                                   id<MTLTexture> tex, NSUInteger lvl, NSUInteger slc,
                                   uint32_t mode, int is_stencil) {
    if (!e || !res_tex || !tex) return;
    core_cmd_pend_ds_resolve_t *pr = &e->pend_ds_res;
    pr->active = 1u;
    [res_tex retain];
    [pr->res_tex release];
    pr->res_tex = res_tex;
    pr->r_lvl   = r_lvl;
    pr->r_slc   = r_slc;
    if (is_stencil) {
        [tex retain];
        [pr->s_tex release];
        pr->s_tex  = tex;
        pr->s_lvl  = lvl;
        pr->s_slc  = slc;
        pr->s_mode = mode;
    } else {
        [tex retain];
        [pr->d_tex release];
        pr->d_tex  = tex;
        pr->d_lvl  = lvl;
        pr->d_slc  = slc;
        pr->d_mode = mode;
    }
}

void core_cmd_enc_clear_pass_desc_refs(bs_core_cmd_enc_t *e) {
    if (!e || !e->reusable_pass_desc) return;
    uint8_t cm = (uint8_t)(e->rpd_dirty_color_mask | e->rpd_dirty_resolve_mask);
    uint8_t dm = e->rpd_dirty_ds_mask;
    uint8_t em = e->rpd_dirty_ext_refs;
    if ((cm | dm | em) == 0u) return;
    MTL4RenderPassDescriptor *rpd = e->reusable_pass_desc;
    while (cm) {
        uint32_t i = (uint32_t)__builtin_ctz((unsigned)cm);
        cm &= (uint8_t)(cm - 1u);
        MTLRenderPassColorAttachmentDescriptor *ca = rpd.colorAttachments[i];
        if (e->rpd_dirty_color_mask & (uint8_t)(1u << i)) ca.texture = nil;
        if (e->rpd_dirty_resolve_mask & (uint8_t)(1u << i)) {
            ca.resolveTexture    = nil;
            ca.resolveDepthPlane = 0u;
        }
    }
    if (dm & 1u) rpd.depthAttachment.texture          = nil;
    if (dm & 2u) rpd.depthAttachment.resolveTexture   = nil;
    if (dm & 4u) rpd.stencilAttachment.texture        = nil;
    if (dm & 8u) rpd.stencilAttachment.resolveTexture = nil;
    if (em & 1u) rpd.visibilityResultBuffer           = nil;
    if (em & 2u) rpd.rasterizationRateMap             = nil;
    e->rpd_dirty_color_mask   = 0u;
    e->rpd_dirty_resolve_mask = 0u;
    e->rpd_dirty_ds_mask      = 0u;
    e->rpd_dirty_ext_refs     = 0u;
}

static void cmd_flush_pending_ds_resolve(bs_core_cmd_enc_t *e) {
    if (!e || !e->pend_ds_res.active || !e->cmdbuf_open) {
        if (e) cmd_clear_pend_ds_res(&e->pend_ds_res);
        return;
    }
    core_cmd_pend_ds_resolve_t p;
    (void)bs_mem_copy(NULL, &p, sizeof(p), &e->pend_ds_res, sizeof(p));
    (void)bs_mem_zero(NULL, &e->pend_ds_res, sizeof(e->pend_ds_res));

    @autoreleasepool {
        int has_d = (p.d_tex && p.res_tex && p.d_tex.pixelFormat == p.res_tex.pixelFormat) ? 1 : 0;
        int has_s = (p.s_tex && p.res_tex && p.s_tex.pixelFormat == p.res_tex.pixelFormat) ? 1 : 0;
        if (!has_d && !has_s) {
            cmd_clear_pend_ds_res(&p);
            return;
        }
        MTL4RenderPassDescriptor *rpd = [[MTL4RenderPassDescriptor alloc] init];
        if (has_d) {
            MTLRenderPassDepthAttachmentDescriptor *da = rpd.depthAttachment;
            da.texture = p.d_tex; da.level = p.d_lvl; da.slice = p.d_slc;
            da.loadAction = MTLLoadActionLoad; da.storeAction = MTLStoreActionMultisampleResolve;
            da.resolveTexture = p.res_tex; da.resolveLevel = p.r_lvl; da.resolveSlice = p.r_slc;
            da.depthResolveFilter = core_cmd_enc_map_dres_filter(p.d_mode);
        }
        if (has_s) {
            MTLRenderPassStencilAttachmentDescriptor *sa = rpd.stencilAttachment;
            sa.texture = p.s_tex; sa.level = p.s_lvl; sa.slice = p.s_slc;
            sa.loadAction = MTLLoadActionLoad; sa.storeAction = MTLStoreActionMultisampleResolve;
            sa.resolveTexture = p.res_tex; sa.resolveLevel = p.r_lvl; sa.resolveSlice = p.r_slc;
            sa.stencilResolveFilter = MTLMultisampleStencilResolveFilterSample0;
        }
        if (__builtin_expect(bs_core_profiler_is_recording(e->profiler), 0)) {
            uint32_t rw = p.res_tex ? (uint32_t)p.res_tex.width  : 0u;
            uint32_t rh = p.res_tex ? (uint32_t)p.res_tex.height : 0u;
            uint32_t ls = ((BS_CORE_LOAD_LOAD & 3u) << 8) | ((BS_CORE_STORE_RESOLVE & 3u) << 12);
            bs_core_profiler_begin_pass(e->profiler, e->cmd_bufs[e->cur_slot],
                                        BS_CORE_PROF_KIND_REND, 0u, 0u, 0u, 0u, rw, rh, ls);
        }
        id<MTL4RenderCommandEncoder> renc = [e->cmd_bufs[e->cur_slot] renderCommandEncoderWithDescriptor:rpd];
        if (renc) {
            [renc barrierAfterQueueStages:MTLStageFragment
                             beforeStages:MTLStageFragment
                        visibilityOptions:MTL4VisibilityOptionDevice];
            [renc endEncoding];
            if (e->profiler) bs_core_profiler_end_pass(e->profiler, e->cmd_bufs[e->cur_slot], 1u);
            core_cmd_enc_pending_or(e, (uint32_t)MTLStageFragment);
        } else if (e->profiler) {
            bs_core_profiler_end_pass(e->profiler, e->cmd_bufs[e->cur_slot], 0u);
        }
        [rpd release];
    }
    cmd_clear_pend_ds_res(&p);
}

static void cmd_enc_push_written_tex(bs_core_cmd_enc_t *e, uint32_t *n, bs_tex_id tid) {
    if (BS_TEX_ID_IS_VALID(tid) && *n < 8u) e->last_written_tex[(*n)++] = CORE_CMD_ID_SLOT(tid.raw);
}

static void cmd_enc_record_pass_written_tex(bs_core_cmd_enc_t *e) {
    uint32_t n = 0u;
    e->last_written_stage = 1u;
    cmd_enc_push_written_tex(e, &n, e->pass_key.color_id);
    cmd_enc_push_written_tex(e, &n, e->pass_key.depth_id);
    cmd_enc_push_written_tex(e, &n, e->pass_key.resolve_id);
    for (uint32_t i = 0u; i < e->pass_key.extra_count && n < 8u; i++) {
        cmd_enc_push_written_tex(e, &n, e->pass_key.extra_ids[i]);
        cmd_enc_push_written_tex(e, &n, e->pass_key.extra_resolve_ids[i]);
    }
    e->last_written_tex_cnt = n;
}

static void cmd_flush_deferred_uploads(bs_core_cmd_enc_t *e);

static void cmd_enc_close_render(bs_core_cmd_enc_t *e) {
    bs_core_cmd_t *cmd = e->cmd;
    [e->render_enc endEncoding];
    if (e->profiler) {
        bs_core_profiler_end_pass(e->profiler, e->cmd_bufs[e->cur_slot], e->pass_draw_count);
    }
    if (__builtin_expect(e->pass_open_ns != 0ull, 0)) {
        uint64_t t0 = e->pass_open_ns;
        e->pass_open_ns = 0ull;
        bs_nibbler_station_end(cmd ? cmd->nibbler : NULL, "core.contract", "cpu_pass_dwell",
                               4000u, t0, e->pass_key.diag_color_slot,
                               e->pass_key.diag_color_gen, __func__);
    }
    [e->render_enc release];
    e->render_enc = nil;
    core_cmd_enc_clear_pass_desc_refs(e);
    if (e->pass_draw_count == 0u && !e->pass_had_clear && !e->pass_had_resolve) {
        e->receipts.empty_passes++;
        uint32_t ep_det = (e->pass_key.extra_count & 0xFu) |
                          (((uint32_t)e->pass_key.color_load  & 3u) << 4) |
                          (((uint32_t)e->pass_key.color_store & 3u) << 6) |
                          (((uint32_t)e->pass_key.depth_load  & 3u) << 8) |
                          (((uint32_t)e->pass_key.depth_store & 3u) << 10) |
                          (BS_TEX_ID_IS_VALID(e->pass_key.depth_id) ? (1u << 12) : 0u) |
                          ((!BS_TEX_ID_IS_VALID(e->pass_key.color_id)) ? (1u << 13) : 0u);
        core_cmd_enc_report(e, BS_CORE_CONTRACT_EMPTY_PASS,
                            e->pass_key.diag_color_slot, e->pass_key.diag_color_gen,
                            ep_det, __func__);
    }
    if (e->pass_draw_count > 0u || e->pass_had_clear) {
        core_cmd_enc_pending_or(e, (uint32_t)MTLStageFragment);
        cmd_enc_record_pass_written_tex(e);
    }
    e->pass_key.active        = 0u;
    e->render_arg_table_bound = 0u;
    e->open_pass_sig.valid    = 0u;
    e->pso_dirty              = 0u;
    if (e->icb && core_cmd_icb_on_end_render_pass(e->icb, e->cur_slot,
                                                  bs_core_profiler_is_recording(e->profiler))) {
        core_cmd_enc_pending_or(e, (uint32_t)MTLStageVertex | (uint32_t)MTLStageFragment);
    }
    e->pass_draw_count    = 0u;
    e->pass_had_clear     = 0u;
    e->pass_had_resolve   = 0u;
    e->intra_pass_barrier = 0u;
    if (e->pend_ds_res.active) cmd_flush_pending_ds_resolve(e);
    if (e->def_uploads.count > 0u) cmd_flush_deferred_uploads(e);
}

static void cmd_enc_reset_compute_state(bs_core_cmd_enc_t *e) {
    e->bound_cpso_id.raw     = 0ull; e->comp_arg_table_bound = 0u;
    e->enc_need_bar_for_disp = 0u;   e->enc_dirty_for_disp   = 0u;
    e->enc_need_bar_for_blit = 0u;   e->enc_dirty_for_blit   = 0u;
    e->enc_need_bar_for_as   = 0u;   e->enc_dirty_for_as     = 0u;
    e->compute_op_count      = 0u;   e->non_icb_disp_pending = 0u;
    e->as_op_cnt             = 0u;   e->as_has_blas          = 0u;
    core_cmd_enc_reset_blit_ranges(e);
}

static void cmd_enc_close_compute(bs_core_cmd_enc_t *e) {
    bs_core_cmd_t *cmd = e->cmd;
    [e->compute_enc endEncoding];
    if (e->profiler) {
        bs_core_profiler_end_pass(e->profiler, e->cmd_bufs[e->cur_slot], e->compute_op_count);
    }
    if (__builtin_expect(e->comp_open_ns != 0ull, 0)) {
        uint64_t t0 = e->comp_open_ns;
        e->comp_open_ns = 0ull;
        bs_nibbler_station_end(cmd ? cmd->nibbler : NULL, "core.contract", "cpu_comp_dwell",
                               4000u, t0, e->compute_op_count, 0u, __func__);
    }
    [e->compute_enc release];
    e->compute_enc = nil;
    cmd_enc_reset_compute_state(e);
}

void core_cmd_enc_close_encoders(bs_core_cmd_enc_t *e) {
    if (!e) return;
    if (e->render_enc) cmd_enc_close_render(e);
    if (e->compute_enc) cmd_enc_close_compute(e);
}

/* ============================================================================
 * Guard Address & Buffer-Address Arg-Table Primitives (Shared by bind/pass)
 * ============================================================================ */

uint64_t core_cmd_enc_guard_addr(bs_core_cmd_enc_t *e) {
    if (!e || !e->cmd || !e->cmd->res) return 0ull;
    if (__builtin_expect(e->guard_addr == 0ull, 0)) {
        e->guard_addr = core_resource_guard_buf_addr(e->cmd->res);
    }
    return (e->guard_addr != 0ull) ? e->guard_addr : core_resource_guard_buf_addr(e->cmd->res);
}

int core_cmd_enc_bind_buf_addr(bs_core_cmd_enc_t *e, uint32_t binding_index,
                               uint64_t addr, int mark_dirty) {
    if (!e || binding_index >= e->max_arg_buf_binds || addr == 0ull) return 0;
    uint32_t s     = e->cur_slot;
    uint32_t w     = binding_index >> 5;
    uint32_t bit   = 1u << (binding_index & 31u);
    uint64_t *brow = CMD_AT_BUF_ROW(e, s);
    CMD_AT_BUF_WORD(e->at_buf_inline_mask, e, s, w) &= ~bit;
    if ((CMD_AT_BUF_WORD(e->at_buf_valid, e, s, w) & bit) && brow[binding_index] == addr) {
        e->enc_arg_skips++;
        return 0;
    }
    [e->arg_tables[s] setAddress:addr atIndex:binding_index];
    e->enc_arg_writes++;
    brow[binding_index] = addr;
    CMD_AT_BUF_WORD(e->at_buf_valid, e, s, w)     |= bit;
    CMD_AT_BUF_WORD(e->at_ext_buf_valid, e, s, w) &= ~bit;
    if (mark_dirty) {
        e->arg_table_dirty |= (CORE_CMD_DIRTY_ARGS | CORE_CMD_DIRTY_MANIFEST);
    }
    return 1;
}

/* ============================================================================
 * Unified Compute / Blit / RT Stage & Hazard Barriers
 * ============================================================================ */

void core_cmd_enc_reset_blit_ranges(bs_core_cmd_enc_t *e) {
    if (!e) return;
    e->blit_write_cnt   = 0u;
    e->blit_read_cnt    = 0u;
    e->blit_write_bloom = 0ull;
    e->blit_read_bloom  = 0ull;
}

static uint64_t cmd_blit_key_bit(uint32_t key) {
    return 1ull << (bs_hash_mix64((uint64_t)key) & 63u);
}

static int cmd_blit_ranges_overlap(const core_cmd_blit_range_t *arr, uint32_t cnt,
                                   uint32_t key, uint32_t start, uint32_t end) {
    for (uint32_t i = 0u; i < cnt; i++) {
        if (arr[i].key == key && start < arr[i].end && arr[i].start < end) return 1;
    }
    return 0;
}

void core_cmd_enc_note_compute_work(bs_core_cmd_enc_t *e, MTLStages stage) {
    if (!e) return;
    uint32_t s = (uint32_t)stage;
    core_cmd_enc_pending_or(e, s);
    e->compute_op_count++;
    e->enc_comp_ops++;
    e->enc_dirty_for_disp |= s; e->enc_dirty_for_blit |= s; e->enc_dirty_for_as |= s;
    if (stage == MTLStageDispatch) {
        e->enc_need_bar_for_blit |= s;
        e->enc_need_bar_for_as   |= s;
        if (__builtin_expect(e->strict_comp_barriers != 0, 0)) {
            e->enc_need_bar_for_disp |= s;
        }
    } else if (stage == MTLStageBlit) {
        e->enc_need_bar_for_disp |= s;
        e->enc_need_bar_for_as   |= s;
    } else if (stage == MTLStageAccelerationStructure) {
        e->enc_need_bar_for_disp |= s;
        e->enc_need_bar_for_blit |= s;
        if (__builtin_expect(e->strict_comp_barriers != 0, 0)) e->enc_need_bar_for_as |= s;
    }
}

void core_cmd_enc_note_blit_hazard(bs_core_cmd_enc_t *e,
                                   uint32_t src_key, uint32_t src_start, uint32_t src_end,
                                   uint32_t dst_key, uint32_t dst_start, uint32_t dst_end) {
    if (!e || !e->compute_enc) return;
    uint64_t sbit = cmd_blit_key_bit(src_key);
    uint64_t dbit = cmd_blit_key_bit(dst_key);
    if (e->blit_write_cnt > 0u || e->blit_read_cnt > 0u) {
        int cap_hit = (e->blit_write_cnt >= CORE_CMD_BLIT_RANGE_CAP ||
                       e->blit_read_cnt  >= CORE_CMD_BLIT_RANGE_CAP);
        int hazard  = cap_hit ||
                      ((e->blit_write_bloom & sbit) &&
                       cmd_blit_ranges_overlap(e->blit_writes, e->blit_write_cnt, src_key, src_start, src_end)) ||
                      ((e->blit_write_bloom & dbit) &&
                       cmd_blit_ranges_overlap(e->blit_writes, e->blit_write_cnt, dst_key, dst_start, dst_end)) ||
                      ((e->blit_read_bloom & dbit) &&
                       cmd_blit_ranges_overlap(e->blit_reads,  e->blit_read_cnt,  dst_key, dst_start, dst_end));
        if (hazard) {
            [e->compute_enc barrierAfterEncoderStages:MTLStageBlit
                                  beforeEncoderStages:MTLStageBlit
                                    visibilityOptions:MTL4VisibilityOptionDevice];
            e->enc_barriers_intra++;
            e->enc_dirty_for_blit &= ~(uint32_t)MTLStageBlit;
            if (cap_hit) e->enc_blit_range_flushes++;
            core_cmd_enc_reset_blit_ranges(e);
        }
    }
    core_cmd_blit_range_t *wr = &e->blit_writes[e->blit_write_cnt++];
    wr->key = dst_key; wr->start = dst_start; wr->end = dst_end;
    e->blit_write_bloom |= dbit;
    core_cmd_blit_range_t *rd = &e->blit_reads[e->blit_read_cnt++];
    rd->key = src_key; rd->start = src_start; rd->end = src_end;
    e->blit_read_bloom |= sbit;
}

static void cmd_enc_sync_existing_compute(bs_core_cmd_enc_t *e, MTLStages before_stage,
                                          MTLStages render_mask, int no_render_bar) {
    MTLStages req_before = (MTLStages)e->pending_before_stages;
    if (!no_render_bar || before_stage != MTLStageDispatch || (req_before & MTLStageDispatch) != 0) {
        uint32_t ps_raw   = core_cmd_enc_pending_load(e);
        MTLStages q_render = (MTLStages)(ps_raw & ~0x80000000u) & render_mask;
        if (q_render != 0) {
            MTLStages b_stg = (before_stage == MTLStageBlit)
                                  ? MTLStageBlit
                                  : (before_stage == MTLStageAccelerationStructure
                                         ? (MTLStageAccelerationStructure | MTLStageDispatch | MTLStageBlit)
                                         : (MTLStageDispatch | MTLStageBlit));
            [e->compute_enc barrierAfterQueueStages:q_render
                                       beforeStages:b_stg
                                  visibilityOptions:MTL4VisibilityOptionDevice];
            if (before_stage != MTLStageBlit) e->enc_barriers_comp++;
            core_cmd_enc_pending_and_not(e, (uint32_t)render_mask | 0x80000000u);
            e->pending_before_stages &= ~(uint32_t)b_stg;
        }
    }
    uint32_t *need_bar = (before_stage == MTLStageBlit) ? &e->enc_need_bar_for_blit
                       : (before_stage == MTLStageAccelerationStructure ? &e->enc_need_bar_for_as : &e->enc_need_bar_for_disp);
    uint32_t *dirty_bar = (before_stage == MTLStageBlit) ? &e->enc_dirty_for_blit
                        : (before_stage == MTLStageAccelerationStructure ? &e->enc_dirty_for_as : &e->enc_dirty_for_disp);
    if (*need_bar != 0u) {
        uint32_t fired = *need_bar;
        [e->compute_enc barrierAfterEncoderStages:(MTLStages)fired
                              beforeEncoderStages:before_stage
                                visibilityOptions:MTL4VisibilityOptionDevice];
        e->enc_barriers_intra++;
        *need_bar = 0u;
        *dirty_bar &= ~fired;
        if (before_stage == MTLStageDispatch && (fired & (uint32_t)MTLStageDispatch)) e->non_icb_disp_pending = 0u;
        if (before_stage == MTLStageAccelerationStructure && (fired & (uint32_t)MTLStageAccelerationStructure)) { e->as_op_cnt = 0u; e->as_has_blas = 0u; }
        core_cmd_enc_reset_blit_ranges(e);
    }
}

static void cmd_enc_emit_open_compute_barriers(bs_core_cmd_enc_t *e, MTLStages before_stage,
                                               MTLStages render_mask, int no_render_bar) {
    MTLStages all_comp_before = (before_stage == MTLStageAccelerationStructure)
                                    ? (MTLStageAccelerationStructure | MTLStageDispatch | MTLStageBlit)
                                    : (MTLStageDispatch | MTLStageBlit);
    uint32_t ps_raw       = core_cmd_enc_pending_load(e);
    int cross_frame       = (ps_raw & 0x80000000u) != 0u;
    MTLStages after       = (MTLStages)(ps_raw & ~0x80000000u);
    MTLStages req_before  = (MTLStages)e->pending_before_stages;
    MTLStages keep_before = req_before & ~all_comp_before;
    if (before_stage == MTLStageDispatch && cross_frame && e->cross_frame_frag_swapped &&
        (req_before & MTLStageDispatch) == 0) {
        MTLStages comp_after = (after & ~MTLStageFragment) | (MTLStages)e->render_consumed_comp_blit;
        if (comp_after != 0) {
            [e->compute_enc barrierAfterQueueStages:comp_after
                                       beforeStages:all_comp_before
                                  visibilityOptions:MTL4VisibilityOptionDevice];
            e->enc_barriers_comp++;
        }
        uint32_t consumed = ps_raw & ~((uint32_t)MTLStageFragment | 0x80000000u);
        if (consumed) core_cmd_enc_pending_and_not(e, consumed);
        core_cmd_enc_pending_or(e, (uint32_t)MTLStageFragment | 0x80000000u);
    } else if (before_stage == MTLStageDispatch && no_render_bar && !cross_frame &&
               (req_before & MTLStageDispatch) == 0) {
        MTLStages non_render = (after & ~render_mask) | (MTLStages)e->render_consumed_comp_blit;
        if (non_render != 0) {
            [e->compute_enc barrierAfterQueueStages:non_render
                                       beforeStages:all_comp_before
                                  visibilityOptions:MTL4VisibilityOptionDevice];
            e->enc_barriers_comp++;
        }
        uint32_t consumed = ps_raw & ~(uint32_t)render_mask;
        if (consumed) core_cmd_enc_pending_and_not(e, consumed);
    } else {
        MTLStages eff_after = after | (MTLStages)e->render_consumed_comp_blit;
        if (eff_after != 0) {
            [e->compute_enc barrierAfterQueueStages:eff_after
                                       beforeStages:all_comp_before
                                  visibilityOptions:MTL4VisibilityOptionDevice];
            if (before_stage != MTLStageBlit) e->enc_barriers_comp++;
        }
        if (ps_raw) core_cmd_enc_pending_and_not(e, ps_raw);
        e->last_written_tex_cnt = 0u;
        e->last_written_stage   = 0u;
    }
    e->pending_before_stages     = (uint32_t)keep_before;
    e->render_consumed_comp_blit = 0u;
    e->cross_frame_frag_swapped  = 0u;
}

int core_cmd_enc_ensure_unified_compute(bs_core_cmd_enc_t *e, MTLStages before_stage,
                                        uint32_t ts_kind, uint32_t ts_c0, uint32_t ts_c1,
                                        uint32_t ts_c2, uint32_t ts_w, uint32_t ts_h,
                                        int no_render_bar) {
    if (!e || !e->cmd) return 0;
    MTLStages render_mask = core_cmd_enc_render_stages(e);
    if (__builtin_expect(e->compute_enc != nil, 1)) {
        cmd_enc_sync_existing_compute(e, before_stage, render_mask, no_render_bar);
        return 1;
    }
    @autoreleasepool {
        core_cmd_enc_close_encoders(e);
        if (ts_kind < BS_CORE_PROF_KIND_COUNT && e->profiler) {
            bs_core_profiler_begin_pass(e->profiler, e->cmd_bufs[e->cur_slot], ts_kind,
                                        ts_c0, ts_c1, ts_c2, 0u, ts_w, ts_h, 0u);
        }
        id<MTL4ComputeCommandEncoder> ce = [e->cmd_bufs[e->cur_slot] computeCommandEncoder];
        if (!ce) {
            if (ts_kind < BS_CORE_PROF_KIND_COUNT && e->profiler) {
                bs_core_profiler_end_pass(e->profiler, e->cmd_bufs[e->cur_slot], 0u);
            }
            return 0;
        }
        e->compute_enc = [ce retain];
        if (before_stage == MTLStageBlit) e->enc_blit_encs++;
        else                              e->enc_comp_encs++;
        e->comp_open_ns = bs_nibbler_station_begin(e->cmd->nibbler);
        cmd_enc_emit_open_compute_barriers(e, before_stage, render_mask, no_render_bar);
        cmd_enc_reset_compute_state(e);
        return 1;
    }
}

id<MTL4ComputeCommandEncoder> NS_RETURNS_NOT_RETAINED core_cmd_enc_ensure_compute_for_rt(
    bs_core_cmd_enc_t *e) {
    if (!e || !e->cmd) return nil;
    core_cmd_enc_ensure_cmdbuf(e);
    if (!core_cmd_enc_ensure_unified_compute(e, MTLStageAccelerationStructure,
                                             BS_CORE_PROF_KIND_RT, 0u, 0u, 0u, 0u, 0u, 0)) {
        return nil;
    }
    return e->compute_enc;
}

/* ============================================================================
 * External Pass Hooks (MetalFX / ML) & Present Blits
 * ============================================================================ */

id<MTL4CommandBuffer> NS_RETURNS_NOT_RETAINED core_cmd_enc_prepare_external_pass(
    bs_core_cmd_enc_t *e, MTLStages before_stages) {
    if (!e || !e->cmd) return nil;
    id<MTL4CommandBuffer> cb = nil;
    @autoreleasepool {
        core_cmd_enc_ensure_cmdbuf(e);
        core_cmd_enc_close_encoders(e);
        cb = e->cmd_bufs[e->cur_slot];
        if (!cb) return nil;
        uint32_t ps_raw = core_cmd_enc_pending_load(e);
        MTLStages after = (MTLStages)(ps_raw & ~0x80000000u);
        int barrier_ok  = 1;
        if (after != 0 && before_stages != 0) {
            id<MTL4ComputeCommandEncoder> ce = [cb computeCommandEncoder];
            if (ce) {
                [ce barrierAfterQueueStages:after
                               beforeStages:before_stages
                          visibilityOptions:MTL4VisibilityOptionDevice];
                [ce endEncoding];
                e->enc_barriers_comp++;
            } else {
                bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                                 "ext_pass_nil_compute_enc", __func__, 0u, 0u,
                                 BS_NIB_FMT_HEX, "pending_stages", ps_raw);
                barrier_ok = 0;
            }
        }
        if (barrier_ok) {
            if (ps_raw) core_cmd_enc_pending_and_not(e, ps_raw);
            e->pending_before_stages     = 0u;
            e->render_consumed_comp_blit = 0u;
            e->cross_frame_frag_swapped  = 0u;
        }
    }
    return cb;
}

void core_cmd_enc_finish_external_pass(bs_core_cmd_enc_t *e, MTLStages exit_stages,
                                       int count_dispatch) {
    if (!e) return;
    core_cmd_enc_pending_or(e, (uint32_t)exit_stages);
    e->pending_before_stages = 0u;
    if (count_dispatch) e->receipts.dispatches++;
}

static id<MTL4ComputeCommandEncoder> NS_RETURNS_NOT_RETAINED cmd_enc_open_present_compute(
    bs_core_cmd_enc_t *e, NSUInteger w, NSUInteger h, MTLStages before_stage,
    const char *nil_err_tag, uint32_t *out_ps_raw) {
    core_cmd_enc_ensure_cmdbuf(e);
    core_cmd_enc_close_encoders(e);
    if (__builtin_expect(bs_core_profiler_is_recording(e->profiler), 0)) {
        bs_core_profiler_begin_pass(e->profiler, e->cmd_bufs[e->cur_slot],
                                    BS_CORE_PROF_KIND_BLIT, 0u, 0u, 0u, 0u,
                                    (uint32_t)w, (uint32_t)h, 0u);
    }
    id<MTL4ComputeCommandEncoder> ce = [e->cmd_bufs[e->cur_slot] computeCommandEncoder];
    if (!ce) {
        uint32_t dims = (((uint32_t)w & 0xFFFFu) << 16) | ((uint32_t)h & 0xFFFFu);
        bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         nil_err_tag, __func__, 0u, 0u, BS_NIB_FMT_U16_PAIR, "dims", dims);
        if (e->profiler) bs_core_profiler_end_pass(e->profiler, e->cmd_bufs[e->cur_slot], 0u);
        return nil;
    }
    uint32_t ps_raw = core_cmd_enc_pending_load(e);
    MTLStages p_after = (MTLStages)((ps_raw & ~0x80000000u) |
                                    MTLStageFragment | MTLStageBlit | MTLStageDispatch);
    [ce barrierAfterQueueStages:p_after
                   beforeStages:before_stage
              visibilityOptions:MTL4VisibilityOptionDevice];
    *out_ps_raw = ps_raw;
    return ce;
}

static void cmd_enc_close_present_compute(bs_core_cmd_enc_t *e, id<MTL4ComputeCommandEncoder> ce,
                                          uint32_t ps_raw, MTLStages done_stage) {
    [ce endEncoding];
    if (e->profiler) bs_core_profiler_end_pass(e->profiler, e->cmd_bufs[e->cur_slot], 1u);
    e->receipts.blits++;
    if (ps_raw) core_cmd_enc_pending_and_not(e, ps_raw);
    core_cmd_enc_pending_or(e, (uint32_t)done_stage);
    e->pending_before_stages     = 0u;
    e->render_consumed_comp_blit = 0u;
    e->cross_frame_frag_swapped  = 0u;
}

void core_cmd_enc_blit_present_tex(bs_core_cmd_enc_t *e, id<MTLTexture> src, id<MTLTexture> dst,
                                   NSUInteger w, NSUInteger h) {
    if (!e || !src || !dst || w == 0u || h == 0u) return;
    @autoreleasepool {
        uint32_t ps_raw = 0u;
        id<MTL4ComputeCommandEncoder> ce = cmd_enc_open_present_compute(
            e, w, h, MTLStageBlit, "present_blit_nil_compute_enc", &ps_raw);
        if (!ce) return;
        [ce copyFromTexture:src sourceSlice:0 sourceLevel:0
               sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, 1)
                  toTexture:dst destinationSlice:0 destinationLevel:0
          destinationOrigin:MTLOriginMake(0, 0, 0)];
        cmd_enc_close_present_compute(e, ce, ps_raw, MTLStageBlit);
    }
}

void core_cmd_enc_blit_present_opaque(bs_core_cmd_enc_t *e,
                                      id<MTLComputePipelineState> pso,
                                      id<MTL4ArgumentTable> arg_table,
                                      id<MTLTexture> src, id<MTLTexture> dst,
                                      NSUInteger w, NSUInteger h) {
    if (!e || !pso || !arg_table || !src || !dst || w == 0u || h == 0u) return;
    @autoreleasepool {
        uint32_t ps_raw = 0u;
        id<MTL4ComputeCommandEncoder> ce = cmd_enc_open_present_compute(
            e, w, h, MTLStageDispatch, "present_opaque_nil_compute_enc", &ps_raw);
        if (!ce) return;
        [arg_table setTexture:src.gpuResourceID atIndex:0];
        [arg_table setTexture:dst.gpuResourceID atIndex:1];
        [ce setComputePipelineState:pso];
        [ce setArgumentTable:arg_table];
        [ce dispatchThreadgroups:MTLSizeMake((w + 15u) / 16u, (h + 15u) / 16u, 1u)
           threadsPerThreadgroup:MTLSizeMake(16u, 16u, 1u)];
        cmd_enc_close_present_compute(e, ce, ps_raw, MTLStageDispatch);
    }
}

/* ============================================================================
 * Per-CB Trace Recording (GPU Timeout / Fault Attribution)
 * ============================================================================ */

void core_cmd_enc_trace_dispatch(bs_core_cmd_enc_t *e, uint32_t pso_slot, uint32_t pso_gen,
                                 uint32_t gx, uint32_t gy, uint32_t gz,
                                 uint32_t lx, uint32_t ly, uint32_t lz,
                                 uint32_t is_ind, uint32_t ind_slot, uint32_t ind_off) {
    if (!e) return;
    core_cmd_cb_trace_t *tr = &e->cb_trace[e->cur_slot];
    if (tr->disp_cnt < CORE_CMD_TRACE_MAX_DISP) {
        core_cmd_disp_rec_t *d = &tr->disp[tr->disp_cnt++];
        d->pso_slot = pso_slot; d->pso_gen = pso_gen;
        d->gx = gx; d->gy = gy; d->gz = gz;
        d->lx = lx; d->ly = ly; d->lz = lz;
        d->is_ind = is_ind; d->ind_slot = ind_slot; d->ind_off = ind_off;
    }
    tr->dispatches++;
}

void core_cmd_enc_trace_blit(bs_core_cmd_enc_t *e) {
    if (e) e->cb_trace[e->cur_slot].blits++;
}

void core_cmd_enc_trace_render_pass(bs_core_cmd_enc_t *e) {
    if (e) e->cb_trace[e->cur_slot].render_passes++;
}

/* ============================================================================
 * Synchronous Texture Readback & Commit Feedback
 * ============================================================================ */

static id<MTL4ComputeCommandEncoder> NS_RETURNS_NOT_RETAINED cmd_enc_readback_open_blit(
    bs_core_cmd_enc_t *e, uint32_t src_slot, uint32_t byte_size, uint32_t timeout_ms,
    const char *nil_err_tag, uint32_t diag_a, uint32_t diag_b,
    id<MTLBuffer> *out_rb_buf, uint32_t *out_ps_raw) {
    bs_core_cmd_t *cmd = e->cmd;
    core_cmd_enc_ensure_cmdbuf(e);
    core_cmd_enc_close_encoders(e);
    uint64_t prev_rb = __atomic_load_n(&e->rb_inflight_val, __ATOMIC_ACQUIRE);
    if (prev_rb > 0ull && e->rb_ev) {
        int prc = cmd_wait_rb_ev(cmd, e, prev_rb, timeout_ms);
        if (prc != BS_CORE_OK) {
            bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                             "rb_prior_wait_timeout", __func__, src_slot, (uint32_t)prev_rb,
                             BS_NIB_FMT_I32, "rc", (uint32_t)prc);
        }
        __atomic_store_n(&e->rb_inflight_val, 0ull, __ATOMIC_RELEASE);
    }
    id<MTLBuffer> rb_buf = core_resource_mem_lane_acquire_readback(e->mem_lane, byte_size);
    if (!rb_buf) {
        bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "rb_buf_alloc_fail", __func__, src_slot, 0u, BS_NIB_FMT_U32, "bytes", byte_size);
        return nil;
    }
    if (!e->rb_ev) {
        e->rb_ev  = [cmd->device newSharedEvent];
        e->rb_seq = 0ull;
        if (!e->rb_ev) {
            bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                             "rb_shared_event_alloc_fail", __func__, src_slot, 0u,
                             BS_NIB_FMT_U32, "bytes", byte_size);
            return nil;
        }
    }
    uint32_t ps_raw = core_cmd_enc_pending_load(e);
    id<MTL4ComputeCommandEncoder> ce = [e->cmd_bufs[e->cur_slot] computeCommandEncoder];
    if (!ce) {
        bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         nil_err_tag, __func__, diag_a, diag_b, BS_NIB_FMT_U32, "bytes", byte_size);
        return nil;
    }
    MTLStages rb_after = (MTLStages)((ps_raw & ~0x80000000u) |
                                     MTLStageFragment | MTLStageDispatch | MTLStageBlit);
    [ce barrierAfterQueueStages:rb_after beforeStages:MTLStageBlit
              visibilityOptions:MTL4VisibilityOptionDevice];
    *out_rb_buf = rb_buf;
    *out_ps_raw = ps_raw;
    return ce;
}

static void cmd_enc_log_readback_err(NSError *err, id<MTL4CommitFeedback> fb,
                                     core_cmd_rb_fb_t *rb_fb,
                                     const core_cmd_cb_trace_t *tr,
                                     core_cmd_cb_gate_t *gate) {
    (void)fb;
    uint32_t eidx = rb_fb ? __atomic_fetch_add(&rb_fb->err_log_cnt, 1u, __ATOMIC_RELAXED) : 0u;
    if (gate) {
        core_cmd_fault_cb_t fcb = NULL;
        void *fctx             = NULL;
        bs_lock_lock(&gate->lock);
        bs_core_cmd_t *gcmd = (!gate->stopped) ? gate->cmd : NULL;
        if (gcmd && !(gcmd->cfg.stop_flag &&
                      __atomic_load_n(gcmd->cfg.stop_flag, __ATOMIC_ACQUIRE))) {
            fcb  = gcmd->cfg.fault_cb;
            fctx = gcmd->cfg.fault_ctx;
            if (core_cmd_nibbler_capture_on(gcmd)) {
                core_cmd_diag_report(gcmd->nibbler, NULL, BS_CORE_CONTRACT_GPU_FAULT,
                                     tr ? tr->rb_slot : 0u, 0u, (uint32_t)err.code, __func__);
                if (tr && eidx < 8u && tr->disp_cnt > 0u) {
                    for (uint32_t di = 0u; di < tr->disp_cnt; di++) {
                        const core_cmd_disp_rec_t *d = &tr->disp[di];
                        bs_nibbler_fault(gcmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                                         "rb_commit_err_disp", __func__, d->pso_slot, d->pso_gen,
                                         BS_NIB_FMT_U32, "disp_idx", di);
                    }
                }
            }
        }
        bs_lock_unlock(&gate->lock);
        if (fcb) fcb(fctx, (uint32_t)err.code);
    }
}

static void cmd_atomic_max_u64(uint64_t *dst, uint64_t val) {
    uint64_t cur = __atomic_load_n(dst, __ATOMIC_ACQUIRE);
    while (cur < val && !__atomic_compare_exchange_n(dst, &cur, val, 1, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {}
}

static void cmd_enc_commit_readback_cb(bs_core_cmd_t *cmd, bs_core_cmd_enc_t *e,
                                       uint32_t s, uint32_t src_slot,
                                       const bs_core_cmd_tex_rb_region_t *reg,
                                       uint32_t byte_size, uint64_t target_val) {
    id<MTL4CommandBuffer> cb = e->cmd_bufs[s];
    uint32_t ndisp = e->cb_trace[s].disp_cnt;
    if (ndisp > CORE_CMD_TRACE_MAX_DISP) ndisp = CORE_CMD_TRACE_MAX_DISP;
    size_t tr_copy = offsetof(core_cmd_cb_trace_t, disp) + (size_t)ndisp * sizeof(core_cmd_disp_rec_t);
    core_cmd_cb_trace_t *tr = (core_cmd_cb_trace_t *)bs_mem_host_alloc(NULL, tr_copy, 16u);
    if (tr) {
        (void)bs_mem_copy(NULL, tr, tr_copy, &e->cb_trace[s], tr_copy);
        tr->disp_cnt = ndisp; tr->rb_slot = src_slot; tr->rb_bytes = byte_size;
        tr->rb_w = reg ? reg->w : 0u; tr->rb_h = reg ? reg->h : 0u;
    }
    core_cmd_cb_gate_t *gate     = cmd->cb_gate;
    core_cmd_rb_fb_t   *rb_fb    = e->rb_fb;
    id<MTLSharedEvent> rb_ev_cap = e->rb_ev;
    core_cmd_cb_gate_retain(gate);
    cmd_rb_fb_retain(rb_fb);

    MTL4CommitOptions *rb_co = [[MTL4CommitOptions alloc] init];
    [rb_co addFeedbackHandler:^(id<MTL4CommitFeedback> fb) {
        @autoreleasepool {
            NSError *err = fb.error;
            if (rb_fb) {
                if (err) cmd_atomic_max_u64(&rb_fb->fb_err_val, target_val);
                cmd_atomic_max_u64(&rb_fb->fb_done_val, target_val);
            }
            if (err) {
                if (rb_ev_cap && rb_ev_cap.signaledValue < target_val) rb_ev_cap.signaledValue = target_val;
                cmd_enc_log_readback_err(err, fb, rb_fb, tr, gate);
            }
        }
        bs_mem_host_free(NULL, tr);
        cmd_rb_fb_release(rb_fb);
        core_cmd_cb_gate_release(gate);
    }];
    if (cmd->cfg.queue_lock) bs_lock_lock(cmd->cfg.queue_lock);
    if (cmd->dops.wait_drawable) cmd->dops.wait_drawable(cmd->dops.ctx);
    [cmd->queue commit:&cb count:1 options:rb_co];
    [cmd->queue signalEvent:e->rb_ev value:target_val];
    if (cmd->cfg.queue_lock) bs_lock_unlock(cmd->cfg.queue_lock);
    [rb_co release];
}

static int cmd_enc_readback_finish_sync(bs_core_cmd_enc_t *e, id<MTLBuffer> rb_buf,
                                        uint32_t src_slot, const bs_core_cmd_tex_rb_region_t *reg,
                                        void *dst_cpu, uint32_t byte_size, uint32_t timeout_ms,
                                        int fail_on_timeout) {
    bs_core_cmd_t *cmd = e->cmd;
    uint32_t s = e->cur_slot;
    [e->cmd_bufs[s] endCommandBuffer];
    e->cmdbuf_open = 0;
    core_resource_commit_residency_if_dirty(cmd->res);
    uint64_t target_val = ++e->rb_seq;
    e->slot_rb_val[s]   = target_val;
    __atomic_store_n(&e->rb_inflight_val, target_val, __ATOMIC_RELEASE);
    cmd_enc_commit_readback_cb(cmd, e, s, src_slot, reg, byte_size, target_val);

    int ok = 0;
    if (cmd_wait_rb_ev(cmd, e, target_val, timeout_ms) == BS_CORE_OK) {
        e->slot_rb_val[s] = 0ull;
        __atomic_store_n(&e->rb_inflight_val, 0ull, __ATOMIC_RELEASE);
        int had_err = (e->rb_fb &&
                       __atomic_load_n(&e->rb_fb->fb_err_val, __ATOMIC_ACQUIRE) >= target_val);
        if (!had_err && e->rb_ev.signaledValue >= target_val) {
            (void)bs_mem_copy(NULL, dst_cpu, byte_size,
                              core_resource_buf_contents(rb_buf), byte_size);
            ok = 1;
        } else {
            bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                             "rb_sync_failed", __func__, src_slot, (uint32_t)target_val,
                             BS_NIB_FMT_U32, "had_err", (uint32_t)had_err);
        }
        uint64_t done_n = cmd->sync
                              ? bs_core_sync_get_contract_v1()->submitted_serial(cmd->sync)
                              : 0ull;
        if (done_n > 0ull && cmd->sync) {
            core_sync_mark_done(cmd->sync, done_n);
            if (cmd->cfg.done_cb) cmd->cfg.done_cb(cmd->cfg.done_ctx, done_n);
        }
        e->slot_frame_n[s] = 0ull;
    } else {
        bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "rb_sync_timeout", __func__, src_slot, (uint32_t)target_val,
                         BS_NIB_FMT_U32, "timeout_ms", timeout_ms);
        e->cur_slot = (s + 1u) % CORE_CMD_MAX_IN_FLIGHT;
    }
    cmd_enc_reset_slot_arg_cache(e, s);
    e->pending_before_stages     = 0u;
    e->render_consumed_comp_blit = 0u;
    e->cross_frame_frag_swapped  = 0u;
    return (!fail_on_timeout || ok) ? BS_CORE_OK : BS_CORE_ERR_DEVICE;
}

static int cmd_enc_readback_tex_sync(bs_core_cmd_enc_t *e, id<MTLTexture> src_tex,
                                     uint32_t src_slot, const bs_core_cmd_tex_rb_region_t *reg,
                                     void *dst_cpu, uint32_t byte_size, uint32_t timeout_ms,
                                     int fail_on_timeout) {
    bs_core_cmd_t *cmd = e ? e->cmd : NULL;
    if (!cmd || !src_tex || !reg || !dst_cpu || reg->w == 0u || reg->h == 0u || byte_size == 0u) {
        return BS_CORE_ERR_INVALID;
    }
    @autoreleasepool {
        id<MTLBuffer> rb_buf = nil;
        uint32_t ps_raw = 0u;
        id<MTL4ComputeCommandEncoder> ce = cmd_enc_readback_open_blit(
            e, src_slot, byte_size, timeout_ms, "rb_nil_compute_enc", reg->w, reg->h,
            &rb_buf, &ps_raw);
        if (!ce) return BS_CORE_ERR_DEVICE;
        int is_1d = (src_tex.textureType == MTLTextureType1D ||
                     src_tex.textureType == MTLTextureType1DArray);
        NSUInteger dst_bpr = is_1d ? 0u : (NSUInteger)reg->bpr;
        NSUInteger dst_bpi = (src_tex.textureType == MTLTextureType3D)
                                 ? ((NSUInteger)reg->bpr * (NSUInteger)reg->h) : 0u;
        MTLBlitOption bo = (src_tex.pixelFormat == MTLPixelFormatDepth32Float_Stencil8)
                               ? MTLBlitOptionDepthFromDepthStencil : MTLBlitOptionNone;
        [ce copyFromTexture:src_tex sourceSlice:reg->slice sourceLevel:reg->mip_level
               sourceOrigin:MTLOriginMake(reg->x_origin, reg->y_origin, reg->z_origin)
                 sourceSize:MTLSizeMake(reg->w, reg->h, 1)
                   toBuffer:rb_buf destinationOffset:0
     destinationBytesPerRow:dst_bpr destinationBytesPerImage:dst_bpi options:bo];
        [ce endEncoding];
        if (ps_raw) core_cmd_enc_pending_and_not(e, ps_raw);
        return cmd_enc_readback_finish_sync(e, rb_buf, src_slot, reg, dst_cpu, byte_size,
                                            timeout_ms, fail_on_timeout);
    }
}

int core_cmd_enc_readback_cpu_buf(bs_core_cmd_t *cmd, id<MTLBuffer> src_buf,
                                  uint32_t src_slot, uint64_t src_offset,
                                  void *dst_cpu, uint32_t byte_size) {
    bs_core_cmd_enc_t *e = cmd ? cmd->primary_enc : NULL;
    if (!e || !e->cmd || !src_buf || !dst_cpu || byte_size == 0u) return BS_CORE_ERR_INVALID;
    @autoreleasepool {
        id<MTLBuffer> rb_buf = nil;
        uint32_t ps_raw = 0u;
        id<MTL4ComputeCommandEncoder> ce = cmd_enc_readback_open_blit(
            e, src_slot, byte_size, 5000u, "rb_buf_nil_compute_enc", src_slot, 0u,
            &rb_buf, &ps_raw);
        if (!ce) return BS_CORE_ERR_DEVICE;
        [ce copyFromBuffer:src_buf sourceOffset:(NSUInteger)src_offset
                  toBuffer:rb_buf destinationOffset:0 size:(NSUInteger)byte_size];
        [ce endEncoding];
        if (ps_raw) core_cmd_enc_pending_and_not(e, ps_raw);
        return cmd_enc_readback_finish_sync(e, rb_buf, src_slot, NULL, dst_cpu, byte_size, 5000u, 1);
    }
}

int core_cmd_enc_readback_uma_tex(bs_core_cmd_enc_t *e, bs_tex_id src_tex_id,
                                  const bs_core_blit_copy_t *p) {
    bs_core_cmd_t *cmd = e ? e->cmd : NULL;
    if (!cmd || !p) return BS_CORE_ERR_INVALID;
    id<MTLTexture> src_tex = (!BS_TEX_ID_IS_VALID(src_tex_id) && p->src_slot == 0u &&
                              cmd->dops.copy_cur_tex)
                                 ? cmd->dops.copy_cur_tex(cmd->dops.ctx)
                                 : (BS_TEX_ID_IS_VALID(src_tex_id)
                                        ? core_resource_copy_tex(cmd->res, src_tex_id)
                                        : nil);
    const void *uma_dst = cmd->res
                              ? bs_core_resource_get_contract_v1()->uma_ptr(cmd->res, p->dst_offset,
                                                                            p->byte_size)
                              : NULL;
    if (!src_tex || !uma_dst || p->byte_size == 0u) {
        bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "rb_uma_invalid_params", __func__, p->src_slot, p->src_gen,
                         BS_NIB_FMT_U32, "bytes", p->byte_size);
        [src_tex release];
        return BS_CORE_ERR_INVALID;
    }
    if (src_tex.storageMode == MTLStorageModeMemoryless) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_STORAGE_MISUSE,
                            p->src_slot, p->src_gen,
                            (0u << 24) | (p->src_slot & 0xFFFFFFu), __func__);
        [src_tex release];
        return BS_CORE_ERR_INVALID;
    }
    bs_core_cmd_tex_rb_region_t reg;
    (void)bs_mem_zero(NULL, &reg, sizeof(reg));
    reg.w   = p->width  < (uint32_t)src_tex.width  ? p->width  : (uint32_t)src_tex.width;
    reg.h   = p->height < (uint32_t)src_tex.height ? p->height : (uint32_t)src_tex.height;
    reg.bpr = p->bytes_per_row;
    int rc = cmd_enc_readback_tex_sync(e, src_tex, p->src_slot, &reg,
                                       (void *)(uintptr_t)uma_dst, p->byte_size, 15000u, 1);
    [src_tex release];
    return rc;
}

int core_cmd_enc_readback_cpu_tex_region(bs_core_cmd_t *cmd, id<MTLTexture> src_tex,
                                         const bs_core_cmd_tex_rb_region_t *reg,
                                         void *dst_cpu, uint32_t byte_size) {
    bs_core_cmd_enc_t *e = cmd ? cmd->primary_enc : NULL;
    return cmd_enc_readback_tex_sync(e, src_tex, 0u, reg, dst_cpu, byte_size, 5000u, 1);
}

int core_cmd_enc_readback_cpu_tex(bs_core_cmd_t *cmd, id<MTLTexture> src_tex,
                                  uint32_t w, uint32_t h, uint32_t bpr,
                                  void *dst_cpu, uint32_t byte_size) {
    bs_core_cmd_tex_rb_region_t reg;
    (void)bs_mem_zero(NULL, &reg, sizeof(reg));
    reg.w   = w;
    reg.h   = h;
    reg.bpr = bpr;
    return core_cmd_enc_readback_cpu_tex_region(cmd, src_tex, &reg, dst_cpu, byte_size);
}

/* ============================================================================
 * Texture Upload (Private Staging + Mid-Pass Deferral / Shared ReplaceRegion)
 * ============================================================================ */

static void cmd_encode_private_tex_upload(bs_core_cmd_enc_t *e, id<MTLTexture> tex,
                                          uint32_t tex_slot, id<MTLBuffer> stg, uint32_t stg_off,
                                          uint32_t byte_len, uint32_t w, uint32_t h,
                                          uint32_t bpr, uint32_t mip) {
    uint32_t src_end = (stg_off <= UINT32_MAX - byte_len) ? (stg_off + byte_len) : UINT32_MAX;
    core_cmd_enc_note_blit_hazard(e, 0x7FFFFFFFu, stg_off, src_end,
                                  0x80000000u | tex_slot, 0u, UINT32_MAX);
    [e->compute_enc copyFromBuffer:stg sourceOffset:stg_off
                 sourceBytesPerRow:bpr sourceBytesPerImage:0
                        sourceSize:MTLSizeMake(w, h, 1)
                         toTexture:tex destinationSlice:0 destinationLevel:mip
                 destinationOrigin:MTLOriginMake(0, 0, 0)];
    core_cmd_enc_note_compute_work(e, MTLStageBlit);
    core_cmd_enc_trace_blit(e);
    e->receipts.blits++;
}

static void cmd_flush_deferred_uploads(bs_core_cmd_enc_t *e) {
    if (!e || e->def_uploads.count == 0u || !e->cmd || !e->cmdbuf_open || e->render_enc) return;
    core_cmd_def_upload_vec_t batch = e->def_uploads;
    e->def_uploads.data  = NULL;
    e->def_uploads.count = 0u;
    e->def_uploads.cap   = 0u;
    if (!core_cmd_enc_ensure_unified_compute(e, MTLStageBlit, BS_CORE_PROF_KIND_BLIT,
                                             batch.data[0].tex_slot, 0u, 0u,
                                             batch.data[0].w, batch.data[0].h, 0)) {
        bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "def_upload_nil_compute_enc", __func__, batch.data[0].tex_slot, 0u,
                         BS_NIB_FMT_U32, "dropped", batch.count);
        cmd_def_uploads_clear(&batch);
        return;
    }
    for (uint32_t i = 0u; i < batch.count; i++) {
        const core_cmd_def_upload_t *u = &batch.data[i];
        cmd_encode_private_tex_upload(e, u->tex, u->tex_slot, u->stg, u->stg_off, u->byte_len,
                                      u->w, u->h, u->bpr, u->mip);
    }
    cmd_def_uploads_clear(&batch);
}

static int cmd_enc_upload_private_tex(bs_core_cmd_enc_t *e, id<MTLTexture> tex, uint32_t tex_slot,
                                      const void *src, uint32_t byte_len, uint32_t w, uint32_t h,
                                      uint32_t bpr, uint32_t mip) {
    if (!e || !e->cmd || !tex || !src || byte_len == 0u || w == 0u || h == 0u) {
        return BS_CORE_ERR_INVALID;
    }
    core_cmd_enc_ensure_cmdbuf(e);
    core_res_staging_slice_t stg_sl;
    (void)bs_mem_zero(NULL, &stg_sl, sizeof(stg_sl));
    if (!core_resource_mem_lane_stage_upload(e->mem_lane, e->cur_slot, src, byte_len, 256u, &stg_sl)) {
        bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "priv_tex_stage_oom", __func__, tex_slot, 0u,
                         BS_NIB_FMT_U32, "bytes", byte_len);
        return BS_CORE_ERR_DEVICE;
    }
    if (__builtin_expect(e->render_enc != nil, 0)) {
        if (!cmd_def_uploads_push(&e->def_uploads, tex, tex_slot, stg_sl.buf, stg_sl.offset,
                                  byte_len, w, h, bpr, mip)) {
            bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                             "priv_tex_def_upload_oom", __func__, tex_slot, 0u,
                             BS_NIB_FMT_U32, "bytes", byte_len);
            return BS_CORE_ERR_DEVICE;
        }
        return BS_CORE_OK;
    }
    if (!core_cmd_enc_ensure_unified_compute(e, MTLStageBlit, BS_CORE_PROF_KIND_BLIT,
                                             tex_slot, 0u, 0u, w, h, 0)) {
        uint32_t dims = ((w & 0xFFFFu) << 16) | (h & 0xFFFFu);
        bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "priv_tex_nil_compute_enc", __func__, tex_slot, 0u,
                         BS_NIB_FMT_U16_PAIR, "dims", dims);
        return BS_CORE_ERR_DEVICE;
    }
    cmd_encode_private_tex_upload(e, tex, tex_slot, stg_sl.buf, stg_sl.offset, byte_len,
                                  w, h, bpr, mip);
    return BS_CORE_OK;
}

int core_cmd_upload_texture(bs_core_cmd_t *cmd, bs_core_cmd_enc_t *enc_or_null,
                            bs_tex_id tex_id, const bs_core_upload_tex_desc_t *p,
                            const void *src_data, uint32_t byte_len) {
    if (!cmd || !cmd->res || !p || !src_data || byte_len == 0u || !BS_TEX_ID_IS_VALID(tex_id)) {
        return BS_CORE_ERR_INVALID;
    }
    id<MTLTexture> tex = core_resource_copy_tex(cmd->res, tex_id);
    if (!tex) return BS_CORE_ERR_INVALID;
    uint32_t dslot = p->slot ? p->slot : CORE_CMD_ID_SLOT(tex_id.raw);
    int rc = BS_CORE_OK;
    if (tex.storageMode == MTLStorageModePrivate) {
        bs_core_cmd_enc_t *enc = enc_or_null ? enc_or_null : cmd->primary_enc;
        if (!enc) {
            [tex release];
            return BS_CORE_ERR_INVALID;
        }
        rc = cmd_enc_upload_private_tex(enc, tex, dslot, src_data, byte_len,
                                        p->width, p->height, p->bytes_per_row, p->mip_level);
        if (rc == BS_CORE_OK) {
            core_resource_tex_mark_written(cmd->res, tex_id);
            enc->receipts.bytes_uploaded += (uint64_t)byte_len;
        }
    } else {
        [tex replaceRegion:MTLRegionMake2D(0, 0, p->width, p->height)
               mipmapLevel:p->mip_level
                 withBytes:src_data
               bytesPerRow:p->bytes_per_row];
        core_resource_tex_mark_written(cmd->res, tex_id);
        if (enc_or_null) enc_or_null->receipts.bytes_uploaded += (uint64_t)byte_len;
    }
    [tex release];
    return rc;
}
