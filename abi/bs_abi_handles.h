/*
 * Blacksmith/abi/bs_abi_handles.h
 * Pure-C23 Opaque Generation-Tagged GPU Handle Types & Predicates (abi/, Rev 25).
 *
 * ZERO functions, ZERO state, ZERO Metal/OS/guest headers.
 * Includes ONLY C standard headers (<stdint.h>).
 */
#ifndef BS_ABI_HANDLES_H
#define BS_ABI_HANDLES_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Raw 64-bit GPU virtual address & Tier-2 argument-table resource identifier. */
typedef uint64_t bs_gpu_addr_t;
typedef uint64_t bs_gpu_res_id_t;

/* Core Lane 1 (core_sync) */
typedef struct bs_event_id     { uint64_t raw; } bs_event_id;

/* Core Lane 2 (core_resource / core_memory_contract) */
typedef struct bs_buf_id       { uint64_t raw; } bs_buf_id;
typedef struct bs_tex_id       { uint64_t raw; } bs_tex_id;
typedef struct bs_heap_id      { uint64_t raw; } bs_heap_id;
typedef struct bs_smp_id       { uint64_t raw; } bs_smp_id;
typedef struct bs_as_id        { uint64_t raw; } bs_as_id;
typedef struct bs_view_pool_id { uint64_t raw; } bs_view_pool_id;
typedef struct bs_rate_map_id  { uint64_t raw; } bs_rate_map_id;
typedef struct bs_io_file_id   { uint64_t raw; } bs_io_file_id;
typedef struct bs_tensor_id    { uint64_t raw; } bs_tensor_id;

/* Core Lane 3 (core_shader) */
typedef struct bs_lib_id       { uint64_t raw; } bs_lib_id;
typedef struct bs_pso_id       { uint64_t raw; } bs_pso_id;
typedef struct bs_cpso_id      { uint64_t raw; } bs_cpso_id;
typedef struct bs_ds_id        { uint64_t raw; } bs_ds_id;
typedef struct bs_bin_func_id  { uint64_t raw; } bs_bin_func_id;
typedef struct bs_vft_id       { uint64_t raw; } bs_vft_id;
typedef struct bs_tile_pso_id  { uint64_t raw; } bs_tile_pso_id;
typedef struct bs_ift_id       { uint64_t raw; } bs_ift_id;
typedef struct bs_ml_pso_id    { uint64_t raw; } bs_ml_pso_id;

/* Core Lane 5 (core_polish) */
typedef struct bs_fx_id        { uint64_t raw; } bs_fx_id;

/* Opaque handle validity predicates (raw == 0 is invalid). */
#define BS_ID_IS_VALID(h)           ((h).raw != 0ull)
#define BS_EVENT_ID_IS_VALID(h)     ((h).raw != 0ull)
#define BS_BUF_ID_IS_VALID(h)       ((h).raw != 0ull)
#define BS_TEX_ID_IS_VALID(h)       ((h).raw != 0ull)
#define BS_HEAP_ID_IS_VALID(h)      ((h).raw != 0ull)
#define BS_SMP_ID_IS_VALID(h)       ((h).raw != 0ull)
#define BS_AS_ID_IS_VALID(h)        ((h).raw != 0ull)
#define BS_VIEW_POOL_ID_IS_VALID(h) ((h).raw != 0ull)
#define BS_RATE_MAP_ID_IS_VALID(h)  ((h).raw != 0ull)
#define BS_IO_FILE_ID_IS_VALID(h)   ((h).raw != 0ull)
#define BS_TENSOR_ID_IS_VALID(h)    ((h).raw != 0ull)
#define BS_LIB_ID_IS_VALID(h)       ((h).raw != 0ull)
#define BS_PSO_ID_IS_VALID(h)       ((h).raw != 0ull)
#define BS_CPSO_ID_IS_VALID(h)      ((h).raw != 0ull)
#define BS_DS_ID_IS_VALID(h)        ((h).raw != 0ull)
#define BS_BIN_FUNC_ID_IS_VALID(h)  ((h).raw != 0ull)
#define BS_VFT_ID_IS_VALID(h)       ((h).raw != 0ull)
#define BS_TILE_PSO_ID_IS_VALID(h)  ((h).raw != 0ull)
#define BS_IFT_ID_IS_VALID(h)       ((h).raw != 0ull)
#define BS_ML_PSO_ID_IS_VALID(h)    ((h).raw != 0ull)
#define BS_FX_ID_IS_VALID(h)        ((h).raw != 0ull)

/* Immutable zero-lookup TBDR lane/hazard metadata stamped in bs_pso_id.raw[63:56]
 * (slot in [31:0], 24-bit generation in [55:32], 8-bit TBDR metadata in [63:56]). */
#define BS_PSO_TBDR_SHIFT          56u
#define BS_PSO_TBDR_MASK           (0xFFull << BS_PSO_TBDR_SHIFT)
#define BS_PSO_TBDR_LANE_MASK      0x03u
#define BS_PSO_TBDR_LANE_OPAQUE    0u
#define BS_PSO_TBDR_LANE_DISCARD   1u
#define BS_PSO_TBDR_LANE_BLENDED   2u
#define BS_PSO_TBDR_LANE_SPECIAL   3u
#define BS_PSO_TBDR_FLAG_DISCARD   (1u << 2)
#define BS_PSO_TBDR_FLAG_BLENDED   (1u << 3)
#define BS_PSO_TBDR_FLAG_DEPTH_WR  (1u << 4)
#define BS_PSO_TBDR_FLAG_FLEX_MAP  (1u << 5)
#define BS_PSO_TBDR_FLAG_MESH      (1u << 6)
#define BS_PSO_TBDR_FLAG_RAST_OFF  (1u << 7)
#define BS_PSO_ID_TBDR_META(h)     ((uint8_t)(((h).raw >> BS_PSO_TBDR_SHIFT) & 0xFFu))
#define BS_PSO_ID_TBDR_LANE(h)     ((uint8_t)(BS_PSO_ID_TBDR_META(h) & BS_PSO_TBDR_LANE_MASK))

#ifdef __cplusplus
}
#endif

#endif /* BS_ABI_HANDLES_H */
