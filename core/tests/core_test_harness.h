/*
 * Blacksmith/core/tests/core_test_harness.h
 * Shared pure-C23 Option A Core-lane GPU test harness for core/tests/ suites.
 *
 * ZERO legacy bs_core_hal_v[12]_t, bs_core_encoder_t, bs_core_legacy_*, or bs_mem.h.
 * Objective-C++ compatible (no parameters named `id`).
 */
#ifndef BS_CORE_TEST_HARNESS_H
#define BS_CORE_TEST_HARNESS_H

#include "bs_core.h"
#include "bs_bellows_mem_ops.h"
#include "bs_core_command_contract.h"
#include "bs_core_display_contract.h"
#include "bs_core_memory_contract.h"
#include "bs_core_polish_contract.h"
#include "bs_core_resource_contract.h"
#include "bs_core_shader_contract.h"
#include "bs_core_sync_contract.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct core_test_ctx {
    bs_core_t                            *core;
    bs_core_res_t                        *res;
    bs_core_shader_t                     *sh;
    bs_core_cmd_t                        *cmd;
    bs_core_display_t                    *disp;
    bs_core_sync_t                       *sync;
    bs_core_polish_t                     *pol;
    const bs_core_memory_contract_v1_t   *mv;
    const bs_core_resource_contract_v1_t *rv;
    const bs_core_shader_contract_v1_t   *sv;
    const bs_core_cmd_contract_v1_t      *cv;
    const bs_core_display_contract_v1_t  *dv;
    const bs_core_sync_contract_v1_t     *yv;
    const bs_core_polish_contract_v1_t   *pv;
} core_test_ctx_t;

typedef struct core_test_buf {
    bs_buf_id buf_id;
    void     *cpu;
    uint64_t  bytes;
} core_test_buf_t;

int      core_test_init(core_test_ctx_t *tc, const bs_core_create_info_t *cfg_or_null);
void     core_test_destroy(core_test_ctx_t *tc);

int      core_test_buf_create(core_test_ctx_t *tc, uint64_t bytes,
                              const void *init_data, uint32_t init_len,
                              core_test_buf_t *out);
int      core_test_buf_update(core_test_ctx_t *tc, const core_test_buf_t *buf,
                              uint32_t off, const void *src, uint32_t len);
int      core_test_buf_read(const core_test_buf_t *buf, uint32_t off,
                            void *dst, uint32_t len);
void     core_test_buf_destroy(core_test_ctx_t *tc, core_test_buf_t *buf,
                               uint64_t retire_serial);

void     core_test_enc_bind_buf(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                                uint32_t idx, bs_buf_id buf_id, uint32_t off);
void     core_test_enc_bind_tex(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                                uint32_t idx, bs_tex_id tex_id);
void     core_test_enc_bind_smp(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                                uint32_t idx, bs_smp_id smp_id);
void     core_test_enc_bind_as(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                               uint32_t idx, bs_as_id as_id);
void     core_test_enc_bind_vft(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                                uint32_t idx, bs_vft_id vft_id);
void     core_test_enc_set_pso(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc, bs_pso_id pso_id);
void     core_test_enc_set_pso_standin(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                                       bs_pso_id pso_id, bs_pso_id standin_id);
void     core_test_enc_set_ds(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                              bs_ds_id ds_id, uint32_t stencil_ref);
void     core_test_enc_begin_pass_tex(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc,
                                      const bs_core_pass_desc_t *pass,
                                      bs_tex_id color_id, bs_tex_id depth_id);
void     core_test_enc_dispatch(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc, bs_cpso_id cpso_id,
                                uint32_t gx, uint32_t gy, uint32_t gz,
                                uint32_t tx, uint32_t ty, uint32_t tz);
void     core_test_end_primary(core_test_ctx_t *tc, uint64_t frame_n);
void     core_test_commit_wait(core_test_ctx_t *tc, bs_core_cmd_enc_t *enc, uint64_t frame_n);
void     core_test_reap(core_test_ctx_t *tc, uint64_t serial);
bs_ds_id core_test_create_ds(core_test_ctx_t *tc, uint32_t cmp_func, uint32_t depth_write);

#ifdef __cplusplus
}
#endif

#endif /* BS_CORE_TEST_HARNESS_H */
