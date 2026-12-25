/*
 * Blacksmith/core/src/bs_core_shader_internal.h
 * Intra-lane private declarations for Core Lane 3 (core_shader).
 *
 * Strict one-way intra-lane DAG:
 *   bs_core_shader.m -> {bs_core_shader_pool.m, bs_core_shader_ext.m}
 *                 -> bs_core_shader_flush.m
 *                 -> {bs_core_shader_slots.m, bs_core_shader_jobs.m, bs_core_shader_build.m, bs_core_shader_ring.m}
 *                 -> bs_core_shader_reflect.m -> core_resource + core_sync
 */
#ifndef BS_CORE_SHADER_INTERNAL_H
#define BS_CORE_SHADER_INTERNAL_H

#include "bs_core_shader_lane.h"
#include "bs_core_resource_lane.h"
#include "bs_core_sync_lane.h"
#include "bs_core_sync_pool.h"
#include "bs_bellows_futex.h"
#include "bs_bellows_lock.h"

typedef struct core_shader_build   core_shader_build_t;
typedef struct core_shader_flush   core_shader_flusher_t;
typedef struct core_shader_jobs    core_shader_jobs_t;
typedef struct core_shader_slots   core_shader_slots_t;
typedef struct core_shader_ext     core_shader_ext_t;
typedef struct core_shader_pool    core_shader_pool_t;

struct bs_core_shader {
    id<MTLDevice>        device;
    bs_core_res_t       *res;
    bs_nibbler_t        *nibbler;
    uint32_t             pso_cache_epoch;
    volatile int         stop_requested;
    bs_lock_t            hw_scope_lock;
    bs_core_hw_scope_t   hw_scope;
    core_shader_build_t *build;
    core_shader_jobs_t  *jobs;
    core_shader_slots_t *slots;
    core_shader_ext_t   *ext;
    core_shader_pool_t  *pool;
};

/* Handle encoding helpers (slot in low 32 bits, gen in high 32 bits;
 * bs_pso_id packs 24-bit gen in [55:32] and immutable 8-bit TBDR meta in [63:56]). */
#define CORE_SH_PACK_ID(slot, gen)           (((uint64_t)(gen) << 32) | (uint64_t)(slot))
#define CORE_SH_PACK_PSO_ID(slot, gen, meta) \
    ((((uint64_t)(meta) & 0xFFull) << BS_PSO_TBDR_SHIFT) | \
     (((uint64_t)(gen)  & 0x00FFFFFFull) << 32) | (uint64_t)(slot))
#define CORE_SH_ID_SLOT(raw)                 ((uint32_t)((raw) & 0xFFFFFFFFull))
#define CORE_SH_ID_GEN(raw)                  ((uint32_t)((raw) >> 32))
#define CORE_SH_ID_PSO_GEN(raw)              ((uint32_t)(((raw) >> 32) & 0x00FFFFFFull))

/* Library slot lifecycle states */
enum core_sh_lib_state {
    CORE_SH_LIB_FREE      = 0u,
    CORE_SH_LIB_RESERVED  = 1u,
    CORE_SH_LIB_SUBMITTED = 2u,
    CORE_SH_LIB_COMPILED  = 3u,
    CORE_SH_LIB_FAILED    = 4u,
    CORE_SH_LIB_DEAD      = 5u,
};

/* bs_core_shader_reflect.m leaf thread-safe hw_scope snapshot helper */
void                 core_shader_copy_hw_scope(const bs_core_shader_t *sh,
                                               bs_core_hw_scope_t *out);

/* bs_core_shader_build.m lifecycle & contract hooks (called by bs_core_shader.m) */
core_shader_build_t *core_shader_build_create(id<MTLDevice> device,
                                              bs_nibbler_t *nibbler,
                                              const core_shader_cfg_t *cfg);
void                 core_shader_build_destroy(core_shader_build_t *b);
int                  core_shader_build_vt_set_log_cb(bs_core_shader_t *sh,
                                                     bs_core_shader_log_fn_t cb,
                                                     void *user_ctx,
                                                     uint32_t min_level);
void                 core_shader_build_fill_stats(const core_shader_build_t *b,
                                                  bs_core_shader_build_stats_t *out);

/* bs_core_shader_jobs.m lifecycle & stats hooks (called by bs_core_shader.m) */
core_shader_jobs_t  *core_shader_jobs_create(int no_specialize, int pso_timing);
void                 core_shader_jobs_destroy(core_shader_jobs_t *jobs);
void                 core_shader_jobs_fill_stats(const core_shader_jobs_t *jobs,
                                                 bs_core_shader_build_stats_t *out);

/* bs_core_shader_slots.m lifecycle & intra-lane helpers (called by bs_core_shader.m & pool) */
core_shader_slots_t *core_shader_slots_create(bs_core_res_t *res);
void                 core_shader_slots_destroy(core_shader_slots_t *st);
void                 core_shader_slots_clear_compile_libs(core_shader_slots_t *st);

bs_lib_id  core_shader_slots_alloc_lib(core_shader_slots_t *st, uint8_t init_state);
int        core_shader_slots_mark_lib_submitted(core_shader_slots_t *st, bs_lib_id lid);
void       core_shader_slots_publish_compile_lib(core_shader_slots_t *st, bs_lib_id lid,
                                                 id<MTLLibrary> lib, uint8_t uses_ts);
int        core_shader_slots_install_lib(core_shader_slots_t *st, bs_lib_id lid, id<MTLLibrary> lib);
id<MTLLibrary> NS_RETURNS_RETAINED core_shader_slots_snapshot_lib(
    core_shader_slots_t *st, bs_lib_id lid, uint8_t *out_ts);
uint8_t    core_shader_slots_lib_state(const core_shader_slots_t *st, bs_lib_id lid);

uint8_t    core_shader_compute_tbdr_meta(uint32_t pso_flags, uint32_t blend_enable,
                                         uint32_t extra_cnt, const uint32_t *extra_blend_en,
                                         int is_mesh, int no_rast);
bs_pso_id  core_shader_slots_alloc_pso(core_shader_slots_t *st, uint8_t tbdr_meta);
void       core_shader_slots_set_pso_meta(core_shader_slots_t *st, bs_pso_id pid,
                                          uint8_t icb_ok, uint8_t draw_id_slot, uint8_t uses_ts,
                                          const bs_core_pso_manifest_t *mf);
int        core_shader_slots_install_pso(core_shader_slots_t *st, bs_pso_id pid,
                                         id<MTLRenderPipelineState> pso);
void       core_shader_slots_mark_pso_failed(core_shader_slots_t *st, bs_pso_id pid);
int        core_shader_slots_is_pso_failed(const core_shader_slots_t *st, bs_pso_id pid);

bs_cpso_id core_shader_slots_alloc_cpso(core_shader_slots_t *st);
void       core_shader_slots_set_cpso_meta(core_shader_slots_t *st, bs_cpso_id cid,
                                           const bs_core_pso_manifest_t *mf);
int        core_shader_slots_install_cpso(core_shader_slots_t *st, bs_cpso_id cid,
                                          id<MTLComputePipelineState> cpso);
void       core_shader_slots_mark_cpso_failed(core_shader_slots_t *st, bs_cpso_id cid);
int        core_shader_slots_is_cpso_failed(const core_shader_slots_t *st, bs_cpso_id cid);

void       core_shader_slots_vt_destroy_lib(bs_core_shader_t *sh, bs_lib_id lid, uint64_t retire_serial);
void       core_shader_slots_vt_destroy_pso(bs_core_shader_t *sh, bs_pso_id pid, uint64_t retire_serial);
void       core_shader_slots_vt_destroy_cpso(bs_core_shader_t *sh, bs_cpso_id cid, uint64_t retire_serial);
int        core_shader_slots_vt_is_lib_ready(const bs_core_shader_t *sh, bs_lib_id lid);
int        core_shader_slots_vt_is_pso_ready(const bs_core_shader_t *sh, bs_pso_id pid);
int        core_shader_slots_vt_is_cpso_ready(const bs_core_shader_t *sh, bs_cpso_id cid);
uint32_t   core_shader_slots_vt_cpso_max_threads(const bs_core_shader_t *sh, bs_cpso_id cid);

/* bs_core_shader_flush.m epoch-rotated serializer & E-core async archive flusher */
core_shader_flusher_t *core_shader_flusher_create(bs_core_shader_t *sh,
                                                  uint32_t nworkers,
                                                  int no_inc_flush,
                                                  bs_waitword_t *pool_wake_ww);
id<MTL4Compiler> NS_RETURNS_RETAINED core_shader_flusher_acquire(
    core_shader_flusher_t *fl, uint32_t wid, void **out_gen);
void                   core_shader_flusher_release(core_shader_flusher_t *fl,
                                                   void *gen_tok,
                                                   int cold_compiled,
                                                   uint64_t archive_key);
int                    core_shader_flusher_is_in_flight(const core_shader_flusher_t *fl);
void                   core_shader_flusher_shutdown(core_shader_flusher_t *fl,
                                                    uint32_t main_captured);
void                   core_shader_flusher_destroy(core_shader_flusher_t *fl);
void                   core_shader_flusher_fill_stats(const core_shader_flusher_t *fl,
                                                      bs_core_shader_build_stats_t *out);

/* bs_core_shader_pool.m lifecycle, stats & contract hooks (called by bs_core_shader.m) */
core_shader_pool_t *core_shader_pool_create(bs_core_shader_t *sh, const core_shader_cfg_t *cfg);
void                core_shader_pool_apply_temper(core_shader_pool_t *pool,
                                                  const bs_temper_profile_t *profile);
void                core_shader_pool_shutdown(bs_core_shader_t *sh);
void                core_shader_pool_destroy(core_shader_pool_t *pool);
void                core_shader_pool_add_fail_stats(const core_shader_pool_t *pool,
                                                    bs_core_shader_build_stats_t *out);
bs_lib_id  core_shader_pool_vt_submit_lib(bs_core_shader_t *sh, uint32_t is_air_flags,
                                          uint32_t msl_ver, const void *code_bytes, uint32_t code_len);
bs_pso_id  core_shader_pool_vt_submit_pso(bs_core_shader_t *sh, const bs_core_pso_desc_t *desc,
                                          bs_lib_id vlib, bs_lib_id flib,
                                          const bs_core_spec_const_t *vs_specs, uint32_t vs_cnt,
                                          const bs_core_spec_const_t *fs_specs, uint32_t fs_cnt);
bs_pso_id  core_shader_pool_vt_submit_mesh_pso(bs_core_shader_t *sh,
                                               const bs_core_mesh_pso_desc_t *desc,
                                               bs_lib_id olib, bs_lib_id mlib, bs_lib_id flib,
                                               const bs_core_spec_const_t *obj_specs, uint32_t obj_cnt,
                                               const bs_core_spec_const_t *mesh_specs, uint32_t mesh_cnt,
                                               const bs_core_spec_const_t *fs_specs, uint32_t fs_cnt);
bs_cpso_id core_shader_pool_vt_submit_cpso(bs_core_shader_t *sh,
                                           const bs_core_compute_pso_desc_t *desc,
                                           bs_lib_id clib,
                                           const bs_core_spec_const_t *cs_specs, uint32_t cs_cnt);
void       core_shader_pool_vt_fail_pso(bs_core_shader_t *sh, bs_pso_id pid);
void       core_shader_pool_vt_fail_cpso(bs_core_shader_t *sh, bs_cpso_id cid);
uint32_t   core_shader_pool_vt_drain_compiled(bs_core_shader_t *sh);
void       core_shader_pool_vt_flush_compiles(bs_core_shader_t *sh);
void       core_shader_pool_vt_note_present(bs_core_shader_t *sh);
void       core_shader_pool_vt_request_stop(bs_core_shader_t *sh);

/* bs_core_shader_ext.m lifecycle & contract hooks (called by bs_core_shader.m) */
core_shader_ext_t *core_shader_ext_create(id<MTLDevice> device, bs_core_res_t *res);
void               core_shader_ext_destroy(core_shader_ext_t *ext);
bs_ds_id       core_shader_ext_vt_create_ds(bs_core_shader_t *sh, const bs_core_ds_stencil_desc_t *desc);
void           core_shader_ext_vt_destroy_ds(bs_core_shader_t *sh, bs_ds_id dsid, uint64_t retire_serial);
bs_bin_func_id core_shader_ext_vt_compile_bin_func(bs_core_shader_t *sh, bs_lib_id lib,
                                                   const bs_core_binary_func_desc_t *desc,
                                                   const bs_core_spec_const_t *specs, uint32_t spec_cnt);
void           core_shader_ext_vt_destroy_bin_func(bs_core_shader_t *sh, bs_bin_func_id bfid,
                                                   uint64_t retire_serial);
int            core_shader_ext_vt_is_bin_func_ready(const bs_core_shader_t *sh, bs_bin_func_id bfid);
bs_pso_id      core_shader_ext_vt_create_linked_pso(bs_core_shader_t *sh,
                                                    const bs_core_linked_pso_desc_t *desc,
                                                    bs_lib_id vlib, bs_lib_id flib,
                                                    const bs_lib_id *vs_static_libs, uint32_t vs_static_cnt,
                                                    const bs_lib_id *fs_static_libs, uint32_t fs_static_cnt,
                                                    const bs_bin_func_id *vs_bins, uint32_t vs_bin_cnt,
                                                    const bs_bin_func_id *fs_bins, uint32_t fs_bin_cnt);
bs_cpso_id     core_shader_ext_vt_create_linked_cpso(bs_core_shader_t *sh,
                                                     const bs_core_linked_compute_pso_desc_t *desc,
                                                     bs_lib_id clib,
                                                     const bs_lib_id *static_libs, uint32_t static_cnt,
                                                     const bs_bin_func_id *bins, uint32_t bin_cnt);
bs_pso_id      core_shader_ext_vt_create_stitched_pso(bs_core_shader_t *sh,
                                                      const bs_core_pso_desc_t *base_pso,
                                                      const bs_core_stitched_func_desc_t *fs_stitch,
                                                      bs_lib_id vlib, bs_lib_id flib, bs_lib_id slib);
bs_tile_pso_id core_shader_ext_vt_create_tile_pso(bs_core_shader_t *sh,
                                                  const bs_core_tile_pso_desc_t *desc, bs_lib_id lib);
void           core_shader_ext_vt_destroy_tile_pso(bs_core_shader_t *sh, bs_tile_pso_id tid,
                                                   uint64_t retire_serial);
int            core_shader_ext_vt_is_tile_pso_ready(const bs_core_shader_t *sh, bs_tile_pso_id tid);
bs_pso_id      core_shader_ext_vt_create_multiview_pso(bs_core_shader_t *sh,
                                                       const bs_core_pso_desc_t *desc,
                                                       bs_lib_id vlib, bs_lib_id flib, uint32_t max_amp);
bs_vft_id      core_shader_ext_vt_create_vft(bs_core_shader_t *sh,
                                             const bs_core_vis_func_table_desc_t *desc,
                                             bs_pso_id rpso, bs_cpso_id cpso,
                                             const bs_bin_func_id *bins, uint32_t bin_cnt);
void           core_shader_ext_vt_destroy_vft(bs_core_shader_t *sh, bs_vft_id vid, uint64_t retire_serial);
bs_ift_id      core_shader_ext_vt_create_ift(bs_core_shader_t *sh,
                                             const bs_core_rt_isect_table_desc_t *desc,
                                             bs_pso_id rpso, bs_cpso_id cpso,
                                             const bs_bin_func_id *bins, uint32_t bin_cnt);
void           core_shader_ext_vt_destroy_ift(bs_core_shader_t *sh, bs_ift_id iid, uint64_t retire_serial);
bs_ml_pso_id   core_shader_ext_vt_install_ml_pso(bs_core_shader_t *sh,
                                                 const bs_core_ml_pso_desc_t *desc,
                                                 bs_lib_id lib,
                                                 uint64_t *out_intermediates_bytes);
void           core_shader_ext_vt_destroy_ml_pso(bs_core_shader_t *sh, bs_ml_pso_id mid,
                                                 uint64_t retire_serial);
uint64_t       core_shader_ext_vt_ml_pso_inter_bytes(const bs_core_shader_t *sh, bs_ml_pso_id mid);

#endif /* BS_CORE_SHADER_INTERNAL_H */
