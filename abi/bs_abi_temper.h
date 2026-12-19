/*
 * Blacksmith/abi/bs_abi_temper.h
 * Pure-C23 shared Hardware-Family Temper types, feature fences, and profile PODs.
 *
 * ZERO functions, ZERO state, ZERO Metal/OS/Engine/Patron headers.
 * Includes only C standard headers (<stdint.h>).
 */
#ifndef BS_ABI_TEMPER_H
#define BS_ABI_TEMPER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_TEMPER_ABI_VERSION      1u
#define BS_TEMPER_MAX_PERF_LEVELS  4u

/* Texture dimensionality kinds for Temper dimension validation. */
#define BS_TEMPER_TEX_DIM_1D       1u
#define BS_TEMPER_TEX_DIM_2D       2u
#define BS_TEMPER_TEX_DIM_3D       3u
#define BS_TEMPER_TEX_DIM_CUBE     4u
#define BS_TEMPER_TEX_DIM_2D_ARRAY 5u

/* Execution path selected by a Temper feature fence. */
typedef enum bs_temper_exec_mode {
    BS_TEMPER_MODE_UNSUPPORTED = 0u, /* Fenced off: neither HW nor SW emulation available */
    BS_TEMPER_MODE_SW_EMULATE  = 1u, /* No native HW unit; route through Blacksmith SW emulation */
    BS_TEMPER_MODE_NATIVE_HW   = 2u  /* Native Apple Silicon hardware support active */
} bs_temper_exec_mode_t;

/* Canonical hardware & architectural feature fence IDs (64-bit bitmask indices). */
typedef enum bs_temper_feature {
    BS_TEMPER_FEAT_RAYTRACING_API      = 0u,  /* Metal RT API (SW traversal on Apple7-8, HW on Apple9+) */
    BS_TEMPER_FEAT_RAYTRACING_HW       = 1u,  /* Dedicated HW ray-tracing intersection cores (Apple9+) */
    BS_TEMPER_FEAT_RT_FROM_RENDER      = 2u,  /* Ray tracing from render/fragment pipelines */
    BS_TEMPER_FEAT_MESH_SHADERS        = 3u,  /* Object + Mesh shader pipeline (Apple7+) */
    BS_TEMPER_FEAT_DYNAMIC_CACHING     = 4u,  /* Hardware Dynamic Caching (Apple9+) */
    BS_TEMPER_FEAT_TENSOR_NEURAL       = 5u,  /* Per-core Neural Accelerators / Metal 4 Tensor (Apple10+) */
    BS_TEMPER_FEAT_PLACEMENT_SPARSE    = 6u,  /* Placement sparse heaps & textures */
    BS_TEMPER_FEAT_SPARSE_RESOURCES    = 7u,  /* Sparse textures & buffers */
    BS_TEMPER_FEAT_TILE_SHADERS        = 8u,  /* TBDR tile shaders */
    BS_TEMPER_FEAT_IMAGEBLOCKS         = 9u,  /* On-chip TBDR imageblocks */
    BS_TEMPER_FEAT_VRS                 = 10u, /* Variable-rate rasterization rate maps */
    BS_TEMPER_FEAT_MULTIVIEW           = 11u, /* Vertex amplification / multiview */
    BS_TEMPER_FEAT_BC_COMPRESSION      = 12u, /* Hardware BC1-BC7 texture decompression */
    BS_TEMPER_FEAT_FLOAT32_FILTER      = 13u, /* Linear filtering of 32-bit float textures */
    BS_TEMPER_FEAT_FLOAT32_MSAA        = 14u, /* 32-bit float MSAA resolve */
    BS_TEMPER_FEAT_BARYCENTRICS        = 15u, /* Fragment barycentric coordinates */
    BS_TEMPER_FEAT_PULL_MODEL_INTERP   = 16u, /* Pull-model attribute interpolation */
    BS_TEMPER_FEAT_FUNC_PTRS           = 17u, /* Compute/render visible function tables */
    BS_TEMPER_FEAT_DYN_LIBS            = 18u, /* Metal dynamic libraries */
    BS_TEMPER_FEAT_ATOMIC_FLOAT        = 19u, /* Device atomic_float (Apple7+) */
    BS_TEMPER_FEAT_ATOMIC_U64_MINMAX   = 20u, /* Device 64-bit atomic min/max (Apple8+) */
    BS_TEMPER_FEAT_RGB_TEXBUF          = 21u, /* RGB texture-buffer reads (Apple11+ / macOS 27+) */
    BS_TEMPER_FEAT_METAL4_1            = 22u, /* Metal 4.1 runtime availability */
    BS_TEMPER_FEAT_ALPHA0_BORDER_ERRATA = 23u,/* Apple7+ AGX A8/A1BGR5/ABGR4 opaque-black border errata */
    BS_TEMPER_FEAT_COUNT               = 24u
} bs_temper_feature_t;

#define BS_TEMPER_FEAT_BIT(feat) (1ull << (uint32_t)(feat))

/* Per-performance-level CPU core cluster (e.g., Super / Performance / Efficiency). */
typedef struct bs_temper_perf_level {
    char     name[24];
    uint32_t physical_cpus;
    uint32_t logical_cpus;
} bs_temper_perf_level_t;

/* Immutable hardware profile & feature-fence snapshot resolved at Blacksmith init. */
typedef struct bs_temper_profile {
    uint32_t               size;
    uint32_t               abi_version;            /* BS_TEMPER_ABI_VERSION */
    char                   temper_id[32];          /* e.g. "apple_m5_pro", "apple_m3_max" */
    char                   chip_name[64];          /* e.g. "Apple M5 Pro" */
    char                   model_id[32];           /* e.g. "Mac17,9" */
    char                   gpu_arch[32];           /* e.g. "applegpu_g17s" */
    char                   os_version[32];         /* e.g. "27.2.1" */
    uint32_t               apple_gpu_family;       /* 7..11 (MTLGPUFamilyAppleN) */
    uint32_t               is_overridden;          /* 0 = live auto-detect, 1 = dev override */
    char                   override_spec[64];      /* preset id or .temper path when overridden */

    /* Host CPU & Unified Memory topology */
    uint64_t               phys_mem_bytes;
    uint32_t               cache_line_bytes;
    uint32_t               total_physical_cpus;
    uint32_t               total_logical_cpus;
    uint32_t               super_cores;            /* M5+ "Super" tier cores */
    uint32_t               perf_cores;             /* "Performance" tier cores */
    uint32_t               eff_cores;              /* "Efficiency" tier cores */
    uint32_t               perf_level_count;
    bs_temper_perf_level_t perf_levels[BS_TEMPER_MAX_PERF_LEVELS];

    /* Metal 4 GPU limits (real live hardware, downward-clamped on dev override) */
    uint64_t               max_buffer_bytes;
    uint64_t               recommended_working_set;
    uint32_t               max_tex_dim_2d;
    uint32_t               max_tex_dim_3d;
    uint32_t               max_tex_array_layers;
    uint32_t               max_color_atts;
    uint32_t               max_color_bpp_per_sample;
    uint32_t               max_tile_mem_bytes;
    uint32_t               max_tg_mem_bytes;
    uint32_t               max_threads_per_tg[3];
    uint32_t               max_arg_buf_binds;
    uint32_t               max_arg_tex_binds;
    uint32_t               max_arg_smp_binds;
    uint32_t               max_vtx_attrs;
    uint32_t               max_vtx_buf_layouts;
    uint32_t               max_viewports;
    uint32_t               max_visibility_query_bytes;
    uint32_t               max_argbuf_samplers;
    uint32_t               max_tensor_rank;
    uint32_t               arg_buf_tier;
    uint32_t               read_write_tex_tier;
    uint32_t               _pad0;

    /* Feature fence masks (indexed by BS_TEMPER_FEAT_BIT(bs_temper_feature_t)) */
    uint64_t               hw_features;            /* Active native HW features */
    uint64_t               sw_emul_features;       /* Active SW-emulated fallback features */
    uint64_t               fenced_off_features;    /* Features present on live HW but fenced by override */
} bs_temper_profile_t;

/* Built-in Apple Silicon catalog entry metadata (for UI/CLI/dev-override listing). */
typedef struct bs_temper_preset_info {
    char     temper_id[32];
    char     display_name[48];
    uint32_t apple_gpu_family;
    uint32_t min_ram_gb;
} bs_temper_preset_info_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_ABI_TEMPER_H */
