/*
 * Blacksmith/core/src/bs_core_command_compute.m
 * Core Lane 4 (core_command), Layer 4.3b: plain Objective-C (-std=c23 -fno-objc-arc)
 * Metal 4 compute dispatches, decomposed blit/copy/bounce/upload_buffer engine,
 * hardware ray-tracing AS command encoding, ML network dispatch, and synchronous
 * CPU texture readback.
 *
 * Strictly depends downward on core_command_{bind,enc,diag}, core_shader,
 * core_resource, and bs_core_profiler (zero bs_core_t, zero C++, zero ARC).
 */
#include "bs_core_command_internal.h"

/* ============================================================================
 * Compute Dispatches (Direct & Indirect)
 * ============================================================================ */

static id<MTLComputePipelineState> NS_RETURNS_RETAINED cmd_wait_cpso(bs_core_cmd_t *cmd,
                                                                     bs_cpso_id cid) {
    if (!BS_CPSO_ID_IS_VALID(cid)) return nil;
    id<MTLComputePipelineState> cpso = core_shader_copy_cpso(cmd->shader, cid);
    if (__builtin_expect(cpso != nil, 1)) return cpso;
    (void)bs_core_shader_get_contract_v1()->drain_compiled(cmd->shader);
    cpso = core_shader_copy_cpso(cmd->shader, cid);
    if (cpso != nil) return cpso;
    return core_shader_wait_cpso(cmd->shader, cid);
}

static int cmd_dispatch_prepare(bs_core_cmd_enc_t *e, bs_cpso_id cpso_id,
                                uint32_t dslot, uint32_t dgen,
                                uint32_t tpg_x, uint32_t tpg_y, uint32_t tpg_z_raw,
                                MTLSize *out_tpg) {
    bs_core_cmd_t *cmd = e->cmd;
    core_cmd_enc_ensure_cmdbuf(e);
    int no_render_bar  = (tpg_z_raw & BS_CORE_DISPATCH_NO_RENDER_BARRIER) != 0u;
    uint32_t tpg_z_val = tpg_z_raw &
                         ~(BS_CORE_DISPATCH_NO_RENDER_BARRIER | BS_CORE_DISPATCH_THREADS_BIT);
    if (__builtin_expect(e->compute_enc != nil && BS_CPSO_ID_IS_VALID(cpso_id) &&
                         e->bound_cpso_id.raw == cpso_id.raw, 1)) {
        if (!core_cmd_enc_ensure_unified_compute(e, MTLStageDispatch, BS_CORE_PROF_KIND_COMP,
                                                 0u, 0u, 0u, 0u, 0u, no_render_bar)) {
            return 0;
        }
        e->enc_state_skips++;
    } else {
        id<MTLComputePipelineState> cpso = cmd_wait_cpso(cmd, cpso_id);
        if (!cpso) {
            if (cmd->cfg.stat_drops_no_cpso) {
                __atomic_fetch_add(cmd->cfg.stat_drops_no_cpso, 1ull, __ATOMIC_RELEASE);
            }
            core_cmd_enc_report(e, BS_CORE_CONTRACT_NO_PSO, dslot, dgen, 0u, __func__);
            return 0;
        }
        if (!core_cmd_enc_ensure_unified_compute(e, MTLStageDispatch, BS_CORE_PROF_KIND_COMP,
                                                 0u, 0u, 0u, 0u, 0u, no_render_bar)) {
            [cpso release];
            return 0;
        }
        if (e->bound_cpso_id.raw != cpso_id.raw) {
            [e->compute_enc setComputePipelineState:cpso];
            e->bound_cpso_id = cpso_id;
        } else {
            e->enc_state_skips++;
        }
        [cpso release];
    }
    if (__builtin_expect(!e->comp_arg_table_bound, 0)) {
        [e->compute_enc setArgumentTable:e->arg_tables[e->cur_slot]];
        e->comp_arg_table_bound = 1u;
    }
    if (__builtin_expect(core_cmd_nibbler_capture_on(cmd), 0)) {
        bs_core_pso_manifest_t cmf;
        (void)bs_mem_zero(NULL, &cmf, sizeof(cmf));
        if (core_shader_cpso_get_manifest(cmd->shader, cpso_id, &cmf)) {
            core_cmd_enc_check_manifest(e, &cmf, dslot, dgen, __func__);
        }
    }
    *out_tpg = MTLSizeMake(tpg_x ? tpg_x : 8u, tpg_y ? tpg_y : 8u, tpg_z_val ? tpg_z_val : 1u);
    return 1;
}

void core_cmd_enc_dispatch(bs_core_cmd_enc_t *e, bs_cpso_id cpso_id, uint32_t diag_oob,
                           const bs_core_dispatch_t *p) {
    if (!e || !p || !e->cmd) return;
    uint32_t dslot = p->pso_slot ? p->pso_slot : CORE_CMD_ID_SLOT(cpso_id.raw);
    uint32_t dgen  = p->pso_gen  ? p->pso_gen  : CORE_CMD_ID_GEN(cpso_id.raw);
    if (__builtin_expect(diag_oob || (!BS_CPSO_ID_IS_VALID(cpso_id) && p->pso_slot == 0u), 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_OOB_BINDING, dslot, dgen, 0u, __func__);
        return;
    }
    if (__builtin_expect(p->tg_x == 0u || p->tg_y == 0u || p->tg_z == 0u, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_DROP_ZERO_WORK, dslot, dgen, 0u, __func__);
        return;
    }
    MTLSize tpg = MTLSizeMake(8u, 8u, 1u);
    if (!cmd_dispatch_prepare(e, cpso_id, dslot, dgen, p->tpg_x, p->tpg_y, p->tpg_z, &tpg)) return;
    MTLSize tg = MTLSizeMake(p->tg_x, p->tg_y, p->tg_z);
    core_cmd_enc_trace_dispatch(e, dslot, dgen,
                                (uint32_t)tg.width, (uint32_t)tg.height, (uint32_t)tg.depth,
                                (uint32_t)tpg.width, (uint32_t)tpg.height, (uint32_t)tpg.depth,
                                0u, 0u, 0u);
    int32_t ts_di = bs_core_profiler_begin_disp(e->profiler, e->compute_enc, dslot, 0u);
    if ((p->tpg_z & BS_CORE_DISPATCH_THREADS_BIT) != 0u) {
        [e->compute_enc dispatchThreads:tg threadsPerThreadgroup:tpg];
    } else {
        [e->compute_enc dispatchThreadgroups:tg threadsPerThreadgroup:tpg];
    }
    bs_core_profiler_end_disp(e->profiler, e->compute_enc, ts_di);
    e->arg_table_dirty     |= CORE_CMD_DIRTY_ARGS;
    e->non_icb_disp_pending = 1u;
    e->receipts.dispatches++;
    core_cmd_enc_note_compute_work(e, MTLStageDispatch);
}

void core_cmd_enc_dispatch_indirect(bs_core_cmd_enc_t *e, bs_cpso_id cpso_id, bs_buf_id ind_buf,
                                    uint32_t diag_oob, const bs_core_dispatch_indirect_t *p) {
    if (!e || !p || !e->cmd) return;
    uint32_t dslot = p->pso_slot ? p->pso_slot : CORE_CMD_ID_SLOT(cpso_id.raw);
    uint32_t dgen  = p->pso_gen  ? p->pso_gen  : CORE_CMD_ID_GEN(cpso_id.raw);
    if (__builtin_expect(diag_oob || (!BS_CPSO_ID_IS_VALID(cpso_id) && p->pso_slot == 0u), 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_OOB_BINDING, dslot, dgen, 0u, __func__);
        return;
    }
    int is_threads      = (p->tpg_z & BS_CORE_DISPATCH_THREADS_BIT) != 0u;
    uint64_t need_bytes = is_threads ? 24ull : 12ull;
    bs_core_res_meta_t ind_m;
    int ind_ok = (BS_BUF_ID_IS_VALID(ind_buf) &&
                  bs_core_memory_get_contract_v1()->get_buf_meta(e->cmd->res, ind_buf, &ind_m) &&
                  ind_m.gpu_id != 0ull) ? 1 : 0;
    uint32_t bslot = p->buf_slot ? p->buf_slot : CORE_CMD_ID_SLOT(ind_buf.raw);
    uint32_t bgen  = p->buf_gen  ? p->buf_gen  : CORE_CMD_ID_GEN(ind_buf.raw);
    if (!ind_ok || (uint64_t)p->byte_offset + need_bytes > ind_m.byte_len) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_DROP_BAD_IND, bslot, bgen, p->byte_offset, __func__);
        return;
    }
    MTLSize tpg = MTLSizeMake(8u, 8u, 1u);
    if (!cmd_dispatch_prepare(e, cpso_id, dslot, dgen, p->tpg_x, p->tpg_y, p->tpg_z, &tpg)) {
        return;
    }
    uint32_t ix = 0u, iy = 0u, iz = 0u;
    if (__builtin_expect(e->cb_trace[e->cur_slot].disp_cnt < CORE_CMD_TRACE_MAX_DISP &&
                         ind_m.cpu_ptr != NULL, 0)) {
        const uint8_t *icpu = (const uint8_t *)ind_m.cpu_ptr;
        const uint32_t *iv  = (const uint32_t *)(icpu + p->byte_offset);
        ix = iv[0]; iy = iv[1]; iz = iv[2];
    }
    core_cmd_enc_trace_dispatch(e, dslot, dgen, ix, iy, iz,
                                (uint32_t)tpg.width, (uint32_t)tpg.height, (uint32_t)tpg.depth,
                                1u, bslot, p->byte_offset);
    int32_t ts_di = bs_core_profiler_begin_disp(e->profiler, e->compute_enc, dslot, 1u);
    MTLGPUAddress ind_addr = ind_m.gpu_id + (uint64_t)p->byte_offset;
    if (is_threads) {
        [e->compute_enc dispatchThreadsWithIndirectBuffer:ind_addr];
    } else {
        [e->compute_enc dispatchThreadgroupsWithIndirectBuffer:ind_addr
                                         threadsPerThreadgroup:tpg];
    }
    bs_core_profiler_end_disp(e->profiler, e->compute_enc, ts_di);
    e->arg_table_dirty     |= CORE_CMD_DIRTY_ARGS;
    e->non_icb_disp_pending = 1u;
    e->receipts.dispatches_indirect++;
    core_cmd_enc_note_compute_work(e, MTLStageDispatch);
}

/* ============================================================================
 * Decomposed Blit / Copy Engine (Explicit MRC Plan Ownership)
 * ============================================================================ */

typedef struct core_cmd_blit_plan {
    uint32_t       src_key, src_start, src_end;
    uint32_t       dst_key, dst_start, dst_end;
    id<MTLBuffer>  src_buf; /* +1 retained while in plan */
    id<MTLBuffer>  dst_buf; /* +1 retained while in plan */
    id<MTLTexture> src_tex; /* +1 retained while in plan */
    id<MTLTexture> dst_tex; /* +1 retained while in plan */
    bs_buf_id      dst_buf_id;
    bs_tex_id      dst_tex_id;
    uint32_t       mip, slice, sx, sy, dx, dy;
    uint32_t       dst_mip, dst_slice;
    uint32_t       b2t_src_off;
} core_cmd_blit_plan_t;

static void cmd_blit_plan_release(core_cmd_blit_plan_t *pl) {
    if (!pl) return;
    [pl->src_buf release];
    [pl->dst_buf release];
    [pl->src_tex release];
    [pl->dst_tex release];
    pl->src_buf = nil;
    pl->dst_buf = nil;
    pl->src_tex = nil;
    pl->dst_tex = nil;
}

static uint32_t cmd_tex_block_rows(MTLPixelFormat fmt, uint32_t height) {
    uint32_t bh = 1u;
    core_resource_fmt_block_info(fmt, NULL, NULL, &bh);
    if (bh > 1u) {
        uint32_t r = (height + bh - 1u) / bh;
        return r ? r : 1u;
    }
    return height;
}

static int cmd_tex_copy_span(MTLPixelFormat fmt, uint32_t w, uint32_t h, uint32_t bpr,
                             uint32_t aspect_flag, uint64_t *out_span) {
    uint32_t bb = 0u, bw = 1u;
    core_resource_fmt_block_info(fmt, &bb, &bw, NULL);
    if (fmt == MTLPixelFormatDepth32Float_Stencil8) bb = (aspect_flag == 2u) ? 1u : 4u;
    uint32_t b_rows = cmd_tex_block_rows(fmt, h);
    if (b_rows == 0u) b_rows = 1u;
    uint32_t b_cols = (bw > 1u) ? ((w + bw - 1u) / bw) : w;
    if (b_cols == 0u) b_cols = 1u;
    uint64_t tight_row = 0ull;
    if (bb > 0u) {
        if (__builtin_mul_overflow((uint64_t)b_cols, (uint64_t)bb, &tight_row)) return 0;
        if (bpr > 0u && tight_row > (uint64_t)bpr) tight_row = (uint64_t)bpr;
    } else {
        tight_row = (uint64_t)bpr;
    }
    uint64_t prior = 0ull;
    if (__builtin_mul_overflow((uint64_t)bpr, (uint64_t)(b_rows - 1u), &prior)) return 0;
    if (__builtin_add_overflow(prior, tight_row, out_span)) return 0;
    return 1;
}

static uint32_t cmd_tex_mip_dim(NSUInteger base, uint32_t mip) {
    NSUInteger d = (mip < 32u) ? (base >> mip) : 0u;
    return (d > 0u) ? (uint32_t)d : 1u;
}

static int cmd_blit_drop_warn(bs_core_cmd_t *cmd, const char *reason, const char *fn,
                              uint32_t slot, uint32_t gen, uint32_t code) {
    bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_WARN, reason, fn,
                     slot, gen, BS_NIB_FMT_HEX, "drop_code", code);
    return 0;
}

static int cmd_blit_prepare_buf_to_buf(bs_core_cmd_enc_t *e, const bs_core_cmd_blit_ids_t *ids,
                                       const bs_core_blit_copy_t *p, core_cmd_blit_plan_t *pl) {
    bs_core_cmd_t *cmd = e->cmd;
    uint32_t dsl = p->dst_slot ? p->dst_slot : CORE_CMD_ID_SLOT(ids->dst_buf.raw);
    if (p->byte_size == 0u || !BS_BUF_ID_IS_VALID(ids->src_buf)) {
        return cmd_blit_drop_warn(cmd, "blit_b2b_drop", __func__, p->src_slot, dsl, 0x01u);
    }
    pl->src_buf = core_resource_copy_buf(cmd->res, ids->src_buf);
    if (!pl->src_buf) return cmd_blit_drop_warn(cmd, "blit_b2b_drop", __func__, p->src_slot, dsl, 0x02u);
    if (ids->dst_is_uma) {
        core_res_staging_slice_t uma_sl;
        (void)bs_mem_zero(NULL, &uma_sl, sizeof(uma_sl));
        if (!core_resource_mem_lane_acquire_uma_dst(e->mem_lane, p->dst_offset, p->byte_size,
                                                    1u, &uma_sl)) {
            return cmd_blit_drop_warn(cmd, "blit_b2b_drop", __func__, p->src_slot, dsl, 0x07u);
        }
        pl->dst_buf = [uma_sl.buf retain];
        pl->dst_key = 0x7FFFFFFFu;
    } else {
        if (!BS_BUF_ID_IS_VALID(ids->dst_buf)) {
            return cmd_blit_drop_warn(cmd, "blit_b2b_drop", __func__, p->src_slot, dsl, 0x08u);
        }
        pl->dst_buf = core_resource_copy_buf(cmd->res, ids->dst_buf);
        if (!pl->dst_buf) return cmd_blit_drop_warn(cmd, "blit_b2b_drop", __func__, p->src_slot, dsl, 0x09u);
        pl->dst_buf_id = ids->dst_buf;
        pl->dst_key    = dsl;
    }
    uint64_t src_end = 0ull, dst_end = 0ull;
    if (__builtin_add_overflow((uint64_t)p->src_offset, (uint64_t)p->byte_size, &src_end) ||
        src_end > (uint64_t)pl->src_buf.length ||
        __builtin_add_overflow((uint64_t)p->dst_offset, (uint64_t)p->byte_size, &dst_end) ||
        dst_end > (uint64_t)pl->dst_buf.length) {
        return cmd_blit_drop_warn(cmd, "blit_b2b_drop", __func__, p->src_slot, dsl, 0x0Au);
    }
    pl->src_key   = p->src_slot ? p->src_slot : CORE_CMD_ID_SLOT(ids->src_buf.raw);
    pl->src_start = p->src_offset;
    pl->src_end   = (src_end <= (uint64_t)UINT32_MAX) ? (uint32_t)src_end : UINT32_MAX;
    pl->dst_start = p->dst_offset;
    pl->dst_end   = (dst_end <= (uint64_t)UINT32_MAX) ? (uint32_t)dst_end : UINT32_MAX;
    return 1;
}

static int cmd_blit_prepare_tex_to_buf(bs_core_cmd_enc_t *e, const bs_core_cmd_blit_ids_t *ids,
                                       const bs_core_blit_copy_t *p, core_cmd_blit_plan_t *pl) {
    bs_core_cmd_t *cmd = e->cmd;
    uint32_t ssl = p->src_slot ? p->src_slot : CORE_CMD_ID_SLOT(ids->src_tex.raw);
    if (p->width == 0u || p->height == 0u || !BS_TEX_ID_IS_VALID(ids->src_tex)) {
        return cmd_blit_drop_warn(cmd, "blit_t2b_drop", __func__, ssl, p->src_gen, 0x01u);
    }
    pl->src_tex = core_resource_copy_tex(cmd->res, ids->src_tex);
    if (!pl->src_tex) return cmd_blit_drop_warn(cmd, "blit_t2b_drop", __func__, ssl, p->src_gen, 0x02u);
    pl->mip   = p->reserved & 0xFFFFu;
    pl->slice = (p->reserved >> 16) & 0xFFFFu;
    if (pl->mip >= (uint32_t)pl->src_tex.mipmapLevelCount) {
        return cmd_blit_drop_warn(cmd, "blit_t2b_drop", __func__, ssl, p->src_gen, 0x03u);
    }
    uint32_t max_slices = core_resource_tex_slice_count(pl->src_tex, pl->mip);
    if (pl->slice >= max_slices) {
        bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "blit_t2b_oob_slice", __func__, p->src_slot, p->src_gen,
                         BS_NIB_FMT_U16_PAIR, "slice_max",
                         ((pl->slice & 0xFFFFu) << 16) | (max_slices & 0xFFFFu));
        return 0;
    }
    pl->sx = p->src_offset & 0xFFFFu;
    pl->sy = (p->src_offset >> 16) & 0xFFFFu;
    uint32_t mw = cmd_tex_mip_dim(pl->src_tex.width, pl->mip);
    uint32_t mh = cmd_tex_mip_dim(pl->src_tex.height, pl->mip);
    uint64_t sx_end = 0ull, sy_end = 0ull;
    if (__builtin_add_overflow((uint64_t)pl->sx, (uint64_t)p->width, &sx_end) || sx_end > (uint64_t)mw ||
        __builtin_add_overflow((uint64_t)pl->sy, (uint64_t)p->height, &sy_end) || sy_end > (uint64_t)mh) {
        return cmd_blit_drop_warn(cmd, "blit_t2b_drop", __func__, ssl, p->src_gen, 0x04u);
    }
    int is_1d = (pl->src_tex.textureType == MTLTextureType1D ||
                 pl->src_tex.textureType == MTLTextureType1DArray);
    if (!is_1d && p->bytes_per_row == 0u) {
        return cmd_blit_drop_warn(cmd, "blit_t2b_drop", __func__, ssl, p->src_gen, 0x05u);
    }
    uint64_t span = 0ull;
    if (!cmd_tex_copy_span(pl->src_tex.pixelFormat, p->width, p->height, p->bytes_per_row,
                           p->byte_size, &span)) {
        return cmd_blit_drop_warn(cmd, "blit_t2b_drop", __func__, ssl, p->src_gen, 0x06u);
    }
    uint32_t span32 = (span > 0ull && span < UINT32_MAX) ? (uint32_t)span : UINT32_MAX;
    if (ids->dst_is_uma) {
        if (span == 0ull || span > (uint64_t)UINT32_MAX) {
            return cmd_blit_drop_warn(cmd, "blit_t2b_drop", __func__, ssl, p->src_gen, 0x07u);
        }
        core_res_staging_slice_t uma_sl;
        (void)bs_mem_zero(NULL, &uma_sl, sizeof(uma_sl));
        if (!core_resource_mem_lane_acquire_uma_dst(e->mem_lane, p->dst_offset, (uint32_t)span,
                                                    16u, &uma_sl)) {
            return cmd_blit_drop_warn(cmd, "blit_t2b_drop", __func__, ssl, p->src_gen, 0x07u);
        }
        pl->dst_buf = [uma_sl.buf retain];
        pl->dst_key = 0x7FFFFFFFu;
    } else {
        if (!BS_BUF_ID_IS_VALID(ids->dst_buf)) {
            return cmd_blit_drop_warn(cmd, "blit_t2b_drop", __func__, ssl, p->src_gen, 0x08u);
        }
        pl->dst_buf = core_resource_copy_buf(cmd->res, ids->dst_buf);
        if (!pl->dst_buf) return cmd_blit_drop_warn(cmd, "blit_t2b_drop", __func__, ssl, p->src_gen, 0x09u);
        pl->dst_buf_id = ids->dst_buf;
        pl->dst_key    = p->dst_slot ? p->dst_slot : CORE_CMD_ID_SLOT(ids->dst_buf.raw);
    }
    uint64_t dst_end = 0ull;
    if (__builtin_add_overflow((uint64_t)p->dst_offset, span, &dst_end) ||
        dst_end > (uint64_t)pl->dst_buf.length ||
        (span == 0ull && (uint64_t)p->dst_offset >= (uint64_t)pl->dst_buf.length)) {
        return cmd_blit_drop_warn(cmd, "blit_t2b_drop", __func__, ssl, p->src_gen, 0x0Au);
    }
    pl->src_key    = 0x80000000u | ssl;
    pl->src_start  = 0u;
    pl->src_end    = UINT32_MAX;
    pl->dst_start  = p->dst_offset;
    pl->dst_end    = (p->dst_offset <= UINT32_MAX - span32) ? (p->dst_offset + span32) : UINT32_MAX;
    return 1;
}

static int cmd_blit_prepare_buf_to_tex(bs_core_cmd_enc_t *e, const bs_core_cmd_blit_ids_t *ids,
                                       const bs_core_blit_copy_t *p, core_cmd_blit_plan_t *pl) {
    bs_core_cmd_t *cmd   = e->cmd;
    uint32_t eff_src_off = p->src_offset;
    uint32_t dsl         = p->dst_slot ? p->dst_slot : CORE_CMD_ID_SLOT(ids->dst_tex.raw);
    if (p->width == 0u || p->height == 0u || !BS_TEX_ID_IS_VALID(ids->dst_tex)) {
        return cmd_blit_drop_warn(cmd, "blit_b2t_drop", __func__, dsl, p->dst_gen, 0x01u);
    }
    pl->dst_tex = core_resource_copy_tex(cmd->res, ids->dst_tex);
    if (!pl->dst_tex) return cmd_blit_drop_warn(cmd, "blit_b2t_drop", __func__, dsl, p->dst_gen, 0x02u);
    pl->dst_tex_id = ids->dst_tex;
    pl->mip        = p->reserved & 0xFFFFu;
    pl->slice      = (p->reserved >> 16) & 0xFFFFu;
    if (pl->mip >= (uint32_t)pl->dst_tex.mipmapLevelCount) {
        return cmd_blit_drop_warn(cmd, "blit_b2t_drop", __func__, dsl, p->dst_gen, 0x03u);
    }
    uint32_t max_slices = core_resource_tex_slice_count(pl->dst_tex, pl->mip);
    if (pl->slice >= max_slices) {
        bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "blit_b2t_oob_slice", __func__, p->dst_slot, p->dst_gen,
                         BS_NIB_FMT_U16_PAIR, "slice_max",
                         ((pl->slice & 0xFFFFu) << 16) | (max_slices & 0xFFFFu));
        return 0;
    }
    pl->dx = p->dst_offset & 0xFFFFu;
    pl->dy = (p->dst_offset >> 16) & 0xFFFFu;
    uint32_t mw = cmd_tex_mip_dim(pl->dst_tex.width, pl->mip);
    uint32_t mh = cmd_tex_mip_dim(pl->dst_tex.height, pl->mip);
    uint64_t dx_end = 0ull, dy_end = 0ull;
    if (__builtin_add_overflow((uint64_t)pl->dx, (uint64_t)p->width, &dx_end) || dx_end > (uint64_t)mw ||
        __builtin_add_overflow((uint64_t)pl->dy, (uint64_t)p->height, &dy_end) || dy_end > (uint64_t)mh) {
        return cmd_blit_drop_warn(cmd, "blit_b2t_drop", __func__, dsl, p->dst_gen, 0x04u);
    }
    int is_1d = (pl->dst_tex.textureType == MTLTextureType1D ||
                 pl->dst_tex.textureType == MTLTextureType1DArray);
    if (!is_1d && p->bytes_per_row == 0u) {
        return cmd_blit_drop_warn(cmd, "blit_b2t_drop", __func__, dsl, p->dst_gen, 0x05u);
    }
    uint64_t span = 0ull;
    if (!cmd_tex_copy_span(pl->dst_tex.pixelFormat, p->width, p->height, p->bytes_per_row,
                           p->byte_size, &span)) {
        return cmd_blit_drop_warn(cmd, "blit_b2t_drop", __func__, dsl, p->dst_gen, 0x06u);
    }
    uint32_t span32 = (span > 0ull && span < UINT32_MAX) ? (uint32_t)span : UINT32_MAX;
    if (ids->src_is_uma) {
        if (span == 0ull || span > (uint64_t)UINT32_MAX) {
            return cmd_blit_drop_warn(cmd, "blit_b2t_drop", __func__, dsl, p->dst_gen, 0x07u);
        }
        core_res_staging_slice_t stg_sl;
        (void)bs_mem_zero(NULL, &stg_sl, sizeof(stg_sl));
        if (!core_resource_mem_lane_stage_uma_offset(e->mem_lane, e->cur_slot, p->src_offset,
                                                     (uint32_t)span, 256u, &stg_sl)) {
            return cmd_blit_drop_warn(cmd, "blit_b2t_drop", __func__, dsl, p->dst_gen, 0x07u);
        }
        pl->src_buf   = [stg_sl.buf retain];
        eff_src_off   = stg_sl.offset;
        pl->src_key   = 0x7FFFFFFFu;
        pl->src_start = eff_src_off;
        pl->src_end   = (eff_src_off <= UINT32_MAX - span32) ? (eff_src_off + span32) : UINT32_MAX;
    } else {
        if (!BS_BUF_ID_IS_VALID(ids->src_buf)) {
            return cmd_blit_drop_warn(cmd, "blit_b2t_drop", __func__, dsl, p->dst_gen, 0x08u);
        }
        pl->src_buf = core_resource_copy_buf(cmd->res, ids->src_buf);
        if (!pl->src_buf) return cmd_blit_drop_warn(cmd, "blit_b2t_drop", __func__, dsl, p->dst_gen, 0x09u);
        uint64_t src_end = 0ull;
        if (__builtin_add_overflow((uint64_t)p->src_offset, span, &src_end) ||
            src_end > (uint64_t)pl->src_buf.length ||
            (span == 0ull && (uint64_t)p->src_offset >= (uint64_t)pl->src_buf.length)) {
            return cmd_blit_drop_warn(cmd, "blit_b2t_drop", __func__, dsl, p->dst_gen, 0x0Au);
        }
        pl->src_key   = p->src_slot ? p->src_slot : CORE_CMD_ID_SLOT(ids->src_buf.raw);
        pl->src_start = p->src_offset;
        pl->src_end   = (p->src_offset <= UINT32_MAX - span32) ? (p->src_offset + span32) : UINT32_MAX;
    }
    pl->dst_key     = 0x80000000u | dsl;
    pl->dst_start   = 0u;
    pl->dst_end     = UINT32_MAX;
    pl->b2t_src_off = eff_src_off;
    return 1;
}

static int cmd_blit_maybe_bounce_t2t(bs_core_cmd_enc_t *e, const bs_core_cmd_blit_ids_t *ids,
                                     const bs_core_blit_copy_t *p,
                                     id<MTLTexture> src_tex, id<MTLTexture> dst_tex);

static int cmd_blit_prepare_tex_to_tex(bs_core_cmd_enc_t *e, const bs_core_cmd_blit_ids_t *ids,
                                       const bs_core_blit_copy_t *p, core_cmd_blit_plan_t *pl) {
    bs_core_cmd_t *cmd = e->cmd;
    uint32_t sslot = p->src_slot ? p->src_slot : CORE_CMD_ID_SLOT(ids->src_tex.raw);
    uint32_t dslot = p->dst_slot ? p->dst_slot : CORE_CMD_ID_SLOT(ids->dst_tex.raw);
    if (!BS_TEX_ID_IS_VALID(ids->src_tex) || !BS_TEX_ID_IS_VALID(ids->dst_tex)) {
        return cmd_blit_drop_warn(cmd, "blit_t2t_drop", __func__, sslot, dslot, 0x01u);
    }
    pl->src_tex = core_resource_copy_tex(cmd->res, ids->src_tex);
    pl->dst_tex = core_resource_copy_tex(cmd->res, ids->dst_tex);
    if (!pl->src_tex || !pl->dst_tex) {
        return cmd_blit_drop_warn(cmd, "blit_t2t_drop", __func__, sslot, dslot, 0x02u);
    }
    if (__builtin_expect(cmd_blit_maybe_bounce_t2t(e, ids, p, pl->src_tex, pl->dst_tex), 0)) {
        return 2;
    }
    pl->dst_tex_id = ids->dst_tex;
    if (p->width > 0u && p->height > 0u) {
        pl->sx        = p->src_offset & 0xFFFFu;
        pl->sy        = (p->src_offset >> 16) & 0xFFFFu;
        pl->dx        = p->dst_offset & 0xFFFFu;
        pl->dy        = (p->dst_offset >> 16) & 0xFFFFu;
        pl->mip       = BS_CORE_T2T_SRC_MIP(p->reserved);
        pl->slice     = BS_CORE_T2T_SRC_SLICE(p->reserved);
        pl->dst_mip   = BS_CORE_T2T_DST_MIP(p->reserved);
        pl->dst_slice = BS_CORE_T2T_DST_SLICE(p->reserved);
        if (pl->mip >= (uint32_t)pl->src_tex.mipmapLevelCount ||
            pl->dst_mip >= (uint32_t)pl->dst_tex.mipmapLevelCount) {
            return cmd_blit_drop_warn(cmd, "blit_t2t_drop", __func__, sslot, dslot, 0x03u);
        }
        uint32_t src_slices = core_resource_tex_slice_count(pl->src_tex, pl->mip);
        uint32_t dst_slices = core_resource_tex_slice_count(pl->dst_tex, pl->dst_mip);
        if (pl->slice >= src_slices || pl->dst_slice >= dst_slices) {
            bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                             "blit_t2t_oob_slice", __func__, p->src_slot, p->dst_slot,
                             BS_NIB_FMT_U16_PAIR, "src_dst_slice",
                             ((pl->slice & 0xFFFFu) << 16) | (pl->dst_slice & 0xFFFFu));
            return 0;
        }
        uint32_t smw = cmd_tex_mip_dim(pl->src_tex.width, pl->mip);
        uint32_t smh = cmd_tex_mip_dim(pl->src_tex.height, pl->mip);
        uint32_t dmw = cmd_tex_mip_dim(pl->dst_tex.width, pl->dst_mip);
        uint32_t dmh = cmd_tex_mip_dim(pl->dst_tex.height, pl->dst_mip);
        uint64_t sx_e = 0ull, sy_e = 0ull, dx_e = 0ull, dy_e = 0ull;
        if (__builtin_add_overflow((uint64_t)pl->sx, (uint64_t)p->width, &sx_e) || sx_e > (uint64_t)smw ||
            __builtin_add_overflow((uint64_t)pl->sy, (uint64_t)p->height, &sy_e) || sy_e > (uint64_t)smh ||
            __builtin_add_overflow((uint64_t)pl->dx, (uint64_t)p->width, &dx_e) || dx_e > (uint64_t)dmw ||
            __builtin_add_overflow((uint64_t)pl->dy, (uint64_t)p->height, &dy_e) || dy_e > (uint64_t)dmh) {
            return cmd_blit_drop_warn(cmd, "blit_t2t_drop", __func__, sslot, dslot, 0x04u);
        }
    }
    pl->src_key    = 0x80000000u | sslot;
    pl->src_start  = 0u;
    pl->src_end    = UINT32_MAX;
    pl->dst_key    = 0x80000000u | dslot;
    pl->dst_start  = 0u;
    pl->dst_end    = UINT32_MAX;
    return 1;
}

static void cmd_blit_encode_copy(bs_core_cmd_enc_t *e, const bs_core_blit_copy_t *p,
                                 const core_cmd_blit_plan_t *pl) {
    switch (p->copy_kind) {
        case 0u:
            [e->compute_enc copyFromBuffer:pl->src_buf sourceOffset:p->src_offset
                                  toBuffer:pl->dst_buf destinationOffset:p->dst_offset
                                      size:p->byte_size];
            break;
        case 1u: {
            int src_3d        = (pl->src_tex.textureType == MTLTextureType3D) ? 1 : 0;
            NSUInteger eff_ss = src_3d ? 0u : pl->slice;
            NSUInteger eff_sz = src_3d ? pl->slice : 0u;
            if (pl->src_tex.pixelFormat == MTLPixelFormatDepth32Float_Stencil8) {
                MTLBlitOption bo = (p->byte_size == 2u)
                                       ? MTLBlitOptionStencilFromDepthStencil
                                       : MTLBlitOptionDepthFromDepthStencil;
                [e->compute_enc copyFromTexture:pl->src_tex sourceSlice:eff_ss sourceLevel:pl->mip
                                   sourceOrigin:MTLOriginMake(pl->sx, pl->sy, eff_sz)
                                     sourceSize:MTLSizeMake(p->width, p->height, 1)
                                       toBuffer:pl->dst_buf destinationOffset:p->dst_offset
                          destinationBytesPerRow:p->bytes_per_row destinationBytesPerImage:0
                                        options:bo];
            } else {
                [e->compute_enc copyFromTexture:pl->src_tex sourceSlice:eff_ss sourceLevel:pl->mip
                                   sourceOrigin:MTLOriginMake(pl->sx, pl->sy, eff_sz)
                                     sourceSize:MTLSizeMake(p->width, p->height, 1)
                                       toBuffer:pl->dst_buf destinationOffset:p->dst_offset
                          destinationBytesPerRow:p->bytes_per_row destinationBytesPerImage:0];
            }
            break;
        }
        case 2u: {
            int dst_3d        = (pl->dst_tex.textureType == MTLTextureType3D) ? 1 : 0;
            NSUInteger eff_ds = dst_3d ? 0u : pl->slice;
            NSUInteger eff_dz = dst_3d ? pl->slice : 0u;
            if (pl->dst_tex.pixelFormat == MTLPixelFormatDepth32Float_Stencil8) {
                MTLBlitOption bo = (p->byte_size == 2u)
                                       ? MTLBlitOptionStencilFromDepthStencil
                                       : MTLBlitOptionDepthFromDepthStencil;
                [e->compute_enc copyFromBuffer:pl->src_buf sourceOffset:pl->b2t_src_off
                             sourceBytesPerRow:p->bytes_per_row sourceBytesPerImage:0
                                    sourceSize:MTLSizeMake(p->width, p->height, 1)
                                     toTexture:pl->dst_tex destinationSlice:eff_ds
                              destinationLevel:pl->mip
                             destinationOrigin:MTLOriginMake(pl->dx, pl->dy, eff_dz)
                                       options:bo];
            } else {
                [e->compute_enc copyFromBuffer:pl->src_buf sourceOffset:pl->b2t_src_off
                             sourceBytesPerRow:p->bytes_per_row sourceBytesPerImage:0
                                    sourceSize:MTLSizeMake(p->width, p->height, 1)
                                     toTexture:pl->dst_tex destinationSlice:eff_ds
                              destinationLevel:pl->mip
                             destinationOrigin:MTLOriginMake(pl->dx, pl->dy, eff_dz)];
            }
            break;
        }
        case 3u:
            if (p->width > 0u && p->height > 0u) {
                int src_3d = (pl->src_tex.textureType == MTLTextureType3D) ? 1 : 0;
                int dst_3d = (pl->dst_tex.textureType == MTLTextureType3D) ? 1 : 0;
                [e->compute_enc copyFromTexture:pl->src_tex
                                    sourceSlice:(src_3d ? 0u : pl->slice)
                                    sourceLevel:pl->mip
                                   sourceOrigin:MTLOriginMake(pl->sx, pl->sy, src_3d ? pl->slice : 0u)
                                     sourceSize:MTLSizeMake(p->width, p->height, 1)
                                      toTexture:pl->dst_tex
                               destinationSlice:(dst_3d ? 0u : pl->dst_slice)
                               destinationLevel:pl->dst_mip
                              destinationOrigin:MTLOriginMake(pl->dx, pl->dy,
                                                              dst_3d ? pl->dst_slice : 0u)];
            } else {
                [e->compute_enc copyFromTexture:pl->src_tex toTexture:pl->dst_tex];
            }
            break;
        default:
            break;
    }
}

static int cmd_blit_execute(bs_core_cmd_enc_t *e, const bs_core_blit_copy_t *p,
                            const core_cmd_blit_plan_t *pl) {
    if ((pl->src_tex && pl->src_tex.storageMode == MTLStorageModeMemoryless) ||
        (pl->dst_tex && pl->dst_tex.storageMode == MTLStorageModeMemoryless)) {
        uint32_t bad_sl = (pl->src_tex && pl->src_tex.storageMode == MTLStorageModeMemoryless)
                              ? p->src_slot : p->dst_slot;
        core_cmd_enc_report(e, BS_CORE_CONTRACT_STORAGE_MISUSE,
                            bad_sl, 0u, (1u << 24) | (bad_sl & 0xFFFFFFu), __func__);
        return 0;
    }
    core_cmd_enc_ensure_cmdbuf(e);
    if (!core_cmd_enc_ensure_unified_compute(e, MTLStageBlit, BS_CORE_PROF_KIND_BLIT,
                                             p->src_slot, p->dst_slot, p->copy_kind,
                                             p->width, p->height, 0)) {
        bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "blit_nil_compute_enc", __func__, p->src_slot, p->dst_slot,
                         BS_NIB_FMT_U32, "copy_kind", p->copy_kind);
        return 0;
    }
    core_cmd_enc_note_blit_hazard(e, pl->src_key, pl->src_start, pl->src_end,
                                  pl->dst_key, pl->dst_start, pl->dst_end);
    int32_t ts_di = bs_core_profiler_begin_disp(e->profiler, e->compute_enc,
                                                BS_CORE_TS_PSO_BLIT, (uint16_t)p->copy_kind);
    cmd_blit_encode_copy(e, p, pl);
    bs_core_profiler_end_disp(e->profiler, e->compute_enc, ts_di);
    if ((p->copy_kind == 2u || p->copy_kind == 3u) && BS_TEX_ID_IS_VALID(pl->dst_tex_id)) {
        core_resource_tex_mark_written(e->cmd->res, pl->dst_tex_id);
    } else if ((p->copy_kind == 0u || p->copy_kind == 1u) && BS_BUF_ID_IS_VALID(pl->dst_buf_id)) {
        core_resource_buf_mark_written(e->cmd->res, pl->dst_buf_id);
    }
    e->receipts.blits++;
    core_cmd_enc_note_compute_work(e, MTLStageBlit);
    core_cmd_enc_trace_blit(e);
    return 1;
}

static void cmd_blit_fill_bounce_dims(bs_core_tex_bounce_t *tb, uint32_t w, uint32_t h,
                                      uint32_t sx, uint32_t sy, uint32_t smw, uint32_t smh,
                                      uint32_t dx, uint32_t dy, uint32_t dmw, uint32_t dmh,
                                      uint32_t s_bb, uint32_t s_bw, uint32_t s_bh,
                                      uint32_t d_bw, uint32_t d_bh) {
    int s_comp = (s_bw > 1u || s_bh > 1u);
    int d_comp = (d_bw > 1u || d_bh > 1u);
    if (s_comp && d_comp) {
        uint32_t bx  = (w + s_bw - 1u) / s_bw; if (!bx) bx = 1u;
        uint32_t by  = (h + s_bh - 1u) / s_bh; if (!by) by = 1u;
        uint32_t saw = bx * s_bw, sah = by * s_bh, daw = bx * d_bw, dah = by * d_bh;
        tb->src_w         = (sx + saw <= smw) ? saw : (smw - sx);
        tb->src_h         = (sy + sah <= smh) ? sah : (smh - sy);
        tb->dst_w         = (dx + daw <= dmw) ? daw : (dmw - dx);
        tb->dst_h         = (dy + dah <= dmh) ? dah : (dmh - dy);
        tb->bytes_per_row = bx * s_bb;
        tb->byte_size     = tb->bytes_per_row * by;
    } else if (!s_comp && d_comp) {
        tb->src_w         = w;
        tb->src_h         = h;
        tb->dst_w         = (dx + w * d_bw <= dmw) ? (w * d_bw) : (dmw - dx);
        tb->dst_h         = (dy + h * d_bh <= dmh) ? (h * d_bh) : (dmh - dy);
        tb->bytes_per_row = w * s_bb;
        tb->byte_size     = tb->bytes_per_row * h;
    } else if (s_comp && !d_comp) {
        uint32_t bx = (w + s_bw - 1u) / s_bw; if (!bx) bx = 1u;
        uint32_t by = (h + s_bh - 1u) / s_bh; if (!by) by = 1u;
        tb->src_w         = (sx + bx * s_bw <= smw) ? (bx * s_bw) : (smw - sx);
        tb->src_h         = (sy + by * s_bh <= smh) ? (by * s_bh) : (smh - sy);
        tb->dst_w         = bx;
        tb->dst_h         = by;
        tb->bytes_per_row = bx * s_bb;
        tb->byte_size     = tb->bytes_per_row * by;
    } else {
        tb->src_w         = w;
        tb->src_h         = h;
        tb->dst_w         = w;
        tb->dst_h         = h;
        tb->bytes_per_row = w * s_bb;
        tb->byte_size     = tb->bytes_per_row * h;
    }
}

static int cmd_blit_ds_pair_aspect(MTLPixelFormat a, MTLPixelFormat b,
                                   uint32_t *out_bb, uint32_t *out_aspect) {
    if ((a == MTLPixelFormatDepth32Float_Stencil8 && b == MTLPixelFormatDepth32Float) ||
        (b == MTLPixelFormatDepth32Float_Stencil8 && a == MTLPixelFormatDepth32Float)) {
        if (out_bb)     *out_bb     = 4u;
        if (out_aspect) *out_aspect = 1u;
        return 1;
    }
    if ((a == MTLPixelFormatDepth32Float_Stencil8 && b == MTLPixelFormatStencil8) ||
        (b == MTLPixelFormatDepth32Float_Stencil8 && a == MTLPixelFormatStencil8)) {
        if (out_bb)     *out_bb     = 1u;
        if (out_aspect) *out_aspect = 2u;
        return 1;
    }
    return 0;
}

static int cmd_blit_maybe_bounce_t2t(bs_core_cmd_enc_t *e, const bs_core_cmd_blit_ids_t *ids,
                                     const bs_core_blit_copy_t *p,
                                     id<MTLTexture> src_tex, id<MTLTexture> dst_tex) {
    MTLPixelFormat sfmt = src_tex.pixelFormat;
    MTLPixelFormat dfmt = dst_tex.pixelFormat;
    uint32_t s_bb = 0u, s_bw = 1u, s_bh = 1u;
    core_resource_fmt_block_info(sfmt, &s_bb, &s_bw, &s_bh);
    int s_comp = (s_bw > 1u || s_bh > 1u);
    if (__builtin_expect(sfmt == dfmt && !s_comp, 1)) return 0;

    uint32_t d_bb = s_bb, d_bw = s_bw, d_bh = s_bh;
    if (sfmt != dfmt) core_resource_fmt_block_info(dfmt, &d_bb, &d_bw, &d_bh);
    uint32_t ds_bb = 0u;
    int is_ds_pair = (sfmt != dfmt) && cmd_blit_ds_pair_aspect(sfmt, dfmt, &ds_bb, NULL);
    if (is_ds_pair) { s_bb = ds_bb; d_bb = ds_bb; }
    uint32_t smip = BS_CORE_T2T_SRC_MIP(p->reserved);
    uint32_t dmip = BS_CORE_T2T_DST_MIP(p->reserved);
    if (smip >= (uint32_t)src_tex.mipmapLevelCount || dmip >= (uint32_t)dst_tex.mipmapLevelCount) {
        return 0;
    }
    uint32_t smw = cmd_tex_mip_dim(src_tex.width, smip), smh = cmd_tex_mip_dim(src_tex.height, smip);
    uint32_t dmw = cmd_tex_mip_dim(dst_tex.width, dmip), dmh = cmd_tex_mip_dim(dst_tex.height, dmip);
    uint32_t sx  = p->src_offset & 0xFFFFu, sy = (p->src_offset >> 16) & 0xFFFFu;
    uint32_t dx  = p->dst_offset & 0xFFFFu, dy = (p->dst_offset >> 16) & 0xFFFFu;
    uint32_t w   = p->width ? p->width : smw;
    uint32_t h   = p->height ? p->height : smh;
    int d_comp   = (d_bw > 1u || d_bh > 1u);
    int bc_dim_mismatch = (s_comp && d_comp &&
                           ((w % s_bw != 0u) || (h % s_bh != 0u) || smw != dmw || smh != dmh));
    if ((sfmt == dfmt && !bc_dim_mismatch) || s_bb == 0u || s_bb != d_bb ||
        sx >= smw || sy >= smh || dx >= dmw || dy >= dmh) {
        return 0;
    }

    bs_core_tex_bounce_t tb;
    (void)bs_mem_zero(NULL, &tb, sizeof(tb));
    tb.src_slot  = p->src_slot; tb.src_gen   = p->src_gen;
    tb.src_x     = sx;          tb.src_y     = sy;
    tb.src_mip   = smip;        tb.src_slice = BS_CORE_T2T_SRC_SLICE(p->reserved);
    tb.dst_slot  = p->dst_slot; tb.dst_gen   = p->dst_gen;
    tb.dst_x     = dx;          tb.dst_y     = dy;
    tb.dst_mip   = dmip;        tb.dst_slice = BS_CORE_T2T_DST_SLICE(p->reserved);
    cmd_blit_fill_bounce_dims(&tb, w, h, sx, sy, smw, smh, dx, dy, dmw, dmh,
                              s_bb, s_bw, s_bh, d_bw, d_bh);
    if (is_ds_pair && (tb.bytes_per_row & 3u) != 0u) {
        tb.bytes_per_row = (tb.bytes_per_row + 3u) & ~3u;
        tb.byte_size     = tb.bytes_per_row * tb.src_h;
    }
    int rc = core_cmd_enc_copy_tex_bounce(e, ids->src_tex, ids->dst_tex, &tb);
    if (rc != BS_CORE_OK) {
        bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "blit_cross_fmt_bounce_fail", __func__, p->src_slot, p->dst_slot,
                         BS_NIB_FMT_I32, "rc", (uint32_t)rc);
    }
    return 1;
}

void core_cmd_enc_blit_copy(bs_core_cmd_enc_t *e, const bs_core_cmd_blit_ids_t *ids,
                            const bs_core_blit_copy_t *p) {
    if (!e || !ids || !p || !e->cmd) return;
    if (p->copy_kind == 4u) {
        int rc = core_cmd_enc_readback_uma_tex(e, ids->src_tex, p);
        if (rc != BS_CORE_OK) {
            bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                             "blit_uma_readback_fail", __func__, p->src_slot, p->src_gen,
                             BS_NIB_FMT_I32, "rc", (uint32_t)rc);
        }
        return;
    }

    core_cmd_blit_plan_t pl;
    (void)bs_mem_zero(NULL, &pl, sizeof(pl));
    pl.b2t_src_off = p->src_offset;
    int ok = 0;
    switch (p->copy_kind) {
        case 0u: ok = cmd_blit_prepare_buf_to_buf(e, ids, p, &pl); break;
        case 1u: ok = cmd_blit_prepare_tex_to_buf(e, ids, p, &pl); break;
        case 2u: ok = cmd_blit_prepare_buf_to_tex(e, ids, p, &pl); break;
        case 3u: ok = cmd_blit_prepare_tex_to_tex(e, ids, p, &pl); break;
        default: break;
    }
    if (ok == 2) {
        cmd_blit_plan_release(&pl);
        return;
    }
    if (!ok) {
        bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "blit_dropped_invalid", __func__, p->src_slot, p->dst_slot,
                         BS_NIB_FMT_U32, "copy_kind", p->copy_kind);
        cmd_blit_plan_release(&pl);
        return;
    }
    (void)cmd_blit_execute(e, p, &pl);
    cmd_blit_plan_release(&pl);
}

int core_cmd_enc_upload_buffer(bs_core_cmd_enc_t *e, bs_buf_id dst_buf, uint32_t dst_offset,
                               const void *src, uint32_t byte_size) {
    if (!e || !e->cmd || !src || byte_size == 0u || !BS_BUF_ID_IS_VALID(dst_buf)) {
        return BS_CORE_ERR_INVALID;
    }
    id<MTLBuffer> dst = core_resource_copy_buf(e->cmd->res, dst_buf);
    uint64_t dst_end  = 0ull;
    if (!dst || __builtin_add_overflow((uint64_t)dst_offset, (uint64_t)byte_size, &dst_end) ||
        dst_end > (uint64_t)dst.length) {
        [dst release];
        return BS_CORE_ERR_INVALID;
    }
    core_cmd_enc_ensure_cmdbuf(e);
    if (!e->cmdbuf_open) {
        [dst release];
        return BS_CORE_ERR_DEVICE;
    }
    core_res_staging_slice_t stg;
    (void)bs_mem_zero(NULL, &stg, sizeof(stg));
    if (!core_resource_mem_lane_stage_copy(e->mem_lane, e->cur_slot, src, byte_size, 16u, &stg)) {
        bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "upload_buf_stage_alloc_fail", __func__, 0u, 0u,
                         BS_NIB_FMT_U32, "bytes", byte_size);
        [dst release];
        return BS_CORE_ERR_INVALID;
    }
    uint32_t dslot = CORE_CMD_ID_SLOT(dst_buf.raw);
    bs_core_blit_copy_t p;
    (void)bs_mem_zero(NULL, &p, sizeof(p));
    p.copy_kind  = 0u;
    p.src_slot   = 0xFFFFFFFFu;
    p.dst_slot   = dslot;
    p.src_offset = stg.offset;
    p.dst_offset = dst_offset;
    p.byte_size  = byte_size;

    core_cmd_blit_plan_t pl;
    (void)bs_mem_zero(NULL, &pl, sizeof(pl));
    pl.src_buf    = stg.buf;
    pl.dst_buf    = dst;
    pl.dst_buf_id = dst_buf;
    pl.src_key    = 0x7FFFFFFFu;
    pl.src_start  = stg.offset;
    pl.src_end    = (stg.offset <= UINT32_MAX - byte_size) ? (stg.offset + byte_size) : UINT32_MAX;
    pl.dst_key    = dslot;
    pl.dst_start  = dst_offset;
    pl.dst_end    = (dst_offset <= UINT32_MAX - byte_size) ? (dst_offset + byte_size) : UINT32_MAX;
    int ok = cmd_blit_execute(e, &p, &pl);
    [dst release];
    if (!ok) {
        bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "upload_buf_blit_fail", __func__, 0u, 0u,
                         BS_NIB_FMT_U32, "bytes", byte_size);
        return BS_CORE_ERR_DEVICE;
    }
    e->receipts.bytes_uploaded += (uint64_t)byte_size;
    return BS_CORE_OK;
}

static int cmd_tex_bounce_validate(bs_core_cmd_enc_t *e, id<MTLTexture> src_tex,
                                   id<MTLTexture> dst_tex, const bs_core_tex_bounce_t *d) {
    if (!e || !e->cmd || !d || !src_tex || !dst_tex ||
        d->src_w == 0u || d->src_h == 0u || d->dst_w == 0u || d->dst_h == 0u ||
        d->bytes_per_row == 0u || d->byte_size == 0u) {
        return BS_CORE_ERR_INVALID;
    }
    if (d->src_mip >= (uint32_t)src_tex.mipmapLevelCount ||
        d->dst_mip >= (uint32_t)dst_tex.mipmapLevelCount) {
        return BS_CORE_ERR_INVALID;
    }
    uint32_t src_slices = core_resource_tex_slice_count(src_tex, d->src_mip);
    uint32_t dst_slices = core_resource_tex_slice_count(dst_tex, d->dst_mip);
    if (d->src_slice >= src_slices || d->dst_slice >= dst_slices) {
        bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "tex_bounce_oob_slice", __func__, d->src_slot, d->dst_slot,
                         BS_NIB_FMT_U16_PAIR, "src_dst_slice",
                         ((d->src_slice & 0xFFFFu) << 16) | (d->dst_slice & 0xFFFFu));
        return BS_CORE_ERR_INVALID;
    }
    uint32_t smw = cmd_tex_mip_dim(src_tex.width, d->src_mip);
    uint32_t smh = cmd_tex_mip_dim(src_tex.height, d->src_mip);
    uint32_t dmw = cmd_tex_mip_dim(dst_tex.width, d->dst_mip);
    uint32_t dmh = cmd_tex_mip_dim(dst_tex.height, d->dst_mip);
    uint64_t sx_e = 0ull, sy_e = 0ull, dx_e = 0ull, dy_e = 0ull;
    if (__builtin_add_overflow((uint64_t)d->src_x, (uint64_t)d->src_w, &sx_e) || sx_e > (uint64_t)smw ||
        __builtin_add_overflow((uint64_t)d->src_y, (uint64_t)d->src_h, &sy_e) || sy_e > (uint64_t)smh ||
        __builtin_add_overflow((uint64_t)d->dst_x, (uint64_t)d->dst_w, &dx_e) || dx_e > (uint64_t)dmw ||
        __builtin_add_overflow((uint64_t)d->dst_y, (uint64_t)d->dst_h, &dy_e) || dy_e > (uint64_t)dmh) {
        return BS_CORE_ERR_INVALID;
    }
    uint32_t src_rows = cmd_tex_block_rows(src_tex.pixelFormat, d->src_h);
    uint32_t dst_rows = cmd_tex_block_rows(dst_tex.pixelFormat, d->dst_h);
    uint64_t src_span = 0ull, dst_span = 0ull;
    if (__builtin_mul_overflow((uint64_t)d->bytes_per_row, (uint64_t)src_rows, &src_span) ||
        __builtin_mul_overflow((uint64_t)d->bytes_per_row, (uint64_t)dst_rows, &dst_span) ||
        src_span > (uint64_t)d->byte_size || dst_span > (uint64_t)d->byte_size) {
        return BS_CORE_ERR_INVALID;
    }
    return BS_CORE_OK;
}

static int cmd_tex_bounce_run(bs_core_cmd_enc_t *e, id<MTLTexture> src_tex, id<MTLTexture> dst_tex,
                              bs_tex_id src_id, bs_tex_id dst_id, const bs_core_tex_bounce_t *d,
                              id<MTLBuffer> stg_buf, uint32_t stg_off) {
    uint32_t stg_end = (stg_off <= UINT32_MAX - d->byte_size) ? (stg_off + d->byte_size) : UINT32_MAX;
    uint32_t sslot   = d->src_slot ? d->src_slot : CORE_CMD_ID_SLOT(src_id.raw);
    uint32_t dslot   = d->dst_slot ? d->dst_slot : CORE_CMD_ID_SLOT(dst_id.raw);

    uint32_t ds_aspect = 0u;
    (void)cmd_blit_ds_pair_aspect(src_tex.pixelFormat, dst_tex.pixelFormat, NULL, &ds_aspect);

    bs_core_blit_copy_t t2b;
    (void)bs_mem_zero(NULL, &t2b, sizeof(t2b));
    t2b.copy_kind     = 1u;
    t2b.src_slot      = sslot; t2b.src_gen = d->src_gen;
    t2b.dst_slot      = 0xFFFFFFFFu; t2b.dst_offset = stg_off;
    t2b.width         = d->src_w; t2b.height = d->src_h; t2b.bytes_per_row = d->bytes_per_row;
    t2b.byte_size     = ds_aspect;

    core_cmd_blit_plan_t pl1;
    (void)bs_mem_zero(NULL, &pl1, sizeof(pl1));
    pl1.src_tex   = [src_tex retain]; pl1.dst_buf = [stg_buf retain];
    pl1.mip       = d->src_mip;       pl1.slice   = d->src_slice;
    pl1.sx        = d->src_x;         pl1.sy      = d->src_y;
    pl1.src_key   = 0x80000000u | sslot; pl1.src_start = 0u;      pl1.src_end = UINT32_MAX;
    pl1.dst_key   = 0x7FFFFFFFu;         pl1.dst_start = stg_off; pl1.dst_end = stg_end;
    int ok1 = cmd_blit_execute(e, &t2b, &pl1);
    cmd_blit_plan_release(&pl1);
    if (!ok1) {
        bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "tex_bounce_t2b_fail", __func__, sslot, dslot,
                         BS_NIB_FMT_U32, "bytes", d->byte_size);
        return BS_CORE_ERR_DEVICE;
    }

    bs_core_blit_copy_t b2t;
    (void)bs_mem_zero(NULL, &b2t, sizeof(b2t));
    b2t.copy_kind     = 2u;
    b2t.src_slot      = 0xFFFFFFFFu; b2t.src_offset = stg_off;
    b2t.dst_slot      = dslot;       b2t.dst_gen    = d->dst_gen;
    b2t.width         = d->dst_w;    b2t.height     = d->dst_h; b2t.bytes_per_row = d->bytes_per_row;
    b2t.byte_size     = ds_aspect;

    core_cmd_blit_plan_t pl2;
    (void)bs_mem_zero(NULL, &pl2, sizeof(pl2));
    pl2.src_buf    = [stg_buf retain]; pl2.dst_tex = [dst_tex retain]; pl2.dst_tex_id = dst_id;
    pl2.b2t_src_off = stg_off;
    pl2.mip        = d->dst_mip;       pl2.slice   = d->dst_slice;
    pl2.dx         = d->dst_x;         pl2.dy      = d->dst_y;
    pl2.src_key    = 0x7FFFFFFFu;         pl2.src_start = stg_off; pl2.src_end = stg_end;
    pl2.dst_key    = 0x80000000u | dslot; pl2.dst_start = 0u;      pl2.dst_end = UINT32_MAX;
    int ok2 = cmd_blit_execute(e, &b2t, &pl2);
    cmd_blit_plan_release(&pl2);
    if (!ok2) {
        bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "tex_bounce_b2t_fail", __func__, sslot, dslot,
                         BS_NIB_FMT_U32, "bytes", d->byte_size);
        return BS_CORE_ERR_DEVICE;
    }
    return BS_CORE_OK;
}

int core_cmd_enc_copy_tex_bounce(bs_core_cmd_enc_t *e, bs_tex_id src_id, bs_tex_id dst_id,
                                 const bs_core_tex_bounce_t *d) {
    if (!e || !e->cmd || !d || !BS_TEX_ID_IS_VALID(src_id) || !BS_TEX_ID_IS_VALID(dst_id)) {
        return BS_CORE_ERR_INVALID;
    }
    id<MTLTexture> src_tex = core_resource_copy_tex(e->cmd->res, src_id);
    id<MTLTexture> dst_tex = core_resource_copy_tex(e->cmd->res, dst_id);
    int vrc = cmd_tex_bounce_validate(e, src_tex, dst_tex, d);
    if (vrc != BS_CORE_OK) {
        [src_tex release];
        [dst_tex release];
        return vrc;
    }
    core_cmd_enc_ensure_cmdbuf(e);
    if (!e->cmdbuf_open) {
        [src_tex release];
        [dst_tex release];
        return BS_CORE_ERR_DEVICE;
    }
    core_res_staging_slice_t stg;
    (void)bs_mem_zero(NULL, &stg, sizeof(stg));
    if (!core_resource_mem_lane_alloc(e->mem_lane, e->cur_slot, d->byte_size, 256u, &stg)) {
        bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "tex_bounce_stage_alloc_fail", __func__, d->src_slot, d->dst_slot,
                         BS_NIB_FMT_U32, "bytes", d->byte_size);
        [src_tex release];
        [dst_tex release];
        return BS_CORE_ERR_INVALID;
    }
    uint64_t stg_bound = 0ull;
    if (!stg.buf || __builtin_add_overflow((uint64_t)stg.offset, (uint64_t)d->byte_size, &stg_bound) ||
        stg_bound > (uint64_t)stg.buf.length) {
        bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "tex_bounce_stage_oob", __func__, d->src_slot, d->dst_slot,
                         BS_NIB_FMT_U32, "bytes", d->byte_size);
        [src_tex release];
        [dst_tex release];
        return BS_CORE_ERR_INVALID;
    }
    int rc = cmd_tex_bounce_run(e, src_tex, dst_tex, src_id, dst_id, d, stg.buf, stg.offset);
    [src_tex release];
    [dst_tex release];
    return rc;
}

int core_cmd_enc_gen_mipmaps(bs_core_cmd_enc_t *e, bs_tex_id tex_id) {
    if (!e || !e->cmd || !e->cmd->res || !BS_TEX_ID_IS_VALID(tex_id)) return BS_CORE_ERR_INVALID;
    id<MTLTexture> tex = core_resource_copy_tex(e->cmd->res, tex_id);
    if (!tex) return BS_CORE_ERR_INVALID;
    if (tex.storageMode == MTLStorageModeMemoryless || tex.mipmapLevelCount <= 1u ||
        tex.sampleCount > 1u || tex.framebufferOnly) {
        [tex release];
        return BS_CORE_ERR_INVALID;
    }
    core_cmd_enc_ensure_cmdbuf(e);
    uint32_t dslot = CORE_CMD_ID_SLOT(tex_id.raw);
    if (!core_cmd_enc_ensure_unified_compute(e, MTLStageBlit, BS_CORE_PROF_KIND_BLIT,
                                             dslot, dslot, 9u,
                                             (uint32_t)tex.width, (uint32_t)tex.height, 0)) {
        [tex release];
        return BS_CORE_ERR_INVALID;
    }
    uint32_t key = 0x80000000u | dslot;
    core_cmd_enc_note_blit_hazard(e, key, 0u, UINT32_MAX, key, 0u, UINT32_MAX);
    int32_t ts_di = bs_core_profiler_begin_disp(e->profiler, e->compute_enc,
                                                BS_CORE_TS_PSO_BLIT, 9u);
    [e->compute_enc generateMipmapsForTexture:tex];
    bs_core_profiler_end_disp(e->profiler, e->compute_enc, ts_di);
    core_resource_tex_mark_written(e->cmd->res, tex_id);
    e->receipts.blits++;
    core_cmd_enc_note_compute_work(e, MTLStageBlit);
    core_cmd_enc_trace_blit(e);
    [tex release];
    return BS_CORE_OK;
}

/* ============================================================================
 * Hardware Ray Tracing AS, ML Network Dispatch & Synchronous CPU Readback
 * ============================================================================ */

static void cmd_rt_note_as_hazard(bs_core_cmd_enc_t *e, bs_as_id src_as, bs_as_id dst_as,
                                  bs_buf_id scr_buf, int is_tlas) {
    if (!e || !e->compute_enc) return;
    if (e->as_op_cnt > 0u) {
        int hazard = (e->as_op_cnt >= CORE_CMD_AS_OP_CAP) || (is_tlas && e->as_has_blas != 0u);
        for (uint32_t i = 0u; !hazard && i < e->as_op_cnt; i++) {
            const core_cmd_as_op_t *op = &e->as_ops[i];
            if ((dst_as.raw != 0ull && (op->dst_as_raw == dst_as.raw || op->src_as_raw == dst_as.raw)) ||
                (src_as.raw != 0ull && op->dst_as_raw == src_as.raw) ||
                (scr_buf.raw != 0ull && op->scr_buf_raw == scr_buf.raw)) {
                hazard = 1;
            }
        }
        if (hazard) {
            [e->compute_enc barrierAfterEncoderStages:MTLStageAccelerationStructure
                                  beforeEncoderStages:MTLStageAccelerationStructure
                                    visibilityOptions:MTL4VisibilityOptionDevice];
            e->enc_barriers_intra++;
            e->enc_dirty_for_as &= ~(uint32_t)MTLStageAccelerationStructure;
            e->as_op_cnt         = 0u;
            e->as_has_blas       = 0u;
        }
    }
    if (dst_as.raw != 0ull || src_as.raw != 0ull || scr_buf.raw != 0ull) {
        core_cmd_as_op_t *op = &e->as_ops[e->as_op_cnt++];
        op->src_as_raw       = src_as.raw;
        op->dst_as_raw       = dst_as.raw;
        op->scr_buf_raw      = scr_buf.raw;
        op->is_tlas          = (uint8_t)(is_tlas ? 1u : 0u);
        if (dst_as.raw != 0ull && !is_tlas) e->as_has_blas = 1u;
    }
}

static int cmd_rt_encode_build(bs_core_cmd_enc_t *e, bs_as_id dst_as,
                               MTL4AccelerationStructureDescriptor *ad,
                               bs_buf_id scratch_buf, uint64_t scratch_offset, int is_tlas) {
    if (!ad) return BS_CORE_ERR_INVALID;
    bs_core_res_meta_t sm;
    if (!bs_core_memory_get_contract_v1()->get_buf_meta(e->cmd->res, scratch_buf, &sm) ||
        sm.gpu_id == 0ull || scratch_offset >= sm.byte_len) {
        return BS_CORE_ERR_INVALID;
    }
    id<MTLAccelerationStructure> as = core_resource_copy_as(e->cmd->res, dst_as);
    if (!as) return BS_CORE_ERR_INVALID;
    id<MTL4ComputeCommandEncoder> ce = core_cmd_enc_ensure_compute_for_rt(e);
    if (!ce) {
        [as release];
        return BS_CORE_ERR_DEVICE;
    }
    cmd_rt_note_as_hazard(e, (bs_as_id){ 0ull }, dst_as, scratch_buf, is_tlas);
    MTL4BufferRange sr = MTL4BufferRangeMake(sm.gpu_id + scratch_offset, sm.byte_len - scratch_offset);
    int32_t ts_di = bs_core_profiler_begin_disp(e->profiler, ce,
                                                is_tlas ? BS_CORE_TS_PSO_RT_TLAS : BS_CORE_TS_PSO_RT_BLAS, 0u);
    [ce buildAccelerationStructure:as descriptor:ad scratchBuffer:sr];
    bs_core_profiler_end_disp(e->profiler, ce, ts_di);
    e->receipts.rt_builds++;
    core_cmd_enc_note_compute_work(e, MTLStageAccelerationStructure);
    [as release];
    return BS_CORE_OK;
}

static int cmd_rt_has_prim_data(const bs_core_rt_build_ids_t *desc) {
    if (!desc || desc->is_tlas) return 0;
    uint32_t max_g = desc->geoms_ptr ? BS_CORE_RT_MAX_EXT_GEOMS : BS_CORE_RT_MAX_GEOMS;
    uint32_t gc    = (desc->geom_count <= max_g) ? desc->geom_count : max_g;
    const bs_core_rt_geom_ids_t *ga = desc->geoms_ptr ? desc->geoms_ptr : desc->geoms;
    for (uint32_t i = 0u; i < gc; i++) {
        if (ga[i].prim_data_elem_size > 0u) return 1;
    }
    return 0;
}

static int cmd_rt_encode_refit(bs_core_cmd_enc_t *e, bs_as_id src_as, bs_as_id dst_as,
                               MTL4AccelerationStructureDescriptor *ad,
                               bs_buf_id scratch_buf, uint64_t scratch_offset,
                               int refit_prim_data, int is_tlas) {
    if (!ad) return BS_CORE_ERR_INVALID;
    bs_core_res_meta_t sm;
    if (!bs_core_memory_get_contract_v1()->get_buf_meta(e->cmd->res, scratch_buf, &sm) ||
        sm.gpu_id == 0ull || scratch_offset >= sm.byte_len) {
        return BS_CORE_ERR_INVALID;
    }
    id<MTLAccelerationStructure> src = core_resource_copy_as(e->cmd->res, src_as);
    id<MTLAccelerationStructure> dst = BS_AS_ID_IS_VALID(dst_as)
                                           ? core_resource_copy_as(e->cmd->res, dst_as) : nil;
    if (!src || (BS_AS_ID_IS_VALID(dst_as) && !dst)) {
        [src release];
        [dst release];
        return BS_CORE_ERR_INVALID;
    }
    id<MTL4ComputeCommandEncoder> ce = core_cmd_enc_ensure_compute_for_rt(e);
    if (!ce) {
        [src release];
        [dst release];
        return BS_CORE_ERR_DEVICE;
    }
    bs_as_id eff_dst = BS_AS_ID_IS_VALID(dst_as) ? dst_as : src_as;
    cmd_rt_note_as_hazard(e, src_as, eff_dst, scratch_buf, is_tlas);
    MTL4BufferRange sr = MTL4BufferRangeMake(sm.gpu_id + scratch_offset, sm.byte_len - scratch_offset);
    int32_t ts_di = bs_core_profiler_begin_disp(e->profiler, ce, BS_CORE_TS_PSO_RT_REFIT, 0u);
    if (refit_prim_data) {
        [ce refitAccelerationStructure:src descriptor:ad destination:dst scratchBuffer:sr
                               options:(MTLAccelerationStructureRefitOptionVertexData |
                                        MTLAccelerationStructureRefitOptionPerPrimitiveData)];
    } else {
        [ce refitAccelerationStructure:src descriptor:ad destination:dst scratchBuffer:sr];
    }
    bs_core_profiler_end_disp(e->profiler, ce, ts_di);
    e->receipts.rt_builds++;
    core_cmd_enc_note_compute_work(e, MTLStageAccelerationStructure);
    [src release];
    [dst release];
    return BS_CORE_OK;
}

int core_cmd_enc_rt_build_as_ids(bs_core_cmd_enc_t *e, bs_as_id dst_as,
                                 const bs_core_rt_build_ids_t *desc,
                                 bs_buf_id scratch_buf, uint64_t scratch_offset) {
    if (!e || !e->cmd || !desc || !BS_AS_ID_IS_VALID(dst_as) || !BS_BUF_ID_IS_VALID(scratch_buf)) {
        return BS_CORE_ERR_INVALID;
    }
    int rc = BS_CORE_OK;
    @autoreleasepool {
        MTL4AccelerationStructureDescriptor *ad =
            core_resource_rt_new_mtl4_desc_ids(e->cmd->res, desc, 0);
        rc = cmd_rt_encode_build(e, dst_as, ad, scratch_buf, scratch_offset, desc->is_tlas ? 1 : 0);
        [ad release];
    }
    return rc;
}

int core_cmd_enc_rt_refit_as_ids(bs_core_cmd_enc_t *e, bs_as_id src_as, bs_as_id dst_as,
                                 const bs_core_rt_build_ids_t *desc,
                                 bs_buf_id scratch_buf, uint64_t scratch_offset) {
    if (!e || !e->cmd || !desc || !BS_AS_ID_IS_VALID(src_as) || !BS_BUF_ID_IS_VALID(scratch_buf)) {
        return BS_CORE_ERR_INVALID;
    }
    int rc = BS_CORE_OK;
    @autoreleasepool {
        MTL4AccelerationStructureDescriptor *ad =
            core_resource_rt_new_mtl4_desc_ids(e->cmd->res, desc, 0);
        rc = cmd_rt_encode_refit(e, src_as, dst_as, ad, scratch_buf, scratch_offset,
                                 cmd_rt_has_prim_data(desc), desc->is_tlas ? 1 : 0);
        [ad release];
    }
    return rc;
}

int core_cmd_enc_rt_build_as(bs_core_cmd_enc_t *e, bs_as_id dst_as,
                             const bs_core_rt_build_desc_t *desc,
                             bs_buf_id scratch_buf, uint64_t scratch_offset,
                             core_resource_buf_lookup_cb_t buf_cb, void *cb_ctx) {
    if (!e || !e->cmd || !desc || !BS_AS_ID_IS_VALID(dst_as) || !BS_BUF_ID_IS_VALID(scratch_buf)) {
        return BS_CORE_ERR_INVALID;
    }
    int rc = BS_CORE_OK;
    @autoreleasepool {
        MTL4AccelerationStructureDescriptor *ad =
            core_resource_rt_new_mtl4_desc(e->cmd->res, desc, 0, buf_cb, cb_ctx);
        rc = cmd_rt_encode_build(e, dst_as, ad, scratch_buf, scratch_offset, desc->is_tlas ? 1 : 0);
        [ad release];
    }
    return rc;
}

int core_cmd_enc_rt_refit_as(bs_core_cmd_enc_t *e, bs_as_id src_as, bs_as_id dst_as,
                             const bs_core_rt_build_desc_t *desc,
                             bs_buf_id scratch_buf, uint64_t scratch_offset,
                             core_resource_buf_lookup_cb_t buf_cb, void *cb_ctx) {
    if (!e || !e->cmd || !desc || !BS_AS_ID_IS_VALID(src_as) || !BS_BUF_ID_IS_VALID(scratch_buf)) {
        return BS_CORE_ERR_INVALID;
    }
    int rc = BS_CORE_OK;
    @autoreleasepool {
        MTL4AccelerationStructureDescriptor *ad =
            core_resource_rt_new_mtl4_desc(e->cmd->res, desc, 0, buf_cb, cb_ctx);
        rc = cmd_rt_encode_refit(e, src_as, dst_as, ad, scratch_buf, scratch_offset, 0,
                                 desc->is_tlas ? 1 : 0);
        [ad release];
    }
    return rc;
}

int core_cmd_enc_rt_copy_as(bs_core_cmd_enc_t *e, bs_as_id src_as, bs_as_id dst_as) {
    if (!e || !e->cmd || !BS_AS_ID_IS_VALID(src_as) || !BS_AS_ID_IS_VALID(dst_as)) {
        return BS_CORE_ERR_INVALID;
    }
    id<MTLAccelerationStructure> src = core_resource_copy_as(e->cmd->res, src_as);
    id<MTLAccelerationStructure> dst = core_resource_copy_as(e->cmd->res, dst_as);
    if (!src || !dst) {
        [src release];
        [dst release];
        return BS_CORE_ERR_INVALID;
    }
    id<MTL4ComputeCommandEncoder> ce = core_cmd_enc_ensure_compute_for_rt(e);
    if (!ce) {
        [src release];
        [dst release];
        return BS_CORE_ERR_DEVICE;
    }
    cmd_rt_note_as_hazard(e, src_as, dst_as, (bs_buf_id){ 0ull }, 0);
    int32_t ts_di = bs_core_profiler_begin_disp(e->profiler, ce, BS_CORE_TS_PSO_RT_COPY, 0u);
    [ce copyAccelerationStructure:src toAccelerationStructure:dst];
    bs_core_profiler_end_disp(e->profiler, ce, ts_di);
    e->receipts.rt_builds++;
    core_cmd_enc_note_compute_work(e, MTLStageAccelerationStructure);
    [src release];
    [dst release];
    return BS_CORE_OK;
}

int core_cmd_enc_rt_write_compacted_size(bs_core_cmd_enc_t *e, bs_as_id as_id, bs_buf_id dst_buf,
                                         uint64_t byte_offset) {
    if (!e || !e->cmd || !BS_AS_ID_IS_VALID(as_id) || !BS_BUF_ID_IS_VALID(dst_buf)) {
        return BS_CORE_ERR_INVALID;
    }
    bs_core_res_meta_t dm;
    uint64_t dst_end = 0ull;
    if (!bs_core_memory_get_contract_v1()->get_buf_meta(e->cmd->res, dst_buf, &dm) ||
        dm.gpu_id == 0ull || __builtin_add_overflow(byte_offset, 8ull, &dst_end) ||
        dst_end > dm.byte_len) {
        return BS_CORE_ERR_INVALID;
    }
    id<MTLAccelerationStructure> as = core_resource_copy_as(e->cmd->res, as_id);
    if (!as) return BS_CORE_ERR_INVALID;
    id<MTL4ComputeCommandEncoder> ce = core_cmd_enc_ensure_compute_for_rt(e);
    if (!ce) {
        [as release];
        return BS_CORE_ERR_DEVICE;
    }
    cmd_rt_note_as_hazard(e, as_id, (bs_as_id){ 0ull }, dst_buf, 0);
    [ce writeCompactedAccelerationStructureSize:as
                                       toBuffer:MTL4BufferRangeMake(dm.gpu_id + byte_offset, 8ull)];
    core_resource_buf_mark_written(e->cmd->res, dst_buf);
    e->receipts.rt_builds++;
    core_cmd_enc_note_compute_work(e, MTLStageAccelerationStructure);
    [as release];
    return BS_CORE_OK;
}

int core_cmd_enc_rt_compact_as(bs_core_cmd_enc_t *e, bs_as_id src_as, bs_as_id dst_as) {
    if (!e || !e->cmd || !BS_AS_ID_IS_VALID(src_as) || !BS_AS_ID_IS_VALID(dst_as)) {
        return BS_CORE_ERR_INVALID;
    }
    id<MTLAccelerationStructure> src = core_resource_copy_as(e->cmd->res, src_as);
    id<MTLAccelerationStructure> dst = core_resource_copy_as(e->cmd->res, dst_as);
    if (!src || !dst) {
        [src release];
        [dst release];
        return BS_CORE_ERR_INVALID;
    }
    id<MTL4ComputeCommandEncoder> ce = core_cmd_enc_ensure_compute_for_rt(e);
    if (!ce) {
        [src release];
        [dst release];
        return BS_CORE_ERR_DEVICE;
    }
    cmd_rt_note_as_hazard(e, src_as, dst_as, (bs_buf_id){ 0ull }, 0);
    int32_t ts_di = bs_core_profiler_begin_disp(e->profiler, ce, BS_CORE_TS_PSO_RT_COPY, 1u);
    [ce copyAndCompactAccelerationStructure:src toAccelerationStructure:dst];
    bs_core_profiler_end_disp(e->profiler, ce, ts_di);
    e->receipts.rt_builds++;
    core_cmd_enc_note_compute_work(e, MTLStageAccelerationStructure);
    [src release];
    [dst release];
    return BS_CORE_OK;
}

static void cmd_ml_release_tensors(id<MTLTensor> *tensors, uint32_t count) {
    for (uint32_t i = 0u; i < count; i++) {
        [tensors[i] release];
        tensors[i] = nil;
    }
}

static int cmd_ml_encode_network(bs_core_cmd_enc_t *e, id<MTL4CommandBuffer> cb,
                                 id<MTL4MachineLearningPipelineState> pso, id<MTLHeap> heap,
                                 const bs_core_cmd_ml_dispatch_t *desc) {
    bs_core_cmd_t *cmd = e->cmd;
    uint32_t pso_tag = desc->diag_pso_slot ? desc->diag_pso_slot
                                           : CORE_CMD_ID_SLOT(desc->ml_pso_id.raw);
    uint32_t s = e->cur_slot;
    uint32_t max_ml_bufs = e->max_arg_buf_binds ? e->max_arg_buf_binds : 31u;
    id<MTLTensor> tensors[16];
    (void)bs_mem_zero(NULL, tensors, sizeof(tensors));
    for (uint32_t i = 0u; i < desc->binding_count; i++) {
        bs_tensor_id tid = desc->tensor_ids[i];
        id<MTLTensor> t = BS_TENSOR_ID_IS_VALID(tid)
                              ? core_resource_copy_tensor(cmd->res, tid) : nil;
        if (!t || desc->buf_indices[i] >= max_ml_bufs) {
            bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                             "ml_invalid_tensor_binding", __func__, i, desc->buf_indices[i],
                             BS_NIB_FMT_U32, "has_tensor", t ? 1u : 0u);
            [t release];
            cmd_ml_release_tensors(tensors, i);
            return BS_CORE_ERR_INVALID;
        }
        tensors[i] = t;
    }
    if (__builtin_expect(e->ml_arg_tables[s] == nil, 0)) {
        MTL4ArgumentTableDescriptor *atd = [[MTL4ArgumentTableDescriptor alloc] init];
        atd.maxBufferBindCount           = max_ml_bufs;
        atd.initializeBindings           = YES;
        NSError *err                     = nil;
        e->ml_arg_tables[s] = [cmd->device newArgumentTableWithDescriptor:atd error:&err];
        [atd release];
        if (!e->ml_arg_tables[s]) {
            bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                             "ml_argtable_alloc_fail", __func__, pso_tag, 0u,
                             BS_NIB_FMT_I32, "err_code", (uint32_t)(err ? err.code : 0));
            cmd_ml_release_tensors(tensors, desc->binding_count);
            return BS_CORE_ERR_DEVICE;
        }
    }
    if (e->profiler) {
        bs_core_profiler_begin_pass(e->profiler, cb, BS_CORE_PROF_KIND_ML,
                                    pso_tag, 0u, 0u, 0u, 0u, 0u, 0u);
    }
    core_cmd_enc_note_non_render(e);
    id<MTL4MachineLearningCommandEncoder> ml_enc = [cb machineLearningCommandEncoder];
    if (!ml_enc) {
        bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "ml_encoder_nil", __func__, pso_tag, 0u,
                         BS_NIB_FMT_U32, "pso", pso_tag);
        if (e->profiler) bs_core_profiler_end_pass(e->profiler, cb, 0u);
        cmd_ml_release_tensors(tensors, desc->binding_count);
        return BS_CORE_ERR_DEVICE;
    }
    uint32_t ps_raw = core_cmd_enc_pending_load(e);
    MTLStages after = (MTLStages)(ps_raw & ~0x80000000u);
    if (after != 0) {
        [ml_enc barrierAfterQueueStages:after
                           beforeStages:MTLStageMachineLearning
                      visibilityOptions:MTL4VisibilityOptionDevice];
        e->enc_barriers_comp++;
    }
    core_cmd_enc_pending_and_not(e, ps_raw);
    e->pending_before_stages     = 0u;
    e->render_consumed_comp_blit = 0u;
    e->cross_frame_frag_swapped  = 0u;

    id<MTL4ArgumentTable> at = e->ml_arg_tables[s];
    for (uint32_t i = 0u; i < desc->binding_count; i++) {
        [at setResource:tensors[i].gpuResourceID atBufferIndex:desc->buf_indices[i]];
    }
    cmd_ml_release_tensors(tensors, desc->binding_count);
    [ml_enc setPipelineState:pso];
    [ml_enc setArgumentTable:at];
    [ml_enc dispatchNetworkWithIntermediatesHeap:heap];
    [ml_enc endEncoding];
    if (e->profiler) bs_core_profiler_end_pass(e->profiler, cb, 1u);
    return BS_CORE_OK;
}

int core_cmd_enc_dispatch_ml(bs_core_cmd_enc_t *e, const bs_core_cmd_ml_dispatch_t *desc) {
    if (!e || !e->cmd || !desc || desc->binding_count > 16u ||
        !BS_ML_PSO_ID_IS_VALID(desc->ml_pso_id)) {
        return BS_CORE_ERR_INVALID;
    }
    bs_core_cmd_t *cmd = e->cmd;
    id<MTL4MachineLearningPipelineState> pso = core_shader_copy_ml_pso(cmd->shader, desc->ml_pso_id);
    if (!pso) return BS_CORE_ERR_INVALID;
    id<MTLHeap> heap = BS_HEAP_ID_IS_VALID(desc->intermediates_heap)
                           ? core_resource_copy_heap(cmd->res, desc->intermediates_heap) : nil;
    if (pso.intermediatesHeapSize > 0u &&
        (!heap || (NSUInteger)heap.size < pso.intermediatesHeapSize)) {
        [heap release];
        [pso release];
        return BS_CORE_ERR_INVALID;
    }
    core_cmd_enc_ensure_cmdbuf(e);
    if (!e->cmdbuf_open) {
        [heap release];
        [pso release];
        return BS_CORE_ERR_DEVICE;
    }
    core_cmd_enc_close_encoders(e);
    id<MTL4CommandBuffer> cb = e->cmd_bufs[e->cur_slot];
    if (!cb) {
        [heap release];
        [pso release];
        return BS_CORE_ERR_DEVICE;
    }
    int rc = BS_CORE_OK;
    @autoreleasepool {
        rc = cmd_ml_encode_network(e, cb, pso, heap, desc);
    }
    [heap release];
    [pso release];
    if (rc == BS_CORE_OK) {
        core_cmd_enc_finish_external_pass(e, MTLStageMachineLearning, 1);
    }
    return rc;
}

int core_cmd_readback_texture(bs_core_cmd_t *cmd, bs_tex_id tex_id, uint8_t is_drawable,
                              uint32_t diag_slot, uint32_t diag_gen,
                              uint32_t width, uint32_t height, uint32_t bytes_per_row,
                              void *dst_cpu, uint32_t byte_size) {
    if (!cmd || !dst_cpu || width == 0u || height == 0u || byte_size == 0u) {
        return BS_CORE_ERR_INVALID;
    }
    id<MTLTexture> src_tex = nil;
    if (is_drawable && cmd->dops.copy_cur_tex) {
        src_tex = cmd->dops.copy_cur_tex(cmd->dops.ctx);
    } else if (BS_TEX_ID_IS_VALID(tex_id)) {
        src_tex = core_resource_copy_tex(cmd->res, tex_id);
    }
    if (!src_tex) return BS_CORE_ERR_INVALID;
    if (src_tex.storageMode == MTLStorageModeMemoryless) {
        uint32_t dslot = diag_slot ? diag_slot : CORE_CMD_ID_SLOT(tex_id.raw);
        uint32_t dgen  = diag_gen  ? diag_gen  : CORE_CMD_ID_GEN(tex_id.raw);
        core_cmd_diag_report(cmd->nibbler, NULL, BS_CORE_CONTRACT_STORAGE_MISUSE,
                             dslot, dgen, (0u << 24) | (dslot & 0xFFFFFFu), __func__);
        [src_tex release];
        return BS_CORE_ERR_INVALID;
    }
    uint32_t w       = (width  < (uint32_t)src_tex.width)  ? width  : (uint32_t)src_tex.width;
    uint32_t h       = (height < (uint32_t)src_tex.height) ? height : (uint32_t)src_tex.height;
    uint64_t def_bpr = 0ull;
    if (bytes_per_row == 0u &&
        (__builtin_mul_overflow((uint64_t)w, 4ull, &def_bpr) || def_bpr > (uint64_t)UINT32_MAX)) {
        [src_tex release];
        return BS_CORE_ERR_INVALID;
    }
    uint32_t bpr    = bytes_per_row ? bytes_per_row : (uint32_t)def_bpr;
    uint32_t b_rows = cmd_tex_block_rows(src_tex.pixelFormat, h);
    uint64_t need   = 0ull;
    if (bpr == 0u || __builtin_mul_overflow((uint64_t)bpr, (uint64_t)b_rows, &need) ||
        need > (uint64_t)byte_size) {
        [src_tex release];
        return BS_CORE_ERR_INVALID;
    }
    int rc = core_cmd_enc_readback_cpu_tex(cmd, src_tex, w, h, bpr, dst_cpu, byte_size);
    [src_tex release];
    return rc;
}

int core_cmd_readback_buffer(bs_core_cmd_t *cmd, bs_buf_id buf_id, uint64_t src_offset,
                             void *dst_cpu, uint32_t byte_size) {
    if (!cmd || !dst_cpu || byte_size == 0u || !BS_BUF_ID_IS_VALID(buf_id)) {
        return BS_CORE_ERR_INVALID;
    }
    id<MTLBuffer> src_buf = core_resource_copy_buf(cmd->res, buf_id);
    if (!src_buf) return BS_CORE_ERR_INVALID;
    uint64_t end = 0ull;
    if (__builtin_add_overflow(src_offset, (uint64_t)byte_size, &end) ||
        end > (uint64_t)src_buf.length) {
        [src_buf release];
        return BS_CORE_ERR_INVALID;
    }
    int rc = core_cmd_enc_readback_cpu_buf(cmd, src_buf, CORE_CMD_ID_SLOT(buf_id.raw),
                                           src_offset, dst_cpu, byte_size);
    [src_buf release];
    return rc;
}

/* ============================================================================
 * Present Blit / Opaque Alpha-Fix Compute Passes (Called by core_display)
 * ============================================================================ */

static id<MTL4ComputeCommandEncoder> NS_RETURNS_NOT_RETAINED cmd_comp_open_present_enc(
    bs_core_cmd_enc_t *e, NSUInteger w, NSUInteger h, MTLStages before_stage,
    const char *nil_err_tag, uint32_t *out_ps_raw) {
    core_cmd_enc_ensure_cmdbuf(e);
    core_cmd_enc_close_encoders(e);
    core_cmd_enc_note_non_render(e);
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
    MTL4VisibilityOptions vis = MTL4VisibilityOptionDevice | (MTL4VisibilityOptions)e->pending_vis_opts;
    [ce barrierAfterQueueStages:p_after beforeStages:before_stage visibilityOptions:vis];
    *out_ps_raw = ps_raw;
    return ce;
}

static void cmd_comp_close_present_enc(bs_core_cmd_enc_t *e, id<MTL4ComputeCommandEncoder> ce,
                                       uint32_t ps_raw, MTLStages done_stage) {
    [ce endEncoding];
    if (e->profiler) bs_core_profiler_end_pass(e->profiler, e->cmd_bufs[e->cur_slot], 1u);
    e->receipts.blits++;
    if (ps_raw) core_cmd_enc_pending_and_not(e, ps_raw);
    core_cmd_enc_pending_or(e, (uint32_t)done_stage);
    e->pending_before_stages = 0u; e->pending_vis_opts = 0u;
    e->render_consumed_comp_blit = 0u;
    e->cross_frame_frag_swapped  = 0u;
}

void core_cmd_enc_blit_present_tex(bs_core_cmd_enc_t *e, id<MTLTexture> src, id<MTLTexture> dst,
                                   NSUInteger w, NSUInteger h) {
    if (!e || !src || !dst || w == 0u || h == 0u) return;
    @autoreleasepool {
        uint32_t ps_raw = 0u;
        id<MTL4ComputeCommandEncoder> ce = cmd_comp_open_present_enc(
            e, w, h, MTLStageBlit, "present_blit_nil_compute_enc", &ps_raw);
        if (!ce) return;
        [ce copyFromTexture:src sourceSlice:0 sourceLevel:0
               sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, 1)
                  toTexture:dst destinationSlice:0 destinationLevel:0
          destinationOrigin:MTLOriginMake(0, 0, 0)];
        cmd_comp_close_present_enc(e, ce, ps_raw, MTLStageBlit);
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
        id<MTL4ComputeCommandEncoder> ce = cmd_comp_open_present_enc(
            e, w, h, MTLStageDispatch, "present_opaque_nil_compute_enc", &ps_raw);
        if (!ce) return;
        [arg_table setTexture:src.gpuResourceID atIndex:0];
        [arg_table setTexture:dst.gpuResourceID atIndex:1];
        [ce setComputePipelineState:pso];
        [ce setArgumentTable:arg_table];
        [ce dispatchThreadgroups:MTLSizeMake((w + 15u) / 16u, (h + 15u) / 16u, 1u)
           threadsPerThreadgroup:MTLSizeMake(16u, 16u, 1u)];
        cmd_comp_close_present_enc(e, ce, ps_raw, MTLStageDispatch);
    }
}
