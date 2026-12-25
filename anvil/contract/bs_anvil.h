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
#define BS_ANVIL_MEMLESS_PROMO_FRAMES     2u      /* Clean transient-only frames before auto-memoryless */
#define BS_ANVIL_ATT_UNUSED               0xFFu   /* Unmapped logical color attachment slot */

/* Pass-fusion planner flags (bs_anvil_plan_pass_fusion / bs_anvil_stream_rec_pass_begin_ex) */
#define BS_ANVIL_FUSE_ALLOW_UNION         (1u << 0) /* Allow promoting prior pass to A U B in stream */
#define BS_ANVIL_FUSE_LIVE_ENCODER        (1u << 1) /* Live open encoder: subset/exact only */

/* Subset / superset / permutation pass fusion outcomes (bs_anvil_fusion_plan_t.kind) */
#define BS_ANVIL_FUSE_NONE                0u
#define BS_ANVIL_FUSE_EXACT               1u
#define BS_ANVIL_FUSE_SUBSET              2u
#define BS_ANVIL_FUSE_UNION               3u

/* Pass fusion rejection reasons (bs_anvil_fusion_plan_t.reject) */
#define BS_ANVIL_FUSE_REJ_NONE            0u
#define BS_ANVIL_FUSE_REJ_SHAPE           1u
#define BS_ANVIL_FUSE_REJ_CLEAR           2u
#define BS_ANVIL_FUSE_REJ_TILE_SRAM       3u
#define BS_ANVIL_FUSE_REJ_TVB             4u
#define BS_ANVIL_FUSE_REJ_ATT_CAP         5u
#define BS_ANVIL_FUSE_REJ_EXT             6u

/* Texture flags tracked by Anvil's logical->physical P3b map */
#define BS_ANVIL_TEX_VALID      (1u << 0)
#define BS_ANVIL_TEX_IS_VIEW    (1u << 1)
#define BS_ANVIL_TEX_HAS_VIEWS  (1u << 2)
#define BS_ANVIL_TEX_CLEARED    (1u << 3)
#define BS_ANVIL_TEX_MEMORYLESS (1u << 4)
#define BS_ANVIL_TEX_PINNED     (1u << 5) /* Externally pinned (e.g. bindless): no P3b swap */

/* Transient placement-heap texture lifetime scopes (bs_anvil_transient_acquire_tex) */
#define BS_ANVIL_TRANS_SCOPE_PASS  0u        /* Caller releases at end of pass/blit/resolve */
#define BS_ANVIL_TRANS_SCOPE_FRAME (1u << 0) /* Anvil auto-releases at bs_anvil_end_frame */

/* Anvil-owned low-byte Metal texture usage bits (keeps lossless compression rules centralized) */
#define BS_ANVIL_TEX_USE_SHADER_READ   (1u << 0)
#define BS_ANVIL_TEX_USE_RENDER_TARGET (1u << 1)
#define BS_ANVIL_TEX_USE_SHADER_WRITE  (1u << 2) /* Disables Apple Silicon lossless compression */
#define BS_ANVIL_TEX_USE_SHARED        (1u << 3)
#define BS_ANVIL_TEX_USE_FORMAT_VIEW   (1u << 4) /* Disables Apple Silicon lossless compression */
#define BS_ANVIL_TEX_USE_MEMORYLESS    (1u << 5)
#define BS_ANVIL_TEX_USE_SWIZZLE_BGRA  (1u << 6)
#define BS_ANVIL_TEX_USE_NO_GPU_OPT    (1u << 7) /* Disables Apple Silicon lossless compression */
#define BS_ANVIL_TEX_USE_LOSSY         (1u << 12)/* Opt-in Apple8+ Temper-gated lossy compression */
#define BS_ANVIL_TEX_USE_MASK          (0xFFu | BS_ANVIL_TEX_USE_LOSSY)
#define BS_ANVIL_HOT_UPLOAD_FRAMES     3u        /* Consecutive upload frames before Private->Shared */
#define BS_ANVIL_COLD_UPLOAD_FRAMES    4u        /* Consecutive quiet frames before Shared->Private */

/* Stateless texture policy request flags (bs_anvil_tex_usage_req_t.req_flags) */
#define BS_ANVIL_TEX_REQ_IS_RT              (1u << 0)
#define BS_ANVIL_TEX_REQ_EXPLICIT_TRANSIENT (1u << 1) /* Guest explicit transient -> immediate memoryless */
#define BS_ANVIL_TEX_REQ_NO_EXT_READ        (1u << 2) /* Pure attachment-only -> immediate memoryless */
#define BS_ANVIL_TEX_REQ_MEMLESS_ELIGIBLE   (1u << 3) /* 2D single-mip/layer non-ext/swap/linear RT */
#define BS_ANVIL_TEX_REQ_ALLOW_DEFER_WRITE  (1u << 4) /* Defer SHADER_WRITE until actually required */
#define BS_ANVIL_TEX_REQ_ALLOW_DEFER_PFV    (1u << 5) /* Defer FORMAT_VIEW until view requires it */
#define BS_ANVIL_TEX_REQ_ALLOW_LOSSY        (1u << 6) /* Opt-in lossy compression (when HW+Temper allow) */
#define BS_ANVIL_TEX_REQ_DYNAMIC_UPLOAD     (1u << 7) /* Streaming texture: start Shared, track cold demote */
#define BS_ANVIL_TEX_REQ_PIN_SHARED         (1u << 8) /* Host-mapped linear texture: never demote to Private */

/* Live per-slot texture policy flags (bs_anvil_tex_usage_plan_t.policy_flags) */
#define BS_ANVIL_TEX_POL_LOSSLESS           (1u << 0) /* Private + GPU-optimized + no write/pfv + uncompressed */
#define BS_ANVIL_TEX_POL_MEMLESS_CAND       (1u << 1) /* Non-transient RT eligible for history promotion */
#define BS_ANVIL_TEX_POL_PROMOTE_MEMLESS    (1u << 2) /* Clean streak reached: safe to promote on next pass */
#define BS_ANVIL_TEX_POL_EXT_READ_SEEN      (1u << 3) /* External read/copy/bindless seen: never promote */
#define BS_ANVIL_TEX_POL_EXPLICIT_TRANSIENT (1u << 4) /* Guest explicitly marked transient */
#define BS_ANVIL_TEX_POL_LOSSY              (1u << 5) /* Active Apple8+ MTLTextureCompressionTypeLossy */
#define BS_ANVIL_TEX_POL_HOT_SHARED         (1u << 6) /* Managed hot-upload Shared texture (cold-demotable) */
#define BS_ANVIL_TEX_POL_PIN_SHARED         (1u << 7) /* Pinned Shared texture (never cold-demoted) */

/* Action returned by bs_anvil_tex_require_usage / note_external_read / note_upload / check_cold */
typedef enum bs_anvil_tex_action {
    BS_ANVIL_TEX_ACT_NONE             = 0, /* Existing physical texture satisfies requirement */
    BS_ANVIL_TEX_ACT_PROMOTE_COPY     = 1, /* Private texture gained usage bits: recreate & copy texels */
    BS_ANVIL_TEX_ACT_RECREATE_INPLACE = 2, /* Memoryless texture demoted before write: recreate in place */
    BS_ANVIL_TEX_ACT_DEMOTE_LOSS      = 3, /* Memoryless texture demoted after write: recreate & warn */
    BS_ANVIL_TEX_ACT_MIGRATE_SHARED   = 4, /* Hot Private texture: recreate Shared for zero-staging upload */
    BS_ANVIL_TEX_ACT_MIGRATE_PRIVATE  = 5  /* Cold Shared texture: recreate Private + copy to restore HW comp */
} bs_anvil_tex_action_t;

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
    BS_ANVIL_OP_COLOR_MAP         = 13u,
    BS_ANVIL_OP_GEN_MIPMAPS       = 14u,
    BS_ANVIL_OP_UNPACK_TEX        = 15u,
    BS_ANVIL_OP_COUNT             = 16u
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
struct bs_core_heap_interval;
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

typedef struct bs_anvil_tex_usage_req {
    uint32_t mtl_fmt;
    uint32_t declared_usage; /* Low-byte BS_ANVIL_TEX_USE_* bits requested by guest */
    uint32_t req_flags;      /* BS_ANVIL_TEX_REQ_* */
    uint32_t mips;
    uint32_t layers;
    uint32_t samples;
} bs_anvil_tex_usage_req_t;

typedef struct bs_anvil_tex_usage_plan {
    uint32_t active_usage;   /* Low-byte BS_ANVIL_TEX_USE_* bits for initial Metal texture */
    uint32_t deferred_usage; /* Low-byte BS_ANVIL_TEX_USE_* bits held back for compression */
    uint32_t policy_flags;   /* BS_ANVIL_TEX_POL_* */
} bs_anvil_tex_usage_plan_t;

typedef struct bs_anvil_tex_policy_stats {
    uint32_t size;
    uint32_t lossless_live;
    uint32_t memless_promoted;
    uint32_t memless_demoted;
    uint32_t usage_promotions;
    uint32_t compression_broken;
    uint32_t demote_losses;
} bs_anvil_tex_policy_stats_t;

/* Legacy DX7-DX9 / non-native packed texture GPU unpack formats (BS_SMELTER_UTIL_UNPACK_LEGACY). */
typedef enum bs_anvil_unpack_fmt {
    BS_ANVIL_UNPACK_RGB8_TO_RGBA8     = 0u,
    BS_ANVIL_UNPACK_BGR8_TO_RGBA8     = 1u,
    BS_ANVIL_UNPACK_P8_LUT_RGBA8      = 2u,
    BS_ANVIL_UNPACK_L8A8_TO_RGBA8     = 3u,
    BS_ANVIL_UNPACK_L8_TO_RGBA8       = 4u,
    BS_ANVIL_UNPACK_X1R5G5B5_TO_RGBA8 = 5u,
    BS_ANVIL_UNPACK_R5G6B5_TO_RGBA8   = 6u,
    BS_ANVIL_UNPACK_A4R4G4B4_TO_RGBA8 = 7u
} bs_anvil_unpack_fmt_t;

#define BS_ANVIL_UNPACK_FLAG_ALPHA1   (1u << 0) /* Preserve 1-bit alpha for A1R5G5B5 (else force 1.0) */
#define BS_ANVIL_UNPACK_FLAG_GEN_MIPS (1u << 1) /* Chain hardware generateMipmapsForTexture after unpack */

typedef struct bs_anvil_unpack_desc {
    uint32_t fmt_kind;      /* bs_anvil_unpack_fmt_t (0..7) */
    uint32_t width;
    uint32_t height;
    uint32_t src_row_pitch; /* Bytes per row in src_buf (0 -> tightly packed default) */
    uint32_t src_offset;    /* Byte offset into src_buf */
    uint32_t dst_mip;       /* Target mip level */
    uint32_t dst_slice;     /* Target slice (0 for 2D) */
    uint32_t flags;         /* BS_ANVIL_UNPACK_FLAG_* */
} bs_anvil_unpack_desc_t;

typedef struct bs_anvil_upload_stats {
    uint32_t size;
    uint32_t lossy_live;
    uint64_t promoted_shared;
    uint64_t demoted_private;
    uint64_t mipmaps_generated;
    uint64_t legacy_unpacks;
} bs_anvil_upload_stats_t;

typedef struct bs_anvil_heap_alias_stats {
    uint32_t size;
    uint32_t active_entries;
    uint32_t cached_entries;
    uint32_t standalone_fallbacks;
    uint64_t heap_bytes;
    uint64_t peak_logical_bytes;
    uint64_t alias_hits;
    uint64_t cache_hits;
    uint64_t alias_barriers;
    uint64_t heap_grows;
} bs_anvil_heap_alias_stats_t;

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

typedef struct bs_anvil_pass_spec {
    const bs_pass_sig_t            *sig;
    const struct bs_core_pass_desc *desc;
    const struct bs_core_pass_ext  *ext; /* Optional */
    const bs_anvil_pass_ids_t      *ids;
} bs_anvil_pass_spec_t;

typedef struct bs_anvil_fusion_plan {
    uint8_t       kind;              /* BS_ANVIL_FUSE_{NONE,EXACT,SUBSET,UNION} */
    uint8_t       reject;            /* BS_ANVIL_FUSE_REJ_* */
    uint8_t       map_count;         /* Valid logical_to_physical entries (0..8) */
    uint8_t       needs_color_map;   /* 1 = setColorAttachmentMap + FLEX_COLOR_MAP PSO needed */
    uint8_t       union_color_count; /* Resulting physical color count (0..8) */
    uint8_t       add_mask;          /* Bitmask of next_pass logical slots appended in UNION */
    uint8_t       pad_[2];
    uint8_t       logical_to_physical[BS_ABI_MAX_COLOR_ATTS];
    bs_pass_sig_t union_sig;         /* Resulting physical pass signature */
} bs_anvil_fusion_plan_t;

typedef struct bs_anvil_fusion_stats {
    uint32_t size;
    uint32_t pad_;
    uint64_t exact_fused;
    uint64_t subset_fused;
    uint64_t superset_fused;
    uint64_t color_maps_emitted;
    uint64_t split_shape;
    uint64_t split_clear;
    uint64_t split_tile_sram;
    uint64_t split_tvb;
} bs_anvil_fusion_stats_t;

/* Parallel command-buffer stitching segment flags (Metal 4 Suspending/Resuming). */
#define BS_ANVIL_PAR_SEG_HAS_PRIOR_NON_RENDER (1u << 0) /* compute/blit/AS/ML before first pass */
#define BS_ANVIL_PAR_SEG_HAS_TRAIL_NON_RENDER (1u << 1) /* compute/blit/AS/ML after last pass */
#define BS_ANVIL_PAR_SEG_MULTI_PASS           (1u << 2) /* segment opens >1 render pass */
#define BS_ANVIL_PAR_SEG_EXPLICIT_SUSPEND     (1u << 3) /* guest requested Suspending */
#define BS_ANVIL_PAR_SEG_EXPLICIT_RESUME      (1u << 4) /* guest requested Resuming */

typedef struct bs_anvil_parallel_pass_info {
    bs_anvil_pass_spec_t first_pass;
    bs_anvil_pass_spec_t last_pass;
    uint32_t             seg_flags; /* BS_ANVIL_PAR_SEG_* */
} bs_anvil_parallel_pass_info_t;

typedef struct bs_anvil_stitch_stats {
    uint32_t size;
    uint32_t pad_;
    uint64_t single_enc_stitched; /* cross-stream passes stitched onto 1 encoder */
    uint64_t parallel_chains;     /* multi-CB Suspending->Resuming chains emitted */
    uint64_t parallel_cbs;        /* total CBs stitched into parallel chains */
    uint64_t parallel_rejected;   /* adjacent parallel pairs rejected by Metal 4 rules */
} bs_anvil_stitch_stats_t;

/* Active HSR draw-bucketing flags (Kind 5: OPAQUE hoisted before DISCARD per hazard epoch). */
#define BS_ANVIL_HSR_DRAW_DEPTH_ORDERED  (1u << 0) /* monotonic depth test + depthWrite=1 */
#define BS_ANVIL_HSR_DRAW_SIDE_EFFECT    (1u << 1) /* UAV / SSBO / storage-image / atomic write */
#define BS_ANVIL_HSR_DRAW_STENCIL_WR     (1u << 2) /* modifies stencil attachment */
#define BS_ANVIL_HSR_DRAW_QUERY_ACTIVE   (1u << 3) /* occlusion / stats query active */
#define BS_ANVIL_HSR_DRAW_DEPTH_BIAS     (1u << 4) /* polygon offset / decal draw */
#define BS_ANVIL_HSR_DRAW_PINNED         (1u << 5) /* barrier or explicit submission lock */
#define BS_ANVIL_HSR_LANE_FROM_PSO       0xFFu     /* read lane from bs_pso_id[63:56] */

typedef struct bs_anvil_hsr_draw {
    bs_pso_id pso_id;
    uint8_t   lane_override; /* BS_ANVIL_HSR_LANE_FROM_PSO or BS_PSO_TBDR_LANE_* */
    uint8_t   pad_[3];
    uint32_t  flags;         /* BS_ANVIL_HSR_DRAW_* */
} bs_anvil_hsr_draw_t;

typedef struct bs_anvil_hsr_plan {
    uint32_t reordered;      /* 1 if permutation differs from identity */
    uint32_t opaque_hoisted; /* total OPAQUE draws hoisted ahead of DISCARD */
    uint32_t epochs;         /* number of reorderable epochs scanned */
    uint32_t hazard_splits;  /* number of epoch boundaries forced by hazards/blending */
} bs_anvil_hsr_plan_t;

/* On-chip 1:1 deferred subpass fusion planner (Kind 5: Tile SRAM programmable blending). */
#define BS_ANVIL_DEF_MAX_SUBPASSES       8u
#define BS_ANVIL_DEF_SUB_MULTIVIEW       (1u << 0)
#define BS_ANVIL_DEF_SUB_DEPTH_RO        (1u << 1)
#define BS_ANVIL_DEF_REJ_NONE            0u
#define BS_ANVIL_DEF_REJ_NO_INPUTS       1u
#define BS_ANVIL_DEF_REJ_ATT_CAP         2u
#define BS_ANVIL_DEF_REJ_TILE_SRAM       3u
#define BS_ANVIL_DEF_REJ_NON_COLOR_IN    4u
#define BS_ANVIL_DEF_REJ_SHAPE           5u

typedef struct bs_anvil_rp_att_desc {
    uint16_t mtl_fmt;
    uint8_t  sample_count;
    uint8_t  load_op;  /* BS_CORE_LOAD_* */
    uint8_t  store_op; /* BS_CORE_STORE_* */
    uint8_t  ext_use;  /* 1 if read/exported externally after the render pass */
    uint16_t pad_;
} bs_anvil_rp_att_desc_t;

typedef struct bs_anvil_subpass_desc {
    uint8_t color_count;
    uint8_t input_count;
    uint8_t resolve_mask; /* bit k = color_atts[k] resolves */
    uint8_t flags;        /* BS_ANVIL_DEF_SUB_* */
    int8_t  color_atts[BS_ABI_MAX_COLOR_ATTS];
    int8_t  input_atts[BS_ABI_MAX_COLOR_ATTS];
    int8_t  depth_att;
    int8_t  pad_[3];
} bs_anvil_subpass_desc_t;

typedef struct bs_anvil_deferred_plan {
    uint8_t  fused;
    uint8_t  union_color_cnt;
    uint8_t  group_end_subpass;
    uint8_t  reject_reason; /* BS_ANVIL_DEF_REJ_* */
    int8_t   union_atts[BS_ABI_MAX_COLOR_ATTS];
    int8_t   out_slot[BS_ANVIL_DEF_MAX_SUBPASSES][BS_ABI_MAX_COLOR_ATTS];
    int8_t   in_slot[BS_ANVIL_DEF_MAX_SUBPASSES][BS_ABI_MAX_COLOR_ATTS];
    uint32_t internal_memless_mask; /* bit p = union_atts[p] strictly on-chip */
    uint32_t tile_ib_bytes;         /* union Tile-SRAM imageblock bytes */
} bs_anvil_deferred_plan_t;

typedef struct bs_anvil_hsr_deferred_stats {
    uint32_t size;
    uint32_t pad_;
    uint64_t hsr_epochs_reordered;
    uint64_t hsr_opaque_hoisted;
    uint64_t hsr_hazard_splits;
    uint64_t def_passes_fused;
    uint64_t def_subpasses_merged;
    uint64_t def_memless_atts;
    uint64_t def_splits_tile_sram;
} bs_anvil_hsr_deferred_stats_t;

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
void bs_anvil_register_tex_ex(bs_anvil_t *anvil, uint32_t slot, uint32_t gen, bs_tex_id tex_id,
                              uint32_t w, uint32_t h, uint32_t mtl_fmt,
                              uint32_t mips, uint32_t samples, uint8_t flags,
                              const bs_anvil_tex_usage_plan_t *plan);
void bs_anvil_plan_tex_usage(const bs_anvil_tex_usage_req_t *req, bs_anvil_tex_usage_plan_t *out);
int  bs_anvil_tex_require_usage(bs_anvil_t *anvil, uint32_t slot, uint32_t need_bits,
                                uint32_t *out_new_active_usage);
void bs_anvil_tex_note_pass_use(bs_anvil_t *anvil, uint32_t slot, int transient_only);
int  bs_anvil_tex_note_external_read(bs_anvil_t *anvil, uint32_t slot,
                                     uint32_t *out_new_active_usage);
int  bs_anvil_tex_should_promote_memless(const bs_anvil_t *anvil, uint32_t slot);
void bs_anvil_get_tex_policy_stats(const bs_anvil_t *anvil, bs_anvil_tex_policy_stats_t *out);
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

/* Frame-graph placement MTLHeap lifetime planner & transient texture aliasing (Kind 2). */
int  bs_anvil_heap_plan_frame(const bs_anvil_t *anvil,
                              const struct bs_core_heap_interval *reqs, uint32_t count,
                              uint64_t *out_offsets, uint8_t *out_aliases,
                              uint64_t *out_total_bytes, uint32_t *out_aliased_count);
int  bs_anvil_transient_acquire_tex(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                                    const struct bs_core_texture_desc *desc,
                                    uint32_t scope_flags, uint64_t retire_serial,
                                    bs_tex_id *out_tex, uint32_t *out_handle);
void bs_anvil_transient_release_tex(bs_anvil_t *anvil, uint32_t handle, uint64_t retire_serial);
void bs_anvil_transient_get_stats(const bs_anvil_t *anvil,
                                  bs_anvil_heap_alias_stats_t *out_stats);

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
int  bs_anvil_plan_pass_fusion(const bs_anvil_t *anvil,
                               const bs_anvil_pass_spec_t *open_pass,
                               const bs_anvil_pass_spec_t *next_pass,
                               uint32_t fuse_flags,
                               bs_anvil_fusion_plan_t *out_plan);
void bs_anvil_get_fusion_stats(const bs_anvil_t *anvil, bs_anvil_fusion_stats_t *out_stats);
int  bs_anvil_stream_rec_pass_begin(bs_anvil_stream_t *stream, const bs_pass_sig_t *sig,
                                    const struct bs_core_pass_desc *desc,
                                    const struct bs_core_pass_ext *ext_or_null,
                                    const bs_anvil_pass_ids_t *ids);
int  bs_anvil_stream_rec_pass_begin_ex(bs_anvil_stream_t *stream, const bs_pass_sig_t *sig,
                                       const struct bs_core_pass_desc *desc,
                                       const struct bs_core_pass_ext *ext_or_null,
                                       const bs_anvil_pass_ids_t *ids,
                                       uint32_t fuse_flags,
                                       bs_anvil_fusion_plan_t *out_plan);
int  bs_anvil_stream_rec_color_attachment_map(bs_anvil_stream_t *stream, uint32_t count,
                                              const uint8_t *logical_to_physical);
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
int  bs_anvil_plan_parallel_stitch(const bs_anvil_t *anvil,
                                   const bs_anvil_parallel_pass_info_t *segments,
                                   uint32_t seg_count,
                                   uint32_t *out_encoder_opts);
int  bs_anvil_merge_streams_parallel(bs_anvil_t *anvil,
                                     bs_anvil_stream_t *const *streams,
                                     struct bs_core_cmd_enc *const *encs,
                                     uint32_t count);
void bs_anvil_get_stitch_stats(const bs_anvil_t *anvil,
                               bs_anvil_stitch_stats_t *out_stats);

/* Active HSR draw bucketing & 1:1 on-chip deferred subpass fusion planners (Kind 5). */
int  bs_anvil_plan_hsr_order(bs_anvil_t *anvil,
                             const bs_anvil_hsr_draw_t *draws,
                             uint32_t count,
                             uint32_t *out_order,
                             bs_anvil_hsr_plan_t *out_plan);
int  bs_anvil_plan_deferred_fusion(bs_anvil_t *anvil,
                                   const bs_anvil_rp_att_desc_t *atts,
                                   uint32_t att_cnt,
                                   const bs_anvil_subpass_desc_t *subs,
                                   uint32_t sub_cnt,
                                   bs_anvil_deferred_plan_t *out_plan);
void bs_anvil_get_hsr_deferred_stats(const bs_anvil_t *anvil,
                                     bs_anvil_hsr_deferred_stats_t *out_stats);

/* Direct immediate emission onto an active core_command encoder (for direct-stream callers). */
int  bs_anvil_emit_begin_pass(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                              const struct bs_core_pass_desc *desc,
                              const struct bs_core_pass_ext *ext_or_null,
                              const bs_anvil_pass_ids_t *ids);
int  bs_anvil_emit_color_attachment_map(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc,
                                        uint32_t count, const uint8_t *logical_to_physical);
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

/* Unified hot/cold upload policy, hardware mipgen, and legacy GPU unpack (Kind 6). */
int  bs_anvil_tex_note_upload(bs_anvil_t *anvil, uint32_t slot, uint32_t *out_new_active_usage);
int  bs_anvil_tex_check_cold_demote(bs_anvil_t *anvil, uint32_t slot, uint32_t *out_new_active_usage);
int  bs_anvil_emit_gen_mipmaps(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc, bs_tex_id tex_id);
int  bs_anvil_stream_rec_gen_mipmaps(bs_anvil_stream_t *stream, bs_tex_id tex_id);
int  bs_anvil_emit_unpack_tex(bs_anvil_t *anvil, struct bs_core_cmd_enc *enc, bs_cpso_id unpack_cpso,
                              bs_buf_id src_buf, bs_buf_id pal_buf_or_null, bs_tex_id dst_tex,
                              const bs_anvil_unpack_desc_t *desc);
int  bs_anvil_stream_rec_unpack_tex(bs_anvil_stream_t *stream, bs_cpso_id unpack_cpso,
                                    bs_buf_id src_buf, bs_buf_id pal_buf_or_null, bs_tex_id dst_tex,
                                    const bs_anvil_unpack_desc_t *desc);
void bs_anvil_get_upload_stats(const bs_anvil_t *anvil, bs_anvil_upload_stats_t *out_stats);

#ifdef __cplusplus
}
#endif

#endif /* BS_ANVIL_H */
