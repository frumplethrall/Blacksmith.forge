/*
 * Blacksmith/core/tests/core_test_harness.c
 * Shared pure-C23 Option A Core-lane GPU test harness for core/tests/ suites.
 */
#include "core_test_harness.h"

int core_test_init(core_test_ctx_t *tc, const bs_core_create_info_t *cfg_or_null) {
    if (!tc) return 0;
    (void)bs_mem_zero(NULL, tc, sizeof(*tc));
    bs_core_create_info_t def_cfg;
    (void)bs_mem_zero(NULL, &def_cfg, sizeof(def_cfg));
    tc->core = bs_core_create(cfg_or_null ? cfg_or_null : &def_cfg);
    if (!tc->core) return 0;
    tc->res  = bs_core_get_res_lane(tc->core);
    tc->sh   = bs_core_get_shader_lane(tc->core);
    tc->cmd  = bs_core_get_cmd_lane(tc->core);
    tc->disp = bs_core_get_display_lane(tc->core);
    tc->sync = bs_core_get_sync_lane(tc->core);
    tc->pol  = bs_core_get_polish_lane(tc->core);
    tc->mv   = bs_core_memory_get_contract_v1();
    tc->rv   = bs_core_resource_get_contract_v1();
    tc->sv   = bs_core_shader_get_contract_v1();
    tc->cv   = bs_core_cmd_get_contract_v1();
    tc->dv   = bs_core_display_get_contract_v1();
    tc->yv   = bs_core_sync_get_contract_v1();
    tc->pv   = bs_core_polish_get_contract_v1();
    if (!tc->res || !tc->sh || !tc->cmd || !tc->disp || !tc->sync || !tc->pol ||
        !tc->mv || !tc->rv || !tc->sv || !tc->cv || !tc->dv || !tc->yv || !tc->pv) {
        bs_core_destroy(tc->core);
        (void)bs_mem_zero(NULL, tc, sizeof(*tc));
        return 0;
    }
    return 1;
}

void core_test_destroy(core_test_ctx_t *tc) {
    if (!tc || !tc->core) return;
    bs_core_destroy(tc->core);
    (void)bs_mem_zero(NULL, tc, sizeof(*tc));
}

int core_test_buf_create(core_test_ctx_t *tc, uint64_t bytes,
                         const void *init_data, uint32_t init_len,
                         core_test_buf_t *out) {
    if (!tc || !tc->res || !tc->mv || !out || bytes == 0ull) return 0;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    bs_buf_id bid = tc->mv->create_buf(tc->res, bytes, init_data, init_len);
    if (!BS_BUF_ID_IS_VALID(bid)) return 0;
    bs_core_res_meta_t meta;
    (void)bs_mem_zero(NULL, &meta, sizeof(meta));
    if (!tc->mv->get_buf_meta(tc->res, bid, &meta) || !meta.cpu_ptr || meta.byte_len < bytes) {
        tc->mv->destroy_buf(tc->res, bid, 0ull);
        return 0;
    }
    out->buf_id = bid;
    out->cpu    = meta.cpu_ptr;
    out->bytes  = bytes;
    return 1;
}

int core_test_buf_update(core_test_ctx_t *tc, const core_test_buf_t *buf,
                         uint32_t off, const void *src, uint32_t len) {
    if (!tc || !tc->res || !tc->mv || !buf || !BS_BUF_ID_IS_VALID(buf->buf_id) || !src) return 0;
    return (tc->mv->update_buf(tc->res, buf->buf_id, off, src, len) == BS_CORE_OK) ? 1 : 0;
}

int core_test_buf_read(const core_test_buf_t *buf, uint32_t off, void *dst, uint32_t len) {
    if (!buf || !BS_BUF_ID_IS_VALID(buf->buf_id) || !buf->cpu || !dst) return 0;
    if ((uint64_t)off + (uint64_t)len > buf->bytes) return 0;
    return (bs_mem_copy(NULL, dst, len, (const uint8_t *)buf->cpu + off, len) == BS_CORE_OK) ? 1 : 0;
}

void core_test_buf_destroy(core_test_ctx_t *tc, core_test_buf_t *buf, uint64_t retire_serial) {
    if (!tc || !tc->res || !tc->mv || !buf || !BS_BUF_ID_IS_VALID(buf->buf_id)) return;
    tc->mv->destroy_buf(tc->res, buf->buf_id, retire_serial);
    buf->buf_id.raw = 0ull;
    buf->cpu        = NULL;
    buf->bytes      = 0ull;
}

static void core_test_enc_bind_raw(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                                   uint32_t kind, uint32_t idx, uint64_t raw, uint32_t off) {
    bs_core_cmd_arg_ids_t arg;
    (void)bs_mem_zero(NULL, &arg, sizeof(arg));
    arg.arg_kind      = kind;
    arg.binding_index = idx;
    arg.byte_offset   = off;
    arg.diag_slot     = (raw != 0ull) ? 1u : 0u;
    arg.diag_gen      = 1u;
    arg.handle_raw    = raw;
    tc->cv->enc_set_arg(enc, &arg);
}

void core_test_enc_bind_buf(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                            uint32_t idx, bs_buf_id buf_id, uint32_t off) {
    core_test_enc_bind_raw(tc, enc, BS_CORE_ARG_BUFFER, idx, buf_id.raw, off);
}

void core_test_enc_bind_tex(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                            uint32_t idx, bs_tex_id tex_id) {
    core_test_enc_bind_raw(tc, enc, BS_CORE_ARG_TEXTURE, idx, tex_id.raw, 0u);
}

void core_test_enc_bind_smp(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                            uint32_t idx, bs_smp_id smp_id) {
    core_test_enc_bind_raw(tc, enc, BS_CORE_ARG_SAMPLER, idx, smp_id.raw, 0u);
}

void core_test_enc_bind_as(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                           uint32_t idx, bs_as_id as_id) {
    core_test_enc_bind_raw(tc, enc, BS_CORE_ARG_ACCEL_STRUCT, idx, as_id.raw, 0u);
}

void core_test_enc_bind_vft(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                            uint32_t idx, bs_vft_id vft_id) {
    core_test_enc_bind_raw(tc, enc, BS_CORE_ARG_VIS_FUNC_TABLE, idx, vft_id.raw, 0u);
}

void core_test_enc_set_pso(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc, bs_pso_id pso_id) {
    bs_core_cmd_set_pso_ids_t s;
    (void)bs_mem_zero(NULL, &s, sizeof(s));
    s.pso_id    = pso_id;
    s.diag_slot = BS_PSO_ID_IS_VALID(pso_id) ? 1u : 0u;
    s.diag_gen  = 1u;
    tc->cv->enc_set_pso(enc, &s);
}

void core_test_enc_set_pso_standin(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                                   bs_pso_id pso_id, bs_pso_id standin_id) {
    bs_core_cmd_set_pso_ids_t s;
    (void)bs_mem_zero(NULL, &s, sizeof(s));
    s.pso_id     = pso_id;
    s.standin_id = standin_id;
    s.diag_slot  = BS_PSO_ID_IS_VALID(pso_id) ? 1u : 0u;
    s.diag_gen   = 1u;
    tc->cv->enc_set_pso(enc, &s);
}

void core_test_enc_set_ds(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                          bs_ds_id ds_id, uint32_t stencil_ref) {
    bs_core_cmd_set_ds_ids_t s;
    (void)bs_mem_zero(NULL, &s, sizeof(s));
    s.ds_id       = ds_id;
    s.stencil_ref = stencil_ref;
    s.diag_slot   = BS_DS_ID_IS_VALID(ds_id) ? 1u : 0u;
    s.diag_gen    = 1u;
    tc->cv->enc_set_ds(enc, &s);
}

void core_test_enc_begin_pass_tex(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                                  const bs_core_pass_desc_t *pass,
                                  bs_tex_id color_id, bs_tex_id depth_id) {
    bs_core_cmd_pass_ids_t pids;
    (void)bs_mem_zero(NULL, &pids, sizeof(pids));
    pids.color_id        = color_id;
    pids.color_requested = BS_TEX_ID_IS_VALID(color_id) ? 1u : 0u;
    pids.depth_id        = depth_id;
    pids.depth_requested = BS_TEX_ID_IS_VALID(depth_id) ? 1u : 0u;
    tc->cv->enc_begin_pass(enc, pass, NULL, &pids);
}

void core_test_enc_dispatch(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc, bs_cpso_id cpso_id,
                            uint32_t gx, uint32_t gy, uint32_t gz,
                            uint32_t tx, uint32_t ty, uint32_t tz) {
    bs_core_dispatch_t dp = { 1u, 1u, gx, gy, gz, tx, ty, tz };
    tc->cv->enc_dispatch(enc, cpso_id, 0u, &dp);
}

void core_test_end_primary(core_test_ctx_t *tc, uint64_t frame_n) {
    if (!tc || !tc->cmd || !tc->disp || !tc->cv || !tc->dv) return;
    bs_core_cmd_enc_t *pe = tc->cv->enc_primary(tc->cmd);
    if (pe) {
        bs_core_cmd_enc_t *encs[1] = { pe };
        tc->dv->commit_encoders(tc->disp, encs, 1u, frame_n);
    } else {
        tc->dv->commit_encoders(tc->disp, NULL, 0u, frame_n);
    }
}

void core_test_commit_wait(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc, uint64_t frame_n) {
    bs_core_cmd_enc_t *encs[1] = { enc };
    tc->dv->commit_encoders(tc->disp, encs, 1u, frame_n);
    (void)tc->yv->wait_idle(tc->sync, 5000u);
}

void core_test_reap(core_test_ctx_t *tc, uint64_t serial) {
    if (!tc || !tc->res || !tc->mv) return;
    tc->mv->reap_retired(tc->res, serial);
    tc->mv->commit_residency(tc->res);
}

bs_ds_id core_test_create_ds(core_test_ctx_t *tc, uint32_t cmp_func, uint32_t depth_write) {
    bs_core_ds_stencil_desc_t d;
    (void)bs_mem_zero(NULL, &d, sizeof(d));
    d.depth_compare_func = cmp_func;
    d.depth_write_enable = depth_write;
    return tc->sv->create_ds(tc->sh, &d);
}
