/*
 * Blacksmith/forge/contract/bs_forge_sync_contract.h
 * Forge Doorway: forge_sync -> core_sync direct A -> B (Rev 25 Kind 6).
 *
 * Pure-C23 const function-pointer table resolving once at boot/create time
 * straight into Core Lane 1 (core_sync) for GPU completion serials, event-driven
 * waits, and opaque generation-tagged bs_event_id lifecycle — ZERO Spine hop,
 * ZERO forwarding wrappers, ZERO per-call lookup.
 *
 * ZERO Metal, Objective-C, Swift, C++, guest-API, or Core internal headers.
 */
#ifndef BS_FORGE_SYNC_CONTRACT_H
#define BS_FORGE_SYNC_CONTRACT_H

#include "bs_core_abi.h"
#include "bs_abi_handles.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_FORGE_SYNC_CONTRACT_ABI_V1 1u
#define BS_FORGE_SERVICE_SYNC_V1      "forge.sync.v1"

struct bs_core_sync;

typedef struct bs_forge_sync_contract_v1 {
    uint32_t size;
    uint32_t abi_version;

    /* Direct A -> B into core_sync (resolved once at boot, zero wrappers) */
    uint64_t    (*poll_done)(struct bs_core_sync *sync);
    uint64_t    (*done_serial)(const struct bs_core_sync *sync);
    uint64_t    (*submitted_serial)(const struct bs_core_sync *sync);
    int         (*wait_frame)(struct bs_core_sync *sync, uint64_t target_frame_n, uint32_t timeout_ms);
    int         (*wait_compute)(struct bs_core_sync *sync, uint64_t target_compute_n, uint32_t timeout_ms);
    uint64_t    (*wait_idle)(struct bs_core_sync *sync, uint32_t timeout_ms);
    void        (*request_stop)(struct bs_core_sync *sync);

    bs_event_id (*create_event)(struct bs_core_sync *sync, uint32_t flags, uint64_t initial_value);
    void        (*destroy_event)(struct bs_core_sync *sync, bs_event_id event_id, uint64_t retire_after);
    int         (*event_signal_cpu)(struct bs_core_sync *sync, bs_event_id event_id, uint64_t value);
    int         (*event_wait_cpu)(struct bs_core_sync *sync, bs_event_id event_id,
                                  uint64_t value, uint32_t timeout_ms);
    uint64_t    (*event_value)(const struct bs_core_sync *sync, bs_event_id event_id);

    void        (*get_stats)(const struct bs_core_sync *sync, bs_core_sync_stats_t *out_stats);
} bs_forge_sync_contract_v1_t;

/* Boot-published handle + direct const doorway ("forge.sync.v1"). */
typedef struct bs_forge_sync_service_v1 {
    uint32_t                           size;
    uint32_t                           abi_version; /* BS_FORGE_SYNC_CONTRACT_ABI_V1 */
    struct bs_core_sync               *sync;
    const bs_forge_sync_contract_v1_t *vt;
} bs_forge_sync_service_v1_t;

/* Populates `out` at boot/create time with direct core_sync pointers (zero wrappers). Returns 0 on OK. */
int bs_forge_sync_resolve_v1(bs_forge_sync_contract_v1_t *out);

#ifdef __cplusplus
}
#endif

#endif /* BS_FORGE_SYNC_CONTRACT_H */
