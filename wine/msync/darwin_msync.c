/*
 * Blacksmith/wine/msync/darwin_msync.c
 * Sealed macOS cross-process shared-memory NT synchronization engine.
 *
 * Uses a single sparse mmap'd shared-memory region + Apple Silicon XNU
 * os_sync_wait_on_address / os_sync_wake_by_address (OS_SYNC_*_SHARED).
 * ZERO Wine headers, ZERO per-object FDs, ZERO mutable globals.
 */
#include "darwin_msync.h"
#include "bs_bellows_mem_ops.h"

#include <errno.h>
#include <os/clock.h>
#include <os/os_sync_wait_on_address.h>
#include <stdatomic.h>
#include <stddef.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define DMSYNC_MAGIC       0x444D5359u /* "DMSY" */
#define DMSYNC_VERSION     1u
#define DMSYNC_SLOT_CAP    65536u
#define DMSYNC_WAITER_CAP  2048u
#define DMSYNC_NODE_CAP    16384u
#define DMSYNC_SPIN_ITERS  32u
#define DMSYNC_MAX_EFAULTS 8u

typedef struct darwin_msync_slot {
    _Alignas(64) _Atomic uint32_t lock;
    _Atomic uint32_t wake_seq;
    uint32_t         type;          /* darwin_msync_type_t */
    uint32_t         flags;         /* event: bit0=manual_reset; mutex: bit0=abandoned */
    uint32_t         val;           /* sem: count; event: 0/1; mutex: recursion count */
    uint32_t         aux;           /* sem: max_count; mutex: owner_tid */
    uint32_t         direct_waiters;
    uint32_t         mw_head;       /* 1-based head index into nodes[] */
    uint32_t         pulse_gen;     /* incremented on manual-reset PulseEvent */
    uint32_t         pulse_credits; /* set on auto-reset PulseEvent when waiters exist */
    uint32_t         next_free;     /* free-list link when type == NONE */
    uint32_t         mw_waiters;    /* active multi-waiter refs attached to this slot */
    uint32_t         pending_free;  /* 1 = deferred push to slot_free_head when all waiters exit */
    uint32_t         gen;           /* monotonic slot generation (catches recycle races) */
    uint32_t         pad[2];
} darwin_msync_slot_t;
_Static_assert(sizeof(darwin_msync_slot_t) == 64, "slot must be 64 bytes");

typedef struct darwin_msync_waiter {
    _Alignas(64) _Atomic uint32_t woke;
    uint32_t         next_free;
    uint32_t         pad[14];
} darwin_msync_waiter_t;
_Static_assert(sizeof(darwin_msync_waiter_t) == 64, "waiter must be 64 bytes");

typedef struct darwin_msync_node {
    uint32_t next_node;  /* next node on same slot's mw_head list */
    uint32_t waiter_idx; /* 1-based index into waiters[] */
    uint32_t slot_idx;   /* 1-based slot index */
    union {
        uint32_t next_free; /* node pool free-list (when unallocated) */
        uint32_t reg_seq;   /* slot->wake_seq snapshot at registration (when attached) */
    };
} darwin_msync_node_t;
_Static_assert(sizeof(darwin_msync_node_t) == 16, "node must be 16 bytes");

typedef struct darwin_msync_header {
    _Alignas(4096) _Atomic uint32_t magic;
    uint32_t         version;
    uint32_t         slot_cap;
    uint32_t         waiter_cap;
    uint32_t         node_cap;
    uint32_t         pad0[11];

    _Atomic uint32_t alloc_lock;
    uint32_t         slot_bump;
    uint32_t         slot_free_head;
    uint32_t         pad1[13];

    _Atomic uint32_t pool_lock;
    uint32_t         waiter_bump;
    uint32_t         waiter_free_head;
    uint32_t         node_bump;
    uint32_t         node_free_head;
    uint32_t         pad2[11];
} darwin_msync_header_t;
_Static_assert(sizeof(darwin_msync_header_t) == 4096, "header must be 4096 bytes");

typedef struct darwin_msync_shm {
    darwin_msync_header_t hdr;
    darwin_msync_slot_t   slots[DMSYNC_SLOT_CAP];
    darwin_msync_waiter_t waiters[DMSYNC_WAITER_CAP];
    darwin_msync_node_t   nodes[DMSYNC_NODE_CAP];
} darwin_msync_shm_t;

struct darwin_msync {
    darwin_msync_shm_t *shm;
    size_t              map_size;
    _Atomic uint64_t    spurious_wakes;
};

uint64_t darwin_msync_spurious_wakes(const darwin_msync_t *ctx) {
    if (!ctx) return 0ull;
    return atomic_load_explicit(&ctx->spurious_wakes, memory_order_relaxed);
}

static uint64_t now_ns(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

static uint64_t compute_deadline_ns(uint64_t timeout_ns, int *out_has_deadline) {
    if (timeout_ns == DMSYNC_TIMEOUT_INFINITE) {
        *out_has_deadline = 0;
        return 0ull;
    }
    if (timeout_ns == 0u) {
        *out_has_deadline = 1;
        return 0ull;
    }
    uint64_t now = now_ns();
    if (timeout_ns >= UINT64_MAX - now) {
        *out_has_deadline = 0;
        return 0ull;
    }
    *out_has_deadline = 1;
    return now + timeout_ns;
}

static void cpu_yield(void) {
#if defined(__aarch64__)
    __asm__ __volatile__("yield" ::: "memory");
#else
    __asm__ __volatile__("" ::: "memory");
#endif
}

/* 3-state cross-process futex micro-lock (0=free, 1=locked, 2=contended). */
static void mlock_acquire(_Atomic uint32_t *lk) {
    uint32_t expected = 0u;
    if (__builtin_expect(atomic_compare_exchange_strong_explicit(
            lk, &expected, 1u, memory_order_acquire, memory_order_relaxed), 1)) {
        return;
    }
    for (uint32_t i = 0u; i < DMSYNC_SPIN_ITERS; i++) {
        if (atomic_load_explicit(lk, memory_order_relaxed) == 0u) {
            expected = 0u;
            if (atomic_compare_exchange_weak_explicit(
                    lk, &expected, 1u, memory_order_acquire, memory_order_relaxed)) {
                return;
            }
        }
        cpu_yield();
    }
    for (;;) {
        if (atomic_exchange_explicit(lk, 2u, memory_order_acquire) == 0u) {
            return;
        }
        (void)os_sync_wait_on_address((void *)lk, 2ull, sizeof(uint32_t),
                                      OS_SYNC_WAIT_ON_ADDRESS_SHARED);
    }
}

static void mlock_release(_Atomic uint32_t *lk) {
    if (__builtin_expect(atomic_exchange_explicit(lk, 0u, memory_order_release) == 2u, 0)) {
        (void)os_sync_wake_by_address_any((void *)lk, sizeof(uint32_t),
                                          OS_SYNC_WAKE_BY_ADDRESS_SHARED);
    }
}

static darwin_msync_slot_t *get_slot(darwin_msync_t *ctx, uint32_t slot) {
    if (!ctx || !ctx->shm || slot == 0u || slot >= ctx->shm->hdr.slot_cap) return NULL;
    return &ctx->shm->slots[slot];
}

static void push_slot_to_freelist(darwin_msync_shm_t *shm, uint32_t slot) {
    darwin_msync_slot_t *s = &shm->slots[slot];
    mlock_acquire(&shm->hdr.alloc_lock);
    s->next_free = shm->hdr.slot_free_head;
    shm->hdr.slot_free_head = slot;
    mlock_release(&shm->hdr.alloc_lock);
}

static int slot_try_complete_deferred_free_locked(darwin_msync_slot_t *s) {
    if (s->pending_free && s->direct_waiters == 0u && s->mw_waiters == 0u) {
        s->pending_free = 0u;
        return 1;
    }
    return 0;
}

/* Caller holds s->lock. Returns 1 if deferred free is complete and caller must push `slot`. */
static int slot_release_direct_waiter_locked(darwin_msync_slot_t *s) {
    if (s->direct_waiters > 0u) s->direct_waiters--;
    if (s->direct_waiters == 0u && s->mw_waiters == 0u) s->pulse_credits = 0u;
    return slot_try_complete_deferred_free_locked(s);
}

static int slot_release_multi_waiter_locked(darwin_msync_slot_t *s) {
    if (s->mw_waiters > 0u) s->mw_waiters--;
    if (s->direct_waiters == 0u && s->mw_waiters == 0u) s->pulse_credits = 0u;
    return slot_try_complete_deferred_free_locked(s);
}

/* Pop up to `cap` multi-waiters registered strictly before `target_seq` (caller holds s->lock).
 * Newly registered waiters (reg_seq >= target_seq) remain untouched on s->mw_head, preventing
 * livelock if woken waiters immediately re-register on the same slot. */
static uint32_t collect_multi_waiters_locked(darwin_msync_shm_t *shm, darwin_msync_slot_t *s,
                                             uint32_t target_seq, uint32_t *out_w, uint32_t cap,
                                             int *out_has_more) {
    uint32_t n = 0u;
    uint32_t *pp = &s->mw_head;
    while (*pp != 0u && *pp < shm->hdr.node_cap) {
        uint32_t cur = *pp;
        darwin_msync_node_t *nd = &shm->nodes[cur];
        if ((int32_t)(target_seq - nd->reg_seq) > 0) {
            *pp = nd->next_node;
            nd->next_node = 0u;
            uint32_t w = nd->waiter_idx;
            if (w != 0u && w < shm->hdr.waiter_cap) {
                atomic_store_explicit(&shm->waiters[w].woke, 1u, memory_order_release);
                out_w[n++] = w;
                if (n == cap) break;
            }
        } else {
            pp = &nd->next_node;
        }
    }
    if (out_has_more) {
        *out_has_more = (n == cap && *pp != 0u && *pp < shm->hdr.node_cap) ? 1 : 0;
    }
    return n;
}

/* Drain and wake ALL multi-waiters registered before `target_seq` in 64-waiter batches. */
static void wake_all_multi_waiters(darwin_msync_shm_t *shm, darwin_msync_slot_t *s, uint32_t target_seq) {
    uint32_t wake_w[64];
    int has_more = 1;
    while (has_more) {
        has_more = 0;
        mlock_acquire(&s->lock);
        uint32_t n = collect_multi_waiters_locked(shm, s, target_seq, wake_w, 64u, &has_more);
        mlock_release(&s->lock);
        for (uint32_t i = 0u; i < n; i++) {
            (void)os_sync_wake_by_address_all((void *)&shm->waiters[wake_w[i]].woke,
                                              sizeof(uint32_t), OS_SYNC_WAKE_BY_ADDRESS_SHARED);
        }
        if (n == 0u) break;
    }
}

static void attach_node_locked(darwin_msync_shm_t *shm, darwin_msync_slot_t *s,
                               uint32_t sid, uint32_t waiter_idx, uint32_t node_idx) {
    shm->nodes[node_idx].waiter_idx = waiter_idx;
    shm->nodes[node_idx].slot_idx   = sid;
    shm->nodes[node_idx].reg_seq    = atomic_load_explicit(&s->wake_seq, memory_order_relaxed);
    shm->nodes[node_idx].next_node  = s->mw_head;
    s->mw_head = node_idx;
    s->mw_waiters++;
}

static uint32_t alloc_waiter_block(darwin_msync_shm_t *shm) {
    mlock_acquire(&shm->hdr.pool_lock);
    uint32_t w = 0u;
    if (shm->hdr.waiter_free_head != 0u) {
        w = shm->hdr.waiter_free_head;
        shm->hdr.waiter_free_head = shm->waiters[w].next_free;
    } else if (shm->hdr.waiter_bump < shm->hdr.waiter_cap) {
        w = shm->hdr.waiter_bump++;
    }
    if (w != 0u) {
        atomic_store_explicit(&shm->waiters[w].woke, 0u, memory_order_relaxed);
        shm->waiters[w].next_free = 0u;
    }
    mlock_release(&shm->hdr.pool_lock);
    return w;
}

static void free_waiter_block(darwin_msync_shm_t *shm, uint32_t w) {
    if (w == 0u || w >= shm->hdr.waiter_cap) return;
    mlock_acquire(&shm->hdr.pool_lock);
    shm->waiters[w].next_free = shm->hdr.waiter_free_head;
    shm->hdr.waiter_free_head = w;
    mlock_release(&shm->hdr.pool_lock);
}

static uint32_t alloc_node(darwin_msync_shm_t *shm) {
    mlock_acquire(&shm->hdr.pool_lock);
    uint32_t n = 0u;
    if (shm->hdr.node_free_head != 0u) {
        n = shm->hdr.node_free_head;
        shm->hdr.node_free_head = shm->nodes[n].next_free;
    } else if (shm->hdr.node_bump < shm->hdr.node_cap) {
        n = shm->hdr.node_bump++;
    }
    if (n != 0u) {
        shm->nodes[n].next_node  = 0u;
        shm->nodes[n].waiter_idx = 0u;
        shm->nodes[n].slot_idx   = 0u;
        shm->nodes[n].next_free  = 0u;
    }
    mlock_release(&shm->hdr.pool_lock);
    return n;
}

static void free_node(darwin_msync_shm_t *shm, uint32_t n) {
    if (n == 0u || n >= shm->hdr.node_cap) return;
    mlock_acquire(&shm->hdr.pool_lock);
    shm->nodes[n].next_free = shm->hdr.node_free_head;
    shm->hdr.node_free_head = n;
    mlock_release(&shm->hdr.pool_lock);
}

static void unlink_node_from_slot(darwin_msync_shm_t *shm, uint32_t slot_idx, uint32_t node_idx) {
    darwin_msync_slot_t *s = &shm->slots[slot_idx];
    mlock_acquire(&s->lock);
    uint32_t *pp = &s->mw_head;
    while (*pp != 0u && *pp < shm->hdr.node_cap) {
        if (*pp == node_idx) {
            *pp = shm->nodes[node_idx].next_node;
            shm->nodes[node_idx].next_node = 0u;
            break;
        }
        pp = &shm->nodes[*pp].next_node;
    }
    int do_free = slot_release_multi_waiter_locked(s);
    mlock_release(&s->lock);
    free_node(shm, node_idx);
    if (do_free) push_slot_to_freelist(shm, slot_idx);
}

/* ============================================================================
 * Lifecycle
 * ============================================================================ */
darwin_msync_t *darwin_msync_create_from_fd(int fd) {
    if (fd < 0) return NULL;
    size_t sz = sizeof(darwin_msync_shm_t);
    if (ftruncate(fd, (off_t)sz) != 0) return NULL;
    void *mem = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) return NULL;

    darwin_msync_shm_t *shm = (darwin_msync_shm_t *)mem;
    /* Zero the entire shm region (header + slots + waiters + nodes) so reused fds
     * never retain stale slot locks or wait-list links from a prior instance. */
    (void)bs_mem_zero(NULL, shm, sz);
    shm->hdr.version     = DMSYNC_VERSION;
    shm->hdr.slot_cap    = DMSYNC_SLOT_CAP;
    shm->hdr.waiter_cap  = DMSYNC_WAITER_CAP;
    shm->hdr.node_cap    = DMSYNC_NODE_CAP;
    shm->hdr.slot_bump   = 1u;
    shm->hdr.waiter_bump = 1u;
    shm->hdr.node_bump   = 1u;
    atomic_store_explicit(&shm->hdr.alloc_lock, 0u, memory_order_release);
    atomic_store_explicit(&shm->hdr.pool_lock,  0u, memory_order_release);
    atomic_store_explicit(&shm->hdr.magic, DMSYNC_MAGIC, memory_order_release);

    darwin_msync_t *ctx = (darwin_msync_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*ctx));
    if (!ctx) {
        munmap(mem, sz);
        return NULL;
    }
    ctx->shm      = shm;
    ctx->map_size = sz;
    return ctx;
}

darwin_msync_t *darwin_msync_attach_fd(int fd) {
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || (size_t)st.st_size < sizeof(darwin_msync_shm_t)) return NULL;
    size_t sz = sizeof(darwin_msync_shm_t);
    void *mem = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) return NULL;

    darwin_msync_shm_t *shm = (darwin_msync_shm_t *)mem;
    if (atomic_load_explicit(&shm->hdr.magic, memory_order_acquire) != DMSYNC_MAGIC ||
        shm->hdr.version != DMSYNC_VERSION ||
        shm->hdr.slot_cap != DMSYNC_SLOT_CAP ||
        shm->hdr.waiter_cap != DMSYNC_WAITER_CAP ||
        shm->hdr.node_cap != DMSYNC_NODE_CAP) {
        munmap(mem, sz);
        return NULL;
    }

    darwin_msync_t *ctx = (darwin_msync_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*ctx));
    if (!ctx) {
        munmap(mem, sz);
        return NULL;
    }
    ctx->shm      = shm;
    ctx->map_size = sz;
    return ctx;
}

void darwin_msync_destroy(darwin_msync_t *ctx) {
    if (!ctx) return;
    if (ctx->shm && ctx->map_size > 0u) {
        munmap(ctx->shm, ctx->map_size);
    }
    bs_mem_host_free(NULL, ctx);
}

/* ============================================================================
 * Server-side Slot Allocation
 * ============================================================================ */
static uint32_t alloc_raw_slot(darwin_msync_t *ctx) {
    if (!ctx || !ctx->shm) return 0u;
    darwin_msync_shm_t *shm = ctx->shm;
    mlock_acquire(&shm->hdr.alloc_lock);
    uint32_t idx = 0u;
    if (shm->hdr.slot_free_head != 0u) {
        idx = shm->hdr.slot_free_head;
        shm->hdr.slot_free_head = shm->slots[idx].next_free;
    } else if (shm->hdr.slot_bump < shm->hdr.slot_cap) {
        idx = shm->hdr.slot_bump++;
    }
    mlock_release(&shm->hdr.alloc_lock);
    return idx;
}

static uint32_t alloc_init_slot(darwin_msync_t *ctx, uint32_t type, uint32_t flags,
                                uint32_t val, uint32_t aux) {
    uint32_t idx = alloc_raw_slot(ctx);
    if (idx == 0u) return 0u;
    darwin_msync_slot_t *s = &ctx->shm->slots[idx];
    mlock_acquire(&s->lock);
    s->type           = type;
    s->flags          = flags;
    s->val            = val;
    s->aux            = aux;
    s->direct_waiters = 0u;
    s->mw_head        = 0u;
    s->mw_waiters     = 0u;
    s->pulse_gen      = 0u;
    s->pulse_credits  = 0u;
    s->pending_free   = 0u;
    s->next_free      = 0u;
    s->gen++;
    atomic_fetch_add_explicit(&s->wake_seq, 1u, memory_order_release);
    mlock_release(&s->lock);
    return idx;
}

uint32_t darwin_msync_alloc_semaphore(darwin_msync_t *ctx, uint32_t initial, uint32_t max_count) {
    if (!ctx || max_count == 0u || initial > max_count) return 0u;
    return alloc_init_slot(ctx, DMSYNC_TYPE_SEMAPHORE, 0u, initial, max_count);
}

uint32_t darwin_msync_alloc_event(darwin_msync_t *ctx, uint32_t manual_reset, uint32_t signaled, uint32_t is_internal) {
    if (!ctx) return 0u;
    return alloc_init_slot(ctx, is_internal ? DMSYNC_TYPE_INTERNAL : DMSYNC_TYPE_EVENT,
                           manual_reset ? 1u : 0u, signaled ? 1u : 0u, 0u);
}

uint32_t darwin_msync_alloc_mutex(darwin_msync_t *ctx, uint32_t owner_tid, uint32_t count) {
    if (!ctx) return 0u;
    if ((owner_tid == 0u) != (count == 0u)) return 0u;
    return alloc_init_slot(ctx, DMSYNC_TYPE_MUTEX, 0u, count, owner_tid);
}

void darwin_msync_free_slot(darwin_msync_t *ctx, uint32_t slot) {
    darwin_msync_slot_t *s = get_slot(ctx, slot);
    if (!s) return;

    uint32_t direct     = 0u;
    int      has_mw     = 0;
    uint32_t target_seq = 0u;
    int      push_now   = 0;

    mlock_acquire(&s->lock);
    if (s->type == DMSYNC_TYPE_NONE) {
        mlock_release(&s->lock);
        return;
    }
    s->type          = DMSYNC_TYPE_NONE;
    s->val           = 0u;
    s->aux           = 0u;
    s->flags         = 0u;
    s->pulse_credits = 0u;
    s->gen++;
    target_seq = atomic_fetch_add_explicit(&s->wake_seq, 1u, memory_order_release) + 1u;
    direct     = s->direct_waiters;
    has_mw     = (s->mw_head != 0u);
    if (s->direct_waiters == 0u && s->mw_waiters == 0u) {
        s->pending_free = 0u;
        push_now = 1;
    } else {
        s->pending_free = 1u;
    }
    mlock_release(&s->lock);

    if (direct > 0u) {
        (void)os_sync_wake_by_address_all((void *)&s->wake_seq, sizeof(uint32_t),
                                          OS_SYNC_WAKE_BY_ADDRESS_SHARED);
    }
    if (has_mw) {
        wake_all_multi_waiters(ctx->shm, s, target_seq);
    }
    if (push_now) {
        push_slot_to_freelist(ctx->shm, slot);
    }
}

/* ============================================================================
 * Semaphore Operations
 * ============================================================================ */
int darwin_msync_release_semaphore(darwin_msync_t *ctx, uint32_t slot, uint32_t add_count, uint32_t *out_prev) {
    darwin_msync_slot_t *s = get_slot(ctx, slot);
    if (!s || add_count == 0u) return DMSYNC_INVALID;

    uint32_t direct     = 0u;
    int      has_mw     = 0;
    uint32_t target_seq = 0u;
    int rc = DMSYNC_OK;

    mlock_acquire(&s->lock);
    if (s->type != DMSYNC_TYPE_SEMAPHORE) {
        rc = DMSYNC_INVALID;
    } else if (add_count > s->aux - s->val) {
        rc = DMSYNC_OVERFLOW;
    } else {
        if (out_prev) *out_prev = s->val;
        s->val += add_count;
        target_seq = atomic_fetch_add_explicit(&s->wake_seq, 1u, memory_order_release) + 1u;
        direct     = s->direct_waiters;
        has_mw     = (s->mw_head != 0u);
    }
    mlock_release(&s->lock);

    if (rc == DMSYNC_OK) {
        if (direct > 0u) {
            if (add_count >= direct) {
                (void)os_sync_wake_by_address_all((void *)&s->wake_seq, sizeof(uint32_t),
                                                  OS_SYNC_WAKE_BY_ADDRESS_SHARED);
            } else {
                for (uint32_t wi = 0u; wi < add_count; wi++) {
                    if (os_sync_wake_by_address_any((void *)&s->wake_seq, sizeof(uint32_t),
                                                    OS_SYNC_WAKE_BY_ADDRESS_SHARED) < 0 &&
                        errno == ENOENT) {
                        break;
                    }
                }
            }
        }
        if (has_mw) wake_all_multi_waiters(ctx->shm, s, target_seq);
    }
    return rc;
}

int darwin_msync_query_semaphore(darwin_msync_t *ctx, uint32_t slot, uint32_t *out_count, uint32_t *out_max) {
    darwin_msync_slot_t *s = get_slot(ctx, slot);
    if (!s) return DMSYNC_INVALID;
    int rc = DMSYNC_OK;
    mlock_acquire(&s->lock);
    if (s->type != DMSYNC_TYPE_SEMAPHORE) {
        rc = DMSYNC_INVALID;
    } else {
        if (out_count) *out_count = s->val;
        if (out_max)   *out_max   = s->aux;
    }
    mlock_release(&s->lock);
    return rc;
}

/* ============================================================================
 * Event Operations
 * ============================================================================ */
int darwin_msync_set_event(darwin_msync_t *ctx, uint32_t slot, int32_t *out_prev) {
    darwin_msync_slot_t *s = get_slot(ctx, slot);
    if (!s) return DMSYNC_INVALID;

    uint32_t direct     = 0u;
    uint32_t manual     = 0u;
    int      has_mw     = 0;
    uint32_t target_seq = 0u;
    int rc = DMSYNC_OK;

    mlock_acquire(&s->lock);
    if (s->type != DMSYNC_TYPE_EVENT && s->type != DMSYNC_TYPE_INTERNAL) {
        rc = DMSYNC_INVALID;
    } else {
        if (out_prev) *out_prev = (int32_t)s->val;
        s->val = 1u;
        s->pulse_credits = 0u;
        manual     = s->flags & 1u;
        target_seq = atomic_fetch_add_explicit(&s->wake_seq, 1u, memory_order_release) + 1u;
        direct     = s->direct_waiters;
        has_mw     = (s->mw_head != 0u);
    }
    mlock_release(&s->lock);

    if (rc == DMSYNC_OK) {
        if (direct > 0u) {
            if (manual) {
                (void)os_sync_wake_by_address_all((void *)&s->wake_seq, sizeof(uint32_t),
                                                  OS_SYNC_WAKE_BY_ADDRESS_SHARED);
            } else {
                (void)os_sync_wake_by_address_any((void *)&s->wake_seq, sizeof(uint32_t),
                                                  OS_SYNC_WAKE_BY_ADDRESS_SHARED);
            }
        }
        if (has_mw) wake_all_multi_waiters(ctx->shm, s, target_seq);
    }
    return rc;
}

int darwin_msync_reset_event(darwin_msync_t *ctx, uint32_t slot, int32_t *out_prev) {
    darwin_msync_slot_t *s = get_slot(ctx, slot);
    if (!s) return DMSYNC_INVALID;
    int rc = DMSYNC_OK;
    mlock_acquire(&s->lock);
    if (s->type != DMSYNC_TYPE_EVENT && s->type != DMSYNC_TYPE_INTERNAL) {
        rc = DMSYNC_INVALID;
    } else {
        if (out_prev) *out_prev = (int32_t)s->val;
        s->val = 0u;
        s->pulse_credits = 0u;
    }
    mlock_release(&s->lock);
    return rc;
}

int darwin_msync_pulse_event(darwin_msync_t *ctx, uint32_t slot, int32_t *out_prev) {
    darwin_msync_slot_t *s = get_slot(ctx, slot);
    if (!s) return DMSYNC_INVALID;

    uint32_t direct     = 0u;
    uint32_t manual     = 0u;
    int      has_mw     = 0;
    uint32_t target_seq = 0u;
    int rc = DMSYNC_OK;

    mlock_acquire(&s->lock);
    if (s->type != DMSYNC_TYPE_EVENT && s->type != DMSYNC_TYPE_INTERNAL) {
        rc = DMSYNC_INVALID;
    } else {
        if (out_prev) *out_prev = (int32_t)s->val;
        s->val = 0u;
        manual = s->flags & 1u;
        direct = s->direct_waiters;
        has_mw = (s->mw_head != 0u);
        if (direct > 0u || has_mw) {
            s->pulse_gen++;
            if (!manual) s->pulse_credits = 1u;
            target_seq = atomic_fetch_add_explicit(&s->wake_seq, 1u, memory_order_release) + 1u;
        }
    }
    mlock_release(&s->lock);

    if (rc == DMSYNC_OK) {
        if (direct > 0u) {
            if (manual) {
                (void)os_sync_wake_by_address_all((void *)&s->wake_seq, sizeof(uint32_t),
                                                  OS_SYNC_WAKE_BY_ADDRESS_SHARED);
            } else {
                (void)os_sync_wake_by_address_any((void *)&s->wake_seq, sizeof(uint32_t),
                                                  OS_SYNC_WAKE_BY_ADDRESS_SHARED);
            }
        }
        if (has_mw) wake_all_multi_waiters(ctx->shm, s, target_seq);
    }
    return rc;
}

int darwin_msync_query_event(darwin_msync_t *ctx, uint32_t slot, uint32_t *out_manual, int32_t *out_signaled) {
    darwin_msync_slot_t *s = get_slot(ctx, slot);
    if (!s) return DMSYNC_INVALID;
    int rc = DMSYNC_OK;
    mlock_acquire(&s->lock);
    if (s->type != DMSYNC_TYPE_EVENT && s->type != DMSYNC_TYPE_INTERNAL) {
        rc = DMSYNC_INVALID;
    } else {
        if (out_manual)   *out_manual   = s->flags & 1u;
        if (out_signaled) *out_signaled = (int32_t)s->val;
    }
    mlock_release(&s->lock);
    return rc;
}

/* ============================================================================
 * Mutex Operations
 * ============================================================================ */
int darwin_msync_release_mutex(darwin_msync_t *ctx, uint32_t slot, uint32_t caller_tid, int32_t *out_prev_count) {
    darwin_msync_slot_t *s = get_slot(ctx, slot);
    if (!s || caller_tid == 0u) return DMSYNC_INVALID;

    uint32_t direct     = 0u;
    int      has_mw     = 0;
    uint32_t target_seq = 0u;
    int      woke_free  = 0;
    int rc = DMSYNC_OK;

    mlock_acquire(&s->lock);
    if (s->type != DMSYNC_TYPE_MUTEX) {
        rc = DMSYNC_INVALID;
    } else if (s->val == 0u || s->aux != caller_tid) {
        rc = DMSYNC_NOT_OWNED;
    } else {
        if (out_prev_count) *out_prev_count = 1 - (int32_t)s->val;
        s->val--;
        if (s->val == 0u) {
            s->aux     = 0u;
            target_seq = atomic_fetch_add_explicit(&s->wake_seq, 1u, memory_order_release) + 1u;
            direct     = s->direct_waiters;
            has_mw     = (s->mw_head != 0u);
            woke_free  = 1;
        }
    }
    mlock_release(&s->lock);

    if (rc == DMSYNC_OK && woke_free) {
        if (direct > 0u) {
            (void)os_sync_wake_by_address_any((void *)&s->wake_seq, sizeof(uint32_t),
                                              OS_SYNC_WAKE_BY_ADDRESS_SHARED);
        }
        if (has_mw) wake_all_multi_waiters(ctx->shm, s, target_seq);
    }
    return rc;
}

int darwin_msync_query_mutex(darwin_msync_t *ctx, uint32_t slot, uint32_t caller_tid,
                             int32_t *out_current_count, uint32_t *out_owned, uint32_t *out_abandoned) {
    darwin_msync_slot_t *s = get_slot(ctx, slot);
    if (!s) return DMSYNC_INVALID;
    int rc = DMSYNC_OK;
    mlock_acquire(&s->lock);
    if (s->type != DMSYNC_TYPE_MUTEX) {
        rc = DMSYNC_INVALID;
    } else {
        uint32_t ab = s->flags & 1u;
        if (out_abandoned) *out_abandoned = ab;
        if (ab) {
            if (out_owned)         *out_owned         = 0u;
            if (out_current_count) *out_current_count = 1;
        } else {
            if (out_owned)         *out_owned         = (s->val > 0u && s->aux == caller_tid) ? 1u : 0u;
            if (out_current_count) *out_current_count = 1 - (int32_t)s->val;
        }
    }
    mlock_release(&s->lock);
    return rc;
}

int darwin_msync_abandon_mutex(darwin_msync_t *ctx, uint32_t slot, uint32_t dead_tid) {
    darwin_msync_slot_t *s = get_slot(ctx, slot);
    if (!s || dead_tid == 0u) return DMSYNC_INVALID;

    uint32_t direct      = 0u;
    int      has_mw      = 0;
    uint32_t target_seq  = 0u;
    int      did_abandon = 0;

    int rc = DMSYNC_OK;
    mlock_acquire(&s->lock);
    if (s->type != DMSYNC_TYPE_MUTEX) {
        rc = DMSYNC_INVALID;
    } else if (s->val > 0u && s->aux == dead_tid) {
        s->val      = 0u;
        s->aux      = 0u;
        s->flags   |= 1u; /* abandoned */
        target_seq  = atomic_fetch_add_explicit(&s->wake_seq, 1u, memory_order_release) + 1u;
        direct      = s->direct_waiters;
        has_mw      = (s->mw_head != 0u);
        did_abandon = 1;
    }
    mlock_release(&s->lock);

    if (did_abandon) {
        if (direct > 0u) {
            (void)os_sync_wake_by_address_any((void *)&s->wake_seq, sizeof(uint32_t),
                                              OS_SYNC_WAKE_BY_ADDRESS_SHARED);
        }
        if (has_mw) wake_all_multi_waiters(ctx->shm, s, target_seq);
    }
    return rc;
}

/* ============================================================================
 * Acquire Helpers (caller holds s->lock)
 * Returns: 1 = signaled/acquirable, 2 = acquirable + abandoned mutex, 0 = not signaled
 * ============================================================================ */
static int slot_is_signaled_locked(const darwin_msync_slot_t *s, uint32_t caller_tid, uint32_t start_pgen) {
    switch (s->type) {
        case DMSYNC_TYPE_SEMAPHORE:
            return (s->val > 0u) ? 1 : 0;
        case DMSYNC_TYPE_EVENT:
        case DMSYNC_TYPE_INTERNAL:
            if (s->val != 0u) return 1;
            if ((s->flags & 1u) != 0u) {
                return (s->pulse_gen != start_pgen) ? 1 : 0;
            }
            return (s->pulse_gen != start_pgen && s->pulse_credits > 0u) ? 1 : 0;
        case DMSYNC_TYPE_MUTEX:
            if (s->val == 0u) return (s->flags & 1u) ? 2 : 1;
            if (s->aux == caller_tid) {
                return (s->val < UINT32_MAX) ? 1 : 0;
            }
            return 0;
        default:
            return 0;
    }
}

/* Consume / acquire a slot known to be signaled (caller holds s->lock).
 * Returns DMSYNC_OK or DMSYNC_ABANDONED. */
static int slot_acquire_locked(darwin_msync_slot_t *s, uint32_t caller_tid) {
    switch (s->type) {
        case DMSYNC_TYPE_SEMAPHORE:
            s->val--;
            return DMSYNC_OK;
        case DMSYNC_TYPE_EVENT:
        case DMSYNC_TYPE_INTERNAL:
            if ((s->flags & 1u) == 0u) {
                if (s->val != 0u) s->val = 0u;
                else if (s->pulse_credits > 0u) s->pulse_credits--;
            }
            return DMSYNC_OK;
        case DMSYNC_TYPE_MUTEX: {
            int ab = 0;
            if (s->val == 0u) {
                ab = (s->flags & 1u) ? 1 : 0;
                s->flags &= ~1u;
                s->aux = caller_tid;
                s->val = 1u;
            } else {
                s->val++;
            }
            return ab ? DMSYNC_ABANDONED : DMSYNC_OK;
        }
        default:
            return DMSYNC_INVALID;
    }
}

static int sleep_on_word(_Atomic uint32_t *word, uint32_t expected, uint64_t deadline,
                         int has_deadline, uint32_t *efault_streak) {
    int r = 0;
    if (!has_deadline) {
        r = os_sync_wait_on_address((void *)word, (uint64_t)expected, sizeof(uint32_t),
                                    OS_SYNC_WAIT_ON_ADDRESS_SHARED);
    } else {
        uint64_t t = now_ns();
        if (t >= deadline) return DMSYNC_TIMEOUT;
        uint64_t rem = deadline - t;
        if (rem == 0u) return DMSYNC_TIMEOUT;
        r = os_sync_wait_on_address_with_timeout((void *)word, (uint64_t)expected, sizeof(uint32_t),
                                                 OS_SYNC_WAIT_ON_ADDRESS_SHARED,
                                                 OS_CLOCK_MACH_ABSOLUTE_TIME, rem);
    }
    if (r >= 0) {
        if (efault_streak) *efault_streak = 0u;
        return DMSYNC_OK;
    }
    int err = errno;
    if (err == ETIMEDOUT) return DMSYNC_TIMEOUT;
    if (err == EINTR) return DMSYNC_OK;
    if (err == EFAULT && efault_streak && *efault_streak < DMSYNC_MAX_EFAULTS) {
        (*efault_streak)++;
        return DMSYNC_OK;
    }
    return DMSYNC_ERR_IO;
}

/* Fast path: single object, non-alertable (the 99% hot path for DOOM Eternal's job semaphores!). */
static int wait_single_fast(darwin_msync_t *ctx, uint32_t caller_tid, uint32_t slot,
                            uint64_t timeout_ns, uint32_t *out_index) {
    darwin_msync_slot_t *s = get_slot(ctx, slot);
    if (!s) return DMSYNC_INVALID;

    int has_deadline = 0;
    uint64_t deadline = compute_deadline_ns(timeout_ns, &has_deadline);

    mlock_acquire(&s->lock);
    if (s->type == DMSYNC_TYPE_NONE || (s->type == DMSYNC_TYPE_MUTEX && caller_tid == 0u)) {
        mlock_release(&s->lock);
        return DMSYNC_INVALID;
    }
    uint32_t start_pgen = s->pulse_gen;
    uint32_t start_gen  = s->gen;
    if (slot_is_signaled_locked(s, caller_tid, start_pgen)) {
        int rc = slot_acquire_locked(s, caller_tid);
        mlock_release(&s->lock);
        if (out_index) *out_index = 0u;
        return rc;
    }
    if (has_deadline && timeout_ns == 0u) {
        mlock_release(&s->lock);
        return DMSYNC_TIMEOUT;
    }

    s->direct_waiters++;
    uint32_t efaults = 0u;
    for (;;) {
        uint32_t seq = atomic_load_explicit(&s->wake_seq, memory_order_acquire);
        mlock_release(&s->lock);

        int src = sleep_on_word(&s->wake_seq, seq, deadline, has_deadline, &efaults);

        mlock_acquire(&s->lock);
        if (s->type == DMSYNC_TYPE_NONE || s->gen != start_gen) {
            int do_free = slot_release_direct_waiter_locked(s);
            mlock_release(&s->lock);
            if (do_free) push_slot_to_freelist(ctx->shm, slot);
            return DMSYNC_INVALID;
        }
        if (slot_is_signaled_locked(s, caller_tid, start_pgen)) {
            int rc = slot_acquire_locked(s, caller_tid);
            int do_free = slot_release_direct_waiter_locked(s);
            mlock_release(&s->lock);
            if (do_free) push_slot_to_freelist(ctx->shm, slot);
            if (out_index) *out_index = 0u;
            return rc;
        }
        if (src == DMSYNC_ERR_IO || src == DMSYNC_TIMEOUT || (has_deadline && now_ns() >= deadline)) {
            int do_free = slot_release_direct_waiter_locked(s);
            mlock_release(&s->lock);
            if (do_free) push_slot_to_freelist(ctx->shm, slot);
            return (src == DMSYNC_ERR_IO) ? DMSYNC_ERR_IO : DMSYNC_TIMEOUT;
        }
        atomic_fetch_add_explicit(&ctx->spurious_wakes, 1ull, memory_order_relaxed);
    }
}

typedef struct {
    const uint32_t *slots;
    const uint32_t *pgen;
    const uint32_t *gen;
    uint32_t tid;
    uint32_t count;
    uint32_t total;
    uint32_t alert_slot;
} wait_any_view_t;

static int wait_any_register_nodes(darwin_msync_shm_t *shm, const wait_any_view_t *v,
                                   uint32_t w, uint32_t *nodes, uint32_t *out_reg_cnt,
                                   int *out_rc, uint32_t *out_idx) {
    uint32_t reg_cnt = 0u;
    int won = 0;
    for (uint32_t i = 0u; i < v->total; i++) {
        uint32_t sid = v->slots[i];
        int dup = 0;
        for (uint32_t p = 0u; p < i; p++) {
            if (v->slots[p] == sid) { dup = 1; break; }
        }
        if (dup) continue;
        uint32_t nd = alloc_node(shm);
        if (nd == 0u) { *out_rc = DMSYNC_FULL; won = 1; break; }
        darwin_msync_slot_t *s = &shm->slots[sid];
        mlock_acquire(&s->lock);
        if (s->type == DMSYNC_TYPE_NONE || s->gen != v->gen[i]) {
            mlock_release(&s->lock);
            free_node(shm, nd);
            *out_rc = DMSYNC_INVALID;
            won = 1;
            break;
        }
        if (slot_is_signaled_locked(s, v->tid, v->pgen[i])) {
            int is_alert = (v->alert_slot && i == v->count);
            *out_rc = is_alert ? DMSYNC_ALERTED : slot_acquire_locked(s, v->tid);
            if (!is_alert) *out_idx = i;
            mlock_release(&s->lock);
            free_node(shm, nd);
            won = 1;
            break;
        }
        attach_node_locked(shm, s, sid, w, nd);
        mlock_release(&s->lock);
        nodes[reg_cnt++] = nd;
    }
    *out_reg_cnt = reg_cnt;
    return won;
}

static int wait_any_scan_slots(darwin_msync_shm_t *shm, const wait_any_view_t *v,
                               int *out_rc, uint32_t *out_idx) {
    for (uint32_t i = 0u; i < v->total; i++) {
        darwin_msync_slot_t *s = &shm->slots[v->slots[i]];
        mlock_acquire(&s->lock);
        if (s->type == DMSYNC_TYPE_NONE || s->gen != v->gen[i]) {
            mlock_release(&s->lock);
            *out_rc = DMSYNC_INVALID;
            return 1;
        }
        if (slot_is_signaled_locked(s, v->tid, v->pgen[i])) {
            int is_alert = (v->alert_slot && i == v->count);
            *out_rc = is_alert ? DMSYNC_ALERTED : slot_acquire_locked(s, v->tid);
            if (!is_alert) *out_idx = i;
            mlock_release(&s->lock);
            return 1;
        }
        mlock_release(&s->lock);
    }
    return 0;
}

/* Multi-object / alertable WaitAny using zero-spin shared waiter registration. */
static int wait_any_multi(darwin_msync_t *ctx, uint32_t caller_tid,
                          uint32_t count, const uint32_t *slots, uint32_t alert_slot,
                          uint64_t timeout_ns, uint32_t *out_index) {
    darwin_msync_shm_t *shm = ctx->shm;
    uint32_t total = count + (alert_slot ? 1u : 0u);
    uint32_t all_slots[DMSYNC_MAX_WAIT_OBJS + 1u];
    uint32_t start_pgen[DMSYNC_MAX_WAIT_OBJS + 1u];
    uint32_t start_gen[DMSYNC_MAX_WAIT_OBJS + 1u];

    for (uint32_t i = 0u; i < count; i++) {
        if (!get_slot(ctx, slots[i])) return DMSYNC_INVALID;
        all_slots[i] = slots[i];
    }
    if (alert_slot) {
        if (!get_slot(ctx, alert_slot)) return DMSYNC_INVALID;
        all_slots[count] = alert_slot;
    }

    int has_deadline = 0;
    uint64_t deadline = compute_deadline_ns(timeout_ns, &has_deadline);

    /* Fast poll pass before touching the multi-waiter pool */
    for (uint32_t i = 0u; i < total; i++) {
        darwin_msync_slot_t *s = &shm->slots[all_slots[i]];
        mlock_acquire(&s->lock);
        if (s->type == DMSYNC_TYPE_NONE || (s->type == DMSYNC_TYPE_MUTEX && caller_tid == 0u)) {
            mlock_release(&s->lock);
            return DMSYNC_INVALID;
        }
        start_pgen[i] = s->pulse_gen;
        start_gen[i]  = s->gen;
        if (slot_is_signaled_locked(s, caller_tid, start_pgen[i])) {
            if (alert_slot && i == count) {
                mlock_release(&s->lock);
                return DMSYNC_ALERTED;
            }
            int rc = slot_acquire_locked(s, caller_tid);
            mlock_release(&s->lock);
            if (out_index) *out_index = i;
            return rc;
        }
        mlock_release(&s->lock);
    }
    if (has_deadline && timeout_ns == 0u) return DMSYNC_TIMEOUT;

    uint32_t w = alloc_waiter_block(shm);
    if (w == 0u) return DMSYNC_FULL;
    uint32_t nodes[DMSYNC_MAX_WAIT_OBJS + 1u];
    (void)bs_mem_zero(NULL, nodes, sizeof(nodes));

    int final_rc = DMSYNC_TIMEOUT;
    uint32_t final_idx = 0u;
    uint32_t efaults = 0u;

    const wait_any_view_t view = {
        all_slots, start_pgen, start_gen, caller_tid, count, total, alert_slot
    };

    for (;;) {
        atomic_store_explicit(&shm->waiters[w].woke, 0u, memory_order_release);

        /* Register waiter on each unique slot and re-check under slot->lock (zero lost wakeups) */
        uint32_t reg_cnt = 0u;
        int won = wait_any_register_nodes(shm, &view, w, nodes, &reg_cnt, &final_rc, &final_idx);

        if (won) {
            for (uint32_t r = 0u; r < reg_cnt; r++) {
                unlink_node_from_slot(shm, shm->nodes[nodes[r]].slot_idx, nodes[r]);
            }
            break;
        }

        /* Sleep until any registered slot sets waiters[w].woke = 1 or timeout expires */
        int src = DMSYNC_OK;
        if (atomic_load_explicit(&shm->waiters[w].woke, memory_order_acquire) == 0u) {
            src = sleep_on_word(&shm->waiters[w].woke, 0u, deadline, has_deadline, &efaults);
        }

        for (uint32_t r = 0u; r < reg_cnt; r++) {
            unlink_node_from_slot(shm, shm->nodes[nodes[r]].slot_idx, nodes[r]);
        }

        /* Check if anything was freed or is now signaled before declaring timeout */
        if (wait_any_scan_slots(shm, &view, &final_rc, &final_idx)) break;

        if (src == DMSYNC_ERR_IO || src == DMSYNC_TIMEOUT || (has_deadline && now_ns() >= deadline)) {
            final_rc = (src == DMSYNC_ERR_IO) ? DMSYNC_ERR_IO : DMSYNC_TIMEOUT;
            break;
        }
        atomic_fetch_add_explicit(&ctx->spurious_wakes, 1ull, memory_order_relaxed);
    }

    free_waiter_block(shm, w);
    if ((final_rc == DMSYNC_OK || final_rc == DMSYNC_ABANDONED) && out_index) {
        *out_index = final_idx;
    }
    return final_rc;
}

static int wait_all_attach_one(darwin_msync_shm_t *shm, uint32_t sid, uint32_t gen,
                               uint32_t pgen, uint32_t tid, uint32_t w, uint32_t nd) {
    darwin_msync_slot_t *s = &shm->slots[sid];
    int attached = 0;
    mlock_acquire(&s->lock);
    if (s->type != DMSYNC_TYPE_NONE && s->gen == gen &&
        !slot_is_signaled_locked(s, tid, pgen)) {
        attach_node_locked(shm, s, sid, w, nd);
        attached = 1;
    }
    mlock_release(&s->lock);
    return attached;
}

static int wait_all_park_multi(darwin_msync_t *ctx, uint32_t tid, uint32_t blk_slot,
                               uint32_t blk_gen, uint32_t blk_pgen, uint32_t alert_slot,
                               uint32_t alert_gen, uint32_t alert_pgen, uint64_t deadline,
                               int has_deadline, uint32_t *efaults) {
    darwin_msync_shm_t *shm = ctx->shm;
    uint32_t w = alloc_waiter_block(shm);
    if (w == 0u) return DMSYNC_FULL;
    atomic_store_explicit(&shm->waiters[w].woke, 0u, memory_order_release);
    uint32_t n1 = alloc_node(shm), n2 = alert_slot ? alloc_node(shm) : 0u;
    if (!n1 || (alert_slot && !n2)) {
        if (n1) free_node(shm, n1);
        if (n2) free_node(shm, n2);
        free_waiter_block(shm, w);
        return DMSYNC_FULL;
    }
    int reg1 = wait_all_attach_one(shm, blk_slot, blk_gen, blk_pgen, tid, w, n1);
    int reg2 = (reg1 && alert_slot) ? wait_all_attach_one(shm, alert_slot, alert_gen, alert_pgen, tid, w, n2) : 0;
    int src = DMSYNC_OK;
    if (reg1 && (!alert_slot || reg2) &&
        atomic_load_explicit(&shm->waiters[w].woke, memory_order_acquire) == 0u)
        src = sleep_on_word(&shm->waiters[w].woke, 0u, deadline, has_deadline, efaults);
    if (reg2) unlink_node_from_slot(shm, alert_slot, n2); else if (n2) free_node(shm, n2);
    if (reg1) unlink_node_from_slot(shm, blk_slot, n1); else free_node(shm, n1);
    free_waiter_block(shm, w);
    return src;
}

static int wait_all_prepare_slots(darwin_msync_t *ctx, uint32_t caller_tid, uint32_t count,
                                  const uint32_t *slots, uint32_t alert_slot,
                                  uint32_t *sorted, uint32_t *start_pgen, uint32_t *start_gen,
                                  uint32_t *alert_gen, uint32_t *alert_pgen) {
    darwin_msync_shm_t *shm = ctx->shm;
    for (uint32_t i = 0u; i < count; i++) {
        if (!get_slot(ctx, slots[i])) return DMSYNC_INVALID;
        sorted[i] = slots[i];
    }
    if (alert_slot && !get_slot(ctx, alert_slot)) return DMSYNC_INVALID;
    /* Insertion sort ascending + reject duplicates (matches NT WaitAll spec) */
    for (uint32_t i = 1u; i < count; i++) {
        uint32_t key = sorted[i], j = i;
        while (j > 0u && sorted[j - 1u] > key) { sorted[j] = sorted[j - 1u]; j--; }
        sorted[j] = key;
    }
    for (uint32_t i = 1u; i < count; i++) {
        if (sorted[i] == sorted[i - 1u]) return DMSYNC_INVALID;
    }
    for (uint32_t i = 0u; i < count; i++) {
        darwin_msync_slot_t *s = &shm->slots[sorted[i]];
        mlock_acquire(&s->lock);
        if (s->type == DMSYNC_TYPE_NONE || (s->type == DMSYNC_TYPE_MUTEX && caller_tid == 0u)) {
            mlock_release(&s->lock);
            return DMSYNC_INVALID;
        }
        start_pgen[i] = s->pulse_gen;
        start_gen[i]  = s->gen;
        mlock_release(&s->lock);
    }
    if (alert_slot) {
        darwin_msync_slot_t *as = &shm->slots[alert_slot];
        mlock_acquire(&as->lock);
        if (as->type == DMSYNC_TYPE_NONE) { mlock_release(&as->lock); return DMSYNC_INVALID; }
        *alert_gen  = as->gen;
        *alert_pgen = as->pulse_gen;
        mlock_release(&as->lock);
    }
    return DMSYNC_OK;
}

/* Atomic, deadlock-free WaitAll (locks all unique slots in strictly ascending slot-index order!). */
static int wait_all_atomic(darwin_msync_t *ctx, uint32_t caller_tid,
                           uint32_t count, const uint32_t *slots, uint32_t alert_slot,
                           uint64_t timeout_ns, uint32_t *out_index) {
    darwin_msync_shm_t *shm = ctx->shm;
    uint32_t sorted[DMSYNC_MAX_WAIT_OBJS];
    uint32_t start_pgen[DMSYNC_MAX_WAIT_OBJS];
    uint32_t start_gen[DMSYNC_MAX_WAIT_OBJS];
    uint32_t alert_gen = 0u;
    uint32_t alert_pgen = 0u;

    int prep_rc = wait_all_prepare_slots(ctx, caller_tid, count, slots, alert_slot,
                                         sorted, start_pgen, start_gen, &alert_gen, &alert_pgen);
    if (prep_rc != DMSYNC_OK) return prep_rc;

    int has_deadline = 0;
    uint64_t deadline = compute_deadline_ns(timeout_ns, &has_deadline);
    uint32_t efaults = 0u;

    for (;;) {
        /* Check alert slot first if alertable */
        if (alert_slot) {
            darwin_msync_slot_t *as = &shm->slots[alert_slot];
            mlock_acquire(&as->lock);
            if (as->type == DMSYNC_TYPE_NONE || as->gen != alert_gen) {
                mlock_release(&as->lock);
                return DMSYNC_INVALID;
            }
            int al = slot_is_signaled_locked(as, caller_tid, alert_pgen);
            mlock_release(&as->lock);
            if (al) return DMSYNC_ALERTED;
        }

        /* Lock all unique slots in strictly ascending order -> mathematically deadlock-free */
        for (uint32_t i = 0u; i < count; i++) {
            mlock_acquire(&shm->slots[sorted[i]].lock);
        }

        int invalid = 0;
        int blocker = -1;
        for (uint32_t i = 0u; i < count; i++) {
            darwin_msync_slot_t *s = &shm->slots[sorted[i]];
            if (s->type == DMSYNC_TYPE_NONE || s->gen != start_gen[i]) { invalid = 1; break; }
            if (!slot_is_signaled_locked(s, caller_tid, start_pgen[i])) {
                blocker = (int)i;
                break;
            }
        }

        if (invalid) {
            for (uint32_t i = count; i > 0u; i--) mlock_release(&shm->slots[sorted[i - 1u]].lock);
            return DMSYNC_INVALID;
        }

        if (blocker < 0) {
            /* ALL objects signaled simultaneously -> acquire ALL atomically! */
            int any_abandoned = 0;
            for (uint32_t i = 0u; i < count; i++) {
                if (slot_acquire_locked(&shm->slots[sorted[i]], caller_tid) == DMSYNC_ABANDONED) {
                    any_abandoned = 1;
                }
            }
            for (uint32_t i = count; i > 0u; i--) mlock_release(&shm->slots[sorted[i - 1u]].lock);
            if (out_index) *out_index = 0u;
            return any_abandoned ? DMSYNC_ABANDONED : DMSYNC_OK;
        }

        if (has_deadline && (timeout_ns == 0u || now_ns() >= deadline)) {
            for (uint32_t i = count; i > 0u; i--) mlock_release(&shm->slots[sorted[i - 1u]].lock);
            return DMSYNC_TIMEOUT;
        }

        uint32_t blk_slot = sorted[blocker];
        for (uint32_t i = count; i > 0u; i--) mlock_release(&shm->slots[sorted[i - 1u]].lock);
        int prc = wait_all_park_multi(ctx, caller_tid, blk_slot, start_gen[blocker],
                                      start_pgen[blocker], alert_slot, alert_gen, alert_pgen,
                                      deadline, has_deadline, &efaults);
        if (prc == DMSYNC_FULL || prc == DMSYNC_ERR_IO) return prc;
        atomic_fetch_add_explicit(&ctx->spurious_wakes, 1ull, memory_order_relaxed);
    }
}

int darwin_msync_wait(darwin_msync_t *ctx, uint32_t caller_tid,
                      uint32_t count, const uint32_t *slots, uint32_t wait_all,
                      uint32_t alert_slot, uint64_t timeout_ns, uint32_t *out_index) {
    if (!ctx || !ctx->shm || count == 0u || count > DMSYNC_MAX_WAIT_OBJS || !slots) {
        return DMSYNC_INVALID;
    }
    if (count == 1u && alert_slot == 0u) {
        return wait_single_fast(ctx, caller_tid, slots[0], timeout_ns, out_index);
    }
    if (!wait_all || count == 1u) {
        return wait_any_multi(ctx, caller_tid, count, slots, alert_slot, timeout_ns, out_index);
    }
    return wait_all_atomic(ctx, caller_tid, count, slots, alert_slot, timeout_ns, out_index);
}
