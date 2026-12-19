/*
 * Blacksmith/core/src/bs_core_polish_math.c
 * Pure-C23 stateless MetalFX quality presets, Halton(2,3) jitter, mip bias,
 * and vendor-convention encode-parameter normalization for Core Lane 5 (core_polish).
 *
 * ZERO Metal, Objective-C, OS, Nibbler, Forge, or mutable global state (F-OS clean).
 */
#include "bs_core_polish_lane.h"

#include <math.h>
#include <stdint.h>

static constexpr double kPolishQualScales[6] = {
    [BS_POLISH_QUAL_NATIVE_AA]         = 1.0,
    [BS_POLISH_QUAL_ULTRA_QUALITY]     = 1.3,
    [BS_POLISH_QUAL_QUALITY]           = 1.5,
    [BS_POLISH_QUAL_BALANCED]          = 1.7,
    [BS_POLISH_QUAL_PERFORMANCE]       = 2.0,
    [BS_POLISH_QUAL_ULTRA_PERFORMANCE] = 3.0,
};

static float polish_halton_seq(uint32_t index, uint32_t base) {
    float f = 1.0f;
    float r = 0.0f;
    uint32_t i = index;
    while (i > 0u) {
        f /= (float)base;
        r += f * (float)(i % base);
        i /= base;
    }
    return r;
}

static uint32_t polish_opt_gen(uint32_t slot, uint32_t gen) {
    return slot ? (gen ? gen : 1u) : 0u;
}

int core_polish_calc_render_size(uint32_t out_w, uint32_t out_h, uint32_t quality,
                                 uint32_t *out_render_w, uint32_t *out_render_h) {
    if (out_w == 0u || out_h == 0u || !out_render_w || !out_render_h) {
        return BS_CORE_ERR_INVALID;
    }
    double scale = (quality < 6u) ? kPolishQualScales[quality] : 1.5;
    uint32_t rw = (uint32_t)llround((double)out_w / scale);
    uint32_t rh = (uint32_t)llround((double)out_h / scale);
    if (rw < 16u) rw = 16u;
    if (rh < 16u) rh = 16u;
    /* Align to even dimensions for MetalFX / YUV-safe sub-blocks */
    rw = (rw + 1u) & ~1u;
    rh = (rh + 1u) & ~1u;
    if (rw > out_w) rw = out_w;
    if (rh > out_h) rh = out_h;
    *out_render_w = rw;
    *out_render_h = rh;
    return BS_CORE_OK;
}

uint32_t core_polish_jitter_phase_count(uint32_t render_w, uint32_t out_w) {
    if (render_w == 0u || out_w == 0u) return 8u;
    double ratio = (double)out_w / (double)render_w;
    if (ratio < 1.0) ratio = 1.0;
    uint32_t phases = (uint32_t)ceil(8.0 * ratio * ratio);
    if (phases < 8u)  phases = 8u;
    if (phases > 64u) phases = 64u;
    return phases;
}

void core_polish_halton_jitter(uint32_t frame_index, uint32_t phase_count,
                               float *out_jx, float *out_jy) {
    uint32_t p = (phase_count > 0u) ? phase_count : 8u;
    uint32_t idx = (frame_index % p) + 1u;
    if (out_jx) *out_jx = polish_halton_seq(idx, 2u) - 0.5f;
    if (out_jy) *out_jy = polish_halton_seq(idx, 3u) - 0.5f;
}

float core_polish_mip_bias(uint32_t render_w, uint32_t out_w) {
    if (render_w == 0u || out_w == 0u || render_w >= out_w) return 0.0f;
    return (float)(log2((double)render_w / (double)out_w) - 1.0);
}

int core_polish_normalize_fx_encode(const bs_core_polish_norm_t *norm,
                                    bs_core_fx_encode_t *io_params) {
    if (!norm || !io_params) return BS_CORE_ERR_INVALID;

    float mvx = (io_params->motion_scale_x != 0.0f) ? io_params->motion_scale_x : 1.0f;
    float mvy = (io_params->motion_scale_y != 0.0f) ? io_params->motion_scale_y : 1.0f;
    if (norm->flags & BS_POLISH_FLAG_MV_NDC) {
        mvx *= (float)norm->input_w;
        mvy *= (float)norm->input_h;
    }
    if (norm->flags & BS_POLISH_FLAG_MV_FLIP_X) mvx = -mvx;
    if (norm->flags & BS_POLISH_FLAG_MV_FLIP_Y) mvy = -mvy;
    io_params->motion_scale_x = mvx;
    io_params->motion_scale_y = mvy;

    if (norm->flags & BS_POLISH_FLAG_JITTER_FLIP_Y) {
        io_params->jitter_y = -io_params->jitter_y;
    }

    io_params->color_gen           = io_params->color_gen ? io_params->color_gen : 1u;
    io_params->output_gen          = io_params->output_gen ? io_params->output_gen : 1u;
    io_params->prev_color_gen      = polish_opt_gen(io_params->prev_color_slot, io_params->prev_color_gen);
    io_params->depth_gen           = polish_opt_gen(io_params->depth_slot, io_params->depth_gen);
    io_params->motion_gen          = polish_opt_gen(io_params->motion_slot, io_params->motion_gen);
    io_params->diffuse_albedo_gen  = polish_opt_gen(io_params->diffuse_albedo_slot, io_params->diffuse_albedo_gen);
    io_params->specular_albedo_gen = polish_opt_gen(io_params->specular_albedo_slot, io_params->specular_albedo_gen);
    io_params->normal_gen          = polish_opt_gen(io_params->normal_slot, io_params->normal_gen);
    io_params->roughness_gen       = polish_opt_gen(io_params->roughness_slot, io_params->roughness_gen);

    if (!(io_params->pre_exposure > 0.0f)) io_params->pre_exposure = 1.0f;
    if (!(io_params->delta_time > 0.0f))   io_params->delta_time = 1.0f / 60.0f;
    if (!(io_params->near_plane > 0.0f))   io_params->near_plane = 0.1f;
    if (!(io_params->far_plane > 0.0f))    io_params->far_plane = 1000.0f;
    if (!(io_params->fov_rad > 0.0f))      io_params->fov_rad = 1.0472f;
    if (!(io_params->aspect_ratio > 0.0f)) {
        io_params->aspect_ratio = (norm->output_h > 0u)
                                      ? ((float)norm->output_w / (float)norm->output_h)
                                      : 1.0f;
    }
    io_params->reset_history  = io_params->reset_history ? 1u : 0u;
    io_params->depth_reversed = (io_params->depth_reversed ||
                                 (norm->flags & BS_POLISH_FLAG_DEPTH_REVERSED)) ? 1u : 0u;
    return BS_CORE_OK;
}
