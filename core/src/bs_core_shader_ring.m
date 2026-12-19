/*
 * Blacksmith/core/src/bs_core_shader_ring.m
 * Core Lane 3 (core_shader, Layer 3.0b): plain Objective-C (-std=c23 -fno-objc-arc, zero C++).
 *
 * Opaque compiled-asset producer/consumer handoff ring. Owns its private lock,
 * ring storage, bs_waitword_t space/progress waits, and MRC +1 ownership of
 * queued Metal objects; delegates slot installation via an injected callback.
 */
#include "bs_core_shader_internal.h"
#include "bs_bellows_futex.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include "bs_bellows_lock.h"
#include <stdio.h>

#define CORE_SHADER_RING_CAP 1024u

struct core_shader_ring_item {
    uint32_t kind; /* 0 = library, 1 = pso, 2 = compute_pso */
    uint32_t slot;
    uint32_t gen;
    id       obj;  /* +1 owned by ring while queued */
};

struct core_shader_ring {
    bs_nibbler_t           *nibbler;
    bs_lock_t               lock;
    struct core_shader_ring_item items[CORE_SHADER_RING_CAP];
    uint32_t                     w;
    uint32_t                     r;
    uint64_t                     progress_seq;
    bs_waitword_t                ring_space_ww;
    bs_waitword_t                progress_ww;
};

typedef struct ring_space_ctx {
    const core_shader_ring_t *ring;
    const volatile int       *stop_flag;
} ring_space_ctx_t;

typedef struct ring_progress_ctx {
    const core_shader_ring_t *ring;
    uint64_t                  seen_seq;
    const volatile int       *stop_flag;
} ring_progress_ctx_t;

static int ring_space_or_stop_pred(void *ctx) {
    const ring_space_ctx_t *p = (const ring_space_ctx_t *)ctx;
    uint32_t w = __atomic_load_n(&p->ring->w, __ATOMIC_ACQUIRE);
    uint32_t r = __atomic_load_n(&p->ring->r, __ATOMIC_ACQUIRE);
    if ((w - r) < CORE_SHADER_RING_CAP) return 1;
    return (p->stop_flag && __atomic_load_n(p->stop_flag, __ATOMIC_ACQUIRE)) ? 1 : 0;
}

static int ring_progress_or_stop_pred(void *ctx) {
    const ring_progress_ctx_t *p = (const ring_progress_ctx_t *)ctx;
    if (__atomic_load_n(&p->ring->progress_seq, __ATOMIC_ACQUIRE) != p->seen_seq) return 1;
    return (p->stop_flag && __atomic_load_n(p->stop_flag, __ATOMIC_ACQUIRE)) ? 1 : 0;
}

core_shader_ring_t *core_shader_ring_create(bs_nibbler_t *nibbler) {
    core_shader_ring_t *ring = (core_shader_ring_t *)bs_mem_host_calloc(
        NULL, 1u, sizeof(struct core_shader_ring));
    if (!ring) return NULL;
    ring->nibbler       = nibbler;
    ring->lock          = (bs_lock_t)BS_LOCK_INIT;
    ring->ring_space_ww = (bs_waitword_t)BS_WAITWORD_INIT;
    ring->progress_ww   = (bs_waitword_t)BS_WAITWORD_INIT;
    return ring;
}

void core_shader_ring_destroy(core_shader_ring_t *ring) {
    if (!ring) return;
    @autoreleasepool {
        bs_lock_lock(&ring->lock);
        for (uint32_t i = 0u; i < CORE_SHADER_RING_CAP; i++) {
            if (ring->items[i].obj) {
                [ring->items[i].obj release];
                ring->items[i].obj = nil;
            }
        }
        ring->w = 0u;
        ring->r = 0u;
        bs_lock_unlock(&ring->lock);
    }
    bs_mem_host_free(NULL, ring);
}

void core_shader_ring_push(core_shader_ring_t *ring,
                           const volatile int *stop_flag,
                           uint32_t kind, uint32_t slot, uint32_t gen, id obj) {
    if (!ring) return;
    for (;;) {
        bs_lock_lock(&ring->lock);
        uint32_t w = ring->w;
        if ((w - __atomic_load_n(&ring->r, __ATOMIC_ACQUIRE)) < CORE_SHADER_RING_CAP) {
            struct core_shader_ring_item *it = &ring->items[w & (CORE_SHADER_RING_CAP - 1u)];
            it->kind = kind;
            it->slot = slot;
            it->gen  = gen;
            it->obj  = obj ? [obj retain] : nil;
            __atomic_store_n(&ring->w, w + 1u, __ATOMIC_RELEASE);
            bs_lock_unlock(&ring->lock);
            __atomic_fetch_add(&ring->progress_seq, 1ull, __ATOMIC_RELEASE);
            bs_waitword_wake_all(&ring->progress_ww);
            return;
        }
        bs_lock_unlock(&ring->lock);
        if (stop_flag && __atomic_load_n(stop_flag, __ATOMIC_ACQUIRE)) return;
        ring_space_ctx_t pctx = { ring, stop_flag };
        (void)bs_waitword_wait(&ring->ring_space_ww, ring_space_or_stop_pred,
                               &pctx, BS_FUTEX_INFINITE);
    }
}

uint32_t core_shader_ring_drain(core_shader_ring_t *ring,
                                core_shader_ring_install_cb_t install_cb,
                                void *user_ctx,
                                int log_pso_timing) {
    if (!ring || !install_cb) return 0u;
    uint32_t w = __atomic_load_n(&ring->w, __ATOMIC_ACQUIRE);
    uint32_t r = __atomic_load_n(&ring->r, __ATOMIC_ACQUIRE);
    if (__builtin_expect(r == w, 1)) return 0u;

    uint32_t drained   = 0u;
    uint32_t installed = 0u;
    for (;;) {
        uint32_t kind = 0u, slot = 0u, gen = 0u;
        id obj = nil;
        bs_lock_lock(&ring->lock);
        r = ring->r;
        w = ring->w;
        if (r == w) {
            bs_lock_unlock(&ring->lock);
            break;
        }
        struct core_shader_ring_item *slot_it = &ring->items[r & (CORE_SHADER_RING_CAP - 1u)];
        kind         = slot_it->kind;
        slot         = slot_it->slot;
        gen          = slot_it->gen;
        obj          = slot_it->obj; /* takes ring's +1 */
        slot_it->obj = nil;
        __atomic_store_n(&ring->r, r + 1u, __ATOMIC_RELEASE);
        bs_lock_unlock(&ring->lock);
        drained++;

        if (install_cb(user_ctx, kind, slot, gen, obj)) {
            installed++;
            if (kind == 1u && log_pso_timing) {
                bs_nibbler_fault(ring->nibbler, "core.shader", BS_NIB_LEVEL_INFO,
                                 "pso_install_time", __func__, slot, gen,
                                 BS_NIB_FMT_U32, "at_ms", (uint32_t)core_sync_mono_ms());
            }
        }
        [obj release];
    }
    if (drained > 0u) bs_waitword_wake_all(&ring->ring_space_ww);
    return installed;
}

uint64_t core_shader_ring_progress_seq(const core_shader_ring_t *ring) {
    return ring ? __atomic_load_n(&ring->progress_seq, __ATOMIC_ACQUIRE) : 0ull;
}

void core_shader_ring_notify_progress(core_shader_ring_t *ring) {
    if (!ring) return;
    __atomic_fetch_add(&ring->progress_seq, 1ull, __ATOMIC_RELEASE);
    bs_waitword_wake_all(&ring->progress_ww);
}

int core_shader_ring_wait_progress(core_shader_ring_t *ring,
                                   uint64_t seen_seq,
                                   const volatile int *stop_flag,
                                   uint32_t timeout_ms) {
    if (!ring) return BS_FUTEX_INVALID;
    ring_progress_ctx_t pctx = { ring, seen_seq, stop_flag };
    return bs_waitword_wait(&ring->progress_ww, ring_progress_or_stop_pred, &pctx, timeout_ms);
}

void core_shader_ring_wake_stop(core_shader_ring_t *ring) {
    if (!ring) return;
    bs_waitword_wake_all(&ring->ring_space_ww);
    bs_waitword_wake_all(&ring->progress_ww);
}
