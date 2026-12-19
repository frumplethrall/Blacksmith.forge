/*
 * Blacksmith/core/src/bs_core_polish_lane.h
 * Core-private ObjC lifecycle interface for Core Lane 5 (core_polish).
 *
 * Calls strictly downward in Core DAG (Rev 25 [A3]):
 *   core_polish -> core_command -> core_shader -> core_resource -> core_sync
 * Never calls or includes core_display.
 */
#ifndef BS_CORE_POLISH_LANE_H
#define BS_CORE_POLISH_LANE_H

#include "bs_core_polish_contract.h"

#include <stdint.h>

#ifdef __OBJC__
#include "bs_nibbler.h"
#include "bs_core_sync_lane.h"
#include "bs_core_resource_lane.h"
#include "bs_core_shader_lane.h"
#include "bs_core_command_lane.h"
#import <Metal/Metal.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Pure-C23 stateless MetalFX quality, Halton(2,3) jitter & parameter normalization (bs_core_polish_math.c) */
int      core_polish_calc_render_size(uint32_t out_w, uint32_t out_h, uint32_t quality,
                                      uint32_t *out_render_w, uint32_t *out_render_h);
uint32_t core_polish_jitter_phase_count(uint32_t render_w, uint32_t out_w);
void     core_polish_halton_jitter(uint32_t frame_index, uint32_t phase_count,
                                   float *out_jx, float *out_jy);
float    core_polish_mip_bias(uint32_t render_w, uint32_t out_w);
int      core_polish_normalize_fx_encode(const bs_core_polish_norm_t *norm,
                                         bs_core_fx_encode_t *io_params);

#ifdef __OBJC__
void              core_polish_populate_caps(id<MTLDevice> device, uint32_t *io_cap_flags);
bs_core_polish_t *core_polish_create(id<MTLDevice> device, bs_core_sync_t *sync,
                                     bs_core_res_t *res, bs_core_shader_t *shader,
                                     bs_nibbler_t *nibbler);
void              core_polish_destroy(bs_core_polish_t *polish);
#endif /* __OBJC__ */

#ifdef __cplusplus
}
#endif

#endif /* BS_CORE_POLISH_LANE_H */
