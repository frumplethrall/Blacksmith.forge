/*
 * Blacksmith/wine/vk_pe/bs_vk_id_pool.c
 * Thread-safe opaque 16-bit and generational ID pool implementations.
 * Private mutexes and free-list storage strictly encapsulated inside this TU.
 */
#include "bs_vk_id_pool.h"
#include "bs_vk_os.h"
#include "bs_bellows_mem_ops.h"

#include <stdlib.h>
#include <string.h>

struct bs_vk_pool16 {
    bs_vk_mutex_t lock;
    uint32_t      next_id;
    uint32_t      free_cnt;
    uint32_t      cap;
    uint16_t     *free_list;
};

struct bs_vk_gen_pool {
    bs_vk_mutex_t lock;
    uint32_t      next_id;
    uint32_t      top_id;
    uint32_t     *free_list;
    uint32_t      free_cnt;
    uint32_t      free_cap;
    uint32_t     *gen;
    uint64_t     *used_bits;
    uint32_t      cap;
    uint32_t      skip_lo;
    uint32_t      skip_hi;
    uint32_t      init_free_cap;
};

static int gp_ensure_tables(bs_vk_gen_pool_t *p) {
    if (!p->gen) {
        p->gen = (uint32_t *)bs_mem_host_calloc(NULL, p->cap, sizeof(uint32_t));
    }
    if (!p->used_bits) {
        uint32_t words = (p->cap + 63u) >> 6;
        p->used_bits = (uint64_t *)bs_mem_host_calloc(NULL, words ? words : 1u, sizeof(uint64_t));
    }
    return (p->gen && p->used_bits) ? 1 : 0;
}

static int gp_is_reserved(const bs_vk_gen_pool_t *p, uint32_t id) {
    return (id == 0u || id >= p->cap || (id >= p->skip_lo && id < p->skip_hi)) ? 1 : 0;
}

static bs_vk_handle_t gp_finish_take(bs_vk_gen_pool_t *p, uint32_t id) {
    bs_vk_handle_t h = { 0u, 0u };
    if (id == 0u) return h;
    p->used_bits[id >> 6] |= (1ull << (id & 63u));
    uint32_t g = ++p->gen[id];
    if (g == 0u) g = ++p->gen[id];
    h.slot = id;
    h.gen  = g;
    return h;
}

bs_vk_pool16_t *bs_vk_pool16_create(uint32_t cap) {
    if (cap < 2u || cap > 65536u) return NULL;
    bs_vk_pool16_t *p = (bs_vk_pool16_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*p));
    if (!p) return NULL;
    p->free_list = (uint16_t *)bs_mem_host_calloc(NULL, cap, sizeof(uint16_t));
    if (!p->free_list) {
        bs_mem_host_free(NULL, p);
        return NULL;
    }
    bs_vk_mutex_init(&p->lock);
    p->next_id = 1u;
    p->cap     = cap;
    return p;
}

void bs_vk_pool16_destroy(bs_vk_pool16_t *p) {
    if (!p) return;
    bs_vk_mutex_destroy(&p->lock);
    bs_mem_host_free(NULL, p->free_list);
    p->free_list = NULL;
    p->cap       = 0u;
    bs_mem_host_free(NULL, p);
}

uint32_t bs_vk_pool16_alloc(bs_vk_pool16_t *p) {
    if (!p) return 0u;
    bs_vk_mutex_lock(&p->lock);
    uint32_t id = 0u;
    if (p->free_cnt > 0u) {
        id = p->free_list[--p->free_cnt];
    } else if (p->next_id < p->cap) {
        id = p->next_id++;
    }
    bs_vk_mutex_unlock(&p->lock);
    return id;
}

void bs_vk_pool16_free(bs_vk_pool16_t *p, uint32_t id) {
    if (!p || id == 0u || id >= p->cap) return;
    bs_vk_mutex_lock(&p->lock);
    if (p->free_cnt < p->cap) p->free_list[p->free_cnt++] = (uint16_t)id;
    bs_vk_mutex_unlock(&p->lock);
}

bs_vk_gen_pool_t *bs_vk_gen_pool_create(uint32_t cap, uint32_t skip_lo,
                                        uint32_t skip_hi, uint32_t init_free_cap) {
    if (cap < 2u) return NULL;
    bs_vk_gen_pool_t *p = (bs_vk_gen_pool_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*p));
    if (!p) return NULL;
    bs_vk_mutex_init(&p->lock);
    p->cap           = cap;
    p->top_id        = cap;
    p->skip_lo       = skip_lo;
    p->skip_hi       = skip_hi;
    p->init_free_cap = init_free_cap ? init_free_cap : 64u;
    return p;
}

void bs_vk_gen_pool_destroy(bs_vk_gen_pool_t *p) {
    if (!p) return;
    bs_vk_mutex_destroy(&p->lock);
    bs_mem_host_free(NULL, p->free_list);
    bs_mem_host_free(NULL, p->gen);
    bs_mem_host_free(NULL, p->used_bits);
    p->free_list = NULL;
    p->gen       = NULL;
    p->used_bits = NULL;
    p->cap       = 0u;
    bs_mem_host_free(NULL, p);
}

bs_vk_handle_t bs_vk_gen_pool_alloc(bs_vk_gen_pool_t *p) {
    bs_vk_handle_t h = { 0u, 0u };
    if (!p) return h;
    bs_vk_mutex_lock(&p->lock);
    if (!gp_ensure_tables(p)) { bs_vk_mutex_unlock(&p->lock); return h; }
    uint32_t id = 0u;
    while (p->free_cnt > 0u) {
        uint32_t cand = p->free_list[--p->free_cnt];
        if (!gp_is_reserved(p, cand) && !(p->used_bits[cand >> 6] & (1ull << (cand & 63u)))) {
            id = cand;
            break;
        }
    }
    if (id == 0u) {
        if (p->next_id == 0u) p->next_id = 1u;
        while (p->next_id < p->cap) {
            if (p->next_id >= p->skip_lo && p->next_id < p->skip_hi) {
                p->next_id = p->skip_hi;
                continue;
            }
            uint32_t cand = p->next_id++;
            if (!(p->used_bits[cand >> 6] & (1ull << (cand & 63u)))) {
                id = cand;
                break;
            }
        }
    }
    h = gp_finish_take(p, id);
    bs_vk_mutex_unlock(&p->lock);
    return h;
}

bs_vk_handle_t bs_vk_gen_pool_alloc_top(bs_vk_gen_pool_t *p) {
    bs_vk_handle_t h = { 0u, 0u };
    if (!p) return h;
    bs_vk_mutex_lock(&p->lock);
    if (!gp_ensure_tables(p)) { bs_vk_mutex_unlock(&p->lock); return h; }
    uint32_t id = 0u;
    while (p->top_id > 1u) {
        uint32_t cand = --p->top_id;
        if (!gp_is_reserved(p, cand) && !(p->used_bits[cand >> 6] & (1ull << (cand & 63u)))) {
            id = cand;
            break;
        }
    }
    if (id == 0u) {
        for (uint32_t cand = p->cap - 1u; cand >= 1u; cand--) {
            if (!gp_is_reserved(p, cand) && !(p->used_bits[cand >> 6] & (1ull << (cand & 63u)))) {
                id = cand;
                break;
            }
        }
    }
    h = gp_finish_take(p, id);
    bs_vk_mutex_unlock(&p->lock);
    return h;
}

bs_vk_handle_t bs_vk_gen_pool_claim(bs_vk_gen_pool_t *p, uint32_t wanted_id) {
    bs_vk_handle_t h = { 0u, 0u };
    if (!p || gp_is_reserved(p, wanted_id)) return h;
    bs_vk_mutex_lock(&p->lock);
    if (gp_ensure_tables(p) && !(p->used_bits[wanted_id >> 6] & (1ull << (wanted_id & 63u)))) {
        h = gp_finish_take(p, wanted_id);
    }
    bs_vk_mutex_unlock(&p->lock);
    return h;
}

void bs_vk_gen_pool_free(bs_vk_gen_pool_t *p, uint32_t id) {
    if (!p || gp_is_reserved(p, id)) return;
    bs_vk_mutex_lock(&p->lock);
    if (!p->used_bits || !(p->used_bits[id >> 6] & (1ull << (id & 63u)))) {
        bs_vk_mutex_unlock(&p->lock);
        return;
    }
    p->used_bits[id >> 6] &= ~(1ull << (id & 63u));
    if (id < p->top_id) {
        if (p->free_cnt >= p->free_cap) {
            uint32_t ncap = p->free_cap ? (p->free_cap * 2u) : p->init_free_cap;
            uint32_t *nf = (uint32_t *)bs_mem_host_realloc(NULL, p->free_list, (uint64_t)ncap * sizeof(uint32_t), 16u);
            if (nf) { p->free_list = nf; p->free_cap = ncap; }
        }
        if (p->free_cnt < p->free_cap) p->free_list[p->free_cnt++] = id;
    }
    bs_vk_mutex_unlock(&p->lock);
}
