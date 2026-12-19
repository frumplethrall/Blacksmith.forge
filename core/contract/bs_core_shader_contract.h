/*
 * Blacksmith/core/contract/bs_core_shader_contract.h
 * Pure-C23 Core Shader Lane Contract (core_shader, Core Lane 3).
 *
 * Sealed Metal 4 library, PSO, binary-function, archive, and pass-signature
 * contract handed to Smelter and forge_pso.
 *
 * ZERO Metal, Objective-C, Swift, C++, Forge, Nibbler, or guest-API headers.
 */
#ifndef BS_CORE_SHADER_CONTRACT_H
#define BS_CORE_SHADER_CONTRACT_H

#include "bs_core_abi.h"
#include "bs_abi_handles.h"
#include "bs_abi_pass_sig.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_CORE_SHADER_CONTRACT_ABI_V1 1u

typedef struct bs_core_shader bs_core_shader_t;

typedef struct bs_core_shader_contract_v1 {
    uint32_t size;
    uint32_t abi_version;

    int        (*set_shader_log_cb)(bs_core_shader_t *sh, bs_core_shader_log_fn_t cb,
                                    void *user_ctx, uint32_t min_level);
    void       (*get_build_stats)(const bs_core_shader_t *sh, bs_core_shader_build_stats_t *out);

    bs_lib_id  (*submit_lib)(bs_core_shader_t *sh, uint32_t is_air_flags, uint32_t msl_ver,
                             const void *code_bytes, uint32_t code_len);
    bs_pso_id  (*submit_pso)(bs_core_shader_t *sh, const bs_core_pso_desc_t *desc,
                             bs_lib_id vlib, bs_lib_id flib,
                             const bs_core_spec_const_t *vs_specs, uint32_t vs_cnt,
                             const bs_core_spec_const_t *fs_specs, uint32_t fs_cnt);
    bs_pso_id  (*submit_mesh_pso)(bs_core_shader_t *sh, const bs_core_mesh_pso_desc_t *desc,
                                  bs_lib_id olib, bs_lib_id mlib, bs_lib_id flib,
                                  const bs_core_spec_const_t *obj_specs, uint32_t obj_cnt,
                                  const bs_core_spec_const_t *mesh_specs, uint32_t mesh_cnt,
                                  const bs_core_spec_const_t *fs_specs, uint32_t fs_cnt);
    bs_cpso_id (*submit_cpso)(bs_core_shader_t *sh, const bs_core_compute_pso_desc_t *desc,
                              bs_lib_id clib,
                              const bs_core_spec_const_t *cs_specs, uint32_t cs_cnt);
    void       (*destroy_lib)(bs_core_shader_t *sh, bs_lib_id lid, uint64_t retire_serial);
    void       (*destroy_pso)(bs_core_shader_t *sh, bs_pso_id pid, uint64_t retire_serial);
    void       (*destroy_cpso)(bs_core_shader_t *sh, bs_cpso_id cid, uint64_t retire_serial);
    int        (*is_lib_ready)(const bs_core_shader_t *sh, bs_lib_id lid);
    int        (*is_pso_ready)(const bs_core_shader_t *sh, bs_pso_id pid);
    int        (*is_cpso_ready)(const bs_core_shader_t *sh, bs_cpso_id cid);
    void       (*fail_pso)(bs_core_shader_t *sh, bs_pso_id pid);
    void       (*fail_cpso)(bs_core_shader_t *sh, bs_cpso_id cid);
    uint32_t   (*drain_compiled)(bs_core_shader_t *sh);
    void       (*flush_compiles)(bs_core_shader_t *sh);
    uint32_t   (*cpso_max_threads)(const bs_core_shader_t *sh, bs_cpso_id cid);
    void       (*note_present)(bs_core_shader_t *sh);
    void       (*request_stop)(bs_core_shader_t *sh);

    bs_ds_id       (*create_ds)(bs_core_shader_t *sh, const bs_core_ds_stencil_desc_t *desc);
    void           (*destroy_ds)(bs_core_shader_t *sh, bs_ds_id dsid, uint64_t retire_serial);
    bs_bin_func_id (*compile_bin_func)(bs_core_shader_t *sh, bs_lib_id lib,
                                       const bs_core_binary_func_desc_t *desc,
                                       const bs_core_spec_const_t *specs, uint32_t spec_cnt);
    void           (*destroy_bin_func)(bs_core_shader_t *sh, bs_bin_func_id bfid,
                                       uint64_t retire_serial);
    int            (*is_bin_func_ready)(const bs_core_shader_t *sh, bs_bin_func_id bfid);
    bs_pso_id      (*create_linked_pso)(bs_core_shader_t *sh, const bs_core_linked_pso_desc_t *desc,
                                        bs_lib_id vlib, bs_lib_id flib,
                                        const bs_lib_id *vs_static_libs, uint32_t vs_static_cnt,
                                        const bs_lib_id *fs_static_libs, uint32_t fs_static_cnt,
                                        const bs_bin_func_id *vs_bins, uint32_t vs_bin_cnt,
                                        const bs_bin_func_id *fs_bins, uint32_t fs_bin_cnt);
    bs_cpso_id     (*create_linked_cpso)(bs_core_shader_t *sh,
                                         const bs_core_linked_compute_pso_desc_t *desc,
                                         bs_lib_id clib,
                                         const bs_lib_id *static_libs, uint32_t static_cnt,
                                         const bs_bin_func_id *bins, uint32_t bin_cnt);
    bs_pso_id      (*create_stitched_pso)(bs_core_shader_t *sh, const bs_core_pso_desc_t *base_pso,
                                          const bs_core_stitched_func_desc_t *fs_stitch,
                                          bs_lib_id vlib, bs_lib_id flib, bs_lib_id slib);
    bs_tile_pso_id (*create_tile_pso)(bs_core_shader_t *sh, const bs_core_tile_pso_desc_t *desc,
                                      bs_lib_id lib);
    void           (*destroy_tile_pso)(bs_core_shader_t *sh, bs_tile_pso_id tid,
                                       uint64_t retire_serial);
    int            (*is_tile_pso_ready)(const bs_core_shader_t *sh, bs_tile_pso_id tid);
    bs_pso_id      (*create_multiview_pso)(bs_core_shader_t *sh, const bs_core_pso_desc_t *desc,
                                           bs_lib_id vlib, bs_lib_id flib, uint32_t max_amp);
    bs_vft_id      (*create_vft)(bs_core_shader_t *sh, const bs_core_vis_func_table_desc_t *desc,
                                 bs_pso_id rpso, bs_cpso_id cpso,
                                 const bs_bin_func_id *bins, uint32_t bin_cnt);
    void           (*destroy_vft)(bs_core_shader_t *sh, bs_vft_id vid, uint64_t retire_serial);
    bs_ift_id      (*create_ift)(bs_core_shader_t *sh, const bs_core_rt_isect_table_desc_t *desc,
                                 bs_pso_id rpso, bs_cpso_id cpso,
                                 const bs_bin_func_id *bins, uint32_t bin_cnt);
    void           (*destroy_ift)(bs_core_shader_t *sh, bs_ift_id iid, uint64_t retire_serial);
    bs_ml_pso_id   (*install_ml_pso)(bs_core_shader_t *sh, const bs_core_ml_pso_desc_t *desc,
                                     bs_lib_id lib, uint64_t *out_intermediates_bytes);
    void           (*destroy_ml_pso)(bs_core_shader_t *sh, bs_ml_pso_id mid,
                                     uint64_t retire_serial);
    uint64_t       (*ml_pso_intermediates_bytes)(const bs_core_shader_t *sh, bs_ml_pso_id mid);
} bs_core_shader_contract_v1_t;

const bs_core_shader_contract_v1_t *bs_core_shader_get_contract_v1(void);

#ifdef __cplusplus
}
#endif

#endif /* BS_CORE_SHADER_CONTRACT_H */
