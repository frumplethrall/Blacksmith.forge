/*
 * Blacksmith/core/src/bs_core_sync_lane.h
 * Core-private Objective-C interface for Core Lane 1 (core_sync, boot 1).
 *
 * Consumed strictly by higher Core lanes (.m / unconverted .mm) and the
 * composition root (bs_core.mm today, Shopkeep later). Pure C/Objective-C
 * declarations (zero C++) so both -fno-objc-arc .m and -fobjc-arc .mm files
 * can include it safely with explicit ARC/MRC ownership annotations.
 */
#ifndef BS_CORE_SYNC_LANE_H
#define BS_CORE_SYNC_LANE_H

#include "bs_core_sync_contract.h"
#include "bs_nibbler.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <dispatch/dispatch.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Boot / teardown (called by composition root only) */
bs_core_sync_t *core_sync_create(id<MTLDevice> device,
                                 bs_nibbler_t *nibbler,
                                 bs_core_sync_done_cb_t done_cb,
                                 void *done_ctx);
void            core_sync_destroy(bs_core_sync_t *sync);

/* Monotonic uptime clock in milliseconds */
double core_sync_mono_ms(void);

/* Generic kernel-level wait on any MTLSharedEvent (zero polling) */
int core_sync_wait_shared_event(id<MTLSharedEvent> ev,
                                MTLSharedEventListener *listener,
                                uint64_t target,
                                uint32_t timeout_ms,
                                const volatile int *stop_flag);

/* Borrowed (+0) Metal handles owned for the lifetime of core_sync */
id<MTLSharedEvent> NS_RETURNS_NOT_RETAINED       core_sync_graphics_event(const bs_core_sync_t *sync);
id<MTLSharedEvent> NS_RETURNS_NOT_RETAINED       core_sync_ensure_compute_event(bs_core_sync_t *sync);
MTLSharedEventListener * NS_RETURNS_NOT_RETAINED core_sync_event_listener(const bs_core_sync_t *sync);
dispatch_queue_t NS_RETURNS_NOT_RETAINED         core_sync_event_queue(const bs_core_sync_t *sync);

/* Retained (+1) lookup of a user-created event; ARC adopts, MRC must [ev release] */
id<MTLEvent> NS_RETURNS_RETAINED core_sync_copy_event(const bs_core_sync_t *sync,
                                                      bs_event_id event_id,
                                                      int *out_is_shared);

/* Serial progression and teardown barrier for higher Core lanes */
void     core_sync_note_graphics_submitted(bs_core_sync_t *sync, uint64_t frame_n);
uint64_t core_sync_next_compute_serial(bs_core_sync_t *sync);
uint64_t core_sync_compute_submitted(const bs_core_sync_t *sync);
int      core_sync_mark_done(bs_core_sync_t *sync, uint64_t frame_n);
uint64_t core_sync_live_done_serial(const bs_core_sync_t *sync);
int      core_sync_is_stopped(const bs_core_sync_t *sync);
void     core_sync_flush_event_queue(bs_core_sync_t *sync);

#ifdef __cplusplus
}
#endif

#endif /* BS_CORE_SYNC_LANE_H */
