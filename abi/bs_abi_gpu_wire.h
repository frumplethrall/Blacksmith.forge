/*
 * Blacksmith/abi/bs_abi_gpu_wire.h
 * Pure-C23 Shared GPU Wire PODs & Constants (abi/, Rev 25).
 *
 * Single source of truth for viewport/sample/amplification, ray-tracing
 * acceleration structure, MetalFX, ML tensor/dispatch, and async storage IO
 * wire payloads shared across Core, Forge, Patrons, Shopkeep, and Wine PE/ICD.
 *
 * ZERO functions, ZERO state, ZERO Metal/OS/guest headers.
 * Includes ONLY C standard headers (<stdint.h>).
 */
#ifndef BS_ABI_GPU_WIRE_H
#define BS_ABI_GPU_WIRE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Index buffer element types & viewport ceiling */
#define BS_CORE_INDEX_U16               0u
#define BS_CORE_INDEX_U32               1u
#define BS_CORE_MAX_VIEWPORTS           16u

/* Programmable MSAA sample position & multiview vertex-amplification mapping */
typedef struct bs_core_sample_pos {
    float x;
    float y;
} bs_core_sample_pos_t;

typedef struct bs_core_vtx_amp_view_mapping {
    uint32_t viewport_offset;
    uint32_t rt_array_offset;
} bs_core_vtx_amp_view_mapping_t;

/* ============================================================================
 * Hardware Ray Tracing (Acceleration Structures & Intersection Tables)
 * ============================================================================ */
#define BS_CORE_RT_MAX_ACCEL_STRUCTS    131072u
#define BS_CORE_RT_MAX_ISECT_TABLES     256u
#define BS_CORE_RT_MAX_GEOMS            32u
#define BS_CORE_RT_MAX_EXT_GEOMS        65536u

#define BS_CORE_RT_USAGE_REFIT          (1u << 0)
#define BS_CORE_RT_USAGE_FAST_BUILD     (1u << 1)
#define BS_CORE_RT_USAGE_FAST_TRACE     (1u << 2)

/* Metal 4 MTLIndirectAccelerationStructureInstanceDescriptor stride */
#define BS_CORE_RT_MTL_INSTANCE_STRIDE  72u

#define BS_CORE_RT_INST_OPT_DISABLE_CULL (1u << 0)
#define BS_CORE_RT_INST_OPT_FLIP_FACING  (1u << 1)
#define BS_CORE_RT_INST_OPT_OPAQUE       (1u << 2)
#define BS_CORE_RT_INST_OPT_NON_OPAQUE   (1u << 3)

typedef struct bs_core_rt_as_sizes {
    uint64_t as_bytes;
    uint64_t build_scratch_bytes;
    uint64_t refit_scratch_bytes;
} bs_core_rt_as_sizes_t;

#define BS_CORE_RT_GEOM_TRIANGLES       0u
#define BS_CORE_RT_GEOM_AABBS           1u

#define BS_CORE_RT_GEOM_FLAG_OPAQUE        (1u << 0)
#define BS_CORE_RT_GEOM_FLAG_NO_DUP_ANYHIT (1u << 1)

/* BLAS triangle vertex position formats (0 = Float3 default for zero-init compatibility) */
#define BS_CORE_RT_VTX_FMT_FLOAT3       0u
#define BS_CORE_RT_VTX_FMT_FLOAT2       1u
#define BS_CORE_RT_VTX_FMT_HALF3        2u
#define BS_CORE_RT_VTX_FMT_HALF2        3u
#define BS_CORE_RT_VTX_FMT_SHORT2_NORM  4u
#define BS_CORE_RT_VTX_FMT_SHORT4_NORM  5u
#define BS_CORE_RT_VTX_FMT_USHORT2_NORM 6u
#define BS_CORE_RT_VTX_FMT_USHORT4_NORM 7u
#define BS_CORE_RT_VTX_FMT_COUNT        8u

typedef struct bs_core_rt_tri_geom {
    uint32_t vb_slot;
    uint32_t vb_gen;
    uint32_t vb_offset;
    uint32_t vb_stride;      /* 0 = tightly packed format size or 24B AABB */
    uint32_t ib_slot;        /* 0 = non-indexed */
    uint32_t ib_gen;
    uint32_t ib_offset;
    uint32_t index_type;     /* BS_CORE_INDEX_U16 / U32 */
    uint32_t triangle_count; /* triangle count or AABB count */
    uint32_t opaque;         /* 1 = opaque geometry */
    uint32_t geom_type;      /* BS_CORE_RT_GEOM_TRIANGLES (0) or BS_CORE_RT_GEOM_AABBS (1) */
    uint32_t vertex_format;  /* BS_CORE_RT_VTX_FMT_* (0 = Float3 default) */
    uint32_t xform_slot;     /* 0 = identity (no transformationMatrixBuffer) */
    uint32_t xform_gen;
    uint32_t xform_offset;   /* byte offset to 3x4 row-major float matrix */
    uint32_t max_vertex;     /* vertex count (maxVertex+1 or 3*tri_count) for unaligned VB copy */
} bs_core_rt_tri_geom_t;

typedef struct bs_core_rt_build_desc {
    uint32_t              is_tlas;     /* 0 = primitive BLAS, 1 = instance TLAS */
    uint32_t              usage_flags; /* BS_CORE_RT_USAGE_* */
    uint32_t              geom_count;  /* 1..BS_CORE_RT_MAX_GEOMS inline, or up to BS_CORE_RT_MAX_EXT_GEOMS via geoms_ptr */
    uint32_t              inst_buf_slot;
    uint32_t              inst_buf_gen;
    uint32_t              inst_buf_offset;
    uint32_t              inst_count;
    uint32_t              reserved;
    bs_core_rt_tri_geom_t geoms[BS_CORE_RT_MAX_GEOMS];
    /* Optional external array for geom_count > BS_CORE_RT_MAX_GEOMS; NULL uses inline geoms[].
     * Union with uint64_t keeps 32-bit i386 and 64-bit arm64 wire sizeof identical (2088B). */
    union {
        const bs_core_rt_tri_geom_t *geoms_ptr;
        uint64_t                     geoms_ptr_u64;
    };
} bs_core_rt_build_desc_t;

_Static_assert(sizeof(bs_core_rt_build_desc_t) == 2088u, "bs_core_rt_build_desc_t wire ABI size");

typedef struct bs_core_rt_instance {
    float    transform_4x3[12]; /* 4 columns x 3 rows */
    uint32_t options;
    uint32_t mask;
    uint32_t isect_table_offset;
    uint32_t user_id;
    uint32_t blas_slot;
    uint32_t blas_gen;
} bs_core_rt_instance_t;

typedef struct bs_core_rt_isect_table_desc {
    uint32_t slot;
    uint32_t gen;
    uint32_t pso_slot;
    uint32_t pso_gen;
    uint32_t is_compute;
    uint32_t stage_mask;
    uint32_t func_count;
    uint32_t reserved;
    uint32_t bin_slots[16];
    uint32_t bin_gens[16];
    char     func_names[16][48];
} bs_core_rt_isect_table_desc_t;

/* ============================================================================
 * MetalFX Upscaling, RT Denoising & Frame Interpolation
 * ============================================================================ */
#define BS_CORE_FX_SPATIAL            0u
#define BS_CORE_FX_TEMPORAL           1u
#define BS_CORE_FX_TEMPORAL_DENOISED  2u
#define BS_CORE_FX_FRAME_INTERP       3u

typedef struct bs_core_fx_desc {
    uint32_t slot;
    uint32_t gen;
    uint32_t kind; /* BS_CORE_FX_* */
    uint32_t input_w;
    uint32_t input_h;
    uint32_t output_w;
    uint32_t output_h;
    uint32_t color_format;
    uint32_t output_format;
    uint32_t depth_format;
    uint32_t motion_format;
    uint32_t diffuse_albedo_format;
    uint32_t specular_albedo_format;
    uint32_t normal_format;
    uint32_t roughness_format;
    uint32_t color_processing_mode; /* 0=Perceptual, 1=Linear, 2=HDR */
    uint32_t auto_exposure;
    uint32_t sync_init;
} bs_core_fx_desc_t;

typedef struct bs_core_fx_encode {
    uint32_t fx_slot;
    uint32_t fx_gen;
    uint32_t color_slot;
    uint32_t color_gen;
    uint32_t output_slot;
    uint32_t output_gen;
    uint32_t prev_color_slot;
    uint32_t prev_color_gen;
    uint32_t depth_slot;
    uint32_t depth_gen;
    uint32_t motion_slot;
    uint32_t motion_gen;
    uint32_t diffuse_albedo_slot;
    uint32_t diffuse_albedo_gen;
    uint32_t specular_albedo_slot;
    uint32_t specular_albedo_gen;
    uint32_t normal_slot;
    uint32_t normal_gen;
    uint32_t roughness_slot;
    uint32_t roughness_gen;
    float    jitter_x;
    float    jitter_y;
    float    motion_scale_x;
    float    motion_scale_y;
    float    pre_exposure;
    float    delta_time;
    float    near_plane;
    float    far_plane;
    float    fov_rad;
    float    aspect_ratio;
    uint32_t reset_history;
    uint32_t depth_reversed;
    uint32_t input_content_w; /* Optional dynamic-res subrect width (0 = full color texture width) */
    uint32_t input_content_h; /* Optional dynamic-res subrect height (0 = full color texture height) */
} bs_core_fx_encode_t;

/* ============================================================================
 * Neural Accelerators (MTLTensor & ML Pipeline / Dispatch)
 * ============================================================================ */
#define BS_CORE_TENSOR_DTYPE_FLOAT32   1u
#define BS_CORE_TENSOR_DTYPE_FLOAT16   2u
#define BS_CORE_TENSOR_DTYPE_BFLOAT16  3u
#define BS_CORE_TENSOR_DTYPE_INT8      4u
#define BS_CORE_TENSOR_DTYPE_UINT8     5u
#define BS_CORE_TENSOR_DTYPE_INT16     6u
#define BS_CORE_TENSOR_DTYPE_UINT16    7u
#define BS_CORE_TENSOR_DTYPE_INT32     8u
#define BS_CORE_TENSOR_DTYPE_UINT32    9u
#define BS_CORE_TENSOR_DTYPE_INT4      10u
#define BS_CORE_TENSOR_DTYPE_UINT4     11u
#define BS_CORE_TENSOR_DTYPE_FP8_E5M2  12u
#define BS_CORE_TENSOR_DTYPE_FP8_E4M3  13u
#define BS_CORE_TENSOR_DTYPE_FP4_E2M1  14u

#define BS_CORE_TENSOR_USAGE_COMPUTE   (1u << 0)
#define BS_CORE_TENSOR_USAGE_RENDER    (1u << 1)
#define BS_CORE_TENSOR_USAGE_ML        (1u << 2)

#define BS_CORE_TENSOR_MAX_RANK        16u

typedef struct bs_core_tensor_desc {
    uint32_t slot;
    uint32_t gen;
    uint32_t data_type;    /* BS_CORE_TENSOR_DTYPE_* */
    uint32_t usage_flags;  /* BS_CORE_TENSOR_USAGE_* (0 = COMPUTE | RENDER) */
    uint32_t storage_mode; /* BS_CORE_HEAP_STORAGE_SHARED / PRIVATE */
    uint32_t rank;         /* 1..16 (index 0 = innermost dim) */
    uint32_t buf_slot;     /* 0 = standalone device tensor; >0 = buffer-backed */
    uint32_t buf_gen;
    uint64_t buf_offset;   /* Byte offset when buf_slot > 0 */
    int64_t  dims[16];     /* Per-dimension extents (>0) */
    int64_t  strides[16];  /* Optional element strides when buf_slot > 0 (strides[0]==0 -> default) */
} bs_core_tensor_desc_t;

typedef struct bs_core_ml_pso_desc {
    uint32_t slot;
    uint32_t gen;
    uint32_t lib_slot;
    uint32_t lib_gen;
    char     entry[48];
    uint32_t input_count;       /* 0..8 */
    uint32_t reserved;
    uint32_t input_buf_idx[8];
    uint32_t input_ranks[8];
    int64_t  input_dims[8][8];
} bs_core_ml_pso_desc_t;

typedef struct bs_core_ml_dispatch {
    uint32_t ml_pso_slot;
    uint32_t ml_pso_gen;
    uint32_t intermediates_heap_slot;
    uint32_t intermediates_heap_gen;
    uint32_t binding_count;     /* 0..16 */
    uint32_t reserved;
    uint32_t buf_indices[16];
    uint32_t tensor_slots[16];
    uint32_t tensor_gens[16];
} bs_core_ml_dispatch_t;

/* ============================================================================
 * Direct Async Storage I/O
 * ============================================================================ */
typedef struct bs_core_io_load_buf {
    uint32_t file_slot;
    uint32_t file_gen;
    uint32_t dst_buf_slot;
    uint32_t dst_buf_gen;
    uint64_t file_offset;
    uint64_t byte_size;
    uint64_t dst_offset;
} bs_core_io_load_buf_t;

typedef struct bs_core_io_load_tex {
    uint32_t file_slot;
    uint32_t file_gen;
    uint32_t dst_tex_slot;
    uint32_t dst_tex_gen;
    uint64_t file_offset;
    uint64_t bytes_per_row;
    uint64_t bytes_per_image;
    uint32_t mip_level;
    uint32_t slice;
    uint32_t ox, oy, oz;
    uint32_t w, h, d;
} bs_core_io_load_tex_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_ABI_GPU_WIRE_H */
