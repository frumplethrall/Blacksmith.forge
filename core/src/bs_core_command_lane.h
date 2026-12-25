/*
 * Blacksmith/core/src/bs_core_command_lane.h
 * Core-private interface for Core Lane 4 (core_command).
 *
 * Pure C23 declarations for diagnostics/Nibbler contract helpers (consumable from
 * pure-C23 .c TUs), plus Objective-C ARC/MRC-safe declarations for the GPU-encoded
 * Metal 4 Indirect Command Buffer (ICB) pool and command encoder modules.
 */
#ifndef BS_CORE_COMMAND_LANE_H
#define BS_CORE_COMMAND_LANE_H

#include "bs_core_command_contract.h"
#include "bs_core_memory_contract.h"
#include "bs_core_shader_lane.h"
#include "bs_nibbler.h"
#include "bs_core_abi.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __OBJC__
#include "bs_core_sync_lane.h"
#include "bs_core_resource_lane.h"
#import <Metal/Metal.h>
#include "bs_bellows_lock.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Tagged MALFORMED_STATE detail_u[31:28] kinds (payload in bits [27:0]). */
enum bs_core_malformed_kind {
    BS_CORE_MALF_VIEWPORT     = 1u,
    BS_CORE_MALF_DEPTH_BIAS   = 2u,
    BS_CORE_MALF_BLEND        = 3u,
    BS_CORE_MALF_IB_OOB       = 4u,
    BS_CORE_MALF_ZERO_BUF     = 5u,
    BS_CORE_MALF_ZERO_TEX     = 6u,
    BS_CORE_MALF_INLINE_MT      = 7u,
    BS_CORE_MALF_DEPTH_BOUNDS   = 8u,
    BS_CORE_MALF_COLOR_MAP      = 9u,
    BS_CORE_MALF_SUSPEND_RESUME = 10u
};

/* Per-CB Metal 4 Suspending/Resuming render-encoder stitch state (Rule 1..6 checks). */
typedef struct core_cmd_stitch_state {
    uint8_t  starts_resuming;
    uint8_t  ends_suspending;
    uint8_t  has_non_render;
    uint8_t  has_violation;
    uint32_t pass_count;
    uint64_t first_resuming_hash;
    uint64_t last_suspending_hash;
} core_cmd_stitch_state_t;

#define BS_CORE_MALF_DETAIL(kind, payload) \
    ((((uint32_t)(kind) & 0xFu) << 28) | ((uint32_t)(payload) & 0x0FFFFFFFu))

typedef struct core_cmd_teardown_health {
    uint32_t live_by_kind[20];
    uint32_t first_slot[20];
    uint32_t last_slot[20];
} core_cmd_teardown_health_t;

typedef struct core_cmd_diag_nibbler_cfg {
    bs_nibbler_t         *external_nibbler;
    const char           *device_name;
    const char           *capture_dir;
    const char           *data_dir;
    const char           *logs_dir;
    const char           *home_dir;
    uint32_t              req_mode;
    uint32_t              lag_thresh_override_ms;
    uint8_t               strict_core;
    bs_nibbler_event_cb_t cb;
    void                 *cb_ctx;
} core_cmd_diag_nibbler_cfg_t;

/* Pure-C23 Nibbler diagnostics, fault decoders & teardown audit (bs_core_command_diag.c) */
bs_nibbler_t *core_cmd_diag_init_nibbler(const core_cmd_diag_nibbler_cfg_t *cfg, uint8_t *out_owns);
void          core_cmd_diag_destroy_nibbler(bs_nibbler_t *nib, uint8_t owns);
void          core_cmd_diag_fill_stats(bs_nibbler_t *nib, bs_core_stats_t *out_stats);

BS_NIBBLE_COLD_ATTR
void core_cmd_diag_report(bs_nibbler_t *nib, uint64_t *viol_cnt,
                          uint32_t code, uint32_t slot, uint32_t gen,
                          uint32_t detail_u, const char *op);

typedef struct core_cmd_manifest_diff {
    const bs_nibble128_t  *bound_tk;
    const bs_nibble2b64_t *bound_dt;
    uint32_t               tex_chunks;
    uint32_t               tex_mismatch[CORE_SH_MANIFEST_TEX_CHUNKS];
    uint32_t               dtype_mismatch[CORE_SH_MANIFEST_TEX_CHUNKS];
    uint32_t               miss_tex[CORE_SH_MANIFEST_TEX_CHUNKS];
    uint32_t               miss_buf_mask;
    uint32_t               miss_smp_mask;
    int                    all_guard;
} core_cmd_manifest_diff_t;

BS_NIBBLE_COLD_ATTR
void core_cmd_diag_report_manifest_fail(bs_nibbler_t *nib, uint64_t *viol_cnt,
                                        const bs_core_pso_manifest_t *mf,
                                        const core_cmd_manifest_diff_t *diff,
                                        uint32_t pso_slot, uint32_t pso_gen,
                                        const char *op);

BS_NIBBLE_COLD_ATTR
int core_cmd_diag_check_pass_sig_cold(bs_nibbler_t *nib, uint64_t *viol_cnt,
                                      const bs_pass_sig_t *pass_sig,
                                      const bs_pass_sig_t *pso_sig,
                                      uint32_t pso_slot, uint32_t pso_gen,
                                      const char *op);

BS_NIBBLE_COLD_ATTR
void core_cmd_diag_audit_teardown(bs_nibbler_t *nib, const core_cmd_teardown_health_t *th);

typedef struct core_cmd_enc_counters {
    uint64_t arg_writes;
    uint64_t arg_skips;
    uint64_t state_skips;
    uint64_t barriers_frag;
    uint64_t barriers_vtx;
    uint64_t barriers_comp;
    uint64_t barriers_intra;
    uint64_t blit_encs;
    uint64_t comp_encs;
    uint64_t blit_range_flushes;
    uint64_t comp_ops;
    uint64_t icb_hits;
    uint64_t icb_misses;
    uint64_t argbuf_batches;
    uint64_t argbuf_entries;
} core_cmd_enc_counters_t;

BS_NIBBLE_COLD_ATTR
void core_cmd_diag_flush_enc_counters(bs_nibbler_t *nib, const core_cmd_enc_counters_t *cur,
                                      core_cmd_enc_counters_t *prev);

#ifdef __OBJC__
/* Plain-ObjC GPU-encoded Metal 4 ICB & DrawID compaction pool (bs_core_command_icb.m) */
typedef struct core_cmd_icb core_cmd_icb_t;
typedef void (*core_cmd_icb_bind_args_fn)(void *ctx);

core_cmd_icb_t *core_cmd_icb_create(id<MTLDevice> device, bs_core_sync_t *sync,
                                    bs_core_res_t *res, bs_nibbler_t *nibbler, int disabled);
void            core_cmd_icb_destroy(core_cmd_icb_t *icb);

uint64_t core_cmd_icb_draw_id_addr(core_cmd_icb_t *icb, uint32_t draw_id);
void     core_cmd_icb_on_begin_slot(core_cmd_icb_t *icb, uint32_t slot);
int      core_cmd_icb_on_end_render_pass(core_cmd_icb_t *icb, uint32_t slot, int profiler_recording);

int core_cmd_icb_encode_prepass(core_cmd_icb_t *icb, uint32_t slot,
                                core_res_staging_lane_t *mem_lane,
                                id<MTL4ComputeCommandEncoder> comp_enc,
                                bs_buf_id ind_id, bs_buf_id ib_id,
                                const bs_core_draw_indirect_t *p,
                                id<MTLBuffer> ind, id<MTLBuffer> ib,
                                uint64_t cnt_addr, int has_cnt,
                                int want_plain, uint32_t did_slot,
                                uint32_t at_buf_valid, const uint64_t *at_buf_addr,
                                uint32_t max_buf_binds);

int core_cmd_icb_try_execute(core_cmd_icb_t *icb, uint32_t slot,
                             id<MTL4RenderCommandEncoder> render_enc,
                             bs_buf_id ind_id, bs_buf_id ib_id,
                             const bs_core_draw_indirect_t *p,
                             uint32_t pso_did_slot, int pso_supports_icb, int pso_uses_disc_ts,
                             uint32_t at_buf_valid, const uint64_t *at_buf_addr,
                             uint32_t max_buf_binds,
                             core_cmd_icb_bind_args_fn bind_args_cb, void *bind_args_ctx,
                             int *out_arg_table_dirty);

void core_cmd_icb_note_cpu_fallback(core_cmd_icb_t *icb, uint32_t draw_count);
void core_cmd_icb_format_stats(const core_cmd_icb_t *icb, uint32_t done_slot,
                               char *buf, size_t cap);
void core_cmd_icb_get_stats(const core_cmd_icb_t *icb, bs_core_icb_stats_t *out);

/* Narrow DI callback table breaking upward coupling to Lane 6 (present) */
typedef id<MTLTexture> NS_RETURNS_RETAINED (*core_cmd_copy_tex_cb_t)(void *ctx);
typedef void (*core_cmd_fault_cb_t)(void *ctx, uint32_t err_code);

typedef struct core_cmd_drawable_ops {
    core_cmd_copy_tex_cb_t copy_acquire_tex;
    core_cmd_copy_tex_cb_t copy_cur_tex;
    core_cmd_copy_tex_cb_t copy_last_presented_tex;
    void                 (*wait_drawable)(void *ctx);
    void                  *ctx;
} core_cmd_drawable_ops_t;

typedef struct core_cmd_cfg {
    uint32_t           cap_flags;
    bs_core_hw_scope_t hw_scope;
    uint32_t           enc_stats_enable;
    uint32_t           pass_timing_enable;
    uint32_t           prof_precise;
    uint64_t           pass_timing_frame;
    const char        *capture_dir;
    uint8_t            no_icb;
    uint8_t            strict_comp_barriers;
    uint8_t            commit_feedback;
    const volatile int *stop_flag;
    bs_lock_t    *queue_lock;
    bs_core_sync_done_cb_t done_cb;
    void                  *done_ctx;
    core_cmd_fault_cb_t    fault_cb;
    void                  *fault_ctx;
    uint64_t          *stat_draws_encoded;
    uint64_t          *stat_passes_opened;
    uint64_t          *stat_passes_coalesced;
    uint64_t          *stat_drops_no_pso;
    uint64_t          *stat_drops_no_cpso;
    uint64_t          *stat_standin_fallbacks;
    uint64_t          *stat_last_done_n;
} core_cmd_cfg_t;

/* Core Lane 4 lifecycle, primary encoder & higher-lane ObjC helpers (bs_core_command.m, bs_core_command_pass.m) */
bs_core_cmd_t *core_cmd_create(id<MTLDevice> device, id<MTL4CommandQueue> queue,
                               bs_core_sync_t *sync, bs_core_res_t *res,
                               bs_core_shader_t *shader, bs_nibbler_t *nibbler,
                               const core_cmd_cfg_t *cfg,
                               const core_cmd_drawable_ops_t *dops);
void           core_cmd_set_drawable_ops(bs_core_cmd_t *cmd, const core_cmd_drawable_ops_t *dops);
void           core_cmd_set_primary_enc(bs_core_cmd_t *cmd, bs_core_cmd_enc_t *primary);
bs_core_cmd_enc_t *core_cmd_primary_enc(const bs_core_cmd_t *cmd);
void           core_cmd_bump_tex_epoch(bs_core_cmd_t *cmd);
void           core_cmd_apply_temper_fence(bs_core_cmd_t *cmd, uint32_t cap_flags,
                                           const bs_core_hw_scope_t *hw_scope);
void           core_cmd_destroy(bs_core_cmd_t *cmd);

bs_core_cmd_enc_t *core_cmd_enc_create(bs_core_cmd_t *cmd, uint32_t enc_stats_enable);
void               core_cmd_enc_destroy(bs_core_cmd_enc_t *enc);
void               core_cmd_enc_close_encoders(bs_core_cmd_enc_t *enc);
void               core_cmd_enc_ensure_cmdbuf(bs_core_cmd_enc_t *enc);
int                core_cmd_enc_is_active(const bs_core_cmd_enc_t *enc);
uint64_t           core_cmd_enc_take_unfolded_ops(bs_core_cmd_enc_t *enc);
int                core_cmd_enc_rb_pending(const bs_core_cmd_enc_t *enc);
void               core_cmd_enc_note_resource_state(bs_core_cmd_enc_t *enc);
void               core_cmd_enc_note_present_swap(bs_core_cmd_enc_t *enc, bs_tex_id back_tex_id);
id<MTL4CommandBuffer> NS_RETURNS_NOT_RETAINED core_cmd_enc_take_ready_cb(bs_core_cmd_enc_t *enc,
                                                                         uint64_t frame_n);
void               core_cmd_enc_mark_slot_committed(bs_core_cmd_enc_t *enc, uint64_t frame_n);
void               core_cmd_enc_get_stitch_state(const bs_core_cmd_enc_t *enc,
                                                 core_cmd_stitch_state_t *out);
void               core_cmd_enc_mark_slot_committed_compute(bs_core_cmd_enc_t *enc, uint64_t compute_seq);
void               core_cmd_enc_signal_profiler_async(bs_core_cmd_enc_t *enc, id<MTL4CommandQueue> queue);
void               core_cmd_enc_begin_external_profiler_pass(bs_core_cmd_enc_t *enc,
                                                             id<MTL4CommandBuffer> cb,
                                                             uint32_t kind, uint32_t c0,
                                                             uint32_t c1, uint32_t dslot,
                                                             uint32_t w, uint32_t h);
void               core_cmd_enc_end_external_profiler_pass(bs_core_cmd_enc_t *enc,
                                                           id<MTL4CommandBuffer> cb,
                                                           uint32_t ops);
id<MTL4CommandBuffer> NS_RETURNS_NOT_RETAINED core_cmd_enc_prepare_external_pass(
    bs_core_cmd_enc_t *enc, MTLStages before_stages);
void               core_cmd_enc_finish_external_pass(bs_core_cmd_enc_t *enc,
                                                     MTLStages exit_stages,
                                                     int count_dispatch);
void               core_cmd_enc_blit_present_tex(bs_core_cmd_enc_t *enc,
                                                 id<MTLTexture> src, id<MTLTexture> dst,
                                                 NSUInteger w, NSUInteger h);
void               core_cmd_enc_blit_present_opaque(bs_core_cmd_enc_t *enc,
                                                    id<MTLComputePipelineState> pso,
                                                    id<MTL4ArgumentTable> arg_table,
                                                    id<MTLTexture> src, id<MTLTexture> dst,
                                                    NSUInteger w, NSUInteger h);
int                core_cmd_enc_readback_uma_tex(bs_core_cmd_enc_t *enc, bs_tex_id src_tex_id,
                                                 const bs_core_blit_copy_t *p);
int                core_cmd_enc_readback_cpu_tex_region(bs_core_cmd_t *cmd, id<MTLTexture> src_tex,
                                                        const bs_core_cmd_tex_rb_region_t *reg,
                                                        void *dst_cpu, uint32_t byte_size);
int                core_cmd_enc_readback_cpu_tex(bs_core_cmd_t *cmd, id<MTLTexture> src_tex,
                                                 uint32_t w, uint32_t h, uint32_t bpr,
                                                 void *dst_cpu, uint32_t byte_size);
int                core_cmd_enc_rt_build_as(bs_core_cmd_enc_t *enc, bs_as_id dst_as,
                                            const bs_core_rt_build_desc_t *desc,
                                            bs_buf_id scratch_buf, uint64_t scratch_offset,
                                            core_resource_buf_lookup_cb_t buf_cb, void *cb_ctx);
int                core_cmd_enc_rt_refit_as(bs_core_cmd_enc_t *enc, bs_as_id src_as,
                                            bs_as_id dst_as, const bs_core_rt_build_desc_t *desc,
                                            bs_buf_id scratch_buf, uint64_t scratch_offset,
                                            core_resource_buf_lookup_cb_t buf_cb, void *cb_ctx);
#endif /* __OBJC__ */

#ifdef __cplusplus
}
#endif

#endif /* BS_CORE_COMMAND_LANE_H */
