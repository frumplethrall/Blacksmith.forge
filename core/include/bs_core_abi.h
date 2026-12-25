/*
 * Blacksmith/core/include/bs_core_abi.h
 * Standalone Versioned Pure-C11 Metal 4 HAL ABI (v1).
 *
 * ZERO Metal, Objective-C, AppKit, Vulkan, Direct3D, Wine, or Forge headers.
 * Reusable by Forge subsystems (Vulkan, DX8, DuckStation, PCSX2, ...) or standalone
 * C/C++/Rust applications linking libbs_core.a directly.
 */
#ifndef BS_CORE_ABI_H
#define BS_CORE_ABI_H

#include "bs_abi_binding.h"
#include "bs_abi_gpu_wire.h"
#include "bs_abi_handles.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_CORE_ABI_VERSION          1u
#define BS_CORE_ABI_VERSION_V2       2u

/* Return codes */
#define BS_CORE_OK                   0
#define BS_CORE_ERR_DEVICE          -40
#define BS_CORE_ERR_INVALID         -41

/* Capability flags */
#define BS_CORE_CAP_BINDLESS        (1u << 0)
#define BS_CORE_CAP_FLIP            (1u << 1)
#define BS_CORE_CAP_RT              (1u << 2)
#define BS_CORE_CAP_MESH            (1u << 3)
#define BS_CORE_CAP_METAL4          (1u << 4)
#define BS_CORE_CAP_PARALLEL_ENC    (1u << 5)
#define BS_CORE_CAP_PLACEMENT_HEAP  (1u << 6)
#define BS_CORE_CAP_SPARSE_RESOURCES (1u << 7)
#define BS_CORE_CAP_VIEW_POOL       (1u << 8)
#define BS_CORE_CAP_SPEC_CONST      (1u << 9)
#define BS_CORE_CAP_SHADER_LOG      (1u << 10)
#define BS_CORE_CAP_BINARY_LINKING  (1u << 11)
#define BS_CORE_CAP_OCCLUSION_QUERY (1u << 12)
#define BS_CORE_CAP_TILE_SHADERS    (1u << 13)
#define BS_CORE_CAP_MULTIVIEW       (1u << 14)
#define BS_CORE_CAP_VRS             (1u << 15)
#define BS_CORE_CAP_ASYNC_COMPUTE_QUEUE (1u << 16)
#define BS_CORE_CAP_METALFX_SPATIAL      (1u << 17)
#define BS_CORE_CAP_METALFX_TEMPORAL     (1u << 18)
#define BS_CORE_CAP_METALFX_FRAME_INTERP (1u << 19)
#define BS_CORE_CAP_TENSOR               (1u << 20)
#define BS_CORE_CAP_ML_ENCODER           (1u << 21)
#define BS_CORE_CAP_ASYNC_IO             (1u << 22)
#define BS_CORE_CAP_METAL4_1             (1u << 23) /* macOS 27.0 / Metal 4.1 runtime */
#define BS_CORE_CAP_RGB_TEXBUF           (1u << 24) /* Native 3-channel RGB8/16/32* read-only texbuf (Apple11+) */
#define BS_CORE_CAP_TEX_VIEW_MIN_LOD     (1u << 25) /* MTLTextureViewDescriptor.minLOD > 0.0f (Apple11+) */

/* Resource slot kinds for bs_core_destroy_slot() */
enum bs_core_slot_kind {
    BS_CORE_SLOT_BUFFER         = 0u,
    BS_CORE_SLOT_TEXTURE        = 1u,
    BS_CORE_SLOT_SAMPLER        = 2u,
    BS_CORE_SLOT_LIBRARY        = 3u,
    BS_CORE_SLOT_PSO            = 4u,
    BS_CORE_SLOT_DEPTH_STENCIL  = 5u,
    BS_CORE_SLOT_COMPUTE_PSO    = 6u,
    BS_CORE_SLOT_HEAP           = 7u,
    BS_CORE_SLOT_VIEW_POOL      = 8u,
    BS_CORE_SLOT_BINARY_FUNC    = 9u,
    BS_CORE_SLOT_VIS_FUNC_TABLE = 10u,
    BS_CORE_SLOT_TILE_PSO       = 11u,
    BS_CORE_SLOT_RATE_MAP       = 12u,
    BS_CORE_SLOT_EVENT          = 13u,
    BS_CORE_SLOT_ACCEL_STRUCT   = 14u,
    BS_CORE_SLOT_ISECT_FUNC_TABLE = 15u,
    BS_CORE_SLOT_FX_SCALER      = 16u,
    BS_CORE_SLOT_TENSOR         = 17u,
    BS_CORE_SLOT_ML_PSO         = 18u,
    BS_CORE_SLOT_IO_FILE        = 19u
};

/* Compact Metal-native enums (matching Apple MTL* values 1:1) */
#define BS_CORE_LOAD_DONT_CARE       0u
#define BS_CORE_LOAD_LOAD            1u
#define BS_CORE_LOAD_CLEAR           2u
/* Optional bits on bs_core_pass_desc_t.depth_load_action for independent stencil ops
 * and aspect omission on combined Depth32Float_Stencil8 attachments (e.g. Vulkan dynamic rendering). */
#define BS_CORE_DS_LOAD_STENCIL_VALID  0x100u
#define BS_CORE_DS_LOAD_NO_STENCIL     0x200u
#define BS_CORE_DS_LOAD_NO_DEPTH       0x400u
/* Optional bit 31 on bs_core_pass_desc_t.load_action: caller proved zero read/write texture
 * hazard against prior fragment-only passes (allows concurrent GPU execution on TBDR). */
#define BS_CORE_LOAD_NO_AUTO_BARRIER   0x80000000u
/* Optional bit 30 on bs_core_pass_desc_t.load_action: caller proved prior Compute/Blit stages
 * only wrote image data consumed by Fragment/ROP (no Vertex/Indirect/Buffer dependency), allowing
 * a Fragment-only barrier (bar=1) so TBDR overlaps Vertex tiling with prior Compute passes. */
#define BS_CORE_LOAD_FRAG_ONLY_BARRIER 0x40000000u
/* Optional bit 31 on bs_core_dispatch[_indirect]_t.tpg_z: caller proved zero read/write texture
 * or buffer hazard against prior Render stages (allows concurrent GPU execution of Shadow/Render
 * passes alongside Compute passes, deferring the Render->Compute barrier until a dependent
 * dispatch, blit, or explicit Render->Compute stage barrier arrives). */
#define BS_CORE_DISPATCH_NO_RENDER_BARRIER 0x80000000u
/* Optional bit 30 on bs_core_dispatch[_indirect]_t.tpg_z: dispatch exact thread counts
 * via Metal 4 dispatchThreads:threadsPerThreadgroup: / dispatchThreadsWithIndirectBuffer:
 * (24-byte MTLDispatchThreadsIndirectArguments) instead of threadgroup multiples. */
#define BS_CORE_DISPATCH_THREADS_BIT       0x40000000u

#define BS_CORE_STORE_DONT_CARE      0u
#define BS_CORE_STORE_STORE          1u
#define BS_CORE_STORE_RESOLVE        2u

#define BS_CORE_PRIM_POINT           0u
#define BS_CORE_PRIM_LINE            1u
#define BS_CORE_PRIM_LINE_STRIP      2u
#define BS_CORE_PRIM_TRIANGLE        3u
#define BS_CORE_PRIM_TRIANGLE_STRIP  4u

/* Optional high bits on bs_core_draw_indirect_t.prim_type */
#define BS_CORE_DRAW_IND_DRAW_ID_BIT    0x10000000u
#define BS_CORE_DRAW_IND_NO_DRAW_ID_BIT 0x20000000u
#define BS_CORE_DRAW_IND_PREPASS_BIT    0x40000000u
#define BS_CORE_DRAW_IND_HAS_COUNT_BIT  0x80000000u

/* BS_CORE_INDEX_U16 / BS_CORE_INDEX_U32 live in abi/bs_abi_gpu_wire.h */

#define BS_CORE_FMT_RGBA8_UNORM      70u  /* MTLPixelFormatRGBA8Unorm */
#define BS_CORE_FMT_BGRA8_UNORM      80u  /* MTLPixelFormatBGRA8Unorm */
#define BS_CORE_FMT_BGRA8_UNORM_SRGB 81u  /* MTLPixelFormatBGRA8Unorm_sRGB */
#define BS_CORE_FMT_D32_FLOAT        252u /* MTLPixelFormatDepth32Float */

#define BS_CORE_CULL_NONE            0u
#define BS_CORE_CULL_FRONT           1u
#define BS_CORE_CULL_BACK            2u

#define BS_CORE_WINDING_CW           0u
#define BS_CORE_WINDING_CCW          1u

#define BS_CORE_NO_COLOR_SLOT        0xFFFFFFFFu /* Explicit depth-only / attachmentless color0 sentinel */
#define BS_CORE_TEX_USAGE_SWIZZLE_BGRA 64u       /* Hardware (B,G,R,A) base texture swizzle (e.g. B4G4R4A4 on ABGR4) */
#define BS_CORE_TEX_USAGE_NO_GPU_OPT   128u      /* Opt out of Metal GPU texture compression (allowGPUOptimizedContents = NO) */
#define BS_CORE_TEX_USAGE_LOSSY        (1u << 12)/* Opt-in Apple8+ MTLTextureCompressionTypeLossy (Private + GPU-opt color) */
#define BS_CORE_MAX_COLOR_ATTS       8u
#define BS_CORE_COLOR_MAP_UNUSED     0xFFu /* Sentinel for an unmapped logical color slot in set_color_attachment_map */
#define BS_CORE_MAX_VTX_ATTRS        BS_ABI_MAX_VTX_ATTRS
#define BS_CORE_MAX_VTX_BINDS        BS_ABI_MAX_VTX_BINDS

/* Argument binding kinds */
#define BS_CORE_ARG_BUFFER           0u
#define BS_CORE_ARG_TEXTURE          1u
#define BS_CORE_ARG_SAMPLER          2u
#define BS_CORE_ARG_VIS_FUNC_TABLE   3u
#define BS_CORE_ARG_ACCEL_STRUCT     4u
#define BS_CORE_ARG_ISECT_FUNC_TABLE 5u
#define BS_CORE_ARG_TENSOR           6u
#define BS_CORE_ARG_BINDLESS_TEX     7u /* Patron binds Core bindless texture table at binding_index (0..30) */
#define BS_CORE_SLOT_UNSET           0xFFu /* Sentinel indicating an optional Patron buffer slot is unused */

/* Raster dynamic state dirty mask */
#define BS_CORE_RASTER_DEPTH_BIAS_BIT   (1u << 0)
#define BS_CORE_RASTER_DEPTH_CLIP_BIT   (1u << 1)
#define BS_CORE_RASTER_BLEND_COLOR_BIT  (1u << 2)
#define BS_CORE_RASTER_FILL_MODE_BIT    (1u << 3)
#define BS_CORE_RASTER_DEPTH_BOUNDS_BIT (1u << 4)

/* Argument Buffer descriptor write entry kinds */
#define BS_CORE_ARGBUF_BUFFER           0u /* Writes MTLBuffer.gpuAddress + extra_u64 (slot 0 -> guard_buf) */
#define BS_CORE_ARGBUF_TEXTURE          1u /* Writes MTLTexture.gpuResourceID (slot 0 -> 1x1 placeholder_tex) */
#define BS_CORE_ARGBUF_SAMPLER          2u /* Writes MTLSamplerState.gpuResourceID (slot 0 -> default_sampler) */
#define BS_CORE_ARGBUF_RAW_U64          3u /* Writes extra_u64 verbatim */
#define BS_CORE_ARGBUF_VIS_FUNC_TABLE   4u /* Writes MTLVisibleFunctionTable.gpuResourceID */
#define BS_CORE_ARGBUF_ACCEL_STRUCT     5u /* Writes MTLAccelerationStructure.gpuResourceID */
#define BS_CORE_ARGBUF_ISECT_FUNC_TABLE 6u /* Writes MTLIntersectionFunctionTable.gpuResourceID */
#define BS_CORE_ARGBUF_TENSOR           7u /* Writes MTLTensor.gpuResourceID */
#define BS_CORE_ARGBUF_BINDLESS_TEX     8u /* Writes core bindless texture table gpuAddress (or guard_buf) */

/* Explicit Metal 4 stage barrier flags (maps 1:1 to MTLStages) */
#define BS_CORE_STAGE_VERTEX_BIT         (1u << 0)
#define BS_CORE_STAGE_FRAGMENT_BIT       (1u << 1)
#define BS_CORE_STAGE_DISPATCH_BIT       (1u << 2)
#define BS_CORE_STAGE_BLIT_BIT           (1u << 3)
#define BS_CORE_STAGE_OBJECT_BIT         (1u << 4)
#define BS_CORE_STAGE_MESH_BIT           (1u << 5)
#define BS_CORE_STAGE_RESOURCE_STATE_BIT (1u << 6)
#define BS_CORE_STAGE_TILE_BIT           (1u << 7)
#define BS_CORE_STAGE_ACCEL_STRUCT_BIT   (1u << 8)
#define BS_CORE_STAGE_ML_BIT             (1u << 9)

/* Live MTLDevice hardware feature flags (bs_core_caps_t.hw_features) */
#define BS_CORE_HW_FEAT_32BIT_FLOAT_FILTER (1u << 0)
#define BS_CORE_HW_FEAT_32BIT_MSAA         (1u << 1)
#define BS_CORE_HW_FEAT_BC_COMPRESSION     (1u << 2)
#define BS_CORE_HW_FEAT_QUERY_TEX_LOD      (1u << 3)
#define BS_CORE_HW_FEAT_PULL_MODEL_INTERP  (1u << 4)
#define BS_CORE_HW_FEAT_BARYCENTRIC_COORDS (1u << 5)
#define BS_CORE_HW_FEAT_FUNC_PTRS          (1u << 6)
#define BS_CORE_HW_FEAT_FUNC_PTRS_RENDER   (1u << 7)
#define BS_CORE_HW_FEAT_RT_FROM_RENDER     (1u << 8)
#define BS_CORE_HW_FEAT_PRIM_MOTION_BLUR   (1u << 9)
#define BS_CORE_HW_FEAT_PLACEMENT_SPARSE   (1u << 10)
#define BS_CORE_HW_FEAT_DYN_LIBS           (1u << 11)
#define BS_CORE_HW_FEAT_DYN_LIBS_RENDER    (1u << 12)
#define BS_CORE_HW_FEAT_IMAGEBLOCKS        (1u << 13)
#define BS_CORE_HW_FEAT_ALPHA0_BORDER_ERRATA (1u << 14) /* Apple7+ AGX: A8/A1BGR5/ABGR4 incompatible with OpaqueBlack */
#define BS_CORE_HW_FEAT_ATOMIC_FLOAT         (1u << 15) /* Apple7+: hardware device atomic_float */
#define BS_CORE_HW_FEAT_ATOMIC_U64_MINMAX    (1u << 16) /* Apple8+ macOS: hardware void device atomic_ulong min/max */
#define BS_CORE_HW_FEAT_LOSSY_COMPRESSION    (1u << 17) /* Apple8+: hardware MTLTextureCompressionTypeLossy */

/* Dynamic Apple GPU hardware scope detected at boot (Apple1..Apple11+ & live MTLDevice limits) */
typedef struct bs_core_hw_scope {
    uint32_t max_arg_buf_binds;        /* Apple1..11: 31 */
    uint32_t max_arg_tex_binds;        /* Apple1..2: 31, Apple3..4: 96, Apple5..11: 128 */
    uint32_t max_arg_smp_binds;        /* Apple1..11: 16 */
    uint32_t max_vtx_attrs;            /* Apple1..11: 31 */
    uint32_t max_vtx_buf_layouts;      /* Apple1..11: 31 */
    uint32_t max_color_atts;           /* Apple1: 4, Apple2..11: 8 */
    uint32_t max_color_bpp_per_sample; /* Apple1: 16, Apple2..3: 32, Apple4..8: 64, Apple9..11: 128 */
    uint32_t max_tile_mem_bytes;       /* Apple1..2: 0, Apple3: 16384, Apple4..11: 32768 */
    uint32_t max_visibility_query_bytes; /* Apple1..8: 65536 (8192 slots), Apple9..11: 262144 (32768 slots) */
    uint32_t max_viewports;            /* Apple1..4: 1, Apple5..11: 16 */
    uint32_t max_tex_dim_2d;           /* Apple1..2: 8192, Apple3..9: 16384, Apple10..11: 32768 */
    uint32_t max_tex_dim_3d;           /* Apple1..11: 2048 */
    uint32_t max_tex_array_layers;     /* Apple1..11: 2048 */
    uint32_t max_tensor_rank;          /* 16 if BS_CORE_CAP_TENSOR else 0 */
    uint32_t max_argbuf_samplers;      /* [dev maxArgumentBufferSamplerCount] */
    uint32_t max_tg_mem_bytes;         /* [dev maxThreadgroupMemoryLength] */
    uint32_t max_threads_per_tg[3];    /* [dev maxThreadsPerThreadgroup] */
    uint32_t read_write_tex_tier;      /* [dev readWriteTextureSupport] */
    uint32_t arg_buf_tier;             /* 1 = Tier1, 2 = Tier2 ([dev argumentBuffersSupport]) */
    uint64_t max_buffer_bytes;         /* [dev maxBufferLength] */
    uint64_t recommended_working_set;  /* [dev recommendedMaxWorkingSetSize] */
} bs_core_hw_scope_t;

/* ============================================================================
 * Capabilities & Telemetry
 * ============================================================================ */
typedef struct bs_core_caps {
    uint32_t           size;
    uint32_t           abi_version;
    uint32_t           gpu_family;
    uint32_t           max_in_flight;
    uint32_t           max_arg_buf_slots;
    uint32_t           max_buffer_slots;
    uint32_t           max_texture_slots;
    uint32_t           max_pso_slots;
    uint32_t           max_compute_pso_slots;
    uint32_t           max_sampler_slots;
    uint32_t           max_ds_slots;
    uint32_t           flags;
    bs_core_hw_scope_t hw_scope;
    uint32_t           hw_features;
    uint32_t           _pad_caps;
} bs_core_caps_t;

typedef struct bs_core_stats {
    uint64_t draws_encoded;
    uint64_t passes_opened;
    uint64_t passes_coalesced;
    uint64_t frames_committed;
    uint64_t present_flips;
    uint64_t present_copies;
    uint64_t assets_installed;
    uint64_t standin_fallbacks;
    uint64_t stale_installs_rejected;
    uint64_t objects_retired;
    uint64_t last_done_n;
    uint64_t residency_commits;
    uint64_t overlay_presents;
    uint32_t live_objects;
    uint32_t _pad_stats;
    uint64_t lib_compile_failed;
    uint64_t pso_compile_failed;
    uint64_t mesh_pso_compile_failed;
    uint64_t cpso_compile_failed;
    uint64_t draws_dropped_no_pso;
    uint64_t dispatches_dropped_no_cpso;
    uint64_t contract_violations;
    uint64_t contract_stale_res;
    uint64_t contract_oob_bind;
    uint64_t contract_argbuf_bad;
    uint64_t contract_drops;
    uint64_t contract_manifest_mismatch;
    uint64_t contract_unbound_slots;
    uint64_t contract_station_lag;
    uint64_t contract_leaks;
    uint64_t pso_archive_hits;
    uint64_t pso_archive_misses;
    uint32_t pso_archive_shards_loaded;
    uint32_t pso_archive_shards_retired;
} bs_core_stats_t;

/* ============================================================================
 * Loud Contract Enforcement & Per-Encoder Receipts (BS_NIBBLER E-Core Listener)
 * ============================================================================ */
#define BS_CORE_CONTRACT_NONE              0u
#define BS_CORE_CONTRACT_STALE_BUF         1u  /* set_arg non-zero buf slot miss -> guard_buf */
#define BS_CORE_CONTRACT_STALE_TEX         2u  /* set_arg non-zero tex slot miss -> placeholder_tex */
#define BS_CORE_CONTRACT_STALE_SMP         3u  /* set_arg non-zero sampler slot miss -> stale/no-op */
#define BS_CORE_CONTRACT_STALE_RES         4u  /* set_arg non-zero TLAS/VFT/IFT/Tensor slot miss */
#define BS_CORE_CONTRACT_OOB_BINDING       5u  /* set_arg / set_inline_bytes binding >= cap */
#define BS_CORE_CONTRACT_ARGBUF_OOB        6u  /* write_argbuf entry byte_offset+8 > dst_len or bad kind */
#define BS_CORE_CONTRACT_ARGBUF_STALE      7u  /* write_argbuf non-zero src_slot or dst_buf miss */
#define BS_CORE_CONTRACT_DROP_NO_PASS      8u  /* draw/set_pso/set_ds called with no open pass */
#define BS_CORE_CONTRACT_DROP_BAD_IB       9u  /* draw_indexed/indirect stale or missing index buffer */
#define BS_CORE_CONTRACT_DROP_BAD_IND      10u /* indirect draw/mesh/dispatch stale, missing, or OOB indirect buf */
#define BS_CORE_CONTRACT_DROP_ZERO_WORK    11u /* draw/draw_mesh/indirect/dispatch dropped due to 0 count or 0 dims */
#define BS_CORE_CONTRACT_WRONG_TEX_KIND    12u /* bound live texture MTLTextureType disagrees with PSO reflection */
#define BS_CORE_CONTRACT_UNBOUND_SLOT      13u /* PSO reflection requires a direct slot never bound on encoder */
#define BS_CORE_CONTRACT_NO_PSO            14u /* draw/dispatch dropped because PSO/CPSO failed or not ready */
#define BS_CORE_CONTRACT_WRONG_TEX_DTYPE   15u /* bound texture pixel-format family (float/uint/sint) != shader dtype */
#define BS_CORE_CONTRACT_PASS_PSO_MISMATCH 16u /* render pass attachment format/MSAA incompatible with bound PSO */
#define BS_CORE_CONTRACT_MALFORMED_STATE   17u /* NaN/Inf/invalid VP or raster state, OOB IB range, 0-dim create, empty inline */
#define BS_CORE_CONTRACT_EMPTY_PASS        18u /* render pass closed with 0 draws, no clear, and no resolve */
#define BS_CORE_CONTRACT_EMPTY_COMMIT      19u /* bs_core_commit submitted encoder(s) containing 0 GPU work */
#define BS_CORE_CONTRACT_ALL_GUARD_DRAW    20u /* 100% of shader-required bindings are dummy slot==0 guards */
#define BS_CORE_CONTRACT_UNINIT_RESOURCE   21u /* reading MTLStorageModePrivate texture/buffer with written_ever==0 */
#define BS_CORE_CONTRACT_STATION_LAG       22u /* pipeline station dwell or stall exceeded BS_NIBBLER threshold */
#define BS_CORE_CONTRACT_PIPELINE_THRASH   23u /* excessive pass breaks, PSO recompiles, stand-ins, or ICB misses */
#define BS_CORE_CONTRACT_LEAK_GROWTH       24u /* monotonic resource/RAM/VRAM growth across 5 consecutive 60-frame windows */
#define BS_CORE_CONTRACT_RETIRE_STALL      25u /* deferred retirement backlog growing without draining */
#define BS_CORE_CONTRACT_TEARDOWN_LEAK     26u /* live un-destroyed resources still active at bs_core_destroy */
#define BS_CORE_CONTRACT_CPU_SPIKE         27u /* high CPU usage during idle/0-draw frame window */
#define BS_CORE_CONTRACT_STORAGE_MISUSE    28u /* memoryless readback/blit/bind or non-resident resource bind */
#define BS_CORE_CONTRACT_UNSYNCED_HAZARD   29u /* cross-stage read of just-written texture without barrier */
#define BS_CORE_CONTRACT_GPU_FAULT         30u /* MTL4CommitFeedback reported GPU execution fault */
#define BS_CORE_CONTRACT_OUTPUT_NAN        31u /* GPU-written RT/storage/3D/present texture contains NaN texels */
#define BS_CORE_CONTRACT_OUTPUT_INF        32u /* GPU-written RT/storage/3D/present texture contains Inf texels */
#define BS_CORE_CONTRACT_OUTPUT_ALL_ZERO   33u /* GPU-written RT/storage/3D/present texture is 100% zero */
#define BS_CORE_CONTRACT_COUNT             34u

/* 8 Pipeline Station IDs packed in BS_CORE_CONTRACT_STATION_LAG detail_u ((id<<28) | dur_us) */
#define BS_CORE_STATION_CPU_PASS_DWELL     0u
#define BS_CORE_STATION_CPU_COMP_DWELL     1u
#define BS_CORE_STATION_PSO_COMPILE_WAIT   2u
#define BS_CORE_STATION_GPU_WAIT_STALL     3u
#define BS_CORE_STATION_DRAWABLE_WAIT      4u
#define BS_CORE_STATION_ALLOCATOR_WAIT     5u
#define BS_CORE_STATION_GPU_QUEUE_WAIT     6u
#define BS_CORE_STATION_GPU_EXEC_DWELL     7u
#define BS_CORE_STATION_COUNT              8u

/* Applied hardware-state receipt bitmask (bs_core_enc_receipts_t::applied_state_mask) */
#define BS_CORE_REC_STATE_VP          (1u << 0)
#define BS_CORE_REC_STATE_SCISSOR     (1u << 1)
#define BS_CORE_REC_STATE_CULL        (1u << 2)
#define BS_CORE_REC_STATE_DEPTH_BIAS  (1u << 3)
#define BS_CORE_REC_STATE_DEPTH_CLIP  (1u << 4)
#define BS_CORE_REC_STATE_BLEND_COLOR (1u << 5)
#define BS_CORE_REC_STATE_FILL_MODE   (1u << 6)
#define BS_CORE_REC_STATE_DS          (1u << 7)
#define BS_CORE_REC_STATE_STENCIL_REF  (1u << 8)
#define BS_CORE_REC_STATE_AMP          (1u << 9)
#define BS_CORE_REC_STATE_DEPTH_BOUNDS (1u << 10)
#define BS_CORE_REC_STATE_COLOR_MAP    (1u << 11)

typedef struct bs_core_enc_receipts {
    uint64_t passes_opened;
    uint64_t draws;
    uint64_t draws_indexed;
    uint64_t draws_indirect;
    uint64_t draws_mesh;
    uint64_t draws_mesh_indirect;
    uint64_t dispatches;
    uint64_t dispatches_indirect;
    uint64_t blits;
    uint64_t rt_builds;
    uint64_t contract_violations;
    uint32_t applied_state_mask;
    uint32_t empty_passes;
    uint64_t bytes_uploaded;
    uint64_t barriers_frag;
    uint64_t barriers_vtx;
    uint64_t barriers_comp;
    uint64_t barriers_intra;
    uint64_t blit_encs;
    uint64_t comp_encs;
} bs_core_enc_receipts_t;

#define BS_CORE_PERF_RING_CAP 128u

typedef struct bs_core_live_perf {
    char     gpu_name[64];
    float    fps_active;
    float    fps_avg;
    float    fps_1pct_low;
    float    fps_min;
    float    frame_ms;
    float    gpu_ms;
    uint32_t render_w;
    uint32_t render_h;
    uint32_t is_edr;
    uint32_t sample_count;  /* 0..BS_CORE_PERF_RING_CAP */
    uint64_t total_frames;
    uint64_t gpu_allocated_bytes;
    float    graph_ms[BS_CORE_PERF_RING_CAP]; /* Oldest -> newest frame delta ms */
} bs_core_live_perf_t;

/* ============================================================================
 * Command / Render / Compute / Blit Descriptors
 * ============================================================================ */
typedef struct bs_core_extra_color_att {
    uint32_t tex_slot;
    uint32_t tex_gen;
    uint32_t load_action;       /* BS_CORE_LOAD_* */
    uint32_t store_action;      /* BS_CORE_STORE_* */
    float    clear_rgba[4];     /* Float RGBA, or bit-exact raw uint32_t/int32_t bits for UINT/SINT formats */
    uint16_t level;             /* Optional mip level (0 default) */
    uint16_t slice;             /* Optional array slice / 3D depthPlane (0 default) */
    uint32_t resolve_tex_slot;  /* Optional MSAA resolve target for this attachment (0 = none) */
    uint32_t resolve_tex_gen;
    uint32_t resolve_mip_slice; /* bit31=explicit: bits0..3=lvl, 4..15=slc; 0=inherit level/slice */
} bs_core_extra_color_att_t;

typedef struct bs_core_pass_desc {
    uint32_t color_tex_slot;    /* 0 = current CAMetalLayer drawable */
    uint32_t color_tex_gen;
    uint32_t depth_tex_slot;    /* 0 = none */
    uint32_t depth_tex_gen;
    uint32_t load_action;       /* BS_CORE_LOAD_* */
    uint32_t store_action;      /* BS_CORE_STORE_* */
    uint32_t depth_load_action;
    uint32_t depth_store_action;
    float    clear_rgba[4]; /* Float RGBA, or bit-exact raw uint32_t/int32_t bits for UINT/SINT formats */
    float    clear_depth;
    uint32_t flags; /* Optional mip/slice packing: bits0..3=c0_lvl, 4..15=c0_slc, 16..19=d_lvl, 20..31=d_slc */
    uint32_t                  extra_color_count; /* 0..BS_CORE_MAX_COLOR_ATTS-1 */
    bs_core_extra_color_att_t extra_colors[BS_CORE_MAX_COLOR_ATTS - 1u];
    uint32_t                  resolve_tex_slot;  /* Optional MSAA resolve target for color 0 (0 = none) */
    uint32_t                  resolve_tex_gen;
    uint32_t                  resolve_mip_slice; /* bit31=explicit: bits0..3=lvl, 4..15=slc; 0=inherit c0 */
} bs_core_pass_desc_t;

typedef struct bs_core_set_pso {
    uint32_t pso_slot;
    uint32_t pso_gen;
    uint32_t stand_in_pso_slot; /* 0 = sync wait for compile; >0 = zero-stall stand-in */
    uint32_t stand_in_pso_gen;
} bs_core_set_pso_t;

typedef struct bs_core_set_ds {
    uint32_t ds_slot;
    uint32_t ds_gen;
    uint32_t stencil_ref;
    uint32_t reserved;
} bs_core_set_ds_t;

/* BS_CORE_MAX_VIEWPORTS lives in abi/bs_abi_gpu_wire.h */

typedef struct bs_core_viewport {
    float x, y, w, h, znear, zfar;
} bs_core_viewport_t;

typedef struct bs_core_scissor {
    uint32_t x, y, w, h;
} bs_core_scissor_t;

typedef struct bs_core_viewports_scissors {
    uint32_t           vp_count;  /* 1..BS_CORE_MAX_VIEWPORTS */
    uint32_t           sc_count;  /* 0..BS_CORE_MAX_VIEWPORTS */
    bs_core_viewport_t vps[BS_CORE_MAX_VIEWPORTS];
    bs_core_scissor_t  scs[BS_CORE_MAX_VIEWPORTS];
    uint32_t           cull_mode;
    uint32_t           winding;
} bs_core_viewports_scissors_t;

typedef struct bs_core_viewport_scissor {
    float    vp_x, vp_y, vp_w, vp_h, vp_znear, vp_zfar;
    uint32_t sc_x, sc_y, sc_w, sc_h;
    uint32_t cull_mode;
    uint32_t winding;
} bs_core_viewport_scissor_t;

typedef struct bs_core_set_arg {
    uint32_t arg_kind;      /* BS_CORE_ARG_* */
    uint32_t binding_index; /* 0..30 */
    uint32_t slot;
    uint32_t gen;
    uint32_t byte_offset;   /* For BS_CORE_ARG_BUFFER */
    uint32_t stages;        /* bit 0 = vertex, bit 1 = fragment */
} bs_core_set_arg_t;

typedef struct bs_core_draw {
    uint32_t prim_type;
    uint32_t vertex_start;
    uint32_t vertex_count;
    uint32_t instance_count;
    uint32_t base_instance;
    uint32_t reserved;
} bs_core_draw_t;

typedef struct bs_core_draw_indexed {
    uint32_t prim_type;
    uint32_t index_count;
    uint32_t index_type; /* BS_CORE_INDEX_U16 / U32 */
    uint32_t ib_slot;
    uint32_t ib_gen;
    uint32_t ib_byte_offset;
    uint32_t instance_count;
    int32_t  base_vertex;
    uint32_t base_instance;
    uint32_t reserved;
} bs_core_draw_indexed_t;

typedef struct bs_core_draw_indirect {
    uint32_t  prim_type;  /* Optional BS_CORE_DRAW_IND_* high bits */
    uint32_t  index_type; /* BS_CORE_INDEX_U16 / U32 */
    uint32_t  ib_slot;    /* 0 = non-indexed */
    uint32_t  ib_gen;
    uint32_t  ib_byte_offset;
    uint32_t  ind_slot;
    uint32_t  ind_gen;
    uint32_t  ind_byte_offset;
    uint32_t  draw_count;
    uint32_t  stride;
    uint32_t  count_byte_offset; /* Byte offset inside count_buf_id when HAS_COUNT_BIT set */
    uint32_t  draw_id_buf_slot;  /* Patron buffer index 0..30 for DrawID ICB when DRAW_ID_BIT set */
    bs_buf_id count_buf_id;      /* Explicit indirect-count buffer (raw == 0 when unused) */
} bs_core_draw_indirect_t;

typedef struct bs_core_draw_mesh {
    uint32_t tg_x, tg_y, tg_z;
    uint32_t obj_tpg_x, obj_tpg_y, obj_tpg_z;
    uint32_t mesh_tpg_x, mesh_tpg_y, mesh_tpg_z;
    uint32_t reserved;
} bs_core_draw_mesh_t;

typedef struct bs_core_draw_mesh_indirect {
    uint32_t ind_slot;
    uint32_t ind_gen;
    uint32_t ind_byte_offset;
    uint32_t draw_count;
    uint32_t stride;
    uint32_t obj_tpg_x, obj_tpg_y, obj_tpg_z;
    uint32_t mesh_tpg_x, mesh_tpg_y, mesh_tpg_z;
    uint32_t base_draw_id; /* First gl_DrawID value for draw i=0..draw_count-1 (0 = default) */
} bs_core_draw_mesh_indirect_t;

typedef struct bs_core_dispatch {
    uint32_t pso_slot;
    uint32_t pso_gen;
    uint32_t tg_x, tg_y, tg_z;
    uint32_t tpg_x, tpg_y, tpg_z;
} bs_core_dispatch_t;

typedef struct bs_core_dispatch_indirect {
    uint32_t pso_slot;
    uint32_t pso_gen;
    uint32_t buf_slot;
    uint32_t buf_gen;
    uint32_t byte_offset;
    uint32_t tpg_x, tpg_y, tpg_z;
} bs_core_dispatch_indirect_t;

typedef struct bs_core_blit_copy {
    uint32_t copy_kind; /* 0=buf->buf, 1=tex->buf, 2=buf->tex, 3=tex->tex, 4=tex->UMA readback */
    uint32_t src_slot;  /* 0xFFFFFFFF = optional UMA pool source */
    uint32_t src_gen;
    uint32_t dst_slot;  /* 0xFFFFFFFF = optional UMA pool dest */
    uint32_t dst_gen;
    uint32_t src_offset;
    uint32_t dst_offset;
    uint32_t byte_size;
    uint32_t width;
    uint32_t height;
    uint32_t bytes_per_row;
    uint32_t reserved; /* kind=1/2: (mip&0xFFFF)|((slice&0xFFFF)<<16); kind=3: BS_CORE_T2T_PACK */
} bs_core_blit_copy_t;

/* Canonical 4+12+4+12 Tex-to-Tex mip (0..15) & slice (0..4095) packing for copy_kind == 3. */
#define BS_CORE_T2T_PACK(smip, sslice, dmip, dslice)                          \
    (((uint32_t)(smip) & 0xFu) | (((uint32_t)(sslice) & 0xFFFu) << 4) |       \
     (((uint32_t)(dmip) & 0xFu) << 16) | (((uint32_t)(dslice) & 0xFFFu) << 20))
#define BS_CORE_T2T_SRC_MIP(p)   ((uint32_t)(p) & 0xFu)
#define BS_CORE_T2T_SRC_SLICE(p) (((uint32_t)(p) >> 4) & 0xFFFu)
#define BS_CORE_T2T_DST_MIP(p)   (((uint32_t)(p) >> 16) & 0xFu)
#define BS_CORE_T2T_DST_SLICE(p) (((uint32_t)(p) >> 20) & 0xFFFu)

/* Encoder-ordered cross-format texture copy bounced through the encoder's bs_mem transient lane.
 * Supports uncompressed <-> BC block-compressed and incompatible pixel format class copies. */
typedef struct bs_core_tex_bounce {
    uint32_t src_slot;
    uint32_t src_gen;
    uint32_t src_x;
    uint32_t src_y;
    uint32_t src_w;
    uint32_t src_h;
    uint32_t src_mip;
    uint32_t src_slice;
    uint32_t dst_slot;
    uint32_t dst_gen;
    uint32_t dst_x;
    uint32_t dst_y;
    uint32_t dst_w;
    uint32_t dst_h;
    uint32_t dst_mip;
    uint32_t dst_slice;
    uint32_t bytes_per_row;
    uint32_t byte_size;
} bs_core_tex_bounce_t;

typedef struct bs_core_present {
    uint32_t back_tex_slot;
    uint32_t back_tex_gen;
    uint32_t frame_n;
    uint32_t flags;
} bs_core_present_t;

typedef struct bs_core_raster_state {
    uint32_t mask; /* BS_CORE_RASTER_* */
    float    depth_bias;
    float    slope_scale;
    float    bias_clamp;
    uint32_t depth_clip_clamp; /* 0 = Clip, 1 = Clamp */
    uint32_t fill_mode_lines;  /* 0 = Fill, 1 = Lines */
    float    blend_rgba[4];
    float    depth_bounds_min; /* [0.0f, 1.0f], min <= max; (0.0f, 1.0f) disables */
    float    depth_bounds_max;
} bs_core_raster_state_t;

typedef struct bs_core_argbuf_entry {
    uint32_t byte_offset; /* 8-byte aligned offset inside dst_buf */
    uint32_t kind;        /* BS_CORE_ARGBUF_* */
    uint32_t src_slot;    /* 0 = Core built-in guard/placeholder */
    uint32_t src_gen;
    uint64_t extra_u64;   /* Buffer byte_offset (kind==0) or raw uint64 (kind==3) */
} bs_core_argbuf_entry_t;

typedef struct bs_core_stage_barrier {
    uint32_t after_stages;  /* Producer BS_CORE_STAGE_* bitmask */
    uint32_t before_stages; /* Consumer BS_CORE_STAGE_* bitmask */
} bs_core_stage_barrier_t;

/* ============================================================================
 * Resource & Pipeline Asset Descriptors
 * ============================================================================ */
typedef struct bs_core_buffer_desc {
    uint32_t slot;
    uint32_t gen;
    uint32_t byte_size;
    uint32_t reserved;
} bs_core_buffer_desc_t;

typedef struct bs_core_texture_desc {
    uint32_t slot;
    uint32_t gen;
    uint32_t width;
    uint32_t height;
    uint32_t pixel_format; /* BS_CORE_FMT_* / Apple MTLPixelFormat */
    uint32_t mip_levels;
    uint32_t sample_count;
    uint32_t usage_flags; /* bit0=Read, bit1=RT, bit2=Write, bit3=Shared, bit4=PFV, bit5=Memless, bit6=BGRA, bit7=NoGpuOpt, bits8..11=type, bit12=Lossy, bits16..31=depth/layers */
} bs_core_texture_desc_t;

typedef struct bs_core_upload_tex_desc {
    uint32_t slot;
    uint32_t gen;
    uint32_t width;
    uint32_t height;
    uint32_t bytes_per_row;
    uint32_t mip_level;
} bs_core_upload_tex_desc_t;

#define BS_CORE_SMP_EXACT_LOD_BIT    (1u << 15) /* min_mag_linear bit: use exact float lod_min/lod_max */
#define BS_CORE_SMP_REDUCTION_SHIFT  24u        /* min_mag_linear bits 24..25: 0=WeightedAvg, 1=Min, 2=Max */
#define BS_CORE_SMP_REDUCTION_MASK   3u
#define BS_CORE_SMP_UNNORMALIZED_BIT (1u << 26) /* min_mag_linear bit: MTLSamplerDescriptor.normalizedCoordinates = NO */

typedef struct bs_core_sampler_desc {
    uint32_t slot;
    uint32_t gen;
    uint32_t min_mag_linear;
    uint32_t addr_clamp;
    float    lod_bias; /* Hardware MTLSamplerDescriptor.lodBias (Metal 4 / macOS 26+) */
    float    lod_min;  /* Exact MTLSamplerDescriptor.lodMinClamp when BS_CORE_SMP_EXACT_LOD_BIT set */
    float    lod_max;  /* Exact MTLSamplerDescriptor.lodMaxClamp when BS_CORE_SMP_EXACT_LOD_BIT set */
} bs_core_sampler_desc_t;

typedef struct bs_core_ds_desc {
    uint32_t slot;
    uint32_t gen;
    uint32_t depth_compare_func; /* 0..7 matching MTLCompareFunction */
    uint32_t depth_write_enable;
} bs_core_ds_desc_t;

typedef struct bs_core_stencil_face {
    uint32_t fail_op;
    uint32_t depth_fail_op;
    uint32_t pass_op;
    uint32_t compare_func;
    uint32_t read_mask;
    uint32_t write_mask;
} bs_core_stencil_face_t;

typedef struct bs_core_ds_stencil_desc {
    uint32_t               slot;
    uint32_t               gen;
    uint32_t               depth_compare_func;
    uint32_t               depth_write_enable;
    uint32_t               stencil_enable;
    bs_core_stencil_face_t front;
    bs_core_stencil_face_t back;
} bs_core_ds_stencil_desc_t;

#define BS_CORE_LIB_FLAG_AIR_BINARY (1u << 0) /* Required: precompiled Apple AIR (.metallib / MTLB) binary */
#define BS_CORE_LIB_FLAG_NO_DISC_TS (1u << 1) /* Caller proved library binds zero discrete [[texture]]/[[sampler]] */
#define BS_CORE_LIB_FLAG_NO_SPEC    (1u << 2) /* Opt out of Metal 4 MTL4BlendStateUnspecialized specialization */

typedef struct bs_core_library_desc {
    uint32_t slot;
    uint32_t gen;
    uint32_t is_air_binary; /* Bitmask of BS_CORE_LIB_FLAG_* (BS_CORE_LIB_FLAG_AIR_BINARY required) */
    uint32_t msl_version;   /* Reserved (ignored; runtime MSL retired) */
} bs_core_library_desc_t;

typedef struct bs_core_vtx_attr {
    uint16_t location;
    uint16_t buffer_index;
    uint32_t mtl_format;
    uint32_t offset;
} bs_core_vtx_attr_t;

typedef struct bs_core_vtx_bind {
    uint32_t stride;
    uint32_t step_function; /* 1 = per-vertex, 2 = per-instance, 3 = constant */
    uint32_t buffer_index;  /* Patron-chosen Metal layout index (0..hw_scope.max_vtx_buf_layouts-1) */
    uint32_t step_rate;     /* 0 -> 1u default (or 0u when step_function == 3), else explicit Metal stepRate */
} bs_core_vtx_bind_t;

typedef struct bs_core_vtx_desc {
    uint32_t           attr_count;
    uint32_t           bind_count;
    bs_core_vtx_attr_t attrs[BS_CORE_MAX_VTX_ATTRS];
    bs_core_vtx_bind_t binds[BS_CORE_MAX_VTX_BINDS];
} bs_core_vtx_desc_t;

#define BS_CORE_PSO_FLAG_RASTER_DISCARD    1u /* Disable rasterizer while keeping vertex shader active */
#define BS_CORE_PSO_FLAG_SAFE_MATH         2u /* Compile PSO with MTLMathModeSafe (NoContraction) */
#define BS_CORE_PSO_FLAG_ALPHA_TO_COVERAGE 4u /* Enable MTL4AlphaToCoverageStateEnabled */
#define BS_CORE_PSO_FLAG_ALPHA_TO_ONE      8u /* Enable MTL4AlphaToOneStateEnabled */
#define BS_CORE_PSO_FLAG_TOPO_TRIANGLE     16u /* Set inputPrimitiveTopology = MTLPrimitiveTopologyClassTriangle */
#define BS_CORE_PSO_FLAG_USES_DRAW_ID      32u /* Vertex/Mesh shader reads DrawIndex via Patron-chosen draw_id_buf_slot (0..30) */
#define BS_CORE_PSO_FLAG_TOPO_LINE         64u  /* Set inputPrimitiveTopology = MTLPrimitiveTopologyClassLine */
#define BS_CORE_PSO_FLAG_TOPO_POINT        128u /* Set inputPrimitiveTopology = MTLPrimitiveTopologyClassPoint */
#define BS_CORE_PSO_FLAG_FLEX_COLOR_MAP    256u /* MTL4LogicalToPhysicalColorAttachmentMappingStateInherited */
#define BS_CORE_PSO_FLAG_FS_DISCARD        512u /* Fragment shader may discard/alpha-test (breaks TBDR HSR) */
#define BS_CORE_PSO_FLAG_FS_DEPTH_OUT      1024u /* Fragment shader writes depth/stencil (TBDR depth-write hazard) */

typedef struct bs_core_pso_desc {
    uint32_t           slot;
    uint32_t           gen;
    uint32_t           lib_slot;
    uint32_t           lib_gen;
    uint32_t           color_format;
    uint32_t           depth_format;
    uint32_t           sample_count;
    uint32_t           blend_enable;
    char               vs_entry[48];
    char               fs_entry[48];
    uint32_t           fs_lib_slot;
    uint32_t           fs_lib_gen;
    uint32_t           blend_factors;
    uint32_t           color_write_mask;
    bs_core_vtx_desc_t vtx_desc;
    uint32_t           extra_color_count;
    uint32_t           extra_color_formats[BS_CORE_MAX_COLOR_ATTS - 1u];
    uint32_t           extra_blend_enable[BS_CORE_MAX_COLOR_ATTS - 1u];
    uint32_t           extra_blend_factors[BS_CORE_MAX_COLOR_ATTS - 1u];
    uint32_t           extra_write_mask[BS_CORE_MAX_COLOR_ATTS - 1u];
    uint32_t           pso_flags;
    uint32_t           draw_id_buf_slot; /* Patron buffer index 0..30 when BS_CORE_PSO_FLAG_USES_DRAW_ID set */
} bs_core_pso_desc_t;

typedef struct bs_core_compute_pso_desc {
    uint32_t slot;
    uint32_t gen;
    uint32_t lib_slot;
    uint32_t lib_gen;
    char     cs_entry[48];
    uint32_t wg_x;     /* Optional exact threads-per-threadgroup hint (0 = unspecified) */
    uint32_t wg_y;
    uint32_t wg_z;
    uint32_t reserved;
} bs_core_compute_pso_desc_t;

typedef struct bs_core_mesh_pso_desc {
    uint32_t slot;
    uint32_t gen;
    uint32_t obj_lib_slot;
    uint32_t obj_lib_gen;
    uint32_t mesh_lib_slot;
    uint32_t mesh_lib_gen;
    uint32_t fs_lib_slot;
    uint32_t fs_lib_gen;
    char     obj_entry[48];
    char     mesh_entry[48];
    char     fs_entry[48];
    uint32_t payload_bytes;
    uint32_t max_obj_threads;
    uint32_t max_mesh_threads;
    uint32_t max_mesh_grid_tgs;
    uint32_t color_format;
    uint32_t depth_format;
    uint32_t sample_count;
    uint32_t blend_enable;
    uint32_t blend_factors;
    uint32_t color_write_mask;
    uint32_t raster_discard; /* 1 = rasterizerDiscardEnable (mpd.rasterizationEnabled = NO) */
    uint32_t extra_color_count;
    uint32_t extra_color_formats[BS_CORE_MAX_COLOR_ATTS - 1u];
    uint32_t extra_blend_enable[BS_CORE_MAX_COLOR_ATTS - 1u];
    uint32_t extra_blend_factors[BS_CORE_MAX_COLOR_ATTS - 1u];
    uint32_t extra_write_mask[BS_CORE_MAX_COLOR_ATTS - 1u];
    uint32_t pso_flags;
    uint32_t draw_id_buf_slot; /* Patron buffer index 0..30 when BS_CORE_PSO_FLAG_USES_DRAW_ID set */
} bs_core_mesh_pso_desc_t;

typedef struct bs_core_buf_tex_desc {
    uint32_t tex_slot;
    uint32_t tex_gen;
    uint32_t buf_slot;
    uint32_t buf_gen;
    uint32_t byte_offset;
    uint32_t texel_count;
    uint32_t pixel_format;
    uint32_t reserved;
} bs_core_buf_tex_desc_t;

typedef struct bs_core_tex_view_desc {
    uint32_t slot;
    uint32_t gen;
    uint32_t src_slot;
    uint32_t src_gen;
    uint32_t pixel_format;
    uint32_t tex_type;
    uint32_t base_mip;
    uint32_t mip_count;
    uint32_t base_layer;
    uint32_t layer_count;
    uint32_t swizzle;
    float    min_lod; /* macOS 27.0 / Metal 4.1 MTLTextureViewDescriptor.minLOD (0.0f default; finite >= 0) */
} bs_core_tex_view_desc_t;

typedef struct bs_core_destroy_slot {
    uint32_t slot_kind; /* BS_CORE_SLOT_* */
    uint32_t slot;
    uint32_t gen;
    uint32_t reserved;
    uint64_t retire_after_frame;
} bs_core_destroy_slot_t;

typedef struct bs_core_import_shared_buf {
    uint32_t slot;
    uint32_t gen;
    uint64_t byte_size;
    uint32_t unlink_fd;
    uint32_t reserved;
    char     path[256];
} bs_core_import_shared_buf_t;

/* ============================================================================
 * Shot 80: Placement MTLHeap, O(1) Offset Sub-Allocator & Resource Aliasing
 * ============================================================================ */
#define BS_CORE_HEAP_TYPE_PLACEMENT   0u
#define BS_CORE_HEAP_TYPE_AUTOMATIC   1u

#define BS_CORE_HEAP_STORAGE_PRIVATE  0u
#define BS_CORE_HEAP_STORAGE_SHARED   1u

#define BS_CORE_SPARSE_PAGE_NONE      0u
#define BS_CORE_SPARSE_PAGE_16K       1u
#define BS_CORE_SPARSE_PAGE_64K       2u
#define BS_CORE_SPARSE_PAGE_256K      3u

typedef struct bs_core_heap_desc {
    uint32_t slot;
    uint32_t gen;
    uint64_t byte_size;
    uint32_t heap_type;        /* BS_CORE_HEAP_TYPE_* */
    uint32_t storage_mode;     /* BS_CORE_HEAP_STORAGE_* */
    uint32_t sparse_page_size; /* BS_CORE_SPARSE_PAGE_* (optional, for placement sparse) */
    uint32_t max_allocs;       /* 0 = default (4096) */
} bs_core_heap_desc_t;

typedef struct bs_core_heap_alloc {
    uint64_t offset;
    uint64_t size;
    uint32_t node_id;
    uint32_t reserved;
} bs_core_heap_alloc_t;

typedef struct bs_core_heap_stats {
    uint64_t total_bytes;
    uint64_t used_bytes;
    uint64_t largest_free_block;
    uint32_t alloc_count;
    uint32_t live_resources;
} bs_core_heap_stats_t;

typedef struct bs_core_size_align {
    uint64_t size;
    uint64_t align;
} bs_core_size_align_t;

#define BS_CORE_HEAP_MAX_INTERVALS 256u

typedef struct bs_core_heap_interval {
    uint64_t byte_size;
    uint64_t align;
    uint32_t first_pass;
    uint32_t last_pass;
} bs_core_heap_interval_t;

typedef struct bs_core_heap_buffer_desc {
    uint32_t slot;
    uint32_t gen;
    uint32_t heap_slot;
    uint32_t heap_gen;
    uint64_t heap_offset;
    uint64_t byte_size;
} bs_core_heap_buffer_desc_t;

typedef struct bs_core_heap_texture_desc {
    bs_core_texture_desc_t tex;
    uint32_t               heap_slot;
    uint32_t               heap_gen;
    uint64_t               heap_offset;
} bs_core_heap_texture_desc_t;

/* ============================================================================
 * Shot 81: Placement Sparse Resources & Metal 4 MTLTextureViewPool
 * ============================================================================ */
#define BS_CORE_SPARSE_MAP            0u
#define BS_CORE_SPARSE_UNMAP          1u

typedef struct bs_core_sparse_tile_info {
    uint32_t tile_w;
    uint32_t tile_h;
    uint32_t tile_d;
    uint32_t page_bytes;
} bs_core_sparse_tile_info_t;

typedef struct bs_core_sparse_texture_desc {
    bs_core_texture_desc_t tex;
    uint32_t               sparse_page_size; /* BS_CORE_SPARSE_PAGE_16K / 64K / 256K */
    uint32_t               reserved;
} bs_core_sparse_texture_desc_t;

typedef struct bs_core_sparse_buffer_desc {
    uint32_t slot;
    uint32_t gen;
    uint64_t byte_size;
    uint32_t sparse_page_size; /* BS_CORE_SPARSE_PAGE_16K / 64K / 256K */
    uint32_t reserved;
} bs_core_sparse_buffer_desc_t;

typedef struct bs_core_sparse_tex_op {
    uint32_t mode;             /* BS_CORE_SPARSE_MAP / UNMAP */
    uint32_t ox, oy, oz;       /* Origin in tiles */
    uint32_t sx, sy, sz;       /* Size in tiles */
    uint32_t mip_level;
    uint32_t slice;
    uint32_t heap_tile_offset; /* Starting tile offset in placement heap */
    uint32_t reserved;
} bs_core_sparse_tex_op_t;

typedef struct bs_core_sparse_buf_op {
    uint32_t mode;             /* BS_CORE_SPARSE_MAP / UNMAP */
    uint32_t tile_offset;      /* Buffer range start in tiles */
    uint32_t tile_count;       /* Buffer range length in tiles */
    uint32_t heap_tile_offset; /* Starting tile offset in placement heap */
} bs_core_sparse_buf_op_t;

typedef struct bs_core_view_pool_desc {
    uint32_t slot;
    uint32_t gen;
    uint32_t view_count;
    uint32_t reserved;
} bs_core_view_pool_desc_t;

typedef struct bs_core_view_pool_tex_desc {
    uint32_t pool_slot;
    uint32_t pool_gen;
    uint32_t index;
    uint32_t tex_slot;
    uint32_t tex_gen;
    uint32_t pixel_format; /* 0 = copy default texture view; >0 = custom MTLTextureViewDescriptor */
    uint32_t tex_type;
    uint32_t base_mip;
    uint32_t mip_count;
    uint32_t base_layer;
    uint32_t layer_count;
    uint32_t swizzle;
    float    min_lod; /* macOS 27.0 / Metal 4.1 MTLTextureViewDescriptor.minLOD (0.0f default; finite >= 0) */
} bs_core_view_pool_tex_desc_t;

typedef struct bs_core_view_pool_buf_tex_desc {
    uint32_t pool_slot;
    uint32_t pool_gen;
    uint32_t index;
    uint32_t buf_slot;
    uint32_t buf_gen;
    uint32_t byte_offset;
    uint32_t bytes_per_row;
    uint32_t width;
    uint32_t height;
    uint32_t pixel_format;
    uint32_t usage_flags;
    uint32_t reserved;
} bs_core_view_pool_buf_tex_desc_t;

/* Hardware Specialization Constants (canonical layout in abi/bs_abi_binding.h) & Shader Logging */
#define BS_CORE_SPEC_BOOL    BS_SPEC_BOOL
#define BS_CORE_SPEC_INT8    BS_SPEC_INT8
#define BS_CORE_SPEC_UINT8   BS_SPEC_UINT8
#define BS_CORE_SPEC_INT16   BS_SPEC_INT16
#define BS_CORE_SPEC_UINT16  BS_SPEC_UINT16
#define BS_CORE_SPEC_INT32   BS_SPEC_INT32
#define BS_CORE_SPEC_UINT32  BS_SPEC_UINT32
#define BS_CORE_SPEC_HALF    BS_SPEC_HALF
#define BS_CORE_SPEC_FLOAT   BS_SPEC_FLOAT

#define BS_CORE_LOG_DEBUG    1u
#define BS_CORE_LOG_INFO     2u
#define BS_CORE_LOG_NOTICE   3u
#define BS_CORE_LOG_ERROR    4u
#define BS_CORE_LOG_FAULT    5u

typedef bs_spec_const_t bs_core_spec_const_t;

/* ============================================================================
 * Shot 83: MTL4BinaryFunction, Dynamic/Static Linking & Function Stitching
 * ============================================================================ */
#define BS_CORE_MAX_BINARY_FUNCS             8192u
#define BS_CORE_MAX_VIS_FUNC_TABLES          1024u
#define BS_CORE_MAX_LINKED_FUNCS             8192u
#define BS_CORE_BINFUNC_NONE                 0u
#define BS_CORE_BINFUNC_PIPELINE_INDEPENDENT (1u << 0)

typedef struct bs_core_binary_func_desc {
    uint32_t slot;
    uint32_t gen;
    uint32_t lib_slot;
    uint32_t lib_gen;
    uint32_t options; /* BS_CORE_BINFUNC_* */
    uint32_t reserved;
    char     entry[48];
    char     bin_name[48];
} bs_core_binary_func_desc_t;

typedef struct bs_core_func_ref {
    uint32_t lib_slot;
    uint32_t lib_gen;
    char     entry[48];
} bs_core_func_ref_t;

typedef struct bs_core_linked_pso_desc {
    bs_core_pso_desc_t pso;
    uint32_t           vs_bin_count;
    uint32_t           vs_bin_slots[8];
    uint32_t           vs_bin_gens[8];
    uint32_t           fs_bin_count;
    uint32_t           fs_bin_slots[8];
    uint32_t           fs_bin_gens[8];
    uint32_t           vs_static_count;
    bs_core_func_ref_t vs_static[8];
    uint32_t           fs_static_count;
    bs_core_func_ref_t fs_static[8];
    uint32_t           max_call_stack_depth;
    uint32_t           support_binary_linking; /* bit0=VS, bit1=FS */
} bs_core_linked_pso_desc_t;

typedef struct bs_core_linked_compute_pso_desc {
    bs_core_compute_pso_desc_t pso;
    uint32_t                   bin_count;
    uint32_t                   bin_slots[16];
    uint32_t                   bin_gens[16];
    uint32_t                   static_count;
    bs_core_func_ref_t         statics[8];
    uint32_t                   max_call_stack_depth;
    uint32_t                   support_binary_linking;
    /* Optional external arrays for bin_count > 16 (up to BS_CORE_MAX_LINKED_FUNCS); NULL uses inline [16]. */
    const uint32_t             *bin_slots_ptr;
    const uint32_t             *bin_gens_ptr;
    /* Optional specialization constants for the linked compute entry point (NULL/0 = none). */
    const bs_core_spec_const_t *spec_consts;
    uint32_t                    spec_const_count;
    uint32_t                    spec_pad;
} bs_core_linked_compute_pso_desc_t;

typedef struct bs_core_stitch_node {
    char     func_name[48];
    uint32_t arg_count;
    int32_t  arg_sources[8]; /* <0: input arg -(v+1); >=0: output of node[v] */
} bs_core_stitch_node_t;

typedef struct bs_core_stitched_func_desc {
    char                  stitched_name[48];
    uint32_t              lib_slot;
    uint32_t              lib_gen;
    uint32_t              fn_count;
    uint32_t              node_count; /* last node is outputNode */
    char                  fn_names[8][48];
    bs_core_stitch_node_t nodes[8];
} bs_core_stitched_func_desc_t;

typedef struct bs_core_vis_func_table_desc {
    uint32_t        slot;
    uint32_t        gen;
    uint32_t        pso_slot;
    uint32_t        pso_gen;
    uint32_t        is_compute; /* 0 = render PSO, 1 = compute PSO */
    uint32_t        stage_mask; /* BS_CORE_STAGE_VERTEX_BIT / BS_CORE_STAGE_FRAGMENT_BIT for render */
    uint32_t        func_count;
    uint32_t        reserved;
    uint32_t        bin_slots[16];
    uint32_t        bin_gens[16];
    char            func_names[16][48]; /* Optional: when bin_slots[i]==0, lookup by static/stitched name */
    /* Optional external arrays for func_count > 16 (up to BS_CORE_MAX_LINKED_FUNCS); NULL uses inline [16]. */
    const uint32_t *bin_slots_ptr;
    const uint32_t *bin_gens_ptr;
} bs_core_vis_func_table_desc_t;

/* ============================================================================
 * Shot 84-86: Extended Render Pass (Visibility Queries, Tile, Multiview, VRS, Sample Pos)
 * ============================================================================ */
#define BS_CORE_VIS_DISABLED          0u
#define BS_CORE_VIS_BOOLEAN           1u
#define BS_CORE_VIS_COUNTING          2u

#define BS_CORE_VIS_TYPE_RESET        0u
#define BS_CORE_VIS_TYPE_ACCUMULATE   1u

#define BS_CORE_VIS_OPT_NONE          0u
#define BS_CORE_VIS_OPT_DEVICE        (1u << 0)
#define BS_CORE_VIS_OPT_RESOURCE_ALIAS (1u << 1)

#define BS_CORE_DS_RESOLVE_NONE       0u
#define BS_CORE_DS_RESOLVE_SAMPLE0    1u
#define BS_CORE_DS_RESOLVE_MIN        2u
#define BS_CORE_DS_RESOLVE_MAX        3u

/* Metal 4 multi-CB render pass stitching flags (MTL4RenderEncoderOptions). */
#define BS_CORE_PASS_OPT_SUSPENDING   (1u << 0) /* MTL4RenderEncoderOptionSuspending */
#define BS_CORE_PASS_OPT_RESUMING     (1u << 1) /* MTL4RenderEncoderOptionResuming */

/* bs_core_sample_pos_t lives in abi/bs_abi_gpu_wire.h */

typedef struct bs_core_pass_ext {
    uint32_t             visibility_buf_slot;        /* 0 = none */
    uint32_t             visibility_buf_gen;
    uint32_t             visibility_type;            /* BS_CORE_VIS_TYPE_* */
    uint32_t             render_target_array_length; /* 0 = default */
    uint32_t             rate_map_slot;              /* 0 = none */
    uint32_t             rate_map_gen;
    uint32_t             sample_pos_count;           /* 0..16 */
    uint32_t             imageblock_sample_length;   /* 0 = default */
    uint32_t             tile_width;                 /* 0 = automatic */
    uint32_t             tile_height;                /* 0 = automatic */
    uint32_t             threadgroup_memory_length;   /* 0 = default */
    uint32_t             render_target_width;         /* 0 = derive from attachments (attachmentless requires >0) */
    uint32_t             render_target_height;        /* 0 = derive from attachments (attachmentless requires >0) */
    uint32_t             default_raster_sample_count; /* 0 = none; 1/2/4 for attachmentless passes */
    bs_core_sample_pos_t sample_positions[16];
    uint32_t             depth_resolve_tex_slot;     /* 0 = none (MSAA depth/stencil hardware resolve target) */
    uint32_t             depth_resolve_tex_gen;
    uint32_t             depth_resolve_mode;         /* BS_CORE_DS_RESOLVE_* */
    uint32_t             stencil_resolve_mode;       /* BS_CORE_DS_RESOLVE_* */
    uint32_t             depth_resolve_level;
    uint32_t             depth_resolve_slice;
    uint32_t             support_color_attachment_map; /* 1 = MTL4RenderPassDescriptor.supportColorAttachmentMapping */
    uint32_t             render_encoder_options;       /* BS_CORE_PASS_OPT_{SUSPENDING,RESUMING} */
} bs_core_pass_ext_t;

/* ============================================================================
 * Shot 85: Apple Silicon TBDR Tile Shaders (MTL4TileRenderPipelineDescriptor)
 * ============================================================================ */
typedef struct bs_core_tile_pso_desc {
    uint32_t slot;
    uint32_t gen;
    uint32_t lib_slot;
    uint32_t lib_gen;
    char     tile_entry[48];
    uint32_t sample_count;
    uint32_t color_count; /* 1..BS_CORE_MAX_COLOR_ATTS */
    uint32_t threadgroup_matches_tile;
    uint32_t max_threads_per_tg;
    uint32_t color_formats[BS_CORE_MAX_COLOR_ATTS];
} bs_core_tile_pso_desc_t;

/* ============================================================================
 * Shot 86: Multiview / Vertex Amplification & VRS (MTLRasterizationRateMap)
 * (bs_core_vtx_amp_view_mapping_t lives in abi/bs_abi_gpu_wire.h)
 * ============================================================================ */

typedef struct bs_core_rate_map_desc {
    uint32_t     slot;
    uint32_t     gen;
    uint32_t     screen_w;
    uint32_t     screen_h;
    uint32_t     sample_w;
    uint32_t     sample_h;
    uint32_t     layer_count; /* 1..8 */
    uint32_t     reserved;
    const float *horiz_rates; /* layer_count * sample_w floats in (0, 1] */
    const float *vert_rates;  /* layer_count * sample_h floats in (0, 1] */
} bs_core_rate_map_desc_t;

/* ============================================================================
 * Shot 87: Cross-Queue GPU Events (MTLEvent / MTLSharedEvent) & Async Compute
 * ============================================================================ */
#define BS_CORE_QUEUE_GRAPHICS  0u
#define BS_CORE_QUEUE_COMPUTE   1u

#define BS_CORE_EVENT_GPU_ONLY  0u
#define BS_CORE_EVENT_SHARED    1u

typedef struct bs_core_event_desc {
    uint32_t slot;
    uint32_t gen;
    uint32_t flags; /* BS_CORE_EVENT_* */
    uint32_t reserved;
    uint64_t initial_value;
} bs_core_event_desc_t;

/* Shared RT / MetalFX / ML Tensor / Async IO wire PODs live in abi/bs_abi_gpu_wire.h. */

/* MetalFX quality presets and vendor-convention normalization flags (core_polish / forge_polish) */
#define BS_POLISH_QUAL_NATIVE_AA         0u /* 1.0x */
#define BS_POLISH_QUAL_ULTRA_QUALITY     1u /* 1.3x */
#define BS_POLISH_QUAL_QUALITY           2u /* 1.5x */
#define BS_POLISH_QUAL_BALANCED          3u /* 1.7x */
#define BS_POLISH_QUAL_PERFORMANCE       4u /* 2.0x */
#define BS_POLISH_QUAL_ULTRA_PERFORMANCE 5u /* 3.0x */

#define BS_POLISH_FLAG_DEPTH_REVERSED    (1u << 0)
#define BS_POLISH_FLAG_MV_NDC            (1u << 1) /* MV in [-1,1] UV/NDC -> multiply by input dims */
#define BS_POLISH_FLAG_MV_FLIP_X         (1u << 2)
#define BS_POLISH_FLAG_MV_FLIP_Y         (1u << 3)
#define BS_POLISH_FLAG_JITTER_FLIP_Y     (1u << 4)
#define BS_POLISH_FLAG_HDR               (1u << 5)
#define BS_POLISH_FLAG_LINEAR_COLOR      (1u << 6)
#define BS_POLISH_FLAG_AUTO_EXPOSURE     (1u << 7)
#define BS_POLISH_FX_ID_TAG              0x80000000u /* High bit in fx_slot tagging Option A bs_fx_id */

typedef struct bs_core_polish_norm {
    uint32_t input_w;
    uint32_t input_h;
    uint32_t output_w;
    uint32_t output_h;
    uint32_t flags; /* BS_POLISH_FLAG_* */
    uint32_t reserved;
} bs_core_polish_norm_t;

/* Shared ML Tensor/Dispatch & Async IO wire PODs live in abi/bs_abi_gpu_wire.h. */

/* ============================================================================
 * Live GPU Diagnostic Inspection (Single-Frame Texture/Volume Value Stats)
 * ============================================================================ */
typedef struct bs_core_tex_stats {
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    uint32_t array_layers;
    uint32_t mip_levels;
    uint32_t texture_type;   /* Raw MTLTextureType value (0=1D,2=2D,3=2DArr,5=Cube,6=CubeArr,7=3D) */
    uint32_t pixel_format;   /* Raw MTLPixelFormat value */
    uint32_t format_known;   /* 1 if pixel_format decoded into min/max/mean/NaN stats, 0 = metadata only */
    uint32_t sampled_texels;
    uint32_t zero_texels;
    uint32_t nan_texels;
    uint32_t inf_texels;
    uint32_t neg_texels;
    float    min_rgba[4];
    float    max_rgba[4];
    float    mean_rgba[4];
    uint32_t raw_nonzero_units; /* Non-zero raw 16-byte texels or BC blocks */
    uint32_t raw_allones_units; /* All-0xFF raw 16-byte texels or BC blocks (e.g. unmapped VT entries) */
    uint32_t raw_sample_u32[4]; /* First non-zero (non-0xFF preferred) raw u32[4] texel or BC block */
    uint32_t is_bc_raw;         /* 1 if sampled_texels/zero_texels/raw_* count 4x4 BC blocks */
    uint32_t regions_sampled;   /* Cells read: 1 for surfaces <= 512x512, else a grid spread over the whole surface */
    uint32_t regions_nonzero;   /* Cells holding any non-zero byte (occupancy of e.g. a streamed tile cache) */
} bs_core_tex_stats_t;

typedef struct bs_core_sync_stats {
    uint64_t done_serial;
    uint64_t submitted_serial;
    uint64_t compute_submitted_serial;
    uint32_t live_events;
    uint32_t retired_events_pending;
} bs_core_sync_stats_t;

/* Compact 4-bit texture dimensionality nibble (0 = none/wildcard, 1..10 = MTLTextureType). */
typedef enum bs_core_tex_kind_nibble {
    BS_CORE_TK_NONE        = 0u,
    BS_CORE_TK_1D          = 1u,
    BS_CORE_TK_1D_ARRAY    = 2u,
    BS_CORE_TK_2D          = 3u,
    BS_CORE_TK_2D_ARRAY    = 4u,
    BS_CORE_TK_2D_MS       = 5u,
    BS_CORE_TK_CUBE        = 6u,
    BS_CORE_TK_CUBE_ARRAY  = 7u,
    BS_CORE_TK_3D          = 8u,
    BS_CORE_TK_2D_MS_ARRAY = 9u,
    BS_CORE_TK_BUF         = 10u
} bs_core_tex_kind_nibble_t;

/* Compact 2-bit texture pixel/shader data-type family (0 = wildcard/any, 1..3 = float/uint/sint). */
typedef enum bs_core_tex_dtype_2b {
    BS_CORE_DT_ANY   = 0u,
    BS_CORE_DT_FLOAT = 1u,
    BS_CORE_DT_UINT  = 2u,
    BS_CORE_DT_SINT  = 3u
} bs_core_tex_dtype_2b_t;

/* Compact resource metadata flags owned by core_resource. */
typedef enum bs_core_res_flag_bits {
    BS_CORE_RF_WRITTEN      = (1u << 0),
    BS_CORE_RF_PRIVATE      = (1u << 1),
    BS_CORE_RF_MEMORYLESS   = (1u << 2),
    BS_CORE_RF_RESIDENT     = (1u << 3),
    BS_CORE_RF_PROBE_DIRTY  = (1u << 4),
    BS_CORE_RF_IEEE_FLOAT   = (1u << 5),
    BS_CORE_RF_SHADER_WRITE = (1u << 6)
} bs_core_res_flag_bits_t;

/* Read-only flat handle metadata snapshot (GPU address/resourceID, byte size, CPU mapping, flags). */
typedef struct bs_core_res_meta {
    uint64_t gpu_id;
    uint64_t byte_len;
    void    *cpu_ptr;
    uint32_t parent_slot;
    uint8_t  tex_kind;
    uint8_t  tex_dtype;
    uint8_t  res_flags;
    uint8_t  _pad;
} bs_core_res_meta_t;

/* Live resource residency, retire-queue, buffer-byte, and staging-lane accounting owned by core_resource. */
typedef struct bs_core_res_health {
    uint32_t live_by_kind[20];
    uint32_t live_iosurf_tex;
    uint32_t retire_pending;
    uint32_t retire_ovf;
    uint32_t residency_live;
    uint32_t live_objects;
    uint64_t residency_commits;
    uint64_t objects_retired;
    uint64_t assets_installed;
    uint64_t stale_installs_rejected;
    uint64_t live_buf_bytes;
    uint64_t internal_bufs_created;
    uint64_t internal_buf_bytes;
    uint64_t lane_inline_cache_hits;
    uint64_t lane_ring_overflows;
    uint64_t lane_uma_nocopy_blits;
    uint64_t lane_uma_stage_blits;
    uint64_t lane_uma_nocopy_rbs;
} bs_core_res_health_t;

/* Option A command-encoder PSO, depth-stencil, argument, and ML dispatch PODs (shared with forge_frame). */
typedef struct bs_core_cmd_set_pso_ids {
    bs_pso_id pso_id;
    bs_pso_id standin_id;
    uint32_t  diag_slot;
    uint32_t  diag_gen;
    uint32_t  diag_oob;
} bs_core_cmd_set_pso_ids_t;

typedef struct bs_core_cmd_set_ds_ids {
    bs_ds_id ds_id;
    uint32_t stencil_ref;
    uint32_t diag_slot;
    uint32_t diag_gen;
    uint32_t diag_oob;
} bs_core_cmd_set_ds_ids_t;

typedef struct bs_core_cmd_arg_ids {
    uint32_t arg_kind;      /* BS_CORE_ARG_* */
    uint32_t binding_index;
    uint32_t byte_offset;
    uint32_t diag_slot;     /* Non-zero if caller requested a handle (0 = intentional unbind/guard) */
    uint32_t diag_gen;
    uint32_t diag_oob;
    uint64_t handle_raw;    /* Packed Option A bs_*_id.raw */
} bs_core_cmd_arg_ids_t;

typedef struct bs_core_cmd_ml_dispatch {
    bs_ml_pso_id ml_pso_id;
    bs_heap_id   intermediates_heap;
    uint32_t     binding_count;
    uint32_t     diag_pso_slot;
    uint32_t     buf_indices[16];
    bs_tensor_id tensor_ids[16];
} bs_core_cmd_ml_dispatch_t;

/* Core Shader log callback & build/archive stats POD (shared with forge_shader). */
typedef void (*bs_core_shader_log_fn_t)(void *user_ctx, uint32_t level,
                                        const char *subsystem, const char *category,
                                        const char *message);

typedef struct bs_core_shader_build_stats {
    uint32_t archive_shards_loaded;
    uint32_t archive_shards_retired;
    uint64_t archive_hits;
    uint64_t archive_misses;
    uint64_t lib_compile_failed;
    uint64_t pso_compile_failed;
    uint64_t mesh_pso_compile_failed;
    uint64_t cpso_compile_failed;
    uint32_t jobs_total;
    uint32_t base_built;
    uint32_t spec_hits;
    uint32_t spec_fallback;
    uint32_t lib_dedup_hits;
    uint32_t lib_msl_compiled;
    uint32_t lib_air_loaded;
    uint32_t pool_workers;
    uint32_t archive_inc_flushes;
    uint32_t archive_flush_in_flight;
    uint32_t gameplay_mode_active;
} bs_core_shader_build_stats_t;

/* Core Command encoding & fallback telemetry POD (shared with forge_frame). */
typedef struct bs_core_cmd_stats {
    uint64_t draws_encoded;
    uint64_t passes_opened;
    uint64_t passes_coalesced;
    uint64_t draws_dropped_no_pso;
    uint64_t dispatches_dropped_no_cpso;
    uint64_t standin_fallbacks;
} bs_core_cmd_stats_t;

/* Option A Ray Tracing BLAS/TLAS build & instance descriptors (shared with forge_resource & forge_frame). */
typedef struct bs_core_rt_geom_ids {
    bs_buf_id vb_id;
    uint32_t  vb_offset;
    uint32_t  vb_stride;
    bs_buf_id ib_id;
    uint32_t  ib_offset;
    uint32_t  index_type;     /* BS_CORE_INDEX_U16 / U32 */
    uint32_t  triangle_count; /* triangle count or AABB count */
    uint32_t  opaque;
    uint32_t  geom_type;      /* BS_CORE_RT_GEOM_TRIANGLES (0) or AABBS (1) */
    uint32_t  vertex_format;  /* BS_CORE_RT_VTX_FMT_* */
    bs_buf_id xform_id;
    uint32_t  xform_offset;
    uint32_t  max_vertex;
    bs_buf_id prim_data_id;        /* Optional per-primitive data buffer (raw == 0 -> none) */
    uint32_t  prim_data_offset;    /* Byte offset into prim_data_id */
    uint32_t  prim_data_stride;    /* Multiple of 4; 0 -> prim_data_elem_size */
    uint32_t  prim_data_elem_size; /* Multiple of 4 bytes copied per primitive into AS (0 = off) */
} bs_core_rt_geom_ids_t;

typedef struct bs_core_rt_build_ids {
    uint32_t                     is_tlas;
    uint32_t                     usage_flags;
    uint32_t                     geom_count;
    uint32_t                     inst_count;
    bs_buf_id                    inst_buf_id;
    uint32_t                     inst_buf_offset;
    uint32_t                     reserved;
    bs_core_rt_geom_ids_t        geoms[BS_CORE_RT_MAX_GEOMS];
    const bs_core_rt_geom_ids_t *geoms_ptr;
} bs_core_rt_build_ids_t;

typedef struct bs_core_rt_instance_ids {
    float    transform_4x3[12]; /* 4 columns x 3 rows */
    uint32_t options;
    uint32_t mask;
    uint32_t isect_table_offset;
    uint32_t user_id;
    bs_as_id blas_id;
} bs_core_rt_instance_ids_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_CORE_ABI_H */
