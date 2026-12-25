/*
 * Blacksmith/core/src/bs_core_command_internal.h
 * Intra-lane private declarations for Core Lane 4 (core_command).
 *
 * Plain Objective-C MRC (-std=c23 -fno-objc-arc) ONLY.
 * Strict one-way intra-lane DAG:
 *   bs_core_command.m (Layer 4.4)
 *     -> {bs_core_command_draw.m, bs_core_command_compute.m} (Layer 4.3)
 *     -> {bs_core_command_pass.m, bs_core_command_bind.m}    (Layer 4.2)
 *     -> bs_core_command_enc.m                            (Layer 4.1)
 *     -> {bs_core_command_icb.m, bs_core_command_diag.c}     (Layer 4.0)
 *     -> {core_shader, core_resource, core_sync, bs_core_profiler}
 */
#ifndef BS_CORE_COMMAND_INTERNAL_H
#define BS_CORE_COMMAND_INTERNAL_H

#include "bs_core_command_lane.h"
#include "bs_core_sync_profiler.h"
#include "bs_bellows_futex.h"
#include "bs_bellows_mem_ops.h"

#define CORE_CMD_MAX_IN_FLIGHT     3u
#define CORE_CMD_DIRTY_ARGS        1u
#define CORE_CMD_DIRTY_MANIFEST    2u
#define CORE_CMD_TRACE_MAX_DISP    64u
#define CORE_CMD_BLIT_RANGE_CAP    64u

#define CORE_CMD_ID_SLOT(raw)    ((uint32_t)((raw) & 0xFFFFFFFFull))
#define CORE_CMD_ID_GEN(raw)     ((uint32_t)((raw) >> 32))
#define CORE_CMD_ID_PSO_GEN(raw) ((uint32_t)(((raw) >> 32) & 0x00FFFFFFull))

#define CMD_AT_BUF_ROW(e, s)           ((e)->at_buf_addr + (size_t)(s) * (size_t)(e)->max_arg_buf_binds)
#define CMD_AT_BUF_WORD(arr, e, s, w)  ((arr)[(size_t)(s) * (size_t)(e)->buf_word_count + (size_t)(w)])
#define CMD_AT_TEX_ROW(e, s)           ((e)->at_tex_rid + (size_t)(s) * (size_t)(e)->max_arg_tex_binds)
#define CMD_AT_TEX_CHUNK(arr, e, s, c) ((arr)[(size_t)(s) * (size_t)(e)->tex_chunk_count + (size_t)(c)])
#define CMD_AT_SMP_ROW(e, s)           ((e)->at_smp_rid + (size_t)(s) * (size_t)(e)->max_arg_smp_binds)
#define CMD_AT_SMP_WORD(arr, e, s, w)  ((arr)[(size_t)(s) * (size_t)(e)->smp_word_count + (size_t)(w)])

/* Refcounted async Metal commit-feedback lifetime gate (outlives core_cmd_destroy safely). */
typedef struct core_cmd_cb_gate {
    bs_lock_t lock;
    int32_t        refcnt;
    volatile int   stopped;
    bs_core_cmd_t *cmd;
} core_cmd_cb_gate_t;

/* Refcounted readback feedback state (outlives core_cmd_enc_destroy safely). */
typedef struct core_cmd_rb_fb {
    int32_t       refcnt;
    bs_waitword_t fb_ww;
    uint64_t      fb_done_val;
    uint64_t      fb_err_val;
    uint32_t      err_log_cnt;
} core_cmd_rb_fb_t;

#define CORE_CMD_AS_OP_CAP 16u

typedef struct core_cmd_as_op {
    uint64_t src_as_raw;
    uint64_t dst_as_raw;
    uint64_t scr_buf_raw;
    uint8_t  is_tlas;
} core_cmd_as_op_t;

typedef struct core_cmd_disp_rec {
    uint32_t pso_slot;
    uint32_t pso_gen;
    uint32_t gx, gy, gz;
    uint32_t lx, ly, lz;
    uint32_t is_ind;
    uint32_t ind_slot;
    uint32_t ind_off;
} core_cmd_disp_rec_t;

typedef struct core_cmd_cb_trace {
    uint32_t            render_passes;
    uint32_t            draws;
    uint32_t            blits;
    uint32_t            dispatches;
    uint32_t            disp_cnt;
    uint32_t            rb_slot, rb_w, rb_h, rb_bytes;
    core_cmd_disp_rec_t disp[CORE_CMD_TRACE_MAX_DISP];
} core_cmd_cb_trace_t;

/* Deferred private-texture upload queued when an asset drain fires mid-render-pass. */
typedef struct core_cmd_def_upload {
    id<MTLTexture> tex;      /* +1 retained while queued */
    uint32_t       tex_slot; /* diagnostic/hazard key */
    id<MTLBuffer>  stg;      /* +1 retained while queued */
    uint32_t       stg_off;
    uint32_t       byte_len;
    uint32_t       w;
    uint32_t       h;
    uint32_t       bpr;
    uint32_t       mip;
} core_cmd_def_upload_t;

typedef struct core_cmd_def_upload_vec {
    core_cmd_def_upload_t *data;
    uint32_t               count;
    uint32_t               cap;
} core_cmd_def_upload_vec_t;

typedef struct core_cmd_pend_ds_resolve {
    uint8_t        active;
    uint32_t       d_mode;
    uint32_t       s_mode;
    NSUInteger     d_lvl, d_slc, s_lvl, s_slc, r_lvl, r_slc;
    id<MTLTexture> d_tex;   /* +1 retained while active */
    id<MTLTexture> s_tex;   /* +1 retained while active */
    id<MTLTexture> res_tex; /* +1 retained while active */
} core_cmd_pend_ds_resolve_t;

typedef struct core_cmd_pass_key {
    bs_tex_id      color_id;
    bs_tex_id      depth_id;
    bs_tex_id      resolve_id;
    bs_tex_id      extra_ids[BS_CORE_MAX_COLOR_ATTS - 1u];
    bs_tex_id      extra_resolve_ids[BS_CORE_MAX_COLOR_ATTS - 1u];
    bs_buf_id      vis_buf_id;
    bs_rate_map_id rate_map_id;
    uint32_t       diag_color_slot;
    uint32_t       diag_color_gen;
    uint32_t       color_level;
    uint32_t       color_slice;
    uint32_t       depth_level;
    uint32_t       depth_slice;
    uint32_t       resolve_mip_slice;
    uint32_t       extra_count;
    uint16_t       extra_levels[BS_CORE_MAX_COLOR_ATTS - 1u];
    uint16_t       extra_slices[BS_CORE_MAX_COLOR_ATTS - 1u];
    uint32_t       extra_resolve_mip_slice[BS_CORE_MAX_COLOR_ATTS - 1u];
    uint8_t        color_is_drawable;
    uint8_t        color_load;
    uint8_t        depth_load;
    uint8_t        ds_aspect_omit;
    uint8_t        color_store;
    uint8_t        depth_store;
    uint8_t        stencil_store;
    uint8_t        extra_store[BS_CORE_MAX_COLOR_ATTS - 1u];
    uint32_t       vis_type;
    uint32_t       rt_array_len;
    uint32_t       rt_width;
    uint32_t       rt_height;
    uint32_t       def_sample_cnt;
    uint8_t        support_color_map;
    uint8_t        ext_non_coalescable;
    uint32_t       active;
} core_cmd_pass_key_t;

typedef struct core_cmd_blit_range {
    uint32_t key;
    uint32_t start;
    uint32_t end;
} core_cmd_blit_range_t;

struct bs_core_cmd {
    id<MTLDevice>           device;
    id<MTL4CommandQueue>    queue;
    bs_core_sync_t         *sync;
    bs_core_res_t          *res;
    bs_core_shader_t       *shader;
    bs_nibbler_t           *nibbler;
    bs_lock_t               cfg_lock;
    core_cmd_cfg_t          cfg;
    core_cmd_drawable_ops_t dops;
    bs_core_cmd_enc_t      *primary_enc;
    uint32_t                tex_bind_epoch;
    uint32_t                queue_pending_stages;
    uint64_t                stat_argbuf_batches;
    uint64_t                stat_argbuf_entries;
    core_cmd_cb_gate_t     *cb_gate;
};

struct bs_core_cmd_enc {
    bs_core_cmd_t                *cmd;

    /* 3 in-flight Metal 4 command slots owned exclusively by this recording stream */
    id<MTL4CommandAllocator>      allocators[CORE_CMD_MAX_IN_FLIGHT];
    id<MTL4CommandBuffer>         cmd_bufs[CORE_CMD_MAX_IN_FLIGHT];
    id<MTL4ArgumentTable>         arg_tables[CORE_CMD_MAX_IN_FLIGHT];
    core_res_staging_lane_t      *mem_lane;
    uint64_t                      slot_frame_n[CORE_CMD_MAX_IN_FLIGHT];
    uint64_t                      slot_compute_n[CORE_CMD_MAX_IN_FLIGHT];
    uint32_t                      cur_slot;
    int                           cmdbuf_open;
    int                           cmdbuf_ready;

    /* Active encoding state & TBDR pass coalescer */
    MTL4RenderPassDescriptor               *reusable_pass_desc;
    MTLLogicalToPhysicalColorAttachmentMap *reusable_color_map;
    id<MTL4RenderCommandEncoder>            render_enc;  /* +1 retained while open */
    id<MTL4ComputeCommandEncoder>           compute_enc; /* +1 retained while open */
    id<MTL4ArgumentTable>                   ml_arg_tables[CORE_CMD_MAX_IN_FLIGHT]; /* lazy +1 */
    uint8_t                                 rpd_dirty_color_mask;
    uint8_t                                 rpd_dirty_resolve_mask;
    uint8_t                                 rpd_dirty_ds_mask;
    uint8_t                                 rpd_dirty_ext_refs;
    uint8_t                                 rpd_extra_state_dirty;
    uint8_t                                 rpd_resolve_state_dirty;
    uint8_t                                 rpd_ds_state_dirty;
    core_cmd_pass_key_t                     pass_key;
    uint8_t                                 pass_supports_color_map;
    uint8_t                                 pass_is_stitched;
    uint8_t                                 color_map_valid;
    uint8_t                                 color_map[BS_CORE_MAX_COLOR_ATTS];
    core_cmd_stitch_state_t                 cb_stitch;
    uint32_t                      arg_table_dirty;
    bs_pso_id                     pending_pso_id;
    bs_pso_id                     pending_standin_id;
    uint32_t                      pending_pso_diag_slot;
    uint32_t                      pending_pso_diag_gen;
    uint32_t                      pso_dirty;
    uint32_t                      pending_stages;
    uint32_t                      pending_before_stages;
    uint32_t                      pending_vis_opts;
    uint32_t                      render_consumed_comp_blit;
    uint8_t                       pending_icb_encode;
    uint8_t                       non_icb_disp_pending;
    bs_tex_id                     last_rt_only_tex;
    uint8_t                       cross_frame_frag_swapped;
    uint32_t                      pass_draw_count;
    uint32_t                      pass_had_clear;
    uint32_t                      pass_had_resolve;
    bs_pass_sig_t                 open_pass_sig;
    uint8_t                       pass_ext_dirty;
    uint32_t                      intra_pass_barrier;
    uint32_t                      enc_stats_enable;
    uint64_t                      enc_barriers_frag;
    uint64_t                      enc_barriers_vtx;
    uint64_t                      enc_barriers_comp;
    uint64_t                      enc_barriers_intra;
    uint64_t                      enc_blit_encs;
    uint64_t                      enc_comp_encs;
    uint64_t                      enc_arg_writes;
    uint64_t                      enc_arg_skips;
    uint64_t                      enc_state_skips;
    uint64_t                      enc_blit_range_flushes;
    uint64_t                      enc_comp_ops;
    core_cmd_enc_counters_t       nib_prev_cnt;

    /* Optional per-pass GPU timestamp profiling */
    bs_core_profiler_t           *profiler;

    /* Per-pass render & compute encoder state shadow cache */
    bs_pso_id                     bound_pso_id;
    uint32_t                      bound_pso_diag_slot;
    uint32_t                      bound_pso_diag_gen;
    uint8_t                       bound_pso_draw_id_slot;
    uint8_t                       bound_pso_icb_ok;
    uint8_t                       bound_pso_uses_disc_ts;
    uint8_t                       render_arg_table_bound;
    uint8_t                       comp_arg_table_bound;
    bs_cpso_id                    bound_cpso_id;
    bs_core_pso_manifest_t        bound_pso_manifest;
    bs_ds_id                      bound_ds_id;
    uint32_t                      bound_stencil_ref;
    uint32_t                      bound_stencil_valid;
    uint32_t                      bound_vp_valid;
    float                         bound_vp[6];
    uint32_t                      bound_sc_valid;
    uint32_t                      bound_sc[4];
    uint32_t                      bound_cull;
    uint32_t                      bound_winding;
    uint32_t                      bound_cull_valid;
    uint32_t                      bound_bias_valid;
    float                         bound_bias[3];
    uint32_t                      bound_clip_valid;
    uint32_t                      bound_clip;
    uint32_t                      bound_blend_valid;
    float                         bound_blend[4];
    uint32_t                      bound_fill_valid;
    uint32_t                      bound_fill;
    uint32_t                      bound_dbounds_valid;
    float                         bound_dbounds[2];

    /* Dynamic hardware-scoped MTL4ArgumentTable limits & Bellows-allocated shadow caches */
    uint32_t                      max_arg_buf_binds;
    uint32_t                      max_arg_tex_binds;
    uint32_t                      max_arg_smp_binds;
    uint32_t                      buf_word_count;
    uint32_t                      tex_chunk_count;
    uint32_t                      smp_word_count;
    void                         *at_shadow_slab;
    uint64_t                     *at_buf_addr;
    uint32_t                     *at_buf_valid;
    uint32_t                     *at_buf_real_mask;
    uint32_t                     *at_buf_inline_mask;
    uint32_t                     *at_ext_buf_valid;
    uint64_t                     *at_tex_rid;
    uint32_t                     *at_tex_valid;
    uint32_t                     *at_tex_real_mask;
    bs_nibble128_t               *at_tex_nibble;
    bs_nibble2b64_t              *at_tex_dtype;
    uint64_t                     *at_smp_rid;
    uint32_t                     *at_smp_valid;
    uint32_t                      at_tex_epoch_seen;

    /* Unsynced cross-stage RAW hazard tracker (Option A internal texture slot ids) */
    uint32_t                      last_written_tex[8];
    uint32_t                      last_written_tex_cnt;
    uint8_t                       last_written_stage; /* 0=none, 1=render, 2=compute, 3=blit */

    /* Per-encoder non-atomic execution receipts */
    bs_core_enc_receipts_t        receipts;
    uint64_t                      folded_draws;
    uint64_t                      folded_ops;
    uint64_t                      pass_open_ns;
    uint64_t                      comp_open_ns;

    /* Unified Metal 4 compute/blit/AS intra-encoder stage & blit hazard tracker */
    uint32_t                      enc_need_bar_for_disp;
    uint32_t                      enc_need_bar_for_blit;
    uint32_t                      enc_need_bar_for_as;
    uint32_t                      enc_dirty_for_disp;
    uint32_t                      enc_dirty_for_blit;
    uint32_t                      enc_dirty_for_as;
    uint32_t                      compute_op_count;
    uint32_t                      blit_write_cnt;
    uint32_t                      blit_read_cnt;
    uint64_t                      blit_write_bloom;
    uint64_t                      blit_read_bloom;
    core_cmd_blit_range_t         blit_writes[CORE_CMD_BLIT_RANGE_CAP];
    core_cmd_blit_range_t         blit_reads[CORE_CMD_BLIT_RANGE_CAP];
    uint32_t                      as_op_cnt;
    uint8_t                       as_has_blas;
    core_cmd_as_op_t              as_ops[CORE_CMD_AS_OP_CAP];

    /* Readback sync, deferred uploads, pending DS resolve & ICB pool */
    core_cmd_def_upload_vec_t     def_uploads;
    uint64_t                      guard_addr;
    core_cmd_cb_trace_t           cb_trace[CORE_CMD_MAX_IN_FLIGHT];
    core_cmd_rb_fb_t             *rb_fb;
    id<MTLSharedEvent>            rb_ev; /* +1 retained */
    uint64_t                      rb_seq;
    uint64_t                      slot_rb_val[CORE_CMD_MAX_IN_FLIGHT];
    uint64_t                      rb_inflight_val;
    core_cmd_icb_t               *icb;
    int                           strict_comp_barriers;
    core_cmd_pend_ds_resolve_t    pend_ds_res;
};

/* Layer 4.1: bs_core_command_enc.m intra-lane helpers */
core_cmd_cb_gate_t *core_cmd_cb_gate_create(bs_core_cmd_t *cmd);
void                core_cmd_cb_gate_retain(core_cmd_cb_gate_t *gate);
void                core_cmd_cb_gate_release(core_cmd_cb_gate_t *gate);
void                core_cmd_cb_gate_close(core_cmd_cb_gate_t *gate);

int      core_cmd_nibbler_capture_on(const bs_core_cmd_t *cmd);
uint32_t core_cmd_enc_pending_load(const bs_core_cmd_enc_t *enc);
void     core_cmd_enc_pending_or(bs_core_cmd_enc_t *enc, uint32_t bits);
void     core_cmd_enc_pending_and_not(bs_core_cmd_enc_t *enc, uint32_t bits);
void     core_cmd_enc_report(bs_core_cmd_enc_t *enc, uint32_t code, uint32_t slot,
                             uint32_t gen, uint32_t detail_u, const char *op);
uint64_t core_cmd_enc_guard_addr(bs_core_cmd_enc_t *enc);

void     core_cmd_enc_begin(bs_core_cmd_enc_t *enc);
void     core_cmd_enc_end(bs_core_cmd_enc_t *enc);
void     core_cmd_enc_get_receipts(const bs_core_cmd_enc_t *enc, bs_core_enc_receipts_t *out);
void     core_cmd_enc_end_pass(bs_core_cmd_enc_t *enc);
int      core_cmd_upload_texture(bs_core_cmd_t *cmd, bs_core_cmd_enc_t *enc_or_null,
                                 bs_tex_id tex_id, const bs_core_upload_tex_desc_t *desc,
                                 const void *src_data, uint32_t byte_len);

MTLStages       core_cmd_enc_render_stages(const bs_core_cmd_enc_t *enc);
MTLStages       core_cmd_enc_pre_frag_stages(const bs_core_cmd_enc_t *enc);
MTLRenderStages core_cmd_enc_arg_render_stages(const bs_core_cmd_enc_t *enc);
MTLMultisampleDepthResolveFilter core_cmd_enc_map_dres_filter(uint32_t mode);
void            core_cmd_enc_clear_pass_desc_refs(bs_core_cmd_enc_t *enc);
void            core_cmd_enc_reset_blit_ranges(bs_core_cmd_enc_t *enc);
void            core_cmd_enc_queue_ds_resolve(bs_core_cmd_enc_t *enc, id<MTLTexture> res_tex,
                                              NSUInteger r_lvl, NSUInteger r_slc,
                                              id<MTLTexture> tex, NSUInteger lvl, NSUInteger slc,
                                              uint32_t mode, int is_stencil);
int             core_cmd_enc_bind_buf_addr(bs_core_cmd_enc_t *enc, uint32_t binding_index,
                                           uint64_t addr, int mark_dirty);
void            core_cmd_enc_note_compute_work(bs_core_cmd_enc_t *enc, MTLStages stage);
void            core_cmd_enc_note_non_render(bs_core_cmd_enc_t *enc);
void            core_cmd_enc_note_blit_hazard(bs_core_cmd_enc_t *enc,
                                              uint32_t src_key, uint32_t src_start, uint32_t src_end,
                                              uint32_t dst_key, uint32_t dst_start, uint32_t dst_end);
int             core_cmd_enc_ensure_unified_compute(bs_core_cmd_enc_t *enc, MTLStages before_stage,
                                                    uint32_t ts_kind, uint32_t ts_c0,
                                                    uint32_t ts_c1, uint32_t ts_c2,
                                                    uint32_t ts_w, uint32_t ts_h,
                                                    int no_render_bar);
id<MTL4ComputeCommandEncoder> NS_RETURNS_NOT_RETAINED core_cmd_enc_ensure_compute_for_rt(
    bs_core_cmd_enc_t *enc);
void            core_cmd_enc_trace_dispatch(bs_core_cmd_enc_t *enc, uint32_t pso_slot,
                                            uint32_t pso_gen, uint32_t gx, uint32_t gy, uint32_t gz,
                                            uint32_t lx, uint32_t ly, uint32_t lz,
                                            uint32_t is_ind, uint32_t ind_slot, uint32_t ind_off);
void            core_cmd_enc_trace_blit(bs_core_cmd_enc_t *enc);
void            core_cmd_enc_trace_render_pass(bs_core_cmd_enc_t *enc);

/* Layer 4.2: bs_core_command_bind.m intra-lane entry points */
void core_cmd_enc_check_manifest(bs_core_cmd_enc_t *enc,
                                 const bs_core_pso_manifest_t *mf,
                                 uint32_t pso_slot, uint32_t pso_gen,
                                 const char *op);
void core_cmd_enc_set_pso(bs_core_cmd_enc_t *enc, const bs_core_cmd_set_pso_ids_t *ids);
void core_cmd_enc_set_ds(bs_core_cmd_enc_t *enc, const bs_core_cmd_set_ds_ids_t *ids);
void core_cmd_enc_set_arg(bs_core_cmd_enc_t *enc, const bs_core_cmd_arg_ids_t *arg);
void core_cmd_enc_set_inline_bytes(bs_core_cmd_enc_t *enc, uint32_t binding_index,
                                   const void *data, uint32_t byte_len);

/* Layer 4.2: bs_core_command_pass.m intra-lane entry point */
void core_cmd_pass_begin(bs_core_cmd_enc_t *enc, const bs_core_pass_desc_t *desc,
                         const bs_core_pass_ext_t *ext, const bs_core_cmd_pass_ids_t *ids);

/* Layer 4.3a: bs_core_command_draw.m intra-lane entry points */
void core_cmd_enc_draw(bs_core_cmd_enc_t *enc, const bs_core_draw_t *p);
void core_cmd_enc_draw_indexed(bs_core_cmd_enc_t *enc, bs_buf_id ib_id,
                               const bs_core_draw_indexed_t *p);
void core_cmd_enc_draw_indirect(bs_core_cmd_enc_t *enc, bs_buf_id ind_id, bs_buf_id ib_id,
                                const bs_core_draw_indirect_t *p);
void core_cmd_enc_draw_mesh(bs_core_cmd_enc_t *enc, const bs_core_draw_mesh_t *p);
void core_cmd_enc_draw_mesh_indirect(bs_core_cmd_enc_t *enc, bs_buf_id ind_id,
                                     const bs_core_draw_mesh_indirect_t *p);
int  core_cmd_write_argbuf(bs_core_cmd_t *cmd, bs_buf_id dst_buf, uint32_t diag_slot,
                           uint32_t diag_gen, const bs_core_cmd_argbuf_entry_t *ents,
                           uint32_t entry_count);
void core_cmd_enc_set_viewport_scissor(bs_core_cmd_enc_t *enc, const bs_core_viewport_scissor_t *p);
void core_cmd_enc_set_viewports_scissors(bs_core_cmd_enc_t *enc,
                                         const bs_core_viewports_scissors_t *p);
void core_cmd_enc_set_raster_state(bs_core_cmd_enc_t *enc, const bs_core_raster_state_t *p);
void core_cmd_enc_set_visibility_mode(bs_core_cmd_enc_t *enc, uint32_t mode, uint64_t byte_offset);
void core_cmd_enc_set_vertex_amplification(bs_core_cmd_enc_t *enc, uint32_t count,
                                           const bs_core_vtx_amp_view_mapping_t *mappings);
void core_cmd_enc_set_color_attachment_map(bs_core_cmd_enc_t *enc, uint32_t count,
                                           const uint8_t *logical_to_physical);
void core_cmd_enc_set_tile_pso(bs_core_cmd_enc_t *enc, bs_tile_pso_id tile_pso);
void core_cmd_enc_set_tile_threadgroup_mem(bs_core_cmd_enc_t *enc, uint32_t len, uint32_t off,
                                           uint32_t idx);
void core_cmd_enc_dispatch_tile(bs_core_cmd_enc_t *enc, uint32_t tw, uint32_t th);
int  core_cmd_enc_get_tile_size(bs_core_cmd_enc_t *enc, uint32_t *out_w, uint32_t *out_h);
void core_cmd_enc_barrier(bs_core_cmd_enc_t *enc);
void core_cmd_enc_stage_barrier(bs_core_cmd_enc_t *enc, const bs_core_stage_barrier_t *p);
void core_cmd_enc_intrapass_barrier(bs_core_cmd_enc_t *enc, uint32_t after_stages,
                                    uint32_t before_stages, uint32_t visibility_opts);
void core_cmd_enc_producer_barrier(bs_core_cmd_enc_t *enc, uint32_t after_stages,
                                   uint32_t before_queue_stages, uint32_t visibility_opts);

/* Layer 4.3b: bs_core_command_compute.m intra-lane entry points */
void core_cmd_enc_dispatch(bs_core_cmd_enc_t *enc, bs_cpso_id cpso_id, uint32_t diag_oob,
                           const bs_core_dispatch_t *p);
void core_cmd_enc_dispatch_indirect(bs_core_cmd_enc_t *enc, bs_cpso_id cpso_id, bs_buf_id ind_buf,
                                    uint32_t diag_oob, const bs_core_dispatch_indirect_t *p);
void core_cmd_enc_blit_copy(bs_core_cmd_enc_t *enc, const bs_core_cmd_blit_ids_t *ids,
                            const bs_core_blit_copy_t *p);
int  core_cmd_enc_upload_buffer(bs_core_cmd_enc_t *enc, bs_buf_id dst_buf, uint32_t dst_offset,
                                const void *src, uint32_t byte_size);
int  core_cmd_enc_copy_tex_bounce(bs_core_cmd_enc_t *enc, bs_tex_id src_tex, bs_tex_id dst_tex,
                                  const bs_core_tex_bounce_t *desc);
int  core_cmd_enc_gen_mipmaps(bs_core_cmd_enc_t *enc, bs_tex_id tex_id);
int  core_cmd_enc_rt_build_as_ids(bs_core_cmd_enc_t *enc, bs_as_id dst_as,
                                  const bs_core_rt_build_ids_t *desc,
                                  bs_buf_id scratch_buf, uint64_t scratch_offset);
int  core_cmd_enc_rt_refit_as_ids(bs_core_cmd_enc_t *enc, bs_as_id src_as, bs_as_id dst_as,
                                  const bs_core_rt_build_ids_t *desc,
                                  bs_buf_id scratch_buf, uint64_t scratch_offset);
int  core_cmd_enc_rt_copy_as(bs_core_cmd_enc_t *enc, bs_as_id src_as, bs_as_id dst_as);
int  core_cmd_enc_rt_write_compacted_size(bs_core_cmd_enc_t *enc, bs_as_id as_id, bs_buf_id dst_buf,
                                          uint64_t byte_offset);
int  core_cmd_enc_rt_compact_as(bs_core_cmd_enc_t *enc, bs_as_id src_as, bs_as_id dst_as);
int  core_cmd_enc_dispatch_ml(bs_core_cmd_enc_t *enc, const bs_core_cmd_ml_dispatch_t *desc);
int  core_cmd_enc_readback_cpu_buf(bs_core_cmd_t *cmd, id<MTLBuffer> src_buf,
                                   uint32_t src_slot, uint64_t src_offset,
                                   void *dst_cpu, uint32_t byte_size);
int  core_cmd_readback_texture(bs_core_cmd_t *cmd, bs_tex_id tex_id, uint8_t is_drawable,
                               uint32_t diag_slot, uint32_t diag_gen, uint32_t width,
                               uint32_t height, uint32_t bytes_per_row, void *dst_cpu,
                               uint32_t byte_size);
int  core_cmd_readback_buffer(bs_core_cmd_t *cmd, bs_buf_id buf_id, uint64_t src_offset,
                              void *dst_cpu, uint32_t byte_size);
int  core_cmd_enc_profile_frame(bs_core_cmd_enc_t *enc, const char *out_path, uint32_t precise_disps);

#endif /* BS_CORE_COMMAND_INTERNAL_H */
