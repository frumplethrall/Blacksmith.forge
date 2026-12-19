/*
 * Blacksmith/core/contract/bs_core_sync_contract.h
 * Pure-C23 Core Sync Lane Contract (core_sync, Core Lane 1 / boot 1).
 *
 * ZERO Metal, Objective-C, Swift, C++, Forge, or guest-API headers.
 * Owns GPU/CPU completion serials, event-driven waits, and opaque
 * generation-tagged GPU events (bs_event_id) with serial-keyed deferred
 * destruction.
 */
#ifndef BS_CORE_SYNC_CONTRACT_H
#define BS_CORE_SYNC_CONTRACT_H

#include "bs_core_abi.h"
#include "bs_abi_handles.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_CORE_SYNC_CONTRACT_ABI_V1 1u

typedef struct bs_core_sync bs_core_sync_t;

typedef void (*bs_core_sync_done_cb_t)(void *user_ctx, uint64_t serial);

typedef struct bs_core_sync_contract_v1 {
    uint32_t size;
    uint32_t abi_version;

    uint64_t    (*poll_done)(bs_core_sync_t *sync);
    uint64_t    (*done_serial)(const bs_core_sync_t *sync);
    uint64_t    (*submitted_serial)(const bs_core_sync_t *sync);
    int         (*wait_frame)(bs_core_sync_t *sync, uint64_t target_frame_n, uint32_t timeout_ms);
    int         (*wait_compute)(bs_core_sync_t *sync, uint64_t target_compute_n, uint32_t timeout_ms);
    uint64_t    (*wait_idle)(bs_core_sync_t *sync, uint32_t timeout_ms);
    void        (*request_stop)(bs_core_sync_t *sync);

    bs_event_id (*create_event)(bs_core_sync_t *sync, uint32_t flags, uint64_t initial_value);
    void        (*destroy_event)(bs_core_sync_t *sync, bs_event_id event_id, uint64_t retire_after);
    int         (*event_signal_cpu)(bs_core_sync_t *sync, bs_event_id event_id, uint64_t value);
    int         (*event_wait_cpu)(bs_core_sync_t *sync, bs_event_id event_id, uint64_t value, uint32_t timeout_ms);
    uint64_t    (*event_value)(const bs_core_sync_t *sync, bs_event_id event_id);

    void        (*get_stats)(const bs_core_sync_t *sync, bs_core_sync_stats_t *out_stats);
} bs_core_sync_contract_v1_t;

const bs_core_sync_contract_v1_t *bs_core_sync_get_contract_v1(void);

#ifdef __cplusplus
}
#endif

#endif /* BS_CORE_SYNC_CONTRACT_H */
