/*
 * Blacksmith/core/src/bs_core_resource_heap.m
 * Core Lane 2 (core_resource): plain Objective-C (-std=c23 -fno-objc-arc, zero C++).
 *
 * Owns:
 *   - Pure-C23 O(1) float-binned OffsetAllocator (Sebastian Aaltonen)
 *   - Option A MTLHeap pool (bs_heap_id), placed buffers/textures, makeAliasable
 *   - Placement sparse buffers/textures, sparse tile query, and sparse mapping updates
 */
#include "bs_core_resource_internal.h"
#include "bs_bellows_mem_ops.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "bs_bellows_lock.h"
#include <stddef.h>
#include <stdint.h>

#define BS_OA_NUM_TOP_BINS     32u
#define BS_OA_BINS_PER_LEAF    8u
#define BS_OA_NUM_LEAF_BINS    (BS_OA_NUM_TOP_BINS * BS_OA_BINS_PER_LEAF)
#define BS_OA_MANTISSA_BITS    3u
#define BS_OA_MANTISSA_VALUE   (1u << BS_OA_MANTISSA_BITS)
#define BS_OA_MANTISSA_MASK    (BS_OA_MANTISSA_VALUE - 1u)
#define BS_OA_UNUSED           0xFFFFFFFFu

struct bs_oa_node {
    uint32_t data_offset;
    uint32_t data_size;
    uint32_t bin_prev;
    uint32_t bin_next;
    uint32_t neighbor_prev;
    uint32_t neighbor_next;
    uint8_t  used;
};

struct bs_offset_alloc {
    uint64_t           total_bytes;
    uint32_t           unit_shift;
    uint32_t           total_units;
    uint32_t           free_units;
    uint32_t           alloc_count;
    uint32_t           max_nodes;
    uint32_t           free_node_top;
    uint32_t           used_bins_top;
    uint8_t            used_bins[BS_OA_NUM_TOP_BINS];
    uint32_t           bin_heads[BS_OA_NUM_LEAF_BINS];
    struct bs_oa_node *nodes;
    uint32_t          *free_nodes;
};

struct core_heap_entry {
    bs_lock_t         lock;
    id<MTLHeap>            heap;
    uint32_t               gen;
    uint32_t               heap_type;
    uint32_t               storage_mode;
    uint32_t               live_resources;
    struct bs_offset_alloc alloc;
};

struct core_res_heap {
    core_slot_pool_t heaps;
};

/* ============================================================================
 * Pure-C23 O(1) Float-Binned Offset Sub-Allocator
 * ============================================================================ */

static uint32_t oa_to_float_round_up(uint32_t size) {
    if (size < BS_OA_MANTISSA_VALUE) return size;
    uint32_t hsb      = 31u - (uint32_t)__builtin_clz(size);
    uint32_t m_start  = hsb - BS_OA_MANTISSA_BITS;
    uint32_t exp      = m_start + 1u;
    uint32_t mantissa = (size >> m_start) & BS_OA_MANTISSA_MASK;
    uint32_t low_mask = (1u << m_start) - 1u;
    uint32_t bin      = (exp << BS_OA_MANTISSA_BITS) | mantissa;
    if ((size & low_mask) != 0u) bin++;
    return (bin < BS_OA_NUM_LEAF_BINS) ? bin : (BS_OA_NUM_LEAF_BINS - 1u);
}

static uint32_t oa_to_float_round_down(uint32_t size) {
    if (size < BS_OA_MANTISSA_VALUE) return size;
    uint32_t hsb      = 31u - (uint32_t)__builtin_clz(size);
    uint32_t m_start  = hsb - BS_OA_MANTISSA_BITS;
    uint32_t exp      = m_start + 1u;
    uint32_t mantissa = (size >> m_start) & BS_OA_MANTISSA_MASK;
    uint32_t bin      = (exp << BS_OA_MANTISSA_BITS) | mantissa;
    return (bin < BS_OA_NUM_LEAF_BINS) ? bin : (BS_OA_NUM_LEAF_BINS - 1u);
}

static uint32_t oa_pop_node(struct bs_offset_alloc *a) {
    if (a->free_node_top == 0u) return BS_OA_UNUSED;
    uint32_t idx = a->free_nodes[--a->free_node_top];
    struct bs_oa_node *n = &a->nodes[idx];
    n->data_offset   = 0u;
    n->data_size     = 0u;
    n->bin_prev      = BS_OA_UNUSED;
    n->bin_next      = BS_OA_UNUSED;
    n->neighbor_prev = BS_OA_UNUSED;
    n->neighbor_next = BS_OA_UNUSED;
    n->used          = 0u;
    return idx;
}

static void oa_push_node(struct bs_offset_alloc *a, uint32_t idx) {
    if (idx != BS_OA_UNUSED && a->free_node_top < a->max_nodes) {
        a->free_nodes[a->free_node_top++] = idx;
    }
}

static void oa_bin_insert(struct bs_offset_alloc *a, uint32_t node_idx) {
    struct bs_oa_node *n = &a->nodes[node_idx];
    uint32_t bin  = oa_to_float_round_down(n->data_size);
    uint32_t top  = bin >> BS_OA_MANTISSA_BITS;
    uint32_t leaf = bin & BS_OA_MANTISSA_MASK;
    if (a->bin_heads[bin] == BS_OA_UNUSED) {
        a->used_bins[top] |= (uint8_t)(1u << leaf);
        a->used_bins_top  |= (1u << top);
    }
    uint32_t old_head = a->bin_heads[bin];
    n->bin_prev = BS_OA_UNUSED;
    n->bin_next = old_head;
    if (old_head != BS_OA_UNUSED) a->nodes[old_head].bin_prev = node_idx;
    a->bin_heads[bin] = node_idx;
    a->free_units += n->data_size;
}

static void oa_bin_remove(struct bs_offset_alloc *a, uint32_t node_idx) {
    struct bs_oa_node *n = &a->nodes[node_idx];
    uint32_t bin  = oa_to_float_round_down(n->data_size);
    uint32_t top  = bin >> BS_OA_MANTISSA_BITS;
    uint32_t leaf = bin & BS_OA_MANTISSA_MASK;
    if (n->bin_prev != BS_OA_UNUSED) {
        a->nodes[n->bin_prev].bin_next = n->bin_next;
    } else {
        a->bin_heads[bin] = n->bin_next;
        if (n->bin_next == BS_OA_UNUSED) {
            a->used_bins[top] &= (uint8_t)~(1u << leaf);
            if (a->used_bins[top] == 0u) a->used_bins_top &= ~(1u << top);
        }
    }
    if (n->bin_next != BS_OA_UNUSED) a->nodes[n->bin_next].bin_prev = n->bin_prev;
    n->bin_prev = BS_OA_UNUSED;
    n->bin_next = BS_OA_UNUSED;
    a->free_units -= n->data_size;
}

static uint32_t oa_find_min_bin(const struct bs_offset_alloc *a, uint32_t min_bin) {
    if (min_bin >= BS_OA_NUM_LEAF_BINS) return BS_OA_UNUSED;
    uint32_t top  = min_bin >> BS_OA_MANTISSA_BITS;
    uint32_t leaf = min_bin & BS_OA_MANTISSA_MASK;
    uint32_t leaf_mask = (uint32_t)a->used_bins[top] & (~0u << leaf);
    if (leaf_mask != 0u) {
        return (top << BS_OA_MANTISSA_BITS) | (uint32_t)__builtin_ctz(leaf_mask);
    }
    if (top + 1u < BS_OA_NUM_TOP_BINS) {
        uint32_t top_mask = a->used_bins_top & (~0u << (top + 1u));
        if (top_mask != 0u) {
            uint32_t found_top  = (uint32_t)__builtin_ctz(top_mask);
            uint32_t found_leaf = (uint32_t)__builtin_ctz((uint32_t)a->used_bins[found_top]);
            return (found_top << BS_OA_MANTISSA_BITS) | found_leaf;
        }
    }
    return BS_OA_UNUSED;
}

static int oa_init(struct bs_offset_alloc *a, uint64_t byte_size, uint32_t max_allocs) {
    (void)bs_mem_zero(NULL, a, sizeof(*a));
    if (byte_size == 0ull) return BS_CORE_ERR_INVALID;
    uint32_t shift = 0u;
    while ((byte_size >> shift) > 0x7FFFFFFFull && shift < 32u) shift++;
    uint32_t total_u = (uint32_t)(byte_size >> shift);
    if (total_u == 0u) return BS_CORE_ERR_INVALID;

    uint32_t cap = (max_allocs > 0u) ? max_allocs : 4096u;
    if (cap < 64u) cap = 64u;
    if (cap > 65536u) cap = 65536u;
    uint32_t max_nodes = cap * 3u + 16u;

    a->nodes      = (struct bs_oa_node *)bs_mem_host_calloc(NULL, max_nodes, sizeof(*a->nodes));
    a->free_nodes = (uint32_t *)bs_mem_host_alloc(NULL, (uint64_t)max_nodes * sizeof(uint32_t), 16u);
    if (!a->nodes || !a->free_nodes) {
        bs_mem_host_free(NULL, a->nodes);
        bs_mem_host_free(NULL, a->free_nodes);
        (void)bs_mem_zero(NULL, a, sizeof(*a));
        return BS_CORE_ERR_DEVICE;
    }
    a->total_bytes   = (uint64_t)total_u << shift;
    a->unit_shift    = shift;
    a->total_units   = total_u;
    a->max_nodes     = max_nodes;
    a->free_node_top = max_nodes;
    for (uint32_t i = 0u; i < max_nodes; i++) a->free_nodes[i] = max_nodes - 1u - i;
    for (uint32_t i = 0u; i < BS_OA_NUM_LEAF_BINS; i++) a->bin_heads[i] = BS_OA_UNUSED;

    uint32_t root = oa_pop_node(a);
    a->nodes[root].data_offset = 0u;
    a->nodes[root].data_size   = total_u;
    a->nodes[root].used        = 0u;
    oa_bin_insert(a, root);
    return BS_CORE_OK;
}

static void oa_destroy(struct bs_offset_alloc *a) {
    if (!a) return;
    bs_mem_host_free(NULL, a->nodes);
    bs_mem_host_free(NULL, a->free_nodes);
    (void)bs_mem_zero(NULL, a, sizeof(*a));
}

static uint32_t oa_pick_node(const struct bs_offset_alloc *a, uint32_t size_u, uint32_t align_u) {
    uint32_t exact_bin = oa_find_min_bin(a, oa_to_float_round_up(size_u));
    if (exact_bin != BS_OA_UNUSED) {
        uint32_t cand = a->bin_heads[exact_bin];
        if (cand != BS_OA_UNUSED) {
            uint32_t off = a->nodes[cand].data_offset;
            uint32_t sz  = a->nodes[cand].data_size;
            uint32_t aligned_off = (off + align_u - 1u) & ~(align_u - 1u);
            if (aligned_off >= off && (uint64_t)(aligned_off - off) + (uint64_t)size_u <= (uint64_t)sz) {
                return cand;
            }
        }
    }
    if (align_u > 1u) {
        uint64_t need64 = (uint64_t)size_u + (uint64_t)align_u - 1ull;
        if (need64 <= (uint64_t)a->total_units) {
            uint32_t pad_bin = oa_find_min_bin(a, oa_to_float_round_up((uint32_t)need64));
            if (pad_bin != BS_OA_UNUSED) return a->bin_heads[pad_bin];
        }
    }
    return BS_OA_UNUSED;
}

static void oa_split_node(struct bs_offset_alloc *a, uint32_t picked,
                          uint32_t size_u, uint32_t align_u, uint32_t *out_aligned_off) {
    uint32_t blk_off     = a->nodes[picked].data_offset;
    uint32_t blk_sz      = a->nodes[picked].data_size;
    uint32_t aligned_off = (blk_off + align_u - 1u) & ~(align_u - 1u);
    uint32_t lead_pad    = aligned_off - blk_off;
    uint32_t trail_sz    = blk_sz - lead_pad - size_u;
    if (lead_pad > 0u) {
        uint32_t pad_idx   = oa_pop_node(a);
        uint32_t orig_prev = a->nodes[picked].neighbor_prev;
        a->nodes[pad_idx].data_offset   = blk_off;
        a->nodes[pad_idx].data_size     = lead_pad;
        a->nodes[pad_idx].used          = 0u;
        a->nodes[pad_idx].neighbor_prev = orig_prev;
        a->nodes[pad_idx].neighbor_next = picked;
        if (orig_prev != BS_OA_UNUSED) a->nodes[orig_prev].neighbor_next = pad_idx;
        a->nodes[picked].neighbor_prev = pad_idx;
        a->nodes[picked].data_offset   = aligned_off;
        oa_bin_insert(a, pad_idx);
    }
    a->nodes[picked].data_size = size_u;
    a->nodes[picked].used      = 1u;
    if (trail_sz > 0u) {
        uint32_t rem_idx   = oa_pop_node(a);
        uint32_t orig_next = a->nodes[picked].neighbor_next;
        a->nodes[rem_idx].data_offset   = aligned_off + size_u;
        a->nodes[rem_idx].data_size     = trail_sz;
        a->nodes[rem_idx].used          = 0u;
        a->nodes[rem_idx].neighbor_prev = picked;
        a->nodes[rem_idx].neighbor_next = orig_next;
        if (orig_next != BS_OA_UNUSED) a->nodes[orig_next].neighbor_prev = rem_idx;
        a->nodes[picked].neighbor_next = rem_idx;
        oa_bin_insert(a, rem_idx);
    }
    *out_aligned_off = aligned_off;
}

static int oa_alloc(struct bs_offset_alloc *a, uint64_t size_bytes, uint64_t align_bytes,
                    bs_core_heap_alloc_t *out) {
    if (!a || !a->nodes || size_bytes == 0ull || !out) return BS_CORE_ERR_INVALID;
    if (align_bytes == 0ull) align_bytes = 1ull;
    if ((align_bytes & (align_bytes - 1ull)) != 0ull) return BS_CORE_ERR_INVALID;
    uint64_t unit_sz = 1ull << a->unit_shift;
    uint64_t rounded = 0ull;
    if (__builtin_add_overflow(size_bytes, unit_sz - 1ull, &rounded)) return BS_CORE_ERR_INVALID;
    uint64_t size_u64 = rounded >> a->unit_shift;
    if (size_u64 == 0ull || size_u64 > (uint64_t)a->total_units) return BS_CORE_ERR_INVALID;
    uint32_t size_u = (uint32_t)size_u64;
    uint64_t align_u64 = (align_bytes > unit_sz) ? (align_bytes >> a->unit_shift) : 1ull;
    if (align_u64 == 0ull || align_u64 > (uint64_t)a->total_units) return BS_CORE_ERR_INVALID;
    uint32_t align_u = (uint32_t)align_u64;
    if (a->free_node_top < 2u) return BS_CORE_ERR_DEVICE;

    uint32_t picked = oa_pick_node(a, size_u, align_u);
    if (picked == BS_OA_UNUSED) return BS_CORE_ERR_DEVICE;
    oa_bin_remove(a, picked);

    uint32_t aligned_off = 0u;
    oa_split_node(a, picked, size_u, align_u, &aligned_off);
    a->alloc_count++;
    out->offset   = (uint64_t)aligned_off << a->unit_shift;
    out->size     = (uint64_t)size_u << a->unit_shift;
    out->node_id  = picked;
    out->reserved = 0u;
    return BS_CORE_OK;
}

static int oa_free(struct bs_offset_alloc *a, uint32_t node_idx) {
    if (!a || !a->nodes || node_idx >= a->max_nodes) return BS_CORE_ERR_INVALID;
    if (!a->nodes[node_idx].used) return BS_CORE_ERR_INVALID;
    struct bs_oa_node *n = &a->nodes[node_idx];
    uint32_t offset = n->data_offset;
    uint32_t size   = n->data_size;
    uint32_t prev   = n->neighbor_prev;
    uint32_t next   = n->neighbor_next;
    if (prev != BS_OA_UNUSED && !a->nodes[prev].used) {
        oa_bin_remove(a, prev);
        offset = a->nodes[prev].data_offset;
        size  += a->nodes[prev].data_size;
        uint32_t pp = a->nodes[prev].neighbor_prev;
        oa_push_node(a, prev);
        prev = pp;
    }
    if (next != BS_OA_UNUSED && !a->nodes[next].used) {
        oa_bin_remove(a, next);
        size += a->nodes[next].data_size;
        uint32_t nn = a->nodes[next].neighbor_next;
        oa_push_node(a, next);
        next = nn;
    }
    n->data_offset   = offset;
    n->data_size     = size;
    n->used          = 0u;
    n->neighbor_prev = prev;
    n->neighbor_next = next;
    if (prev != BS_OA_UNUSED) a->nodes[prev].neighbor_next = node_idx;
    if (next != BS_OA_UNUSED) a->nodes[next].neighbor_prev = node_idx;
    oa_bin_insert(a, node_idx);
    if (a->alloc_count > 0u) a->alloc_count--;
    return BS_CORE_OK;
}

static uint64_t oa_largest_free_bytes(const struct bs_offset_alloc *a) {
    if (!a || a->used_bins_top == 0u) return 0ull;
    uint32_t top  = 31u - (uint32_t)__builtin_clz(a->used_bins_top);
    uint32_t leaf = 31u - (uint32_t)__builtin_clz((uint32_t)a->used_bins[top]);
    uint32_t bin  = (top << BS_OA_MANTISSA_BITS) | leaf;
    uint32_t best = 0u;
    for (uint32_t cur = a->bin_heads[bin]; cur != BS_OA_UNUSED; cur = a->nodes[cur].bin_next) {
        if (a->nodes[cur].data_size > best) best = a->nodes[cur].data_size;
    }
    return (uint64_t)best << a->unit_shift;
}

/* ============================================================================
 * Option A Heap Pool & Placed/Sparse Resource Primitives
 * ============================================================================ */

static int heap_map_sparse_page_size(uint32_t sps, MTLSparsePageSize *out_mtl, uint32_t *out_bytes) {
    switch (sps) {
        case BS_CORE_SPARSE_PAGE_16K:
            if (out_mtl)   *out_mtl   = MTLSparsePageSize16;
            if (out_bytes) *out_bytes = 16384u;
            return 1;
        case BS_CORE_SPARSE_PAGE_64K:
            if (out_mtl)   *out_mtl   = MTLSparsePageSize64;
            if (out_bytes) *out_bytes = 65536u;
            return 1;
        case BS_CORE_SPARSE_PAGE_256K:
            if (out_mtl)   *out_mtl   = MTLSparsePageSize256;
            if (out_bytes) *out_bytes = 262144u;
            return 1;
        default:
            return 0;
    }
}

static MTLResourceOptions heap_buf_options(uint32_t storage_mode) {
    MTLResourceOptions opts = (storage_mode == BS_CORE_HEAP_STORAGE_SHARED)
        ? MTLResourceStorageModeShared : MTLResourceStorageModePrivate;
    return opts | MTLResourceHazardTrackingModeUntracked;
}

core_res_heap_t *core_res_heap_create(void) {
    core_res_heap_t *h = (core_res_heap_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*h));
    if (!h) return NULL;
    core_slot_pool_init(&h->heaps, (uint32_t)sizeof(struct core_heap_entry), 6u, BS_CORE_SLOT_HEAP);
    return h;
}

void core_res_heap_destroy(bs_core_res_t *res, core_res_heap_t *h) {
    if (!h) return;
    @autoreleasepool {
        uint32_t hw = core_slot_pool_high_water(&h->heaps);
        for (uint32_t i = 1u; i < hw; i++) {
            struct core_heap_entry *he = (struct core_heap_entry *)core_slot_pool_at(&h->heaps, i);
            if (!he) continue;
            bs_lock_lock(&he->lock);
            id<MTLHeap> obj = he->heap;
            he->heap = nil;
            oa_destroy(&he->alloc);
            bs_lock_unlock(&he->lock);
            if (obj) {
                core_resource_release_on_teardown(res, BS_CORE_SLOT_HEAP, obj);
                [obj release];
            }
        }
    }
    core_slot_pool_destroy(&h->heaps);
    bs_mem_host_free(NULL, h);
}

void core_res_heap_on_removed(void *user_ctx, id obj) {
    bs_core_res_t *res = (bs_core_res_t *)user_ctx;
    core_res_heap_t *hm = core_res_heap_sub(res);
    if (!hm || !obj) return;
    if (![obj conformsToProtocol:@protocol(MTLResource)]) return;
    if ([obj conformsToProtocol:@protocol(MTLTexture)]) {
        id<MTLTexture> t = (id<MTLTexture>)obj;
        if (t.parentTexture != nil || t.buffer != nil) return;
    }
    if (@available(macOS 26.0, *)) {
        if ([obj conformsToProtocol:@protocol(MTLTensor)] &&
            [(id<MTLTensor>)obj buffer] != nil) {
            return;
        }
    }
    id<MTLHeap> target = [(id<MTLResource>)obj heap];
    if (!target) return;
    uint32_t hw = core_slot_pool_high_water(&hm->heaps);
    for (uint32_t i = 1u; i < hw; i++) {
        struct core_heap_entry *he = (struct core_heap_entry *)core_slot_pool_at(&hm->heaps, i);
        if (!he) continue;
        bs_lock_lock(&he->lock);
        if (he->heap == target) {
            if (he->live_resources > 0u) he->live_resources--;
            bs_lock_unlock(&he->lock);
            return;
        }
        bs_lock_unlock(&he->lock);
    }
}

id<MTLHeap> NS_RETURNS_RETAINED core_resource_copy_heap(const bs_core_res_t *res, bs_heap_id heap_id) {
    core_res_heap_t *hm = core_res_heap_sub(res);
    uint32_t slot = (uint32_t)(heap_id.raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(heap_id.raw >> 32);
    struct core_heap_entry *he = (hm && gen != 0u)
                                     ? (struct core_heap_entry *)core_slot_pool_at(&hm->heaps, slot) : NULL;
    if (!he) return nil;
    bs_lock_lock(&he->lock);
    id<MTLHeap> out = (he->gen == gen && he->heap) ? [he->heap retain] : nil;
    bs_lock_unlock(&he->lock);
    return out;
}

bs_heap_id core_res_heap_vt_create(bs_core_res_t *res, const bs_core_heap_desc_t *desc) {
    bs_heap_id invalid = { 0ull };
    core_res_heap_t *hm = core_res_heap_sub(res);
    id<MTLDevice> dev   = core_res_device(res);
    if (!hm || !dev || !desc || desc->byte_size == 0ull) return invalid;
    bs_core_caps_t caps;
    core_res_slots_get_caps(res, &caps);
    if (caps.hw_scope.max_buffer_bytes > 0ull && desc->byte_size > caps.hw_scope.max_buffer_bytes) {
        bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_WARN,
                         "temper_heap_limit", __func__,
                         (uint32_t)(desc->byte_size > UINT32_MAX ? UINT32_MAX : desc->byte_size), 0u,
                         BS_NIB_FMT_U32, "max_buf",
                         (uint32_t)(caps.hw_scope.max_buffer_bytes > UINT32_MAX
                                        ? UINT32_MAX : caps.hw_scope.max_buffer_bytes));
        return invalid;
    }
    if (desc->sparse_page_size != BS_CORE_SPARSE_PAGE_NONE &&
        (caps.flags & BS_CORE_CAP_SPARSE_RESOURCES) == 0u) {
        bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_WARN,
                         "temper_sparse_fenced", __func__, desc->sparse_page_size, 0u,
                         BS_NIB_FMT_U32, "gpu_family", caps.gpu_family);
        return invalid;
    }

    uint32_t slot = core_slot_pool_alloc(&hm->heaps);
    struct core_heap_entry *he = (slot != 0u)
                                     ? (struct core_heap_entry *)core_slot_pool_at(&hm->heaps, slot) : NULL;
    if (!he) return invalid;

    id<MTLHeap> heap = nil;
    @autoreleasepool {
        MTLHeapDescriptor *hd = [[MTLHeapDescriptor alloc] init];
        if (hd) {
            hd.size               = (NSUInteger)desc->byte_size;
            hd.type               = (desc->heap_type == BS_CORE_HEAP_TYPE_AUTOMATIC)
                                        ? MTLHeapTypeAutomatic : MTLHeapTypePlacement;
            hd.storageMode        = (desc->storage_mode == BS_CORE_HEAP_STORAGE_SHARED)
                                        ? MTLStorageModeShared : MTLStorageModePrivate;
            hd.hazardTrackingMode = MTLHazardTrackingModeUntracked;
            if (hd.type == MTLHeapTypePlacement && desc->sparse_page_size != BS_CORE_SPARSE_PAGE_NONE) {
                if (@available(macOS 26.0, *)) {
                    MTLSparsePageSize mtl_sps = MTLSparsePageSize64;
                    if (heap_map_sparse_page_size(desc->sparse_page_size, &mtl_sps, NULL)) {
                        hd.maxCompatiblePlacementSparsePageSize = mtl_sps;
                    }
                }
            }
            heap = [dev newHeapWithDescriptor:hd];
            [hd release];
        }
    }
    if (!heap) {
        core_slot_pool_free(&hm->heaps, slot);
        return invalid;
    }

    struct bs_offset_alloc new_oa;
    (void)bs_mem_zero(NULL, &new_oa, sizeof(new_oa));
    if (desc->heap_type != BS_CORE_HEAP_TYPE_AUTOMATIC) {
        if (oa_init(&new_oa, (uint64_t)heap.size, desc->max_allocs) != BS_CORE_OK) {
            [heap release];
            core_slot_pool_free(&hm->heaps, slot);
            return invalid;
        }
    }

    (void)core_resource_prepare_obj(res, BS_CORE_SLOT_HEAP, heap);
    bs_lock_lock(&he->lock);
    uint32_t gen = he->gen + 1u;
    if (gen == 0u) gen = 1u;
    he->heap           = heap; /* adopts +1 from newHeapWithDescriptor */
    he->gen            = gen;
    he->heap_type      = desc->heap_type;
    he->storage_mode   = desc->storage_mode;
    he->live_resources = 0u;
    (void)bs_mem_copy(NULL, &he->alloc, sizeof(he->alloc), &new_oa, sizeof(new_oa));
    bs_lock_unlock(&he->lock);

    core_resource_commit_install(res, BS_CORE_SLOT_HEAP, slot, gen, heap, nil, 0u);
    bs_heap_id out = { ((uint64_t)gen << 32) | (uint64_t)slot };
    return out;
}

void core_res_heap_vt_destroy(bs_core_res_t *res, bs_heap_id heap_id, uint64_t retire_serial) {
    core_res_heap_t *hm = core_res_heap_sub(res);
    uint32_t slot = (uint32_t)(heap_id.raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(heap_id.raw >> 32);
    struct core_heap_entry *he = (hm && gen != 0u)
                                     ? (struct core_heap_entry *)core_slot_pool_at(&hm->heaps, slot) : NULL;
    if (!he) return;

    id<MTLHeap> old = nil;
    bs_lock_lock(&he->lock);
    if (he->gen == gen && he->heap) {
        old               = he->heap;
        he->heap          = nil;
        he->gen           = (gen + 1u == 0u) ? 1u : (gen + 1u);
        he->live_resources = 0u;
        oa_destroy(&he->alloc);
    }
    bs_lock_unlock(&he->lock);
    if (old) {
        core_resource_retire_obj(res, old, BS_CORE_SLOT_HEAP, slot, gen, retire_serial);
        [old release];
        core_slot_pool_free(&hm->heaps, slot);
    }
}

int core_res_heap_vt_alloc_range(bs_core_res_t *res, bs_heap_id heap_id,
                                 uint64_t byte_size, uint64_t align,
                                 bs_core_heap_alloc_t *out_alloc) {
    core_res_heap_t *hm = core_res_heap_sub(res);
    uint32_t slot = (uint32_t)(heap_id.raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(heap_id.raw >> 32);
    struct core_heap_entry *he = (hm && gen != 0u && out_alloc)
                                     ? (struct core_heap_entry *)core_slot_pool_at(&hm->heaps, slot) : NULL;
    if (!he) return BS_CORE_ERR_INVALID;
    bs_lock_lock(&he->lock);
    int rc = BS_CORE_ERR_INVALID;
    if (he->heap && he->gen == gen && he->heap_type == BS_CORE_HEAP_TYPE_PLACEMENT) {
        rc = oa_alloc(&he->alloc, byte_size, align, out_alloc);
    }
    bs_lock_unlock(&he->lock);
    return rc;
}

int core_res_heap_vt_free_range(bs_core_res_t *res, bs_heap_id heap_id,
                                const bs_core_heap_alloc_t *alloc) {
    core_res_heap_t *hm = core_res_heap_sub(res);
    uint32_t slot = (uint32_t)(heap_id.raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(heap_id.raw >> 32);
    struct core_heap_entry *he = (hm && gen != 0u && alloc)
                                     ? (struct core_heap_entry *)core_slot_pool_at(&hm->heaps, slot) : NULL;
    if (!he) return BS_CORE_ERR_INVALID;
    bs_lock_lock(&he->lock);
    int rc = BS_CORE_ERR_INVALID;
    if (he->heap && he->gen == gen && he->heap_type == BS_CORE_HEAP_TYPE_PLACEMENT) {
        rc = oa_free(&he->alloc, alloc->node_id);
    }
    bs_lock_unlock(&he->lock);
    return rc;
}

int core_res_heap_vt_stats(const bs_core_res_t *res, bs_heap_id heap_id,
                           bs_core_heap_stats_t *out_stats) {
    core_res_heap_t *hm = core_res_heap_sub(res);
    uint32_t slot = (uint32_t)(heap_id.raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(heap_id.raw >> 32);
    struct core_heap_entry *he = (hm && gen != 0u && out_stats)
                                     ? (struct core_heap_entry *)core_slot_pool_at(&hm->heaps, slot) : NULL;
    if (!he) return BS_CORE_ERR_INVALID;
    bs_lock_lock(&he->lock);
    if (!he->heap || he->gen != gen) {
        bs_lock_unlock(&he->lock);
        return BS_CORE_ERR_INVALID;
    }
    (void)bs_mem_zero(NULL, out_stats, sizeof(*out_stats));
    out_stats->live_resources = he->live_resources;
    if (he->heap_type == BS_CORE_HEAP_TYPE_PLACEMENT) {
        out_stats->total_bytes = he->alloc.total_bytes;
        uint64_t free_bytes    = (uint64_t)he->alloc.free_units << he->alloc.unit_shift;
        out_stats->used_bytes  = (he->alloc.total_bytes >= free_bytes)
                                     ? (he->alloc.total_bytes - free_bytes) : 0ull;
        out_stats->largest_free_block = oa_largest_free_bytes(&he->alloc);
        out_stats->alloc_count        = he->alloc.alloc_count;
    } else {
        out_stats->total_bytes        = (uint64_t)he->heap.size;
        out_stats->used_bytes         = (uint64_t)he->heap.usedSize;
        out_stats->largest_free_block = (uint64_t)[he->heap maxAvailableSizeWithAlignment:256u];
        out_stats->alloc_count        = he->live_resources;
    }
    bs_lock_unlock(&he->lock);
    return BS_CORE_OK;
}

int core_res_heap_vt_buf_sa(const bs_core_res_t *res, uint64_t byte_size,
                            uint32_t storage_mode, bs_core_size_align_t *out_sa) {
    id<MTLDevice> dev = core_res_device(res);
    if (!dev || byte_size == 0ull || !out_sa) return BS_CORE_ERR_INVALID;
    MTLSizeAndAlign sa = [dev heapBufferSizeAndAlignWithLength:(NSUInteger)byte_size
                                                       options:heap_buf_options(storage_mode)];
    out_sa->size  = (uint64_t)sa.size;
    out_sa->align = (uint64_t)sa.align;
    return BS_CORE_OK;
}

int core_res_heap_vt_tex_sa(const bs_core_res_t *res, const bs_core_texture_desc_t *desc,
                            uint32_t storage_mode, bs_core_size_align_t *out_sa) {
    id<MTLDevice> dev = core_res_device(res);
    if (!dev || !desc || desc->width == 0u || desc->height == 0u || !out_sa) {
        return BS_CORE_ERR_INVALID;
    }
    bs_core_caps_t caps;
    core_res_slots_get_caps(res, &caps);
    MTLStorageMode sm = (storage_mode == BS_CORE_HEAP_STORAGE_SHARED)
        ? MTLStorageModeShared : MTLStorageModePrivate;
    MTLTextureDescriptor *td = core_resource_new_tex_desc(desc, 1, sm, MTLHazardTrackingModeUntracked,
                                                          caps.hw_features, NULL);
    if (!td) return BS_CORE_ERR_INVALID;
    MTLSizeAndAlign sa = [dev heapTextureSizeAndAlignWithDescriptor:td];
    [td release];
    out_sa->size  = (uint64_t)sa.size;
    out_sa->align = (uint64_t)sa.align;
    return BS_CORE_OK;
}

static id<MTLHeap> NS_RETURNS_RETAINED heap_copy_with_props(const bs_core_res_t *res, bs_heap_id heap_id,
                                                            uint32_t *out_htype, uint32_t *out_smode) {
    core_res_heap_t *hm = core_res_heap_sub(res);
    uint32_t slot = (uint32_t)(heap_id.raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(heap_id.raw >> 32);
    struct core_heap_entry *he = (hm && gen != 0u)
                                     ? (struct core_heap_entry *)core_slot_pool_at(&hm->heaps, slot) : NULL;
    if (!he) return nil;
    id<MTLHeap> heap = nil;
    bs_lock_lock(&he->lock);
    if (he->heap && he->gen == gen) {
        heap       = [he->heap retain];
        *out_htype = he->heap_type;
        *out_smode = he->storage_mode;
    }
    bs_lock_unlock(&he->lock);
    return heap;
}

static void heap_note_placed(bs_core_res_t *res, bs_heap_id heap_id) {
    core_res_heap_t *hm = core_res_heap_sub(res);
    uint32_t slot = (uint32_t)(heap_id.raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(heap_id.raw >> 32);
    struct core_heap_entry *he = (hm && gen != 0u)
                                     ? (struct core_heap_entry *)core_slot_pool_at(&hm->heaps, slot) : NULL;
    if (!he) return;
    bs_lock_lock(&he->lock);
    if (he->gen == gen) he->live_resources++;
    bs_lock_unlock(&he->lock);
}

static id<MTLBuffer> NS_RETURNS_RETAINED heap_new_buf_on_heap(bs_core_res_t *res,
                                                              bs_heap_id heap_id,
                                                              uint64_t heap_offset,
                                                              uint64_t byte_size,
                                                              const void *init_data,
                                                              uint32_t init_len) {
    if (!res || byte_size == 0ull) return nil;
    uint32_t htype = 0u, smode = 0u;
    id<MTLHeap> heap = heap_copy_with_props(res, heap_id, &htype, &smode);
    if (!heap) return nil;
    id<MTLBuffer> buf = nil;
    @autoreleasepool {
        MTLResourceOptions opts = heap_buf_options(smode);
        if (htype == BS_CORE_HEAP_TYPE_AUTOMATIC) {
            buf = [heap newBufferWithLength:(NSUInteger)byte_size options:opts];
        } else {
            buf = [heap newBufferWithLength:(NSUInteger)byte_size
                                    options:opts
                                     offset:(NSUInteger)heap_offset];
        }
    }
    [heap release];
    if (!buf) return nil;
    if (init_data && init_len > 0u && smode == BS_CORE_HEAP_STORAGE_SHARED) {
        uint64_t n = ((uint64_t)init_len <= byte_size) ? (uint64_t)init_len : byte_size;
        (void)bs_mem_copy(NULL, core_resource_buf_contents(buf), byte_size, init_data, n);
    }
    return buf;
}

static id<MTLTexture> NS_RETURNS_RETAINED heap_new_tex_on_heap(bs_core_res_t *res,
                                                               bs_heap_id heap_id,
                                                               uint64_t heap_offset,
                                                               const bs_core_texture_desc_t *desc) {
    if (!res || !desc || desc->width == 0u || desc->height == 0u) return nil;
    uint32_t htype = 0u, smode = 0u;
    id<MTLHeap> heap = heap_copy_with_props(res, heap_id, &htype, &smode);
    if (!heap) return nil;
    bs_core_caps_t caps;
    core_res_slots_get_caps(res, &caps);
    id<MTLTexture> tex = nil;
    @autoreleasepool {
        MTLStorageMode sm = (smode == BS_CORE_HEAP_STORAGE_SHARED)
            ? MTLStorageModeShared : MTLStorageModePrivate;
        MTLTextureDescriptor *td = core_resource_new_tex_desc(desc, 1, sm, MTLHazardTrackingModeUntracked,
                                                              caps.hw_features, NULL);
        if (td) {
            if (htype == BS_CORE_HEAP_TYPE_AUTOMATIC) {
                tex = [heap newTextureWithDescriptor:td];
            } else {
                tex = [heap newTextureWithDescriptor:td offset:(NSUInteger)heap_offset];
            }
            [td release];
        }
    }
    [heap release];
    return tex;
}

bs_buf_id core_res_heap_vt_create_buf(bs_core_res_t *res, bs_heap_id heap_id,
                                      uint64_t heap_offset, uint64_t byte_size,
                                      const void *init_data, uint32_t init_len) {
    bs_buf_id out = { 0ull };
    id<MTLBuffer> buf = heap_new_buf_on_heap(res, heap_id, heap_offset, byte_size,
                                             init_data, init_len);
    if (!buf) return out;
    out = core_resource_install_buf(res, buf);
    [buf release];
    if (BS_BUF_ID_IS_VALID(out)) heap_note_placed(res, heap_id);
    return out;
}

bs_tex_id core_res_heap_vt_create_tex(bs_core_res_t *res, bs_heap_id heap_id,
                                      uint64_t heap_offset, const bs_core_texture_desc_t *desc) {
    bs_tex_id out = { 0ull };
    id<MTLTexture> tex = heap_new_tex_on_heap(res, heap_id, heap_offset, desc);
    if (!tex) return out;
    out = core_resource_install_tex(res, tex);
    [tex release];
    if (BS_TEX_ID_IS_VALID(out)) heap_note_placed(res, heap_id);
    return out;
}

static int heap_make_mtl_aliasable(id<MTLResource> resource) {
    if (!resource || resource.heap == nil) return BS_CORE_ERR_INVALID;
    if ([resource conformsToProtocol:@protocol(MTLTexture)]) {
        if (((id<MTLTexture>)resource).parentTexture != nil) return BS_CORE_ERR_INVALID;
    }
    [resource makeAliasable];
    return BS_CORE_OK;
}

int core_res_heap_vt_make_buf_aliasable(const bs_core_res_t *res, bs_buf_id buf_id) {
    id<MTLBuffer> buf = core_resource_copy_buf(res, buf_id);
    if (!buf) return BS_CORE_ERR_INVALID;
    int rc = heap_make_mtl_aliasable(buf);
    [buf release];
    return rc;
}

int core_res_heap_vt_make_tex_aliasable(const bs_core_res_t *res, bs_tex_id tex_id) {
    id<MTLTexture> tex = core_resource_copy_tex(res, tex_id);
    if (!tex) return BS_CORE_ERR_INVALID;
    int rc = heap_make_mtl_aliasable(tex);
    [tex release];
    return rc;
}

/* ============================================================================
 * Lifetime-Aware Placed-Heap Interval Coloring Planner (Single Owner)
 * ============================================================================ */

static int heap_plan_align_up64(uint64_t v, uint64_t a, uint64_t *out) {
    if (a <= 1ull) { *out = v; return 1; }
    uint64_t tmp = 0ull;
    if (__builtin_add_overflow(v, a - 1ull, &tmp)) return 0;
    *out = tmp & ~(a - 1ull);
    return 1;
}

static void heap_plan_sort_order(const bs_core_heap_interval_t *reqs, uint32_t count,
                                 uint32_t *order) {
    for (uint32_t i = 1u; i < count; i++) {
        uint32_t key = order[i];
        uint32_t j = i;
        while (j > 0u) {
            uint32_t prev = order[j - 1u];
            int less = (reqs[key].first_pass < reqs[prev].first_pass) ||
                       (reqs[key].first_pass == reqs[prev].first_pass &&
                        reqs[key].last_pass > reqs[prev].last_pass) ||
                       (reqs[key].first_pass == reqs[prev].first_pass &&
                        reqs[key].last_pass == reqs[prev].last_pass &&
                        reqs[key].byte_size > reqs[prev].byte_size);
            if (!less) break;
            order[j] = prev;
            j--;
        }
        order[j] = key;
    }
}

static int heap_plan_find_offset(const bs_core_heap_interval_t *reqs, const uint32_t *order,
                                 uint32_t oi, const uint8_t *placed,
                                 const uint64_t *offsets, uint64_t *out_cand) {
    uint32_t idx   = order[oi];
    uint64_t sz    = reqs[idx].byte_size;
    uint64_t align = reqs[idx].align ? reqs[idx].align : 4096ull;
    uint32_t b_i   = reqs[idx].first_pass;
    uint32_t d_i   = reqs[idx].last_pass;
    uint64_t cand  = 0ull;
    for (;;) {
        if (!heap_plan_align_up64(cand, align, &cand)) return 0;
        uint64_t cand_end = 0ull;
        if (__builtin_add_overflow(cand, sz, &cand_end)) return 0;
        uint64_t bump_to  = 0ull;
        int conflict = 0;
        for (uint32_t oj = 0u; oj < oi; oj++) {
            uint32_t j = order[oj];
            if (!placed[j]) continue;
            if (reqs[j].first_pass <= d_i && b_i <= reqs[j].last_pass) {
                uint64_t j0 = offsets[j];
                uint64_t j1 = j0 + reqs[j].byte_size;
                if (cand < j1 && j0 < cand_end) {
                    conflict = 1;
                    if (j1 > bump_to) bump_to = j1;
                }
            }
        }
        if (!conflict) { *out_cand = cand; return 1; }
        if (bump_to <= cand) return 0;
        cand = bump_to;
    }
}

static int heap_plan_aliases_dead(const bs_core_heap_interval_t *reqs, const uint32_t *order,
                                  uint32_t oi, const uint8_t *placed,
                                  const uint64_t *offsets, uint64_t cand, uint64_t sz) {
    uint32_t b_i = reqs[order[oi]].first_pass;
    for (uint32_t oj = 0u; oj < oi; oj++) {
        uint32_t j = order[oj];
        if (!placed[j] || reqs[j].last_pass >= b_i) continue;
        uint64_t j0 = offsets[j];
        uint64_t j1 = j0 + reqs[j].byte_size;
        if (cand < j1 && j0 < cand + sz) return 1;
    }
    return 0;
}

int core_res_heap_vt_plan_intervals(const bs_core_heap_interval_t *reqs, uint32_t count,
                                    uint64_t *out_offsets, uint8_t *out_aliases,
                                    uint64_t *out_total_bytes, uint32_t *out_aliased_count) {
    if (out_total_bytes)   *out_total_bytes   = 0ull;
    if (out_aliased_count) *out_aliased_count = 0u;
    if (count == 0u) return BS_CORE_OK;
    if (!reqs || !out_offsets || count > BS_CORE_HEAP_MAX_INTERVALS) return BS_CORE_ERR_INVALID;

    uint32_t order[BS_CORE_HEAP_MAX_INTERVALS];
    for (uint32_t i = 0u; i < count; i++) {
        uint64_t al = reqs[i].align;
        if (reqs[i].byte_size == 0ull || reqs[i].last_pass < reqs[i].first_pass ||
            (al != 0ull && (al & (al - 1ull)) != 0ull)) {
            return BS_CORE_ERR_INVALID;
        }
        order[i] = i;
        out_offsets[i] = 0ull;
        if (out_aliases) out_aliases[i] = 0u;
    }
    heap_plan_sort_order(reqs, count, order);

    uint8_t placed[BS_CORE_HEAP_MAX_INTERVALS];
    (void)bs_mem_zero(NULL, placed, sizeof(placed));
    uint64_t peak = 0ull;
    uint32_t aliased = 0u;

    for (uint32_t oi = 0u; oi < count; oi++) {
        uint32_t idx  = order[oi];
        uint64_t sz   = reqs[idx].byte_size;
        uint64_t cand = 0ull;
        if (!heap_plan_find_offset(reqs, order, oi, placed, out_offsets, &cand)) {
            return BS_CORE_ERR_INVALID;
        }
        out_offsets[idx] = cand;
        placed[idx] = 1u;
        if (cand + sz > peak) peak = cand + sz;
        if (heap_plan_aliases_dead(reqs, order, oi, placed, out_offsets, cand, sz)) {
            if (out_aliases) out_aliases[idx] = 1u;
            aliased++;
        }
    }
    uint64_t aligned_peak = 0ull;
    if (!heap_plan_align_up64(peak, 4096ull, &aligned_peak)) return BS_CORE_ERR_INVALID;
    if (out_total_bytes)   *out_total_bytes   = aligned_peak;
    if (out_aliased_count) *out_aliased_count = aliased;
    return BS_CORE_OK;
}

int core_res_heap_vt_plan_lifetimes(const bs_polish_pfx_heap_req_t *reqs, uint32_t count,
                                    bs_polish_pfx_heap_plan_t *out_plan) {
    if (!out_plan) return BS_CORE_ERR_INVALID;
    (void)bs_mem_zero(NULL, out_plan, sizeof(*out_plan));
    if (count == 0u) return BS_CORE_OK;
    if (!reqs || count > BS_POLISH_PFX_MAX_HEAP_REQS) return BS_CORE_ERR_INVALID;

    bs_core_heap_interval_t ivs[BS_POLISH_PFX_MAX_HEAP_REQS];
    uint8_t aliases[BS_POLISH_PFX_MAX_HEAP_REQS];
    for (uint32_t i = 0u; i < count; i++) {
        ivs[i].byte_size  = reqs[i].byte_size;
        ivs[i].align      = reqs[i].align;
        ivs[i].first_pass = reqs[i].first_pass;
        ivs[i].last_pass  = reqs[i].last_pass;
    }
    int rc = core_res_heap_vt_plan_intervals(ivs, count, out_plan->offsets, aliases,
                                             &out_plan->total_bytes, &out_plan->aliased_count);
    if (rc != BS_CORE_OK) {
        (void)bs_mem_zero(NULL, out_plan, sizeof(*out_plan));
        return rc;
    }
    for (uint32_t i = 0u; i < count; i++) {
        if (aliases[i]) out_plan->alias_barrier_mask |= (1u << i);
    }
    out_plan->count = count;
    return BS_CORE_OK;
}

/* ============================================================================
 * Placement Sparse Resources
 * ============================================================================ */

int core_res_heap_vt_query_sparse_tile(const bs_core_res_t *res, uint32_t pixel_format,
                                       uint32_t sample_count, uint32_t sparse_page_size,
                                       bs_core_sparse_tile_info_t *out_info) {
    id<MTLDevice> dev = core_res_device(res);
    if (!dev || !out_info) return BS_CORE_ERR_INVALID;
    bs_core_caps_t caps;
    core_res_slots_get_caps(res, &caps);
    if ((caps.flags & BS_CORE_CAP_SPARSE_RESOURCES) == 0u) return BS_CORE_ERR_INVALID;
    MTLSparsePageSize mtl_sps = MTLSparsePageSize64;
    uint32_t page_bytes = 0u;
    if (!heap_map_sparse_page_size(sparse_page_size, &mtl_sps, &page_bytes)) {
        return BS_CORE_ERR_INVALID;
    }
    NSUInteger sc     = (sample_count > 0u) ? (NSUInteger)sample_count : 1u;
    MTLTextureType tt = (sc > 1u) ? MTLTextureType2DMultisample : MTLTextureType2D;
    MTLSize sz = [dev sparseTileSizeWithTextureType:tt
                                        pixelFormat:(MTLPixelFormat)pixel_format
                                        sampleCount:sc
                                     sparsePageSize:mtl_sps];
    out_info->tile_w     = (uint32_t)sz.width;
    out_info->tile_h     = (uint32_t)sz.height;
    out_info->tile_d     = (uint32_t)sz.depth;
    out_info->page_bytes = page_bytes;
    return BS_CORE_OK;
}

static id<MTLTexture> NS_RETURNS_RETAINED heap_new_sparse_tex(
    const bs_core_res_t *res, const bs_core_sparse_texture_desc_t *desc) {
    id<MTLDevice> dev = core_res_device(res);
    if (!dev || !desc || desc->tex.width == 0u || desc->tex.height == 0u) return nil;
    bs_core_caps_t caps;
    core_res_slots_get_caps(res, &caps);
    if ((caps.flags & BS_CORE_CAP_SPARSE_RESOURCES) == 0u) {
        bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_WARN,
                         "temper_sparse_fenced", __func__, desc->sparse_page_size, 0u,
                         BS_NIB_FMT_U32, "gpu_family", caps.gpu_family);
        return nil;
    }
    if (!core_resource_tex_dims_fit(&caps.hw_scope, &desc->tex, NULL)) return nil;
    MTLSparsePageSize mtl_sps = MTLSparsePageSize64;
    if (!heap_map_sparse_page_size(desc->sparse_page_size, &mtl_sps, NULL)) return nil;
    id<MTLTexture> tex = nil;
    @autoreleasepool {
        if (@available(macOS 26.0, *)) {
            MTLTextureDescriptor *td = core_resource_new_tex_desc(&desc->tex, 1, MTLStorageModePrivate,
                                                                  MTLHazardTrackingModeUntracked,
                                                                  caps.hw_features, NULL);
            if (td) {
                td.placementSparsePageSize = mtl_sps;
                tex = [dev newTextureWithDescriptor:td];
                [td release];
            }
        }
    }
    return tex;
}

static id<MTLBuffer> NS_RETURNS_RETAINED heap_new_sparse_buf(
    const bs_core_res_t *res, const bs_core_sparse_buffer_desc_t *desc) {
    id<MTLDevice> dev = core_res_device(res);
    if (!dev || !desc || desc->byte_size == 0ull) return nil;
    bs_core_caps_t caps;
    core_res_slots_get_caps(res, &caps);
    if ((caps.flags & BS_CORE_CAP_SPARSE_RESOURCES) == 0u) {
        bs_nibbler_fault(core_res_nibbler(res), "core.resource", BS_NIB_LEVEL_WARN,
                         "temper_sparse_fenced", __func__, desc->sparse_page_size, 0u,
                         BS_NIB_FMT_U32, "gpu_family", caps.gpu_family);
        return nil;
    }
    if (caps.hw_scope.max_buffer_bytes > 0ull && desc->byte_size > caps.hw_scope.max_buffer_bytes) {
        return nil;
    }
    MTLSparsePageSize mtl_sps = MTLSparsePageSize64;
    if (!heap_map_sparse_page_size(desc->sparse_page_size, &mtl_sps, NULL)) return nil;
    id<MTLBuffer> buf = nil;
    @autoreleasepool {
        if (@available(macOS 26.0, *)) {
            buf = [dev newBufferWithLength:(NSUInteger)desc->byte_size
                                   options:(MTLResourceStorageModePrivate | MTLResourceHazardTrackingModeUntracked)
                   placementSparsePageSize:mtl_sps];
        }
    }
    return buf;
}

bs_tex_id core_res_heap_vt_create_sparse_tex(bs_core_res_t *res,
                                             const bs_core_sparse_texture_desc_t *desc) {
    bs_tex_id out = { 0ull };
    id<MTLTexture> tex = heap_new_sparse_tex(res, desc);
    if (!tex) return out;
    out = core_resource_install_tex(res, tex);
    [tex release];
    return out;
}

bs_buf_id core_res_heap_vt_create_sparse_buf(bs_core_res_t *res,
                                             const bs_core_sparse_buffer_desc_t *desc) {
    bs_buf_id out = { 0ull };
    id<MTLBuffer> buf = heap_new_sparse_buf(res, desc);
    if (!buf) return out;
    out = core_resource_install_buf(res, buf);
    [buf release];
    return out;
}

int core_resource_update_sparse_tex_mappings(bs_core_res_t *res,
                                             id<MTLTexture> tex,
                                             bs_heap_id heap_id,
                                             const bs_core_sparse_tex_op_t *ops,
                                             uint32_t op_count,
                                             bs_lock_t *queue_lock,
                                             core_resource_sparse_post_cb_t post_cb,
                                             void *post_ctx) {
    id<MTL4CommandQueue> queue = core_res_queue(res);
    if (!res || !queue || !tex || !ops || op_count == 0u) return BS_CORE_ERR_INVALID;
    id<MTLHeap> heap = BS_HEAP_ID_IS_VALID(heap_id) ? core_resource_copy_heap(res, heap_id) : nil;

    MTL4UpdateSparseTextureMappingOperation *mops =
        (MTL4UpdateSparseTextureMappingOperation *)bs_mem_host_alloc(NULL, (uint64_t)op_count * sizeof(*mops), 16u);
    if (!mops) {
        [heap release];
        return BS_CORE_ERR_DEVICE;
    }
    for (uint32_t i = 0u; i < op_count; i++) {
        if (ops[i].mode == BS_CORE_SPARSE_MAP && !heap) {
            bs_mem_host_free(NULL, mops);
            [heap release];
            return BS_CORE_ERR_INVALID;
        }
        mops[i].mode          = (ops[i].mode == BS_CORE_SPARSE_UNMAP)
                                    ? MTLSparseTextureMappingModeUnmap : MTLSparseTextureMappingModeMap;
        mops[i].textureRegion = MTLRegionMake3D(ops[i].ox, ops[i].oy, ops[i].oz,
                                                ops[i].sx, ops[i].sy, ops[i].sz ? ops[i].sz : 1u);
        mops[i].textureLevel  = ops[i].mip_level;
        mops[i].textureSlice  = ops[i].slice;
        mops[i].heapOffset    = ops[i].heap_tile_offset;
    }

    core_resource_commit_residency_if_dirty(res);
    if (queue_lock) bs_lock_lock(queue_lock);
    [queue updateTextureMappings:tex heap:heap operations:mops count:op_count];
    if (post_cb) post_cb(post_ctx);
    if (queue_lock) bs_lock_unlock(queue_lock);

    bs_mem_host_free(NULL, mops);
    [heap release];
    return BS_CORE_OK;
}

int core_resource_update_sparse_buf_mappings(bs_core_res_t *res,
                                             id<MTLBuffer> buf,
                                             bs_heap_id heap_id,
                                             const bs_core_sparse_buf_op_t *ops,
                                             uint32_t op_count,
                                             bs_lock_t *queue_lock,
                                             core_resource_sparse_post_cb_t post_cb,
                                             void *post_ctx) {
    id<MTL4CommandQueue> queue = core_res_queue(res);
    if (!res || !queue || !buf || !ops || op_count == 0u) return BS_CORE_ERR_INVALID;
    id<MTLHeap> heap = BS_HEAP_ID_IS_VALID(heap_id) ? core_resource_copy_heap(res, heap_id) : nil;

    MTL4UpdateSparseBufferMappingOperation *mops =
        (MTL4UpdateSparseBufferMappingOperation *)bs_mem_host_alloc(NULL, (uint64_t)op_count * sizeof(*mops), 16u);
    if (!mops) {
        [heap release];
        return BS_CORE_ERR_DEVICE;
    }
    for (uint32_t i = 0u; i < op_count; i++) {
        if (ops[i].mode == BS_CORE_SPARSE_MAP && !heap) {
            bs_mem_host_free(NULL, mops);
            [heap release];
            return BS_CORE_ERR_INVALID;
        }
        mops[i].mode        = (ops[i].mode == BS_CORE_SPARSE_UNMAP)
                                  ? MTLSparseTextureMappingModeUnmap : MTLSparseTextureMappingModeMap;
        mops[i].bufferRange = NSMakeRange(ops[i].tile_offset, ops[i].tile_count);
        mops[i].heapOffset  = ops[i].heap_tile_offset;
    }

    core_resource_commit_residency_if_dirty(res);
    if (queue_lock) bs_lock_lock(queue_lock);
    [queue updateBufferMappings:buf heap:heap operations:mops count:op_count];
    if (post_cb) post_cb(post_ctx);
    if (queue_lock) bs_lock_unlock(queue_lock);

    bs_mem_host_free(NULL, mops);
    [heap release];
    return BS_CORE_OK;
}

int core_res_heap_vt_update_sparse_tex(bs_core_res_t *res, bs_tex_id tex_id, bs_heap_id heap_id,
                                       const bs_core_sparse_tex_op_t *ops, uint32_t op_count) {
    if (!res || !BS_TEX_ID_IS_VALID(tex_id) || !ops || op_count == 0u) return BS_CORE_ERR_INVALID;
    id<MTLTexture> tex = core_resource_copy_tex(res, tex_id);
    if (!tex) return BS_CORE_ERR_INVALID;
    bs_lock_t *qlock = NULL;
    core_resource_sparse_post_cb_t post_cb = NULL;
    void *post_ctx = NULL;
    core_res_get_sparse_hooks(res, &qlock, &post_cb, &post_ctx);
    int rc = core_resource_update_sparse_tex_mappings(res, tex, heap_id, ops, op_count,
                                                      qlock, post_cb, post_ctx);
    [tex release];
    return rc;
}

int core_res_heap_vt_update_sparse_buf(bs_core_res_t *res, bs_buf_id buf_id, bs_heap_id heap_id,
                                       const bs_core_sparse_buf_op_t *ops, uint32_t op_count) {
    if (!res || !BS_BUF_ID_IS_VALID(buf_id) || !ops || op_count == 0u) return BS_CORE_ERR_INVALID;
    id<MTLBuffer> buf = core_resource_copy_buf(res, buf_id);
    if (!buf) return BS_CORE_ERR_INVALID;
    bs_lock_t *qlock = NULL;
    core_resource_sparse_post_cb_t post_cb = NULL;
    void *post_ctx = NULL;
    core_res_get_sparse_hooks(res, &qlock, &post_cb, &post_ctx);
    int rc = core_resource_update_sparse_buf_mappings(res, buf, heap_id, ops, op_count,
                                                      qlock, post_cb, post_ctx);
    [buf release];
    return rc;
}
