/*
 * Blacksmith/core/src/bs_core_command_draw.m
 * Core Lane 4 (core_command), Layer 4.3a: plain Objective-C (-std=c23 -fno-objc-arc)
 * Metal 4 render draws (lazy PSO bind, direct/indexed/indirect/ICB/mesh),
 * Tier-2 argument-buffer writes, render dynamic state, TBDR tile shaders,
 * occlusion visibility, vertex amplification, and stage/intrapass/producer barriers.
 *
 * Strictly depends downward on core_command_{bind,enc,icb,diag}, core_shader,
 * core_resource, and bs_core_profiler (zero bs_core_t, zero C++, zero ARC).
 */
#include "bs_core_command_internal.h"

#include <math.h>

/* ============================================================================
 * Lazy Render PSO Binding, Arg-Table Flush & Draw Preparation
 * ============================================================================ */

static MTLPrimitiveType cmd_draw_map_prim(uint32_t p) {
    switch (p) {
        case BS_CORE_PRIM_POINT:          return MTLPrimitiveTypePoint;
        case BS_CORE_PRIM_LINE:           return MTLPrimitiveTypeLine;
        case BS_CORE_PRIM_LINE_STRIP:     return MTLPrimitiveTypeLineStrip;
        case BS_CORE_PRIM_TRIANGLE_STRIP: return MTLPrimitiveTypeTriangleStrip;
        default:                          return MTLPrimitiveTypeTriangle;
    }
}

static int cmd_draw_check_pass_sig(bs_core_cmd_enc_t *e, bs_pso_id pid,
                                   uint32_t dslot, uint32_t dgen) {
    if (!e->open_pass_sig.valid || !e->bound_pso_manifest.pass_sig.valid) return 0;
    bs_pass_sig_t eff_sig = e->open_pass_sig;
    int is_flex = ((BS_PSO_ID_TBDR_META(pid) & BS_PSO_TBDR_FLAG_FLEX_MAP) != 0u) ? 1 : 0;
    if (e->pass_supports_color_map != 0u) {
        for (uint32_t i = 0u; i < BS_CORE_MAX_COLOR_ATTS; i++) {
            uint8_t phys = (is_flex && e->color_map_valid != 0u) ? e->color_map[i] : (uint8_t)i;
            if (e->bound_pso_manifest.pass_sig.color_fmts[i] == 0u) {
                eff_sig.color_fmts[i] = 0u;
            } else {
                eff_sig.color_fmts[i] = (phys < BS_CORE_MAX_COLOR_ATTS)
                                            ? e->open_pass_sig.color_fmts[phys] : 0u;
            }
        }
        core_shader_pass_sig_finalize(&eff_sig);
    }
    if (__builtin_expect((eff_sig.hash ^ e->bound_pso_manifest.pass_sig.hash) != 0ull, 0)) {
        return core_cmd_diag_check_pass_sig_cold(e->cmd->nibbler, &e->receipts.contract_violations,
                                                 &eff_sig, &e->bound_pso_manifest.pass_sig,
                                                 dslot, dgen, __func__);
    }
    return 0;
}

static void cmd_draw_bind_pso_obj(bs_core_cmd_enc_t *e, id<MTLRenderPipelineState> pso,
                                  bs_pso_id pid, uint32_t dslot, uint32_t dgen,
                                  const core_shader_pso_info_t *info,
                                  const bs_core_pso_manifest_t *mf) {
    bs_core_cmd_t *cmd = e->cmd;
    if (__builtin_expect(core_cmd_nibbler_capture_on(cmd), 0)) {
        if (mf) e->bound_pso_manifest = *mf;
        else    (void)core_shader_pso_get_manifest(cmd->shader, pid, &e->bound_pso_manifest);
        if (cmd_draw_check_pass_sig(e, pid, dslot, dgen) != 0) {
            e->bound_pso_id.raw                  = 0ull;
            e->bound_pso_diag_slot               = 0u;
            e->bound_pso_diag_gen                = 0u;
            e->bound_pso_draw_id_slot            = BS_CORE_SLOT_UNSET;
            e->bound_pso_icb_ok                  = 0u;
            e->bound_pso_uses_disc_ts            = 1u;
            e->bound_pso_manifest.valid          = 0u;
            e->bound_pso_manifest.pass_sig.valid = 0u;
            return;
        }
        e->arg_table_dirty |= CORE_CMD_DIRTY_MANIFEST;
    } else {
        e->bound_pso_manifest.valid          = 0u;
        e->bound_pso_manifest.pass_sig.valid = 0u;
    }
    [e->render_enc setRenderPipelineState:pso];
    e->bound_pso_id           = pid;
    e->bound_pso_diag_slot    = dslot;
    e->bound_pso_diag_gen     = dgen;
    if (info) {
        e->bound_pso_draw_id_slot = info->draw_id_slot;
        e->bound_pso_icb_ok       = info->icb_ok;
        e->bound_pso_uses_disc_ts = info->uses_disc_ts;
    } else {
        e->bound_pso_draw_id_slot = (uint8_t)core_shader_pso_draw_id_slot(cmd->shader, pid);
        e->bound_pso_icb_ok       = (uint8_t)core_shader_pso_supports_icb(cmd->shader, pid);
        e->bound_pso_uses_disc_ts = (uint8_t)core_shader_pso_uses_disc_ts(cmd->shader, pid);
    }
}

static void cmd_draw_apply_pending_pso(bs_core_cmd_enc_t *e) {
    bs_core_cmd_t *cmd = e->cmd;
    if (!e->pso_dirty || !e->render_enc) return;
    e->pso_dirty = 0u;
    bs_pso_id pid = e->pending_pso_id;
    uint32_t dslot = e->pending_pso_diag_slot ? e->pending_pso_diag_slot : CORE_CMD_ID_SLOT(pid.raw);
    uint32_t dgen  = e->pending_pso_diag_gen  ? e->pending_pso_diag_gen  : CORE_CMD_ID_PSO_GEN(pid.raw);
    int cap_on = core_cmd_nibbler_capture_on(cmd);
    core_shader_pso_info_t info;
    bs_core_pso_manifest_t mf;
    bs_core_pso_manifest_t *mf_ptr = cap_on ? &mf : NULL;
    if (BS_PSO_ID_IS_VALID(pid)) {
        if (pid.raw == e->bound_pso_id.raw) {
            e->enc_state_skips++;
            return;
        }
        id<MTLRenderPipelineState> pso = core_shader_copy_pso_info(cmd->shader, pid, &info, mf_ptr);
        if (__builtin_expect(pso != nil, 1)) {
            cmd_draw_bind_pso_obj(e, pso, pid, dslot, dgen, &info, mf_ptr);
            [pso release];
            return;
        }
        (void)bs_core_shader_get_contract_v1()->drain_compiled(cmd->shader);
        pso = core_shader_copy_pso_info(cmd->shader, pid, &info, mf_ptr);
        if (pso != nil) {
            cmd_draw_bind_pso_obj(e, pso, pid, dslot, dgen, &info, mf_ptr);
            [pso release];
            return;
        }
    }

    bs_pso_id sid = e->pending_standin_id;
    int standin_has_info = 0;
    id<MTLRenderPipelineState> standin = nil;
    if (BS_PSO_ID_IS_VALID(sid)) {
        standin = core_shader_copy_pso_info(cmd->shader, sid, &info, mf_ptr);
        standin_has_info = (standin != nil) ? 1 : 0;
    }
    if (standin == nil && !BS_PSO_ID_IS_VALID(pid) && BS_PSO_ID_IS_VALID(sid)) {
        standin = core_shader_wait_pso(cmd->shader, sid);
    }
    if (standin != nil) {
        if (cmd->cfg.stat_standin_fallbacks) {
            __atomic_fetch_add(cmd->cfg.stat_standin_fallbacks, 1ull, __ATOMIC_RELAXED);
        }
        if (e->bound_pso_id.raw != sid.raw) {
            if (__builtin_expect(cap_on, 0)) {
                bs_nibbler_fault(cmd->nibbler, "core.contract", BS_NIB_LEVEL_INFO, "standin_pso_used",
                                 __func__, dslot, CORE_CMD_ID_SLOT(sid.raw), BS_NIB_FMT_U32, "pid_gen", dgen);
            }
            cmd_draw_bind_pso_obj(e, standin, sid, CORE_CMD_ID_SLOT(sid.raw), CORE_CMD_ID_PSO_GEN(sid.raw),
                                  standin_has_info ? &info : NULL, standin_has_info ? mf_ptr : NULL);
        }
        [standin release];
        return;
    }

    id<MTLRenderPipelineState> waited = BS_PSO_ID_IS_VALID(pid)
                                            ? core_shader_wait_pso(cmd->shader, pid) : nil;
    if (waited != nil) {
        cmd_draw_bind_pso_obj(e, waited, pid, dslot, dgen, NULL, NULL);
        [waited release];
    } else {
        e->bound_pso_id.raw         = 0ull;
        e->bound_pso_diag_slot      = 0u;
        e->bound_pso_diag_gen       = 0u;
        e->bound_pso_draw_id_slot   = BS_CORE_SLOT_UNSET;
        e->bound_pso_icb_ok         = 0u;
        e->bound_pso_uses_disc_ts   = 1u;
        e->bound_pso_manifest.valid = 0u;
    }
}

static void cmd_draw_bind_args_if_dirty(bs_core_cmd_enc_t *e) {
    uint32_t d = e->arg_table_dirty;
    if (__builtin_expect(d != 0u, 0)) {
        if ((d & CORE_CMD_DIRTY_ARGS) && !e->render_arg_table_bound) {
            [e->render_enc setArgumentTable:e->arg_tables[e->cur_slot]
                                   atStages:core_cmd_enc_arg_render_stages(e)];
            e->render_arg_table_bound = 1u;
        }
        if (__builtin_expect((d & CORE_CMD_DIRTY_MANIFEST) && core_cmd_nibbler_capture_on(e->cmd), 0)) {
            core_cmd_enc_check_manifest(e, &e->bound_pso_manifest,
                                        e->bound_pso_diag_slot, e->bound_pso_diag_gen, __func__);
        }
        e->arg_table_dirty = 0u;
    }
}

static void cmd_draw_flush_intra_pass_barrier(bs_core_cmd_enc_t *e) {
    if (__builtin_expect(e->intra_pass_barrier, 0)) {
        MTLStages after_pre = core_cmd_enc_pre_frag_stages(e);
        [e->render_enc barrierAfterEncoderStages:after_pre
                             beforeEncoderStages:(after_pre | MTLStageFragment)
                               visibilityOptions:MTL4VisibilityOptionDevice];
        e->intra_pass_barrier = 0u;
        e->enc_barriers_intra++;
    }
}

static int cmd_draw_prepare(bs_core_cmd_enc_t *e, int bind_args) {
    cmd_draw_flush_intra_pass_barrier(e);
    cmd_draw_apply_pending_pso(e);
    if (__builtin_expect(!BS_PSO_ID_IS_VALID(e->bound_pso_id), 0)) {
        if (e->cmd && e->cmd->cfg.stat_drops_no_pso) {
            __atomic_fetch_add(e->cmd->cfg.stat_drops_no_pso, 1ull, __ATOMIC_RELEASE);
        }
        core_cmd_enc_report(e, BS_CORE_CONTRACT_NO_PSO,
                            e->pending_pso_diag_slot, e->pending_pso_diag_gen, 0u, __func__);
        return 0;
    }
    if (bind_args) {
        cmd_draw_bind_args_if_dirty(e);
    } else if (__builtin_expect((e->arg_table_dirty & CORE_CMD_DIRTY_MANIFEST) &&
                                core_cmd_nibbler_capture_on(e->cmd), 0)) {
        core_cmd_enc_check_manifest(e, &e->bound_pso_manifest,
                                    e->bound_pso_diag_slot, e->bound_pso_diag_gen, __func__);
        e->arg_table_dirty &= ~CORE_CMD_DIRTY_MANIFEST;
    }
    return 1;
}

static void cmd_draw_bind_draw_id_if_needed(bs_core_cmd_enc_t *e, uint32_t draw_id) {
    uint32_t did_slot = e->bound_pso_draw_id_slot;
    if (__builtin_expect(did_slot >= e->max_arg_buf_binds, 1)) return;
    if (!e->icb) return;
    uint64_t addr = core_cmd_icb_draw_id_addr(e->icb, draw_id);
    if (!core_cmd_enc_bind_buf_addr(e, did_slot, addr, 0)) return;
    if (__builtin_expect(!e->render_arg_table_bound, 0)) {
        [e->render_enc setArgumentTable:e->arg_tables[e->cur_slot]
                               atStages:core_cmd_enc_arg_render_stages(e)];
        e->render_arg_table_bound = 1u;
    }
}

static void cmd_draw_icb_bind_args_cb(void *ctx) {
    cmd_draw_bind_args_if_dirty((bs_core_cmd_enc_t *)ctx);
}

/* ============================================================================
 * Direct, Indexed, Indirect (ICB + CPU Fallback) & Mesh Draws
 * ============================================================================ */

static int cmd_draw_has_uninheritable_bufs(const bs_core_cmd_enc_t *e, uint32_t s) {
    for (uint32_t w = 0u; w < e->buf_word_count; w++) {
        if (CMD_AT_BUF_WORD(e->at_ext_buf_valid, e, s, w) != 0u) return 1;
        if (w > 0u && CMD_AT_BUF_WORD(e->at_buf_valid, e, s, w) != 0u) return 1;
    }
    if (e->max_arg_buf_binds > 31u &&
        (CMD_AT_BUF_WORD(e->at_buf_valid, e, s, 0u) & (1u << 31)) != 0u) {
        return 1;
    }
    return 0;
}

static void cmd_draw_indirect_prepass(bs_core_cmd_enc_t *e, bs_buf_id ind_id, bs_buf_id ib_id,
                                      const bs_core_draw_indirect_t *p) {
    bs_core_cmd_t *cmd = e->cmd;
    if (e->render_enc) core_cmd_enc_close_encoders(e);
    uint32_t min_draws = ((p->prim_type & BS_CORE_DRAW_IND_HAS_COUNT_BIT) != 0u) ? 1u : 16u;
    if (!e->icb || p->draw_count < min_draws || !BS_BUF_ID_IS_VALID(ind_id)) return;
    core_cmd_enc_ensure_cmdbuf(e);
    if (!e->cmdbuf_open) return;
    uint32_t s = e->cur_slot;
    id<MTLBuffer> ind = core_resource_copy_buf(cmd->res, ind_id);
    if (!ind || p->ind_byte_offset >= ind.length) {
        [ind release];
        return;
    }
    id<MTLBuffer> ib = nil;
    if (BS_BUF_ID_IS_VALID(ib_id) || p->ib_slot != 0u) {
        ib = BS_BUF_ID_IS_VALID(ib_id) ? core_resource_copy_buf(cmd->res, ib_id) : nil;
        if (!ib || p->ib_byte_offset >= ib.length) {
            [ib release];
            [ind release];
            return;
        }
    }
    if (!core_cmd_enc_ensure_unified_compute(e, MTLStageDispatch, BS_CORE_PROF_KIND_COMP,
                                             0u, 0u, 0u, 0u, 0u, 0)) {
        [ib release];
        [ind release];
        return;
    }
    if (e->non_icb_disp_pending) {
        [e->compute_enc barrierAfterEncoderStages:MTLStageDispatch
                              beforeEncoderStages:MTLStageDispatch
                                visibilityOptions:MTL4VisibilityOptionDevice];
        e->enc_barriers_intra++;
        e->enc_need_bar_for_disp &= ~(uint32_t)MTLStageDispatch;
        e->enc_dirty_for_disp    &= ~(uint32_t)MTLStageDispatch;
        e->non_icb_disp_pending   = 0u;
    }
    int has_cnt = 0;
    uint64_t cnt_addr = core_resource_guard_buf_addr(cmd->res);
    if ((p->prim_type & BS_CORE_DRAW_IND_HAS_COUNT_BIT) != 0u &&
        BS_BUF_ID_IS_VALID(p->count_buf_id)) {
        bs_core_res_meta_t cm;
        if (bs_core_memory_get_contract_v1()->get_buf_meta(cmd->res, p->count_buf_id, &cm) &&
            cm.gpu_id != 0ull && (uint64_t)p->count_byte_offset + 4ull <= cm.byte_len) {
            has_cnt  = 1;
            cnt_addr = cm.gpu_id + (uint64_t)p->count_byte_offset;
        }
    }
    int hint_did    = ((p->prim_type & BS_CORE_DRAW_IND_DRAW_ID_BIT) != 0u);
    int hint_no_did = ((p->prim_type & BS_CORE_DRAW_IND_NO_DRAW_ID_BIT) != 0u);
    uint32_t pso_did_slot = BS_CORE_SLOT_UNSET;
    if (!hint_did && !hint_no_did && BS_PSO_ID_IS_VALID(e->pending_pso_id)) {
        pso_did_slot = core_shader_pso_draw_id_slot(cmd->shader, e->pending_pso_id);
        if (pso_did_slot < e->max_arg_buf_binds) hint_did = 1;
        else                                     hint_no_did = 1;
    }
    int want_plain = !hint_did;
    uint32_t did_slot = BS_CORE_SLOT_UNSET;
    if (!hint_no_did) {
        if (hint_did && p->draw_id_buf_slot < e->max_arg_buf_binds) did_slot = p->draw_id_buf_slot;
        else if (pso_did_slot < e->max_arg_buf_binds)               did_slot = pso_did_slot;
        else                                                        did_slot = core_shader_any_draw_id_slot(cmd->shader);
    }
    if (did_slot != BS_CORE_SLOT_UNSET && cmd_draw_has_uninheritable_bufs(e, s)) {
        did_slot = BS_CORE_SLOT_UNSET;
        if (!want_plain) {
            [ib release];
            [ind release];
            return;
        }
    }
    int32_t icb_ts_di = bs_core_profiler_begin_disp(
        e->profiler, e->compute_enc,
        want_plain ? BS_CORE_TS_PSO_ICB_PLAIN : BS_CORE_TS_PSO_ICB_DID, 0u);
    if (core_cmd_icb_encode_prepass(e->icb, s, e->mem_lane, e->compute_enc, ind_id, ib_id, p,
                                    ind, ib, cnt_addr, has_cnt, want_plain, did_slot,
                                    CMD_AT_BUF_WORD(e->at_buf_valid, e, s, 0u),
                                    CMD_AT_BUF_ROW(e, s), e->max_arg_buf_binds)) {
        e->bound_cpso_id.raw     = 0ull;
        e->comp_arg_table_bound  = 0u;
        core_cmd_enc_note_compute_work(e, MTLStageDispatch);
        e->pending_icb_encode = 1u;
    }
    bs_core_profiler_end_disp(e->profiler, e->compute_enc, icb_ts_di);
    [ib release];
    [ind release];
}

static void cmd_draw_indirect_cpu_direct(bs_core_cmd_enc_t *e, const bs_core_draw_indirect_t *p,
                                         MTLPrimitiveType pt, uint64_t ind_a, uint64_t ind_len) {
    if (!cmd_draw_prepare(e, 1)) return;
    int uses_draw_id = (e->bound_pso_draw_id_slot < e->max_arg_buf_binds) ? 1 : 0;
    uint32_t stride  = p->stride ? p->stride : 16u;
    for (uint32_t i = 0u; i < p->draw_count; i++) {
        uint64_t off = (uint64_t)p->ind_byte_offset + (uint64_t)i * (uint64_t)stride;
        if (off + 16ull > ind_len) break;
        if (uses_draw_id) cmd_draw_bind_draw_id_if_needed(e, i);
        [e->render_enc drawPrimitives:pt indirectBuffer:(ind_a + off)];
        e->pass_draw_count++;
        e->receipts.draws_indirect++;
    }
}

static void cmd_draw_indirect_cpu_indexed(bs_core_cmd_enc_t *e, bs_buf_id ib_id,
                                          const bs_core_draw_indirect_t *p,
                                          MTLPrimitiveType pt, uint64_t ind_a, uint64_t ind_len) {
    bs_core_res_meta_t ibm;
    if (!BS_BUF_ID_IS_VALID(ib_id) ||
        !bs_core_memory_get_contract_v1()->get_buf_meta(e->cmd->res, ib_id, &ibm) ||
        ibm.gpu_id == 0ull) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_DROP_BAD_IB,
                            p->ib_slot, p->ib_gen, p->ib_byte_offset, __func__);
        return;
    }
    if (!cmd_draw_prepare(e, 1)) return;
    int uses_draw_id  = (e->bound_pso_draw_id_slot < e->max_arg_buf_binds) ? 1 : 0;
    MTLIndexType it   = (p->index_type == BS_CORE_INDEX_U32)
                            ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16;
    NSUInteger idx_sz = (p->index_type == BS_CORE_INDEX_U32) ? 4u : 2u;
    NSUInteger ib_rem = (p->ib_byte_offset < ibm.byte_len)
                            ? (NSUInteger)((ibm.byte_len - (uint64_t)p->ib_byte_offset) &
                                           ~(uint64_t)(idx_sz - 1u))
                            : 0u;
    if (ib_rem > 0u) {
        MTLGPUAddress ib_a = ibm.gpu_id + (uint64_t)p->ib_byte_offset;
        uint32_t stride    = p->stride ? p->stride : 20u;
        for (uint32_t i = 0u; i < p->draw_count; i++) {
            uint64_t off = (uint64_t)p->ind_byte_offset + (uint64_t)i * (uint64_t)stride;
            if (off + 20ull > ind_len) break;
            if (uses_draw_id) cmd_draw_bind_draw_id_if_needed(e, i);
            [e->render_enc drawIndexedPrimitives:pt indexType:it indexBuffer:ib_a
                               indexBufferLength:ib_rem indirectBuffer:(ind_a + off)];
            e->pass_draw_count++;
            e->receipts.draws_indirect++;
        }
    }
}

void core_cmd_enc_draw(bs_core_cmd_enc_t *e, const bs_core_draw_t *p) {
    if (!e || !p || !e->cmd) return;
    if (__builtin_expect(!e->render_enc, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_DROP_NO_PASS, 0u, 0u, p->vertex_count, __func__);
        return;
    }
    if (__builtin_expect(p->vertex_count == 0u, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_DROP_ZERO_WORK, 0u, 0u, 0u, __func__);
        return;
    }
    if (!cmd_draw_prepare(e, 1)) return;
    cmd_draw_bind_draw_id_if_needed(e, 0u);
    uint32_t inst = p->instance_count ? p->instance_count : 1u;
    [e->render_enc drawPrimitives:cmd_draw_map_prim(p->prim_type)
                      vertexStart:p->vertex_start
                      vertexCount:p->vertex_count
                    instanceCount:inst
                     baseInstance:p->base_instance];
    e->pass_draw_count++;
    e->receipts.draws++;
}

void core_cmd_enc_draw_indexed(bs_core_cmd_enc_t *e, bs_buf_id ib_id,
                               const bs_core_draw_indexed_t *p) {
    if (!e || !p || !e->cmd) return;
    bs_core_cmd_t *cmd = e->cmd;
    if (__builtin_expect(!e->render_enc, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_DROP_NO_PASS, 0u, 0u, p->index_count, __func__);
        return;
    }
    if (__builtin_expect(p->index_count == 0u, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_DROP_ZERO_WORK, p->ib_slot, p->ib_gen, 0u, __func__);
        return;
    }
    bs_core_res_meta_t m;
    if (__builtin_expect(!BS_BUF_ID_IS_VALID(ib_id) ||
                         !bs_core_memory_get_contract_v1()->get_buf_meta(cmd->res, ib_id, &m) ||
                         m.gpu_id == 0ull, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_DROP_BAD_IB,
                            p->ib_slot, p->ib_gen, p->ib_byte_offset, __func__);
        return;
    }
    if (!cmd_draw_prepare(e, 1)) return;
    cmd_draw_bind_draw_id_if_needed(e, 0u);

    MTLIndexType it   = (p->index_type == BS_CORE_INDEX_U32)
                            ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16;
    NSUInteger idx_sz = (p->index_type == BS_CORE_INDEX_U32) ? 4u : 2u;
    uint32_t inst     = p->instance_count ? p->instance_count : 1u;
    NSUInteger rem    = (p->ib_byte_offset < m.byte_len)
                            ? (NSUInteger)((m.byte_len - (uint64_t)p->ib_byte_offset) &
                                           ~(uint64_t)(idx_sz - 1u))
                            : 0u;
    if (__builtin_expect(rem == 0u, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_MALFORMED_STATE, p->ib_slot, p->ib_gen,
                            BS_CORE_MALF_DETAIL(BS_CORE_MALF_IB_OOB, p->ib_byte_offset), __func__);
        return;
    }
    if (__builtin_expect(core_cmd_nibbler_capture_on(cmd) &&
                         (uint64_t)p->index_count * (uint64_t)idx_sz > (uint64_t)rem, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_MALFORMED_STATE, p->ib_slot, p->ib_gen,
                            BS_CORE_MALF_DETAIL(BS_CORE_MALF_IB_OOB, p->ib_byte_offset), __func__);
    }
    [e->render_enc drawIndexedPrimitives:cmd_draw_map_prim(p->prim_type)
                              indexCount:p->index_count
                               indexType:it
                             indexBuffer:(m.gpu_id + (uint64_t)p->ib_byte_offset)
                       indexBufferLength:rem
                           instanceCount:inst
                              baseVertex:p->base_vertex
                            baseInstance:p->base_instance];
    e->pass_draw_count++;
    e->receipts.draws_indexed++;
}

void core_cmd_enc_draw_indirect(bs_core_cmd_enc_t *e, bs_buf_id ind_id, bs_buf_id ib_id,
                                const bs_core_draw_indirect_t *p) {
    if (!e || !p || !e->cmd) return;
    bs_core_cmd_t *cmd = e->cmd;
    if (__builtin_expect(p->draw_count == 0u, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_DROP_ZERO_WORK,
                            p->ind_slot, p->ind_gen, 0u, __func__);
        return;
    }
    if (__builtin_expect(!BS_BUF_ID_IS_VALID(ind_id), 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_DROP_BAD_IND,
                            p->ind_slot, p->ind_gen, p->ind_byte_offset, __func__);
        return;
    }

    uint32_t prim  = p->prim_type & 7u;
    int is_prepass = ((p->prim_type & BS_CORE_DRAW_IND_PREPASS_BIT) != 0u) || (!e->render_enc);
    if (is_prepass) {
        cmd_draw_indirect_prepass(e, ind_id, ib_id, p);
        return;
    }

    int has_cnt = ((p->prim_type & BS_CORE_DRAW_IND_HAS_COUNT_BIT) != 0u) ? 1 : 0;
    if ((p->draw_count >= 16u || has_cnt) && e->icb) {
        if (!cmd_draw_prepare(e, 0)) return;
        uint32_t pso_did_slot = e->bound_pso_draw_id_slot;
        int skip_did_icb = (pso_did_slot != BS_CORE_SLOT_UNSET &&
                            cmd_draw_has_uninheritable_bufs(e, e->cur_slot)) ? 1 : 0;
        int at_dirty     = 0;
        if (!skip_did_icb &&
            core_cmd_icb_try_execute(e->icb, e->cur_slot, e->render_enc, ind_id, ib_id, p,
                                     pso_did_slot,
                                     (int)e->bound_pso_icb_ok,
                                     (int)e->bound_pso_uses_disc_ts,
                                     CMD_AT_BUF_WORD(e->at_buf_valid, e, e->cur_slot, 0u),
                                     CMD_AT_BUF_ROW(e, e->cur_slot), e->max_arg_buf_binds,
                                     cmd_draw_icb_bind_args_cb, e, &at_dirty)) {
            if (at_dirty) {
                e->render_arg_table_bound = 0u;
                e->arg_table_dirty       |= CORE_CMD_DIRTY_ARGS;
            }
            e->pass_draw_count         += p->draw_count;
            e->receipts.draws_indirect += (uint64_t)p->draw_count;
            return;
        }
        core_cmd_icb_note_cpu_fallback(e->icb, p->draw_count);
    }
    if (has_cnt) {
        bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_WARN,
                         "draw_indirect_count_cpu_fallback", __func__,
                         p->ind_slot, p->draw_count, BS_NIB_FMT_U32, "prim_type", p->prim_type);
    }

    bs_core_res_meta_t ind_m;
    if (!bs_core_memory_get_contract_v1()->get_buf_meta(cmd->res, ind_id, &ind_m) ||
        ind_m.gpu_id == 0ull) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_DROP_BAD_IND,
                            p->ind_slot, p->ind_gen, p->ind_byte_offset, __func__);
        return;
    }
    MTLPrimitiveType pt = cmd_draw_map_prim(prim);
    if (!BS_BUF_ID_IS_VALID(ib_id) && p->ib_slot == 0u) {
        cmd_draw_indirect_cpu_direct(e, p, pt, ind_m.gpu_id, ind_m.byte_len);
    } else {
        cmd_draw_indirect_cpu_indexed(e, ib_id, p, pt, ind_m.gpu_id, ind_m.byte_len);
    }
}

void core_cmd_enc_draw_mesh(bs_core_cmd_enc_t *e, const bs_core_draw_mesh_t *p) {
    if (!e || !p || !e->cmd) return;
    if (__builtin_expect(!e->render_enc, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_DROP_NO_PASS, 0u, 0u, p->tg_x, __func__);
        return;
    }
    if (__builtin_expect(p->tg_x == 0u || p->tg_y == 0u || p->tg_z == 0u, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_DROP_ZERO_WORK, 0u, 0u, 0u, __func__);
        return;
    }
    if (!cmd_draw_prepare(e, 1)) return;
    cmd_draw_bind_draw_id_if_needed(e, 0u);
    uint32_t ox = p->obj_tpg_x  ? p->obj_tpg_x  : 32u;
    uint32_t oy = p->obj_tpg_y  ? p->obj_tpg_y  : 1u;
    uint32_t oz = p->obj_tpg_z  ? p->obj_tpg_z  : 1u;
    uint32_t mx = p->mesh_tpg_x ? p->mesh_tpg_x : 32u;
    uint32_t my = p->mesh_tpg_y ? p->mesh_tpg_y : 1u;
    uint32_t mz = p->mesh_tpg_z ? p->mesh_tpg_z : 1u;
    [e->render_enc drawMeshThreadgroups:MTLSizeMake(p->tg_x, p->tg_y, p->tg_z)
            threadsPerObjectThreadgroup:MTLSizeMake(ox, oy, oz)
              threadsPerMeshThreadgroup:MTLSizeMake(mx, my, mz)];
    e->pass_draw_count++;
    e->receipts.draws_mesh++;
}

void core_cmd_enc_draw_mesh_indirect(bs_core_cmd_enc_t *e, bs_buf_id ind_id,
                                     const bs_core_draw_mesh_indirect_t *p) {
    if (!e || !p || !e->cmd) return;
    bs_core_cmd_t *cmd = e->cmd;
    if (__builtin_expect(!e->render_enc, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_DROP_NO_PASS,
                            p->ind_slot, p->ind_gen, p->draw_count, __func__);
        return;
    }
    if (__builtin_expect(p->draw_count == 0u, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_DROP_ZERO_WORK,
                            p->ind_slot, p->ind_gen, 0u, __func__);
        return;
    }
    bs_core_res_meta_t ind_m;
    if (!BS_BUF_ID_IS_VALID(ind_id) ||
        !bs_core_memory_get_contract_v1()->get_buf_meta(cmd->res, ind_id, &ind_m) ||
        ind_m.gpu_id == 0ull) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_DROP_BAD_IND,
                            p->ind_slot, p->ind_gen, p->ind_byte_offset, __func__);
        return;
    }
    if (!cmd_draw_prepare(e, 1)) return;
    int uses_draw_id    = (e->bound_pso_draw_id_slot < e->max_arg_buf_binds) ? 1 : 0;
    uint32_t stride     = (p->stride >= 12u) ? p->stride : 12u;
    uint32_t ox = p->obj_tpg_x  ? p->obj_tpg_x  : 32u;
    uint32_t oy = p->obj_tpg_y  ? p->obj_tpg_y  : 1u;
    uint32_t oz = p->obj_tpg_z  ? p->obj_tpg_z  : 1u;
    uint32_t mx = p->mesh_tpg_x ? p->mesh_tpg_x : 32u;
    uint32_t my = p->mesh_tpg_y ? p->mesh_tpg_y : 1u;
    uint32_t mz = p->mesh_tpg_z ? p->mesh_tpg_z : 1u;
    uint64_t ind_len    = ind_m.byte_len;
    MTLGPUAddress ind_a = ind_m.gpu_id;
    for (uint32_t i = 0u; i < p->draw_count; i++) {
        uint64_t off = (uint64_t)p->ind_byte_offset + (uint64_t)i * (uint64_t)stride;
        if (off + 12ull > ind_len) break;
        if (uses_draw_id) cmd_draw_bind_draw_id_if_needed(e, p->base_draw_id + i);
        [e->render_enc drawMeshThreadgroupsWithIndirectBuffer:(ind_a + off)
                                  threadsPerObjectThreadgroup:MTLSizeMake(ox, oy, oz)
                                    threadsPerMeshThreadgroup:MTLSizeMake(mx, my, mz)];
        e->pass_draw_count++;
        e->receipts.draws_mesh_indirect++;
    }
}

/* ============================================================================
 * Tier-2 Argument-Buffer Writes (9-Entry Table-Driven Option A Resolver)
 * ============================================================================ */

static int cmd_argbuf_resolve_buf(bs_core_cmd_t *cmd, const bs_core_cmd_argbuf_entry_t *e,
                                  uint64_t *out) {
    if (e->handle_raw == 0ull && e->diag_slot == 0u) {
        *out = core_resource_guard_buf_addr(cmd->res);
        return 1;
    }
    bs_buf_id bid = { e->handle_raw };
    bs_core_res_meta_t m;
    if (!BS_BUF_ID_IS_VALID(bid) ||
        !bs_core_memory_get_contract_v1()->get_buf_meta(cmd->res, bid, &m) || m.gpu_id == 0ull) {
        *out = core_resource_guard_buf_addr(cmd->res);
        return 0;
    }
    *out = m.gpu_id + e->extra_u64;
    return 1;
}

static int cmd_argbuf_resolve_tex(bs_core_cmd_t *cmd, const bs_core_cmd_argbuf_entry_t *e,
                                  uint64_t *out) {
    if (e->handle_raw == 0ull && e->diag_slot == 0u) {
        *out = core_resource_placeholder_tex_rid(cmd->res);
        return 1;
    }
    bs_tex_id tid = { e->handle_raw };
    bs_core_res_meta_t m;
    if (!BS_TEX_ID_IS_VALID(tid) ||
        !bs_core_memory_get_contract_v1()->get_tex_meta(cmd->res, tid, &m) || m.gpu_id == 0ull) {
        *out = core_resource_placeholder_tex_rid(cmd->res);
        return 0;
    }
    core_resource_tex_mark_shader_write(cmd->res, tid, m.res_flags);
    *out = m.gpu_id;
    return 1;
}

static int cmd_argbuf_resolve_smp(bs_core_cmd_t *cmd, const bs_core_cmd_argbuf_entry_t *e,
                                  uint64_t *out) {
    if (e->handle_raw == 0ull && e->diag_slot == 0u) {
        *out = core_resource_default_sampler_rid(cmd->res);
        return 1;
    }
    bs_smp_id sid = { e->handle_raw };
    bs_core_res_meta_t m;
    if (!BS_SMP_ID_IS_VALID(sid) ||
        !bs_core_resource_get_contract_v1()->get_smp_meta(cmd->res, sid, &m) || m.gpu_id == 0ull) {
        *out = core_resource_default_sampler_rid(cmd->res);
        return 0;
    }
    *out = m.gpu_id;
    return 1;
}

static int cmd_argbuf_resolve_raw(bs_core_cmd_t *cmd, const bs_core_cmd_argbuf_entry_t *e,
                                  uint64_t *out) {
    (void)cmd;
    *out = e->extra_u64;
    return 1;
}

static int cmd_argbuf_resolve_vft(bs_core_cmd_t *cmd, const bs_core_cmd_argbuf_entry_t *e,
                                  uint64_t *out) {
    if (e->handle_raw == 0ull && e->diag_slot == 0u) { *out = 0ull; return 1; }
    bs_vft_id vid = { e->handle_raw };
    id<MTLVisibleFunctionTable> vft = BS_VFT_ID_IS_VALID(vid)
                                          ? core_shader_copy_vft(cmd->shader, vid) : nil;
    if (!vft) return 0;
    *out = vft.gpuResourceID._impl;
    [vft release];
    return 1;
}

static int cmd_argbuf_resolve_as(bs_core_cmd_t *cmd, const bs_core_cmd_argbuf_entry_t *e,
                                 uint64_t *out) {
    if (e->handle_raw == 0ull && e->diag_slot == 0u) { *out = 0ull; return 1; }
    bs_as_id aid = { e->handle_raw };
    id<MTLAccelerationStructure> as = BS_AS_ID_IS_VALID(aid)
                                          ? core_resource_copy_as(cmd->res, aid) : nil;
    if (!as) return 0;
    *out = as.gpuResourceID._impl;
    [as release];
    return 1;
}

static int cmd_argbuf_resolve_ift(bs_core_cmd_t *cmd, const bs_core_cmd_argbuf_entry_t *e,
                                  uint64_t *out) {
    if (e->handle_raw == 0ull && e->diag_slot == 0u) { *out = 0ull; return 1; }
    bs_ift_id iid = { e->handle_raw };
    id<MTLIntersectionFunctionTable> ift = BS_IFT_ID_IS_VALID(iid)
                                               ? core_shader_copy_ift(cmd->shader, iid) : nil;
    if (!ift) return 0;
    *out = ift.gpuResourceID._impl;
    [ift release];
    return 1;
}

static int cmd_argbuf_resolve_tensor(bs_core_cmd_t *cmd, const bs_core_cmd_argbuf_entry_t *e,
                                     uint64_t *out) {
    if (e->handle_raw == 0ull && e->diag_slot == 0u) { *out = 0ull; return 1; }
    bs_tensor_id tid = { e->handle_raw };
    id<MTLTensor> t = BS_TENSOR_ID_IS_VALID(tid)
                          ? core_resource_copy_tensor(cmd->res, tid) : nil;
    if (!t) return 0;
    *out = t.gpuResourceID._impl;
    [t release];
    return 1;
}

static int cmd_argbuf_resolve_bindless_tex(bs_core_cmd_t *cmd, const bs_core_cmd_argbuf_entry_t *e,
                                           uint64_t *out) {
    (void)e;
    *out = core_resource_bindless_addr(cmd->res);
    return 1;
}

typedef int (*cmd_argbuf_resolve_fn_t)(bs_core_cmd_t *, const bs_core_cmd_argbuf_entry_t *,
                                       uint64_t *);
#define CORE_CMD_ARGBUF_KIND_COUNT (BS_CORE_ARGBUF_BINDLESS_TEX + 1u)
_Static_assert(BS_CORE_ARGBUF_BUFFER == 0u && BS_CORE_ARGBUF_TEXTURE == 1u &&
               BS_CORE_ARGBUF_SAMPLER == 2u && BS_CORE_ARGBUF_RAW_U64 == 3u &&
               BS_CORE_ARGBUF_VIS_FUNC_TABLE == 4u && BS_CORE_ARGBUF_ACCEL_STRUCT == 5u &&
               BS_CORE_ARGBUF_ISECT_FUNC_TABLE == 6u && BS_CORE_ARGBUF_TENSOR == 7u &&
               BS_CORE_ARGBUF_BINDLESS_TEX == 8u, "argbuf enum order changed");

static const cmd_argbuf_resolve_fn_t kCmdArgbufResolvers[CORE_CMD_ARGBUF_KIND_COUNT] = {
    cmd_argbuf_resolve_buf, cmd_argbuf_resolve_tex, cmd_argbuf_resolve_smp,
    cmd_argbuf_resolve_raw, cmd_argbuf_resolve_vft, cmd_argbuf_resolve_as,
    cmd_argbuf_resolve_ift, cmd_argbuf_resolve_tensor, cmd_argbuf_resolve_bindless_tex,
};

static void cmd_store_u64_le(uint8_t *dst, uint64_t val) {
    if (__builtin_expect(((uintptr_t)dst & 7u) == 0u, 1)) {
        *(uint64_t *)dst = val;
    } else {
        for (uint32_t b = 0u; b < 8u; b++) dst[b] = (uint8_t)(val >> (b * 8u));
    }
}

int core_cmd_write_argbuf(bs_core_cmd_t *cmd, bs_buf_id dst_buf, uint32_t diag_slot,
                          uint32_t diag_gen, const bs_core_cmd_argbuf_entry_t *ents,
                          uint32_t entry_count) {
    if (!cmd || !cmd->res || !ents || entry_count == 0u) return BS_CORE_ERR_INVALID;
    void *cpu            = NULL;
    uint64_t dst_len_u64 = 0ull;
    id<MTLBuffer> dst    = BS_BUF_ID_IS_VALID(dst_buf)
                               ? core_resource_copy_buf_mapped(cmd->res, dst_buf, &cpu, &dst_len_u64)
                               : nil;
    uint32_t dslot = diag_slot ? diag_slot : CORE_CMD_ID_SLOT(dst_buf.raw);
    uint32_t dgen  = diag_gen  ? diag_gen  : CORE_CMD_ID_GEN(dst_buf.raw);
    if (!dst || !cpu) {
        core_cmd_diag_report(cmd->nibbler, NULL, BS_CORE_CONTRACT_STALE_BUF,
                             dslot, dgen, entry_count, __func__);
        [dst release];
        return BS_CORE_ERR_INVALID;
    }
    uint8_t *base = (uint8_t *)cpu;
    int rc = BS_CORE_OK;
    for (uint32_t i = 0u; i < entry_count; i++) {
        const bs_core_cmd_argbuf_entry_t *e = &ents[i];
        if ((uint64_t)e->byte_offset + 8ull > dst_len_u64) {
            core_cmd_diag_report(cmd->nibbler, NULL, BS_CORE_CONTRACT_ARGBUF_OOB,
                                 dslot, dgen, e->byte_offset, __func__);
            rc = BS_CORE_ERR_INVALID;
            continue;
        }
        if (e->kind >= CORE_CMD_ARGBUF_KIND_COUNT) {
            core_cmd_diag_report(cmd->nibbler, NULL, BS_CORE_CONTRACT_ARGBUF_OOB,
                                 dslot, dgen, e->kind, __func__);
            cmd_store_u64_le(base + e->byte_offset, 0ull);
            rc = BS_CORE_ERR_INVALID;
            continue;
        }
        uint64_t val = 0ull;
        if (!kCmdArgbufResolvers[e->kind](cmd, e, &val)) {
            uint32_t eslot = e->diag_slot ? e->diag_slot : CORE_CMD_ID_SLOT(e->handle_raw);
            uint32_t egen  = e->diag_gen  ? e->diag_gen  : CORE_CMD_ID_GEN(e->handle_raw);
            uint32_t det   = ((e->kind & 0xFFu) << 24) | (e->byte_offset & 0xFFFFFFu);
            core_cmd_diag_report(cmd->nibbler, NULL, BS_CORE_CONTRACT_ARGBUF_STALE,
                                 eslot, egen, det, __func__);
            rc = BS_CORE_ERR_INVALID;
        }
        cmd_store_u64_le(base + e->byte_offset, val);
    }
    [dst release];
    __atomic_fetch_add(&cmd->stat_argbuf_batches, 1ull, __ATOMIC_RELAXED);
    __atomic_fetch_add(&cmd->stat_argbuf_entries, (uint64_t)entry_count, __ATOMIC_RELAXED);
    return rc;
}

/* ============================================================================
 * Barriers, Occlusion Visibility, TBDR Tile Shaders & Vertex Amplification
 * ============================================================================ */

static MTLStages cmd_map_stages(uint32_t mask) {
    MTLStages s = 0;
    if (mask & BS_CORE_STAGE_VERTEX_BIT)         s |= MTLStageVertex;
    if (mask & BS_CORE_STAGE_FRAGMENT_BIT)       s |= MTLStageFragment;
    if (mask & BS_CORE_STAGE_DISPATCH_BIT)       s |= MTLStageDispatch;
    if (mask & BS_CORE_STAGE_BLIT_BIT)           s |= MTLStageBlit;
    if (mask & BS_CORE_STAGE_OBJECT_BIT)         s |= MTLStageObject;
    if (mask & BS_CORE_STAGE_MESH_BIT)           s |= MTLStageMesh;
    if (mask & BS_CORE_STAGE_RESOURCE_STATE_BIT) s |= MTLStageResourceState;
    if (mask & BS_CORE_STAGE_TILE_BIT)           s |= MTLStageTile;
    if (mask & BS_CORE_STAGE_ACCEL_STRUCT_BIT)   s |= MTLStageAccelerationStructure;
    if (mask & BS_CORE_STAGE_ML_BIT)             s |= MTLStageMachineLearning;
    return s;
}

static MTL4VisibilityOptions cmd_map_vis_opts(uint32_t v) {
    MTL4VisibilityOptions opts = MTL4VisibilityOptionNone;
    if (v & BS_CORE_VIS_OPT_DEVICE)         opts |= MTL4VisibilityOptionDevice;
    if (v & BS_CORE_VIS_OPT_RESOURCE_ALIAS) opts |= MTL4VisibilityOptionResourceAlias;
    return opts;
}

void core_cmd_enc_barrier(bs_core_cmd_enc_t *e) {
    if (!e) return;
    if (e->render_enc && e->pass_draw_count > 0u) e->intra_pass_barrier = 1u;
    e->last_written_tex_cnt = 0u;
    e->last_written_stage   = 0u;
}

static void cmd_stage_bar_render(bs_core_cmd_enc_t *e, MTLStages after, MTLStages before,
                                 MTLStages render_mask) {
    MTLStages pre_mask = core_cmd_enc_pre_frag_stages(e);
    MTLStages rb       = before & render_mask;
    MTLStages qa       = after & MTLStageResourceState;
    if (qa && rb) {
        [e->render_enc barrierAfterQueueStages:qa beforeStages:rb
                             visibilityOptions:MTL4VisibilityOptionDevice];
        core_cmd_enc_pending_and_not(e, (uint32_t)qa);
    }
    MTLStages ra = after & pre_mask;
    if (ra && rb) {
        [e->render_enc barrierAfterEncoderStages:ra beforeEncoderStages:rb
                               visibilityOptions:MTL4VisibilityOptionDevice];
        e->enc_barriers_intra++;
    }
    MTLStages non_ren_before = before & ~render_mask;
    if (non_ren_before != 0) {
        uint32_t ps_cur = core_cmd_enc_pending_load(e);
        core_cmd_enc_pending_or(e, (uint32_t)(after & (render_mask | (MTLStages)ps_cur)));
        e->pending_before_stages   |= (uint32_t)non_ren_before;
        e->cross_frame_frag_swapped = 0u;
    }
}

static void cmd_comp_clear_dirty(bs_core_cmd_enc_t *e, MTLStages ca, MTLStages cb) {
    uint32_t m = (uint32_t)ca;
    if (cb & MTLStageDispatch) {
        e->enc_need_bar_for_disp &= ~m;
        e->enc_dirty_for_disp    &= ~m;
        if (ca & MTLStageDispatch) e->non_icb_disp_pending = 0u;
    }
    if (cb & MTLStageBlit) {
        e->enc_need_bar_for_blit &= ~m;
        e->enc_dirty_for_blit    &= ~m;
        if (ca & MTLStageBlit) core_cmd_enc_reset_blit_ranges(e);
    }
    if (cb & MTLStageAccelerationStructure) {
        e->enc_need_bar_for_as &= ~m;
        e->enc_dirty_for_as    &= ~m;
        if (ca & MTLStageAccelerationStructure) {
            e->as_op_cnt   = 0u;
            e->as_has_blas = 0u;
        }
    }
}

static void cmd_comp_emit_dedup_barrier(bs_core_cmd_enc_t *e, MTLStages ca, MTLStages cb,
                                        MTL4VisibilityOptions v) {
    if (ca == 0 || cb == 0) return;
    if ((v & MTL4VisibilityOptionResourceAlias) != 0) {
        [e->compute_enc barrierAfterEncoderStages:ca beforeEncoderStages:cb visibilityOptions:v];
        e->enc_barriers_intra++;
        if ((v & MTL4VisibilityOptionDevice) != 0) cmd_comp_clear_dirty(e, ca, cb);
        return;
    }
    uint32_t d_disp = (cb & MTLStageDispatch)              ? (e->enc_dirty_for_disp & (uint32_t)ca) : 0u;
    uint32_t d_blit = (cb & MTLStageBlit)                  ? (e->enc_dirty_for_blit & (uint32_t)ca) : 0u;
    uint32_t d_as   = (cb & MTLStageAccelerationStructure) ? (e->enc_dirty_for_as   & (uint32_t)ca) : 0u;
    MTLStages eff_ca = (MTLStages)(d_disp | d_blit | d_as);
    MTLStages eff_cb = (d_disp ? MTLStageDispatch : (MTLStages)0) |
                       (d_blit ? MTLStageBlit : (MTLStages)0) |
                       (d_as   ? MTLStageAccelerationStructure : (MTLStages)0);
    if (eff_ca == 0 || eff_cb == 0) return;
    [e->compute_enc barrierAfterEncoderStages:eff_ca beforeEncoderStages:eff_cb visibilityOptions:v];
    e->enc_barriers_intra++;
    if ((v & MTL4VisibilityOptionDevice) != 0) cmd_comp_clear_dirty(e, eff_ca, eff_cb);
}

static void cmd_stage_bar_compute(bs_core_cmd_enc_t *e, MTLStages after, MTLStages before,
                                  MTLStages render_mask, MTLStages comp_mask) {
    MTLStages cb = before & comp_mask;
    MTLStages qa = after & MTLStageResourceState;
    if (qa && cb) {
        [e->compute_enc barrierAfterQueueStages:qa beforeStages:cb
                              visibilityOptions:MTL4VisibilityOptionDevice];
        e->enc_barriers_comp++;
        core_cmd_enc_pending_and_not(e, (uint32_t)qa);
    }
    uint32_t ps_cur = core_cmd_enc_pending_load(e);
    MTLStages ra    = after & (MTLStages)(ps_cur & ~0x80000000u) & render_mask;
    if (ra && cb) {
        [e->compute_enc barrierAfterQueueStages:ra beforeStages:cb
                              visibilityOptions:MTL4VisibilityOptionDevice];
        e->enc_barriers_comp++;
        uint32_t clr = (uint32_t)ra;
        if (((ps_cur & ~clr) & (uint32_t)render_mask) == 0u) clr |= 0x80000000u;
        core_cmd_enc_pending_and_not(e, clr);
    }
    cmd_comp_emit_dedup_barrier(e, after & comp_mask, cb, MTL4VisibilityOptionDevice);
    MTLStages non_comp_before = before & ~comp_mask;
    if (non_comp_before != 0) {
        uint32_t ps_now = core_cmd_enc_pending_load(e);
        core_cmd_enc_pending_or(e, (uint32_t)(after & (comp_mask | (MTLStages)ps_now)));
        e->pending_before_stages   |= (uint32_t)non_comp_before;
        e->cross_frame_frag_swapped = 0u;
    }
}

static void cmd_clear_synced_hazard(bs_core_cmd_enc_t *e, MTLStages after, MTLStages render_mask) {
    if (e->last_written_tex_cnt == 0u) return;
    int synced = (e->last_written_stage == 1u && (after & render_mask) != 0) ||
                 (e->last_written_stage == 2u && (after & MTLStageDispatch) != 0) ||
                 (e->last_written_stage == 3u && (after & MTLStageBlit) != 0);
    if (synced) {
        e->last_written_tex_cnt = 0u;
        e->last_written_stage   = 0u;
    }
}

void core_cmd_enc_stage_barrier(bs_core_cmd_enc_t *e, const bs_core_stage_barrier_t *p) {
    if (!e || !p || !e->cmd) return;
    MTLStages render_mask = core_cmd_enc_render_stages(e);
    MTLStages comp_mask   = MTLStageDispatch | MTLStageBlit | MTLStageAccelerationStructure;
    MTLStages valid_mask  = render_mask | comp_mask | MTLStageResourceState |
                            MTLStageTile | MTLStageMachineLearning;
    MTLStages after       = cmd_map_stages(p->after_stages) & valid_mask;
    MTLStages before      = cmd_map_stages(p->before_stages) & valid_mask;
    if (after == 0 || before == 0) return;
    if (e->render_enc) {
        cmd_stage_bar_render(e, after, before, render_mask);
    } else if (e->compute_enc) {
        cmd_stage_bar_compute(e, after, before, render_mask, comp_mask);
    } else {
        core_cmd_enc_pending_or(e, (uint32_t)after);
        e->pending_before_stages   |= (uint32_t)before;
        e->cross_frame_frag_swapped = 0u;
    }
    cmd_clear_synced_hazard(e, after, render_mask);
}

void core_cmd_enc_set_visibility_mode(bs_core_cmd_enc_t *e, uint32_t mode, uint64_t byte_offset) {
    if (!e || !e->render_enc) return;
    MTLVisibilityResultMode m = MTLVisibilityResultModeDisabled;
    if (mode == BS_CORE_VIS_BOOLEAN)       m = MTLVisibilityResultModeBoolean;
    else if (mode == BS_CORE_VIS_COUNTING) m = MTLVisibilityResultModeCounting;
    [e->render_enc setVisibilityResultMode:m offset:(NSUInteger)byte_offset];
}

void core_cmd_enc_intrapass_barrier(bs_core_cmd_enc_t *e, uint32_t after_stages,
                                    uint32_t before_stages, uint32_t visibility_opts) {
    if (!e) return;
    MTLStages a = cmd_map_stages(after_stages);
    MTLStages b = cmd_map_stages(before_stages);
    if (a == 0 || b == 0) return;
    MTL4VisibilityOptions v = cmd_map_vis_opts(visibility_opts);
    if (e->render_enc) {
        MTLStages ra = a & core_cmd_enc_pre_frag_stages(e);
        MTLStages rb = b & (core_cmd_enc_render_stages(e) | MTLStageTile);
        if (ra != 0 && rb != 0) {
            [e->render_enc barrierAfterEncoderStages:ra beforeEncoderStages:rb visibilityOptions:v];
            e->enc_barriers_intra++;
        }
    } else if (e->compute_enc) {
        MTLStages comp_mask = MTLStageDispatch | MTLStageBlit | MTLStageAccelerationStructure;
        cmd_comp_emit_dedup_barrier(e, a & comp_mask, b & comp_mask, v);
    }
}

void core_cmd_enc_producer_barrier(bs_core_cmd_enc_t *e, uint32_t after_stages,
                                   uint32_t before_queue_stages, uint32_t visibility_opts) {
    if (!e || !e->cmd) return;
    MTLStages render_mask = core_cmd_enc_render_stages(e);
    MTLStages valid_mask  = render_mask | MTLStageDispatch | MTLStageBlit |
                            MTLStageAccelerationStructure | MTLStageResourceState |
                            MTLStageTile | MTLStageMachineLearning;
    MTLStages a = cmd_map_stages(after_stages) & valid_mask;
    MTLStages b = cmd_map_stages(before_queue_stages) & valid_mask;
    if (a == 0 || b == 0) return;
    MTL4VisibilityOptions v = cmd_map_vis_opts(visibility_opts);
    if (e->render_enc) {
        [e->render_enc barrierAfterStages:a beforeQueueStages:b visibilityOptions:v];
        e->enc_barriers_comp++;
    } else if (e->compute_enc) {
        if ((v & MTL4VisibilityOptionResourceAlias) != 0) {
            [e->compute_enc barrierAfterQueueStages:a beforeStages:b visibilityOptions:v];
        }
        [e->compute_enc barrierAfterStages:a beforeQueueStages:b visibilityOptions:v];
        e->enc_barriers_comp++;
    } else {
        core_cmd_enc_pending_or(e, (uint32_t)a);
        e->pending_before_stages   |= (uint32_t)b;
        e->pending_vis_opts        |= (uint32_t)v;
        e->cross_frame_frag_swapped = 0u;
    }
    cmd_clear_synced_hazard(e, a, render_mask);
}

void core_cmd_enc_set_tile_pso(bs_core_cmd_enc_t *e, bs_tile_pso_id tile_pso) {
    if (!e || !e->cmd || !e->render_enc || !BS_TILE_PSO_ID_IS_VALID(tile_pso)) return;
    id<MTLRenderPipelineState> tpso = core_shader_copy_tile_pso(e->cmd->shader, tile_pso);
    if (!tpso) return;
    [e->render_enc setRenderPipelineState:tpso];
    [tpso release];
    e->bound_pso_id.raw       = 0ull;
    e->bound_pso_diag_slot    = 0u;
    e->bound_pso_diag_gen     = 0u;
    e->bound_pso_draw_id_slot = BS_CORE_SLOT_UNSET;
    e->pso_dirty              = 1u;
}

void core_cmd_enc_set_tile_threadgroup_mem(bs_core_cmd_enc_t *e, uint32_t len, uint32_t off,
                                           uint32_t idx) {
    if (!e || !e->render_enc || len == 0u) return;
    [e->render_enc setThreadgroupMemoryLength:(NSUInteger)len offset:(NSUInteger)off
                                      atIndex:(NSUInteger)idx];
}

void core_cmd_enc_dispatch_tile(bs_core_cmd_enc_t *e, uint32_t tw, uint32_t th) {
    if (!e || !e->render_enc || tw == 0u || th == 0u) return;
    id<MTL4ArgumentTable> at = e->arg_tables[e->cur_slot];
    if (at) [e->render_enc setArgumentTable:at atStages:MTLRenderStageTile];
    [e->render_enc dispatchThreadsPerTile:MTLSizeMake(tw, th, 1u)];
    e->pass_draw_count++;
}

int core_cmd_enc_get_tile_size(bs_core_cmd_enc_t *e, uint32_t *out_w, uint32_t *out_h) {
    if (!e || !e->render_enc || !out_w || !out_h) return BS_CORE_ERR_INVALID;
    *out_w = (uint32_t)e->render_enc.tileWidth;
    *out_h = (uint32_t)e->render_enc.tileHeight;
    return BS_CORE_OK;
}

void core_cmd_enc_set_vertex_amplification(bs_core_cmd_enc_t *e, uint32_t count,
                                           const bs_core_vtx_amp_view_mapping_t *mappings) {
    if (!e || !e->render_enc || count == 0u || count > 16u) return;
    if (mappings) {
        MTLVertexAmplificationViewMapping vm[16];
        for (uint32_t i = 0u; i < count; i++) {
            vm[i].viewportArrayIndexOffset     = mappings[i].viewport_offset;
            vm[i].renderTargetArrayIndexOffset = mappings[i].rt_array_offset;
        }
        [e->render_enc setVertexAmplificationCount:(NSUInteger)count viewMappings:vm];
    } else {
        [e->render_enc setVertexAmplificationCount:(NSUInteger)count viewMappings:NULL];
    }
    e->receipts.applied_state_mask |= BS_CORE_REC_STATE_AMP;
}

void core_cmd_enc_set_color_attachment_map(bs_core_cmd_enc_t *e, uint32_t count,
                                           const uint8_t *logical_to_physical) {
    if (!e) return;
    if (__builtin_expect(!e->render_enc, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_DROP_NO_PASS, 0u, 0u, 0u, __func__);
        return;
    }
    if (__builtin_expect(!e->pass_supports_color_map || !e->reusable_color_map, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_MALFORMED_STATE,
                            e->pass_key.diag_color_slot, e->pass_key.diag_color_gen,
                            BS_CORE_MALF_DETAIL(BS_CORE_MALF_COLOR_MAP, 0x100u), __func__);
        return;
    }
    if (count == 0u || !logical_to_physical) {
        [e->render_enc setColorAttachmentMap:nil];
        e->color_map_valid = 0u;
        for (uint32_t i = 0u; i < BS_CORE_MAX_COLOR_ATTS; i++) e->color_map[i] = (uint8_t)i;
        e->receipts.applied_state_mask |= BS_CORE_REC_STATE_COLOR_MAP;
        return;
    }
    if (__builtin_expect(count > BS_CORE_MAX_COLOR_ATTS, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_MALFORMED_STATE,
                            e->pass_key.diag_color_slot, e->pass_key.diag_color_gen,
                            BS_CORE_MALF_DETAIL(BS_CORE_MALF_COLOR_MAP, 0x200u | (count & 0xFFu)),
                            __func__);
        return;
    }
    uint8_t used_phys = 0u;
    for (uint32_t i = 0u; i < count; i++) {
        uint8_t p = logical_to_physical[i];
        if (p == BS_CORE_COLOR_MAP_UNUSED) continue;
        if (__builtin_expect(p >= BS_CORE_MAX_COLOR_ATTS, 0)) {
            uint32_t code = 0x400u | ((i & 0xFu) << 12) | (uint32_t)p;
            core_cmd_enc_report(e, BS_CORE_CONTRACT_MALFORMED_STATE,
                                e->pass_key.diag_color_slot, e->pass_key.diag_color_gen,
                                BS_CORE_MALF_DETAIL(BS_CORE_MALF_COLOR_MAP, code), __func__);
            return;
        }
        uint8_t bit = (uint8_t)(1u << p);
        if (__builtin_expect((used_phys & bit) != 0u, 0)) {
            uint32_t code = 0x500u | ((i & 0xFu) << 12) | (uint32_t)p;
            core_cmd_enc_report(e, BS_CORE_CONTRACT_MALFORMED_STATE,
                                e->pass_key.diag_color_slot, e->pass_key.diag_color_gen,
                                BS_CORE_MALF_DETAIL(BS_CORE_MALF_COLOR_MAP, code), __func__);
            return;
        }
        used_phys |= bit;
    }
    [e->reusable_color_map reset];
    uint32_t next_free = 0u;
    for (uint32_t i = 0u; i < BS_CORE_MAX_COLOR_ATTS; i++) {
        uint8_t req = (i < count) ? logical_to_physical[i] : BS_CORE_COLOR_MAP_UNUSED;
        e->color_map[i] = req;
        uint8_t mtl_phys;
        if (req != BS_CORE_COLOR_MAP_UNUSED) {
            mtl_phys = req;
        } else {
            while (next_free < BS_CORE_MAX_COLOR_ATTS &&
                   (used_phys & (uint8_t)(1u << next_free)) != 0u) {
                next_free++;
            }
            mtl_phys = (uint8_t)((next_free < BS_CORE_MAX_COLOR_ATTS) ? next_free : i);
            if (next_free < BS_CORE_MAX_COLOR_ATTS) used_phys |= (uint8_t)(1u << next_free);
        }
        [e->reusable_color_map setPhysicalIndex:(NSUInteger)mtl_phys
                                forLogicalIndex:(NSUInteger)i];
    }
    [e->render_enc setColorAttachmentMap:e->reusable_color_map];
    e->color_map_valid = 1u;
    e->receipts.applied_state_mask |= BS_CORE_REC_STATE_COLOR_MAP;
}

/* ============================================================================
 * Viewport, Scissor, Cull/Winding & Dynamic Raster State
 * ============================================================================ */

static uint32_t cmd_pack_bad_viewport_detail(const bs_core_viewport_scissor_t *p) {
    uint32_t fl = 0u;
    if (!isfinite(p->vp_x) || !isfinite(p->vp_y) || !isfinite(p->vp_w) || !isfinite(p->vp_h) ||
        !isfinite(p->vp_znear) || !isfinite(p->vp_zfar)) {
        fl |= 0x01u;
    }
    if (isfinite(p->vp_w) && p->vp_w <= 0.0f) fl |= 0x02u;
    if (isfinite(p->vp_h) && p->vp_h <= 0.0f) fl |= 0x04u;
    if (isfinite(p->vp_znear) && (p->vp_znear < 0.0f || p->vp_znear > 1.0f)) fl |= 0x08u;
    if (isfinite(p->vp_zfar)  && (p->vp_zfar  < 0.0f || p->vp_zfar  > 1.0f)) fl |= 0x10u;

    uint32_t a10 = 0u, b10 = 0u, signs = 0u;
    if ((fl & 0x06u) != 0u) {
        if (isfinite(p->vp_w)) {
            if (p->vp_w < 0.0f) signs |= 0x20u;
            float aw = (p->vp_w < 0.0f) ? -p->vp_w : p->vp_w;
            a10 = (aw > 1023.0f) ? 1023u : (uint32_t)aw;
        }
        if (isfinite(p->vp_h)) {
            if (p->vp_h < 0.0f) signs |= 0x40u;
            float ah = (p->vp_h < 0.0f) ? -p->vp_h : p->vp_h;
            b10 = (ah > 1023.0f) ? 1023u : (uint32_t)ah;
        }
    } else if ((fl & 0x18u) != 0u) {
        int zn = isfinite(p->vp_znear) ? (int)(p->vp_znear * 100.0f) : 0;
        int zf = isfinite(p->vp_zfar)  ? (int)(p->vp_zfar  * 100.0f) : 0;
        if (zn < -511) zn = -511; else if (zn > 511) zn = 511;
        if (zf < -511) zf = -511; else if (zf > 511) zf = 511;
        a10 = (uint32_t)(zn + 512) & 0x3FFu;
        b10 = (uint32_t)(zf + 512) & 0x3FFu;
    }
    return BS_CORE_MALF_DETAIL(BS_CORE_MALF_VIEWPORT, fl | signs | (a10 << 8) | (b10 << 18));
}

static void cmd_apply_cull_winding(bs_core_cmd_enc_t *e, uint32_t cull_mode, uint32_t winding) {
    if (!e->bound_cull_valid || e->bound_cull != cull_mode) {
        MTLCullMode cm = (cull_mode == BS_CORE_CULL_FRONT) ? MTLCullModeFront
                       : (cull_mode == BS_CORE_CULL_BACK)  ? MTLCullModeBack : MTLCullModeNone;
        [e->render_enc setCullMode:cm];
        e->bound_cull = cull_mode;
    } else {
        e->enc_state_skips++;
    }
    if (!e->bound_cull_valid || e->bound_winding != winding) {
        [e->render_enc setFrontFacingWinding:(winding == BS_CORE_WINDING_CCW)
                                              ? MTLWindingCounterClockwise : MTLWindingClockwise];
        e->bound_winding = winding;
    } else {
        e->enc_state_skips++;
    }
    e->bound_cull_valid = 1u;
}

static int cmd_vp_is_bad(float x, float y, float w, float h, float zn, float zf) {
    return (!isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h) ||
            !isfinite(zn) || !isfinite(zf) || w <= 0.0f || h <= 0.0f ||
            zn < 0.0f || zn > 1.0f || zf < 0.0f || zf > 1.0f) ? 1 : 0;
}

void core_cmd_enc_set_viewport_scissor(bs_core_cmd_enc_t *e, const bs_core_viewport_scissor_t *p) {
    if (!e || !p || !e->render_enc) return;
    int bad_vp = cmd_vp_is_bad(p->vp_x, p->vp_y, p->vp_w, p->vp_h, p->vp_znear, p->vp_zfar);
    if (__builtin_expect(bad_vp, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_MALFORMED_STATE,
                            e->pass_key.diag_color_slot, e->pass_key.diag_color_gen,
                            cmd_pack_bad_viewport_detail(p), __func__);
    } else if (!e->bound_vp_valid ||
               e->bound_vp[0] != p->vp_x || e->bound_vp[1] != p->vp_y ||
               e->bound_vp[2] != p->vp_w || e->bound_vp[3] != p->vp_h ||
               e->bound_vp[4] != p->vp_znear || e->bound_vp[5] != p->vp_zfar) {
        MTLViewport vp = { p->vp_x, p->vp_y, p->vp_w, p->vp_h, p->vp_znear, p->vp_zfar };
        [e->render_enc setViewport:vp];
        e->bound_vp[0] = p->vp_x; e->bound_vp[1] = p->vp_y;
        e->bound_vp[2] = p->vp_w; e->bound_vp[3] = p->vp_h;
        e->bound_vp[4] = p->vp_znear; e->bound_vp[5] = p->vp_zfar;
        e->bound_vp_valid = 1u;
    } else {
        e->enc_state_skips++;
    }
    if (!bad_vp) e->receipts.applied_state_mask |= BS_CORE_REC_STATE_VP;
    e->receipts.applied_state_mask |= BS_CORE_REC_STATE_CULL;
    if (p->sc_w > 0u && p->sc_h > 0u) {
        if (!e->bound_sc_valid ||
            e->bound_sc[0] != p->sc_x || e->bound_sc[1] != p->sc_y ||
            e->bound_sc[2] != p->sc_w || e->bound_sc[3] != p->sc_h) {
            MTLScissorRect sc = { p->sc_x, p->sc_y, p->sc_w, p->sc_h };
            [e->render_enc setScissorRect:sc];
            e->bound_sc[0] = p->sc_x; e->bound_sc[1] = p->sc_y;
            e->bound_sc[2] = p->sc_w; e->bound_sc[3] = p->sc_h;
            e->bound_sc_valid = 1u;
        } else {
            e->enc_state_skips++;
        }
        e->receipts.applied_state_mask |= BS_CORE_REC_STATE_SCISSOR;
    }
    cmd_apply_cull_winding(e, p->cull_mode, p->winding);
}

void core_cmd_enc_set_viewports_scissors(bs_core_cmd_enc_t *e,
                                         const bs_core_viewports_scissors_t *p) {
    if (!e || !p || !e->render_enc) return;
    uint32_t vn = (p->vp_count > BS_CORE_MAX_VIEWPORTS) ? BS_CORE_MAX_VIEWPORTS : p->vp_count;
    uint32_t sn = (p->sc_count > BS_CORE_MAX_VIEWPORTS) ? BS_CORE_MAX_VIEWPORTS : p->sc_count;
    if (vn <= 1u && sn <= 1u) {
        bs_core_viewport_scissor_t s = {
            vn ? p->vps[0].x : 0.0f, vn ? p->vps[0].y : 0.0f,
            vn ? p->vps[0].w : 1.0f, vn ? p->vps[0].h : 1.0f,
            vn ? p->vps[0].znear : 0.0f, vn ? p->vps[0].zfar : 1.0f,
            sn ? p->scs[0].x : 0u, sn ? p->scs[0].y : 0u,
            sn ? p->scs[0].w : 0u, sn ? p->scs[0].h : 0u,
            p->cull_mode, p->winding
        };
        core_cmd_enc_set_viewport_scissor(e, &s);
        return;
    }
    if (vn > 0u) {
        MTLViewport mvps[BS_CORE_MAX_VIEWPORTS];
        int any_bad = 0;
        for (uint32_t i = 0u; i < vn; i++) {
            const bs_core_viewport_t *v = &p->vps[i];
            if (cmd_vp_is_bad(v->x, v->y, v->w, v->h, v->znear, v->zfar)) {
                any_bad = 1;
                mvps[i] = (MTLViewport){ 0.0, 0.0, 1.0, 1.0, 0.0, 1.0 };
            } else {
                mvps[i] = (MTLViewport){ v->x, v->y, v->w, v->h, v->znear, v->zfar };
            }
        }
        [e->render_enc setViewports:mvps count:vn];
        e->bound_vp_valid = 0u;
        if (!any_bad) e->receipts.applied_state_mask |= BS_CORE_REC_STATE_VP;
    }
    if (sn > 0u) {
        MTLScissorRect mscs[BS_CORE_MAX_VIEWPORTS];
        for (uint32_t i = 0u; i < sn; i++) {
            mscs[i] = (MTLScissorRect){ p->scs[i].x, p->scs[i].y, p->scs[i].w, p->scs[i].h };
        }
        [e->render_enc setScissorRects:mscs count:sn];
        e->bound_sc_valid = 0u;
        e->receipts.applied_state_mask |= BS_CORE_REC_STATE_SCISSOR;
    }
    e->receipts.applied_state_mask |= BS_CORE_REC_STATE_CULL;
    cmd_apply_cull_winding(e, p->cull_mode, p->winding);
}

static void cmd_raster_set_depth_bias(bs_core_cmd_enc_t *e, const bs_core_raster_state_t *p) {
    int bad_bias = (!isfinite(p->depth_bias) || !isfinite(p->slope_scale) ||
                    !isfinite(p->bias_clamp)) ? 1 : 0;
    if (__builtin_expect(bad_bias, 0)) {
        uint32_t bm = (!isfinite(p->depth_bias)  ? 1u : 0u) |
                      (!isfinite(p->slope_scale) ? 2u : 0u) |
                      (!isfinite(p->bias_clamp)  ? 4u : 0u);
        core_cmd_enc_report(e, BS_CORE_CONTRACT_MALFORMED_STATE,
                            e->pass_key.diag_color_slot, e->pass_key.diag_color_gen,
                            BS_CORE_MALF_DETAIL(BS_CORE_MALF_DEPTH_BIAS, bm), __func__);
        return;
    }
    if (!e->bound_bias_valid || e->bound_bias[0] != p->depth_bias ||
        e->bound_bias[1] != p->slope_scale || e->bound_bias[2] != p->bias_clamp) {
        [e->render_enc setDepthBias:p->depth_bias slopeScale:p->slope_scale clamp:p->bias_clamp];
        e->bound_bias[0] = p->depth_bias;
        e->bound_bias[1] = p->slope_scale;
        e->bound_bias[2] = p->bias_clamp;
        e->bound_bias_valid = 1u;
    } else {
        e->enc_state_skips++;
    }
    e->receipts.applied_state_mask |= BS_CORE_REC_STATE_DEPTH_BIAS;
}

static void cmd_raster_set_blend_color(bs_core_cmd_enc_t *e, const bs_core_raster_state_t *p) {
    int bad_blend = (!isfinite(p->blend_rgba[0]) || !isfinite(p->blend_rgba[1]) ||
                     !isfinite(p->blend_rgba[2]) || !isfinite(p->blend_rgba[3])) ? 1 : 0;
    if (__builtin_expect(bad_blend, 0)) {
        uint32_t cm = (!isfinite(p->blend_rgba[0]) ? 1u : 0u) |
                      (!isfinite(p->blend_rgba[1]) ? 2u : 0u) |
                      (!isfinite(p->blend_rgba[2]) ? 4u : 0u) |
                      (!isfinite(p->blend_rgba[3]) ? 8u : 0u);
        core_cmd_enc_report(e, BS_CORE_CONTRACT_MALFORMED_STATE,
                            e->pass_key.diag_color_slot, e->pass_key.diag_color_gen,
                            BS_CORE_MALF_DETAIL(BS_CORE_MALF_BLEND, cm), __func__);
        return;
    }
    if (!e->bound_blend_valid ||
        e->bound_blend[0] != p->blend_rgba[0] || e->bound_blend[1] != p->blend_rgba[1] ||
        e->bound_blend[2] != p->blend_rgba[2] || e->bound_blend[3] != p->blend_rgba[3]) {
        [e->render_enc setBlendColorRed:p->blend_rgba[0] green:p->blend_rgba[1]
                                   blue:p->blend_rgba[2] alpha:p->blend_rgba[3]];
        (void)bs_mem_copy(NULL, e->bound_blend, sizeof(e->bound_blend),
                          p->blend_rgba, sizeof(e->bound_blend));
        e->bound_blend_valid = 1u;
    } else {
        e->enc_state_skips++;
    }
    e->receipts.applied_state_mask |= BS_CORE_REC_STATE_BLEND_COLOR;
}

static void cmd_raster_set_depth_bounds(bs_core_cmd_enc_t *e, const bs_core_raster_state_t *p) {
    float mn = p->depth_bounds_min, mx = p->depth_bounds_max;
    uint32_t bad = (!isfinite(mn) ? 1u : 0u) | (!isfinite(mx) ? 2u : 0u);
    if (!bad) {
        if (mn < 0.0f || mn > 1.0f) bad |= 4u;
        if (mx < 0.0f || mx > 1.0f) bad |= 8u;
        if (mn > mx)                bad |= 16u;
    }
    if (__builtin_expect(bad != 0u, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_MALFORMED_STATE,
                            e->pass_key.diag_color_slot, e->pass_key.diag_color_gen,
                            BS_CORE_MALF_DETAIL(BS_CORE_MALF_DEPTH_BOUNDS, bad), __func__);
        return;
    }
    if (e->open_pass_sig.depth_fmt == 0u) {
        e->receipts.applied_state_mask |= BS_CORE_REC_STATE_DEPTH_BOUNDS;
        return;
    }
    if (!e->bound_dbounds_valid) {
        if (mn == 0.0f && mx == 1.0f) {
            e->bound_dbounds[0]    = 0.0f;
            e->bound_dbounds[1]    = 1.0f;
            e->bound_dbounds_valid = 1u;
            e->enc_state_skips++;
            e->receipts.applied_state_mask |= BS_CORE_REC_STATE_DEPTH_BOUNDS;
            return;
        }
    } else if (e->bound_dbounds[0] == mn && e->bound_dbounds[1] == mx) {
        e->enc_state_skips++;
        e->receipts.applied_state_mask |= BS_CORE_REC_STATE_DEPTH_BOUNDS;
        return;
    }
    [e->render_enc setDepthTestMinBound:mn maxBound:mx];
    e->bound_dbounds[0]    = mn;
    e->bound_dbounds[1]    = mx;
    e->bound_dbounds_valid = 1u;
    e->receipts.applied_state_mask |= BS_CORE_REC_STATE_DEPTH_BOUNDS;
}

void core_cmd_enc_set_raster_state(bs_core_cmd_enc_t *e, const bs_core_raster_state_t *p) {
    if (!e || !p || !e->render_enc) return;
    if (p->mask & BS_CORE_RASTER_DEPTH_BIAS_BIT) cmd_raster_set_depth_bias(e, p);
    if (p->mask & BS_CORE_RASTER_DEPTH_CLIP_BIT) {
        uint32_t v = p->depth_clip_clamp ? 1u : 0u;
        if (!e->bound_clip_valid || e->bound_clip != v) {
            [e->render_enc setDepthClipMode:(v ? MTLDepthClipModeClamp : MTLDepthClipModeClip)];
            e->bound_clip       = v;
            e->bound_clip_valid = 1u;
        } else {
            e->enc_state_skips++;
        }
        e->receipts.applied_state_mask |= BS_CORE_REC_STATE_DEPTH_CLIP;
    }
    if (p->mask & BS_CORE_RASTER_BLEND_COLOR_BIT) cmd_raster_set_blend_color(e, p);
    if (p->mask & BS_CORE_RASTER_FILL_MODE_BIT) {
        uint32_t v = p->fill_mode_lines ? 1u : 0u;
        if (!e->bound_fill_valid || e->bound_fill != v) {
            [e->render_enc setTriangleFillMode:(v ? MTLTriangleFillModeLines
                                                  : MTLTriangleFillModeFill)];
            e->bound_fill       = v;
            e->bound_fill_valid = 1u;
        } else {
            e->enc_state_skips++;
        }
        e->receipts.applied_state_mask |= BS_CORE_REC_STATE_FILL_MODE;
    }
    if (p->mask & BS_CORE_RASTER_DEPTH_BOUNDS_BIT) cmd_raster_set_depth_bounds(e, p);
}
