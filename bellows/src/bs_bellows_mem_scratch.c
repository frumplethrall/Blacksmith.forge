/*
 * Blacksmith/bellows/src/bs_bellows_mem_scratch.c
 * Bellows pure-C23 per-instance, per-thread host scratch bump pool
 * (zero Metal, zero ObjC, zero Core/Nibbler upward dependencies).
 *
 * Uses per-instance pthread_key_t + atomic-refcounted core (zero mutable globals,
 * unlimited sequential/concurrent threads) over bs_mem_host_* and bs_lock_*.
 */
#include "bs_bellows_mem_scratch.h"
#include "bs_bellows_lock.h"
#include "bs_bellows_mem_ops.h"

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#define BS_MEM_SCRATCH_BYTES     (2u * 1024u * 1024u)
#define BS_MEM_SCRATCH_MAX_ALLOC (512u * 1024u)
#define BS_MEM_SCRATCH_FREE_CAP  8u

struct bs_mem_scratch_core;

struct bs_mem_scratch_node {
    struct bs_mem_scratch_core *core;
    uint8_t                    *buf;
    uint32_t                    cap;
    uint32_t                    cur;
};

struct bs_mem_scratch_core {
    bs_lock_t                    lock;
    uint32_t                     refs;
    int                          alive;
    uint8_t                    **free_bufs;
    uint32_t                     free_cnt;
    uint32_t                     free_cap;
    struct bs_mem_scratch_node **live_nodes;
    uint32_t                     live_cnt;
    uint32_t                     live_cap;
};

struct bs_scratch_pool {
    bs_lock_t                   lock;
    pthread_key_t               key;
    int                         key_valid;
    struct bs_mem_scratch_core *core;
};

static void scratch_core_retain(struct bs_mem_scratch_core *core) {
    if (core) __atomic_fetch_add(&core->refs, 1u, __ATOMIC_RELAXED);
}

static void scratch_core_release(struct bs_mem_scratch_core *core) {
    if (!core) return;
    if (__atomic_sub_fetch(&core->refs, 1u, __ATOMIC_ACQ_REL) == 0u) {
        bs_mem_host_free(NULL, core->free_bufs);
        bs_mem_host_free(NULL, core->live_nodes);
        bs_mem_host_free(NULL, core);
    }
}

static int scratch_push_buf(struct bs_mem_scratch_core *core, uint8_t *buf) {
    if (core->free_cnt == core->free_cap) {
        uint32_t ncap = core->free_cap ? (core->free_cap * 2u) : BS_MEM_SCRATCH_FREE_CAP;
        uint8_t **nb = (uint8_t **)bs_mem_host_realloc(
            NULL, core->free_bufs, (uint64_t)ncap * sizeof(*nb), 16u);
        if (!nb) return 0;
        core->free_bufs = nb;
        core->free_cap  = ncap;
    }
    core->free_bufs[core->free_cnt++] = buf;
    return 1;
}

static int scratch_push_node(struct bs_mem_scratch_core *core, struct bs_mem_scratch_node *node) {
    if (core->live_cnt == core->live_cap) {
        uint32_t ncap = core->live_cap ? (core->live_cap * 2u) : 16u;
        struct bs_mem_scratch_node **nn = (struct bs_mem_scratch_node **)bs_mem_host_realloc(
            NULL, core->live_nodes, (uint64_t)ncap * sizeof(*nn), 16u);
        if (!nn) return 0;
        core->live_nodes = nn;
        core->live_cap   = ncap;
    }
    core->live_nodes[core->live_cnt++] = node;
    return 1;
}

static void scratch_tls_dtor(void *raw) {
    struct bs_mem_scratch_node *node = (struct bs_mem_scratch_node *)raw;
    if (!node) return;
    uint8_t *to_free = NULL;
    struct bs_mem_scratch_core *core = node->core;
    node->core = NULL;
    if (core) {
        bs_lock_lock(&core->lock);
        for (uint32_t i = 0u; i < core->live_cnt; i++) {
            if (core->live_nodes[i] == node) {
                core->live_nodes[i] = core->live_nodes[--core->live_cnt];
                break;
            }
        }
        if (node->buf) {
            if (!core->alive || core->free_cnt >= BS_MEM_SCRATCH_FREE_CAP ||
                !scratch_push_buf(core, node->buf)) {
                to_free = node->buf;
            }
            node->buf = NULL;
        }
        bs_lock_unlock(&core->lock);
        scratch_core_release(core);
    } else {
        to_free   = node->buf;
        node->buf = NULL;
    }
    if (to_free) bs_mem_host_free(NULL, to_free);
    bs_mem_host_free(NULL, node);
}

bs_scratch_pool_t *bs_scratch_pool_create(void) {
    bs_scratch_pool_t *p = (bs_scratch_pool_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*p));
    if (!p) return NULL;
    p->lock = (bs_lock_t)BS_LOCK_INIT;
    return p;
}

void bs_scratch_pool_destroy(bs_scratch_pool_t *pool) {
    if (!pool) return;
    if (pool->key_valid) {
        void *self_tls = pthread_getspecific(pool->key);
        if (self_tls) {
            pthread_setspecific(pool->key, NULL);
            scratch_tls_dtor(self_tls);
        }
        pthread_key_delete(pool->key);
        pool->key_valid = 0;
    }
    struct bs_mem_scratch_core *core = pool->core;
    pool->core = NULL;
    if (core) {
        uint8_t **free_bufs = NULL;
        uint32_t  free_cnt  = 0u;
        struct bs_mem_scratch_node **rem_nodes = NULL;
        uint32_t  rem_cnt   = 0u;

        bs_lock_lock(&core->lock);
        core->alive      = 0;
        free_bufs        = core->free_bufs;
        free_cnt         = core->free_cnt;
        core->free_bufs  = NULL;
        core->free_cnt   = 0u;
        core->free_cap   = 0u;
        rem_nodes        = core->live_nodes;
        rem_cnt          = core->live_cnt;
        core->live_nodes = NULL;
        core->live_cnt   = 0u;
        core->live_cap   = 0u;
        bs_lock_unlock(&core->lock);

        for (uint32_t i = 0u; i < free_cnt; i++) {
            bs_mem_host_free(NULL, free_bufs[i]);
        }
        bs_mem_host_free(NULL, free_bufs);

        for (uint32_t i = 0u; i < rem_cnt; i++) {
            struct bs_mem_scratch_node *n = rem_nodes[i];
            if (n) {
                struct bs_mem_scratch_core *nc = n->core;
                n->core = NULL;
                bs_mem_host_free(NULL, n->buf);
                n->buf = NULL;
                bs_mem_host_free(NULL, n);
                scratch_core_release(nc);
            }
        }
        bs_mem_host_free(NULL, rem_nodes);
        scratch_core_release(core);
    }
    bs_mem_host_free(NULL, pool);
}

static struct bs_mem_scratch_node *scratch_acquire_tls(bs_scratch_pool_t *p) {
    if (__builtin_expect(!__atomic_load_n(&p->key_valid, __ATOMIC_ACQUIRE), 0)) {
        bs_lock_lock(&p->lock);
        if (!p->key_valid) {
            struct bs_mem_scratch_core *sc = (struct bs_mem_scratch_core *)bs_mem_host_calloc(
                NULL, 1u, sizeof(*sc));
            if (sc) {
                sc->lock  = (bs_lock_t)BS_LOCK_INIT;
                sc->refs  = 1u;
                sc->alive = 1;
                if (pthread_key_create(&p->key, scratch_tls_dtor) == 0) {
                    p->core = sc;
                    __atomic_store_n(&p->key_valid, 1, __ATOMIC_RELEASE);
                } else {
                    bs_mem_host_free(NULL, sc);
                }
            }
        }
        bs_lock_unlock(&p->lock);
        if (!__atomic_load_n(&p->key_valid, __ATOMIC_ACQUIRE)) return NULL;
    }

    struct bs_mem_scratch_node *tls = (struct bs_mem_scratch_node *)pthread_getspecific(p->key);
    if (__builtin_expect(tls != NULL, 1)) return tls;

    struct bs_mem_scratch_core *core = p->core;
    if (!core) return NULL;
    uint8_t *buf = NULL;
    bs_lock_lock(&core->lock);
    if (core->alive && core->free_cnt > 0u) {
        buf = core->free_bufs[--core->free_cnt];
    }
    bs_lock_unlock(&core->lock);
    if (!buf) {
        buf = (uint8_t *)bs_mem_host_calloc(NULL, 1u, BS_MEM_SCRATCH_BYTES);
        if (!buf) return NULL;
    }

    tls = (struct bs_mem_scratch_node *)bs_mem_host_calloc(NULL, 1u, sizeof(*tls));
    if (!tls) {
        bs_mem_host_free(NULL, buf);
        return NULL;
    }
    scratch_core_retain(core);
    tls->core = core;
    tls->buf  = buf;
    tls->cap  = BS_MEM_SCRATCH_BYTES;
    tls->cur  = 0u;

    bs_lock_lock(&core->lock);
    int pushed = (core->alive && scratch_push_node(core, tls)) ? 1 : 0;
    bs_lock_unlock(&core->lock);
    if (!pushed) {
        tls->core = NULL;
        bs_mem_host_free(NULL, buf);
        bs_mem_host_free(NULL, tls);
        scratch_core_release(core);
        return NULL;
    }
    if (pthread_setspecific(p->key, tls) != 0) {
        scratch_tls_dtor(tls);
        return NULL;
    }
    return tls;
}

static uintptr_t scratch_align_up(uintptr_t v, uint32_t align) {
    if (align <= 1u) return v;
    uintptr_t a = (uintptr_t)align;
    if ((a & (a - 1u)) == 0u) return (v + (a - 1u)) & ~(a - 1u);
    uintptr_t rem = v % a;
    return rem ? (v + (a - rem)) : v;
}

void *bs_scratch_pool_alloc(bs_scratch_pool_t *pool, uint32_t bytes, uint32_t align) {
    if (!pool || bytes == 0u || bytes > BS_MEM_SCRATCH_MAX_ALLOC) return NULL;
    struct bs_mem_scratch_node *tls = scratch_acquire_tls(pool);
    if (!tls || !tls->buf) return NULL;
    uintptr_t base = (uintptr_t)tls->buf;
    uintptr_t addr = scratch_align_up(base + (uintptr_t)tls->cur, align);
    if (addr < base || addr + (uintptr_t)bytes > base + (uintptr_t)tls->cap) {
        addr = scratch_align_up(base, align);
        if (addr < base || addr + (uintptr_t)bytes > base + (uintptr_t)tls->cap) return NULL;
    }
    tls->cur = (uint32_t)((addr - base) + (uintptr_t)bytes);
    return (void *)addr;
}
