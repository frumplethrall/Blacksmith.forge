/*
 * Blacksmith/core/src/bs_core_sync.m
 * Core Lane 1 (boot 1): GPU/CPU completion serials, event-driven waits,
 * opaque generation-tagged MTLEvent/MTLSharedEvent table, and serial-keyed
 * deferred destruction.
 *
 * Plain Objective-C (-std=c23 -fno-objc-arc, zero C++, zero bs_core_internal.h,
 * zero calls to any higher Core lane).
 */
#include "bs_core_sync_lane.h"
#include "bs_core_sync_pool.h"
#include "bs_bellows_futex.h"
#include "bs_bellows_lock.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#define CORE_SYNC_RETIRE_CAP   4096u
#define CORE_SYNC_SLOT_STRIPES 64u
#define CORE_SYNC_REAP_STACK   64u

typedef struct core_sync_event_slot {
    id<MTLEvent> obj;
    uint32_t     gen;
    uint8_t      is_shared;
    uint8_t      in_use;
    uint16_t     _pad;
} core_sync_event_slot_t;

typedef struct core_sync_retire_entry {
    id<MTLEvent> obj;
    uint64_t     retire_serial;
    uint64_t     retire_compute_serial;
} core_sync_retire_entry_t;

struct bs_core_sync {
    id<MTLDevice>            device;
    bs_nibbler_t            *nibbler;
    bs_core_sync_done_cb_t   done_cb;
    void                    *done_ctx;

    id<MTLSharedEvent>       shared_event;
    id<MTLSharedEvent>       compute_event;
    uint32_t                 compute_event_ready;
    bs_lock_t                compute_ev_lock;
    dispatch_queue_t         event_queue;
    MTLSharedEventListener  *event_listener;

    bs_waitword_t            done_ww;
    volatile int             stop_requested;
    uint64_t                 local_done_n;
    uint64_t                 last_submitted_n;
    uint64_t                 compute_submitted_n;

    uint32_t                 live_events;
    core_slot_pool_t         events;
    alignas(128) core_padded_lock_t slot_locks[CORE_SYNC_SLOT_STRIPES];

    alignas(128) bs_lock_t   retire_lock;
    uint32_t                 retire_pending_cnt;
    core_sync_retire_entry_t retire_ring[CORE_SYNC_RETIRE_CAP];
    uint32_t                 retire_head;
    uint32_t                 retire_tail;
    core_sync_retire_entry_t *retire_ovf;
    uint32_t                 retire_ovf_cnt;
    uint32_t                 retire_ovf_cap;
};

typedef struct sync_wait_ctx {
    const bs_core_sync_t *s;
    uint64_t              target;
} sync_wait_ctx_t;

static inline bs_event_id event_id_invalid(void) {
    bs_event_id out = { 0ull };
    return out;
}

static inline bs_event_id event_id_make(uint32_t slot, uint32_t gen) {
    bs_event_id out = { ((uint64_t)gen << 32) | (uint64_t)slot };
    return out;
}

static inline uint32_t event_id_slot(bs_event_id event_id) {
    return (uint32_t)(event_id.raw & 0xFFFFFFFFull);
}

static inline uint32_t event_id_gen(bs_event_id event_id) {
    return (uint32_t)(event_id.raw >> 32);
}

static int sync_frame_pred(void *p) {
    const sync_wait_ctx_t *w = (const sync_wait_ctx_t *)p;
    return (__atomic_load_n(&w->s->local_done_n, __ATOMIC_ACQUIRE) >= w->target ||
            __atomic_load_n(&w->s->stop_requested, __ATOMIC_ACQUIRE) != 0) ? 1 : 0;
}

static int sync_idle_pred(void *p) {
    const sync_wait_ctx_t *w = (const sync_wait_ctx_t *)p;
    return (__atomic_load_n(&w->s->local_done_n, __ATOMIC_ACQUIRE) >= w->target) ? 1 : 0;
}

static void sync_dec_u32_atomic(uint32_t *counter) {
    uint32_t cur = __atomic_load_n(counter, __ATOMIC_RELAXED);
    while (cur > 0u &&
           !__atomic_compare_exchange_n(counter, &cur, cur - 1u,
                                        1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}

static int sync_rel_push(id<MTLEvent> **buf, uint32_t *cnt, uint32_t *cap,
                         id<MTLEvent> *stack_base, id<MTLEvent> ev) {
    if (*cnt >= *cap) {
        uint32_t ncap = (*cap == 0u) ? CORE_SYNC_REAP_STACK : (*cap * 2u);
        id<MTLEvent> *ni = (*buf == stack_base)
                               ? (id<MTLEvent> *)bs_mem_host_alloc(NULL, (uint64_t)ncap * sizeof(*ni), 16u)
                               : (id<MTLEvent> *)bs_mem_host_realloc(NULL, *buf, (uint64_t)ncap * sizeof(*ni), 16u);
        if (!ni) return 0;
        if (*buf == stack_base && *cnt > 0u) {
            (void)bs_mem_copy(NULL, ni, (uint64_t)ncap * sizeof(*ni), *buf, (uint64_t)*cnt * sizeof(*ni));
        }
        *buf = ni;
        *cap = ncap;
    }
    (*buf)[(*cnt)++] = ev;
    return 1;
}

static uint64_t sync_live_compute_done(const bs_core_sync_t *s) {
    if (!s || __atomic_load_n(&s->compute_event_ready, __ATOMIC_ACQUIRE) == 0u ||
        !s->compute_event) {
        return 0ull;
    }
    return s->compute_event.signaledValue;
}

static void sync_reap_drain_locked(bs_core_sync_t *s, uint64_t done_n, uint64_t comp_done,
                                   id<MTLEvent> **rel_buf, uint32_t *rel_cnt, uint32_t *rel_cap,
                                   id<MTLEvent> *rel_stack) {
    uint32_t mask = CORE_SYNC_RETIRE_CAP - 1u;
    uint32_t r = s->retire_head;
    int oom = 0;
    while (r != s->retire_tail) {
        core_sync_retire_entry_t *ep = &s->retire_ring[r & mask];
        if (ep->retire_serial > done_n || ep->retire_compute_serial > comp_done) break;
        if (ep->obj && !sync_rel_push(rel_buf, rel_cnt, rel_cap, rel_stack, ep->obj)) {
            oom = 1;
            break;
        }
        ep->obj = nil;
        r++;
    }
    s->retire_head = r;
    uint32_t w = r;
    while (r != s->retire_tail) {
        core_sync_retire_entry_t e = s->retire_ring[r & mask];
        r++;
        if (!oom && e.retire_serial <= done_n && e.retire_compute_serial <= comp_done) {
            if (!e.obj || sync_rel_push(rel_buf, rel_cnt, rel_cap, rel_stack, e.obj)) continue;
            oom = 1;
        }
        if (w != r - 1u) s->retire_ring[w & mask] = e;
        w++;
    }
    s->retire_tail = w;

    if (s->retire_ovf_cnt > 0u) {
        uint32_t ow = 0u;
        for (uint32_t i = 0u; i < s->retire_ovf_cnt; i++) {
            core_sync_retire_entry_t e = s->retire_ovf[i];
            if (!oom && e.retire_serial <= done_n && e.retire_compute_serial <= comp_done) {
                if (!e.obj || sync_rel_push(rel_buf, rel_cnt, rel_cap, rel_stack, e.obj)) continue;
                oom = 1;
            }
            if (ow != i) s->retire_ovf[ow] = e;
            ow++;
        }
        s->retire_ovf_cnt = ow;
    }
    uint32_t rem = (s->retire_tail - s->retire_head) + s->retire_ovf_cnt;
    __atomic_store_n(&s->retire_pending_cnt, rem, __ATOMIC_RELEASE);
}

static void sync_reap_retired_events(bs_core_sync_t *s, uint64_t done_n) {
    if (!s || __atomic_load_n(&s->retire_pending_cnt, __ATOMIC_ACQUIRE) == 0u) return;
    uint64_t comp_done = (done_n == UINT64_MAX) ? UINT64_MAX : sync_live_compute_done(s);
    id<MTLEvent>  rel_stack[CORE_SYNC_REAP_STACK];
    id<MTLEvent> *rel_buf = rel_stack;
    uint32_t      rel_cnt = 0u, rel_cap = CORE_SYNC_REAP_STACK;
    bs_lock_lock(&s->retire_lock);
    sync_reap_drain_locked(s, done_n, comp_done, &rel_buf, &rel_cnt, &rel_cap, rel_stack);
    bs_lock_unlock(&s->retire_lock);
    for (uint32_t i = 0u; i < rel_cnt; i++) [rel_buf[i] release];
    if (rel_buf != rel_stack) bs_mem_host_free(NULL, rel_buf);
}

static void sync_enqueue_retire(bs_core_sync_t *s, id<MTLEvent> ev,
                                uint64_t retire_serial, uint64_t retire_comp_serial) {
    if (!s || !ev) return;
    uint64_t cur_done = core_sync_live_done_serial(s);
    uint64_t cur_comp = sync_live_compute_done(s);
    if (cur_done >= retire_serial && cur_comp >= retire_comp_serial) {
        [ev release];
        return;
    }
    id<MTLEvent>  rel_stack[CORE_SYNC_REAP_STACK];
    id<MTLEvent> *rel_buf = rel_stack;
    uint32_t      rel_cnt = 0u, rel_cap = CORE_SYNC_REAP_STACK;
    int queued = 0;

    bs_lock_lock(&s->retire_lock);
    if ((s->retire_tail - s->retire_head) >= CORE_SYNC_RETIRE_CAP) {
        sync_reap_drain_locked(s, cur_done, cur_comp, &rel_buf, &rel_cnt, &rel_cap, rel_stack);
    }
    if ((s->retire_tail - s->retire_head) < CORE_SYNC_RETIRE_CAP) {
        uint32_t mask = CORE_SYNC_RETIRE_CAP - 1u;
        s->retire_ring[s->retire_tail & mask].obj                   = ev;
        s->retire_ring[s->retire_tail & mask].retire_serial         = retire_serial;
        s->retire_ring[s->retire_tail & mask].retire_compute_serial = retire_comp_serial;
        s->retire_tail++;
        queued = 1;
    } else {
        uint32_t new_cap = (s->retire_ovf_cap == 0u) ? 64u : (s->retire_ovf_cap * 2u);
        if (s->retire_ovf_cnt >= s->retire_ovf_cap) {
            core_sync_retire_entry_t *grown = (core_sync_retire_entry_t *)bs_mem_host_realloc(
                NULL, s->retire_ovf, (uint64_t)new_cap * sizeof(core_sync_retire_entry_t), 16u);
            if (grown) {
                s->retire_ovf     = grown;
                s->retire_ovf_cap = new_cap;
            }
        }
        if (s->retire_ovf && s->retire_ovf_cnt < s->retire_ovf_cap) {
            s->retire_ovf[s->retire_ovf_cnt].obj                   = ev;
            s->retire_ovf[s->retire_ovf_cnt].retire_serial         = retire_serial;
            s->retire_ovf[s->retire_ovf_cnt].retire_compute_serial = retire_comp_serial;
            s->retire_ovf_cnt++;
            queued = 1;
        }
    }
    uint32_t rem = (s->retire_tail - s->retire_head) + s->retire_ovf_cnt;
    __atomic_store_n(&s->retire_pending_cnt, rem, __ATOMIC_RELEASE);
    bs_lock_unlock(&s->retire_lock);

    for (uint32_t i = 0u; i < rel_cnt; i++) [rel_buf[i] release];
    if (rel_buf != rel_stack) bs_mem_host_free(NULL, rel_buf);
    if (!queued) {
        bs_nibbler_fault(s->nibbler, "core.sync", BS_NIB_LEVEL_ERROR,
                         "retire_ovf_alloc_fail", __func__, 0u, 0u,
                         BS_NIB_FMT_U32, "reaped", rel_cnt);
        [ev release];
    }
}

/* ============================================================================
 * Lifecycle & Core-Private Lane Helpers
 * ============================================================================ */

bs_core_sync_t *core_sync_create(id<MTLDevice> device,
                                 bs_nibbler_t *nibbler,
                                 bs_core_sync_done_cb_t done_cb,
                                 void *done_ctx) {
    if (!device) return NULL;
    bs_core_sync_t *s = (bs_core_sync_t *)bs_mem_host_alloc(NULL, sizeof(bs_core_sync_t), 128u);
    if (!s) return NULL;
    (void)bs_mem_zero(NULL, s, sizeof(bs_core_sync_t));

    s->device          = [device retain];
    s->nibbler         = nibbler;
    s->done_cb         = done_cb;
    s->done_ctx        = done_ctx;
    s->compute_ev_lock = (bs_lock_t)BS_LOCK_INIT;
    s->retire_lock     = (bs_lock_t)BS_LOCK_INIT;
    s->done_ww         = (bs_waitword_t)BS_WAITWORD_INIT;
    for (uint32_t i = 0u; i < CORE_SYNC_SLOT_STRIPES; i++) {
        s->slot_locks[i].lock = (bs_lock_t)BS_LOCK_INIT;
    }

    core_slot_pool_init(&s->events, (uint32_t)sizeof(core_sync_event_slot_t),
                        8u, BS_CORE_SLOT_EVENT);

    @autoreleasepool {
        s->shared_event = [s->device newSharedEvent];
        if (!s->shared_event) {
            core_sync_destroy(s);
            return NULL;
        }
        dispatch_queue_attr_t qattr = dispatch_queue_attr_make_with_qos_class(
            DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
        s->event_queue = dispatch_queue_create("bs.core.gpu_done", qattr);
        if (!s->event_queue) {
            core_sync_destroy(s);
            return NULL;
        }
        s->event_listener = [[MTLSharedEventListener alloc] initWithDispatchQueue:s->event_queue];
        if (!s->event_listener) {
            core_sync_destroy(s);
            return NULL;
        }
    }
    return s;
}

void core_sync_destroy(bs_core_sync_t *s) {
    if (!s) return;
    __atomic_store_n(&s->stop_requested, 1, __ATOMIC_SEQ_CST);
    bs_waitword_wake_all(&s->done_ww);

    if (s->event_queue) {
        dispatch_sync(s->event_queue, ^{});
    }

    @autoreleasepool {
        sync_reap_retired_events(s, UINT64_MAX);
        uint32_t ev_hw = core_slot_pool_high_water(&s->events);
        for (uint32_t i = 1u; i < ev_hw; i++) {
            core_sync_event_slot_t *e = (core_sync_event_slot_t *)core_slot_pool_at(&s->events, i);
            if (e && e->obj) {
                [e->obj release];
                e->obj       = nil;
                e->in_use    = 0u;
                e->is_shared = 0u;
            }
        }
        core_slot_pool_destroy(&s->events);
        s->live_events = 0u;
        if (s->retire_ovf) {
            bs_mem_host_free(NULL, s->retire_ovf);
            s->retire_ovf     = NULL;
            s->retire_ovf_cnt = 0u;
            s->retire_ovf_cap = 0u;
        }
        if (s->event_listener) {
            [s->event_listener release];
            s->event_listener = nil;
        }
        if (s->compute_event) {
            __atomic_store_n(&s->compute_event_ready, 0u, __ATOMIC_RELEASE);
            [s->compute_event release];
            s->compute_event = nil;
        }
        if (s->shared_event) {
            [s->shared_event release];
            s->shared_event = nil;
        }
        if (s->event_queue) {
            dispatch_release(s->event_queue);
            s->event_queue = NULL;
        }
        if (s->device) {
            [s->device release];
            s->device = nil;
        }
    }
    bs_mem_host_free(NULL, s);
}

double core_sync_mono_ms(void) {
    return bs_os_uptime_ms();
}

int core_sync_wait_shared_event(id<MTLSharedEvent> ev,
                                MTLSharedEventListener *listener,
                                uint64_t target,
                                uint32_t timeout_ms,
                                const volatile int *stop_flag) {
    if (!ev) return BS_CORE_ERR_INVALID;
    if (ev.signaledValue >= target) return BS_CORE_OK;
    if (stop_flag && __atomic_load_n(stop_flag, __ATOMIC_ACQUIRE)) return BS_CORE_ERR_DEVICE;
    if (timeout_ms == 0u) return BS_CORE_ERR_DEVICE;
    if (@available(macOS 15.0, *)) {
        if (!stop_flag) {
            BOOL ok = [ev waitUntilSignaledValue:target timeoutMS:timeout_ms];
            return ok ? BS_CORE_OK : BS_CORE_ERR_DEVICE;
        }
        uint64_t now = bs_os_uptime_ns();
        uint64_t add = (uint64_t)timeout_ms * 1000000ull;
        uint64_t deadline_ns = (UINT64_MAX - now < add) ? UINT64_MAX : (now + add);
        for (;;) {
            if (ev.signaledValue >= target) return BS_CORE_OK;
            if (__atomic_load_n(stop_flag, __ATOMIC_ACQUIRE)) return BS_CORE_ERR_DEVICE;
            if (now >= deadline_ns) return BS_CORE_ERR_DEVICE;
            uint64_t rem_ms = (deadline_ns - now + 999999ull) / 1000000ull;
            uint64_t slice  = (rem_ms > 50ull) ? 50ull : rem_ms;
            if ([ev waitUntilSignaledValue:target timeoutMS:slice]) return BS_CORE_OK;
            now = bs_os_uptime_ns();
        }
    }
    if (!listener) return BS_CORE_ERR_INVALID;
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    if (!sem) return BS_CORE_ERR_DEVICE;
    dispatch_retain(sem);
    [ev notifyListener:listener atValue:target block:^(id<MTLSharedEvent> e, uint64_t v) {
        (void)e;
        (void)v;
        dispatch_semaphore_signal(sem);
        dispatch_release(sem);
    }];
    dispatch_time_t dl = dispatch_time(DISPATCH_TIME_NOW, (int64_t)timeout_ms * 1000000ll);
    long wres = dispatch_semaphore_wait(sem, dl);
    dispatch_release(sem);
    return (wres == 0) ? BS_CORE_OK : BS_CORE_ERR_DEVICE;
}

id<MTLSharedEvent> NS_RETURNS_NOT_RETAINED core_sync_graphics_event(const bs_core_sync_t *s) {
    return s ? s->shared_event : nil;
}

id<MTLSharedEvent> NS_RETURNS_NOT_RETAINED core_sync_ensure_compute_event(bs_core_sync_t *s) {
    if (!s || !s->device) return nil;
    if (__atomic_load_n(&s->compute_event_ready, __ATOMIC_ACQUIRE) != 0u) {
        return s->compute_event;
    }
    bs_lock_lock(&s->compute_ev_lock);
    id<MTLSharedEvent> ev = s->compute_event;
    if (!ev) {
        @autoreleasepool {
            ev = [s->device newSharedEvent];
        }
        if (ev) {
            s->compute_event = ev;
            __atomic_store_n(&s->compute_event_ready, 1u, __ATOMIC_RELEASE);
        }
    }
    bs_lock_unlock(&s->compute_ev_lock);
    return ev;
}

MTLSharedEventListener * NS_RETURNS_NOT_RETAINED core_sync_event_listener(const bs_core_sync_t *s) {
    return s ? s->event_listener : nil;
}

dispatch_queue_t NS_RETURNS_NOT_RETAINED core_sync_event_queue(const bs_core_sync_t *s) {
    return s ? s->event_queue : NULL;
}

id<MTLEvent> NS_RETURNS_RETAINED core_sync_copy_event(const bs_core_sync_t *cs,
                                                      bs_event_id event_id,
                                                      int *out_is_shared) {
    if (out_is_shared) *out_is_shared = 0;
    if (!cs || !BS_EVENT_ID_IS_VALID(event_id)) return nil;
    uint32_t slot = event_id_slot(event_id);
    uint32_t gen  = event_id_gen(event_id);
    core_sync_event_slot_t *e = (gen != 0u)
                                    ? (core_sync_event_slot_t *)core_slot_pool_at(&cs->events, slot)
                                    : NULL;
    if (!e) return nil;
    bs_core_sync_t *s = (bs_core_sync_t *)cs;
    id<MTLEvent> ev = nil;
    bs_lock_t *lk = &s->slot_locks[slot & (CORE_SYNC_SLOT_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    if (e->in_use && e->gen == gen && e->obj) {
        ev = [e->obj retain];
        if (out_is_shared) *out_is_shared = (int)e->is_shared;
    }
    bs_lock_unlock(lk);
    return ev;
}

void core_sync_note_graphics_submitted(bs_core_sync_t *s, uint64_t frame_n) {
    if (!s || frame_n == 0ull) return;
    uint64_t prev = __atomic_load_n(&s->last_submitted_n, __ATOMIC_ACQUIRE);
    while (prev < frame_n &&
           !__atomic_compare_exchange_n(&s->last_submitted_n, &prev, frame_n, 1,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {}
}

uint64_t core_sync_next_compute_serial(bs_core_sync_t *s) {
    if (!s) return 0ull;
    return __atomic_add_fetch(&s->compute_submitted_n, 1ull, __ATOMIC_ACQ_REL);
}

uint64_t core_sync_compute_submitted(const bs_core_sync_t *s) {
    return s ? __atomic_load_n(&s->compute_submitted_n, __ATOMIC_ACQUIRE) : 0ull;
}

int core_sync_mark_done(bs_core_sync_t *s, uint64_t frame_n) {
    if (!s || frame_n == 0ull) return 0;
    uint64_t prev = __atomic_load_n(&s->local_done_n, __ATOMIC_ACQUIRE);
    while (prev < frame_n &&
           !__atomic_compare_exchange_n(&s->local_done_n, &prev, frame_n, 1,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {}
    if (prev >= frame_n) return 0;
    bs_waitword_wake_all(&s->done_ww);
    return 1;
}

uint64_t core_sync_live_done_serial(const bs_core_sync_t *s) {
    if (!s) return 0ull;
    uint64_t done = __atomic_load_n(&s->local_done_n, __ATOMIC_ACQUIRE);
    if (s->shared_event) {
        uint64_t sig = s->shared_event.signaledValue;
        if (sig > done) done = sig;
    }
    return done;
}

int core_sync_is_stopped(const bs_core_sync_t *s) {
    return (s && __atomic_load_n(&s->stop_requested, __ATOMIC_ACQUIRE) != 0) ? 1 : 0;
}

void core_sync_flush_event_queue(bs_core_sync_t *s) {
    if (s && s->event_queue) {
        dispatch_sync(s->event_queue, ^{});
    }
}

/* ============================================================================
 * Public C23 Contract Implementation (bs_core_sync_contract_v1_t)
 * ============================================================================ */

static uint64_t sync_v1_poll_done(bs_core_sync_t *s) {
    if (!s) return 0ull;
    if (s->shared_event) {
        uint64_t sig = s->shared_event.signaledValue;
        if (sig > __atomic_load_n(&s->local_done_n, __ATOMIC_RELAXED)) {
            if (core_sync_mark_done(s, sig) && s->done_cb) {
                s->done_cb(s->done_ctx, sig);
            }
        }
    }
    uint64_t done = __atomic_load_n(&s->local_done_n, __ATOMIC_ACQUIRE);
    sync_reap_retired_events(s, done);
    return done;
}

static uint64_t sync_v1_done_serial(const bs_core_sync_t *s) {
    return s ? __atomic_load_n(&s->local_done_n, __ATOMIC_ACQUIRE) : 0ull;
}

static uint64_t sync_v1_submitted_serial(const bs_core_sync_t *s) {
    return s ? __atomic_load_n(&s->last_submitted_n, __ATOMIC_ACQUIRE) : 0ull;
}

static int sync_wait_target(bs_core_sync_t *s, uint64_t target, uint32_t timeout_ms, int abort_on_stop) {
    if (!s) return BS_CORE_ERR_INVALID;
    if (target == 0ull) return BS_CORE_OK;
    uint64_t done = __atomic_load_n(&s->local_done_n, __ATOMIC_ACQUIRE);
    if (done >= target) return BS_CORE_OK;

    done = sync_v1_poll_done(s);
    if (done >= target) return BS_CORE_OK;
    if (abort_on_stop && __atomic_load_n(&s->stop_requested, __ATOMIC_ACQUIRE)) {
        return BS_CORE_ERR_DEVICE;
    }
    if (timeout_ms == 0u) return BS_CORE_ERR_DEVICE;

    uint64_t wait_t0 = bs_nibbler_station_begin(s->nibbler);
    if (@available(macOS 15.0, *)) {
        if (s->shared_event) {
            int wrc = core_sync_wait_shared_event(s->shared_event, s->event_listener, target,
                                                  timeout_ms, abort_on_stop ? &s->stop_requested : NULL);
            if (__builtin_expect(wait_t0 != 0ull, 0)) {
                bs_nibbler_station_end(s->nibbler, "core.contract", "gpu_wait_stall", 8000u, wait_t0,
                                       (uint32_t)target, 0u,
                                       abort_on_stop ? "core_sync_wait_frame" : "core_sync_wait_idle");
            }
            done = sync_v1_poll_done(s);
            if (done < target && !(abort_on_stop && __atomic_load_n(&s->stop_requested, __ATOMIC_ACQUIRE))) {
                bs_nibbler_fault(s->nibbler, "core.sync", BS_NIB_LEVEL_ERROR,
                                 "frame_wait_timeout", __func__, (uint32_t)target, (uint32_t)done,
                                 BS_NIB_FMT_I32, "wrc", (uint32_t)wrc);
            }
            return (done >= target) ? BS_CORE_OK : BS_CORE_ERR_DEVICE;
        }
    }

    sync_wait_ctx_t wctx = { s, target };
    int frc = bs_waitword_wait(&s->done_ww,
                               abort_on_stop ? sync_frame_pred : sync_idle_pred,
                               &wctx, timeout_ms);
    if (__builtin_expect(wait_t0 != 0ull, 0)) {
        bs_nibbler_station_end(s->nibbler, "core.contract", "gpu_wait_stall", 8000u, wait_t0,
                               (uint32_t)target, 0u,
                               abort_on_stop ? "core_sync_wait_frame" : "core_sync_wait_idle");
    }
    done = __atomic_load_n(&s->local_done_n, __ATOMIC_ACQUIRE);
    if (done < target) done = sync_v1_poll_done(s);
    if (done < target && !(abort_on_stop && __atomic_load_n(&s->stop_requested, __ATOMIC_ACQUIRE))) {
        bs_nibbler_fault(s->nibbler, "core.sync", BS_NIB_LEVEL_ERROR,
                         "waitword_timeout", __func__, (uint32_t)target, (uint32_t)done,
                         BS_NIB_FMT_I32, "frc", (uint32_t)frc);
    }
    return (done >= target) ? BS_CORE_OK : BS_CORE_ERR_DEVICE;
}

static int sync_v1_wait_frame(bs_core_sync_t *s, uint64_t target_frame_n, uint32_t timeout_ms) {
    return sync_wait_target(s, target_frame_n, timeout_ms, 1);
}

static int sync_wait_compute_impl(bs_core_sync_t *s, uint64_t target_compute_n,
                                  uint32_t timeout_ms, int abort_on_stop) {
    if (!s) return BS_CORE_ERR_INVALID;
    if (target_compute_n == 0ull) return BS_CORE_OK;
    if (abort_on_stop && __atomic_load_n(&s->stop_requested, __ATOMIC_ACQUIRE)) {
        return BS_CORE_ERR_DEVICE;
    }
    if (__atomic_load_n(&s->compute_submitted_n, __ATOMIC_ACQUIRE) == 0ull) {
        return BS_CORE_ERR_INVALID;
    }
    id<MTLSharedEvent> cev = (__atomic_load_n(&s->compute_event_ready, __ATOMIC_ACQUIRE) != 0u)
                                 ? s->compute_event
                                 : nil;
    if (!cev) {
        bs_nibbler_fault(s->nibbler, "core.sync", BS_NIB_LEVEL_ERROR,
                         "missing_compute_event", __func__, (uint32_t)target_compute_n, 0u,
                         BS_NIB_FMT_U32, "timeout_ms", timeout_ms);
        return BS_CORE_ERR_DEVICE;
    }
    uint64_t t0 = bs_nibbler_station_begin(s->nibbler);
    int rc = core_sync_wait_shared_event(cev, s->event_listener, target_compute_n, timeout_ms,
                                         abort_on_stop ? &s->stop_requested : NULL);
    if (__builtin_expect(t0 != 0ull, 0)) {
        bs_nibbler_station_end(s->nibbler, "core.contract", "gpu_wait_stall", 8000u, t0,
                               (uint32_t)target_compute_n, 0u, __func__);
    }
    if (rc != BS_CORE_OK &&
        !(abort_on_stop && __atomic_load_n(&s->stop_requested, __ATOMIC_ACQUIRE))) {
        bs_nibbler_fault(s->nibbler, "core.sync", BS_NIB_LEVEL_ERROR,
                         "compute_wait_timeout", __func__, (uint32_t)target_compute_n,
                         (uint32_t)cev.signaledValue, BS_NIB_FMT_I32, "rc", (uint32_t)rc);
    }
    if (rc == BS_CORE_OK) {
        sync_reap_retired_events(s, __atomic_load_n(&s->local_done_n, __ATOMIC_ACQUIRE));
    }
    return rc;
}

static int sync_v1_wait_compute(bs_core_sync_t *s, uint64_t target_compute_n, uint32_t timeout_ms) {
    return sync_wait_compute_impl(s, target_compute_n, timeout_ms, 1);
}

static uint64_t sync_v1_wait_idle(bs_core_sync_t *s, uint32_t timeout_ms) {
    if (!s) return 0ull;
    uint64_t target = __atomic_load_n(&s->last_submitted_n, __ATOMIC_ACQUIRE);
    int grc = sync_wait_target(s, target, timeout_ms, 0);
    if (grc != BS_CORE_OK) {
        uint64_t cur_done = __atomic_load_n(&s->local_done_n, __ATOMIC_ACQUIRE);
        bs_nibbler_fault(s->nibbler, "core.sync", BS_NIB_LEVEL_ERROR,
                         "wait_idle_gfx_timeout", __func__, (uint32_t)target, (uint32_t)cur_done,
                         BS_NIB_FMT_U32, "timeout_ms", timeout_ms);
    }
    uint64_t comp_target = __atomic_load_n(&s->compute_submitted_n, __ATOMIC_ACQUIRE);
    if (comp_target > 0ull) {
        int crc = sync_wait_compute_impl(s, comp_target, timeout_ms, 0);
        if (crc != BS_CORE_OK) {
            bs_nibbler_fault(s->nibbler, "core.sync", BS_NIB_LEVEL_ERROR,
                             "wait_idle_comp_timeout", __func__, (uint32_t)comp_target, 0u,
                             BS_NIB_FMT_U32, "timeout_ms", timeout_ms);
        }
    }
    uint64_t done = 0ull;
    @autoreleasepool {
        done = sync_v1_poll_done(s);
    }
    return done;
}

static void sync_v1_request_stop(bs_core_sync_t *s) {
    if (!s) return;
    __atomic_store_n(&s->stop_requested, 1, __ATOMIC_SEQ_CST);
    bs_waitword_wake_all(&s->done_ww);
}

static bs_event_id sync_v1_create_event(bs_core_sync_t *s, uint32_t flags, uint64_t initial_value) {
    if (!s || !s->device) return event_id_invalid();
    id<MTLEvent> ev = nil;
    uint8_t is_shared = (flags & BS_CORE_EVENT_SHARED) ? 1u : 0u;
    @autoreleasepool {
        if (is_shared) {
            id<MTLSharedEvent> sev = [s->device newSharedEvent];
            if (sev) {
                sev.signaledValue = initial_value;
                ev = sev;
            }
        } else {
            ev = [s->device newEvent];
        }
    }
    if (!ev) {
        bs_nibbler_fault(s->nibbler, "core.sync", BS_NIB_LEVEL_ERROR,
                         "event_alloc_fail", __func__, 0u, 0u,
                         BS_NIB_FMT_U32, "shared", (uint32_t)is_shared);
        return event_id_invalid();
    }

    uint32_t slot = core_slot_pool_alloc(&s->events);
    core_sync_event_slot_t *e = (slot != 0u)
                                    ? (core_sync_event_slot_t *)core_slot_pool_at(&s->events, slot)
                                    : NULL;
    if (!e) {
        bs_nibbler_fault(s->nibbler, "core.sync", BS_NIB_LEVEL_ERROR,
                         "event_table_full", __func__, 0u, 0u,
                         BS_NIB_FMT_U32, "cap", CORE_SLOT_POOL_MAX_SLOTS);
        [ev release];
        return event_id_invalid();
    }

    bs_lock_t *lk = &s->slot_locks[slot & (CORE_SYNC_SLOT_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    uint32_t gen = e->gen + 1u;
    if (gen == 0u) gen = 1u;
    e->obj       = ev;
    e->gen       = gen;
    e->is_shared = is_shared;
    e->in_use    = 1u;
    bs_lock_unlock(lk);
    __atomic_fetch_add(&s->live_events, 1u, __ATOMIC_RELAXED);
    return event_id_make(slot, gen);
}

static void sync_v1_destroy_event(bs_core_sync_t *s, bs_event_id event_id, uint64_t retire_after) {
    if (!s || !BS_EVENT_ID_IS_VALID(event_id)) return;
    uint32_t slot = event_id_slot(event_id);
    uint32_t gen  = event_id_gen(event_id);
    core_sync_event_slot_t *e = (gen != 0u)
                                    ? (core_sync_event_slot_t *)core_slot_pool_at(&s->events, slot)
                                    : NULL;
    if (!e) return;

    id<MTLEvent> ev = nil;
    int freed = 0;
    bs_lock_t *lk = &s->slot_locks[slot & (CORE_SYNC_SLOT_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    if (e->in_use && e->gen == gen) {
        ev           = e->obj;
        e->obj       = nil;
        e->gen       = (gen + 1u == 0u) ? 1u : (gen + 1u);
        e->is_shared = 0u;
        e->in_use    = 0u;
        freed        = 1;
    }
    bs_lock_unlock(lk);
    if (freed) {
        sync_dec_u32_atomic(&s->live_events);
        core_slot_pool_free(&s->events, slot);
    }

    if (!ev) return;
    if (retire_after > 0ull) {
        sync_enqueue_retire(s, ev, retire_after, 0ull);
    } else {
        uint64_t g_ser = __atomic_load_n(&s->last_submitted_n, __ATOMIC_ACQUIRE);
        uint64_t c_ser = __atomic_load_n(&s->compute_submitted_n, __ATOMIC_ACQUIRE);
        sync_enqueue_retire(s, ev, g_ser, c_ser);
    }
}

static int sync_v1_event_signal_cpu(bs_core_sync_t *s, bs_event_id event_id, uint64_t value) {
    int is_shared = 0;
    id<MTLEvent> ev = core_sync_copy_event(s, event_id, &is_shared);
    if (!ev) return BS_CORE_ERR_INVALID;
    if (!is_shared) {
        [ev release];
        return BS_CORE_ERR_INVALID;
    }
    ((id<MTLSharedEvent>)ev).signaledValue = value;
    [ev release];
    return BS_CORE_OK;
}

static int sync_v1_event_wait_cpu(bs_core_sync_t *s, bs_event_id event_id, uint64_t value, uint32_t timeout_ms) {
    int is_shared = 0;
    id<MTLEvent> ev = core_sync_copy_event(s, event_id, &is_shared);
    if (!ev) return BS_CORE_ERR_INVALID;
    if (!is_shared) {
        [ev release];
        return BS_CORE_ERR_INVALID;
    }
    int rc = core_sync_wait_shared_event((id<MTLSharedEvent>)ev, s->event_listener,
                                         value, timeout_ms, &s->stop_requested);
    [ev release];
    return rc;
}

static uint64_t sync_v1_event_value(const bs_core_sync_t *cs, bs_event_id event_id) {
    if (!cs || !BS_EVENT_ID_IS_VALID(event_id)) return 0ull;
    uint32_t slot = event_id_slot(event_id);
    uint32_t gen  = event_id_gen(event_id);
    const core_sync_event_slot_t *e = (gen != 0u)
                                          ? (const core_sync_event_slot_t *)core_slot_pool_at(&cs->events, slot)
                                          : NULL;
    if (!e) return 0ull;
    bs_core_sync_t *s = (bs_core_sync_t *)cs;
    bs_lock_t *lk = &s->slot_locks[slot & (CORE_SYNC_SLOT_STRIPES - 1u)].lock;
    uint64_t v = 0ull;
    bs_lock_lock(lk);
    if (e->in_use && e->gen == gen && e->is_shared && e->obj) {
        v = ((id<MTLSharedEvent>)e->obj).signaledValue;
    }
    bs_lock_unlock(lk);
    return v;
}

static void sync_v1_get_stats(const bs_core_sync_t *cs, bs_core_sync_stats_t *out_stats) {
    if (!out_stats) return;
    (void)bs_mem_zero(NULL, out_stats, sizeof(*out_stats));
    if (!cs) return;
    out_stats->done_serial              = __atomic_load_n(&cs->local_done_n, __ATOMIC_ACQUIRE);
    out_stats->submitted_serial         = __atomic_load_n(&cs->last_submitted_n, __ATOMIC_ACQUIRE);
    out_stats->compute_submitted_serial = __atomic_load_n(&cs->compute_submitted_n, __ATOMIC_ACQUIRE);
    out_stats->live_events              = __atomic_load_n(&cs->live_events, __ATOMIC_RELAXED);
    out_stats->retired_events_pending   = __atomic_load_n(&cs->retire_pending_cnt, __ATOMIC_ACQUIRE);
}

static const bs_core_sync_contract_v1_t kCoreSyncContractV1 = {
    .size             = (uint32_t)sizeof(bs_core_sync_contract_v1_t),
    .abi_version      = BS_CORE_SYNC_CONTRACT_ABI_V1,
    .poll_done        = sync_v1_poll_done,
    .done_serial      = sync_v1_done_serial,
    .submitted_serial = sync_v1_submitted_serial,
    .wait_frame       = sync_v1_wait_frame,
    .wait_compute     = sync_v1_wait_compute,
    .wait_idle        = sync_v1_wait_idle,
    .request_stop     = sync_v1_request_stop,
    .create_event     = sync_v1_create_event,
    .destroy_event    = sync_v1_destroy_event,
    .event_signal_cpu = sync_v1_event_signal_cpu,
    .event_wait_cpu   = sync_v1_event_wait_cpu,
    .event_value      = sync_v1_event_value,
    .get_stats        = sync_v1_get_stats,
};

const bs_core_sync_contract_v1_t *bs_core_sync_get_contract_v1(void) {
    return &kCoreSyncContractV1;
}
