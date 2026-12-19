/*
 * Blacksmith/forge/contract/bs_forge_pso_contract.h
 * Forge Doorway: forge_pso -> core_shader direct A -> B (Rev 25 Kind 7).
 *
 * Pure-C23 const function-pointer table resolving straight into Core Lane 3 (core_shader)
 * for render/mesh/compute/linked/stitched/tile/multiview/ML PSO assembly, depth-stencil
 * states, binary functions, and ray-tracing function tables — ZERO Spine hop, ZERO wrappers.
 *
 * ZERO Metal, Objective-C, Swift, C++, SPIR-V, or Core internal headers.
 */
#ifndef BS_FORGE_PSO_CONTRACT_H
#define BS_FORGE_PSO_CONTRACT_H

#include "bs_core_abi.h"
#include "bs_abi_handles.h"
#include "bs_abi_pass_sig.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_FORGE_PSO_CONTRACT_ABI_V1 1u
#define BS_FORGE_SERVICE_PSO_V1      "forge.pso.v1"

struct bs_core_shader;

typedef struct bs_forge_pso_contract_v1 {
    uint32_t size;
    uint32_t abi_version;

    /* Direct A -> B into core_shader (resolved once at create time, zero wrappers) */
    bs_pso_id      (*submit_pso)(struct bs_core_shader *sh, const bs_core_pso_desc_t *desc,
                                 bs_lib_id vlib, bs_lib_id flib,
                                 const bs_core_spec_const_t *vs_specs, uint32_t vs_cnt,
                                 const bs_core_spec_const_t *fs_specs, uint32_t fs_cnt);
    bs_pso_id      (*submit_mesh_pso)(struct bs_core_shader *sh, const bs_core_mesh_pso_desc_t *desc,
                                      bs_lib_id olib, bs_lib_id mlib, bs_lib_id flib,
                                      const bs_core_spec_const_t *obj_specs, uint32_t obj_cnt,
                                      const bs_core_spec_const_t *mesh_specs, uint32_t mesh_cnt,
                                      const bs_core_spec_const_t *fs_specs, uint32_t fs_cnt);
    bs_cpso_id     (*submit_cpso)(struct bs_core_shader *sh, const bs_core_compute_pso_desc_t *desc,
                                  bs_lib_id clib,
                                  const bs_core_spec_const_t *cs_specs, uint32_t cs_cnt);
    void           (*destroy_pso)(struct bs_core_shader *sh, bs_pso_id pid, uint64_t retire_serial);
    void           (*destroy_cpso)(struct bs_core_shader *sh, bs_cpso_id cid, uint64_t retire_serial);
    int            (*is_pso_ready)(const struct bs_core_shader *sh, bs_pso_id pid);
    int            (*is_cpso_ready)(const struct bs_core_shader *sh, bs_cpso_id cid);
    void           (*fail_pso)(struct bs_core_shader *sh, bs_pso_id pid);
    void           (*fail_cpso)(struct bs_core_shader *sh, bs_cpso_id cid);
    uint32_t       (*drain_compiled)(struct bs_core_shader *sh);
    void           (*flush_compiles)(struct bs_core_shader *sh);
    uint32_t       (*cpso_max_threads)(const struct bs_core_shader *sh, bs_cpso_id cid);

    bs_ds_id       (*create_ds)(struct bs_core_shader *sh, const bs_core_ds_stencil_desc_t *desc);
    void           (*destroy_ds)(struct bs_core_shader *sh, bs_ds_id dsid, uint64_t retire_serial);
    bs_bin_func_id (*compile_bin_func)(struct bs_core_shader *sh, bs_lib_id lib,
                                       const bs_core_binary_func_desc_t *desc,
                                       const bs_core_spec_const_t *specs, uint32_t spec_cnt);
    void           (*destroy_bin_func)(struct bs_core_shader *sh, bs_bin_func_id bfid,
                                       uint64_t retire_serial);
    int            (*is_bin_func_ready)(const struct bs_core_shader *sh, bs_bin_func_id bfid);
    bs_pso_id      (*create_linked_pso)(struct bs_core_shader *sh, const bs_core_linked_pso_desc_t *desc,
                                        bs_lib_id vlib, bs_lib_id flib,
                                        const bs_lib_id *vs_static_libs, uint32_t vs_static_cnt,
                                        const bs_lib_id *fs_static_libs, uint32_t fs_static_cnt,
                                        const bs_bin_func_id *vs_bins, uint32_t vs_bin_cnt,
                                        const bs_bin_func_id *fs_bins, uint32_t fs_bin_cnt);
    bs_cpso_id     (*create_linked_cpso)(struct bs_core_shader *sh,
                                         const bs_core_linked_compute_pso_desc_t *desc,
                                         bs_lib_id clib,
                                         const bs_lib_id *static_libs, uint32_t static_cnt,
                                         const bs_bin_func_id *bins, uint32_t bin_cnt);
    bs_pso_id      (*create_stitched_pso)(struct bs_core_shader *sh, const bs_core_pso_desc_t *base_pso,
                                          const bs_core_stitched_func_desc_t *fs_stitch,
                                          bs_lib_id vlib, bs_lib_id flib, bs_lib_id slib);
    bs_tile_pso_id (*create_tile_pso)(struct bs_core_shader *sh, const bs_core_tile_pso_desc_t *desc,
                                      bs_lib_id lib);
    void           (*destroy_tile_pso)(struct bs_core_shader *sh, bs_tile_pso_id tid,
                                       uint64_t retire_serial);
    int            (*is_tile_pso_ready)(const struct bs_core_shader *sh, bs_tile_pso_id tid);
    bs_pso_id      (*create_multiview_pso)(struct bs_core_shader *sh, const bs_core_pso_desc_t *desc,
                                           bs_lib_id vlib, bs_lib_id flib, uint32_t max_amp);
    bs_vft_id      (*create_vft)(struct bs_core_shader *sh, const bs_core_vis_func_table_desc_t *desc,
                                 bs_pso_id rpso, bs_cpso_id cpso,
                                 const bs_bin_func_id *bins, uint32_t bin_cnt);
    void           (*destroy_vft)(struct bs_core_shader *sh, bs_vft_id vid, uint64_t retire_serial);
    bs_ift_id      (*create_ift)(struct bs_core_shader *sh, const bs_core_rt_isect_table_desc_t *desc,
                                 bs_pso_id rpso, bs_cpso_id cpso,
                                 const bs_bin_func_id *bins, uint32_t bin_cnt);
    void           (*destroy_ift)(struct bs_core_shader *sh, bs_ift_id iid, uint64_t retire_serial);
    bs_ml_pso_id   (*install_ml_pso)(struct bs_core_shader *sh, const bs_core_ml_pso_desc_t *desc,
                                     bs_lib_id lib, uint64_t *out_intermediates_bytes);
    void           (*destroy_ml_pso)(struct bs_core_shader *sh, bs_ml_pso_id mid,
                                     uint64_t retire_serial);
    uint64_t       (*ml_pso_intermediates_bytes)(const struct bs_core_shader *sh, bs_ml_pso_id mid);
} bs_forge_pso_contract_v1_t;

/* Boot-published Core Shader PSO lane + direct A -> B doorway ("forge.pso.v1"). */
typedef struct bs_forge_pso_service_v1 {
    uint32_t                          size;
    uint32_t                          abi_version; /* BS_FORGE_PSO_CONTRACT_ABI_V1 */
    struct bs_core_shader            *shader;
    const bs_forge_pso_contract_v1_t *vt;
} bs_forge_pso_service_v1_t;

/* Populates `out` at boot/create time with direct core_shader pointers (zero wrappers). Returns 0 on OK. */
int bs_forge_pso_resolve_v1(bs_forge_pso_contract_v1_t *out);

#ifdef __cplusplus
}
#endif

#endif /* BS_FORGE_PSO_CONTRACT_H */
