/*
 * Blacksmith/forge/contract/bs_forge_frame_contract.h
 * Forge Doorway: forge_frame -> Anvil (Rev 25 Kind 9).
 *
 * Pure-C23 const function-pointer table resolved at boot/create time straight into
 * Anvil (TBDR render graph, pass-signature fusion [A2], HSR/imageblock tracking,
 * Option A placement heaps, per-stream op-packets & MetalFX/PostFX execution [A1]/[A4])
 * with ZERO forwarding wrappers and ZERO per-call lookup.
 *
 * ZERO Metal, Objective-C, Swift, C++, guest-API, or Core internal headers.
 */
#ifndef BS_FORGE_FRAME_CONTRACT_H
#define BS_FORGE_FRAME_CONTRACT_H

#include "bs_anvil.h"
#include "bs_core_abi.h"
#include "bs_abi_handles.h"
#include "bs_abi_pass_sig.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_FORGE_FRAME_CONTRACT_ABI_V1 1u
#define BS_FORGE_SERVICE_FRAME_V1      "forge.frame.v1"

struct bs_anvil_cast_contract_v1;

typedef struct bs_forge_frame_contract_v1 {
    uint32_t size;
    uint32_t abi_version;

    /* Stateless format, pass-signature fusion [A2], imageblock & HSR helpers */
    uint32_t (*fmt_block_info)(uint32_t mtl_fmt, uint32_t *out_bw, uint32_t *out_bh);
    uint32_t (*fmt_bpp)(uint32_t mtl_fmt);
    uint32_t (*fmt_strip_srgb)(uint32_t mtl_fmt);
    int      (*pass_sig_can_fuse)(const bs_pass_sig_t *a, const bs_pass_sig_t *b);
    int      (*pass_sig_can_fuse_ex)(const bs_pass_sig_t *a, const bs_pass_sig_t *b,
                                     uint32_t tg_mem_bytes);
    uint32_t (*imageblock_bpp)(const bs_pass_sig_t *sig);
    int      (*tile_budget_fits)(const bs_pass_sig_t *sig, uint32_t tg_mem_bytes,
                                 uint32_t *out_tile_bytes);
    int      (*tile_budget_fits_for)(const bs_anvil_t *anvil, const bs_pass_sig_t *sig,
                                     uint32_t tg_mem_bytes, uint32_t *out_tile_bytes);
    uint32_t (*hsr_bucket)(int blend_enabled, int alpha_test_or_discard, int depth_write);
    uint32_t (*pso_tbdr_lane)(bs_pso_id pso_id);

    /* Shared Anvil lifecycle, frame-end, stats, P3b texture registry & Option A placement heap */
    void (*destroy)(bs_anvil_t *anvil, uint64_t retire_serial);
    const struct bs_anvil_cast_contract_v1 *(*cast_get_contract_v1)(void);
    void (*end_frame)(bs_anvil_t *anvil);
    void (*get_stats)(const bs_anvil_t *anvil, bs_anvil_stats_t *out_stats);
    void (*register_tex)(bs_anvil_t *anvil, uint32_t slot, uint32_t gen, bs_tex_id tex_id,
                         uint32_t w, uint32_t h, uint32_t mtl_fmt,
                         uint32_t mips, uint32_t samples, uint8_t flags);
    void (*register_tex_view)(bs_anvil_t *anvil, uint32_t view_slot, uint32_t view_gen,
                              bs_tex_id view_tex_id, uint32_t parent_slot,
                              uint32_t mtl_fmt, uint32_t mips);
    void (*destroy_tex)(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc_or_null, uint32_t slot);
    void (*mark_tex_cleared)(bs_anvil_t *anvil, uint32_t slot);
    void (*set_tex_pinned)(bs_anvil_t *anvil, uint32_t slot, int pinned);
    void (*resolve_tex)(const bs_anvil_t *anvil, uint32_t log_slot, uint32_t log_gen,
                        uint32_t *out_slot, uint32_t *out_gen, bs_tex_id *out_tex_id);
    int  (*get_tex_info)(const bs_anvil_t *anvil, uint32_t slot, bs_anvil_tex_info_t *out);
    int  (*tex_is_remapped)(const bs_anvil_t *anvil, uint32_t slot);
    int  (*tex_is_memoryless)(const bs_anvil_t *anvil, uint32_t slot);
    int  (*copy_tex)(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                     uint32_t src_slot, uint32_t src_gen, uint32_t src_xy,
                     uint32_t dst_slot, uint32_t dst_gen, uint32_t dst_xy,
                     uint32_t width, uint32_t height, uint32_t mip_slice_pack,
                     int src_used_later);
    int  (*heap_pool_init)(bs_anvil_t *anvil, uint64_t byte_size, uint32_t storage_mode);
    int  (*heap_pool_alloc_buf)(bs_anvil_t *anvil, uint64_t byte_size,
                                const void *init_data, uint32_t init_len,
                                bs_buf_id *out_buf, struct bs_core_heap_alloc *out_alloc);
    int  (*heap_pool_alloc_tex)(bs_anvil_t *anvil, const struct bs_core_texture_desc *desc,
                                bs_tex_id *out_tex, struct bs_core_heap_alloc *out_alloc);
    int  (*heap_pool_release_buf)(bs_anvil_t *anvil, bs_buf_id buf_id,
                                  const struct bs_core_heap_alloc *alloc);
    int  (*heap_pool_release_tex)(bs_anvil_t *anvil, bs_tex_id tex_id,
                                  const struct bs_core_heap_alloc *alloc);
    int  (*heap_pool_stats)(const bs_anvil_t *anvil, struct bs_core_heap_stats *out_stats);
    void (*optimize_pass_ops)(bs_anvil_t *anvil, struct bs_core_pass_desc *bp,
                              uint32_t color0_log_slot, uint32_t depth_log_slot,
                              const uint32_t *extra_log_slots,
                              int color0_used_later, int depth_dead_after_pass,
                              int color0_dead_after_pass, uint32_t extra_dead_mask);

    /* Per-recording-stream handle [A4]: deferred clears, op-packets [A1] & merge */
    bs_anvil_stream_t *(*stream_create)(bs_anvil_t *anvil);
    void               (*stream_destroy)(bs_anvil_stream_t *stream);
    void               (*stream_reset)(bs_anvil_stream_t *stream);
    void               (*stream_get_stats)(const bs_anvil_stream_t *stream,
                                           bs_anvil_stream_stats_t *out_stats);
    void     (*stream_defer_clear)(bs_anvil_stream_t *stream, struct bs_core_cmd_enc *enc,
                                   uint32_t slot, uint32_t gen, bs_tex_id tex_id,
                                   const float rgba[4]);
    int      (*stream_consume_clear)(bs_anvil_stream_t *stream, uint32_t slot, float out_rgba[4]);
    void     (*stream_defer_depth_clear)(bs_anvil_stream_t *stream, struct bs_core_cmd_enc *enc,
                                         uint32_t slot, uint32_t gen, bs_tex_id tex_id,
                                         float depth, uint32_t stencil_pack);
    void     (*stream_defer_stencil_clear)(bs_anvil_stream_t *stream, struct bs_core_cmd_enc *enc,
                                           uint32_t slot, uint32_t gen, bs_tex_id tex_id,
                                           uint32_t stencil_pack);
    int      (*stream_consume_depth_clear)(bs_anvil_stream_t *stream, uint32_t slot,
                                           float *out_depth, uint32_t *out_stencil_pack);
    int      (*stream_has_pending_clears)(const bs_anvil_stream_t *stream);
    int      (*stream_can_defer_clear)(const bs_anvil_stream_t *stream, uint32_t color_count,
                                       int want_ds, uint32_t depth_slot);
    uint32_t (*stream_pending_color_count)(const bs_anvil_stream_t *stream);
    uint32_t (*stream_pending_color_slot)(const bs_anvil_stream_t *stream, uint32_t idx);
    int      (*stream_pending_depth_info)(const bs_anvil_stream_t *stream, uint32_t *out_slot);
    void     (*stream_flush_clears)(bs_anvil_stream_t *stream, struct bs_core_cmd_enc *enc);
    int      (*stream_rec_pass_begin)(bs_anvil_stream_t *stream, const bs_pass_sig_t *sig,
                                      const struct bs_core_pass_desc *desc,
                                      const struct bs_core_pass_ext *ext_or_null,
                                      const bs_anvil_pass_ids_t *ids);
    int      (*stream_rec_pass_end)(bs_anvil_stream_t *stream);
    int      (*stream_rec_barrier)(bs_anvil_stream_t *stream);
    int      (*stream_rec_stage_barrier)(bs_anvil_stream_t *stream,
                                         uint32_t after_stages, uint32_t before_stages);
    int      (*stream_rec_intrapass_barrier)(bs_anvil_stream_t *stream,
                                             uint32_t after_stages, uint32_t before_stages,
                                             uint32_t visibility_opts);
    int      (*stream_rec_producer_barrier)(bs_anvil_stream_t *stream,
                                            uint32_t after_stages, uint32_t before_queue_stages,
                                            uint32_t visibility_opts);
    int      (*stream_rec_blit_copy)(bs_anvil_stream_t *stream,
                                     const bs_anvil_blit_ids_t *ids,
                                     const struct bs_core_blit_copy *cp);
    int      (*stream_rec_upload_buf)(bs_anvil_stream_t *stream, bs_buf_id dst_buf,
                                      uint32_t dst_offset, const void *src, uint32_t byte_size);
    int      (*stream_rec_tex_bounce)(bs_anvil_stream_t *stream, bs_tex_id src_tex,
                                      bs_tex_id dst_tex, const struct bs_core_tex_bounce *desc);
    int      (*stream_rec_tile_dispatch)(bs_anvil_stream_t *stream, bs_tile_pso_id tile_pso,
                                         uint32_t tg_mem_bytes, uint32_t tg_mem_index,
                                         uint32_t threads_w, uint32_t threads_h);
    int      (*stream_rec_polish_fx)(bs_anvil_stream_t *stream, bs_fx_id fx_id,
                                     const bs_anvil_polish_fx_ids_t *tex_ids,
                                     const struct bs_core_fx_encode *params);
    int      (*stream_rec_polish_postfx)(bs_anvil_stream_t *stream, uint32_t phase,
                                         const bs_anvil_polish_pfx_ids_t *tex_ids,
                                         const bs_polish_pfx_frame_desc_t *frame);
    int      (*stream_rec_polish_takeover)(bs_anvil_stream_t *stream,
                                           const bs_anvil_polish_takeover_ids_t *tex_ids,
                                           const bs_polish_pfx_takeover_desc_t *desc);
    void     (*stream_note_hsr_draw)(bs_anvil_stream_t *stream, uint32_t hsr_bucket);
    void     (*stream_set_tvb_limit)(bs_anvil_stream_t *stream, uint32_t max_prim_weight);
    void     (*stream_note_pso_draw)(bs_anvil_stream_t *stream, bs_pso_id pso_id,
                                     uint32_t prim_weight);
    int      (*stream_execute)(bs_anvil_stream_t *stream, struct bs_core_cmd_enc *enc);
    int      (*merge_streams)(bs_anvil_t *anvil, bs_anvil_stream_t *const *streams,
                              uint32_t stream_count, struct bs_core_cmd_enc *enc);

    /* Direct immediate emitters onto an active core_command encoder */
    int  (*emit_begin_pass)(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                            const struct bs_core_pass_desc *desc,
                            const struct bs_core_pass_ext *ext_or_null,
                            const bs_anvil_pass_ids_t *ids);
    int  (*emit_end_pass)(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc);
    int  (*emit_barrier)(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc);
    int  (*emit_stage_barrier)(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                               uint32_t after_stages, uint32_t before_stages);
    int  (*emit_intrapass_barrier)(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                                   uint32_t after_stages, uint32_t before_stages,
                                   uint32_t visibility_opts);
    int  (*emit_producer_barrier)(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                                  uint32_t after_stages, uint32_t before_queue_stages,
                                  uint32_t visibility_opts);
    int  (*emit_blit_copy)(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                           const bs_anvil_blit_ids_t *ids,
                           const struct bs_core_blit_copy *cp);
    int  (*emit_upload_buf)(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                            bs_buf_id dst_buf, uint32_t dst_offset,
                            const void *src, uint32_t byte_size);
    int  (*emit_tile_dispatch)(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                               bs_tile_pso_id tile_pso, uint32_t tg_mem_bytes,
                               uint32_t tg_mem_index, uint32_t threads_w, uint32_t threads_h);
    int  (*get_tile_size)(const bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                          uint32_t *out_tile_w, uint32_t *out_tile_h);
    int  (*emit_polish_fx)(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                           bs_fx_id fx_id, const bs_anvil_polish_fx_ids_t *tex_ids,
                           const struct bs_core_fx_encode *params);
    int  (*emit_polish_postfx)(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                               uint32_t phase, const bs_anvil_polish_pfx_ids_t *tex_ids,
                               const bs_polish_pfx_frame_desc_t *frame);
    int  (*emit_polish_takeover)(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                                 const bs_anvil_polish_takeover_ids_t *tex_ids,
                                 const bs_polish_pfx_takeover_desc_t *desc);
    int  (*emit_polish_alias_selftest)(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                                       bs_tex_id out_a_id, bs_tex_id out_b_id,
                                       uint32_t width, uint32_t height);

    /* Direct A -> B core_command encoder lifecycle, state, draw/dispatch, upload & readback
     * (passes, barriers, blits, tiles & MetalFX/PostFX remain strictly Anvil-owned above). */
    void                    (*cmd_get_stats)(const struct bs_core_cmd *cmd, bs_core_cmd_stats_t *out);
    struct bs_core_cmd_enc *(*enc_create)(struct bs_core_cmd *cmd, uint32_t enc_stats_enable);
    void                    (*enc_destroy)(struct bs_core_cmd_enc *enc);
    struct bs_core_cmd_enc *(*enc_primary)(const struct bs_core_cmd *cmd);
    void (*enc_begin)(struct bs_core_cmd_enc *enc);
    void (*enc_end)(struct bs_core_cmd_enc *enc);
    void (*enc_get_receipts)(const struct bs_core_cmd_enc *enc, bs_core_enc_receipts_t *out);
    void (*enc_set_pso)(struct bs_core_cmd_enc *enc, const bs_core_cmd_set_pso_ids_t *ids);
    void (*enc_set_ds)(struct bs_core_cmd_enc *enc, const bs_core_cmd_set_ds_ids_t *ids);
    void (*enc_set_arg)(struct bs_core_cmd_enc *enc, const bs_core_cmd_arg_ids_t *arg);
    void (*enc_set_inline_bytes)(struct bs_core_cmd_enc *enc, uint32_t binding_index,
                                 const void *data, uint32_t byte_len);
    int  (*upload_texture)(struct bs_core_cmd *cmd, struct bs_core_cmd_enc *enc_or_null,
                           bs_tex_id tex_id, const bs_core_upload_tex_desc_t *desc,
                           const void *src_data, uint32_t byte_len);
    void (*enc_draw)(struct bs_core_cmd_enc *enc, const bs_core_draw_t *p);
    void (*enc_draw_indexed)(struct bs_core_cmd_enc *enc, bs_buf_id ib_id,
                             const bs_core_draw_indexed_t *p);
    void (*enc_draw_indirect)(struct bs_core_cmd_enc *enc, bs_buf_id ind_id, bs_buf_id ib_id,
                              const bs_core_draw_indirect_t *p);
    void (*enc_draw_mesh)(struct bs_core_cmd_enc *enc, const bs_core_draw_mesh_t *p);
    void (*enc_draw_mesh_indirect)(struct bs_core_cmd_enc *enc, bs_buf_id ind_id,
                                   const bs_core_draw_mesh_indirect_t *p);
    void (*enc_set_viewport_scissor)(struct bs_core_cmd_enc *enc, const bs_core_viewport_scissor_t *p);
    void (*enc_set_viewports_scissors)(struct bs_core_cmd_enc *enc,
                                       const bs_core_viewports_scissors_t *p);
    void (*enc_set_raster_state)(struct bs_core_cmd_enc *enc, const bs_core_raster_state_t *p);
    void (*enc_set_visibility_mode)(struct bs_core_cmd_enc *enc, uint32_t mode, uint64_t byte_offset);
    void (*enc_set_vertex_amplification)(struct bs_core_cmd_enc *enc, uint32_t count,
                                         const bs_core_vtx_amp_view_mapping_t *mappings);
    void (*enc_set_color_attachment_map)(struct bs_core_cmd_enc *enc, uint32_t count,
                                         const uint8_t *logical_to_physical);
    void (*enc_dispatch)(struct bs_core_cmd_enc *enc, bs_cpso_id cpso_id, uint32_t diag_oob,
                         const bs_core_dispatch_t *p);
    void (*enc_dispatch_indirect)(struct bs_core_cmd_enc *enc, bs_cpso_id cpso_id, bs_buf_id ind_id,
                                  uint32_t diag_oob, const bs_core_dispatch_indirect_t *p);
    int  (*enc_rt_build_as)(struct bs_core_cmd_enc *enc, bs_as_id dst_as,
                            const bs_core_rt_build_ids_t *desc,
                            bs_buf_id scratch_buf, uint64_t scratch_offset);
    int  (*enc_rt_refit_as)(struct bs_core_cmd_enc *enc, bs_as_id src_as, bs_as_id dst_as,
                            const bs_core_rt_build_ids_t *desc,
                            bs_buf_id scratch_buf, uint64_t scratch_offset);
    int  (*enc_rt_copy_as)(struct bs_core_cmd_enc *enc, bs_as_id src_as, bs_as_id dst_as);
    int  (*enc_rt_write_compacted_size)(struct bs_core_cmd_enc *enc, bs_as_id as_id, bs_buf_id dst_buf,
                                        uint64_t byte_offset);
    int  (*enc_rt_compact_as)(struct bs_core_cmd_enc *enc, bs_as_id src_as, bs_as_id dst_as);
    int  (*enc_dispatch_ml)(struct bs_core_cmd_enc *enc, const bs_core_cmd_ml_dispatch_t *desc);
    int  (*readback_texture)(struct bs_core_cmd *cmd, bs_tex_id tex_id, uint8_t is_drawable,
                             uint32_t diag_slot, uint32_t diag_gen, uint32_t width, uint32_t height,
                             uint32_t bytes_per_row, void *dst_cpu, uint32_t byte_size);
    int  (*readback_buffer)(struct bs_core_cmd *cmd, bs_buf_id buf_id, uint64_t src_offset,
                            void *dst_cpu, uint32_t byte_size);
    int  (*enc_profile_frame)(struct bs_core_cmd_enc *enc, const char *out_path, uint32_t precise_disps);
} bs_forge_frame_contract_v1_t;

/* Boot-published Anvil + Core Command + direct forge_frame doorway ("forge.frame.v1"). */
typedef struct bs_forge_frame_service_v1 {
    uint32_t                            size;
    uint32_t                            abi_version; /* BS_FORGE_FRAME_CONTRACT_ABI_V1 */
    struct bs_anvil                    *anvil;
    struct bs_core_cmd                 *cmd;
    const bs_forge_frame_contract_v1_t *vt;
} bs_forge_frame_service_v1_t;

/* Populates `out` at boot/create time with direct Anvil pointers. Returns 0 on OK. */
int bs_forge_frame_resolve_v1(bs_forge_frame_contract_v1_t *out);

/* Zero-overflow const doorway into Anvil's texture usage & memoryless policy (ABI v1). */
#define BS_FORGE_FRAME_TEX_POLICY_ABI_V1 1u

typedef struct bs_forge_frame_tex_policy_v1 {
    uint32_t size;
    uint32_t abi_version;
    void (*plan_tex_usage)(const bs_anvil_tex_usage_req_t *req, bs_anvil_tex_usage_plan_t *out);
    void (*register_tex_ex)(bs_anvil_t *anvil, uint32_t slot, uint32_t gen, bs_tex_id tex_id,
                            uint32_t w, uint32_t h, uint32_t mtl_fmt,
                            uint32_t mips, uint32_t samples, uint8_t flags,
                            const bs_anvil_tex_usage_plan_t *plan);
    int  (*tex_require_usage)(bs_anvil_t *anvil, uint32_t slot, uint32_t need_bits,
                              uint32_t *out_new_active_usage);
    void (*tex_note_pass_use)(bs_anvil_t *anvil, uint32_t slot, int transient_only);
    int  (*tex_note_external_read)(bs_anvil_t *anvil, uint32_t slot,
                                   uint32_t *out_new_active_usage);
    int  (*tex_should_promote_memless)(const bs_anvil_t *anvil, uint32_t slot);
    void (*get_tex_policy_stats)(const bs_anvil_t *anvil, bs_anvil_tex_policy_stats_t *out);
} bs_forge_frame_tex_policy_v1_t;

const bs_forge_frame_tex_policy_v1_t *bs_forge_frame_get_tex_policy_v1(void);

/* Zero-overflow const doorway into Anvil's placement-heap transient aliasing (ABI v1). */
#define BS_FORGE_FRAME_HEAP_ALIAS_ABI_V1 1u

typedef struct bs_forge_frame_heap_alias_v1 {
    uint32_t size;
    uint32_t abi_version;
    int  (*heap_plan_frame)(const bs_anvil_t *anvil,
                            const struct bs_core_heap_interval *reqs, uint32_t count,
                            uint64_t *out_offsets, uint8_t *out_aliases,
                            uint64_t *out_total_bytes, uint32_t *out_aliased_count);
    int  (*transient_acquire_tex)(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                                  const struct bs_core_texture_desc *desc,
                                  uint32_t scope_flags, uint64_t retire_serial,
                                  bs_tex_id *out_tex, uint32_t *out_handle);
    void (*transient_release_tex)(bs_anvil_t *anvil, uint32_t handle, uint64_t retire_serial);
    void (*transient_get_stats)(const bs_anvil_t *anvil, bs_anvil_heap_alias_stats_t *out_stats);
} bs_forge_frame_heap_alias_v1_t;

const bs_forge_frame_heap_alias_v1_t *bs_forge_frame_get_heap_alias_v1(void);

/* Zero-overflow const doorway into Anvil's subset/superset pass fusion (ABI v1). */
#define BS_FORGE_FRAME_PASS_FUSION_ABI_V1 1u

typedef struct bs_forge_frame_pass_fusion_v1 {
    uint32_t size;
    uint32_t abi_version;
    int  (*plan_pass_fusion)(const bs_anvil_t *anvil,
                             const bs_anvil_pass_spec_t *open_pass,
                             const bs_anvil_pass_spec_t *next_pass,
                             uint32_t fuse_flags,
                             bs_anvil_fusion_plan_t *out_plan);
    int  (*emit_color_attachment_map)(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                                      uint32_t count, const uint8_t *logical_to_physical);
    int  (*stream_rec_color_attachment_map)(bs_anvil_stream_t *stream, uint32_t count,
                                            const uint8_t *logical_to_physical);
    int  (*stream_rec_pass_begin_ex)(bs_anvil_stream_t *stream, const bs_pass_sig_t *sig,
                                     const struct bs_core_pass_desc *desc,
                                     const struct bs_core_pass_ext *ext_or_null,
                                     const bs_anvil_pass_ids_t *ids,
                                     uint32_t fuse_flags,
                                     bs_anvil_fusion_plan_t *out_plan);
    void (*get_fusion_stats)(const bs_anvil_t *anvil, bs_anvil_fusion_stats_t *out_stats);
} bs_forge_frame_pass_fusion_v1_t;

const bs_forge_frame_pass_fusion_v1_t *bs_forge_frame_get_pass_fusion_v1(void);

/* Zero-overflow const doorway into Anvil's stream & parallel pass stitching (ABI v1). */
#define BS_FORGE_FRAME_STREAM_STITCH_ABI_V1 1u

typedef struct bs_forge_frame_stream_stitch_v1 {
    uint32_t size;
    uint32_t abi_version;
    int  (*plan_parallel_stitch)(const bs_anvil_t *anvil,
                                 const bs_anvil_parallel_pass_info_t *segments,
                                 uint32_t seg_count,
                                 uint32_t *out_encoder_opts);
    int  (*merge_streams_parallel)(bs_anvil_t *anvil,
                                   bs_anvil_stream_t *const *streams,
                                   struct bs_core_cmd_enc *const *encs,
                                   uint32_t count);
    void (*get_stitch_stats)(const bs_anvil_t *anvil,
                             bs_anvil_stitch_stats_t *out_stats);
} bs_forge_frame_stream_stitch_v1_t;

const bs_forge_frame_stream_stitch_v1_t *bs_forge_frame_get_stream_stitch_v1(void);

/* Zero-overflow const doorway into Anvil's HSR draw bucketing & deferred subpass fusion (ABI v1). */
#define BS_FORGE_FRAME_HSR_DEFERRED_ABI_V1 1u

typedef struct bs_forge_frame_hsr_deferred_v1 {
    uint32_t size;
    uint32_t abi_version;
    int  (*plan_hsr_order)(bs_anvil_t *anvil,
                           const bs_anvil_hsr_draw_t *draws,
                           uint32_t count,
                           uint32_t *out_order,
                           bs_anvil_hsr_plan_t *out_plan);
    int  (*plan_deferred_fusion)(bs_anvil_t *anvil,
                                 const bs_anvil_rp_att_desc_t *atts,
                                 uint32_t att_cnt,
                                 const bs_anvil_subpass_desc_t *subs,
                                 uint32_t sub_cnt,
                                 bs_anvil_deferred_plan_t *out_plan);
    void (*get_hsr_deferred_stats)(const bs_anvil_t *anvil,
                                   bs_anvil_hsr_deferred_stats_t *out_stats);
} bs_forge_frame_hsr_deferred_v1_t;

const bs_forge_frame_hsr_deferred_v1_t *bs_forge_frame_get_hsr_deferred_v1(void);

/* Zero-overflow const doorway into Anvil's upload policy, mipgen, and legacy unpack (ABI v1). */
#define BS_FORGE_FRAME_UPLOAD_POLICY_ABI_V1 1u

typedef struct bs_forge_frame_upload_policy_v1 {
    uint32_t size;
    uint32_t abi_version;
    int  (*tex_note_upload)(bs_anvil_t *anvil, uint32_t slot, uint32_t *out_new_active_usage);
    int  (*tex_check_cold_demote)(bs_anvil_t *anvil, uint32_t slot, uint32_t *out_new_active_usage);
    int  (*emit_gen_mipmaps)(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc, bs_tex_id tex_id);
    int  (*stream_rec_gen_mipmaps)(bs_anvil_stream_t *stream, bs_tex_id tex_id);
    int  (*emit_unpack_tex)(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc, bs_cpso_id unpack_cpso,
                            bs_buf_id src_buf, bs_buf_id pal_buf_or_null, bs_tex_id dst_tex,
                            const bs_anvil_unpack_desc_t *desc);
    int  (*stream_rec_unpack_tex)(bs_anvil_stream_t *stream, bs_cpso_id unpack_cpso,
                                  bs_buf_id src_buf, bs_buf_id pal_buf_or_null, bs_tex_id dst_tex,
                                  const bs_anvil_unpack_desc_t *desc);
    void (*get_upload_stats)(const bs_anvil_t *anvil, bs_anvil_upload_stats_t *out_stats);
} bs_forge_frame_upload_policy_v1_t;

const bs_forge_frame_upload_policy_v1_t *bs_forge_frame_get_upload_policy_v1(void);

#ifdef __cplusplus
}
#endif

#endif /* BS_FORGE_FRAME_CONTRACT_H */
