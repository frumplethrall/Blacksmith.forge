/*
 * Blacksmith/forge/src/bs_forge_async.h
 * Opaque multi-producer / multi-consumer P-core async worker pool.
 * Strictly decoupled from Forge host internals via injected dispatch callback.
 */
#ifndef BS_FORGE_ASYNC_H
#define BS_FORGE_ASYNC_H

#include <stdint.h>

typedef struct bs_forge_async bs_forge_async_t;

typedef void (*bs_forge_async_dispatch_fn)(void *ctx, uint32_t target_subsys_id,
                                           uint32_t job_kind, const void *data,
                                           uint32_t len);

typedef struct bs_forge_async_stats {
    uint64_t jobs_submitted;
    uint64_t jobs_completed;
    uint64_t jobs_dropped;
    uint32_t workers_active;
    uint32_t workers_peak;
    uint32_t workers_max;
} bs_forge_async_stats_t;

bs_forge_async_t *bs_forge_async_create(uint32_t min_workers, uint32_t max_workers,
                                        uint32_t super_cores, uint32_t queue_cap,
                                        bs_forge_async_dispatch_fn dispatch,
                                        void *dispatch_ctx);
void bs_forge_async_destroy(bs_forge_async_t *pool);
int  bs_forge_async_enqueue(bs_forge_async_t *pool, uint32_t target_subsys_id,
                            uint32_t job_kind, const void *data, uint32_t len);
void bs_forge_async_flush(bs_forge_async_t *pool);
void bs_forge_async_get_stats(const bs_forge_async_t *pool, bs_forge_async_stats_t *out);

#endif /* BS_FORGE_ASYNC_H */
