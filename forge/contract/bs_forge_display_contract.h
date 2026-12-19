/*
 * Blacksmith/forge/contract/bs_forge_display_contract.h
 * Forge Doorway: forge_display -> core_display direct A -> B (Rev 25 Kind 6).
 *
 * Pure-C23 const function-pointer table resolving once at boot/create time
 * straight into Core Lane 6 (core_display) for CAMetalLayer resize, flip/copy
 * present, graphics/async-compute queue commits, queue event signal/wait,
 * overlay pump, live perf telemetry, GPU capture, and texture inspect/snapshot
 * — ZERO Spine hop, ZERO forwarding wrappers, ZERO per-call lookup.
 *
 * ZERO Metal, Objective-C, Swift, C++, guest-API, or Core internal headers.
 */
#ifndef BS_FORGE_DISPLAY_CONTRACT_H
#define BS_FORGE_DISPLAY_CONTRACT_H

#include "bs_core_abi.h"
#include "bs_abi_handles.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_FORGE_DISPLAY_CONTRACT_ABI_V1 1u
#define BS_FORGE_SERVICE_DISPLAY_V1      "forge.display.v1"

struct bs_core_display;
struct bs_core_cmd_enc;

typedef struct bs_forge_display_contract_v1 {
    uint32_t size;
    uint32_t abi_version;

    /* Direct A -> B into core_display (resolved once at boot, zero wrappers) */
    void (*resize_layer)(struct bs_core_display *disp, uint32_t width, uint32_t height);
    void (*present_flip)(struct bs_core_display *disp, struct bs_core_cmd_enc *enc_or_null);
    void (*present_copy)(struct bs_core_display *disp, struct bs_core_cmd_enc *enc_or_null,
                         bs_tex_id back_tex_id, uint64_t frame_n);
    void (*commit_encoders)(struct bs_core_display *disp,
                            struct bs_core_cmd_enc *const *encoders,
                            uint32_t encoder_count, uint64_t frame_n);
    int  (*commit_on_queue)(struct bs_core_display *disp, uint32_t queue_id,
                            struct bs_core_cmd_enc *const *encoders,
                            uint32_t encoder_count, uint64_t frame_n);
    int  (*queue_signal_event)(struct bs_core_display *disp, uint32_t queue_id,
                               bs_event_id event_id, uint64_t value);
    int  (*queue_wait_event)(struct bs_core_display *disp, uint32_t queue_id,
                             bs_event_id event_id, uint64_t value);
    int  (*pump_overlay_metal_layer)(struct bs_core_display *disp, void *metal_layer);
    void (*get_live_perf)(const struct bs_core_display *disp, bs_core_live_perf_t *out);
    void (*reset_live_perf)(struct bs_core_display *disp);

    int  (*capture_begin)(struct bs_core_display *disp, const char *out_path);
    int  (*capture_end)(struct bs_core_display *disp);
    int  (*inspect_texture)(struct bs_core_display *disp, bs_tex_id tex_id, uint8_t is_drawable,
                            uint32_t mip_level, uint32_t slice_or_z,
                            bs_core_tex_stats_t *out_stats);
    int  (*snapshot_texture)(struct bs_core_display *disp, bs_tex_id tex_id, uint8_t is_drawable,
                             const char *out_path);
    void (*drain_probe)(struct bs_core_display *disp);
    void (*drain_present)(struct bs_core_display *disp);
} bs_forge_display_contract_v1_t;

/* Boot-published handle + direct const doorway ("forge.display.v1"). */
typedef struct bs_forge_display_service_v1 {
    uint32_t                              size;
    uint32_t                              abi_version; /* BS_FORGE_DISPLAY_CONTRACT_ABI_V1 */
    struct bs_core_display               *display;
    const bs_forge_display_contract_v1_t *vt;
} bs_forge_display_service_v1_t;

/* Populates `out` at boot/create time with direct core_display pointers (zero wrappers). Returns 0 on OK. */
int bs_forge_display_resolve_v1(bs_forge_display_contract_v1_t *out);

#ifdef __cplusplus
}
#endif

#endif /* BS_FORGE_DISPLAY_CONTRACT_H */
