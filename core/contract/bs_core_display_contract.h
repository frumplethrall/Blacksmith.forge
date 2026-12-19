/*
 * Blacksmith/core/contract/bs_core_display_contract.h
 * Pure-C23 Core Display Lane Contract (core_display, Core Lane 6).
 *
 * Sealed Metal 4 presentation (CAMetalLayer, flip magazine, async chaingun,
 * overlay pump, graphics & async-compute queue commit, event signal/wait,
 * live perf telemetry) and GPU capture / texture inspect / snapshot contract.
 *
 * ZERO Metal, Objective-C, Swift, C++, Forge, Nibbler, or guest-API headers.
 */
#ifndef BS_CORE_DISPLAY_CONTRACT_H
#define BS_CORE_DISPLAY_CONTRACT_H

#include "bs_core_abi.h"
#include "bs_core_sync_contract.h"
#include "bs_core_memory_contract.h"
#include "bs_core_command_contract.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_CORE_DISPLAY_CONTRACT_ABI_V1 1u

typedef struct bs_core_display bs_core_display_t;

typedef struct bs_core_display_contract_v1 {
    uint32_t size;
    uint32_t abi_version;

    void (*resize_layer)(bs_core_display_t *disp, uint32_t width, uint32_t height);
    void (*present_flip)(bs_core_display_t *disp, bs_core_cmd_enc_t *enc_or_null);
    void (*present_copy)(bs_core_display_t *disp, bs_core_cmd_enc_t *enc_or_null,
                         bs_tex_id back_tex_id, uint64_t frame_n);
    void (*commit_encoders)(bs_core_display_t *disp, bs_core_cmd_enc_t *const *encoders,
                            uint32_t encoder_count, uint64_t frame_n);
    int  (*commit_on_queue)(bs_core_display_t *disp, uint32_t queue_id,
                            bs_core_cmd_enc_t *const *encoders, uint32_t encoder_count,
                            uint64_t frame_n);
    int  (*queue_signal_event)(bs_core_display_t *disp, uint32_t queue_id,
                               bs_event_id event_id, uint64_t value);
    int  (*queue_wait_event)(bs_core_display_t *disp, uint32_t queue_id,
                             bs_event_id event_id, uint64_t value);
    int  (*pump_overlay_metal_layer)(bs_core_display_t *disp, void *metal_layer);
    void (*get_live_perf)(const bs_core_display_t *disp, bs_core_live_perf_t *out);
    void (*reset_live_perf)(bs_core_display_t *disp);

    int  (*capture_begin)(bs_core_display_t *disp, const char *out_path);
    int  (*capture_end)(bs_core_display_t *disp);
    int  (*inspect_texture)(bs_core_display_t *disp, bs_tex_id tex_id, uint8_t is_drawable,
                            uint32_t mip_level, uint32_t slice_or_z,
                            bs_core_tex_stats_t *out_stats);
    int  (*snapshot_texture)(bs_core_display_t *disp, bs_tex_id tex_id, uint8_t is_drawable,
                             const char *out_path);
    void (*drain_probe)(bs_core_display_t *disp);
    void (*drain_present)(bs_core_display_t *disp);
} bs_core_display_contract_v1_t;

const bs_core_display_contract_v1_t *bs_core_display_get_contract_v1(void);

#ifdef __cplusplus
}
#endif

#endif /* BS_CORE_DISPLAY_CONTRACT_H */
