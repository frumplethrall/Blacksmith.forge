/*
 * Blacksmith/core/src/bs_core_shader_lane.h
 * Core-private Objective-C interface for Core Lane 3 (core_shader).
 *
 * Consumed strictly by higher Core lanes (.m / unconverted .mm) and the
 * composition root (bs_core.mm today, Shopkeep later). Pure C23/Objective-C
 * declarations (zero C++) with explicit ARC/MRC ownership annotations so both
 * -fno-objc-arc .m and -fobjc-arc .mm files can include it safely.
 */
#ifndef BS_CORE_SHADER_LANE_H
#define BS_CORE_SHADER_LANE_H

#include "bs_core_shader_contract.h"
#include "bs_core_memory_contract.h"
#include "bs_abi_temper.h"
#include "bs_nibbler.h"

#ifdef __OBJC__
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#endif
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct core_shader_cfg {
    const char        *pso_cache_path;
    uint32_t           pso_cache_epoch;
    uint8_t            no_specialize;
    uint8_t            pso_timing;
    uint8_t            no_inc_flush;
    uint8_t            pso_stats;
    bs_core_hw_scope_t hw_scope;
} core_shader_cfg_t;

/* Ground-truth PSO direct-binding manifest extracted from Metal 4 reflection + pass_sig. */
#define CORE_SH_MANIFEST_TEX_CHUNKS 4u /* 4 x 32 = 128 texture slots (Apple5..11) */
typedef struct bs_core_pso_manifest {
    uint32_t           valid;
    uint32_t           req_buf_mask;
    uint32_t           req_tex_mask[CORE_SH_MANIFEST_TEX_CHUNKS];
    uint16_t           req_smp_mask;
    uint16_t           _pad;
    bs_nibble128_t     req_tk[CORE_SH_MANIFEST_TEX_CHUNKS];
    bs_nibble2b64_t    req_dt[CORE_SH_MANIFEST_TEX_CHUNKS];
    bs_pass_sig_t      pass_sig;
} bs_core_pso_manifest_t;

typedef struct core_shader_pso_info {
    uint8_t draw_id_slot;
    uint8_t icb_ok;
    uint8_t uses_disc_ts;
    uint8_t _pad;
} core_shader_pso_info_t;

typedef struct bs_core_pso_icb_timing {
    double        t_start_ms;
    double        first_ms;
    double        retry_ms;
    int           log_first_err;
    uint32_t      log_slot;
    bs_nibbler_t *nibbler;
} bs_core_pso_icb_timing_t;

#ifdef __OBJC__
/* Boot / teardown (called by composition root after core_resource_create) */
bs_core_shader_t *core_shader_create(id<MTLDevice> device,
                                     bs_core_res_t *res,
                                     bs_nibbler_t *nibbler,
                                     const core_shader_cfg_t *cfg);
void              core_shader_apply_temper_fence(bs_core_shader_t *sh,
                                                 const bs_temper_profile_t *profile);
void              core_shader_shutdown_pool(bs_core_shader_t *sh);
void              core_shader_destroy(bs_core_shader_t *sh);

/* Borrowed (+0) compiler/archive options and retained (+1) shader log state */
id<MTL4Compiler> NS_RETURNS_NOT_RETAINED         core_shader_compiler(const bs_core_shader_t *sh);
MTL4CompilerTaskOptions *NS_RETURNS_NOT_RETAINED core_shader_lookup_opts(const bs_core_shader_t *sh);
id<MTLLogState> NS_RETURNS_RETAINED              core_shader_copy_log_state(const bs_core_shader_t *sh);
int                                              core_shader_has_log_state(const bs_core_shader_t *sh);
const char                                      *core_shader_cache_path(const bs_core_shader_t *sh);
int                                              core_shader_has_archive(const bs_core_shader_t *sh);

/* Archive lookup, ICB render build, shard flush/prune, library compile, and desc builders */
id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_lookup_render(
    const bs_core_shader_t *sh, MTL4PipelineDescriptor *desc);
id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_lookup_render_icb(
    const bs_core_shader_t *sh, MTL4RenderPipelineDescriptor *rpd);
id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_build_render_icb(
    const bs_core_shader_t *sh, id<MTL4Compiler> compiler,
    MTL4RenderPipelineDescriptor *rpd, NSError **out_err,
    bs_core_pso_icb_timing_t *timing);
id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_build_render_icb_cold(
    id<MTL4Compiler> compiler, MTL4RenderPipelineDescriptor *rpd,
    int try_icb, NSError **out_err, bs_core_pso_icb_timing_t *timing);
id<MTLComputePipelineState> NS_RETURNS_RETAINED core_shader_lookup_compute(
    const bs_core_shader_t *sh, MTL4ComputePipelineDescriptor *cpd);
int core_shader_err_is_xpc_crash(NSError *err);

void core_shader_release_archive(bs_core_shader_t *sh);
int  core_shader_flush_serializer(bs_core_shader_t *sh, id<MTL4PipelineDataSetSerializer> ser);
int  core_shader_flush_main_serializer(bs_core_shader_t *sh);
void core_shader_prune_shards(bs_core_shader_t *sh);

MTL4FunctionDescriptor *NS_RETURNS_RETAINED core_shader_make_func_desc(
    bs_nibbler_t *nibbler, id<MTLLibrary> lib, const char *entry,
    const bs_core_spec_const_t *specs, uint32_t spec_cnt);
MTL4RenderPipelineDescriptor *NS_RETURNS_RETAINED core_shader_build_rpd(
    const bs_core_shader_t *sh, const bs_core_pso_desc_t *pkt,
    id<MTLLibrary> vlib, id<MTLLibrary> flib,
    int has_fs, int unspecialized_blend,
    const bs_core_spec_const_t *vs_specs, uint32_t vs_cnt,
    const bs_core_spec_const_t *fs_specs, uint32_t fs_cnt);
MTL4MeshRenderPipelineDescriptor *NS_RETURNS_RETAINED core_shader_build_mesh_desc(
    const bs_core_shader_t *sh, const bs_core_mesh_pso_desc_t *pkt,
    id<MTLLibrary> olib, id<MTLLibrary> mlib, id<MTLLibrary> flib,
    int has_obj, int has_fs,
    const bs_core_spec_const_t *obj_specs, uint32_t obj_cnt,
    const bs_core_spec_const_t *mesh_specs, uint32_t mesh_cnt,
    const bs_core_spec_const_t *fs_specs, uint32_t fs_cnt);
MTL4ComputePipelineDescriptor *NS_RETURNS_RETAINED core_shader_build_comp_desc(
    const bs_core_shader_t *sh, const bs_core_compute_pso_desc_t *pkt,
    id<MTLLibrary> clib,
    const bs_core_spec_const_t *cs_specs, uint32_t cs_cnt);
id<MTLLibrary> NS_RETURNS_RETAINED core_shader_new_air_lib(
    id<MTLDevice> dev, const uint8_t *air_bytes, uint32_t air_len, NSError **out_err);
id<MTLLibrary> NS_RETURNS_RETAINED core_shader_compile_lib_bytes(
    const bs_core_shader_t *sh, NSData *code_copy, NSError **out_err);

uint64_t core_shader_archive_key_gfx(const bs_core_pso_desc_t *pkt,
                                     id<MTLLibrary> vlib, id<MTLLibrary> flib,
                                     const bs_core_spec_const_t *vs_specs, uint32_t vs_cnt,
                                     const bs_core_spec_const_t *fs_specs, uint32_t fs_cnt);
uint64_t core_shader_archive_key_mesh(const bs_core_mesh_pso_desc_t *pkt,
                                      id<MTLLibrary> olib, id<MTLLibrary> mlib, id<MTLLibrary> flib,
                                      const bs_core_spec_const_t *obj_specs, uint32_t obj_cnt,
                                      const bs_core_spec_const_t *mesh_specs, uint32_t mesh_cnt,
                                      const bs_core_spec_const_t *fs_specs, uint32_t fs_cnt);
uint64_t core_shader_archive_key_comp(const bs_core_compute_pso_desc_t *pkt,
                                      id<MTLLibrary> clib,
                                      const bs_core_spec_const_t *cs_specs, uint32_t cs_cnt);
void     core_shader_detect_cpu_topology(uint32_t *out_non_eff, uint32_t *out_super);

/* Metal 4 reflection & pass-signature facts (bs_core_shader_reflect.m) */
uint8_t core_shader_map_mtl_data_type(MTLDataType dt);
void    core_shader_pass_sig_finalize(bs_pass_sig_t *sig);
void    core_shader_pass_sig_from_pso(const bs_core_pso_desc_t *pkt, bs_pass_sig_t *out);
void    core_shader_pass_sig_from_mesh_pso(const bs_core_mesh_pso_desc_t *pkt, bs_pass_sig_t *out);
void    core_shader_attach_reflection(bs_nibbler_t *nibbler, MTL4PipelineDescriptor *pd);
void    core_shader_extract_render_manifest(MTLRenderPipelineReflection *ref,
                                            const bs_core_hw_scope_t *scope,
                                            uint32_t draw_id_slot,
                                            bs_core_pso_manifest_t *out);
void    core_shader_extract_compute_manifest(MTLComputePipelineReflection *ref,
                                             const bs_core_hw_scope_t *scope,
                                             bs_core_pso_manifest_t *out);

/* Compiled-asset producer/consumer handoff ring (bs_core_shader_ring.m) */
typedef struct core_shader_ring core_shader_ring_t;
typedef int (*core_shader_ring_install_cb_t)(void *user_ctx, uint32_t kind,
                                             uint32_t slot, uint32_t gen, id obj);

core_shader_ring_t *core_shader_ring_create(bs_nibbler_t *nibbler);
void                core_shader_ring_destroy(core_shader_ring_t *ring);
void                core_shader_ring_push(core_shader_ring_t *ring,
                                          const volatile int *stop_flag,
                                          uint32_t kind, uint32_t slot, uint32_t gen, id obj);
uint32_t            core_shader_ring_drain(core_shader_ring_t *ring,
                                           core_shader_ring_install_cb_t install_cb,
                                           void *user_ctx,
                                           int log_pso_timing);
uint64_t            core_shader_ring_progress_seq(const core_shader_ring_t *ring);
void                core_shader_ring_notify_progress(core_shader_ring_t *ring);
int                 core_shader_ring_wait_progress(core_shader_ring_t *ring,
                                                   uint64_t seen_seq,
                                                   const volatile int *stop_flag,
                                                   uint32_t timeout_ms);
void                core_shader_ring_wake_stop(core_shader_ring_t *ring);

/* In-memory dedup/blend-base caches and single-pass compile-job runners (bs_core_shader_jobs.m) */
void core_shader_jobs_stop(bs_core_shader_t *sh);
id<MTLLibrary> NS_RETURNS_RETAINED core_shader_exec_lib(
    bs_core_shader_t *sh, id<MTL4Compiler> compiler,
    uint32_t slot, uint32_t gen, uint32_t is_air, uint32_t ver_tag,
    NSData *code_copy, uint8_t *out_uses_ts);
id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_exec_pso(
    bs_core_shader_t *sh, id<MTL4Compiler> compiler,
    const bs_core_pso_desc_t *pkt, id<MTLLibrary> vlib, id<MTLLibrary> flib,
    const bs_core_spec_const_t *vs_spec, uint32_t vs_cnt,
    const bs_core_spec_const_t *fs_spec, uint32_t fs_cnt,
    uint8_t *out_icb_ok, int *out_cold_compiled,
    bs_core_pso_manifest_t *out_manifest, int *out_xpc_crash);
id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_exec_mesh_pso(
    bs_core_shader_t *sh, id<MTL4Compiler> compiler,
    const bs_core_mesh_pso_desc_t *pkt,
    id<MTLLibrary> olib, id<MTLLibrary> mlib, id<MTLLibrary> flib,
    const bs_core_spec_const_t *obj_spec, uint32_t obj_cnt,
    const bs_core_spec_const_t *mesh_spec, uint32_t mesh_cnt,
    const bs_core_spec_const_t *fs_spec, uint32_t fs_cnt,
    int *out_cold_compiled, bs_core_pso_manifest_t *out_manifest, int *out_xpc_crash);
id<MTLComputePipelineState> NS_RETURNS_RETAINED core_shader_exec_cpso(
    bs_core_shader_t *sh, id<MTL4Compiler> compiler,
    const bs_core_compute_pso_desc_t *pkt, id<MTLLibrary> clib,
    const bs_core_spec_const_t *cs_spec, uint32_t cs_cnt,
    int *out_cold_compiled, bs_core_pso_manifest_t *out_manifest, int *out_xpc_crash);

/* Option A slot lookups, sync installs, out-of-order lib reserve, waits & metadata */
bs_lib_id core_shader_reserve_lib(bs_core_shader_t *sh);
int       core_shader_submit_lib_into(bs_core_shader_t *sh, bs_lib_id lid,
                                      uint32_t is_air_flags, uint32_t msl_ver,
                                      const void *code_bytes, uint32_t code_len);
bs_pso_id core_shader_install_sync_pso(bs_core_shader_t *sh, id<MTLRenderPipelineState> pso,
                                       uint8_t supports_icb, uint8_t draw_id_slot,
                                       uint8_t uses_disc_ts, uint8_t tbdr_meta,
                                       const bs_core_pso_manifest_t *manifest);
bs_cpso_id core_shader_install_sync_cpso(bs_core_shader_t *sh, id<MTLComputePipelineState> cpso,
                                         const bs_core_pso_manifest_t *manifest);
id<MTLLibrary> NS_RETURNS_RETAINED core_shader_copy_lib(const bs_core_shader_t *sh, bs_lib_id lid);
id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_copy_pso(const bs_core_shader_t *sh, bs_pso_id pid);
id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_copy_pso_info(
    const bs_core_shader_t *sh, bs_pso_id pid,
    core_shader_pso_info_t *out_info, bs_core_pso_manifest_t *opt_manifest);
id<MTLComputePipelineState> NS_RETURNS_RETAINED core_shader_copy_cpso(const bs_core_shader_t *sh, bs_cpso_id cid);
id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_wait_pso(bs_core_shader_t *sh, bs_pso_id pid);
id<MTLRenderPipelineState> NS_RETURNS_RETAINED core_shader_wait_pso_or_standin(
    bs_core_shader_t *sh, bs_pso_id pid, bs_pso_id sid,
    core_shader_pso_info_t *out_info, bs_core_pso_manifest_t *opt_manifest, int *out_used_standin);
id<MTLComputePipelineState> NS_RETURNS_RETAINED core_shader_wait_cpso(bs_core_shader_t *sh, bs_cpso_id cid);
int      core_shader_pso_supports_icb(const bs_core_shader_t *sh, bs_pso_id pid);
uint32_t core_shader_pso_draw_id_slot(const bs_core_shader_t *sh, bs_pso_id pid);
int      core_shader_pso_uses_disc_ts(const bs_core_shader_t *sh, bs_pso_id pid);
uint32_t core_shader_any_draw_id_slot(const bs_core_shader_t *sh);
int core_shader_pso_get_manifest(const bs_core_shader_t *sh, bs_pso_id pid,
                                 bs_core_pso_manifest_t *out);
int core_shader_cpso_get_manifest(const bs_core_shader_t *sh, bs_cpso_id cid,
                                  bs_core_pso_manifest_t *out);

/* Extended PSO/DS/VFT/IFT Option A retained (+1) getters (bs_core_shader_ext.m)
 * aspect_mask for core_shader_copy_ds: bit 0 = pass has depth att, bit 1 = pass has stencil att. */
id<MTLDepthStencilState> NS_RETURNS_RETAINED         core_shader_copy_ds(
    const bs_core_shader_t *sh, bs_ds_id dsid, uint32_t aspect_mask);
id<MTL4BinaryFunction> NS_RETURNS_RETAINED           core_shader_copy_bin_func(const bs_core_shader_t *sh, bs_bin_func_id bfid);
id<MTLVisibleFunctionTable> NS_RETURNS_RETAINED      core_shader_copy_vft(const bs_core_shader_t *sh, bs_vft_id vid);
id<MTLRenderPipelineState> NS_RETURNS_RETAINED       core_shader_copy_tile_pso(const bs_core_shader_t *sh, bs_tile_pso_id tid);
id<MTLIntersectionFunctionTable> NS_RETURNS_RETAINED core_shader_copy_ift(const bs_core_shader_t *sh, bs_ift_id iid);
id<MTL4MachineLearningPipelineState> NS_RETURNS_RETAINED core_shader_copy_ml_pso(
    const bs_core_shader_t *sh, bs_ml_pso_id mid);
#endif /* __OBJC__ */

#ifdef __cplusplus
}
#endif

#endif /* BS_CORE_SHADER_LANE_H */
