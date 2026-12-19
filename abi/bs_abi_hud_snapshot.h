/*
 * Blacksmith/abi/bs_abi_hud_snapshot.h
 * Header-only pure-C23 shared HUD telemetry snapshot layout.
 *
 * Shared across Nibbler (seqlock publisher), core_display (lock-free puller),
 * Shopkeep/Host, and window/ (CoreText HUD renderer).
 *
 * Rev 25 abi/ invariants:
 *   - Pure C23 header-only: ZERO functions, ZERO state, ZERO Metal, ZERO OS calls.
 *   - Includes ONLY C standard headers (<stdint.h>).
 */
#ifndef BS_ABI_HUD_SNAPSHOT_H
#define BS_ABI_HUD_SNAPSHOT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_HUD_GRAPH_SAMPLES 128u

typedef struct bs_hud_snapshot {
    char     gpu_name[64];
    char     cpu_name[64];
    char     renderer_tag[32];  /* e.g. "VK->MTL4" */
    char     driver_tag[48];    /* e.g. "Blacksmith C4 · macOS 27" */
    char     upscaler_tag[24];  /* e.g. "Native", "MFX-T", "DLSS->MFX" */
    uint32_t render_w;
    uint32_t render_h;
    float    fps_active;
    float    fps_avg;
    float    fps_1pct_low;
    float    fps_min;
    float    frame_ms;
    float    gpu_ms;
    float    cpu_pct;
    uint32_t vram_mb;
    uint32_t ram_mb;
    uint32_t graph_count;                    /* 0..BS_HUD_GRAPH_SAMPLES */
    float    graph_ms[BS_HUD_GRAPH_SAMPLES]; /* Oldest -> newest per-frame ms */
    char     temper_tag[64];                 /* Active Temper machine summary (live or override) */
    uint32_t temper_overridden;              /* 0 = live hardware Temper, 1 = dev override active */
} bs_hud_snapshot_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_ABI_HUD_SNAPSHOT_H */
