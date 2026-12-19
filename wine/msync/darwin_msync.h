/*
 * Blacksmith/wine/msync/darwin_msync.h
 * Sealed macOS cross-process shared-memory NT synchronization engine.
 *
 * Pure C11 public API: ZERO Wine headers, ZERO static inline, ZERO mutable globals.
 * Backed by a single sparse shared-memory region + Apple Silicon
 * os_sync_wait_on_address / os_sync_wake_by_address (XNU shared ulock).
 */
#ifndef DARWIN_MSYNC_H
#define DARWIN_MSYNC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct darwin_msync darwin_msync_t;

typedef enum darwin_msync_type {
    DMSYNC_TYPE_NONE      = 0u,
    DMSYNC_TYPE_INTERNAL  = 1u,
    DMSYNC_TYPE_EVENT     = 2u,
    DMSYNC_TYPE_MUTEX     = 3u,
    DMSYNC_TYPE_SEMAPHORE = 4u,
} darwin_msync_type_t;

typedef enum darwin_msync_rc {
    DMSYNC_OK         = 0,
    DMSYNC_TIMEOUT    = 1,
    DMSYNC_ABANDONED  = 2,
    DMSYNC_ALERTED    = 3,
    DMSYNC_OVERFLOW   = -1,
    DMSYNC_NOT_OWNED  = -2,
    DMSYNC_INVALID    = -3,
    DMSYNC_FULL       = -4,
    DMSYNC_ERR_IO     = -5,
} darwin_msync_rc_t;

#define DMSYNC_TIMEOUT_INFINITE UINT64_MAX
#define DMSYNC_MAX_WAIT_OBJS    64u

/* Server side: create and initialize a fresh shared-memory region at fd (truncating/sizing it).
 * Takes ownership of nothing; caller manages fd lifetime after unmapping. */
darwin_msync_t *darwin_msync_create_from_fd(int fd);

/* Client side: attach to an already-initialized shared-memory region at fd. */
darwin_msync_t *darwin_msync_attach_fd(int fd);

/* Unmap and free the local handle (does not close the underlying fd). */
void darwin_msync_destroy(darwin_msync_t *ctx);

/* Server-side slot allocation & destruction (1-based slot ID; 0 = invalid). */
uint32_t darwin_msync_alloc_semaphore(darwin_msync_t *ctx, uint32_t initial, uint32_t max_count);
uint32_t darwin_msync_alloc_event(darwin_msync_t *ctx, uint32_t manual_reset, uint32_t signaled, uint32_t is_internal);
uint32_t darwin_msync_alloc_mutex(darwin_msync_t *ctx, uint32_t owner_tid, uint32_t count);
void     darwin_msync_free_slot(darwin_msync_t *ctx, uint32_t slot);

/* Semaphore operations. */
int darwin_msync_release_semaphore(darwin_msync_t *ctx, uint32_t slot, uint32_t add_count, uint32_t *out_prev);
int darwin_msync_query_semaphore(darwin_msync_t *ctx, uint32_t slot, uint32_t *out_count, uint32_t *out_max);

/* Event operations (works for both EVENT and INTERNAL slots). */
int darwin_msync_set_event(darwin_msync_t *ctx, uint32_t slot, int32_t *out_prev);
int darwin_msync_reset_event(darwin_msync_t *ctx, uint32_t slot, int32_t *out_prev);
int darwin_msync_pulse_event(darwin_msync_t *ctx, uint32_t slot, int32_t *out_prev);
int darwin_msync_query_event(darwin_msync_t *ctx, uint32_t slot, uint32_t *out_manual, int32_t *out_signaled);

/* Mutex operations. */
int darwin_msync_release_mutex(darwin_msync_t *ctx, uint32_t slot, uint32_t caller_tid, int32_t *out_prev_count);
int darwin_msync_query_mutex(darwin_msync_t *ctx, uint32_t slot, uint32_t caller_tid,
                             int32_t *out_current_count, uint32_t *out_owned, uint32_t *out_abandoned);
int darwin_msync_abandon_mutex(darwin_msync_t *ctx, uint32_t slot, uint32_t dead_tid);

/* Wait operations:
 * - wait_all == 0: WaitAny (returns DMSYNC_OK or DMSYNC_ABANDONED with *out_index = 0..count-1;
 *                           returns DMSYNC_ALERTED if alert_slot != 0 signaled;
 *                           returns DMSYNC_TIMEOUT on expiry).
 * - wait_all != 0: WaitAll (returns DMSYNC_OK or DMSYNC_ABANDONED when all count objects acquired atomically;
 *                           returns DMSYNC_ALERTED if alert_slot != 0 signaled;
 *                           returns DMSYNC_TIMEOUT on expiry).
 * - timeout_ns: relative nanoseconds from call start (0 = poll only, DMSYNC_TIMEOUT_INFINITE = infinite). */
int darwin_msync_wait(darwin_msync_t *ctx, uint32_t caller_tid,
                      uint32_t count, const uint32_t *slots, uint32_t wait_all,
                      uint32_t alert_slot, uint64_t timeout_ns, uint32_t *out_index);

/* Per-handle diagnostic counter: number of wasted direct wakeups (woke from kernel sleep
 * without acquiring a signaled object). Pure read-only telemetry. */
uint64_t darwin_msync_spurious_wakes(const darwin_msync_t *ctx);

#ifdef __cplusplus
}
#endif

#endif /* DARWIN_MSYNC_H */
