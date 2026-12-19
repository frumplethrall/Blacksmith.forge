/*
 * Blacksmith/forge/contract/bs_forge_polish_contract.h
 * Forge Doorway: forge_polish -> core_polish direct A -> B (Rev 25 Kind 10 [A1]).
 *
 * Pure-C23 const function-pointer table resolving once at boot/create time
 * straight into Core Lane 5 (core_polish) for MetalFX scaler lifecycle, caps,
 * quality/jitter math, and encode-parameter normalization — ZERO Spine hop,
 * ZERO forwarding wrappers, ZERO per-call lookup.
 *
 * Rev 25 [A1] Strict Separation: forge_polish carries lifecycle & config ONLY.
 * GPU execution (fx_encode, pfx_execute, pfx_execute_takeover, pfx_run_alias_selftest)
 * is intentionally ABSENT from this doorway and goes strictly through forge_frame / Anvil
 * op-packets (BS_ANVIL_OP_POLISH_{FX,POSTFX,TAKEOVER}).
 *
 * ZERO Metal, Objective-C, Swift, C++, guest-API, or Core internal headers.
 */
#ifndef BS_FORGE_POLISH_CONTRACT_H
#define BS_FORGE_POLISH_CONTRACT_H

#include "bs_core_abi.h"
#include "bs_abi_handles.h"
#include "bs_abi_polish_types.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_FORGE_POLISH_CONTRACT_ABI_V1 1u
#define BS_FORGE_SERVICE_POLISH_V1      "forge.polish.v1"

struct bs_core_polish;

typedef struct bs_forge_polish_contract_v1 {
    uint32_t size;
    uint32_t abi_version;

    /* Direct A -> B into core_polish (resolved once at boot, zero wrappers, zero fx_encode [A1]) */
    uint32_t (*fx_get_caps)(const struct bs_core_polish *polish);
    bs_fx_id (*fx_create)(struct bs_core_polish *polish, const bs_core_fx_desc_t *desc);
    void     (*fx_destroy)(struct bs_core_polish *polish, bs_fx_id fx_id, uint64_t retire_serial);

    int      (*calc_render_size)(uint32_t out_w, uint32_t out_h, uint32_t quality,
                                 uint32_t *out_render_w, uint32_t *out_render_h);
    uint32_t (*jitter_phase_count)(uint32_t render_w, uint32_t out_w);
    void     (*halton_jitter)(uint32_t frame_index, uint32_t phase_count,
                              float *out_jx, float *out_jy);
    float    (*mip_bias)(uint32_t render_w, uint32_t out_w);
    int      (*normalize_fx_encode)(const bs_core_polish_norm_t *norm,
                                    bs_core_fx_encode_t *io_params);

    /* Direct A -> B Post-FX config, stages, .cube LUT, CAS arbitration, bypass, planner & stats */
    int      (*pfx_plan_heap_lifetimes)(const bs_polish_pfx_heap_req_t *reqs, uint32_t count,
                                        bs_polish_pfx_heap_plan_t *out_plan);
    int      (*pfx_plan_frame)(const struct bs_core_polish *polish, uint32_t phase,
                               uint32_t input_space, uint32_t output_space,
                               bs_polish_pfx_exec_plan_t *out_plan);
    int      (*pfx_register_stage)(struct bs_core_polish *polish,
                                   const bs_polish_pfx_stage_desc_t *desc,
                                   uint32_t *out_stage_id);
    int      (*pfx_unregister_stage)(struct bs_core_polish *polish, uint32_t stage_id);
    int      (*pfx_set_stage_enabled)(struct bs_core_polish *polish, uint32_t stage_id, uint32_t enabled);
    int      (*pfx_update_stage_params)(struct bs_core_polish *polish, uint32_t stage_id,
                                        const bs_polish_pfx_stage_params_t *params);
    int      (*pfx_upload_lut3d)(struct bs_core_polish *polish, uint32_t dim,
                                 const float *rgba_or_rgb_f32, uint32_t is_rgba,
                                 uint32_t *out_lut_id);
    int      (*pfx_destroy_lut3d)(struct bs_core_polish *polish, uint32_t lut_id, uint64_t retire_serial);
    int      (*pfx_register_custom_point_op)(struct bs_core_polish *polish, const char *func_name,
                                             const void *air_bytes, uint32_t air_len,
                                             uint32_t *out_custom_fn_id);
    int      (*pfx_configure_stage)(struct bs_core_polish *polish, uint32_t kind, uint32_t enabled,
                                    const bs_polish_pfx_stage_params_t *params);
    int      (*pfx_load_cube_lut_text)(struct bs_core_polish *polish, const char *cube_text,
                                       uint32_t byte_len, float strength);
    int      (*pfx_set_lut_enabled)(struct bs_core_polish *polish, uint32_t enabled, float strength);
    int      (*pfx_get_cas_state)(const struct bs_core_polish *polish, uint32_t *out_enabled,
                                  float *out_sharpness);
    int      (*pfx_set_owner_cas)(struct bs_core_polish *polish, uint32_t owner_subsys_id,
                                  uint32_t enabled, float sharpness);
    void     (*pfx_set_user_bypass)(struct bs_core_polish *polish, uint32_t bypassed);
    uint32_t (*pfx_get_user_bypass)(const struct bs_core_polish *polish);
    void     (*pfx_get_stats)(const struct bs_core_polish *polish, bs_polish_pfx_stats_t *out_stats);
} bs_forge_polish_contract_v1_t;

/* Boot-published handle + direct const doorway ("forge.polish.v1"). */
typedef struct bs_forge_polish_service_v1 {
    uint32_t                             size;
    uint32_t                             abi_version; /* BS_FORGE_POLISH_CONTRACT_ABI_V1 */
    struct bs_core_polish               *polish;
    const bs_forge_polish_contract_v1_t *vt;
} bs_forge_polish_service_v1_t;

/* Populates `out` at boot/create time with direct core_polish pointers (zero wrappers). Returns 0 on OK. */
int bs_forge_polish_resolve_v1(bs_forge_polish_contract_v1_t *out);

#ifdef __cplusplus
}
#endif

#endif /* BS_FORGE_POLISH_CONTRACT_H */
