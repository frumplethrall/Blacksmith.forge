/*
 * Blacksmith/core/contract/bs_core_polish_contract.h
 * Pure-C23 Core Polish Lane Contract (core_polish, Core Lane 5).
 *
 * Sealed Metal 4 MetalFX Spatial, Temporal, Temporal-Denoised & Frame
 * Interpolation contract (Rev 25 [A1]/[A3]).
 *
 * ZERO Metal, Objective-C, Swift, C++, Forge, Nibbler, or guest-API headers.
 */
#ifndef BS_CORE_POLISH_CONTRACT_H
#define BS_CORE_POLISH_CONTRACT_H

#include "bs_core_abi.h"
#include "bs_abi_handles.h"
#include "bs_abi_polish_types.h"
#include "bs_core_memory_contract.h"
#include "bs_core_command_contract.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_CORE_POLISH_CONTRACT_ABI_V1 1u

typedef struct bs_core_polish bs_core_polish_t;

typedef struct bs_core_polish_fx_ids {
    bs_tex_id color_id;
    bs_tex_id output_id;
    bs_tex_id prev_color_id;
    bs_tex_id depth_id;
    bs_tex_id motion_id;
    bs_tex_id diffuse_albedo_id;
    bs_tex_id specular_albedo_id;
    bs_tex_id normal_id;
    bs_tex_id roughness_id;
} bs_core_polish_fx_ids_t;

typedef struct bs_polish_pfx_ids {
    bs_tex_id src_color_id;
    bs_tex_id dst_color_id;
    bs_tex_id depth_id;
    bs_tex_id motion_id;
} bs_polish_pfx_ids_t;

typedef struct bs_polish_takeover_ids {
    bs_tex_id src_id;    /* BLOOM_BLUR/REDUCE src, or MBLUR scene color */
    bs_tex_id dst_id;    /* Output texture (may equal src_id for in-place) */
    bs_tex_id encode_id; /* MBLUR encoded velocity+speed+depth input */
} bs_polish_takeover_ids_t;

typedef struct bs_core_polish_contract_v1 {
    uint32_t size;
    uint32_t abi_version;

    uint32_t (*fx_get_caps)(const bs_core_polish_t *polish);
    bs_fx_id (*fx_create)(bs_core_polish_t *polish, const bs_core_fx_desc_t *desc);
    void     (*fx_destroy)(bs_core_polish_t *polish, bs_fx_id fx_id, uint64_t retire_serial);
    int      (*fx_encode)(bs_core_polish_t *polish, bs_core_cmd_enc_t *enc, bs_fx_id fx_id,
                          const bs_core_polish_fx_ids_t *tex_ids,
                          const bs_core_fx_encode_t *params);

    /* Stateless MetalFX quality / jitter / normalization helpers (direct A -> B for forge_polish) */
    int      (*calc_render_size)(uint32_t out_w, uint32_t out_h, uint32_t quality,
                                 uint32_t *out_render_w, uint32_t *out_render_h);
    uint32_t (*jitter_phase_count)(uint32_t render_w, uint32_t out_w);
    void     (*halton_jitter)(uint32_t frame_index, uint32_t phase_count,
                              float *out_jx, float *out_jy);
    float    (*mip_bias)(uint32_t render_w, uint32_t out_w);
    int      (*normalize_fx_encode)(const bs_core_polish_norm_t *norm,
                                    bs_core_fx_encode_t *io_params);

    /* Post-FX lifecycle, config, .cube LUT, owner CAS, bypass, planner & stats (direct A -> B for forge_polish) */
    int      (*pfx_plan_heap_lifetimes)(const bs_polish_pfx_heap_req_t *reqs, uint32_t count,
                                        bs_polish_pfx_heap_plan_t *out_plan);
    int      (*pfx_plan_frame)(const bs_core_polish_t *polish, uint32_t phase,
                               uint32_t input_space, uint32_t output_space,
                               bs_polish_pfx_exec_plan_t *out_plan);
    int      (*pfx_register_stage)(bs_core_polish_t *polish,
                                   const bs_polish_pfx_stage_desc_t *desc,
                                   uint32_t *out_stage_id);
    int      (*pfx_unregister_stage)(bs_core_polish_t *polish, uint32_t stage_id);
    int      (*pfx_set_stage_enabled)(bs_core_polish_t *polish, uint32_t stage_id, uint32_t enabled);
    int      (*pfx_update_stage_params)(bs_core_polish_t *polish, uint32_t stage_id,
                                        const bs_polish_pfx_stage_params_t *params);
    int      (*pfx_upload_lut3d)(bs_core_polish_t *polish, uint32_t dim,
                                 const float *rgba_or_rgb_f32, uint32_t is_rgba,
                                 uint32_t *out_lut_id);
    int      (*pfx_destroy_lut3d)(bs_core_polish_t *polish, uint32_t lut_id, uint64_t retire_serial);
    int      (*pfx_register_custom_point_op)(bs_core_polish_t *polish, const char *func_name,
                                             const void *air_bytes, uint32_t air_len,
                                             uint32_t *out_custom_fn_id);
    int      (*pfx_configure_stage)(bs_core_polish_t *polish, uint32_t kind, uint32_t enabled,
                                    const bs_polish_pfx_stage_params_t *params);
    int      (*pfx_load_cube_lut_text)(bs_core_polish_t *polish, const char *cube_text,
                                       uint32_t byte_len, float strength);
    int      (*pfx_set_lut_enabled)(bs_core_polish_t *polish, uint32_t enabled, float strength);
    int      (*pfx_get_cas_state)(const bs_core_polish_t *polish, uint32_t *out_enabled,
                                  float *out_sharpness);
    int      (*pfx_set_owner_cas)(bs_core_polish_t *polish, uint32_t owner_subsys_id,
                                  uint32_t enabled, float sharpness);
    void     (*pfx_set_user_bypass)(bs_core_polish_t *polish, uint32_t bypassed);
    uint32_t (*pfx_get_user_bypass)(const bs_core_polish_t *polish);
    void     (*pfx_get_stats)(const bs_core_polish_t *polish, bs_polish_pfx_stats_t *out_stats);

    /* Anvil-only GPU execution entry points (NEVER exposed on forge_polish [A1]) */
    int      (*pfx_execute)(bs_core_polish_t *polish, bs_core_cmd_enc_t *enc, uint32_t phase,
                            const bs_polish_pfx_ids_t *tex_ids,
                            const bs_polish_pfx_frame_desc_t *frame);
    int      (*pfx_execute_takeover)(bs_core_polish_t *polish, bs_core_cmd_enc_t *enc,
                                     const bs_polish_takeover_ids_t *tex_ids,
                                     const bs_polish_pfx_takeover_desc_t *desc);
    int      (*pfx_run_alias_selftest)(bs_core_polish_t *polish, bs_core_cmd_enc_t *enc,
                                       bs_tex_id out_a_id, bs_tex_id out_b_id,
                                       uint32_t width, uint32_t height);
} bs_core_polish_contract_v1_t;

const bs_core_polish_contract_v1_t *bs_core_polish_get_contract_v1(void);

#ifdef __cplusplus
}
#endif

#endif /* BS_CORE_POLISH_CONTRACT_H */
