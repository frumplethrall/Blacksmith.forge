/*
 * Blacksmith/core/src/bs_core_display_internal.h
 * Intra-lane private declarations for Core Lane 6 (core_display).
 *
 * Strict one-way intra-lane DAG:
 *   bs_core_display.m          (Layer 6.4: lifecycle + contract vtable)
 *     -> bs_core_display_commit.m  (Layer 6.3: queue commits, events, drawable-ops DI)
 *     -> bs_core_display_flip.m    (Layer 6.2: flip magazine, opaque copy, chaingun, perf)
 *     -> bs_core_display_inspect.m (Layer 6.1: MTLCaptureManager, async probe, snapshot)
 *     -> bs_core_display_decode.c  (Layer 6.0: pure-C23 pixel decoders, stats, PNG/PPM)
 *     -> Lanes 1-4 (core_command, core_shader, core_resource, core_sync)
 */
#ifndef BS_CORE_DISPLAY_INTERNAL_H
#define BS_CORE_DISPLAY_INTERNAL_H

#include "bs_core_display_lane.h"
#include "bs_bellows_mem_ops.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CORE_DISP_FLIP_MAG_SLOTS   8u
#define CORE_DISP_PROBE_RING_SLOTS 2u
#define CORE_DISP_PROBE_BATCH_MAX  3u
#define CORE_DISP_PROBE_GRID       3u
#define CORE_DISP_INSPECT_GRID     4u

typedef void (*core_disp_dec_fn_t)(const uint8_t *src, float out_rgba[4]);

typedef enum core_disp_snap_mode : uint8_t {
    CORE_DISP_SNAP_LINEAR     = 0u,
    CORE_DISP_SNAP_HDR_LINEAR = 1u,
    CORE_DISP_SNAP_FAST_BGRA8 = 2u,
    CORE_DISP_SNAP_FAST_RGBA8 = 3u,
    CORE_DISP_SNAP_UINT8      = 4u,
    CORE_DISP_SNAP_UINT16     = 5u,
    CORE_DISP_SNAP_UINT32     = 6u,
    CORE_DISP_SNAP_SINT32     = 7u,
} core_disp_snap_mode_t;

typedef struct core_disp_fmt_entry {
    uint32_t              mtl_fmt;
    uint32_t              unit_bytes;
    uint32_t              block_dim;
    uint32_t              chans;
    core_disp_dec_fn_t    dec;
    core_disp_snap_mode_t snap_mode;
} core_disp_fmt_entry_t;

typedef struct core_disp_region_plan {
    uint32_t xo, yo;
    uint32_t rw, rh;
    uint32_t ux, uy;
    uint32_t bpr, bytes;
    uint32_t nx, ny;
    uint32_t step_x, step_y;
} core_disp_region_plan_t;

/* Layer 6.0: Pure-C23 pixel decoders, region planning, stats & PNG/PPM (bs_core_display_decode.c) */
const core_disp_fmt_entry_t *core_disp_lookup_fmt(uint32_t mtl_fmt, int is_3d);
void core_disp_plan_region(uint32_t mw, uint32_t mh, const core_disp_fmt_entry_t *fe,
                           uint32_t max_cells, core_disp_region_plan_t *out);
int  core_disp_cell_has_data(const uint8_t *cell, const core_disp_region_plan_t *plan,
                             uint32_t unit_bytes);
void core_disp_accumulate_bc_stats(const uint8_t *buf, uint32_t bx, uint32_t by, uint32_t bpr,
                                   uint32_t block_bytes, bs_core_tex_stats_t *st);
void core_disp_accumulate_tex_stats(const uint8_t *buf, uint32_t rw, uint32_t rh, uint32_t bpr,
                                    const core_disp_fmt_entry_t *fe, bs_core_tex_stats_t *st);
int  core_disp_write_image_file(bs_nibbler_t *nibbler, const char *out_path, const uint8_t *raw,
                                uint32_t w, uint32_t h, uint32_t bpr,
                                const core_disp_fmt_entry_t *fe);

#ifdef __OBJC__
#include "bs_bellows_futex.h"
#include "bs_bellows_iosurface.h"
#import <QuartzCore/CAMetalLayer.h>
#import <dispatch/dispatch.h>

typedef struct core_disp_cb_gate {
    bs_lock_t     lock;
    int32_t            refcnt;
    volatile int       stopped;
    bs_core_display_t *disp;
} core_disp_cb_gate_t;

typedef struct core_disp_probe_item {
    id<MTLTexture>               tex; /* +1 retained while queued */
    const core_disp_fmt_entry_t *fe;
    core_disp_region_plan_t      plan;
    uint32_t                     slot;
    uint32_t                     gen;
    uint32_t                     buf_off;
    uint32_t                     slice;
    uint32_t                     tex_type;
    uint32_t                     pixel_format;
    uint8_t                      is_present;
} core_disp_probe_item_t;

typedef struct core_disp_probe_slot {
    id<MTL4CommandAllocator> alloc; /* +1 retained */
    id<MTL4CommandBuffer>    cb;    /* +1 retained */
    id<MTLBuffer>            buf;   /* +1 retained */
    uint64_t                 buf_cap;
    uint64_t                 pending_val;
    core_disp_probe_item_t   items[CORE_DISP_PROBE_BATCH_MAX];
    uint32_t                 item_cnt;
} core_disp_probe_slot_t;

typedef struct core_disp_inspect {
    bs_lock_t         probe_lock;
    uint32_t               capture_active;
    uint32_t               probe_cursor;
    uint32_t               probe_step;
    uint32_t               present_zero_streak;
    uint32_t               draining;
    uint32_t               active_mask;
    id<MTLSharedEvent>     probe_ev; /* +1 retained */
    uint64_t               probe_seq;
    core_disp_probe_slot_t ring[CORE_DISP_PROBE_RING_SLOTS];
} core_disp_inspect_t;

struct bs_core_display {
    id<MTLDevice>           device;  /* +1 retained */
    id<MTL4CommandQueue>    queue;   /* +1 retained */
    bs_core_sync_t         *sync;
    bs_core_res_t          *res;
    bs_core_shader_t       *shader;
    bs_core_cmd_t          *cmd;
    bs_nibbler_t           *nibbler;
    core_display_cfg_t      cfg;
    volatile int            local_stop;
    bs_lock_t          local_queue_lock;
    bs_lock_t          drawable_lock;
    core_disp_cb_gate_t    *cb_gate;
    core_disp_inspect_t     inspect;

    CAMetalLayer           *metal_layer;        /* +1 retained */
    id<CAMetalDrawable>     cur_drawable;       /* +1 retained */
    id<MTLCommandQueue>     present_mtl_queue;  /* +1 retained */
    dispatch_queue_t        present_dispatch_q; /* +1 retained */
    id<MTLTexture>          flip_mag[CORE_DISP_FLIP_MAG_SLOTS];       /* +1 each */
    id<MTLTexture>          flip_mag_view[CORE_DISP_FLIP_MAG_SLOTS];  /* +1 each, cached format view */
    bs_mem_iosurface_t     *flip_iosurf[CORE_DISP_FLIP_MAG_SLOTS];
    uint32_t                flip_busy[CORE_DISP_FLIP_MAG_SLOTS];
    id<MTLComputePipelineState> opaque_copy_pso;      /* +1 retained */
    id<MTLComputePipelineState> opaque_copy_srgb_pso; /* +1 retained */
    id<MTL4ArgumentTable>       opaque_at[CORE_DISP_FLIP_MAG_SLOTS];  /* +1 each */
    uint8_t                 opaque_copy_init;
    uint32_t                flip_w;
    uint32_t                flip_h;
    uint32_t                flip_fmt;
    uint32_t                flip_mag_gen;
    uint8_t                 flip_is_edr;
    uint32_t                flip_cursor;
    int32_t                 flip_pending_idx;
    int32_t                 displayed_idx;
    int32_t                 prev_displayed_idx;
    uint64_t                mailbox_pending_frame;
    uint32_t                present_inflight;
    bs_waitword_t           inflight_ww;

    uint64_t                last_surface_present_ns;
    CAMetalLayer           *overlay_metal_layer; /* +1 retained */
    dispatch_queue_t        overlay_dispatch_q;  /* +1 retained */
    uint32_t                overlay_inflight;
    uint64_t                overlay_last_ns;
    uint64_t                overlay_last_probe_ns;
    uint8_t                 overlay_was_active;

    bs_lock_t          perf_lock;
    uint64_t                perf_last_ns;
    uint64_t                perf_total_frames;
    double                  perf_total_ms;
    float                   perf_max_frame_ms;
    float                   perf_ema_ms;
    float                   perf_gpu_ms;
    float                   perf_ring_ms[BS_CORE_PERF_RING_CAP];
    uint32_t                perf_ring_head;
    uint32_t                perf_ring_count;
    uint32_t                perf_last_w;
    uint32_t                perf_last_h;
    uint32_t                perf_last_edr;
    char                    gpu_name[128];
    uint8_t                 has_temper_fence;
    bs_temper_profile_t     temper_profile;

    id<MTLTexture>          snap_tex;           /* +1 retained */
    id<MTLTexture>          last_presented_tex; /* +1 retained */
    uint32_t                layer_w;
    uint32_t                layer_h;
    int32_t                 latest_ready_idx;
    uint32_t                presenter_scheduled;

    id<MTL4CommandQueue>    compute_queue;      /* +1 retained */
    bs_lock_t          compute_queue_lock;
    uint32_t                compute_ready;
};

/* Layer 6.1: bs_core_display_inspect.m */
int  core_disp_inspect_is_stopped(const bs_core_display_t *d);
int  core_disp_inspect_capture_on(const bs_core_display_t *d);
void core_disp_inspect_init(bs_core_display_t *d);
void core_disp_inspect_destroy(bs_core_display_t *d);
int  core_disp_inspect_write_mtl_tex(bs_core_display_t *d, id<MTLTexture> tex, const char *out_path);
void core_disp_inspect_probe_written_tex(bs_core_display_t *d);
void core_disp_inspect_poll_probe(bs_core_display_t *d);
int  core_disp_vt_capture_begin(bs_core_display_t *d, const char *out_path);
int  core_disp_vt_capture_end(bs_core_display_t *d);
int  core_disp_vt_inspect_texture(bs_core_display_t *d, bs_tex_id tex_id, uint8_t is_drawable,
                                  uint32_t mip_level, uint32_t slice_or_z,
                                  bs_core_tex_stats_t *out_stats);
int  core_disp_vt_snapshot_texture(bs_core_display_t *d, bs_tex_id tex_id, uint8_t is_drawable,
                                   const char *out_path);

/* Layer 6.2: bs_core_display_flip.m (+ AOT AIR blob core_bs_core_display_flip_air.o) */
const uint8_t       *core_display_flip_air_bytes(void);
uint32_t             core_display_flip_air_len(void);
core_disp_cb_gate_t *core_disp_cb_gate_create(bs_core_display_t *d);
void                 core_disp_cb_gate_retain(core_disp_cb_gate_t *gate);
void                 core_disp_cb_gate_release(core_disp_cb_gate_t *gate);
void                 core_disp_cb_gate_close(core_disp_cb_gate_t *gate);
void                 core_disp_flip_init_layers(bs_core_display_t *d);
void                 core_disp_flip_detach_layer(bs_core_display_t *d);
int                  core_disp_flip_query_layer_extent(bs_core_display_t *d,
                                                       uint32_t *out_w, uint32_t *out_h);
void                 core_disp_flip_teardown(bs_core_display_t *d);
void                 core_disp_inflight_dec(bs_core_display_t *d);
void                 core_disp_drain_latest(core_disp_cb_gate_t *gate);
void                 core_disp_drain_latest_cb(void *ctx);
void                 core_disp_pump_overlay(bs_core_display_t *d);
id<CAMetalDrawable> NS_RETURNS_NOT_RETAINED core_disp_next_drawable(bs_core_display_t *d,
                                                                    CAMetalLayer *mlayer,
                                                                    const char *op);
void core_disp_vt_resize_layer(bs_core_display_t *d, uint32_t w, uint32_t h);
void core_disp_vt_present_flip(bs_core_display_t *d, bs_core_cmd_enc_t *enc_or_null);
void core_disp_vt_present_copy(bs_core_display_t *d, bs_core_cmd_enc_t *enc_or_null,
                               bs_tex_id back_tex_id, uint64_t frame_n);
int  core_disp_vt_pump_overlay_metal_layer(bs_core_display_t *d, void *metal_layer);
void core_disp_vt_get_live_perf(const bs_core_display_t *d, bs_core_live_perf_t *out);
void core_disp_vt_reset_live_perf(bs_core_display_t *d);
void core_disp_vt_drain_present(bs_core_display_t *d);

/* Layer 6.3: bs_core_display_commit.m */
void core_disp_vt_commit_encoders(bs_core_display_t *d, bs_core_cmd_enc_t *const *encoders,
                                  uint32_t encoder_count, uint64_t frame_n);
int  core_disp_vt_commit_on_queue(bs_core_display_t *d, uint32_t queue_id,
                                  bs_core_cmd_enc_t *const *encoders, uint32_t encoder_count,
                                  uint64_t frame_n);
int  core_disp_vt_queue_signal_event(bs_core_display_t *d, uint32_t queue_id,
                                     bs_event_id event_id, uint64_t value);
int  core_disp_vt_queue_wait_event(bs_core_display_t *d, uint32_t queue_id,
                                   bs_event_id event_id, uint64_t value);
#endif /* __OBJC__ */

#ifdef __cplusplus
}
#endif

#endif /* BS_CORE_DISPLAY_INTERNAL_H */
