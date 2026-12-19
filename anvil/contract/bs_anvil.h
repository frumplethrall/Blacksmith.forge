/*
 * Blacksmith/anvil/contract/bs_anvil.h
 * Spine Box: Anvil — TBDR Render Graph & Sole Owner of GPU Timeline Order (Rev 25 Kind 9).
 *
 * Pure C23 — ZERO Metal, ObjC, AppKit, Win32, Vulkan, Direct3D, or Core internal headers.
 * Calls strictly down into core_command_contract, core_memory_contract, core_polish_contract,
 * Bellows (bs_lock, bs_mem_ops), Nibbler write-only taps ("engine.rg"), and abi/.
 *
 * Concurrency [A4]: bs_anvil_t holds NO per-frame or per-recording state; every recording stream
 * owns its own op-packet buffer, deferred clear queue, and pass-fusion state inside
 * bs_anvil_stream_t, merged in submission order by bs_anvil_merge_streams().
 * Timeline [A1]: every render pass, barrier, blit, upload, tile dispatch, and MetalFX/PostFX
 * execution enters the GPU timeline as an Anvil op-packet.
 * Pass Fusion [A2]: Anvil fuses passes ONLY when their abi/bs_pass_sig_t signatures match.
 */
#ifndef BS_ANVIL_H
#define BS_ANVIL_H

#include "bs_abi_handles.h"
#include "bs_bellows_mem_ops.h"
#include "bs_abi_pass_sig.h"
#include "bs_abi_polish_types.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_ANVIL_OK           0
#define BS_ANVIL_ERR_INVALID -80
#define BS_ANVIL_ERR_NOMEM   -81
#define BS_ANVIL_ERR_FULL    -82

#define BS_ANVIL_MAX_SLOTS                65536u
#define BS_ANVIL_MAX_PEND_CLR             8u
#define BS_ANVIL_MAX_TILE_IB              32768u  /* Apple Silicon 32 KiB TBDR imageblock budget */
#define BS_ANVIL_MAX_COLOR_BPP_PER_SAMPLE 128u    /* Apple Silicon max color bytes/px/sample */
#define BS_ANVIL_TVB_SPLIT_WEIGHT_DEFAULT 262144u /* Default per-pass TVB primitive-weight fusion cap */

/* Texture flags tracked by Anvil's logical->physical P3b map */
#define BS_ANVIL_TEX_VALID      (1u << 0)
#define BS_ANVIL_TEX_IS_VIEW    (1u << 1)
#define BS_ANVIL_TEX_HAS_VIEWS  (1u << 2)
#define BS_ANVIL_TEX_CLEARED    (1u << 3)
#define BS_ANVIL_TEX_MEMORYLESS (1u << 4)
#define BS_ANVIL_TEX_PINNED     (1u << 5) /* Externally pinned (e.g. bindless): no P3b swap */

/* Apple Silicon TBDR Hidden Surface Removal (HSR) draw sort buckets */
typedef enum bs_anvil_hsr_bucket {
    BS_ANVIL_HSR_OPAQUE      = 0u, /* Front-to-back opaque: zero overdraw via TBDR HSR */
    BS_ANVIL_HSR_ALPHA_TEST  = 1u, /* Discard / alpha-test: breaks early-Z, runs after opaque */
    BS_ANVIL_HSR_TRANSPARENT = 2u  /* Blended draws: back-to-front after opaque + alpha-test */
} bs_anvil_hsr_bucket_t;

/* Tagged GPU timeline op-packet kinds [A1] */
typedef enum bs_anvil_op_kind {
    BS_ANVIL_OP_PASS_BEGIN        = 0u,
    BS_ANVIL_OP_PASS_END          = 1u,
    BS_ANVIL_OP_BARRIER           = 2u,
    BS_ANVIL_OP_STAGE_BARRIER     = 3u,
    BS_ANVIL_OP_INTRAPASS_BARRIER = 4u,
    BS_ANVIL_OP_PRODUCER_BARRIER  = 5u,
    BS_ANVIL_OP_BLIT_COPY         = 6u,
    BS_ANVIL_OP_UPLOAD_BUF        = 7u,
    BS_ANVIL_OP_TEX_BOUNCE        = 8u,
    BS_ANVIL_OP_TILE_DISPATCH     = 9u,
    BS_ANVIL_OP_POLISH_FX         = 10u,
    BS_ANVIL_OP_POLISH_POSTFX     = 11u,
    BS_ANVIL_OP_POLISH_TAKEOVER   = 12u,
    BS_ANVIL_OP_COUNT             = 13u
} bs_anvil_op_kind_t;

/* Forward-declared Core / Nibbler contracts (zero Core contract headers leaked into SDK) */
struct bs_core_res;
struct bs_core_memory_contract_v1;
struct bs_core_cmd;
struct bs_core_cmd_enc;
struct bs_core_cmd_contract_v1;
struct bs_core_polish;
struct bs_core_polish_contract_v1;
struct bs_core_texture_desc;
struct bs_core_heap_alloc;
struct bs_core_heap_stats;
struct bs_core_pass_desc;
struct bs_core_pass_ext;
struct bs_core_blit_copy;
struct bs_core_tex_bounce;
struct bs_core_fx_encode;
struct bs_nibbler;

/* Pure-C23 Option A handle bundles (abi/bs_abi_handles.h only — zero core/contract/ leak). */
typedef struct bs_anvil_pass_ids {
    bs_tex_id      color_id;
    bs_tex_id      depth_id;
    bs_tex_id      resolve_id;
    bs_tex_id      extra_ids[BS_ABI_MAX_COLOR_ATTS - 1u];
    bs_tex_id      extra_resolve_ids[BS_ABI_MAX_COLOR_ATTS - 1u];
    bs_buf_id      vis_buf_id;
    bs_rate_map_id rate_map_id;
    bs_tex_id      depth_resolve_id;
    uint8_t        color_is_drawable;
    uint8_t        color_requested;
    uint8_t        depth_requested;
    uint8_t        resolve_requested;
    uint8_t        extra_requested[BS_ABI_MAX_COLOR_ATTS - 1u];
    uint8_t        extra_resolve_requested[BS_ABI_MAX_COLOR_ATTS - 1u];
} bs_anvil_pass_ids_t;

typedef struct bs_anvil_blit_ids {
    bs_buf_id src_buf;
    bs_buf_id dst_buf;
    bs_tex_id src_tex;
    bs_tex_id dst_tex;
    uint8_t   src_is_uma;
    uint8_t   dst_is_uma;
} bs_anvil_blit_ids_t;

typedef struct bs_anvil_polish_fx_ids {
    bs_tex_id color_id;
    bs_tex_id output_id;
    bs_tex_id prev_color_id;
    bs_tex_id depth_id;
    bs_tex_id motion_id;
    bs_tex_id diffuse_albedo_id;
    bs_tex_id specular_albedo_id;
    bs_tex_id normal_id;
    bs_tex_id roughness_id;
} bs_anvil_polish_fx_ids_t;

typedef struct bs_anvil_polish_pfx_ids {
    bs_tex_id src_color_id;
    bs_tex_id dst_color_id;
    bs_tex_id depth_id;
    bs_tex_id motion_id;
} bs_anvil_polish_pfx_ids_t;

typedef struct bs_anvil_polish_takeover_ids {
    bs_tex_id src_id;
    bs_tex_id dst_id;
    bs_tex_id encode_id;
} bs_anvil_polish_takeover_ids_t;

typedef struct bs_anvil        bs_anvil_t;
typedef struct bs_anvil_stream bs_anvil_stream_t;

/* Optional notification when a logical texture slot is P3b-remapped or unswapped. */
typedef void (*bs_anvil_remap_fn_t)(void *user_ctx, uint32_t log_slot, uint32_t new_phys_slot);

typedef struct bs_anvil_deps {
    struct bs_core_res                       *res;       /* core_resource lane handle */
    const struct bs_core_memory_contract_v1  *mem_vt;    /* Slim core_memory_contract vtable */
    struct bs_core_cmd                       *cmd;       /* core_command lane handle */
    const struct bs_core_cmd_contract_v1     *cmd_vt;    /* core_command vtable */
    struct bs_core_polish                    *polish;    /* Optional core_polish lane handle [A1] */
    const struct bs_core_polish_contract_v1  *polish_vt; /* Optional core_polish vtable [A1] */
    struct bs_nibbler                        *nibbler;   /* Optional Nibbler write-only tap */
    bs_mem_t                                 *host_mem;  /* Optional Bellows host mem owner */
} bs_anvil_deps_t;

typedef struct bs_anvil_cfg {
    bs_anvil_remap_fn_t on_tex_remap;
    void               *user_ctx;
    /* Optional detected hardware-generation TBDR limits (0 -> default Apple Silicon ceilings). */
    uint32_t            max_tile_mem_bytes;
    uint32_t            max_color_bpp_per_sample;
} bs_anvil_cfg_t;

typedef struct bs_anvil_tex_info {
    bs_tex_id phys_tex;
    uint32_t  phys_slot;
    uint32_t  width;
    uint32_t  height;
    uint32_t  fmt;
    uint32_t  mips;
    uint32_t  samples;
    uint8_t   flags;
    uint8_t   pad_[3];
} bs_anvil_tex_info_t;

typedef struct bs_anvil_stats {
    uint32_t frame_seq;
    uint32_t tbdr_loads_elided;
    uint32_t tbdr_stores_elided;
    uint32_t tbdr_memoryless_tex;
    uint64_t passes_fused;
    uint64_t polish_ops_executed;
    uint64_t streams_merged;
    uint64_t fusion_splits_tbdr;
} bs_anvil_stats_t;

typedef struct bs_anvil_stream_stats {
    uint32_t ops_recorded;
    uint32_t ops_executed;
    uint32_t passes_fused;
    uint32_t polish_ops;
    uint32_t peak_imageblock_bpp;
    uint32_t hsr_counts[3];
    uint32_t special_draws;
    uint32_t discard_interleaves;
    uint32_t fusion_splits_tvb;
    uint32_t fusion_splits_tile_sram;
    uint32_t peak_tvb_weight;
} bs_anvil_stream_stats_t;

/* Pure stateless format, pass-signature fusion [A2], imageblock & HSR helpers. */
uint32_t bs_anvil_fmt_block_info(uint32_t mtl_fmt, uint32_t *out_bw, uint32_t *out_bh);
uint32_t bs_anvil_fmt_bpp(uint32_t mtl_fmt);
uint32_t bs_anvil_fmt_strip_srgb(uint32_t mtl_fmt);
int      bs_anvil_pass_sig_can_fuse(const bs_pass_sig_t *a, const bs_pass_sig_t *b);
int      bs_anvil_pass_sig_can_fuse_ex(const bs_pass_sig_t *a, const bs_pass_sig_t *b,
                                       uint32_t tg_mem_bytes);
uint32_t bs_anvil_imageblock_bpp(const bs_pass_sig_t *sig);
int      bs_anvil_tile_budget_fits(const bs_pass_sig_t *sig, uint32_t tg_mem_bytes,
                                   uint32_t *out_tile_bytes);
int      bs_anvil_tile_budget_fits_for(const bs_anvil_t *anvil, const bs_pass_sig_t *sig,
                                       uint32_t tg_mem_bytes, uint32_t *out_tile_bytes);
uint32_t bs_anvil_hsr_bucket(int blend_enabled, int alpha_test_or_discard, int depth_write);
uint32_t bs_anvil_pso_tbdr_lane(bs_pso_id pso_id);

/* Shared Anvil lifecycle (Shopkeep-owned in full C4; zero per-frame recording state). */
bs_anvil_t *bs_anvil_create(const bs_anvil_deps_t *deps, const bs_anvil_cfg_t *cfg);
void        bs_anvil_destroy(bs_anvil_t *anvil, uint64_t retire_serial);
void        bs_anvil_end_frame(bs_anvil_t *anvil);
void        bs_anvil_get_stats(const bs_anvil_t *anvil, bs_anvil_stats_t *out_stats);

/* Shared P3b logical->physical texture registry (lock-free atomic resolve). */
void bs_anvil_register_tex(bs_anvil_t *anvil, uint32_t slot, uint32_t gen, bs_tex_id tex_id,
                           uint32_t w, uint32_t h, uint32_t mtl_fmt,
                           uint32_t mips, uint32_t samples, uint8_t flags);
void bs_anvil_register_tex_view(bs_anvil_t *anvil, uint32_t view_slot, uint32_t view_gen,
                                bs_tex_id view_tex_id, uint32_t parent_slot,
                                uint32_t mtl_fmt, uint32_t mips);
void bs_anvil_destroy_tex(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc_or_null, uint32_t slot);
void bs_anvil_mark_tex_cleared(bs_anvil_t *anvil, uint32_t slot);
void bs_anvil_set_tex_pinned(bs_anvil_t *anvil, uint32_t slot, int pinned);
void bs_anvil_resolve_tex(const bs_anvil_t *anvil, uint32_t log_slot, uint32_t log_gen,
                          uint32_t *out_slot, uint32_t *out_gen, bs_tex_id *out_tex_id);
int  bs_anvil_get_tex_info(const bs_anvil_t *anvil, uint32_t slot, bs_anvil_tex_info_t *out);
int  bs_anvil_tex_is_remapped(const bs_anvil_t *anvil, uint32_t slot);
int  bs_anvil_tex_is_memoryless(const bs_anvil_t *anvil, uint32_t slot);
int  bs_anvil_copy_tex(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                       uint32_t src_slot, uint32_t src_gen, uint32_t src_xy,
                       uint32_t dst_slot, uint32_t dst_gen, uint32_t dst_xy,
                       uint32_t width, uint32_t height, uint32_t mip_slice_pack,
                       int src_used_later);

/* Option A placement MTLHeap pool via core_memory_contract (shared by Anvil & Casts). */
int  bs_anvil_heap_pool_init(bs_anvil_t *anvil, uint64_t byte_size, uint32_t storage_mode);
int  bs_anvil_heap_pool_alloc_buf(bs_anvil_t *anvil, uint64_t byte_size,
                                  const void *init_data, uint32_t init_len,
                                  bs_buf_id *out_buf, struct bs_core_heap_alloc *out_alloc);
int  bs_anvil_heap_pool_alloc_tex(bs_anvil_t *anvil, const struct bs_core_texture_desc *desc,
                                  bs_tex_id *out_tex, struct bs_core_heap_alloc *out_alloc);
int  bs_anvil_heap_pool_release_buf(bs_anvil_t *anvil, bs_buf_id buf_id,
                                    const struct bs_core_heap_alloc *alloc);
int  bs_anvil_heap_pool_release_tex(bs_anvil_t *anvil, bs_tex_id tex_id,
                                    const struct bs_core_heap_alloc *alloc);
int  bs_anvil_heap_pool_stats(const bs_anvil_t *anvil, struct bs_core_heap_stats *out_stats);

/* Per-recording-stream handle [A4]: op-packet recording, pass fusion [A2], deferred clears & merge. */
bs_anvil_stream_t *bs_anvil_stream_create(bs_anvil_t *anvil);
void               bs_anvil_stream_destroy(bs_anvil_stream_t *stream);
void               bs_anvil_stream_reset(bs_anvil_stream_t *stream);
void               bs_anvil_stream_get_stats(const bs_anvil_stream_t *stream,
                                             bs_anvil_stream_stats_t *out_stats);

/* Per-stream deferred zero-draw clear folding. */
void     bs_anvil_stream_defer_clear(bs_anvil_stream_t *stream, struct bs_core_cmd_enc *enc,
                                     uint32_t slot, uint32_t gen, bs_tex_id tex_id,
                                     const float rgba[4]);
int      bs_anvil_stream_consume_clear(bs_anvil_stream_t *stream, uint32_t slot, float out_rgba[4]);
void     bs_anvil_stream_defer_depth_clear(bs_anvil_stream_t *stream, struct bs_core_cmd_enc *enc,
                                           uint32_t slot, uint32_t gen, bs_tex_id tex_id,
                                           float depth, uint32_t stencil_pack);
void     bs_anvil_stream_defer_stencil_clear(bs_anvil_stream_t *stream, struct bs_core_cmd_enc *enc,
                                             uint32_t slot, uint32_t gen, bs_tex_id tex_id,
                                             uint32_t stencil_pack);
int      bs_anvil_stream_consume_depth_clear(bs_anvil_stream_t *stream, uint32_t slot,
                                             float *out_depth, uint32_t *out_stencil_pack);
int      bs_anvil_stream_has_pending_clears(const bs_anvil_stream_t *stream);
int      bs_anvil_stream_can_defer_clear(const bs_anvil_stream_t *stream, uint32_t color_count,
                                         int want_ds, uint32_t depth_slot);
uint32_t bs_anvil_stream_pending_color_count(const bs_anvil_stream_t *stream);
uint32_t bs_anvil_stream_pending_color_slot(const bs_anvil_stream_t *stream, uint32_t idx);
int      bs_anvil_stream_pending_depth_info(const bs_anvil_stream_t *stream, uint32_t *out_slot);
void     bs_anvil_stream_flush_clears(bs_anvil_stream_t *stream, struct bs_core_cmd_enc *enc);

/* TBDR load/store & memoryless optimizer (updates Anvil's atomic TBDR counters). */
void bs_anvil_optimize_pass_ops(bs_anvil_t *anvil, struct bs_core_pass_desc *bp,
                                uint32_t color0_log_slot, uint32_t depth_log_slot,
                                const uint32_t *extra_log_slots,
                                int color0_used_later, int depth_dead_after_pass,
                                int color0_dead_after_pass, uint32_t extra_dead_mask);

/* Op-packet recording on bs_anvil_stream_t [A1]/[A2]/[A4] (replayed in order on execute/merge). */
int  bs_anvil_stream_rec_pass_begin(bs_anvil_stream_t *stream, const bs_pass_sig_t *sig,
                                    const struct bs_core_pass_desc *desc,
                                    const struct bs_core_pass_ext *ext_or_null,
                                    const bs_anvil_pass_ids_t *ids);
int  bs_anvil_stream_rec_pass_end(bs_anvil_stream_t *stream);
int  bs_anvil_stream_rec_barrier(bs_anvil_stream_t *stream);
int  bs_anvil_stream_rec_stage_barrier(bs_anvil_stream_t *stream,
                                       uint32_t after_stages, uint32_t before_stages);
int  bs_anvil_stream_rec_intrapass_barrier(bs_anvil_stream_t *stream,
                                           uint32_t after_stages, uint32_t before_stages,
                                           uint32_t visibility_opts);
int  bs_anvil_stream_rec_producer_barrier(bs_anvil_stream_t *stream,
                                          uint32_t after_stages, uint32_t before_queue_stages,
                                          uint32_t visibility_opts);
int  bs_anvil_stream_rec_blit_copy(bs_anvil_stream_t *stream,
                                   const bs_anvil_blit_ids_t *ids,
                                   const struct bs_core_blit_copy *cp);
int  bs_anvil_stream_rec_upload_buf(bs_anvil_stream_t *stream, bs_buf_id dst_buf,
                                    uint32_t dst_offset, const void *src, uint32_t byte_size);
int  bs_anvil_stream_rec_tex_bounce(bs_anvil_stream_t *stream, bs_tex_id src_tex,
                                    bs_tex_id dst_tex, const struct bs_core_tex_bounce *desc);
int  bs_anvil_stream_rec_tile_dispatch(bs_anvil_stream_t *stream, bs_tile_pso_id tile_pso,
                                       uint32_t tg_mem_bytes, uint32_t tg_mem_index,
                                       uint32_t threads_w, uint32_t threads_h);
int  bs_anvil_stream_rec_polish_fx(bs_anvil_stream_t *stream, bs_fx_id fx_id,
                                   const bs_anvil_polish_fx_ids_t *tex_ids,
                                   const struct bs_core_fx_encode *params);
int  bs_anvil_stream_rec_polish_postfx(bs_anvil_stream_t *stream, uint32_t phase,
                                       const bs_anvil_polish_pfx_ids_t *tex_ids,
                                       const bs_polish_pfx_frame_desc_t *frame);
int  bs_anvil_stream_rec_polish_takeover(bs_anvil_stream_t *stream,
                                         const bs_anvil_polish_takeover_ids_t *tex_ids,
                                         const bs_polish_pfx_takeover_desc_t *desc);
void bs_anvil_stream_note_hsr_draw(bs_anvil_stream_t *stream, uint32_t hsr_bucket);
void bs_anvil_stream_set_tvb_limit(bs_anvil_stream_t *stream, uint32_t max_prim_weight);
void bs_anvil_stream_note_pso_draw(bs_anvil_stream_t *stream, bs_pso_id pso_id,
                                   uint32_t prim_weight);

/* Timeline execution & submission-order stream merge [A4]. */
int  bs_anvil_stream_execute(bs_anvil_stream_t *stream, struct bs_core_cmd_enc *enc);
int  bs_anvil_merge_streams(bs_anvil_t *anvil, bs_anvil_stream_t *const *streams,
                            uint32_t stream_count, struct bs_core_cmd_enc *enc);

/* Direct immediate emission onto an active core_command encoder (for direct-stream callers). */
int  bs_anvil_emit_begin_pass(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                              const struct bs_core_pass_desc *desc,
                              const struct bs_core_pass_ext *ext_or_null,
                              const bs_anvil_pass_ids_t *ids);
int  bs_anvil_emit_end_pass(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc);
int  bs_anvil_emit_barrier(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc);
int  bs_anvil_emit_stage_barrier(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                                 uint32_t after_stages, uint32_t before_stages);
int  bs_anvil_emit_intrapass_barrier(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                                     uint32_t after_stages, uint32_t before_stages,
                                     uint32_t visibility_opts);
int  bs_anvil_emit_producer_barrier(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                                    uint32_t after_stages, uint32_t before_queue_stages,
                                    uint32_t visibility_opts);
int  bs_anvil_emit_blit_copy(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                             const bs_anvil_blit_ids_t *ids,
                             const struct bs_core_blit_copy *cp);
int  bs_anvil_emit_upload_buf(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                              bs_buf_id dst_buf, uint32_t dst_offset,
                              const void *src, uint32_t byte_size);
int  bs_anvil_emit_tile_dispatch(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                                 bs_tile_pso_id tile_pso, uint32_t tg_mem_bytes,
                                 uint32_t tg_mem_index, uint32_t threads_w, uint32_t threads_h);
int  bs_anvil_get_tile_size(const bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                            uint32_t *out_tile_w, uint32_t *out_tile_h);
int  bs_anvil_emit_polish_fx(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                             bs_fx_id fx_id, const bs_anvil_polish_fx_ids_t *tex_ids,
                             const struct bs_core_fx_encode *params);
int  bs_anvil_emit_polish_postfx(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                                 uint32_t phase, const bs_anvil_polish_pfx_ids_t *tex_ids,
                                 const bs_polish_pfx_frame_desc_t *frame);
int  bs_anvil_emit_polish_takeover(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                                   const bs_anvil_polish_takeover_ids_t *tex_ids,
                                   const bs_polish_pfx_takeover_desc_t *desc);
int  bs_anvil_emit_polish_alias_selftest(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                                         bs_tex_id out_a_id, bs_tex_id out_b_id,
                                         uint32_t width, uint32_t height);

#ifdef __cplusplus
}
#endif

#endif /* BS_ANVIL_H */
