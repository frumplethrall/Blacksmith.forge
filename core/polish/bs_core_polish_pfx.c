/*
 * Blacksmith/core/polish/bs_core_polish_pfx.c
 * Layer 2a (Core Lane 5): Pure-C23 Two-Lane Post-Processing Engine over Option A handles.
 * Lifecycle, stage registry, color-space/FrameGen phase FSM, Option A UMA 3D LUTs,
 * custom point-ops, Lane 1 specialized compute & TBDR tile execution, and stats.
 *
 * All functions strictly <= 100L (Gate A23). ZERO ObjC, ZERO Metal headers,
 * ZERO bs_core_t, ZERO bs_mem.h, ZERO bs_anvil.h, ZERO F-OS symbols, ZERO raw libc mem.
 */
#include "bs_core_polish_pfx_internal.h"

#include <stdio.h>
#include <string.h>

static void pfx_set_spec_bool(bs_core_spec_const_t *sc, uint32_t idx, uint32_t val) {
    (void)bs_mem_zero(NULL, sc, sizeof(*sc));
    sc->index    = idx;
    sc->type     = BS_CORE_SPEC_BOOL;
    sc->value[0] = val ? 1u : 0u;
}

static void pfx_set_spec_u32(bs_core_spec_const_t *sc, uint32_t idx, uint32_t val) {
    (void)bs_mem_zero(NULL, sc, sizeof(*sc));
    sc->index = idx;
    sc->type  = BS_CORE_SPEC_UINT32;
    (void)bs_mem_copy(NULL, sc->value, sizeof(sc->value), &val, sizeof(val));
}

core_polish_pfx_t *core_polish_pfx_create(bs_core_sync_t *sync, bs_core_res_t *res,
                                          bs_core_shader_t *shader, bs_nibbler_t *nibbler) {
    if (!sync || !res || !shader) return NULL;
    core_polish_pfx_t *pfx = (core_polish_pfx_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*pfx));
    if (!pfx) return NULL;
    pfx->sync               = sync;
    pfx->sync_vt            = bs_core_sync_get_contract_v1();
    pfx->res                = res;
    pfx->mem_vt             = bs_core_memory_get_contract_v1();
    pfx->res_vt             = bs_core_resource_get_contract_v1();
    pfx->shader             = shader;
    pfx->sh_vt              = bs_core_shader_get_contract_v1();
    pfx->cmd_vt             = bs_core_cmd_get_contract_v1();
    pfx->nibbler            = nibbler;
    pfx->lock               = (bs_lock_t)BS_LOCK_INIT;
    pfx->cfg_lut_strength   = 1.0f;
    pfx->cas_sharpness      = 0.5f;
    pfx->cas_user_sharpness = 0.5f;
    return pfx;
}

static void pfx_destroy_cpso(core_polish_pfx_t *pfx, bs_cpso_id *id_ptr) {
    if (BS_CPSO_ID_IS_VALID(*id_ptr)) {
        pfx->sh_vt->destroy_cpso(pfx->shader, *id_ptr, 0ull);
        id_ptr->raw = 0ull;
    }
}

static void pfx_destroy_lib(core_polish_pfx_t *pfx, bs_lib_id *id_ptr) {
    if (BS_LIB_ID_IS_VALID(*id_ptr)) {
        pfx->sh_vt->destroy_lib(pfx->shader, *id_ptr, 0ull);
        id_ptr->raw = 0ull;
    }
}

static void pfx_destroy_shader_resources(core_polish_pfx_t *pfx) {
    pfx_destroy_cpso(pfx, &pfx->cpso_fill);
    pfx_destroy_cpso(pfx, &pfx->cpso_copy);
    pfx_destroy_lib(pfx, &pfx->lib_util);
    pfx_destroy_cpso(pfx, &pfx->cpso_bloom_spd);
    pfx_destroy_cpso(pfx, &pfx->cpso_bloom_up);
    pfx_destroy_cpso(pfx, &pfx->cpso_smaa_edge);
    pfx_destroy_cpso(pfx, &pfx->cpso_smaa_blend);
    pfx_destroy_cpso(pfx, &pfx->cpso_mb_tilemax);
    pfx_destroy_cpso(pfx, &pfx->cpso_mb_nmax);
    pfx_destroy_cpso(pfx, &pfx->cpso_mb_gather);
    pfx_destroy_lib(pfx, &pfx->lib_lane2);
    pfx_destroy_cpso(pfx, &pfx->cpso_pyr_down);
    pfx_destroy_cpso(pfx, &pfx->cpso_pyr_blur);
    pfx_destroy_cpso(pfx, &pfx->cpso_pyr_reduce);
    pfx_destroy_lib(pfx, &pfx->lib_pyr);
    for (uint32_t i = 0u; i < PFX_LANE1_CPSO_CACHE; i++) {
        if (BS_VFT_ID_IS_VALID(pfx->lane1_cpso[i].vft_id)) {
            pfx->sh_vt->destroy_vft(pfx->shader, pfx->lane1_cpso[i].vft_id, 0ull);
            pfx->lane1_cpso[i].vft_id.raw = 0ull;
        }
        pfx_destroy_cpso(pfx, &pfx->lane1_cpso[i].cpso_id);
    }
    for (uint32_t i = 0u; i < PFX_LANE1_TPSO_CACHE; i++) {
        if (BS_TILE_PSO_ID_IS_VALID(pfx->lane1_tpso[i].tpso_id)) {
            pfx->sh_vt->destroy_tile_pso(pfx->shader, pfx->lane1_tpso[i].tpso_id, 0ull);
        }
    }
    for (uint32_t i = 0u; i < PFX_RPSO_MBLUR_CAP; i++) {
        if (BS_PSO_ID_IS_VALID(pfx->mb_rpso[i].rpso_id)) {
            pfx->sh_vt->destroy_pso(pfx->shader, pfx->mb_rpso[i].rpso_id, 0ull);
        }
    }
    pfx_destroy_lib(pfx, &pfx->lib_lane1);
    for (uint32_t i = 0u; i < BS_POLISH_PFX_MAX_CUSTOM_FNS; i++) {
        if (BS_BIN_FUNC_ID_IS_VALID(pfx->custom_fns[i].bin_func_id)) {
            pfx->sh_vt->destroy_bin_func(pfx->shader, pfx->custom_fns[i].bin_func_id, 0ull);
            pfx->custom_fns[i].bin_func_id.raw = 0ull;
        }
        pfx_destroy_lib(pfx, &pfx->custom_fns[i].lib_id);
        pfx->custom_fns[i].in_use = 0u;
    }
}

void core_polish_pfx_destroy(core_polish_pfx_t *pfx) {
    if (!pfx) return;
    for (uint32_t i = 0u; i < PFX_MAX_LUTS; i++) {
        if (pfx->luts[i].in_use && BS_BUF_ID_IS_VALID(pfx->luts[i].buf_id)) {
            pfx->mem_vt->destroy_buf(pfx->res, pfx->luts[i].buf_id, 0ull);
            pfx->luts[i].in_use = 0u;
        }
    }
    core_polish_pfx_destroy_all_placed(pfx, 0ull);
    if (BS_HEAP_ID_IS_VALID(pfx->heap_id)) {
        pfx->mem_vt->destroy_heap(pfx->res, pfx->heap_id, 0ull);
        pfx->heap_id.raw = 0ull;
    }
    if (BS_SMP_ID_IS_VALID(pfx->smp_linear)) {
        pfx->res_vt->destroy_smp(pfx->res, pfx->smp_linear, 0ull);
        pfx->smp_linear.raw = 0ull;
    }
    pfx_destroy_shader_resources(pfx);
    bs_mem_host_free(NULL, pfx);
}

/* ============================================================================
 * Stage Management & Color-Space / FrameGen Phase FSM
 * ============================================================================ */

static int pfx_stage_valid_kind(uint32_t kind) {
    return kind == BS_POLISH_PFX_STAGE_BLOOM   || kind == BS_POLISH_PFX_STAGE_SMAA    ||
           kind == BS_POLISH_PFX_STAGE_MBLUR   || kind == BS_POLISH_PFX_STAGE_CAS     ||
           kind == BS_POLISH_PFX_STAGE_TONEMAP || kind == BS_POLISH_PFX_STAGE_LUT3D   ||
           kind == BS_POLISH_PFX_STAGE_SDR_EDR || kind == BS_POLISH_PFX_STAGE_FINISH  ||
           kind == BS_POLISH_PFX_STAGE_CUSTOM;
}

static int pfx_stage_belongs_to_phase(uint32_t kind, uint32_t phase) {
    if (phase == BS_POLISH_PFX_PHASE_COMBINED) return 1;
    int is_display_op = (kind == BS_POLISH_PFX_STAGE_LUT3D   ||
                         kind == BS_POLISH_PFX_STAGE_SDR_EDR ||
                         kind == BS_POLISH_PFX_STAGE_FINISH  ||
                         kind == BS_POLISH_PFX_STAGE_CUSTOM);
    if (phase == BS_POLISH_PFX_PHASE_PRE_FRAMEGEN)  return !is_display_op;
    if (phase == BS_POLISH_PFX_PHASE_POST_FRAMEGEN) return is_display_op;
    return 0;
}

static const pfx_stage_slot_t *pfx_find_stage(const core_polish_pfx_t *pfx,
                                              uint32_t kind, uint32_t phase) {
    const pfx_stage_slot_t *best = NULL;
    for (uint32_t i = 0u; i < BS_POLISH_PFX_MAX_STAGES; i++) {
        const pfx_stage_slot_t *st = &pfx->stages[i];
        if (!st->in_use || !st->enabled || st->kind != kind) continue;
        if (!pfx_stage_belongs_to_phase(st->kind, phase)) continue;
        if (!best || st->priority < best->priority) best = st;
    }
    return best;
}

int core_polish_pfx_register_stage_locked(core_polish_pfx_t *pfx,
                                          const bs_polish_pfx_stage_desc_t *desc,
                                          uint32_t *out_stage_id) {
    if (!pfx || !desc || !out_stage_id || !pfx_stage_valid_kind(desc->kind)) {
        return BS_CORE_ERR_INVALID;
    }
    for (uint32_t i = 0u; i < BS_POLISH_PFX_MAX_STAGES; i++) {
        if (!pfx->stages[i].in_use) {
            pfx->stages[i].in_use       = 1u;
            pfx->stages[i].enabled      = desc->enabled ? 1u : 0u;
            pfx->stages[i].kind         = desc->kind;
            pfx->stages[i].priority     = desc->priority;
            pfx->stages[i].owner_subsys = desc->owner_subsys;
            pfx->stages[i].params       = desc->params;
            *out_stage_id = i + 1u;
            if (pfx->stages[i].enabled) pfx->stats.active_stages++;
            return BS_CORE_OK;
        }
    }
    bs_nibbler_fault(pfx->nibbler, "core.polish", BS_NIB_LEVEL_ERROR, "pfx_cap_full", __func__,
                     desc->kind, desc->owner_subsys, BS_NIB_FMT_U32,
                     "max_stages", BS_POLISH_PFX_MAX_STAGES);
    return BS_CORE_ERR_INVALID;
}

int core_polish_pfx_set_stage_enabled_locked(core_polish_pfx_t *pfx, uint32_t stage_id,
                                             uint32_t enabled) {
    if (!pfx || stage_id == 0u || stage_id > BS_POLISH_PFX_MAX_STAGES) return BS_CORE_ERR_INVALID;
    pfx_stage_slot_t *st = &pfx->stages[stage_id - 1u];
    if (!st->in_use) return BS_CORE_ERR_INVALID;
    uint8_t en = enabled ? 1u : 0u;
    if (st->enabled != en) {
        if (en) pfx->stats.active_stages++;
        else if (pfx->stats.active_stages > 0u) pfx->stats.active_stages--;
        st->enabled = en;
    }
    return BS_CORE_OK;
}

int core_polish_pfx_update_stage_params_locked(core_polish_pfx_t *pfx, uint32_t stage_id,
                                               const bs_polish_pfx_stage_params_t *params) {
    if (!pfx || !params || stage_id == 0u || stage_id > BS_POLISH_PFX_MAX_STAGES) {
        return BS_CORE_ERR_INVALID;
    }
    pfx_stage_slot_t *st = &pfx->stages[stage_id - 1u];
    if (!st->in_use) return BS_CORE_ERR_INVALID;
    st->params = *params;
    return BS_CORE_OK;
}

int core_polish_pfx_register_stage(core_polish_pfx_t *pfx,
                                   const bs_polish_pfx_stage_desc_t *desc,
                                   uint32_t *out_stage_id) {
    if (!pfx) return BS_CORE_ERR_INVALID;
    bs_lock_lock(&pfx->lock);
    int rc = core_polish_pfx_register_stage_locked(pfx, desc, out_stage_id);
    bs_lock_unlock(&pfx->lock);
    return rc;
}

int core_polish_pfx_unregister_stage(core_polish_pfx_t *pfx, uint32_t stage_id) {
    if (!pfx || stage_id == 0u || stage_id > BS_POLISH_PFX_MAX_STAGES) return BS_CORE_ERR_INVALID;
    bs_lock_lock(&pfx->lock);
    pfx_stage_slot_t *st = &pfx->stages[stage_id - 1u];
    if (!st->in_use) { bs_lock_unlock(&pfx->lock); return BS_CORE_ERR_INVALID; }
    if (st->enabled && pfx->stats.active_stages > 0u) pfx->stats.active_stages--;
    (void)bs_mem_zero(NULL, st, sizeof(*st));
    for (uint32_t i = 0u; i < PFX_BUILTIN_COUNT; i++) {
        if (pfx->builtin_stages[i] == stage_id) pfx->builtin_stages[i] = 0u;
    }
    bs_lock_unlock(&pfx->lock);
    return BS_CORE_OK;
}

int core_polish_pfx_set_stage_enabled(core_polish_pfx_t *pfx, uint32_t stage_id, uint32_t enabled) {
    if (!pfx) return BS_CORE_ERR_INVALID;
    bs_lock_lock(&pfx->lock);
    int rc = core_polish_pfx_set_stage_enabled_locked(pfx, stage_id, enabled);
    bs_lock_unlock(&pfx->lock);
    return rc;
}

int core_polish_pfx_update_stage_params(core_polish_pfx_t *pfx, uint32_t stage_id,
                                        const bs_polish_pfx_stage_params_t *params) {
    if (!pfx) return BS_CORE_ERR_INVALID;
    bs_lock_lock(&pfx->lock);
    int rc = core_polish_pfx_update_stage_params_locked(pfx, stage_id, params);
    bs_lock_unlock(&pfx->lock);
    return rc;
}

static int pfx_plan_frame_locked(const core_polish_pfx_t *pfx, uint32_t phase,
                                 uint32_t input_space, uint32_t output_space,
                                 bs_polish_pfx_exec_plan_t *out_plan) {
    if (!pfx || !out_plan || phase > BS_POLISH_PFX_PHASE_POST_FRAMEGEN ||
        input_space > BS_POLISH_PFX_SPACE_HDR10_PQ ||
        output_space > BS_POLISH_PFX_SPACE_HDR10_PQ) {
        return BS_CORE_ERR_INVALID;
    }
    (void)bs_mem_zero(NULL, out_plan, sizeof(*out_plan));
    out_plan->phase        = phase;
    out_plan->input_space  = input_space;
    out_plan->output_space = output_space;

    uint32_t mask = 0u;
    for (uint32_t i = 0u; i < BS_POLISH_PFX_MAX_STAGES; i++) {
        const pfx_stage_slot_t *st = &pfx->stages[i];
        if (!st->in_use || !st->enabled) continue;
        if (!pfx_stage_belongs_to_phase(st->kind, phase)) continue;
        if (st->kind < 32u) mask |= (1u << st->kind);
    }
    out_plan->active_stage_mask = mask;
    if (mask == 0u && input_space == output_space) {
        out_plan->is_noop = 1u;
        return BS_CORE_OK;
    }

    int has_bloom   = (mask & (1u << BS_POLISH_PFX_STAGE_BLOOM))   != 0u;
    int has_smaa    = (mask & (1u << BS_POLISH_PFX_STAGE_SMAA))    != 0u;
    int has_mblur   = (mask & (1u << BS_POLISH_PFX_STAGE_MBLUR))   != 0u;
    int has_cas     = (mask & (1u << BS_POLISH_PFX_STAGE_CAS))     != 0u;
    int has_tonemap = (mask & (1u << BS_POLISH_PFX_STAGE_TONEMAP)) != 0u;
    int has_lut3d   = (mask & (1u << BS_POLISH_PFX_STAGE_LUT3D))   != 0u;
    int has_edr     = (mask & (1u << BS_POLISH_PFX_STAGE_SDR_EDR)) != 0u;
    int has_finish  = (mask & (1u << BS_POLISH_PFX_STAGE_FINISH))  != 0u;
    int has_custom  = (mask & (1u << BS_POLISH_PFX_STAGE_CUSTOM))  != 0u;

    out_plan->halo_radius       = (uint32_t)(has_smaa ? 1u : 0u) + (uint32_t)(has_cas ? 1u : 0u);
    out_plan->needs_lane2       = (has_bloom || has_smaa || has_mblur) ? 1u : 0u;
    out_plan->mblur_in_lane2    = (has_mblur && (has_smaa || has_cas)) ? 1u : 0u;
    out_plan->tile_fast_path_ok = (!out_plan->needs_lane2 && out_plan->halo_radius == 0u &&
                                   !has_custom) ? 1u : 0u;

    uint32_t spec = ((input_space & 3u) << 12) | ((output_space & 3u) << 14);
    if (has_bloom)                              spec |= (1u << 0);
    if (has_mblur && !out_plan->mblur_in_lane2) spec |= (1u << 1);
    if (has_tonemap)                            spec |= (1u << 2);
    if (has_smaa)                               spec |= (1u << 3);
    if (has_cas)                                spec |= (1u << 4);
    if (has_lut3d)                              spec |= (1u << 5);
    if (has_edr)                                spec |= (1u << 6);
    if (has_finish)                             spec |= (1u << 7);
    if (has_custom)                             spec |= (1u << 8);
    out_plan->spec_mask = spec;
    return BS_CORE_OK;
}

int core_polish_pfx_plan_frame(core_polish_pfx_t *pfx, uint32_t phase,
                               uint32_t input_space, uint32_t output_space,
                               bs_polish_pfx_exec_plan_t *out_plan) {
    if (!pfx) return BS_CORE_ERR_INVALID;
    bs_lock_lock(&pfx->lock);
    int rc = pfx_plan_frame_locked(pfx, phase, input_space, output_space, out_plan);
    bs_lock_unlock(&pfx->lock);
    return rc;
}

/* ============================================================================
 * 3D LUT Management (Option A UMA Buffers via core_memory_contract)
 * ============================================================================ */

int core_polish_pfx_upload_lut3d_locked(core_polish_pfx_t *pfx, uint32_t dim,
                                        const float *rgba_or_rgb_f32, uint32_t is_rgba,
                                        uint32_t *out_lut_id) {
    if (!pfx || !rgba_or_rgb_f32 || !out_lut_id || dim < 2u || dim > 65u) {
        return BS_CORE_ERR_INVALID;
    }
    uint32_t slot_idx = PFX_MAX_LUTS;
    for (uint32_t i = 0u; i < PFX_MAX_LUTS; i++) {
        if (!pfx->luts[i].in_use) { slot_idx = i; break; }
    }
    if (slot_idx >= PFX_MAX_LUTS) {
        bs_nibbler_fault(pfx->nibbler, "core.polish", BS_NIB_LEVEL_ERROR, "pfx_cap_full", __func__,
                         dim, slot_idx, BS_NIB_FMT_U32, "max_luts", PFX_MAX_LUTS);
        return BS_CORE_ERR_INVALID;
    }

    uint64_t texels    = (uint64_t)dim * (uint64_t)dim * (uint64_t)dim;
    uint64_t init_sz   = texels * 16ull;
    uint64_t byte_size = core_polish_pfx_align_up(init_sz, 256ull);
    const void *init_p = rgba_or_rgb_f32;
    float *tmp_rgba    = NULL;
    if (!is_rgba) {
        tmp_rgba = (float *)bs_mem_host_alloc(NULL, init_sz, 16u);
        if (!tmp_rgba) return BS_CORE_ERR_DEVICE;
        for (uint64_t t = 0ull; t < texels; t++) {
            tmp_rgba[t * 4ull + 0ull] = rgba_or_rgb_f32[t * 3ull + 0ull];
            tmp_rgba[t * 4ull + 1ull] = rgba_or_rgb_f32[t * 3ull + 1ull];
            tmp_rgba[t * 4ull + 2ull] = rgba_or_rgb_f32[t * 3ull + 2ull];
            tmp_rgba[t * 4ull + 3ull] = 1.0f;
        }
        init_p = tmp_rgba;
    }
    bs_buf_id bid = pfx->mem_vt->create_buf(pfx->res, byte_size, init_p, (uint32_t)init_sz);
    bs_mem_host_free(NULL, tmp_rgba);
    if (!BS_BUF_ID_IS_VALID(bid)) {
        bs_nibbler_fault(pfx->nibbler, "core.polish", BS_NIB_LEVEL_ERROR, "pfx_mem_fail", __func__,
                         dim, slot_idx, BS_NIB_FMT_U32, "step", 1u);
        return BS_CORE_ERR_DEVICE;
    }
    pfx->luts[slot_idx].in_use = 1u;
    pfx->luts[slot_idx].dim    = dim;
    pfx->luts[slot_idx].buf_id = bid;
    *out_lut_id                = slot_idx + 1u;
    return BS_CORE_OK;
}

int core_polish_pfx_destroy_lut3d_locked(core_polish_pfx_t *pfx, uint32_t lut_id,
                                         uint64_t retire_serial) {
    if (!pfx || lut_id == 0u || lut_id > PFX_MAX_LUTS) return BS_CORE_ERR_INVALID;
    pfx_lut_slot_t *ls = &pfx->luts[lut_id - 1u];
    if (!ls->in_use) return BS_CORE_ERR_INVALID;
    if (BS_BUF_ID_IS_VALID(ls->buf_id)) {
        pfx->mem_vt->destroy_buf(pfx->res, ls->buf_id, retire_serial);
    }
    (void)bs_mem_zero(NULL, ls, sizeof(*ls));
    if (pfx->cfg_lut_id == lut_id) {
        pfx->cfg_lut_id = 0u;
        if (pfx->builtin_stages[1] != 0u) {
            (void)core_polish_pfx_set_stage_enabled_locked(pfx, pfx->builtin_stages[1], 0u);
        }
    }
    return BS_CORE_OK;
}

int core_polish_pfx_upload_lut3d(core_polish_pfx_t *pfx, uint32_t dim,
                                 const float *rgba_or_rgb_f32, uint32_t is_rgba,
                                 uint32_t *out_lut_id) {
    if (!pfx) return BS_CORE_ERR_INVALID;
    bs_lock_lock(&pfx->lock);
    int rc = core_polish_pfx_upload_lut3d_locked(pfx, dim, rgba_or_rgb_f32, is_rgba, out_lut_id);
    bs_lock_unlock(&pfx->lock);
    return rc;
}

int core_polish_pfx_destroy_lut3d(core_polish_pfx_t *pfx, uint32_t lut_id, uint64_t retire_serial) {
    if (!pfx) return BS_CORE_ERR_INVALID;
    bs_lock_lock(&pfx->lock);
    int rc = core_polish_pfx_destroy_lut3d_locked(pfx, lut_id, retire_serial);
    bs_lock_unlock(&pfx->lock);
    return rc;
}

int core_polish_pfx_register_custom_point_op(core_polish_pfx_t *pfx,
                                             const char *func_name,
                                             const void *air_bytes, uint32_t air_len,
                                             uint32_t *out_custom_fn_id) {
    if (!pfx || !pfx->shader || !pfx->sh_vt || !pfx->sh_vt->compile_bin_func ||
        !func_name || !func_name[0] || !air_bytes || air_len < 4u || !out_custom_fn_id) {
        return BS_CORE_ERR_INVALID;
    }
    const uint8_t *magic = (const uint8_t *)air_bytes;
    if (magic[0] != 'M' || magic[1] != 'T' || magic[2] != 'L' || magic[3] != 'B') {
        return BS_CORE_ERR_INVALID;
    }
    bs_lock_lock(&pfx->lock);
    uint32_t slot = BS_POLISH_PFX_MAX_CUSTOM_FNS;
    for (uint32_t i = 0u; i < BS_POLISH_PFX_MAX_CUSTOM_FNS; i++) {
        if (!pfx->custom_fns[i].in_use) { slot = i; break; }
    }
    if (slot >= BS_POLISH_PFX_MAX_CUSTOM_FNS) {
        bs_lock_unlock(&pfx->lock);
        bs_nibbler_fault(pfx->nibbler, "core.polish", BS_NIB_LEVEL_ERROR, "pfx_cap_full", __func__,
                         0u, 0u, BS_NIB_FMT_U32, "max_fns", BS_POLISH_PFX_MAX_CUSTOM_FNS);
        return BS_CORE_ERR_INVALID;
    }
    bs_lib_id lib = pfx->sh_vt->submit_lib(pfx->shader, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                           air_bytes, air_len);
    if (!BS_LIB_ID_IS_VALID(lib)) {
        bs_lock_unlock(&pfx->lock);
        return BS_CORE_ERR_DEVICE;
    }
    pfx->sh_vt->flush_compiles(pfx->shader);
    bs_core_binary_func_desc_t bfd;
    (void)bs_mem_zero(NULL, &bfd, sizeof(bfd));
    bfd.options = BS_CORE_BINFUNC_PIPELINE_INDEPENDENT;
    snprintf(bfd.entry, sizeof(bfd.entry), "%s", func_name);
    snprintf(bfd.bin_name, sizeof(bfd.bin_name), "%s", func_name);
    bs_bin_func_id bf = pfx->sh_vt->compile_bin_func(pfx->shader, lib, &bfd, NULL, 0u);
    if (!BS_BIN_FUNC_ID_IS_VALID(bf)) {
        pfx->sh_vt->destroy_lib(pfx->shader, lib, 0ull);
        bs_lock_unlock(&pfx->lock);
        bs_nibbler_fault(pfx->nibbler, "core.polish", BS_NIB_LEVEL_ERROR, "pfx_core_fail", __func__,
                         slot, air_len, BS_NIB_FMT_U32, "step", 7u);
        return BS_CORE_ERR_DEVICE;
    }
    pfx->custom_fns[slot].in_use      = 1u;
    pfx->custom_fns[slot].lib_id      = lib;
    pfx->custom_fns[slot].bin_func_id = bf;
    snprintf(pfx->custom_fns[slot].name, sizeof(pfx->custom_fns[slot].name), "%s", func_name);
    *out_custom_fn_id = slot + 1u;
    bs_lock_unlock(&pfx->lock);
    return BS_CORE_OK;
}

/* ============================================================================
 * Lane 1 AOT AIR Pipeline & Uniform Packing (Specialized Compute + VFT + TBDR Tile)
 * ============================================================================ */

static int pfx_ensure_lane1_library(core_polish_pfx_t *pfx, bs_lib_id *out_lib) {
    if (BS_LIB_ID_IS_VALID(pfx->lib_lane1)) {
        *out_lib = pfx->lib_lane1;
        return BS_CORE_OK;
    }
    bs_lib_id lib = pfx->sh_vt->submit_lib(pfx->shader, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                           core_polish_pfx_lane1_air_bytes(),
                                           core_polish_pfx_lane1_air_len());
    if (!BS_LIB_ID_IS_VALID(lib)) return BS_CORE_ERR_DEVICE;
    pfx->sh_vt->flush_compiles(pfx->shader);
    pfx->lib_lane1 = lib;
    *out_lib       = lib;
    return BS_CORE_OK;
}

static int pfx_build_lane1_custom_cpso(core_polish_pfx_t *pfx, const pfx_custom_fn_t *cf,
                                       const bs_core_compute_pso_desc_t *cd,
                                       const bs_core_spec_const_t *sc, uint32_t sc_cnt,
                                       bs_lib_id lib, bs_cpso_id *out_cpso, bs_vft_id *out_vft) {
    if (!pfx->sh_vt->create_linked_cpso || !pfx->sh_vt->create_vft) return BS_CORE_ERR_INVALID;
    bs_core_linked_compute_pso_desc_t lcpd;
    (void)bs_mem_zero(NULL, &lcpd, sizeof(lcpd));
    lcpd.pso                    = *cd;
    lcpd.bin_count              = 1u;
    lcpd.max_call_stack_depth   = 1u;
    lcpd.support_binary_linking = 1u;
    lcpd.spec_consts            = sc;
    lcpd.spec_const_count       = sc_cnt;
    bs_cpso_id cid = pfx->sh_vt->create_linked_cpso(pfx->shader, &lcpd, lib, NULL, 0u,
                                                    &cf->bin_func_id, 1u);
    if (!BS_CPSO_ID_IS_VALID(cid)) return BS_CORE_ERR_DEVICE;
    bs_core_vis_func_table_desc_t vfd;
    (void)bs_mem_zero(NULL, &vfd, sizeof(vfd));
    vfd.is_compute = 1u;
    vfd.func_count = 1u;
    bs_vft_id vid = pfx->sh_vt->create_vft(pfx->shader, &vfd, (bs_pso_id){ 0ull }, cid,
                                           &cf->bin_func_id, 1u);
    if (!BS_VFT_ID_IS_VALID(vid)) {
        pfx->sh_vt->destroy_cpso(pfx->shader, cid, 0ull);
        return BS_CORE_ERR_DEVICE;
    }
    *out_cpso = cid;
    *out_vft  = vid;
    return BS_CORE_OK;
}

static int pfx_get_or_build_lane1_cpso(core_polish_pfx_t *pfx, uint32_t custom_fn_id,
                                       const bs_polish_pfx_exec_plan_t *plan,
                                       bs_cpso_id *out_cpso, bs_vft_id *out_vft) {
    for (uint32_t i = 0u; i < PFX_LANE1_CPSO_CACHE; i++) {
        const pfx_lane1_cpso_entry_t *e = &pfx->lane1_cpso[i];
        if (e->valid && e->custom_fn_id == custom_fn_id &&
            e->spec_mask == plan->spec_mask && e->halo_radius == plan->halo_radius) {
            *out_cpso = e->cpso_id;
            *out_vft  = e->vft_id;
            return BS_CORE_OK;
        }
    }
    bs_lib_id lib = { 0ull };
    int rc = pfx_ensure_lane1_library(pfx, &lib);
    if (rc != BS_CORE_OK) return rc;

    bs_core_compute_pso_desc_t cd;
    (void)bs_mem_zero(NULL, &cd, sizeof(cd));
    cd.wg_x = 16u; cd.wg_y = 16u; cd.wg_z = 1u;
    snprintf(cd.cs_entry, sizeof(cd.cs_entry), "pfx_lane1_fused");

    bs_core_spec_const_t sc[12];
    for (uint32_t b = 0u; b < 8u; b++) pfx_set_spec_bool(&sc[b], b, (plan->spec_mask >> b) & 1u);
    pfx_set_spec_u32(&sc[8],  8u, plan->input_space);
    pfx_set_spec_u32(&sc[9],  9u, plan->output_space);
    pfx_set_spec_u32(&sc[10], 10u, plan->halo_radius);
    pfx_set_spec_bool(&sc[11], 11u, (custom_fn_id != 0u) ? 1u : 0u);

    bs_cpso_id cid = { 0ull };
    bs_vft_id  vid = { 0ull };
    if (custom_fn_id == 0u) {
        cid = pfx->sh_vt->submit_cpso(pfx->shader, &cd, lib, sc, 12u);
        if (!BS_CPSO_ID_IS_VALID(cid)) {
            bs_nibbler_fault(pfx->nibbler, "core.polish", BS_NIB_LEVEL_ERROR, "pfx_core_fail", __func__,
                             custom_fn_id, plan->halo_radius, BS_NIB_FMT_HEX,
                             "spec_mask", plan->spec_mask);
            return BS_CORE_ERR_DEVICE;
        }
        pfx->sh_vt->flush_compiles(pfx->shader);
    } else {
        if (custom_fn_id > BS_POLISH_PFX_MAX_CUSTOM_FNS) return BS_CORE_ERR_INVALID;
        const pfx_custom_fn_t *cf = &pfx->custom_fns[custom_fn_id - 1u];
        if (!cf->in_use || !BS_BIN_FUNC_ID_IS_VALID(cf->bin_func_id)) return BS_CORE_ERR_INVALID;
        rc = pfx_build_lane1_custom_cpso(pfx, cf, &cd, sc, 12u, lib, &cid, &vid);
        if (rc != BS_CORE_OK) {
            bs_nibbler_fault(pfx->nibbler, "core.polish", BS_NIB_LEVEL_ERROR, "pfx_core_fail", __func__,
                             custom_fn_id, plan->halo_radius, BS_NIB_FMT_HEX,
                             "spec_mask", plan->spec_mask);
            return rc;
        }
    }

    uint32_t idx = pfx->lane1_cpso_next % PFX_LANE1_CPSO_CACHE;
    pfx->lane1_cpso_next++;
    pfx_lane1_cpso_entry_t *e = &pfx->lane1_cpso[idx];
    int was_valid = (e->valid != 0u);
    uint64_t retire = core_polish_pfx_next_retire_serial(pfx);
    if (e->valid && BS_VFT_ID_IS_VALID(e->vft_id)) {
        pfx->sh_vt->destroy_vft(pfx->shader, e->vft_id, retire);
        e->vft_id.raw = 0ull;
    }
    if (e->valid && BS_CPSO_ID_IS_VALID(e->cpso_id)) {
        pfx->sh_vt->destroy_cpso(pfx->shader, e->cpso_id, retire);
    }
    e->valid        = 1u;
    e->custom_fn_id = custom_fn_id;
    e->spec_mask    = plan->spec_mask;
    e->halo_radius  = plan->halo_radius;
    e->cpso_id      = cid;
    e->vft_id       = vid;
    if (!was_valid) pfx->stats.cached_psos++;
    *out_cpso = cid;
    *out_vft  = vid;
    return BS_CORE_OK;
}

static int pfx_get_or_build_lane1_tpso(core_polish_pfx_t *pfx, uint32_t dst_mtl_fmt,
                                       bs_tile_pso_id *out_tpso) {
    if (!pfx->sh_vt->create_tile_pso) return BS_CORE_ERR_INVALID;
    for (uint32_t i = 0u; i < PFX_LANE1_TPSO_CACHE; i++) {
        const pfx_lane1_tpso_entry_t *e = &pfx->lane1_tpso[i];
        if (e->valid && e->dst_mtl_fmt == dst_mtl_fmt) {
            *out_tpso = e->tpso_id;
            return BS_CORE_OK;
        }
    }
    bs_lib_id lib = { 0ull };
    int rc = pfx_ensure_lane1_library(pfx, &lib);
    if (rc != BS_CORE_OK) return rc;

    bs_core_tile_pso_desc_t td;
    (void)bs_mem_zero(NULL, &td, sizeof(td));
    snprintf(td.tile_entry, sizeof(td.tile_entry), "pfx_lane1_tile");
    td.sample_count             = 1u;
    td.color_count              = 1u;
    td.threadgroup_matches_tile = 1u;
    td.color_formats[0]         = dst_mtl_fmt ? dst_mtl_fmt : BS_CORE_FMT_RGBA8_UNORM;

    bs_tile_pso_id tid = pfx->sh_vt->create_tile_pso(pfx->shader, &td, lib);
    if (!BS_TILE_PSO_ID_IS_VALID(tid)) {
        bs_nibbler_fault(pfx->nibbler, "core.polish", BS_NIB_LEVEL_ERROR, "pfx_core_fail", __func__,
                         dst_mtl_fmt, 0u, BS_NIB_FMT_U32, "step", 6u);
        return BS_CORE_ERR_DEVICE;
    }

    uint32_t idx = pfx->lane1_tpso_next % PFX_LANE1_TPSO_CACHE;
    pfx->lane1_tpso_next++;
    pfx_lane1_tpso_entry_t *e = &pfx->lane1_tpso[idx];
    int was_valid = (e->valid != 0u);
    if (e->valid && BS_TILE_PSO_ID_IS_VALID(e->tpso_id)) {
        pfx->sh_vt->destroy_tile_pso(pfx->shader, e->tpso_id, core_polish_pfx_next_retire_serial(pfx));
    }
    e->valid       = 1u;
    e->dst_mtl_fmt = dst_mtl_fmt;
    e->tpso_id     = tid;
    if (!was_valid) pfx->stats.cached_psos++;
    *out_tpso = tid;
    return BS_CORE_OK;
}

static void pfx_fill_lane1_uniforms(const core_polish_pfx_t *pfx, uint32_t phase,
                                    const bs_polish_pfx_exec_plan_t *plan,
                                    const bs_polish_pfx_frame_desc_t *frame,
                                    pfx_lane1_uniforms_t *u,
                                    bs_buf_id *out_lut_buf, uint32_t *out_custom_fn_id) {
    (void)bs_mem_zero(NULL, u, sizeof(*u));
    u->width       = frame->width;
    u->height      = frame->height;
    u->frame_index = frame->frame_index;
    u->active_mask = plan->spec_mask;
    u->inv_w       = (frame->width  > 0u) ? (1.0f / (float)frame->width)  : 0.0f;
    u->inv_h       = (frame->height > 0u) ? (1.0f / (float)frame->height) : 0.0f;
    u->exposure    = 1.0f; u->white_point = 4.0f;
    u->edr_headroom = 1.0f; u->edr_knee = 0.75f; u->edr_sat = 1.0f; u->vig_radius = 1.0f;
    u->in_space    = plan->input_space;
    u->out_space   = plan->output_space;
    out_lut_buf->raw  = 0ull;
    *out_custom_fn_id = 0u;

    const pfx_stage_slot_t *st;
    if ((st = pfx_find_stage(pfx, BS_POLISH_PFX_STAGE_BLOOM, phase)) != NULL) {
        u->bloom_intensity = st->params.bloom.intensity;
    }
    if ((st = pfx_find_stage(pfx, BS_POLISH_PFX_STAGE_MBLUR, phase)) != NULL) {
        u->mblur_samples = st->params.mblur.sample_count ? st->params.mblur.sample_count : 9u;
        u->mblur_shutter = (st->params.mblur.shutter_scale > 0.0f) ? st->params.mblur.shutter_scale : 0.5f;
        u->mblur_max_r   = (st->params.mblur.max_radius_px > 0.0f) ? st->params.mblur.max_radius_px : 24.0f;
        u->mblur_soft_z  = (st->params.mblur.depth_soft_z  > 0.0f) ? st->params.mblur.depth_soft_z  : 0.01f;
        u->mblur_scale_x = (frame->motion_scale_x != 0.0f) ? frame->motion_scale_x : 1.0f;
        u->mblur_scale_y = (frame->motion_scale_y != 0.0f) ? frame->motion_scale_y : 1.0f;
        u->mblur_rev_z   = st->params.mblur.depth_reversed ? 1.0f : 0.0f;
    }
    if ((st = pfx_find_stage(pfx, BS_POLISH_PFX_STAGE_TONEMAP, phase)) != NULL) {
        u->tonemap_op  = st->params.tonemap.op;
        u->exposure    = (st->params.tonemap.exposure > 0.0f) ? st->params.tonemap.exposure : 1.0f;
        u->white_point = (st->params.tonemap.white_point > 0.0f) ? st->params.tonemap.white_point : 4.0f;
    }
    if ((st = pfx_find_stage(pfx, BS_POLISH_PFX_STAGE_CAS, phase)) != NULL) {
        u->cas_sharpness = st->params.cas.sharpness;
    }
    if ((st = pfx_find_stage(pfx, BS_POLISH_PFX_STAGE_LUT3D, phase)) != NULL) {
        uint32_t lid = st->params.lut3d.lut_id;
        if (lid >= 1u && lid <= PFX_MAX_LUTS && pfx->luts[lid - 1u].in_use) {
            u->lut_dim      = pfx->luts[lid - 1u].dim;
            u->lut_strength = st->params.lut3d.strength;
            *out_lut_buf    = pfx->luts[lid - 1u].buf_id;
        }
    }
    if ((st = pfx_find_stage(pfx, BS_POLISH_PFX_STAGE_SDR_EDR, phase)) != NULL) {
        u->edr_headroom = (st->params.edr.edr_headroom >= 1.0f) ? st->params.edr.edr_headroom : 1.0f;
        u->edr_knee     = (st->params.edr.boost_knee > 0.0f) ? st->params.edr.boost_knee : 0.75f;
        u->edr_sat      = (st->params.edr.saturation > 0.0f) ? st->params.edr.saturation : 1.0f;
        u->gamut_mode   = st->params.edr.gamut_mode;
    }
    if ((st = pfx_find_stage(pfx, BS_POLISH_PFX_STAGE_FINISH, phase)) != NULL) {
        u->vig_strength   = st->params.finish.vignette_strength;
        u->vig_radius     = (st->params.finish.vignette_radius > 0.0f) ? st->params.finish.vignette_radius : 1.0f;
        u->grain_strength = st->params.finish.grain_strength;
        u->dither_bits    = st->params.finish.dither_bits;
    }
    if ((st = pfx_find_stage(pfx, BS_POLISH_PFX_STAGE_CUSTOM, phase)) != NULL) {
        *out_custom_fn_id = st->params.custom.custom_fn_id;
        (void)bs_mem_copy(NULL, u->custom_p, sizeof(u->custom_p), st->params.custom.p, sizeof(u->custom_p));
    }
}

/* ============================================================================
 * Per-Frame Two-Lane Execution (Lane 2 Pyramids + Lane 1 Fused / TBDR Tile)
 * ============================================================================ */

typedef struct pfx_lane2_out {
    bs_tex_id lane1_src_id;
    bs_tex_id bloom_id;
    bs_tex_id smaa_id;
    bs_tex_id mblur_id;
} pfx_lane2_out_t;

static int pfx_execute_lane2(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc, uint32_t phase,
                             const bs_polish_pfx_ids_t *ids,
                             const bs_polish_pfx_frame_desc_t *frame,
                             const bs_polish_pfx_exec_plan_t *plan, pfx_lane2_out_t *out) {
    int rc = core_polish_pfx_ensure_linear_sampler(pfx);
    if (rc != BS_CORE_OK) return rc;
    rc = core_polish_pfx_ensure_lane2_psos(pfx);
    if (rc != BS_CORE_OK) return rc;
    rc = core_polish_pfx_ensure_lane2_textures(pfx, frame->width, frame->height, plan);
    if (rc != BS_CORE_OK) return rc;
    core_polish_pfx_switch_heap_owner(pfx, enc, 1u);

    const pfx_stage_slot_t *st_bloom = pfx_find_stage(pfx, BS_POLISH_PFX_STAGE_BLOOM, phase);
    const pfx_stage_slot_t *st_smaa  = pfx_find_stage(pfx, BS_POLISH_PFX_STAGE_SMAA,  phase);
    const pfx_stage_slot_t *st_mblur = pfx_find_stage(pfx, BS_POLISH_PFX_STAGE_MBLUR, phase);
    uint32_t bloom_mips = 5u;
    if (st_bloom) {
        bloom_mips = st_bloom->params.bloom.mip_count;
        if (bloom_mips < 2u) bloom_mips = 2u;
        if (bloom_mips > PFX_BLOOM_MAX_MIPS) bloom_mips = PFX_BLOOM_MAX_MIPS;
    }

    if (st_bloom) core_polish_pfx_dispatch_bloom_spd(pfx, enc, ids->src_color_id, frame, st_bloom, bloom_mips);
    if (st_smaa)  core_polish_pfx_dispatch_smaa(pfx, enc, ids->src_color_id, frame, st_smaa, 0u);
    if (st_mblur) core_polish_pfx_dispatch_mblur(pfx, enc, ids, frame, st_mblur, 0u);
    pfx->cmd_vt->enc_intrapass_barrier(enc, BS_CORE_STAGE_DISPATCH_BIT,
                                       BS_CORE_STAGE_DISPATCH_BIT, BS_CORE_VIS_OPT_DEVICE);

    if (st_smaa) {
        core_polish_pfx_dispatch_smaa(pfx, enc, ids->src_color_id, frame, st_smaa, 1u);
        out->smaa_id = pfx->l2_smaa_weight;
    }
    if (st_mblur) {
        core_polish_pfx_dispatch_mblur(pfx, enc, ids, frame, st_mblur, 1u);
        out->mblur_id = pfx->l2_mb_nmax;
    }
    if (st_bloom) {
        core_polish_pfx_dispatch_bloom_up(pfx, enc, st_bloom, bloom_mips);
        out->bloom_id = pfx->l2_bloom[0];
    }
    if (st_mblur && plan->mblur_in_lane2) {
        uint32_t vis = BS_CORE_VIS_OPT_DEVICE;
        if (pfx->l2_mb_gather_aliased) {
            vis |= BS_CORE_VIS_OPT_RESOURCE_ALIAS;
            pfx->stats.resource_alias_barriers++;
        }
        pfx->cmd_vt->enc_intrapass_barrier(enc, BS_CORE_STAGE_DISPATCH_BIT,
                                           BS_CORE_STAGE_DISPATCH_BIT, vis);
        core_polish_pfx_dispatch_mblur(pfx, enc, ids, frame, st_mblur, 2u);
        out->lane1_src_id = pfx->l2_mb_gather;
    }
    pfx->cmd_vt->enc_intrapass_barrier(enc, BS_CORE_STAGE_DISPATCH_BIT,
                                       BS_CORE_STAGE_DISPATCH_BIT, BS_CORE_VIS_OPT_DEVICE);
    return BS_CORE_OK;
}

static int pfx_execute_lane1_locked(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc,
                                    uint32_t phase, const bs_polish_pfx_ids_t *ids,
                                    const bs_polish_pfx_frame_desc_t *frame,
                                    const bs_polish_pfx_exec_plan_t *plan,
                                    const pfx_lane2_out_t *l2) {
    pfx_lane1_uniforms_t u;
    bs_buf_id lut_buf = { 0ull };
    uint32_t custom_fn_id = 0u;
    pfx_fill_lane1_uniforms(pfx, phase, plan, frame, &u, &lut_buf, &custom_fn_id);

    if (frame->in_open_render_pass) {
        if (!plan->tile_fast_path_ok || custom_fn_id != 0u ||
            ids->src_color_id.raw != ids->dst_color_id.raw) {
            bs_nibbler_fault(pfx->nibbler, "core.polish", BS_NIB_LEVEL_ERROR,
                             "pfx_tile_path_incompatible", __func__, phase, custom_fn_id,
                             BS_NIB_FMT_HEX, "spec_mask", plan->spec_mask);
            return BS_CORE_ERR_INVALID;
        }
        bs_tile_pso_id tpso = { 0ull };
        int rc = pfx_get_or_build_lane1_tpso(pfx, frame->dst_mtl_fmt, &tpso);
        if (rc != BS_CORE_OK) return rc;
        uint32_t tw = 32u, th = 32u, qtw = 0u, qth = 0u;
        if (pfx->cmd_vt->enc_get_tile_size &&
            pfx->cmd_vt->enc_get_tile_size(enc, &qtw, &qth) == BS_CORE_OK &&
            qtw > 0u && qth > 0u) {
            tw = qtw; th = qth;
        }
        pfx->cmd_vt->enc_set_inline_bytes(enc, 0u, &u, (uint32_t)sizeof(u));
        core_polish_pfx_set_buf_arg(pfx, enc, 1u, lut_buf, 0u);
        pfx->cmd_vt->enc_set_tile_pso(enc, tpso);
        pfx->cmd_vt->enc_dispatch_tile(enc, tw, th);
        pfx->stats.lane1_tile_dispatches++;
        pfx->stats.frames_executed++;
        return BS_CORE_OK;
    }

    int rc = core_polish_pfx_ensure_linear_sampler(pfx);
    if (rc != BS_CORE_OK) return rc;
    bs_cpso_id cpso = { 0ull };
    bs_vft_id  vft  = { 0ull };
    rc = pfx_get_or_build_lane1_cpso(pfx, custom_fn_id, plan, &cpso, &vft);
    if (rc != BS_CORE_OK) return rc;

    core_polish_pfx_set_tex_arg(pfx, enc, 0u, l2->lane1_src_id);
    core_polish_pfx_set_tex_arg(pfx, enc, 1u, ids->dst_color_id);
    core_polish_pfx_set_tex_arg(pfx, enc, 2u, l2->bloom_id);
    core_polish_pfx_set_tex_arg(pfx, enc, 3u, l2->smaa_id);
    core_polish_pfx_set_tex_arg(pfx, enc, 4u, l2->mblur_id);
    core_polish_pfx_set_tex_arg(pfx, enc, 5u, ids->depth_id);
    core_polish_pfx_set_tex_arg(pfx, enc, 6u, ids->motion_id);
    core_polish_pfx_set_buf_arg(pfx, enc, 1u, lut_buf, 0u);
    if (BS_VFT_ID_IS_VALID(vft)) {
        core_polish_pfx_set_vft_arg(pfx, enc, 2u, vft);
    }
    core_polish_pfx_set_smp_arg(pfx, enc, 0u, pfx->smp_linear);
    pfx->cmd_vt->enc_set_inline_bytes(enc, 0u, &u, (uint32_t)sizeof(u));
    core_polish_pfx_dispatch(pfx, enc, cpso,
                             (frame->width + 15u) / 16u, (frame->height + 15u) / 16u, 16u, 16u);
    pfx->stats.lane1_compute_dispatches++;
    pfx->stats.frames_executed++;
    return BS_CORE_OK;
}

int core_polish_pfx_execute(core_polish_pfx_t *pfx, bs_core_cmd_enc_t *enc, uint32_t phase,
                            const bs_polish_pfx_ids_t *tex_ids,
                            const bs_polish_pfx_frame_desc_t *frame) {
    if (!pfx || !tex_ids || !frame) {
        bs_nibbler_fault(pfx ? pfx->nibbler : NULL, "core.polish", BS_NIB_LEVEL_WARN,
                         "pfx_invalid_arg", __func__, phase, 0u, BS_NIB_FMT_U32, "code", 1u);
        return BS_CORE_ERR_INVALID;
    }
    bs_lock_lock(&pfx->lock);
    if (pfx->user_bypassed) {
        pfx->user_bypass_frames++;
        bs_lock_unlock(&pfx->lock);
        return BS_CORE_OK;
    }
    bs_polish_pfx_exec_plan_t plan;
    int rc = pfx_plan_frame_locked(pfx, phase, frame->input_color_space,
                                   frame->output_color_space, &plan);
    if (rc != BS_CORE_OK || plan.is_noop) {
        if (rc == BS_CORE_OK) pfx->stats.frames_bypassed++;
        bs_lock_unlock(&pfx->lock);
        return rc;
    }
    if (!enc || frame->width == 0u || frame->height == 0u) {
        bs_lock_unlock(&pfx->lock);
        bs_nibbler_fault(pfx->nibbler, "core.polish", BS_NIB_LEVEL_WARN, "pfx_invalid_arg",
                         __func__, frame->width, frame->height, BS_NIB_FMT_U32, "code", 2u);
        return BS_CORE_ERR_INVALID;
    }
    uint64_t t0 = bs_nibbler_station_begin(pfx->nibbler);
    pfx_lane2_out_t l2 = { tex_ids->src_color_id, { 0ull }, { 0ull }, { 0ull } };
    if (plan.needs_lane2) {
        rc = pfx_execute_lane2(pfx, enc, phase, tex_ids, frame, &plan, &l2);
    }
    if (rc == BS_CORE_OK) {
        rc = pfx_execute_lane1_locked(pfx, enc, phase, tex_ids, frame, &plan, &l2);
    }
    bs_lock_unlock(&pfx->lock);
    bs_nibbler_station_end(pfx->nibbler, "core.polish", "postfx_exec", 3000u, t0,
                           phase, frame->width, __func__);
    return rc;
}

void core_polish_pfx_get_stats(core_polish_pfx_t *pfx, bs_polish_pfx_stats_t *out_stats) {
    if (!out_stats) return;
    if (!pfx) { (void)bs_mem_zero(NULL, out_stats, sizeof(*out_stats)); return; }
    bs_lock_lock(&pfx->lock);
    *out_stats                 = pfx->stats;
    out_stats->frames_bypassed += pfx->user_bypass_frames;
    out_stats->wants_edr       = (pfx_find_stage(pfx, BS_POLISH_PFX_STAGE_SDR_EDR,
                                                 BS_POLISH_PFX_PHASE_COMBINED) != NULL) ? 1u : 0u;
    out_stats->user_bypassed   = pfx->user_bypassed;
    bs_lock_unlock(&pfx->lock);
}
