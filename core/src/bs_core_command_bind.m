/*
 * Blacksmith/core/src/bs_core_command_bind.m
 * Core Lane 4 (core_command), Layer 4.2: plain Objective-C (-std=c23 -fno-objc-arc)
 * Option A pipeline, depth-stencil, argument-table binding, inline bytes staging,
 * and Nibbler binding-contract / reflection-manifest validation.
 *
 * Strictly depends downward on bs_core_command_enc.m, bs_core_command_diag.c,
 * core_shader, core_resource, and bs_nibbler (zero bs_core_t, zero C++, zero ARC).
 */
#include "bs_core_command_internal.h"

void core_cmd_enc_check_manifest(bs_core_cmd_enc_t *enc,
                                 const bs_core_pso_manifest_t *mf,
                                 uint32_t pso_slot, uint32_t pso_gen,
                                 const char *op) {
    if (__builtin_expect(!enc || !core_cmd_nibbler_capture_on(enc->cmd) || !mf || !mf->valid, 0)) {
        return;
    }
    uint32_t s   = enc->cur_slot;
    uint32_t nch = (enc->tex_chunk_count < CORE_SH_MANIFEST_TEX_CHUNKS)
                       ? enc->tex_chunk_count : CORE_SH_MANIFEST_TEX_CHUNKS;
    const bs_nibble128_t  *b_tk = &CMD_AT_TEX_CHUNK(enc->at_tex_nibble, enc, s, 0u);
    const bs_nibble2b64_t *b_dt = &CMD_AT_TEX_CHUNK(enc->at_tex_dtype, enc, s, 0u);
    uint32_t buf_v = CMD_AT_BUF_WORD(enc->at_buf_valid, enc, s, 0u) |
                     CMD_AT_BUF_WORD(enc->at_ext_buf_valid, enc, s, 0u);
    uint32_t buf_r = CMD_AT_BUF_WORD(enc->at_buf_real_mask, enc, s, 0u);
    uint32_t smp_v = CMD_AT_SMP_WORD(enc->at_smp_valid, enc, s, 0u);
    uint32_t miss_buf = mf->req_buf_mask & ~buf_v;
    uint32_t miss_smp = (uint32_t)(mf->req_smp_mask & ~smp_v);
    uint32_t req_any  = mf->req_buf_mask;
    uint32_t real_any = mf->req_buf_mask & buf_r;
    uint32_t miss_tex_any = 0u;
    uint64_t diff_any = 0ull;
    for (uint32_t c = 0u; c < nch; c++) {
        uint32_t tv = CMD_AT_TEX_CHUNK(enc->at_tex_valid, enc, s, c);
        uint32_t tr = CMD_AT_TEX_CHUNK(enc->at_tex_real_mask, enc, s, c);
        req_any      |= mf->req_tex_mask[c];
        real_any     |= (mf->req_tex_mask[c] & tr);
        miss_tex_any |= (mf->req_tex_mask[c] & ~tv);
        diff_any |= (b_tk[c].val[0] ^ mf->req_tk[c].val[0]) & mf->req_tk[c].mask[0] & b_tk[c].mask[0];
        diff_any |= (b_tk[c].val[1] ^ mf->req_tk[c].val[1]) & mf->req_tk[c].mask[1] & b_tk[c].mask[1];
        diff_any |= (b_dt[c].val    ^ mf->req_dt[c].val)    & mf->req_dt[c].mask    & b_dt[c].mask;
    }
    int all_guard = (req_any != 0u && miss_buf == 0u && miss_tex_any == 0u && real_any == 0u) ? 1 : 0;
    if (__builtin_expect(diff_any != 0ull || (miss_buf | miss_tex_any | miss_smp) != 0u ||
                         all_guard, 0)) {
        core_cmd_manifest_diff_t df;
        (void)bs_mem_zero(NULL, &df, sizeof(df));
        df.bound_tk      = b_tk;
        df.bound_dt      = b_dt;
        df.tex_chunks    = nch;
        df.miss_buf_mask = miss_buf;
        df.miss_smp_mask = miss_smp;
        df.all_guard     = all_guard;
        for (uint32_t c = 0u; c < nch; c++) {
            uint32_t tv = CMD_AT_TEX_CHUNK(enc->at_tex_valid, enc, s, c);
            df.tex_mismatch[c]   = bs_nibble128_mismatch_mask(&b_tk[c], &mf->req_tk[c]);
            df.dtype_mismatch[c] = bs_nibble2b64_mismatch_mask(&b_dt[c], &mf->req_dt[c]);
            df.miss_tex[c]       = mf->req_tex_mask[c] & ~tv;
        }
        core_cmd_diag_report_manifest_fail(enc->cmd->nibbler, &enc->receipts.contract_violations,
                                           mf, &df, pso_slot, pso_gen, op);
    }
}

void core_cmd_enc_set_pso(bs_core_cmd_enc_t *e, const bs_core_cmd_set_pso_ids_t *ids) {
    if (!e || !ids) return;
    uint32_t dslot = ids->diag_slot ? ids->diag_slot : CORE_CMD_ID_SLOT(ids->pso_id.raw);
    uint32_t dgen  = ids->diag_gen  ? ids->diag_gen  : CORE_CMD_ID_PSO_GEN(ids->pso_id.raw);
    if (__builtin_expect(!e->render_enc, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_DROP_NO_PASS, dslot, dgen, 0u, __func__);
        return;
    }
    if (__builtin_expect(ids->diag_oob || (!BS_PSO_ID_IS_VALID(ids->pso_id) && ids->diag_slot == 0u), 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_OOB_BINDING, dslot, dgen, 0u, __func__);
        return;
    }
    if (BS_PSO_ID_IS_VALID(ids->pso_id) && ids->pso_id.raw == e->bound_pso_id.raw && !e->pso_dirty) {
        e->enc_state_skips++;
        return;
    }
    e->pending_pso_id        = ids->pso_id;
    e->pending_standin_id    = ids->standin_id;
    e->pending_pso_diag_slot = dslot;
    e->pending_pso_diag_gen  = dgen;
    e->pso_dirty             = 1u;
}

void core_cmd_enc_set_ds(bs_core_cmd_enc_t *e, const bs_core_cmd_set_ds_ids_t *ids) {
    if (!e || !ids || !e->cmd) return;
    uint32_t dslot = ids->diag_slot ? ids->diag_slot : CORE_CMD_ID_SLOT(ids->ds_id.raw);
    uint32_t dgen  = ids->diag_gen  ? ids->diag_gen  : CORE_CMD_ID_GEN(ids->ds_id.raw);
    if (__builtin_expect(!e->render_enc, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_DROP_NO_PASS, dslot, dgen, 0u, __func__);
        return;
    }
    uint32_t aspect_mask = (e->open_pass_sig.depth_fmt   != 0u ? 1u : 0u) |
                           (e->open_pass_sig.stencil_fmt != 0u ? 2u : 0u);
    if (aspect_mask == 0u) return;
    if (ids->diag_oob) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_OOB_BINDING, dslot, dgen, 0u, __func__);
    } else if (BS_DS_ID_IS_VALID(ids->ds_id) || ids->diag_slot > 0u) {
        if (!BS_DS_ID_IS_VALID(ids->ds_id) || ids->ds_id.raw != e->bound_ds_id.raw) {
            id<MTLDepthStencilState> ds = BS_DS_ID_IS_VALID(ids->ds_id)
                                              ? core_shader_copy_ds(e->cmd->shader, ids->ds_id, aspect_mask)
                                              : nil;
            if (ds) {
                [e->render_enc setDepthStencilState:ds];
                [ds release];
                e->bound_ds_id = ids->ds_id;
                e->receipts.applied_state_mask |= BS_CORE_REC_STATE_DS;
            } else {
                core_cmd_enc_report(e, BS_CORE_CONTRACT_STALE_RES, dslot, dgen, 0u, __func__);
            }
        } else {
            e->enc_state_skips++;
        }
    }
    if (!e->bound_stencil_valid || e->bound_stencil_ref != ids->stencil_ref) {
        if (ids->stencil_ref & 0x10000u) {
            [e->render_enc setStencilFrontReferenceValue:(ids->stencil_ref & 0xFFu)
                                      backReferenceValue:((ids->stencil_ref >> 8) & 0xFFu)];
        } else {
            [e->render_enc setStencilReferenceValue:(ids->stencil_ref & 0xFFu)];
        }
        e->bound_stencil_ref   = ids->stencil_ref;
        e->bound_stencil_valid = 1u;
        e->receipts.applied_state_mask |= BS_CORE_REC_STATE_STENCIL_REF;
    } else {
        e->enc_state_skips++;
    }
}

static void cmd_bind_resource_at_buf(bs_core_cmd_enc_t *e, uint32_t binding_index,
                                     MTLResourceID rid) {
    uint32_t s   = e->cur_slot;
    uint32_t w   = binding_index >> 5;
    uint32_t bit = 1u << (binding_index & 31u);
    [e->arg_tables[s] setResource:rid atBufferIndex:binding_index];
    CMD_AT_BUF_WORD(e->at_buf_valid, e, s, w)       &= ~bit;
    CMD_AT_BUF_WORD(e->at_buf_inline_mask, e, s, w) &= ~bit;
    CMD_AT_BUF_WORD(e->at_ext_buf_valid, e, s, w)   |= bit;
    CMD_AT_BUF_WORD(e->at_buf_real_mask, e, s, w)   |= bit;
    e->arg_table_dirty |= (CORE_CMD_DIRTY_ARGS | CORE_CMD_DIRTY_MANIFEST);
}

static void cmd_bind_set_ext_arg(bs_core_cmd_enc_t *e, const bs_core_cmd_arg_ids_t *arg) {
    bs_core_cmd_t *cmd = e->cmd;
    uint32_t dslot = arg->diag_slot ? arg->diag_slot : CORE_CMD_ID_SLOT(arg->handle_raw);
    uint32_t dgen  = arg->diag_gen  ? arg->diag_gen  : CORE_CMD_ID_GEN(arg->handle_raw);
    if (arg->binding_index >= e->max_arg_buf_binds || arg->diag_oob) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_OOB_BINDING, dslot, dgen,
                            arg->binding_index, __func__);
        return;
    }
    if (arg->handle_raw == 0ull && arg->diag_slot == 0u) {
        if (arg->arg_kind == BS_CORE_ARG_ACCEL_STRUCT) {
            MTLResourceID zero_rid = { 0ull };
            cmd_bind_resource_at_buf(e, arg->binding_index, zero_rid);
        }
        return;
    }
    switch (arg->arg_kind) {
        case BS_CORE_ARG_VIS_FUNC_TABLE: {
            bs_vft_id vid = { arg->handle_raw };
            id<MTLVisibleFunctionTable> vft = BS_VFT_ID_IS_VALID(vid)
                                                  ? core_shader_copy_vft(cmd->shader, vid) : nil;
            if (vft) {
                cmd_bind_resource_at_buf(e, arg->binding_index, vft.gpuResourceID);
                [vft release];
            } else {
                core_cmd_enc_report(e, BS_CORE_CONTRACT_STALE_RES, dslot, dgen,
                                    arg->binding_index, __func__);
            }
            break;
        }
        case BS_CORE_ARG_ACCEL_STRUCT: {
            bs_as_id aid = { arg->handle_raw };
            id<MTLAccelerationStructure> as = BS_AS_ID_IS_VALID(aid)
                                                  ? core_resource_copy_as(cmd->res, aid) : nil;
            if (as) {
                cmd_bind_resource_at_buf(e, arg->binding_index, as.gpuResourceID);
                [as release];
            } else {
                core_cmd_enc_report(e, BS_CORE_CONTRACT_STALE_RES, dslot, dgen,
                                    arg->binding_index, __func__);
            }
            break;
        }
        case BS_CORE_ARG_ISECT_FUNC_TABLE: {
            bs_ift_id iid = { arg->handle_raw };
            id<MTLIntersectionFunctionTable> ift = BS_IFT_ID_IS_VALID(iid)
                                                       ? core_shader_copy_ift(cmd->shader, iid)
                                                       : nil;
            if (ift) {
                cmd_bind_resource_at_buf(e, arg->binding_index, ift.gpuResourceID);
                [ift release];
            } else {
                core_cmd_enc_report(e, BS_CORE_CONTRACT_STALE_RES, dslot, dgen,
                                    arg->binding_index, __func__);
            }
            break;
        }
        case BS_CORE_ARG_TENSOR: {
            bs_tensor_id tid = { arg->handle_raw };
            id<MTLTensor> t = BS_TENSOR_ID_IS_VALID(tid)
                                  ? core_resource_copy_tensor(cmd->res, tid) : nil;
            if (t) {
                cmd_bind_resource_at_buf(e, arg->binding_index, t.gpuResourceID);
                [t release];
            } else {
                core_cmd_enc_report(e, BS_CORE_CONTRACT_STALE_RES, dslot, dgen,
                                    arg->binding_index, __func__);
            }
            break;
        }
        default:
            core_cmd_enc_report(e, BS_CORE_CONTRACT_OOB_BINDING, dslot, dgen,
                                arg->arg_kind, __func__);
            break;
    }
}

static void cmd_bind_set_buf_arg(bs_core_cmd_enc_t *e, const bs_core_cmd_arg_ids_t *arg) {
    bs_core_cmd_t *cmd = e->cmd;
    uint32_t dslot = arg->diag_slot ? arg->diag_slot : CORE_CMD_ID_SLOT(arg->handle_raw);
    uint32_t dgen  = arg->diag_gen  ? arg->diag_gen  : CORE_CMD_ID_GEN(arg->handle_raw);
    if (__builtin_expect(arg->binding_index >= e->max_arg_buf_binds, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_OOB_BINDING, dslot, dgen,
                            arg->binding_index, __func__);
        return;
    }
    uint64_t addr = 0ull;
    int is_real   = 0;
    bs_buf_id bid = { arg->handle_raw };
    if (arg->diag_oob) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_OOB_BINDING, dslot, dgen,
                            arg->binding_index, __func__);
        addr = core_cmd_enc_guard_addr(e);
    } else if (BS_BUF_ID_IS_VALID(bid) || arg->diag_slot > 0u) {
        bs_core_res_meta_t m;
        if (__builtin_expect(BS_BUF_ID_IS_VALID(bid) &&
                             bs_core_memory_get_contract_v1()->get_buf_meta(cmd->res, bid, &m) &&
                             m.gpu_id != 0ull, 1)) {
            addr    = m.gpu_id + (uint64_t)arg->byte_offset;
            is_real = 1;
            if (__builtin_expect(core_cmd_nibbler_capture_on(cmd) &&
                                 !(m.res_flags & BS_CORE_RF_RESIDENT), 0)) {
                core_cmd_enc_report(e, BS_CORE_CONTRACT_STORAGE_MISUSE,
                                    dslot, dgen, (3u << 24) | (dslot & 0xFFFFFFu), __func__);
            }
        } else {
            core_cmd_enc_report(e, BS_CORE_CONTRACT_STALE_BUF, dslot, dgen,
                                arg->binding_index, __func__);
            addr = core_cmd_enc_guard_addr(e);
        }
    } else {
        addr = core_cmd_enc_guard_addr(e);
    }
    uint32_t s         = e->cur_slot;
    uint32_t w         = arg->binding_index >> 5;
    uint32_t bit       = 1u << (arg->binding_index & 31u);
    uint32_t prev_real = (CMD_AT_BUF_WORD(e->at_buf_real_mask, e, s, w) & bit) ? 1u : 0u;
    if (is_real) CMD_AT_BUF_WORD(e->at_buf_real_mask, e, s, w) |= bit;
    else         CMD_AT_BUF_WORD(e->at_buf_real_mask, e, s, w) &= ~bit;
    if (!core_cmd_enc_bind_buf_addr(e, arg->binding_index, addr, 1) &&
        prev_real != (uint32_t)is_real) {
        e->arg_table_dirty |= CORE_CMD_DIRTY_MANIFEST;
    }
}

static void cmd_bind_check_tex_contract(bs_core_cmd_enc_t *e, bs_tex_id tid,
                                        const bs_core_cmd_arg_ids_t *arg,
                                        uint8_t flags, uint32_t parent_slot) {
    bs_core_cmd_t *cmd = e->cmd;
    uint32_t dslot = arg->diag_slot ? arg->diag_slot : CORE_CMD_ID_SLOT(tid.raw);
    uint32_t dgen  = arg->diag_gen  ? arg->diag_gen  : CORE_CMD_ID_GEN(tid.raw);
    if (!core_resource_tex_is_written(cmd->res, flags, parent_slot)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_UNINIT_RESOURCE, dslot, dgen,
                            arg->binding_index, __func__);
    }
    if (!(flags & BS_CORE_RF_RESIDENT)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_STORAGE_MISUSE, dslot, dgen,
                            (3u << 24) | (dslot & 0xFFFFFFu), __func__);
    }
    uint32_t opt_slot = CORE_CMD_ID_SLOT(tid.raw);
    for (uint32_t i = 0u; i < e->last_written_tex_cnt; i++) {
        uint32_t ws = e->last_written_tex[i];
        if (ws == opt_slot || (parent_slot > 0u && ws == parent_slot)) {
            uint32_t rstage = e->render_enc ? 1u : 2u;
            uint32_t det    = ((uint32_t)e->last_written_stage << 24) |
                              (rstage << 16) | (arg->binding_index & 0xFFFFu);
            core_cmd_enc_report(e, BS_CORE_CONTRACT_UNSYNCED_HAZARD, dslot, dgen, det, __func__);
            break;
        }
    }
}

static void cmd_bind_set_tex_arg(bs_core_cmd_enc_t *e, const bs_core_cmd_arg_ids_t *arg) {
    bs_core_cmd_t *cmd = e->cmd;
    uint32_t dslot = arg->diag_slot ? arg->diag_slot : CORE_CMD_ID_SLOT(arg->handle_raw);
    uint32_t dgen  = arg->diag_gen  ? arg->diag_gen  : CORE_CMD_ID_GEN(arg->handle_raw);
    if (__builtin_expect(arg->binding_index >= e->max_arg_tex_binds, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_OOB_BINDING, dslot, dgen,
                            arg->binding_index, __func__);
        return;
    }
    uint32_t s  = e->cur_slot;
    uint32_t ep = __atomic_load_n(&cmd->tex_bind_epoch, __ATOMIC_ACQUIRE);
    if (__builtin_expect(ep != e->at_tex_epoch_seen, 0)) {
        for (uint32_t i = 0u; i < CORE_CMD_MAX_IN_FLIGHT; i++) {
            for (uint32_t c = 0u; c < e->tex_chunk_count; c++) {
                CMD_AT_TEX_CHUNK(e->at_tex_valid, e, i, c)     = 0u;
                CMD_AT_TEX_CHUNK(e->at_tex_real_mask, e, i, c) = 0u;
                bs_nibble128_reset(&CMD_AT_TEX_CHUNK(e->at_tex_nibble, e, i, c));
                bs_nibble2b64_reset(&CMD_AT_TEX_CHUNK(e->at_tex_dtype, e, i, c));
            }
        }
        e->at_tex_epoch_seen = ep;
    }
    uint64_t rid_val = core_resource_placeholder_tex_rid(cmd->res);
    uint8_t  tk      = BS_CORE_TK_NONE;
    uint8_t  dt      = BS_CORE_DT_ANY;
    int      is_real = 0;
    bs_tex_id tid    = { arg->handle_raw };
    if (arg->diag_oob) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_OOB_BINDING, dslot, dgen,
                            arg->binding_index, __func__);
    } else if (BS_TEX_ID_IS_VALID(tid) || arg->diag_slot > 0u) {
        bs_core_res_meta_t m;
        int found = (BS_TEX_ID_IS_VALID(tid) &&
                     bs_core_memory_get_contract_v1()->get_tex_meta(cmd->res, tid, &m)) ? 1 : 0;
        if (__builtin_expect(found && m.gpu_id != 0ull, 1)) {
            rid_val = m.gpu_id;
            tk      = m.tex_kind;
            dt      = m.tex_dtype;
            is_real = 1;
            core_resource_tex_mark_shader_write(cmd->res, tid, m.res_flags);
            if (__builtin_expect(core_cmd_nibbler_capture_on(cmd), 0)) {
                cmd_bind_check_tex_contract(e, tid, arg, m.res_flags, m.parent_slot);
            }
        } else if (found && (m.res_flags & BS_CORE_RF_MEMORYLESS)) {
            core_cmd_enc_report(e, BS_CORE_CONTRACT_STORAGE_MISUSE, dslot, dgen,
                                (2u << 24) | (dslot & 0xFFFFFFu), __func__);
        } else {
            core_cmd_enc_report(e, BS_CORE_CONTRACT_STALE_TEX, dslot, dgen,
                                arg->binding_index, __func__);
        }
    }
    uint32_t ch        = arg->binding_index >> 5;
    uint32_t lo        = arg->binding_index & 31u;
    uint32_t bit       = 1u << lo;
    uint32_t want_real = is_real ? bit : 0u;
    uint64_t *trow     = CMD_AT_TEX_ROW(e, s);
    bs_nibble128_t  *tnib = &CMD_AT_TEX_CHUNK(e->at_tex_nibble, e, s, ch);
    bs_nibble2b64_t *tdty = &CMD_AT_TEX_CHUNK(e->at_tex_dtype, e, s, ch);
    if ((CMD_AT_TEX_CHUNK(e->at_tex_valid, e, s, ch) & bit) && trow[arg->binding_index] == rid_val &&
        (CMD_AT_TEX_CHUNK(e->at_tex_real_mask, e, s, ch) & bit) == want_real &&
        bs_nibble128_get(tnib, lo) == tk &&
        bs_nibble2b64_get(tdty, lo) == dt) {
        e->enc_arg_skips++;
        return;
    }
    MTLResourceID rid;
    rid._impl = rid_val;
    [e->arg_tables[s] setTexture:rid atIndex:arg->binding_index];
    e->enc_arg_writes++;
    trow[arg->binding_index] = rid_val;
    CMD_AT_TEX_CHUNK(e->at_tex_valid, e, s, ch) |= bit;
    if (is_real) CMD_AT_TEX_CHUNK(e->at_tex_real_mask, e, s, ch) |= bit;
    else         CMD_AT_TEX_CHUNK(e->at_tex_real_mask, e, s, ch) &= ~bit;
    bs_nibble128_set(tnib, lo, tk);
    bs_nibble2b64_set(tdty, lo, dt);
    e->arg_table_dirty |= (CORE_CMD_DIRTY_ARGS | CORE_CMD_DIRTY_MANIFEST);
}

static void cmd_bind_set_smp_arg(bs_core_cmd_enc_t *e, const bs_core_cmd_arg_ids_t *arg) {
    bs_core_cmd_t *cmd = e->cmd;
    uint32_t dslot = arg->diag_slot ? arg->diag_slot : CORE_CMD_ID_SLOT(arg->handle_raw);
    uint32_t dgen  = arg->diag_gen  ? arg->diag_gen  : CORE_CMD_ID_GEN(arg->handle_raw);
    if (__builtin_expect(arg->binding_index >= e->max_arg_smp_binds, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_OOB_BINDING, dslot, dgen,
                            arg->binding_index, __func__);
        return;
    }
    uint32_t s       = e->cur_slot;
    uint64_t rid_val = core_resource_default_sampler_rid(cmd->res);
    bs_smp_id sid    = { arg->handle_raw };
    if (arg->diag_oob) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_OOB_BINDING, dslot, dgen,
                            arg->binding_index, __func__);
    } else if (BS_SMP_ID_IS_VALID(sid) || arg->diag_slot > 0u) {
        bs_core_res_meta_t m;
        if (__builtin_expect(BS_SMP_ID_IS_VALID(sid) &&
                             bs_core_resource_get_contract_v1()->get_smp_meta(cmd->res, sid, &m) &&
                             m.gpu_id != 0ull, 1)) {
            rid_val = m.gpu_id;
        } else {
            core_cmd_enc_report(e, BS_CORE_CONTRACT_STALE_SMP, dslot, dgen,
                                arg->binding_index, __func__);
        }
    }
    uint32_t sw    = arg->binding_index >> 5;
    uint32_t bit   = 1u << (arg->binding_index & 31u);
    uint64_t *srow = CMD_AT_SMP_ROW(e, s);
    if ((CMD_AT_SMP_WORD(e->at_smp_valid, e, s, sw) & bit) && srow[arg->binding_index] == rid_val) {
        e->enc_arg_skips++;
        return;
    }
    MTLResourceID rid;
    rid._impl = rid_val;
    [e->arg_tables[s] setSamplerState:rid atIndex:arg->binding_index];
    e->enc_arg_writes++;
    srow[arg->binding_index] = rid_val;
    CMD_AT_SMP_WORD(e->at_smp_valid, e, s, sw) |= bit;
    e->arg_table_dirty |= (CORE_CMD_DIRTY_ARGS | CORE_CMD_DIRTY_MANIFEST);
}

static void cmd_bind_set_bindless_arg(bs_core_cmd_enc_t *e, const bs_core_cmd_arg_ids_t *arg) {
    bs_core_cmd_t *cmd = e->cmd;
    if (__builtin_expect(arg->binding_index >= e->max_arg_buf_binds || arg->diag_oob, 0)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_OOB_BINDING, arg->diag_slot, arg->diag_gen,
                            arg->binding_index, __func__);
        return;
    }
    if (!cmd->res || !core_resource_bindless_is_active(cmd->res)) return;
    uint64_t baddr = core_resource_bindless_addr(cmd->res);
    if (baddr == 0ull) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_STALE_BUF, 0u, 0u, arg->binding_index, __func__);
        return;
    }
    uint32_t s         = e->cur_slot;
    uint32_t w         = arg->binding_index >> 5;
    uint32_t bit       = 1u << (arg->binding_index & 31u);
    uint32_t prev_real = (CMD_AT_BUF_WORD(e->at_buf_real_mask, e, s, w) & bit) ? 1u : 0u;
    CMD_AT_BUF_WORD(e->at_buf_real_mask, e, s, w) |= bit;
    if (!core_cmd_enc_bind_buf_addr(e, arg->binding_index, baddr, 1) && !prev_real) {
        e->arg_table_dirty |= CORE_CMD_DIRTY_MANIFEST;
    }
}

void core_cmd_enc_set_arg(bs_core_cmd_enc_t *e, const bs_core_cmd_arg_ids_t *arg) {
    if (!e || !arg || !e->cmd) return;
    switch (arg->arg_kind) {
        case BS_CORE_ARG_BUFFER:       cmd_bind_set_buf_arg(e, arg); break;
        case BS_CORE_ARG_TEXTURE:      cmd_bind_set_tex_arg(e, arg); break;
        case BS_CORE_ARG_SAMPLER:      cmd_bind_set_smp_arg(e, arg); break;
        case BS_CORE_ARG_BINDLESS_TEX: cmd_bind_set_bindless_arg(e, arg); break;
        default:                       cmd_bind_set_ext_arg(e, arg); break;
    }
}

void core_cmd_enc_set_inline_bytes(bs_core_cmd_enc_t *e, uint32_t binding_index,
                                   const void *data, uint32_t byte_len) {
    if (!e || !data || byte_len == 0u || binding_index >= e->max_arg_buf_binds) {
        if (e) {
            uint32_t code = (binding_index >= e->max_arg_buf_binds)
                                ? BS_CORE_CONTRACT_OOB_BINDING
                                : BS_CORE_CONTRACT_MALFORMED_STATE;
            uint32_t det  = (binding_index >= e->max_arg_buf_binds)
                                ? binding_index
                                : BS_CORE_MALF_DETAIL(BS_CORE_MALF_INLINE_MT, binding_index);
            core_cmd_enc_report(e, code, 0u, 0u, det, __func__);
        }
        return;
    }
    core_cmd_enc_ensure_cmdbuf(e);
    if (!e->cmdbuf_open) return;
    core_res_staging_slice_t sl;
    (void)bs_mem_zero(NULL, &sl, sizeof(sl));
    if (!core_resource_mem_lane_alloc_inline(e->mem_lane, e->cur_slot, data, byte_len, &sl)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_ARGBUF_OOB, 0u, 0u, byte_len, __func__);
        return;
    }
    uint32_t s   = e->cur_slot;
    uint32_t w   = binding_index >> 5;
    uint32_t bit = 1u << (binding_index & 31u);
    CMD_AT_BUF_WORD(e->at_buf_real_mask, e, s, w) |= bit;
    e->receipts.bytes_uploaded                    += (uint64_t)byte_len;
    (void)core_cmd_enc_bind_buf_addr(e, binding_index, sl.gpu_addr, 1);
    CMD_AT_BUF_WORD(e->at_buf_inline_mask, e, s, w) |= bit;
}
