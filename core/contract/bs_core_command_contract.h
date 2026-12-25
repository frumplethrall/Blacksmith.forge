/*
 * Blacksmith/core/contract/bs_core_command_contract.h
 * Pure-C23 Core Command Lane Contract (core_command, Core Lane 4).
 *
 * Sealed Metal 4 command encoder, argument table, draw/dispatch/blit, and
 * GPU-encoded ICB contract handed to Tongs and Anvil (Rev 25 [A4]).
 *
 * ZERO Metal, Objective-C, Swift, C++, Forge, Nibbler, or guest-API headers.
 */
#ifndef BS_CORE_COMMAND_CONTRACT_H
#define BS_CORE_COMMAND_CONTRACT_H

#include "bs_core_abi.h"
#include "bs_abi_handles.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_CORE_CMD_CONTRACT_ABI_V1 1u

typedef struct bs_core_cmd     bs_core_cmd_t;
typedef struct bs_core_cmd_enc bs_core_cmd_enc_t; /* Per-recording-stream handle [A4] */

typedef struct bs_core_icb_stats {
    uint64_t exec_batches;
    uint64_t exec_draws;
    uint64_t did_exec_batches;
    uint64_t did_exec_draws;
    uint64_t cpu_batches;
    uint64_t cpu_draws;
    uint64_t did_miss_ts;
    uint64_t did_miss_mask;
    uint64_t did_miss_addr;
    uint64_t did_miss_noent;
    uint64_t miss_no_icb;
    uint64_t miss_cap;
    uint64_t plain_miss_noent;
    uint64_t fused_batches;
    uint64_t internal_barriers;
} bs_core_icb_stats_t;

typedef struct bs_core_cmd_tex_rb_region {
    uint32_t slice;
    uint32_t mip_level;
    uint32_t x_origin;
    uint32_t y_origin;
    uint32_t z_origin;
    uint32_t w;
    uint32_t h;
    uint32_t bpr;
} bs_core_cmd_tex_rb_region_t;

typedef struct bs_core_cmd_pass_ids {
    bs_tex_id      color_id;
    bs_tex_id      depth_id;
    bs_tex_id      resolve_id;
    bs_tex_id      extra_ids[BS_CORE_MAX_COLOR_ATTS - 1u];
    bs_tex_id      extra_resolve_ids[BS_CORE_MAX_COLOR_ATTS - 1u];
    bs_buf_id      vis_buf_id;
    bs_rate_map_id rate_map_id;
    bs_tex_id      depth_resolve_id;
    uint8_t        color_is_drawable;
    uint8_t        color_requested;
    uint8_t        depth_requested;
    uint8_t        resolve_requested;
    uint8_t        extra_requested[BS_CORE_MAX_COLOR_ATTS - 1u];
    uint8_t        extra_resolve_requested[BS_CORE_MAX_COLOR_ATTS - 1u];
} bs_core_cmd_pass_ids_t;

typedef struct bs_core_cmd_argbuf_entry {
    uint32_t kind;        /* BS_CORE_ARGBUF_* */
    uint32_t byte_offset;
    uint64_t handle_raw;  /* Option A bs_*_id.raw */
    uint64_t extra_u64;
    uint32_t diag_slot;
    uint32_t diag_gen;
} bs_core_cmd_argbuf_entry_t;

typedef struct bs_core_cmd_blit_ids {
    bs_buf_id src_buf;
    bs_buf_id dst_buf;
    bs_tex_id src_tex;
    bs_tex_id dst_tex;
    uint8_t   src_is_uma;
    uint8_t   dst_is_uma;
} bs_core_cmd_blit_ids_t;

typedef struct bs_core_cmd_contract_v1 {
    uint32_t size;
    uint32_t abi_version;

    void               (*get_stats)(const bs_core_cmd_t *cmd, bs_core_cmd_stats_t *out);
    bs_core_cmd_enc_t *(*enc_create)(bs_core_cmd_t *cmd, uint32_t enc_stats_enable);
    void               (*enc_destroy)(bs_core_cmd_enc_t *enc);
    bs_core_cmd_enc_t *(*enc_primary)(const bs_core_cmd_t *cmd);
    void               (*enc_begin)(bs_core_cmd_enc_t *enc);
    void               (*enc_end)(bs_core_cmd_enc_t *enc);
    void               (*enc_get_receipts)(const bs_core_cmd_enc_t *enc, bs_core_enc_receipts_t *out);
    void               (*enc_begin_pass)(bs_core_cmd_enc_t *enc, const bs_core_pass_desc_t *desc,
                                         const bs_core_pass_ext_t *ext,
                                         const bs_core_cmd_pass_ids_t *ids);
    void               (*enc_end_pass)(bs_core_cmd_enc_t *enc);
    void               (*enc_set_pso)(bs_core_cmd_enc_t *enc, const bs_core_cmd_set_pso_ids_t *ids);
    void               (*enc_set_ds)(bs_core_cmd_enc_t *enc, const bs_core_cmd_set_ds_ids_t *ids);
    void               (*enc_set_arg)(bs_core_cmd_enc_t *enc, const bs_core_cmd_arg_ids_t *arg);
    void               (*enc_set_inline_bytes)(bs_core_cmd_enc_t *enc, uint32_t binding_index,
                                               const void *data, uint32_t byte_len);
    int                (*upload_texture)(bs_core_cmd_t *cmd, bs_core_cmd_enc_t *enc_or_null,
                                         bs_tex_id tex_id, const bs_core_upload_tex_desc_t *desc,
                                         const void *src_data, uint32_t byte_len);

    void (*enc_draw)(bs_core_cmd_enc_t *enc, const bs_core_draw_t *p);
    void (*enc_draw_indexed)(bs_core_cmd_enc_t *enc, bs_buf_id ib_id,
                             const bs_core_draw_indexed_t *p);
    void (*enc_draw_indirect)(bs_core_cmd_enc_t *enc, bs_buf_id ind_id, bs_buf_id ib_id,
                              const bs_core_draw_indirect_t *p);
    void (*enc_draw_mesh)(bs_core_cmd_enc_t *enc, const bs_core_draw_mesh_t *p);
    void (*enc_draw_mesh_indirect)(bs_core_cmd_enc_t *enc, bs_buf_id ind_id,
                                   const bs_core_draw_mesh_indirect_t *p);
    int  (*write_argbuf)(bs_core_cmd_t *cmd, bs_buf_id dst_buf, uint32_t diag_slot,
                         uint32_t diag_gen, const bs_core_cmd_argbuf_entry_t *ents,
                         uint32_t entry_count);
    void (*enc_set_viewport_scissor)(bs_core_cmd_enc_t *enc, const bs_core_viewport_scissor_t *p);
    void (*enc_set_viewports_scissors)(bs_core_cmd_enc_t *enc,
                                       const bs_core_viewports_scissors_t *p);
    void (*enc_set_raster_state)(bs_core_cmd_enc_t *enc, const bs_core_raster_state_t *p);
    void (*enc_set_visibility_mode)(bs_core_cmd_enc_t *enc, uint32_t mode, uint64_t byte_offset);
    void (*enc_set_vertex_amplification)(bs_core_cmd_enc_t *enc, uint32_t count,
                                         const bs_core_vtx_amp_view_mapping_t *mappings);
    void (*enc_set_color_attachment_map)(bs_core_cmd_enc_t *enc, uint32_t count,
                                         const uint8_t *logical_to_physical);
    void (*enc_set_tile_pso)(bs_core_cmd_enc_t *enc, bs_tile_pso_id tile_pso);
    void (*enc_set_tile_threadgroup_mem)(bs_core_cmd_enc_t *enc, uint32_t len, uint32_t off,
                                         uint32_t idx);
    void (*enc_dispatch_tile)(bs_core_cmd_enc_t *enc, uint32_t tw, uint32_t th);
    int  (*enc_get_tile_size)(bs_core_cmd_enc_t *enc, uint32_t *out_w, uint32_t *out_h);
    void (*enc_barrier)(bs_core_cmd_enc_t *enc);
    void (*enc_stage_barrier)(bs_core_cmd_enc_t *enc, const bs_core_stage_barrier_t *p);
    void (*enc_intrapass_barrier)(bs_core_cmd_enc_t *enc, uint32_t after_stages,
                                  uint32_t before_stages, uint32_t visibility_opts);
    void (*enc_producer_barrier)(bs_core_cmd_enc_t *enc, uint32_t after_stages,
                                 uint32_t before_queue_stages, uint32_t visibility_opts);
    void (*enc_dispatch)(bs_core_cmd_enc_t *enc, bs_cpso_id cpso_id, uint32_t diag_oob,
                         const bs_core_dispatch_t *p);
    void (*enc_dispatch_indirect)(bs_core_cmd_enc_t *enc, bs_cpso_id cpso_id, bs_buf_id ind_buf,
                                  uint32_t diag_oob, const bs_core_dispatch_indirect_t *p);
    void (*enc_blit_copy)(bs_core_cmd_enc_t *enc, const bs_core_cmd_blit_ids_t *ids,
                          const bs_core_blit_copy_t *p);
    int  (*enc_upload_buffer)(bs_core_cmd_enc_t *enc, bs_buf_id dst_buf, uint32_t dst_offset,
                              const void *src, uint32_t byte_size);
    int  (*enc_copy_tex_bounce)(bs_core_cmd_enc_t *enc, bs_tex_id src_tex, bs_tex_id dst_tex,
                                const bs_core_tex_bounce_t *desc);
    int  (*enc_rt_build_as)(bs_core_cmd_enc_t *enc, bs_as_id dst_as,
                            const bs_core_rt_build_ids_t *desc,
                            bs_buf_id scratch_buf, uint64_t scratch_offset);
    int  (*enc_rt_refit_as)(bs_core_cmd_enc_t *enc, bs_as_id src_as, bs_as_id dst_as,
                            const bs_core_rt_build_ids_t *desc,
                            bs_buf_id scratch_buf, uint64_t scratch_offset);
    int  (*enc_rt_copy_as)(bs_core_cmd_enc_t *enc, bs_as_id src_as, bs_as_id dst_as);
    int  (*enc_rt_write_compacted_size)(bs_core_cmd_enc_t *enc, bs_as_id as_id, bs_buf_id dst_buf,
                                        uint64_t byte_offset);
    int  (*enc_rt_compact_as)(bs_core_cmd_enc_t *enc, bs_as_id src_as, bs_as_id dst_as);
    int  (*enc_dispatch_ml)(bs_core_cmd_enc_t *enc, const bs_core_cmd_ml_dispatch_t *desc);
    int  (*readback_texture)(bs_core_cmd_t *cmd, bs_tex_id tex_id, uint8_t is_drawable,
                             uint32_t diag_slot, uint32_t diag_gen, uint32_t width, uint32_t height,
                             uint32_t bytes_per_row, void *dst_cpu, uint32_t byte_size);
    int  (*readback_buffer)(bs_core_cmd_t *cmd, bs_buf_id buf_id, uint64_t src_offset,
                            void *dst_cpu, uint32_t byte_size);
    int  (*enc_profile_frame)(bs_core_cmd_enc_t *enc, const char *out_path, uint32_t precise_disps);
    int  (*enc_gen_mipmaps)(bs_core_cmd_enc_t *enc, bs_tex_id tex_id);
} bs_core_cmd_contract_v1_t;

const bs_core_cmd_contract_v1_t *bs_core_cmd_get_contract_v1(void);

#ifdef __cplusplus
}
#endif

#endif /* BS_CORE_COMMAND_CONTRACT_H */
