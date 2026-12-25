/*
 * Blacksmith/anvil/src/bs_anvil_heap.c
 * Spine Box: Anvil — Leaf Option A Placement MTLHeap Pool & Transient Aliasing Engine.
 *
 * Pure C23 leaf: ZERO calls into bs_anvil.c or bs_anvil_stream.c (strictly acyclic DAG
 * for Gate A10f), ZERO Metal/ObjC/guest-API headers, ZERO mutable globals, ZERO libc mem.
 */
#include "bs_anvil_internal.h"

void anvil_heap_teardown_locked(bs_anvil_t *a, uint64_t retire_serial) {
    if (!a || !a->deps.res || !a->deps.mem_vt) return;
    for (uint32_t i = 0u; i < a->heap_res_cnt; i++) {
        const anvil_heap_res_t *r = &a->heap_res[i];
        if (r->handle_raw == 0ull) continue;
        if (r->is_tex && a->deps.mem_vt->destroy_tex) {
            bs_tex_id tid = { r->handle_raw };
            a->deps.mem_vt->destroy_tex(a->deps.res, tid, retire_serial);
        } else if (!r->is_tex && a->deps.mem_vt->destroy_buf) {
            bs_buf_id bid = { r->handle_raw };
            a->deps.mem_vt->destroy_buf(a->deps.res, bid, retire_serial);
        }
    }
    if (a->heap_ready && BS_HEAP_ID_IS_VALID(a->heap_id) && a->deps.mem_vt->destroy_heap) {
        a->deps.mem_vt->destroy_heap(a->deps.res, a->heap_id, retire_serial);
    }
    a->heap_res_cnt = 0u;
    a->heap_ready   = 0u;
    a->heap_id.raw  = 0ull;
}

static int anvil_heap_track_locked(bs_anvil_t *a, uint8_t is_tex, uint32_t slot, uint64_t handle_raw) {
    if (!a || handle_raw == 0ull) return 0;
    for (uint32_t i = 0u; i < a->heap_res_cnt; i++) {
        if (a->heap_res[i].handle_raw == handle_raw && a->heap_res[i].is_tex == is_tex) {
            a->heap_res[i].slot = slot;
            return 1;
        }
    }
    if (a->heap_res_cnt >= a->heap_res_cap) {
        if (a->heap_res_cap > (UINT32_MAX / 2u)) return 0;
        uint32_t ncap = a->heap_res_cap ? (a->heap_res_cap * 2u) : 16u;
        anvil_heap_res_t *nr = (anvil_heap_res_t *)bs_mem_host_realloc(
            a->host_mem, a->heap_res, (uint64_t)ncap * sizeof(*nr), 16u);
        if (!nr) return 0;
        a->heap_res     = nr;
        a->heap_res_cap = ncap;
    }
    a->heap_res[a->heap_res_cnt++] = (anvil_heap_res_t){ is_tex, { 0 }, slot, handle_raw };
    return 1;
}

static int anvil_heap_untrack_locked(bs_anvil_t *a, uint8_t is_tex, uint64_t handle_raw,
                                     uint32_t *out_slot) {
    if (out_slot) *out_slot = 0u;
    if (!a || handle_raw == 0ull) return 0;
    for (uint32_t i = 0u; i < a->heap_res_cnt; i++) {
        if (a->heap_res[i].handle_raw == handle_raw && a->heap_res[i].is_tex == is_tex) {
            if (out_slot) *out_slot = a->heap_res[i].slot;
            a->heap_res[i] = a->heap_res[--a->heap_res_cnt];
            return 1;
        }
    }
    return 0;
}

int bs_anvil_heap_pool_init(bs_anvil_t *a, uint64_t byte_size, uint32_t storage_mode) {
    if (!a || byte_size == 0ull || !a->deps.mem_vt->create_heap) {
        bs_nibbler_fault(a ? a->deps.nibbler : NULL, "engine.rg", BS_NIB_LEVEL_ERROR,
                         "rg_heap_fail", __func__, 0u, 0u, BS_NIB_FMT_U32, "heap_step", 1u);
        return BS_ANVIL_ERR_INVALID;
    }
    bs_core_heap_desc_t hd;
    (void)bs_mem_zero(a->host_mem, &hd, sizeof(hd));
    hd.byte_size    = byte_size;
    hd.storage_mode = storage_mode;
    hd.heap_type    = BS_CORE_HEAP_TYPE_PLACEMENT;
    bs_lock_lock(&a->heap_lock);
    uint64_t retire = __atomic_load_n(&a->trans_last_retire, __ATOMIC_ACQUIRE);
    if (a->heap_ready) anvil_heap_teardown_locked(a, retire);
    bs_heap_id hid = a->deps.mem_vt->create_heap(a->deps.res, &hd);
    if (!BS_HEAP_ID_IS_VALID(hid)) {
        bs_lock_unlock(&a->heap_lock);
        bs_nibbler_fault(a->deps.nibbler, "engine.rg", BS_NIB_LEVEL_ERROR, "rg_heap_fail",
                         __func__, 0u, 0u, BS_NIB_FMT_U32, "heap_step", 3u);
        return BS_ANVIL_ERR_INVALID;
    }
    a->heap_id           = hid;
    a->heap_storage_mode = storage_mode;
    a->heap_ready        = 1u;
    bs_lock_unlock(&a->heap_lock);
    return BS_ANVIL_OK;
}

int bs_anvil_heap_pool_alloc_buf(bs_anvil_t *a, uint64_t byte_size,
                                 const void *init_data, uint32_t init_len,
                                 bs_buf_id *out_buf, struct bs_core_heap_alloc *out_alloc) {
    if (!a || byte_size == 0ull || !out_buf || !out_alloc) return BS_ANVIL_ERR_INVALID;
    out_buf->raw = 0ull;
    const bs_core_memory_contract_v1_t *mv = a->deps.mem_vt;
    if (!mv->heap_buf_size_align || !mv->heap_alloc_range || !mv->create_buf_on_heap) {
        return BS_ANVIL_ERR_INVALID;
    }
    bs_lock_lock(&a->heap_lock);
    if (!a->heap_ready || !BS_HEAP_ID_IS_VALID(a->heap_id)) {
        bs_lock_unlock(&a->heap_lock);
        return BS_ANVIL_ERR_INVALID;
    }
    bs_core_size_align_t sa;
    bs_core_heap_alloc_t ha;
    (void)bs_mem_zero(a->host_mem, &sa, sizeof(sa));
    (void)bs_mem_zero(a->host_mem, &ha, sizeof(ha));
    if (mv->heap_buf_size_align(a->deps.res, byte_size, a->heap_storage_mode, &sa) != BS_CORE_OK ||
        mv->heap_alloc_range(a->deps.res, a->heap_id, sa.size, sa.align, &ha) != BS_CORE_OK) {
        bs_lock_unlock(&a->heap_lock);
        bs_nibbler_fault(a->deps.nibbler, "engine.rg", BS_NIB_LEVEL_ERROR, "rg_heap_fail",
                         __func__, 0u, 0u, BS_NIB_FMT_U32, "heap_step", 6u);
        return BS_ANVIL_ERR_FULL;
    }
    bs_buf_id bid = mv->create_buf_on_heap(a->deps.res, a->heap_id, ha.offset, byte_size,
                                           init_data, init_len);
    if (!BS_BUF_ID_IS_VALID(bid)) {
        if (mv->heap_free_range) (void)mv->heap_free_range(a->deps.res, a->heap_id, &ha);
        bs_lock_unlock(&a->heap_lock);
        bs_nibbler_fault(a->deps.nibbler, "engine.rg", BS_NIB_LEVEL_ERROR, "rg_heap_fail",
                         __func__, 0u, 0u, BS_NIB_FMT_U32, "heap_step", 7u);
        return BS_ANVIL_ERR_INVALID;
    }
    if (!anvil_heap_track_locked(a, 0u, 0u, bid.raw)) {
        if (mv->make_buf_aliasable) (void)mv->make_buf_aliasable(a->deps.res, bid);
        if (mv->heap_free_range) (void)mv->heap_free_range(a->deps.res, a->heap_id, &ha);
        if (mv->destroy_buf) mv->destroy_buf(a->deps.res, bid, 0ull);
        bs_lock_unlock(&a->heap_lock);
        bs_nibbler_fault(a->deps.nibbler, "engine.rg", BS_NIB_LEVEL_ERROR, "rg_heap_fail",
                         __func__, 0u, 0u, BS_NIB_FMT_U32, "heap_step", 8u);
        return BS_ANVIL_ERR_NOMEM;
    }
    bs_lock_unlock(&a->heap_lock);
    *out_buf   = bid;
    *out_alloc = ha;
    return BS_ANVIL_OK;
}

int anvil_heap_pool_alloc_tex_leaf(bs_anvil_t *a, const struct bs_core_texture_desc *desc,
                                   bs_tex_id *out_tex, struct bs_core_heap_alloc *out_alloc) {
    if (!a || !desc || !out_tex || !out_alloc) return BS_ANVIL_ERR_INVALID;
    out_tex->raw = 0ull;
    const bs_core_memory_contract_v1_t *mv = a->deps.mem_vt;
    if (!mv->heap_tex_size_align || !mv->heap_alloc_range || !mv->create_tex_on_heap) {
        return BS_ANVIL_ERR_INVALID;
    }
    bs_lock_lock(&a->heap_lock);
    if (!a->heap_ready || !BS_HEAP_ID_IS_VALID(a->heap_id)) {
        bs_lock_unlock(&a->heap_lock);
        return BS_ANVIL_ERR_INVALID;
    }
    bs_core_size_align_t sa;
    bs_core_heap_alloc_t ha;
    (void)bs_mem_zero(a->host_mem, &sa, sizeof(sa));
    (void)bs_mem_zero(a->host_mem, &ha, sizeof(ha));
    if (mv->heap_tex_size_align(a->deps.res, desc, a->heap_storage_mode, &sa) != BS_CORE_OK ||
        mv->heap_alloc_range(a->deps.res, a->heap_id, sa.size, sa.align, &ha) != BS_CORE_OK) {
        bs_lock_unlock(&a->heap_lock);
        bs_nibbler_fault(a->deps.nibbler, "engine.rg", BS_NIB_LEVEL_ERROR, "rg_heap_fail",
                         __func__, desc->slot, desc->gen, BS_NIB_FMT_U32, "heap_step", 10u);
        return BS_ANVIL_ERR_FULL;
    }
    bs_tex_id tid = mv->create_tex_on_heap(a->deps.res, a->heap_id, ha.offset, desc);
    if (!BS_TEX_ID_IS_VALID(tid)) {
        if (mv->heap_free_range) (void)mv->heap_free_range(a->deps.res, a->heap_id, &ha);
        bs_lock_unlock(&a->heap_lock);
        bs_nibbler_fault(a->deps.nibbler, "engine.rg", BS_NIB_LEVEL_ERROR, "rg_heap_fail",
                         __func__, desc->slot, desc->gen, BS_NIB_FMT_U32, "heap_step", 11u);
        return BS_ANVIL_ERR_INVALID;
    }
    if (!anvil_heap_track_locked(a, 1u, desc->slot, tid.raw)) {
        if (mv->make_tex_aliasable) (void)mv->make_tex_aliasable(a->deps.res, tid);
        if (mv->heap_free_range) (void)mv->heap_free_range(a->deps.res, a->heap_id, &ha);
        if (mv->destroy_tex) mv->destroy_tex(a->deps.res, tid, 0ull);
        bs_lock_unlock(&a->heap_lock);
        bs_nibbler_fault(a->deps.nibbler, "engine.rg", BS_NIB_LEVEL_ERROR, "rg_heap_fail",
                         __func__, desc->slot, desc->gen, BS_NIB_FMT_U32, "heap_step", 12u);
        return BS_ANVIL_ERR_NOMEM;
    }
    bs_lock_unlock(&a->heap_lock);
    *out_tex   = tid;
    *out_alloc = ha;
    return BS_ANVIL_OK;
}

int bs_anvil_heap_pool_release_buf(bs_anvil_t *a, bs_buf_id buf_id,
                                   const struct bs_core_heap_alloc *alloc) {
    if (!a || !BS_BUF_ID_IS_VALID(buf_id) || !alloc) return BS_ANVIL_ERR_INVALID;
    const bs_core_memory_contract_v1_t *mv = a->deps.mem_vt;
    if (!mv->make_buf_aliasable || !mv->heap_free_range) return BS_ANVIL_ERR_INVALID;
    bs_lock_lock(&a->heap_lock);
    int ok = (a->heap_ready &&
              mv->make_buf_aliasable(a->deps.res, buf_id) == BS_CORE_OK &&
              mv->heap_free_range(a->deps.res, a->heap_id, alloc) == BS_CORE_OK);
    uint64_t retire = __atomic_load_n(&a->trans_last_retire, __ATOMIC_ACQUIRE);
    if (ok) (void)anvil_heap_untrack_locked(a, 0u, buf_id.raw, NULL);
    bs_lock_unlock(&a->heap_lock);
    if (ok && mv->destroy_buf) mv->destroy_buf(a->deps.res, buf_id, retire);
    return ok ? BS_ANVIL_OK : BS_ANVIL_ERR_INVALID;
}

int anvil_heap_pool_release_tex_leaf(bs_anvil_t *a, bs_tex_id tex_id,
                                     const struct bs_core_heap_alloc *alloc,
                                     uint32_t *out_slot) {
    if (out_slot) *out_slot = 0u;
    if (!a || !BS_TEX_ID_IS_VALID(tex_id) || !alloc) return BS_ANVIL_ERR_INVALID;
    const bs_core_memory_contract_v1_t *mv = a->deps.mem_vt;
    if (!mv->make_tex_aliasable || !mv->heap_free_range) return BS_ANVIL_ERR_INVALID;
    bs_lock_lock(&a->heap_lock);
    int ok = (a->heap_ready &&
              mv->make_tex_aliasable(a->deps.res, tex_id) == BS_CORE_OK &&
              mv->heap_free_range(a->deps.res, a->heap_id, alloc) == BS_CORE_OK);
    uint64_t retire = __atomic_load_n(&a->trans_last_retire, __ATOMIC_ACQUIRE);
    if (ok) (void)anvil_heap_untrack_locked(a, 1u, tex_id.raw, out_slot);
    bs_lock_unlock(&a->heap_lock);
    if (ok && mv->destroy_tex) mv->destroy_tex(a->deps.res, tex_id, retire);
    return ok ? BS_ANVIL_OK : BS_ANVIL_ERR_INVALID;
}

int bs_anvil_heap_pool_stats(const bs_anvil_t *a, struct bs_core_heap_stats *out_stats) {
    if (!a || !out_stats || !a->deps.mem_vt || !a->deps.mem_vt->heap_stats) {
        return BS_ANVIL_ERR_INVALID;
    }
    bs_anvil_t *mut = (bs_anvil_t *)(uintptr_t)a;
    bs_lock_lock(&mut->heap_lock);
    int rc = BS_ANVIL_ERR_INVALID;
    if (mut->heap_ready && BS_HEAP_ID_IS_VALID(mut->heap_id)) {
        rc = (mut->deps.mem_vt->heap_stats(mut->deps.res, mut->heap_id, out_stats) == BS_CORE_OK)
                 ? BS_ANVIL_OK : BS_ANVIL_ERR_INVALID;
    }
    bs_lock_unlock(&mut->heap_lock);
    return rc;
}

/* ---- Frame-Graph Placement MTLHeap Transient Aliasing (Kind 2) ---- */

static uint64_t anvil_align_up64(uint64_t v, uint64_t a) {
    if (a <= 1ull) return v;
    return (v + a - 1ull) & ~(a - 1ull);
}

static int anvil_ranges_overlap(uint64_t a0, uint64_t a1, uint64_t b0, uint64_t b1) {
    return (a0 < b1 && b0 < a1) ? 1 : 0;
}

static uint16_t anvil_trans_next_tag_locked(bs_anvil_t *a) {
    a->trans_next_tag = (a->trans_next_tag + 1u) & 0xFFFFu;
    if (a->trans_next_tag == 0u) a->trans_next_tag = 1u;
    return (uint16_t)a->trans_next_tag;
}

static uint32_t anvil_trans_make_handle(uint32_t idx, uint16_t tag) {
    return ((uint32_t)tag << 16) | (idx + 1u);
}

static void anvil_trans_desc_norm(const bs_core_texture_desc_t *in, bs_core_texture_desc_t *out) {
    *out              = *in;
    out->slot         = 0u;
    out->gen          = 0u;
    out->mip_levels   = in->mip_levels ? in->mip_levels : 1u;
    out->sample_count = in->sample_count ? in->sample_count : 1u;
    out->usage_flags  = in->usage_flags & ~(BS_ANVIL_TEX_USE_SHARED | BS_ANVIL_TEX_USE_MEMORYLESS);
}

static int anvil_trans_desc_eq(const anvil_trans_entry_t *e, const bs_core_texture_desc_t *d) {
    return (e->width == d->width && e->height == d->height &&
            e->pixel_format == d->pixel_format && e->mip_levels == d->mip_levels &&
            e->sample_count == d->sample_count && e->usage_flags == d->usage_flags) ? 1 : 0;
}

static void anvil_trans_recount_locked(bs_anvil_t *a) {
    uint32_t active = 0u, cached = 0u;
    uint64_t logical = 0ull;
    for (uint32_t i = 0u; i < ANVIL_TRANS_MAX_ENTRIES; i++) {
        const anvil_trans_entry_t *e = &a->trans_entries[i];
        if (!e->valid) continue;
        cached++;
        if (e->in_use) active++;
        if (!e->is_standalone && e->heap_gen == a->trans_heap_gen) logical += e->size;
    }
    __atomic_store_n(&a->trans_active_entries, active, __ATOMIC_RELAXED);
    __atomic_store_n(&a->trans_cached_entries, cached, __ATOMIC_RELAXED);
    uint64_t prev_peak = __atomic_load_n(&a->trans_peak_logical_bytes, __ATOMIC_RELAXED);
    if (logical > prev_peak) {
        __atomic_store_n(&a->trans_peak_logical_bytes, logical, __ATOMIC_RELAXED);
    }
}

void anvil_trans_teardown_locked(bs_anvil_t *a, uint64_t retire_serial) {
    if (!a || !a->deps.res || !a->deps.mem_vt) return;
    const bs_core_memory_contract_v1_t *mv = a->deps.mem_vt;
    for (uint32_t i = 0u; i < ANVIL_TRANS_MAX_ENTRIES; i++) {
        anvil_trans_entry_t *e = &a->trans_entries[i];
        if (e->valid && BS_TEX_ID_IS_VALID(e->tex_id) && mv->destroy_tex) {
            mv->destroy_tex(a->deps.res, e->tex_id, retire_serial);
        }
        (void)bs_mem_zero(a->host_mem, e, sizeof(*e));
    }
    if (BS_HEAP_ID_IS_VALID(a->trans_heap_id) && mv->destroy_heap) {
        mv->destroy_heap(a->deps.res, a->trans_heap_id, retire_serial);
    }
    a->trans_heap_id.raw = 0ull;
    __atomic_store_n(&a->trans_heap_bytes, 0ull, __ATOMIC_RELAXED);
    __atomic_store_n(&a->trans_active_entries, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&a->trans_cached_entries, 0u, __ATOMIC_RELAXED);
}

static void anvil_emit_alias_barrier(bs_anvil_t *a, struct bs_core_cmd_enc *enc) {
    if (!a || !enc || !a->deps.cmd_vt) return;
    constexpr uint32_t kAllStages  = BS_CORE_STAGE_VERTEX_BIT | BS_CORE_STAGE_FRAGMENT_BIT |
                                     BS_CORE_STAGE_DISPATCH_BIT | BS_CORE_STAGE_BLIT_BIT;
    constexpr uint32_t kCompStages = BS_CORE_STAGE_DISPATCH_BIT | BS_CORE_STAGE_BLIT_BIT;
    constexpr uint32_t kAliasVis   = BS_CORE_VIS_OPT_DEVICE | BS_CORE_VIS_OPT_RESOURCE_ALIAS;
    if (a->deps.cmd_vt->enc_intrapass_barrier) {
        a->deps.cmd_vt->enc_intrapass_barrier(enc, kCompStages, kCompStages, kAliasVis);
    }
    if (a->deps.cmd_vt->enc_producer_barrier) {
        a->deps.cmd_vt->enc_producer_barrier(enc, kAllStages, kAllStages, kAliasVis);
    }
    __atomic_fetch_add(&a->trans_alias_barriers, 1ull, __ATOMIC_RELAXED);
}

static int anvil_trans_overlaps_active_locked(const bs_anvil_t *a, uint64_t off, uint64_t sz) {
    uint64_t end = off + sz;
    for (uint32_t i = 0u; i < ANVIL_TRANS_MAX_ENTRIES; i++) {
        const anvil_trans_entry_t *e = &a->trans_entries[i];
        if (!e->valid || !e->in_use || e->is_standalone || e->heap_gen != a->trans_heap_gen) {
            continue;
        }
        if (anvil_ranges_overlap(off, end, e->offset, e->offset + e->size)) return 1;
    }
    return 0;
}

static void anvil_trans_overlap_scan_locked(const bs_anvil_t *a, uint32_t skip_idx,
                                            uint64_t off, uint64_t sz,
                                            int *out_any, int *out_need_bar) {
    int any = (a->trans_last_evict_seq > 0ull) ? 1 : 0;
    int bar = (a->trans_last_evict_seq > a->trans_barrier_seq) ? 1 : 0;
    uint64_t end = off + sz;
    for (uint32_t i = 0u; i < ANVIL_TRANS_MAX_ENTRIES; i++) {
        if (i == skip_idx) continue;
        const anvil_trans_entry_t *e = &a->trans_entries[i];
        if (!e->valid || e->is_standalone || e->heap_gen != a->trans_heap_gen) continue;
        if (anvil_ranges_overlap(off, end, e->offset, e->offset + e->size)) {
            any = 1;
            if (e->last_use_seq > a->trans_barrier_seq) bar = 1;
        }
    }
    *out_any      = any;
    *out_need_bar = bar;
}

static int anvil_trans_find_free_offset_locked(const bs_anvil_t *a, uint64_t size,
                                               uint64_t align, uint64_t *out_off) {
    if (!BS_HEAP_ID_IS_VALID(a->trans_heap_id) || size > a->trans_heap_bytes) return 0;
    uint64_t cand = 0ull;
    for (;;) {
        cand = anvil_align_up64(cand, align);
        if (cand > a->trans_heap_bytes || size > a->trans_heap_bytes - cand) return 0;
        uint64_t end = cand + size;
        uint64_t blocker_end = 0ull;
        int blocked = 0;
        for (uint32_t i = 0u; i < ANVIL_TRANS_MAX_ENTRIES; i++) {
            const anvil_trans_entry_t *e = &a->trans_entries[i];
            if (!e->valid || !e->in_use || e->is_standalone || e->heap_gen != a->trans_heap_gen) {
                continue;
            }
            if (anvil_ranges_overlap(cand, end, e->offset, e->offset + e->size)) {
                if (e->offset + e->size > blocker_end) blocker_end = e->offset + e->size;
                blocked = 1;
            }
        }
        if (!blocked) {
            *out_off = cand;
            return 1;
        }
        cand = blocker_end;
    }
}

static int anvil_trans_grow_heap_locked(bs_anvil_t *a, uint64_t min_bytes, uint64_t retire_serial) {
    const bs_core_memory_contract_v1_t *mv = a->deps.mem_vt;
    if (!mv->create_heap || min_bytes > ANVIL_TRANS_HEAP_MAX_SIZE) return 0;
    uint64_t cur  = a->trans_heap_bytes;
    uint64_t want = (cur == 0ull) ? ANVIL_TRANS_HEAP_INIT_SIZE : (cur * 2ull);
    uint64_t req  = anvil_align_up64(min_bytes, 1024ull * 1024ull);
    if (req > want) want = req;
    if (want > ANVIL_TRANS_HEAP_MAX_SIZE) want = ANVIL_TRANS_HEAP_MAX_SIZE;
    if (want < min_bytes || want <= cur) return 0;

    bs_core_heap_desc_t hd;
    (void)bs_mem_zero(a->host_mem, &hd, sizeof(hd));
    hd.byte_size    = want;
    hd.heap_type    = BS_CORE_HEAP_TYPE_PLACEMENT;
    hd.storage_mode = BS_CORE_HEAP_STORAGE_PRIVATE;
    bs_heap_id hid  = mv->create_heap(a->deps.res, &hd);
    if (!BS_HEAP_ID_IS_VALID(hid)) return 0;

    for (uint32_t i = 0u; i < ANVIL_TRANS_MAX_ENTRIES; i++) {
        anvil_trans_entry_t *e = &a->trans_entries[i];
        if (e->valid && !e->in_use && !e->is_standalone) {
            if (BS_TEX_ID_IS_VALID(e->tex_id) && mv->destroy_tex) {
                mv->destroy_tex(a->deps.res, e->tex_id, retire_serial);
            }
            (void)bs_mem_zero(a->host_mem, e, sizeof(*e));
        }
    }
    if (BS_HEAP_ID_IS_VALID(a->trans_heap_id)) {
        if (mv->destroy_heap) mv->destroy_heap(a->deps.res, a->trans_heap_id, retire_serial);
        __atomic_fetch_add(&a->trans_heap_grows, 1ull, __ATOMIC_RELAXED);
    }
    a->trans_heap_id        = hid;
    a->trans_heap_gen       = (a->trans_heap_gen + 1u == 0u) ? 1u : (a->trans_heap_gen + 1u);
    a->trans_last_evict_seq = 0ull;
    __atomic_store_n(&a->trans_heap_bytes, want, __ATOMIC_RELAXED);
    anvil_trans_recount_locked(a);
    return 1;
}

static uint32_t anvil_trans_pick_slot_locked(bs_anvil_t *a, uint64_t retire_serial) {
    uint32_t lru_idx = ANVIL_TRANS_MAX_ENTRIES;
    uint64_t lru_seq = UINT64_MAX;
    for (uint32_t i = 0u; i < ANVIL_TRANS_MAX_ENTRIES; i++) {
        const anvil_trans_entry_t *e = &a->trans_entries[i];
        if (!e->valid) return i;
        if (!e->in_use && e->last_use_seq < lru_seq) {
            lru_seq = e->last_use_seq;
            lru_idx = i;
        }
    }
    if (lru_idx < ANVIL_TRANS_MAX_ENTRIES) {
        anvil_trans_entry_t *ev = &a->trans_entries[lru_idx];
        if (!ev->is_standalone && ev->heap_gen == a->trans_heap_gen &&
            ev->last_use_seq > a->trans_last_evict_seq) {
            a->trans_last_evict_seq = ev->last_use_seq;
        }
        if (BS_TEX_ID_IS_VALID(ev->tex_id) && a->deps.mem_vt->destroy_tex) {
            a->deps.mem_vt->destroy_tex(a->deps.res, ev->tex_id, retire_serial);
        }
        (void)bs_mem_zero(a->host_mem, ev, sizeof(*ev));
    }
    return lru_idx;
}

static int anvil_trans_try_cache_hit_locked(bs_anvil_t *a, struct bs_core_cmd_enc *enc,
                                            const bs_core_texture_desc_t *clean,
                                            uint32_t scope_flags,
                                            bs_tex_id *out_tex, uint32_t *out_handle) {
    for (uint32_t i = 0u; i < ANVIL_TRANS_MAX_ENTRIES; i++) {
        anvil_trans_entry_t *e = &a->trans_entries[i];
        if (!e->valid || e->in_use || !anvil_trans_desc_eq(e, clean)) continue;
        if (!e->is_standalone) {
            if (e->heap_gen != a->trans_heap_gen) continue;
            if (anvil_trans_overlaps_active_locked(a, e->offset, e->size)) continue;
            int any_ov = 0, need_bar = 0;
            anvil_trans_overlap_scan_locked(a, i, e->offset, e->size, &any_ov, &need_bar);
            if (any_ov) __atomic_fetch_add(&a->trans_alias_hits, 1ull, __ATOMIC_RELAXED);
            if (need_bar && enc) {
                anvil_emit_alias_barrier(a, enc);
                a->trans_barrier_seq = a->trans_use_seq;
            }
        }
        e->in_use       = 1u;
        e->scope_flags  = (uint8_t)scope_flags;
        e->gen_tag      = anvil_trans_next_tag_locked(a);
        e->last_use_seq = ++a->trans_use_seq;
        __atomic_fetch_add(&a->trans_cache_hits, 1ull, __ATOMIC_RELAXED);
        anvil_trans_recount_locked(a);
        *out_tex    = e->tex_id;
        *out_handle = anvil_trans_make_handle(i, e->gen_tag);
        return 1;
    }
    return 0;
}

static void anvil_trans_fill_entry_locked(bs_anvil_t *a, uint32_t slot, bs_tex_id tid,
                                          uint64_t off, uint64_t size, uint64_t align,
                                          const bs_core_texture_desc_t *clean,
                                          uint32_t scope_flags, uint8_t is_standalone,
                                          bs_tex_id *out_tex, uint32_t *out_handle) {
    anvil_trans_entry_t *e = &a->trans_entries[slot];
    e->tex_id        = tid;
    e->offset        = off;
    e->size          = size;
    e->align         = align;
    e->width         = clean->width;
    e->height        = clean->height;
    e->pixel_format  = clean->pixel_format;
    e->mip_levels    = clean->mip_levels;
    e->sample_count  = clean->sample_count;
    e->usage_flags   = clean->usage_flags;
    e->heap_gen      = is_standalone ? 0u : a->trans_heap_gen;
    e->gen_tag       = anvil_trans_next_tag_locked(a);
    e->in_use        = 1u;
    e->scope_flags   = (uint8_t)scope_flags;
    e->is_standalone = is_standalone;
    e->valid         = 1u;
    e->last_use_seq  = ++a->trans_use_seq;
    anvil_trans_recount_locked(a);
    *out_tex    = tid;
    *out_handle = anvil_trans_make_handle(slot, e->gen_tag);
}

static int anvil_trans_alloc_standalone_locked(bs_anvil_t *a, const bs_core_texture_desc_t *clean,
                                               uint64_t size, uint64_t align,
                                               uint32_t scope_flags, uint64_t retire_serial,
                                               bs_tex_id *out_tex, uint32_t *out_handle) {
    if (!a->deps.mem_vt->create_tex) return BS_ANVIL_ERR_INVALID;
    uint32_t slot = anvil_trans_pick_slot_locked(a, retire_serial);
    if (slot >= ANVIL_TRANS_MAX_ENTRIES) return BS_ANVIL_ERR_FULL;
    bs_tex_id tid = a->deps.mem_vt->create_tex(a->deps.res, clean);
    if (!BS_TEX_ID_IS_VALID(tid)) return BS_ANVIL_ERR_NOMEM;
    __atomic_fetch_add(&a->trans_standalone_fallbacks, 1u, __ATOMIC_RELAXED);
    anvil_trans_fill_entry_locked(a, slot, tid, 0ull, size, align, clean, scope_flags, 1u,
                                  out_tex, out_handle);
    return BS_ANVIL_OK;
}

int bs_anvil_heap_plan_frame(const bs_anvil_t *a,
                             const struct bs_core_heap_interval *reqs, uint32_t count,
                             uint64_t *out_offsets, uint8_t *out_aliases,
                             uint64_t *out_total_bytes, uint32_t *out_aliased_count) {
    if (!a || !a->deps.mem_vt || !reqs || count == 0u || !out_offsets) {
        return BS_ANVIL_ERR_INVALID;
    }
    const bs_core_memory_contract_v1_t *mv = a->deps.mem_vt;
    uint32_t need_sz = (uint32_t)(offsetof(bs_core_memory_contract_v1_t, heap_plan_intervals) +
                                  sizeof(mv->heap_plan_intervals));
    if (mv->size < need_sz || !mv->heap_plan_intervals) return BS_ANVIL_ERR_INVALID;
    int rc = mv->heap_plan_intervals(reqs, count, out_offsets, out_aliases,
                                     out_total_bytes, out_aliased_count);
    return (rc == BS_CORE_OK) ? BS_ANVIL_OK : BS_ANVIL_ERR_INVALID;
}

int bs_anvil_transient_acquire_tex(bs_anvil_t *a, struct bs_core_cmd_enc *enc,
                                   const struct bs_core_texture_desc *desc,
                                   uint32_t scope_flags, uint64_t retire_serial,
                                   bs_tex_id *out_tex, uint32_t *out_handle) {
    if (!a || !desc || !out_tex || !out_handle || desc->width == 0u || desc->height == 0u) {
        return BS_ANVIL_ERR_INVALID;
    }
    out_tex->raw = 0ull;
    *out_handle  = 0u;
    const bs_core_memory_contract_v1_t *mv = a->deps.mem_vt;
    if (!mv || !mv->heap_tex_size_align || !mv->create_tex_on_heap) return BS_ANVIL_ERR_INVALID;

    bs_core_texture_desc_t clean;
    anvil_trans_desc_norm(desc, &clean);
    bs_core_size_align_t sa;
    (void)bs_mem_zero(a->host_mem, &sa, sizeof(sa));
    if (mv->heap_tex_size_align(a->deps.res, &clean, BS_CORE_HEAP_STORAGE_PRIVATE, &sa) != BS_CORE_OK ||
        sa.size == 0ull) {
        return BS_ANVIL_ERR_INVALID;
    }
    uint64_t align = sa.align ? sa.align : 256ull;

    bs_lock_lock(&a->heap_lock);
    if (retire_serial > __atomic_load_n(&a->trans_last_retire, __ATOMIC_RELAXED)) {
        __atomic_store_n(&a->trans_last_retire, retire_serial, __ATOMIC_RELEASE);
    }
    if (anvil_trans_try_cache_hit_locked(a, enc, &clean, scope_flags, out_tex, out_handle)) {
        bs_lock_unlock(&a->heap_lock);
        return BS_ANVIL_OK;
    }
    uint64_t cand_off = 0ull;
    int placed = 0;
    if (sa.size <= ANVIL_TRANS_HEAP_MAX_SIZE) {
        if (!BS_HEAP_ID_IS_VALID(a->trans_heap_id)) {
            (void)anvil_trans_grow_heap_locked(a, sa.size, retire_serial);
        }
        placed = anvil_trans_find_free_offset_locked(a, sa.size, align, &cand_off);
        if (!placed) {
            uint64_t act_end = 0ull;
            for (uint32_t i = 0u; i < ANVIL_TRANS_MAX_ENTRIES; i++) {
                const anvil_trans_entry_t *e = &a->trans_entries[i];
                if (e->valid && e->in_use && !e->is_standalone && e->heap_gen == a->trans_heap_gen) {
                    if (e->offset + e->size > act_end) act_end = e->offset + e->size;
                }
            }
            uint64_t need = (act_end <= ANVIL_TRANS_HEAP_MAX_SIZE - sa.size)
                                ? (act_end + sa.size) : sa.size;
            if (anvil_trans_grow_heap_locked(a, need, retire_serial)) {
                placed = anvil_trans_find_free_offset_locked(a, sa.size, align, &cand_off);
            }
        }
    }
    if (!placed) {
        int rc = anvil_trans_alloc_standalone_locked(a, &clean, sa.size, align, scope_flags,
                                                     retire_serial, out_tex, out_handle);
        bs_lock_unlock(&a->heap_lock);
        return rc;
    }
    uint32_t slot = anvil_trans_pick_slot_locked(a, retire_serial);
    if (slot >= ANVIL_TRANS_MAX_ENTRIES) {
        bs_lock_unlock(&a->heap_lock);
        return BS_ANVIL_ERR_FULL;
    }
    bs_tex_id tid = mv->create_tex_on_heap(a->deps.res, a->trans_heap_id, cand_off, &clean);
    if (!BS_TEX_ID_IS_VALID(tid)) {
        int rc = anvil_trans_alloc_standalone_locked(a, &clean, sa.size, align, scope_flags,
                                                     retire_serial, out_tex, out_handle);
        bs_lock_unlock(&a->heap_lock);
        return rc;
    }
    int any_ov = 0, need_bar = 0;
    anvil_trans_overlap_scan_locked(a, slot, cand_off, sa.size, &any_ov, &need_bar);
    if (any_ov) __atomic_fetch_add(&a->trans_alias_hits, 1ull, __ATOMIC_RELAXED);
    if (need_bar && enc) {
        anvil_emit_alias_barrier(a, enc);
        a->trans_barrier_seq = a->trans_use_seq;
    }
    anvil_trans_fill_entry_locked(a, slot, tid, cand_off, sa.size, align, &clean, scope_flags, 0u,
                                  out_tex, out_handle);
    bs_lock_unlock(&a->heap_lock);
    return BS_ANVIL_OK;
}

void bs_anvil_transient_release_tex(bs_anvil_t *a, uint32_t handle, uint64_t retire_serial) {
    if (!a || handle == 0u) return;
    uint32_t idx = (handle & 0xFFFFu) - 1u;
    uint16_t tag = (uint16_t)(handle >> 16);
    if (idx >= ANVIL_TRANS_MAX_ENTRIES) return;

    bs_lock_lock(&a->heap_lock);
    if (retire_serial > __atomic_load_n(&a->trans_last_retire, __ATOMIC_RELAXED)) {
        __atomic_store_n(&a->trans_last_retire, retire_serial, __ATOMIC_RELEASE);
    }
    anvil_trans_entry_t *e = &a->trans_entries[idx];
    if (e->valid && e->in_use && e->gen_tag == tag) {
        e->in_use       = 0u;
        e->last_use_seq = ++a->trans_use_seq;
        if (!e->is_standalone && e->heap_gen != a->trans_heap_gen) {
            if (BS_TEX_ID_IS_VALID(e->tex_id) && a->deps.mem_vt && a->deps.mem_vt->destroy_tex) {
                a->deps.mem_vt->destroy_tex(a->deps.res, e->tex_id, retire_serial);
            }
            (void)bs_mem_zero(a->host_mem, e, sizeof(*e));
        }
        anvil_trans_recount_locked(a);
    }
    bs_lock_unlock(&a->heap_lock);
}

void anvil_heap_on_end_frame(bs_anvil_t *a) {
    if (!a || __atomic_load_n(&a->trans_active_entries, __ATOMIC_RELAXED) == 0u) return;
    bs_lock_lock(&a->heap_lock);
    int changed = 0;
    for (uint32_t i = 0u; i < ANVIL_TRANS_MAX_ENTRIES; i++) {
        anvil_trans_entry_t *e = &a->trans_entries[i];
        if (!e->valid || !e->in_use || (e->scope_flags & BS_ANVIL_TRANS_SCOPE_FRAME) == 0u) {
            continue;
        }
        e->in_use       = 0u;
        e->last_use_seq = ++a->trans_use_seq;
        if (!e->is_standalone && e->heap_gen != a->trans_heap_gen) {
            if (BS_TEX_ID_IS_VALID(e->tex_id) && a->deps.mem_vt && a->deps.mem_vt->destroy_tex) {
                uint64_t retire = __atomic_load_n(&a->trans_last_retire, __ATOMIC_ACQUIRE);
                a->deps.mem_vt->destroy_tex(a->deps.res, e->tex_id, retire);
            }
            (void)bs_mem_zero(a->host_mem, e, sizeof(*e));
        }
        changed = 1;
    }
    if (changed) anvil_trans_recount_locked(a);
    bs_lock_unlock(&a->heap_lock);
}

void bs_anvil_transient_get_stats(const bs_anvil_t *a, bs_anvil_heap_alias_stats_t *out) {
    if (!out) return;
    (void)bs_mem_zero(a ? a->host_mem : NULL, out, sizeof(*out));
    out->size = (uint32_t)sizeof(*out);
    if (!a) return;
    out->active_entries       = __atomic_load_n(&a->trans_active_entries, __ATOMIC_RELAXED);
    out->cached_entries       = __atomic_load_n(&a->trans_cached_entries, __ATOMIC_RELAXED);
    out->standalone_fallbacks = __atomic_load_n(&a->trans_standalone_fallbacks, __ATOMIC_RELAXED);
    out->heap_bytes           = __atomic_load_n(&a->trans_heap_bytes, __ATOMIC_RELAXED);
    out->peak_logical_bytes   = __atomic_load_n(&a->trans_peak_logical_bytes, __ATOMIC_RELAXED);
    out->alias_hits           = __atomic_load_n(&a->trans_alias_hits, __ATOMIC_RELAXED);
    out->cache_hits           = __atomic_load_n(&a->trans_cache_hits, __ATOMIC_RELAXED);
    out->alias_barriers       = __atomic_load_n(&a->trans_alias_barriers, __ATOMIC_RELAXED);
    out->heap_grows           = __atomic_load_n(&a->trans_heap_grows, __ATOMIC_RELAXED);
}
