/*
 * Blacksmith/nibbler/contract/bs_nibbler_contract.h
 * Sealed Pure-C23 Write-Only Tap & HUD Snapshot Pull Contract for Nibbler (Rev 25 Kind 4).
 *
 * Shopkeep constructs bs_nibbler_t via bs_nibbler_create() and hands Forge, Spine,
 * Casts, and Core lanes this const tap table alone (never Patrons).
 *   - ZERO constructors or destructors on this table (Shopkeep-only lifecycle)
 *   - Write-only telemetry taps; a Nibbler failure never fails its host
 *   - Seqlock HUD snapshot publish (write-only) + lock-free pull (for core_display)
 *   - Pure C23: ZERO Metal, ZERO Objective-C, ZERO OS headers, ZERO static inline
 */
#ifndef BS_NIBBLER_CONTRACT_H
#define BS_NIBBLER_CONTRACT_H

#include "bs_abi_hud_snapshot.h"
#include "bs_nibbler.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_NIBBLER_TAP_CONTRACT_ABI_V1 1u

typedef struct bs_nibbler_tap_contract_v1 {
    uint32_t abi_version;
    uint32_t struct_size;

    /* Lock-free mode read & station timer start (0 overhead when OFF) */
    uint32_t (*get_mode)(const bs_nibbler_t *nib);
    uint64_t (*station_begin)(const bs_nibbler_t *nib);

    /* Write-only telemetry, dwell, frame, teardown, and recreate taps */
    void (*fault)(bs_nibbler_t *nib, const char *domain, bs_nibbler_level_t level,
                  const char *reason, const char *op, uint32_t slot, uint32_t gen,
                  uint32_t fmt_kind, const char *detail_tag, uint32_t detail_u);
    void (*fault_ex)(bs_nibbler_t *nib, const char *domain, bs_nibbler_level_t level,
                     uint8_t bucket, uint32_t code, const char *reason, const char *op,
                     uint32_t slot, uint32_t gen, uint32_t fmt_kind,
                     const char *detail_tag, uint32_t detail_u);
    void (*fault_custom)(bs_nibbler_t *nib, const char *domain, bs_nibbler_level_t level,
                         uint8_t bucket, uint32_t code, const char *reason, const char *op,
                         uint32_t slot, uint32_t gen, bs_nibbler_detail_fmt_cb_t fmt_fn,
                         uint32_t detail_u);
    void (*station_end)(bs_nibbler_t *nib, const char *domain, const char *station,
                        uint32_t default_thresh_us, uint64_t t0_ns,
                        uint32_t slot, uint32_t gen, const char *op);
    void (*emit_station)(bs_nibbler_t *nib, const char *domain, const char *station,
                         uint32_t default_thresh_us, uint64_t dur_us,
                         uint32_t slot, uint32_t gen, const char *op);
    int  (*wants_frame_sample)(const bs_nibbler_t *nib, uint64_t frame_n);
    void (*emit_frame)(bs_nibbler_t *nib, const char *domain,
                       const bs_nibbler_frame_sample_t *sample);
    void (*emit_teardown_leak)(bs_nibbler_t *nib, const char *domain, uint32_t metric_id,
                               uint32_t live_count, uint32_t first_slot, uint32_t last_slot);
    void (*emit_recreate)(bs_nibbler_t *nib, const char *domain, uint32_t code, const char *op,
                          uint32_t slot, uint32_t gen, uint32_t width, uint32_t height);
    void (*request_summary)(bs_nibbler_t *nib, uint32_t reason_code);
    void (*flush)(bs_nibbler_t *nib);

    /* Seqlock HUD snapshot: write-only publish + lock-free pull (core_display) */
    void (*publish_hud_snapshot)(bs_nibbler_t *nib, const bs_hud_snapshot_t *snap);
    int  (*read_hud_snapshot)(const bs_nibbler_t *nib, bs_hud_snapshot_t *out_snap);

    /* Lock-free named counter tap (0 overhead when OFF; static .rodata domain & name) */
    void (*add_counter)(bs_nibbler_t *nib, const char *domain, const char *name, uint64_t delta);
} bs_nibbler_tap_contract_v1_t;

const bs_nibbler_tap_contract_v1_t *bs_nibbler_get_tap_contract_v1(void);

#ifdef __cplusplus
}
#endif

#endif /* BS_NIBBLER_CONTRACT_H */
