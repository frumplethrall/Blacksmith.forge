/*
 * Blacksmith/abi/bs_abi_polish_types.h
 * Pure-C23 PostFX / Polish Shared Facts & POD Descriptors (Rev 25 Kind 1 & Kind 10).
 *
 * Shared across Core Lane 2 (core_resource heap lifetime planner), Core Lane 5
 * (core_polish), Anvil op-packets (BS_ANVIL_OP_POLISH_POSTFX / TAKEOVER),
 * Forge doorways (forge_polish, forge_frame), Patrons, and Shopkeep.
 *
 * ZERO functions, ZERO state, ZERO Metal, ZERO OS calls, ZERO legacy (slot, gen).
 * Includes ONLY C standard headers (<stdint.h>).
 */
#ifndef BS_ABI_POLISH_TYPES_H
#define BS_ABI_POLISH_TYPES_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_POLISH_PFX_MAX_STAGES     16u
#define BS_POLISH_PFX_MAX_HEAP_REQS  32u
#define BS_POLISH_PFX_MAX_CUSTOM_FNS  4u
#define BS_POLISH_PFX_PYR_MAX_MIPS    6u
#define BS_POLISH_PFX_PYR_MAX_TAPS   16u

/* Explicit Color-Space State Machine */
enum bs_polish_pfx_color_space {
    BS_POLISH_PFX_SPACE_LINEAR_HDR      = 0u, /* Unbounded scene-referred linear [0..inf) */
    BS_POLISH_PFX_SPACE_LINEAR_DISPLAY  = 1u, /* Tonemapped display-referred linear [0..1] SDR or [0..H] EDR */
    BS_POLISH_PFX_SPACE_SRGB_PERCEPTUAL = 2u, /* Display-referred gamma/sRGB [0..1] */
    BS_POLISH_PFX_SPACE_HDR10_PQ        = 3u  /* SMPTE ST.2084 PQ Rec.2020 [0..1] -> Linear Extended sRGB EDR */
};

/* Execution Phases (FrameGen Integration Boundary) */
enum bs_polish_pfx_phase {
    BS_POLISH_PFX_PHASE_COMBINED      = 0u, /* FG OFF: merges Scene + Display into 1 Lane 1 pass */
    BS_POLISH_PFX_PHASE_PRE_FRAMEGEN  = 1u, /* FG ON (real frame N): Lane 2 + Scene Lane 1 */
    BS_POLISH_PFX_PHASE_POST_FRAMEGEN = 2u  /* FG ON (N-0.5 & N): Display Lane 1 point ops */
};

/* Post-FX Stage Kinds */
enum bs_polish_pfx_stage_kind {
    /* Lane 2: Pyramid / Multi-Scale */
    BS_POLISH_PFX_STAGE_BLOOM   = 1u,  /* SPD multi-mip downsample + tent upsample -> Lane 1 composite */
    BS_POLISH_PFX_STAGE_SMAA    = 2u,  /* Perceptual Edge + BlendWeight -> Lane 1 linear 4-neighbor blend */
    BS_POLISH_PFX_STAGE_MBLUR   = 3u,  /* TileMax -> NeighborMax + halo-safe scatter-as-gather */

    /* Lane 1: Small-Neighborhood (TG SRAM Halo) */
    BS_POLISH_PFX_STAGE_CAS     = 10u, /* 3x3 Contrast Adaptive Sharpening (perceptual, post-SMAA) */

    /* Lane 1: Point Ops (half4 ALU registers; eligible for 0-DRAM TBDR Tile fast path) */
    BS_POLISH_PFX_STAGE_TONEMAP = 20u, /* Exposure + ACES/AgX/Neutral tonemap */
    BS_POLISH_PFX_STAGE_LUT3D   = 21u, /* Tetrahedral 3D LUT (17^3..65^3 via Option A UMA buffer) */
    BS_POLISH_PFX_STAGE_SDR_EDR = 22u, /* SDR -> EDR headroom boost + Rec.709->Display P3 gamut map */
    BS_POLISH_PFX_STAGE_FINISH  = 23u, /* Vignette + Film Grain + TPDF Dither */
    BS_POLISH_PFX_STAGE_CUSTOM  = 24u  /* External compiled custom point-op hook */
};

/* Tonemap operator presets */
enum bs_polish_pfx_tonemap_op {
    BS_POLISH_PFX_TONEMAP_NONE    = 0u,
    BS_POLISH_PFX_TONEMAP_ACES    = 1u,
    BS_POLISH_PFX_TONEMAP_AGX     = 2u,
    BS_POLISH_PFX_TONEMAP_NEUTRAL = 3u
};

/* Output gamut modes for SDR->EDR */
enum bs_polish_pfx_gamut_mode {
    BS_POLISH_PFX_GAMUT_EXT_SRGB   = 0u, /* Extended Linear sRGB (values > 1.0 = EDR headroom) */
    BS_POLISH_PFX_GAMUT_DISPLAY_P3 = 1u  /* Linear Display P3 (Rec.709 -> P3 3x3 matrix + EDR) */
};

/* Automatic Post-FX Takeover Kinds */
enum bs_polish_pfx_takeover_kind {
    BS_POLISH_PFX_TAKEOVER_BLOOM_BLUR = 1u, /* SPD downsample + separable H/V blur + additive upsample */
    BS_POLISH_PFX_TAKEOVER_REDUCE     = 2u, /* Single-dispatch SPD box reduction (e.g. 128x128 -> 2x2) */
    BS_POLISH_PFX_TAKEOVER_MBLUR      = 3u  /* Parallel TileMax + NeighborMax + Direct TBDR/Compute Gather */
};

/* Per-stage parameter union (pure C23 POD, fixed size) */
typedef struct bs_polish_pfx_bloom_params {
    float    threshold;        /* Linear HDR bright-pass knee threshold (default 1.0) */
    float    soft_knee;        /* Soft knee width [0..1] (default 0.5) */
    float    intensity;        /* Additive composite intensity (default 0.15) */
    float    scatter;          /* Tent upsample scatter weight [0..1] (default 0.7) */
    uint32_t mip_count;        /* 2..5 (default 5) */
} bs_polish_pfx_bloom_params_t;

typedef struct bs_polish_pfx_smaa_params {
    float    edge_threshold;   /* Luma/color edge threshold (default 0.10) */
    uint32_t max_search_steps; /* 4..32 (default 16) */
    uint32_t quality_preset;   /* 0=Low, 1=Med, 2=High, 3=Ultra */
} bs_polish_pfx_smaa_params_t;

typedef struct bs_polish_pfx_mblur_params {
    float    shutter_scale;    /* Velocity multiplier (default 0.5) */
    float    max_radius_px;    /* Max gather radius in pixels (default 24.0) */
    float    depth_soft_z;     /* Soft Z comparison range (default 0.01) */
    uint32_t sample_count;     /* Odd sample count 5..15 (default 9) */
    uint32_t depth_reversed;   /* 1 = reversed-Z (near=1, far=0) */
} bs_polish_pfx_mblur_params_t;

typedef struct bs_polish_pfx_cas_params {
    float    sharpness;        /* [0..1] (default 0.5) */
} bs_polish_pfx_cas_params_t;

typedef struct bs_polish_pfx_tonemap_params {
    uint32_t op;               /* enum bs_polish_pfx_tonemap_op */
    float    exposure;         /* Linear exposure multiplier (default 1.0) */
    float    white_point;      /* Reference white (default 4.0) */
} bs_polish_pfx_tonemap_params_t;

typedef struct bs_polish_pfx_lut3d_params {
    uint32_t lut_id;           /* Handle returned by pfx_upload_lut3d */
    float    strength;         /* Blend factor [0..1] (default 1.0) */
} bs_polish_pfx_lut3d_params_t;

typedef struct bs_polish_pfx_edr_params {
    float    edr_headroom;     /* Display peak headroom >= 1.0 (e.g. 2.0..4.0 on XDR) */
    float    paper_white_nits; /* Reference SDR white nits (default 200.0) */
    float    boost_knee;       /* Highlight roll-off threshold [0.5..1.0] (default 0.75) */
    float    saturation;       /* Gamut vibrancy [0.5..1.5] (default 1.05) */
    uint32_t gamut_mode;       /* enum bs_polish_pfx_gamut_mode */
} bs_polish_pfx_edr_params_t;

typedef struct bs_polish_pfx_finish_params {
    float    vignette_strength; /* [0..1] */
    float    vignette_radius;   /* [0.2..1.5] */
    float    grain_strength;    /* [0..0.2] */
    float    dither_bits;       /* e.g. 8.0 or 10.0 (0 = disabled) */
} bs_polish_pfx_finish_params_t;

typedef struct bs_polish_pfx_custom_params {
    uint32_t custom_fn_id;
    float    p[8];             /* User parameters passed to custom point-op */
} bs_polish_pfx_custom_params_t;

typedef union bs_polish_pfx_stage_params {
    bs_polish_pfx_bloom_params_t   bloom;
    bs_polish_pfx_smaa_params_t    smaa;
    bs_polish_pfx_mblur_params_t   mblur;
    bs_polish_pfx_cas_params_t     cas;
    bs_polish_pfx_tonemap_params_t tonemap;
    bs_polish_pfx_lut3d_params_t   lut3d;
    bs_polish_pfx_edr_params_t     edr;
    bs_polish_pfx_finish_params_t  finish;
    bs_polish_pfx_custom_params_t  custom;
    uint32_t                       raw[12];
} bs_polish_pfx_stage_params_t;

typedef struct bs_polish_pfx_stage_desc {
    uint32_t                     kind;         /* enum bs_polish_pfx_stage_kind */
    uint32_t                     priority;     /* Ordering tie-breaker within lane/space */
    uint32_t                     enabled;      /* 0/1 */
    uint32_t                     owner_subsys; /* Owning Patron/caller ID */
    bs_polish_pfx_stage_params_t params;
} bs_polish_pfx_stage_desc_t;

/* Lifetime-aware placed-heap planner types (single owner: Core Lane 2 core_resource) */
typedef struct bs_polish_pfx_heap_req {
    uint64_t byte_size;
    uint64_t align;
    uint32_t first_pass; /* Inclusive first compute step this resource is live */
    uint32_t last_pass;  /* Inclusive last compute step this resource is live */
} bs_polish_pfx_heap_req_t;

typedef struct bs_polish_pfx_heap_plan {
    uint64_t offsets[BS_POLISH_PFX_MAX_HEAP_REQS];
    uint64_t total_bytes;
    uint32_t alias_barrier_mask; /* Bit i=1: req[i] aliases earlier dead req -> ResourceAlias barrier */
    uint32_t aliased_count;
    uint32_t count;
} bs_polish_pfx_heap_plan_t;

/* Compiled per-frame execution plan (output of color-space & phase FSM) */
typedef struct bs_polish_pfx_exec_plan {
    uint32_t phase;
    uint32_t input_space;
    uint32_t output_space;
    uint32_t active_stage_mask;  /* Bit (kind): active stages in this phase */
    uint32_t spec_mask;          /* Bitmask for Lane 1 [[function_constant]] specialization */
    uint32_t halo_radius;        /* 0, 1, or 2 px TG SRAM halo */
    uint32_t needs_lane2;        /* 1 = Lane 2 compute pyramid runs before Lane 1 */
    uint32_t mblur_in_lane2;     /* 1 = MBlur gather writes aliased Lane 2 slice */
    uint32_t tile_fast_path_ok;  /* 1 = point-only, 0 halo, 0 Lane 2 -> TBDR Tile Shader ok */
    uint32_t is_noop;            /* 1 = 0 active stages & input_space==output_space -> bypass */
} bs_polish_pfx_exec_plan_t;

/* Per-frame execution metadata (Option A texture handles pass via bs_polish_pfx_ids_t) */
typedef struct bs_polish_pfx_frame_desc {
    uint32_t width;
    uint32_t height;
    uint32_t src_mtl_fmt;
    uint32_t dst_mtl_fmt;
    uint32_t input_color_space;  /* enum bs_polish_pfx_color_space */
    uint32_t output_color_space; /* enum bs_polish_pfx_color_space */
    uint32_t frame_index;        /* Temporal seed for film grain / dither */
    uint32_t in_open_render_pass;/* 1 = caller already has dst bound in an open TBDR render pass */
    float    motion_scale_x;     /* Velocity scaling to pixels (0 = default 1.0) */
    float    motion_scale_y;
} bs_polish_pfx_frame_desc_t;

/* Post-FX telemetry & runtime state snapshot */
typedef struct bs_polish_pfx_stats {
    uint64_t frames_executed;
    uint64_t frames_bypassed;
    uint64_t lane1_compute_dispatches;
    uint64_t lane1_tile_dispatches;
    uint64_t lane2_dispatches;
    uint64_t resource_alias_barriers;
    uint64_t heap_total_bytes;
    uint64_t heap_peak_bytes;
    uint64_t auto_bloom_pyramids;
    uint64_t auto_reduce_pyramids;
    uint64_t auto_mblur_runs;
    uint32_t active_stages;
    uint32_t cached_psos;
    uint32_t wants_edr;
    uint32_t user_bypassed;
} bs_polish_pfx_stats_t;

/* Automatic Post-FX Takeover metadata (Option A texture handles pass via bs_polish_takeover_ids_t) */
typedef struct bs_polish_pfx_pyramid_desc {
    uint32_t src_width;
    uint32_t src_height;
    uint32_t dst_width;
    uint32_t dst_height;
    uint32_t mtl_fmt;
    uint32_t mip_count;
    uint32_t tap_count;
    float    weights[BS_POLISH_PFX_PYR_MAX_TAPS];
    float    offsets[BS_POLISH_PFX_PYR_MAX_TAPS];
    float    scale_h[BS_POLISH_PFX_PYR_MAX_MIPS];
    float    scale_v[BS_POLISH_PFX_PYR_MAX_MIPS];
} bs_polish_pfx_pyramid_desc_t;

typedef struct bs_polish_pfx_mblur_takeover_desc {
    uint32_t width;
    uint32_t height;
    uint32_t tile_cols;
    uint32_t tile_rows;
    uint32_t dst_mtl_fmt;
    uint32_t pair_count;
    float    half_bias;
    float    speed_scale;
    float    step_scale;
    float    uv_min_x;
    float    uv_min_y;
    float    uv_max_x;
    float    uv_max_y;
    uint32_t reserved0;
} bs_polish_pfx_mblur_takeover_desc_t;

typedef struct bs_polish_pfx_takeover_desc {
    uint32_t kind; /* enum bs_polish_pfx_takeover_kind */
    union {
        bs_polish_pfx_pyramid_desc_t        pyr;
        bs_polish_pfx_mblur_takeover_desc_t mblur;
    } u;
} bs_polish_pfx_takeover_desc_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_ABI_POLISH_TYPES_H */
