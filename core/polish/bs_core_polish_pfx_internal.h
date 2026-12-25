/*
 * Blacksmith/core/polish/bs_core_polish_pfx_internal.h
 * Private intra-lane pure-C23 declarations shared strictly among core/polish/ TUs
 * and core/src/bs_core_polish.m (Core Lane 5).
 *
 * Calls strictly downward in Core DAG (Rev 25 [A3]):
 *   core_polish -> core_command -> core_shader -> core_resource -> core_sync
 *   + Bellows (bs_lock, bs_mem_ops) + Nibbler ("core.polish") + abi/.
 *
 * ZERO Metal/ObjC, ZERO bs_core_t, ZERO bs_mem.h, ZERO bs_anvil.h,
 * ZERO static inline functions, ZERO mutable globals.
 */
#ifndef BS_CORE_POLISH_PFX_INTERNAL_H
#define BS_CORE_POLISH_PFX_INTERNAL_H

#include "bs_bellows_lock.h"
#include "bs_bellows_mem_ops.h"
#include "bs_nibbler.h"
#include "bs_core_command_contract.h"
#include "bs_core_memory_contract.h"
#include "bs_core_polish_contract.h"
#include "bs_core_resource_contract.h"
#include "bs_core_shader_contract.h"
#include "bs_core_sync_contract.h"

#include <stdint.h>

#define PFX_MAX_LUTS            16u
#define PFX_HEAP_ALIGN_DEF      4096ull
#define PFX_LANE1_CPSO_CACHE    32u
#define PFX_LANE1_TPSO_CACHE    16u
#define PFX_RPSO_MBLUR_CAP       4u
#define PFX_BLOOM_MAX_MIPS       5u
#define PFX_BUILTIN_COUNT        8u
#define PFX_MAX_CAS_OWNERS       8u

typedef struct core_polish_pfx core_polish_pfx_t;

typedef struct pfx_stage_slot {
    uint8_t                      in_use;
    uint8_t                      enabled;
    uint16_t                     pad;
    uint32_t                     kind;
    uint32_t                     priority;
    uint32_t                     owner_subsys;
    bs_polish_pfx_stage_params_t params;
} pfx_stage_slot_t;

typedef struct pfx_lut_slot {
    uint8_t   in_use;
    uint8_t   pad[3];
    uint32_t  dim;
    bs_buf_id buf_id;
} pfx_lut_slot_t;

typedef struct pfx_custom_fn {
    uint8_t        in_use;
    uint8_t        pad[3];
    bs_lib_id      lib_id;
    bs_bin_func_id bin_func_id;
    char           name[48];
} pfx_custom_fn_t;

typedef struct pfx_lane1_cpso_entry {
    uint8_t    valid;
    uint8_t    pad[3];
    uint32_t   custom_fn_id;
    uint32_t   spec_mask;
    uint32_t   halo_radius;
    bs_cpso_id cpso_id;
    bs_vft_id  vft_id;
} pfx_lane1_cpso_entry_t;

typedef struct pfx_lane1_tpso_entry {
    uint8_t        valid;
    uint8_t        pad[3];
    uint32_t       dst_mtl_fmt;
    bs_tile_pso_id tpso_id;
} pfx_lane1_tpso_entry_t;

typedef struct pfx_mb_rpso_entry {
    uint32_t  mtl_fmt;
    uint32_t  pad;
    bs_pso_id rpso_id;
} pfx_mb_rpso_entry_t;

typedef struct pfx_cas_owner_slot {
    uint32_t owner_subsys;
    uint32_t enabled;
    float    sharpness;
    uint32_t seq;
} pfx_cas_owner_slot_t;

typedef struct pfx_lane1_uniforms {
    uint32_t width;
    uint32_t height;
    uint32_t frame_index;
    uint32_t active_mask;

    float    inv_w;
    float    inv_h;
    float    exposure;
    float    white_point;

    uint32_t tonemap_op;
    uint32_t lut_dim;
    uint32_t gamut_mode;
    uint32_t mblur_samples;

    float    bloom_intensity;
    float    cas_sharpness;
    float    lut_strength;
    float    edr_headroom;

    float    edr_knee;
    float    edr_sat;
    float    vig_strength;
    float    vig_radius;

    float    grain_strength;
    float    dither_bits;
    float    mblur_shutter;
    float    mblur_max_r;

    float    mblur_soft_z;
    float    mblur_scale_x;
    float    mblur_scale_y;
    float    mblur_rev_z;

    uint32_t in_space;
    uint32_t out_space;
    uint32_t pad0;
    uint32_t pad1;

    float    custom_p[8];
} pfx_lane1_uniforms_t;

typedef struct pfx_mblur_uniforms {
    uint32_t width, height, tiles_w, tiles_h;
    float    shutter, max_r, soft_z, scale_x;
    float    scale_y, rev_z;
    uint32_t samples, mode;
    float    half_bias, speed_scale, step_scale, pad0;
    float    uv_min_x, uv_min_y, uv_max_x, uv_max_y;
} pfx_mblur_uniforms_t;

typedef struct pfx_tex_group {
    bs_core_texture_desc_t   tds[BS_POLISH_PFX_MAX_HEAP_REQS];
    bs_polish_pfx_heap_req_t reqs[BS_POLISH_PFX_MAX_HEAP_REQS];
    bs_tex_id               *dst_ids[BS_POLISH_PFX_MAX_HEAP_REQS];
    uint32_t                 count;
} pfx_tex_group_t;

typedef struct pfx_compute_pso_spec {
    uint32_t    wg_x;
    uint32_t    wg_y;
    const char *entry;
    bs_cpso_id *out_id;
} pfx_compute_pso_spec_t;

struct core_polish_pfx {
    bs_core_sync_t                       *sync;
    const bs_core_sync_contract_v1_t     *sync_vt;
    bs_core_res_t                        *res;
    const bs_core_memory_contract_v1_t   *mem_vt;
    const bs_core_resource_contract_v1_t *res_vt;
    bs_core_shader_t                     *shader;
    const bs_core_shader_contract_v1_t   *sh_vt;
    const bs_core_cmd_contract_v1_t      *cmd_vt;
    bs_nibbler_t                         *nibbler;

    bs_lock_t                   lock;

    pfx_stage_slot_t            stages[BS_POLISH_PFX_MAX_STAGES];
    pfx_lut_slot_t              luts[PFX_MAX_LUTS];
    pfx_custom_fn_t             custom_fns[BS_POLISH_PFX_MAX_CUSTOM_FNS];

    /* Built-in stage config, .cube LUT, owner-CAS arbitration & F9 user bypass */
    uint32_t                    builtin_stages[PFX_BUILTIN_COUNT];
    uint32_t                    cfg_lut_id;
    float                       cfg_lut_strength;
    uint32_t                    cas_enabled;
    float                       cas_sharpness;
    uint32_t                    cas_user_enabled;
    float                       cas_user_sharpness;
    uint32_t                    cas_owner_seq;
    pfx_cas_owner_slot_t        cas_owners[PFX_MAX_CAS_OWNERS];
    uint32_t                    user_bypassed;
    uint32_t                    pad_byp;
    uint64_t                    user_bypass_frames;

    /* Shared Option A linear sampler & single placed transient heap */
    bs_smp_id                   smp_linear;
    bs_heap_id                  heap_id;
    uint64_t                    heap_bytes;
    uint32_t                    heap_gen;
    uint8_t                     heap_owner; /* 1=lane2, 2=pyr_bloom, 3=pyr_reduce, 4=mblur_tk, 5=alias */
    uint8_t                     heap_placed_dirty;
    uint8_t                     pad_ho[2];

    /* Compiled Option A shader libraries & PSOs */
    bs_lib_id                   lib_util;
    bs_cpso_id                  cpso_fill;
    bs_cpso_id                  cpso_copy;

    bs_lib_id                   lib_lane1;
    pfx_lane1_cpso_entry_t      lane1_cpso[PFX_LANE1_CPSO_CACHE];
    uint32_t                    lane1_cpso_next;
    pfx_lane1_tpso_entry_t      lane1_tpso[PFX_LANE1_TPSO_CACHE];
    uint32_t                    lane1_tpso_next;

    bs_lib_id                   lib_lane2;
    bs_cpso_id                  cpso_bloom_spd;
    bs_cpso_id                  cpso_bloom_up;
    bs_cpso_id                  cpso_smaa_edge;
    bs_cpso_id                  cpso_smaa_blend;
    bs_cpso_id                  cpso_mb_tilemax;
    bs_cpso_id                  cpso_mb_nmax;
    bs_cpso_id                  cpso_mb_gather;

    bs_lib_id                   lib_pyr;
    bs_cpso_id                  cpso_pyr_down;
    bs_cpso_id                  cpso_pyr_blur;
    bs_cpso_id                  cpso_pyr_reduce;

    pfx_mb_rpso_entry_t         mb_rpso[PFX_RPSO_MBLUR_CAP];
    uint32_t                    mb_rpso_next;

    /* Placed Lane 2 Option A textures */
    uint32_t                    l2_w;
    uint32_t                    l2_h;
    uint32_t                    l2_mask;
    uint32_t                    l2_heap_gen;
    bs_tex_id                   l2_bloom[PFX_BLOOM_MAX_MIPS];
    bs_tex_id                   l2_smaa_edge;
    bs_tex_id                   l2_smaa_weight;
    bs_tex_id                   l2_mb_tilemax;
    bs_tex_id                   l2_mb_nmax;
    bs_tex_id                   l2_mb_gather;
    uint32_t                    bloom_w[PFX_BLOOM_MAX_MIPS];
    uint32_t                    bloom_h[PFX_BLOOM_MAX_MIPS];
    uint32_t                    mb_tiles_w;
    uint32_t                    mb_tiles_h;
    uint8_t                     l2_mb_gather_aliased;
    uint8_t                     pad_l2[3];

    /* Placed alias selftest Option A textures */
    uint32_t                    alias_heap_gen;
    uint32_t                    alias_w;
    uint32_t                    alias_h;
    bs_tex_id                   alias_tex[2];

    /* Placed automatic takeover Option A textures */
    uint32_t                    pyr_b_heap_gen;
    uint32_t                    pyr_b_w;
    uint32_t                    pyr_b_h;
    uint32_t                    pyr_b_fmt;
    uint32_t                    pyr_b_mips;
    bs_tex_id                   pyr_mip[BS_POLISH_PFX_PYR_MAX_MIPS];
    bs_tex_id                   pyr_htmp;
    uint32_t                    pyr_mw[BS_POLISH_PFX_PYR_MAX_MIPS];
    uint32_t                    pyr_mh[BS_POLISH_PFX_PYR_MAX_MIPS];

    uint32_t                    pyr_r_heap_gen;
    uint32_t                    pyr_r_w;
    uint32_t                    pyr_r_h;
    uint32_t                    pyr_r_fmt;
    bs_tex_id                   pyr_reduce;

    uint32_t                    mb_tk_heap_gen;
    uint32_t                    mb_tk_tcols;
    uint32_t                    mb_tk_trows;
    uint32_t                    mb_tk_out_w;
    uint32_t                    mb_tk_out_h;
    uint32_t                    mb_tk_out_fmt;
    bs_tex_id                   mb_tk_tile;
    bs_tex_id                   mb_tk_nmax;
    bs_tex_id                   mb_tk_out;

    bs_polish_pfx_stats_t       stats;
};

/* ---- Layer 0: build-time AOT AIR metallib blobs (core/shaders/bs_core_polish_pfx_*.metal) ---- */
const uint8_t *core_polish_pfx_lane1_air_bytes(void);
uint32_t       core_polish_pfx_lane1_air_len(void);
const uint8_t *core_polish_pfx_util_air_bytes(void);
uint32_t       core_polish_pfx_util_air_len(void);
const uint8_t *core_polish_pfx_lane2_air_bytes(void);
uint32_t       core_polish_pfx_lane2_air_len(void);
const uint8_t *core_polish_pfx_pyr_air_bytes(void);
uint32_t       core_polish_pfx_pyr_air_len(void);

/* ---- Layer 1a: bs_core_polish_pfx_heap.c (Option A placed heap, batch PSOs, cmd helpers) ---- */
uint64_t core_polish_pfx_align_up(uint64_t v, uint64_t a);
uint64_t core_polish_pfx_next_retire_serial(const core_polish_pfx_t *pfx);
void     core_polish_pfx_destroy_tex_list(core_polish_pfx_t *pfx, bs_tex_id *ids,
                                          uint32_t count, uint64_t retire_serial);
void     core_polish_pfx_destroy_all_placed(core_polish_pfx_t *pfx, uint64_t retire_serial);
int      core_polish_pfx_ensure_linear_sampler(core_polish_pfx_t *pfx);
int      core_polish_pfx_tex_group_add(core_polish_pfx_t *pfx, pfx_tex_group_t *g,
                                       bs_tex_id *dst_id, uint32_t width, uint32_t height,
                                       uint32_t mtl_fmt, uint32_t first_pass, uint32_t last_pass);
int      core_polish_pfx_place_heap_group(core_polish_pfx_t *pfx, pfx_tex_group_t *g,
                                          bs_polish_pfx_heap_plan_t *out_plan);
void     core_polish_pfx_switch_heap_owner(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                           uint8_t new_owner);
int      core_polish_pfx_install_compute_batch(core_polish_pfx_t *pfx,
                                               const uint8_t *air_bytes, uint32_t air_len,
                                               bs_lib_id *out_lib,
                                               const pfx_compute_pso_spec_t *specs, uint32_t count);
void     core_polish_pfx_set_tex_arg(const core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                     uint32_t idx, bs_tex_id tex_id);
void     core_polish_pfx_set_buf_arg(const core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                     uint32_t idx, bs_buf_id buf_id, uint32_t byte_offset);
void     core_polish_pfx_set_smp_arg(const core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                     uint32_t idx, bs_smp_id smp_id);
void     core_polish_pfx_set_vft_arg(const core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                     uint32_t idx, bs_vft_id vft_id);
void     core_polish_pfx_dispatch(const core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                  bs_cpso_id cpso_id, uint32_t tg_x, uint32_t tg_y,
                                  uint32_t tpg_x, uint32_t tpg_y);
void     core_polish_pfx_blit_tex2d(const core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                    bs_tex_id src_id, bs_tex_id dst_id,
                                    uint32_t width, uint32_t height);
int      core_polish_pfx_plan_heap_lifetimes(const bs_polish_pfx_heap_req_t *reqs,
                                             uint32_t count,
                                             bs_polish_pfx_heap_plan_t *out_plan);
int      core_polish_pfx_run_alias_selftest(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                            bs_tex_id out_a_id, bs_tex_id out_b_id,
                                            uint32_t width, uint32_t height);

/* ---- Layer 1b: bs_core_polish_pfx_lane2.c (Lane 2 multi-scale pyramids & dispatches) ---- */
int  core_polish_pfx_ensure_lane2_psos(core_polish_pfx_t *pfx);
int  core_polish_pfx_ensure_lane2_textures(core_polish_pfx_t *pfx, uint32_t width, uint32_t height,
                                           const bs_polish_pfx_exec_plan_t *plan);
void core_polish_pfx_dispatch_bloom_spd(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                        bs_tex_id src_id, const bs_polish_pfx_frame_desc_t *frame,
                                        const pfx_stage_slot_t *st_bloom, uint32_t mips);
void core_polish_pfx_dispatch_bloom_up(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                       const pfx_stage_slot_t *st_bloom, uint32_t mips);
void core_polish_pfx_dispatch_smaa(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                   bs_tex_id src_id, const bs_polish_pfx_frame_desc_t *frame,
                                   const pfx_stage_slot_t *st_smaa, uint32_t is_blend);
void core_polish_pfx_dispatch_mblur(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                    const bs_polish_pfx_ids_t *ids,
                                    const bs_polish_pfx_frame_desc_t *frame,
                                    const pfx_stage_slot_t *st_mb, uint32_t pass_kind);

/* ---- Layer 2a: bs_core_polish_pfx.c (lifecycle, stages, LUT3D, custom ops, Lane 1 exec) ---- */
core_polish_pfx_t *core_polish_pfx_create(bs_core_sync_t *sync, bs_core_res_t *res,
                                          bs_core_shader_t *shader, bs_nibbler_t *nibbler);
void               core_polish_pfx_destroy(core_polish_pfx_t *pfx);

int  core_polish_pfx_register_stage_locked(core_polish_pfx_t *pfx,
                                           const bs_polish_pfx_stage_desc_t *desc,
                                           uint32_t *out_stage_id);
int  core_polish_pfx_set_stage_enabled_locked(core_polish_pfx_t *pfx, uint32_t stage_id,
                                              uint32_t enabled);
int  core_polish_pfx_update_stage_params_locked(core_polish_pfx_t *pfx, uint32_t stage_id,
                                                const bs_polish_pfx_stage_params_t *params);
int  core_polish_pfx_upload_lut3d_locked(core_polish_pfx_t *pfx, uint32_t dim,
                                         const float *rgba_or_rgb_f32, uint32_t is_rgba,
                                         uint32_t *out_lut_id);
int  core_polish_pfx_destroy_lut3d_locked(core_polish_pfx_t *pfx, uint32_t lut_id,
                                          uint64_t retire_serial);

int  core_polish_pfx_plan_frame(core_polish_pfx_t *pfx, uint32_t phase,
                                uint32_t input_space, uint32_t output_space,
                                bs_polish_pfx_exec_plan_t *out_plan);
int  core_polish_pfx_register_stage(core_polish_pfx_t *pfx,
                                    const bs_polish_pfx_stage_desc_t *desc,
                                    uint32_t *out_stage_id);
int  core_polish_pfx_unregister_stage(core_polish_pfx_t *pfx, uint32_t stage_id);
int  core_polish_pfx_set_stage_enabled(core_polish_pfx_t *pfx, uint32_t stage_id, uint32_t enabled);
int  core_polish_pfx_update_stage_params(core_polish_pfx_t *pfx, uint32_t stage_id,
                                         const bs_polish_pfx_stage_params_t *params);
int  core_polish_pfx_upload_lut3d(core_polish_pfx_t *pfx, uint32_t dim,
                                  const float *rgba_or_rgb_f32, uint32_t is_rgba,
                                  uint32_t *out_lut_id);
int  core_polish_pfx_destroy_lut3d(core_polish_pfx_t *pfx, uint32_t lut_id, uint64_t retire_serial);
int  core_polish_pfx_register_custom_point_op(core_polish_pfx_t *pfx,
                                              const char *func_name,
                                              const void *air_bytes, uint32_t air_len,
                                              uint32_t *out_custom_fn_id);
int  core_polish_pfx_execute(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc, uint32_t phase,
                             const bs_polish_pfx_ids_t *tex_ids,
                             const bs_polish_pfx_frame_desc_t *frame);
void core_polish_pfx_get_stats(core_polish_pfx_t *pfx, bs_polish_pfx_stats_t *out_stats);

/* ---- Layer 2b: bs_core_polish_pfx_takeover.c (automatic Bloom/Reduce/MBlur takeovers) ---- */
int core_polish_pfx_execute_takeover(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                     const bs_polish_takeover_ids_t *tex_ids,
                                     const bs_polish_pfx_takeover_desc_t *desc);

/* ---- Layer 2c: bs_core_polish_pfx_config.c (built-in stage cfg, .cube LUT, owner CAS, bypass) ---- */
int      core_polish_pfx_configure_stage(core_polish_pfx_t *pfx, uint32_t kind, uint32_t enabled,
                                         const bs_polish_pfx_stage_params_t *params);
int      core_polish_pfx_load_cube_lut_text(core_polish_pfx_t *pfx, const char *cube_text,
                                            uint32_t byte_len, float strength);
int      core_polish_pfx_set_lut_enabled(core_polish_pfx_t *pfx, uint32_t enabled, float strength);
int      core_polish_pfx_get_cas_state(core_polish_pfx_t *pfx, uint32_t *out_enabled,
                                       float *out_sharpness);
int      core_polish_pfx_set_owner_cas(core_polish_pfx_t *pfx, uint32_t owner_subsys_id,
                                       uint32_t enabled, float sharpness);
void     core_polish_pfx_set_user_bypass(core_polish_pfx_t *pfx, uint32_t bypassed);
uint32_t core_polish_pfx_get_user_bypass(core_polish_pfx_t *pfx);

#endif /* BS_CORE_POLISH_PFX_INTERNAL_H */
