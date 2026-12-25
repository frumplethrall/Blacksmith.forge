/*
 * Blacksmith/core/src/bs_core_display_lane.h
 * Core-private ObjC lifecycle & DI interface for Core Lane 6 (core_display).
 *
 * Calls strictly downward in Core DAG (Rev 25 [A3]):
 *   core_display -> core_command -> core_shader -> core_resource -> core_sync
 * Never calls or includes core_polish.
 */
#ifndef BS_CORE_DISPLAY_LANE_H
#define BS_CORE_DISPLAY_LANE_H

#include "bs_core_display_contract.h"
#include "bs_abi_temper.h"
#include "bs_nibbler.h"

#include <stdint.h>

#ifdef __OBJC__
#include "bs_core_sync_lane.h"
#include "bs_core_resource_lane.h"
#include "bs_core_shader_lane.h"
#include "bs_core_command_lane.h"
#import <Metal/Metal.h>
#include "bs_bellows_lock.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef void     (*core_display_present_cb_t)(void *user_ctx, uint64_t total_presents);
typedef void     (*core_display_surface_cb_t)(void *user_ctx, void *iosurface_ref,
                                              uint32_t width, uint32_t height, uint32_t is_edr);
typedef int      (*core_display_overlay_needs_cb_t)(void *user_ctx);
typedef void     (*core_display_overlay_visible_cb_t)(void *user_ctx, uint32_t visible);
typedef uint64_t (*core_display_host_mem_cb_t)(void *user_ctx);

#ifdef __OBJC__
typedef struct core_display_cfg {
    void                             *metal_layer;
    void                             *overlay_metal_layer;
    uint32_t                          disable_vsync;
    uint32_t                          max_present_hz;
    uint32_t                          overlay_max_hz;
    uint8_t                           commit_feedback;
    const char                       *snap_path;
    uint64_t                          snap_frame;
    volatile int                     *stop_flag;
    bs_lock_t                   *queue_lock;
    bs_core_sync_done_cb_t            done_cb;
    void                             *done_ctx;
    core_cmd_fault_cb_t               fault_cb;
    void                             *fault_ctx;
    core_display_present_cb_t         present_cb;
    void                             *present_ctx;
    core_display_surface_cb_t         present_surface_cb;
    void                             *present_surface_ctx;
    core_display_overlay_needs_cb_t   overlay_needs_present_cb;
    void                             *overlay_needs_present_ctx;
    core_display_overlay_visible_cb_t overlay_set_visible_cb;
    void                             *overlay_set_visible_ctx;
    core_display_host_mem_cb_t        host_mem_bytes_cb;
    void                             *host_mem_bytes_ctx;
    uint64_t                         *stat_present_flips;
    uint64_t                         *stat_present_copies;
    uint64_t                         *stat_frames_committed;
    uint64_t                         *stat_overlay_presents;
    uint64_t                         *stat_last_done_n;
    uint64_t                         *stat_passes_opened;
    uint64_t                         *stat_passes_coalesced;
    uint64_t                         *stat_draws_encoded;
    uint64_t                         *stat_standin_fallbacks;
} core_display_cfg_t;

typedef struct core_display_attach_cfg {
    void                             *metal_layer;
    void                             *overlay_metal_layer;
    uint32_t                          disable_vsync;
    uint32_t                          max_present_hz;
    uint32_t                          overlay_max_hz;
    core_display_surface_cb_t         present_surface_cb;
    void                             *present_surface_ctx;
    core_display_overlay_needs_cb_t   overlay_needs_present_cb;
    void                             *overlay_needs_present_ctx;
    core_display_overlay_visible_cb_t overlay_set_visible_cb;
    void                             *overlay_set_visible_ctx;
} core_display_attach_cfg_t;

bs_core_display_t       *core_display_create(id<MTLDevice> device, id<MTL4CommandQueue> queue,
                                             bs_core_sync_t *sync, bs_core_res_t *res,
                                             bs_core_shader_t *shader, bs_core_cmd_t *cmd,
                                             bs_nibbler_t *nibbler,
                                             const core_display_cfg_t *cfg);
void                     core_display_apply_temper_fence(bs_core_display_t *disp,
                                                         const bs_temper_profile_t *profile);
void                     core_display_destroy(bs_core_display_t *disp);
int                      core_display_attach_layers(bs_core_display_t *disp,
                                                    const core_display_attach_cfg_t *cfg);
int                      core_display_detach_layers(bs_core_display_t *disp);
int                      core_display_query_layer_extent(bs_core_display_t *disp,
                                                         uint32_t *out_w, uint32_t *out_h);
core_cmd_drawable_ops_t  core_display_cmd_drawable_ops(bs_core_display_t *disp);
void                     core_display_drain_probe(bs_core_display_t *disp, int wait_ready);
#endif /* __OBJC__ */

#ifdef __cplusplus
}
#endif

#endif /* BS_CORE_DISPLAY_LANE_H */
