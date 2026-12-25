/*
 * Blacksmith/tongs/src/bs_tongs.c
 * Spine Box: Tongs — Tier-2 Descriptor Heap & Argument-Table Packing Engine (Rev 25 Kind 8).
 *
 * Pure C23 — calls strictly down into core_memory_contract, core_command_contract,
 * Bellows (bs_mem_ops, bs_lock), Nibbler write-only taps ("engine.desc"), and abi/.
 * ZERO bs_core.h, ZERO bs_mem.h, ZERO bs_core_resource_contract.h, ZERO OS calls, ZERO mutable globals.
 */
#include "bs_tongs.h"
#include "bs_bellows_hash.h"
#include "bs_bellows_lock.h"
#include "bs_nibbler.h"
#include "bs_core_command_contract.h"
#include "bs_core_memory_contract.h"

#include <stddef.h>
#include <stdint.h>

_Static_assert(sizeof(bs_tongs_entry_t) == sizeof(bs_core_cmd_argbuf_entry_t) &&
               offsetof(bs_tongs_entry_t, kind) == offsetof(bs_core_cmd_argbuf_entry_t, kind) &&
               offsetof(bs_tongs_entry_t, byte_offset) == offsetof(bs_core_cmd_argbuf_entry_t, byte_offset) &&
               offsetof(bs_tongs_entry_t, handle_raw) == offsetof(bs_core_cmd_argbuf_entry_t, handle_raw) &&
               offsetof(bs_tongs_entry_t, extra_u64) == offsetof(bs_core_cmd_argbuf_entry_t, extra_u64) &&
               offsetof(bs_tongs_entry_t, diag_slot) == offsetof(bs_core_cmd_argbuf_entry_t, diag_slot) &&
               offsetof(bs_tongs_entry_t, diag_gen) == offsetof(bs_core_cmd_argbuf_entry_t, diag_gen),
               "bs_tongs_entry_t must match bs_core_cmd_argbuf_entry_t layout");

_Static_assert(BS_TONGS_KIND_BUFFER == BS_CORE_ARGBUF_BUFFER &&
               BS_TONGS_KIND_TEXTURE == BS_CORE_ARGBUF_TEXTURE &&
               BS_TONGS_KIND_SAMPLER == BS_CORE_ARGBUF_SAMPLER &&
               BS_TONGS_KIND_RAW_U64 == BS_CORE_ARGBUF_RAW_U64 &&
               BS_TONGS_KIND_VIS_FUNC_TABLE == BS_CORE_ARGBUF_VIS_FUNC_TABLE &&
               BS_TONGS_KIND_ACCEL_STRUCT == BS_CORE_ARGBUF_ACCEL_STRUCT &&
               BS_TONGS_KIND_ISECT_FUNC_TABLE == BS_CORE_ARGBUF_ISECT_FUNC_TABLE &&
               BS_TONGS_KIND_TENSOR == BS_CORE_ARGBUF_TENSOR &&
               BS_TONGS_KIND_BINDLESS_TEX == BS_CORE_ARGBUF_BINDLESS_TEX,
               "bs_tongs_kind_t must match BS_CORE_ARGBUF_*");

#define TONGS_PASS_CACHE_CAP   128u
#define TONGS_PASS_CACHE_SLOTS 256u
#define TONGS_PASS_CACHE_MASK  (TONGS_PASS_CACHE_SLOTS - 1u)

typedef struct tongs_free_blk {
    uint32_t offset;
    uint32_t size;
} tongs_free_blk_t;

typedef struct tongs_retire_blk {
    uint32_t offset;
    uint32_t size;
    uint64_t retire_frame;
} tongs_retire_blk_t;

typedef struct tongs_pass_ent {
    uint64_t handle;
    uint64_t dyn_hash;
    uint32_t version;
    uint32_t set_idx;
    uint32_t dyn_count;
    uint32_t ring_epoch;
    uint32_t tex_epoch;
    uint32_t dst_off;
    uint32_t cache_gen;
    uint32_t _pad;
} tongs_pass_ent_t;

struct bs_tongs {
    bs_tongs_deps_t deps;
    uint32_t        static_reserve_bytes;
    uint32_t        static_total_bytes;
    uint32_t        ring_bytes_per_frame;
    uint32_t        ring_frame_count;

    bs_buf_id       heap_buf;
    uint64_t        heap_gpu_addr;

    bs_lock_t          static_lock;
    uint32_t           static_off;
    uint64_t           static_allocs;
    tongs_free_blk_t  *free_list;
    uint32_t           free_cnt;
    uint32_t           free_cap;
    uint32_t           static_free_bytes;
    tongs_retire_blk_t *retire_list;
    uint32_t            retire_cnt;
    uint32_t            retire_cap;
    uint32_t            static_pending_retire_bytes;
    uint64_t            static_reclaimed_bytes;

    /* Intrusive live-stream list + retired totals (zero hot-path cross-core atomics [A4]). */
    bs_lock_t          stream_lock;
    bs_tongs_stream_t *streams_head;
    uint64_t           retired_ring_allocs;
    uint64_t           retired_ring_wraps;
    uint64_t           retired_cache_hits;
    uint64_t           retired_cache_misses;
};

struct bs_tongs_stream {
    bs_tongs_t        *tongs;
    bs_mem_t          *host_mem;
    bs_tongs_stream_t *list_prev;
    bs_tongs_stream_t *list_next;
    uint32_t           active_ring;
    uint32_t           slice_base_off;
    uint32_t           slice_cap_bytes;
    uint32_t           slice_used_bytes;
    uint32_t           epoch_seq;
    uint32_t           ring_epoch[BS_TONGS_MAX_FRAMES];

    uint8_t            pass_cache_active;
    uint32_t           pass_cache_cnt;
    uint32_t           cache_gen;
    tongs_pass_ent_t   pass_cache[TONGS_PASS_CACHE_SLOTS];
    uint64_t           tot_ring_allocs;
    uint64_t           tot_ring_wraps;
    uint64_t           tot_cache_hits;
    uint64_t           tot_cache_misses;
    uint64_t           s_ring_allocs;
    uint64_t           s_ring_bytes;
    uint64_t           s_cache_hits;
    uint64_t           s_cache_misses;

    bs_buf_id          writer_dst_buf;
    uint32_t           writer_base_off;
    uint32_t           writer_count;
    bs_tongs_entry_t   writer_batch[BS_TONGS_MAX_BATCH];
};

static void tongs_atomic_inc_u64(uint64_t *p) {
    __atomic_store_n(p, *p + 1ull, __ATOMIC_RELAXED);
}

static uint32_t tongs_next_epoch(uint32_t *seq) {
    uint32_t v = *seq + 1u;
    if (v == 0u) v = 1u;
    *seq = v;
    return v;
}

/* ============================================================================
 * Tier-2 Argument Buffer Layout Planner
 * ============================================================================ */

static int tongs_plan_one_decl(const bs_tongs_binding_decl_t *dl, uint32_t *cur_id,
                               uint32_t *dyn_cnt, uint32_t *scalar_dyn_cnt,
                               bs_tongs_slot_out_t *out) {
    if (dl->kind > BS_TONGS_DECL_DYNAMIC_BUFFER) return 0;
    uint32_t cnt = dl->count ? dl->count : 1u;
    uint32_t id  = *cur_id;
    if (dl->kind == BS_TONGS_DECL_INLINE_BLOCK) {
        if (cnt > BS_TONGS_MAX_INLINE_BYTES) return 0;
        if (id & 1u) {
            if (id >= BS_TONGS_MAX_ARGBUF_SLOTS) return 0;
            id++;
        }
        uint32_t span = ((cnt + 15u) & ~15u) / 8u;
        if (span < 2u) span = 2u;
        if (span > BS_TONGS_MAX_ARGBUF_SLOTS || id > BS_TONGS_MAX_ARGBUF_SLOTS - span) return 0;
        out->arg_id   = (uint16_t)id;
        out->arg_span = (uint16_t)span;
        *cur_id       = id + span;
        return 1;
    }
    if (dl->kind == BS_TONGS_DECL_BINDLESS_TABLE) {
        uint32_t has_smp = (dl->flags & BS_TONGS_DECL_FLAG_BINDLESS_SAMPLER) ? 1u : 0u;
        uint32_t span    = has_smp ? 2u : 1u;
        if (id > BS_TONGS_MAX_ARGBUF_SLOTS - span) return 0;
        out->arg_id     = (uint16_t)id;
        out->arg_smp_id = has_smp ? (uint16_t)(id + 1u) : 0u;
        out->arg_span   = (uint16_t)span;
        *cur_id         = id + span;
        return 1;
    }
    if (dl->kind == BS_TONGS_DECL_COMBINED_SAMPLER) {
        if (cnt > BS_TONGS_MAX_ARGBUF_SLOTS / 2u ||
            id > BS_TONGS_MAX_ARGBUF_SLOTS - cnt * 2u) {
            return 0;
        }
        out->arg_id     = (uint16_t)id;
        out->arg_smp_id = (uint16_t)(id + cnt);
        out->arg_span   = (uint16_t)(cnt * 2u);
        *cur_id         = id + cnt * 2u;
        return 1;
    }
    if (cnt > BS_TONGS_MAX_ARGBUF_SLOTS || id > BS_TONGS_MAX_ARGBUF_SLOTS - cnt) return 0;
    out->arg_id   = (uint16_t)id;
    out->arg_span = (uint16_t)cnt;
    *cur_id       = id + cnt;
    if (dl->kind == BS_TONGS_DECL_DYNAMIC_BUFFER) {
        *dyn_cnt += cnt;
        if (cnt == 1u) (*scalar_dyn_cnt)++;
    }
    return 1;
}

int bs_tongs_plan_layout(const bs_tongs_binding_decl_t *decls, uint32_t decl_count,
                         bs_tongs_slot_out_t *out_slots, bs_tongs_layout_plan_t *out_plan) {
    if (!out_plan) return BS_TONGS_ERR_INVALID;
    (void)bs_mem_zero(NULL, out_plan, sizeof(*out_plan));
    if (decl_count == 0u) return BS_TONGS_OK;
    if (!decls || !out_slots) return BS_TONGS_ERR_INVALID;
    if (decl_count > BS_TONGS_MAX_BINDINGS) return BS_TONGS_OK;

    uint32_t cur_id         = 0u;
    uint32_t dyn_cnt        = 0u;
    uint32_t scalar_dyn_cnt = 0u;
    int      has_size_tbl   = 0;
    int      ok             = 1;

    for (uint32_t i = 0u; i < decl_count; i++) {
        (void)bs_mem_zero(NULL, &out_slots[i], sizeof(out_slots[i]));
        if (decls[i].flags & BS_TONGS_DECL_FLAG_NEEDS_SIZE_TABLE) has_size_tbl = 1;
        if (!tongs_plan_one_decl(&decls[i], &cur_id, &dyn_cnt, &scalar_dyn_cnt, &out_slots[i])) {
            ok = 0;
            break;
        }
    }

    out_plan->total_slots      = cur_id;
    out_plan->dyn_count        = dyn_cnt;
    out_plan->scalar_dyn_count = scalar_dyn_cnt;
    if (ok && cur_id > 0u && scalar_dyn_cnt <= BS_TONGS_MAX_SCALAR_DYN) {
        if (has_size_tbl) {
            if (cur_id > BS_TONGS_MAX_SIZE_TBL_SLOTS || cur_id >= BS_TONGS_MAX_ARGBUF_SLOTS) {
                return BS_TONGS_OK;
            }
            uint32_t sz_off    = (((cur_id + 1u) * 8u) + 15u) & ~15u;
            uint32_t sz_qwords = (cur_id + 1u) / 2u;
            out_plan->size_table_id  = cur_id;
            out_plan->size_table_off = sz_off;
            out_plan->total_bytes    = (sz_off + sz_qwords * 8u + 15u) & ~15u;
        } else {
            out_plan->total_bytes = ((cur_id * 8u) + 15u) & ~15u;
        }
        out_plan->fits_argbuf = 1u;
    }
    return BS_TONGS_OK;
}

/* ============================================================================
 * Lifecycle, GPU Buffer Ownership & Argument Buffer Packing
 * ============================================================================ */

bs_tongs_t *bs_tongs_create(const bs_tongs_deps_t *deps, const bs_tongs_cfg_t *cfg) {
    if (!deps || !cfg || cfg->ring_frame_count == 0u || cfg->ring_frame_count > BS_TONGS_MAX_FRAMES ||
        cfg->static_reserve_bytes > cfg->static_total_bytes || cfg->ring_bytes_per_frame == 0u) {
        return NULL;
    }
    if (deps->mem_vt && (deps->mem_vt->abi_version != BS_CORE_MEMORY_CONTRACT_ABI_V1 ||
                         deps->mem_vt->size < (uint32_t)sizeof(bs_core_memory_contract_v1_t))) {
        return NULL;
    }
    if (deps->cmd_vt && (deps->cmd_vt->abi_version != BS_CORE_CMD_CONTRACT_ABI_V1 ||
                         deps->cmd_vt->size < (uint32_t)sizeof(bs_core_cmd_contract_v1_t))) {
        return NULL;
    }
    uint64_t total_bytes = (uint64_t)cfg->static_total_bytes +
                           (uint64_t)cfg->ring_bytes_per_frame * (uint64_t)cfg->ring_frame_count;
    if (total_bytes == 0ull || total_bytes > 0xFFFFFFFFull) return NULL;
    bs_tongs_t *t = (bs_tongs_t *)bs_mem_host_calloc(deps->host_mem, 1u, sizeof(*t));
    if (!t) return NULL;
    t->deps                 = *deps;
    t->static_reserve_bytes = cfg->static_reserve_bytes;
    t->static_total_bytes   = cfg->static_total_bytes;
    t->static_off           = cfg->static_reserve_bytes;
    t->ring_bytes_per_frame = cfg->ring_bytes_per_frame;
    t->ring_frame_count     = cfg->ring_frame_count;
    t->static_lock          = (bs_lock_t)BS_LOCK_INIT;
    t->stream_lock          = (bs_lock_t)BS_LOCK_INIT;
    return t;
}

void bs_tongs_destroy(bs_tongs_t *tongs, uint64_t retire_serial) {
    if (!tongs) return;
    bs_lock_lock(&tongs->stream_lock);
    for (bs_tongs_stream_t *s = tongs->streams_head; s != NULL; ) {
        bs_tongs_stream_t *nx = s->list_next;
        __atomic_store_n(&s->tongs, NULL, __ATOMIC_RELEASE);
        s->list_prev = NULL;
        s->list_next = NULL;
        s = nx;
    }
    tongs->streams_head = NULL;
    bs_lock_unlock(&tongs->stream_lock);
    bs_lock_lock(&tongs->static_lock);
    bs_buf_id hbuf = tongs->heap_buf;
    __atomic_store_n(&tongs->heap_buf.raw, 0ull, __ATOMIC_RELEASE);
    __atomic_store_n(&tongs->heap_gpu_addr, 0ull, __ATOMIC_RELEASE);
    bs_lock_unlock(&tongs->static_lock);
    if (BS_BUF_ID_IS_VALID(hbuf) && tongs->deps.res &&
        tongs->deps.mem_vt && tongs->deps.mem_vt->destroy_buf) {
        tongs->deps.mem_vt->destroy_buf(tongs->deps.res, hbuf, retire_serial);
    }
    bs_mem_t *hm = tongs->deps.host_mem;
    bs_mem_host_free(hm, tongs->free_list);
    bs_mem_host_free(hm, tongs->retire_list);
    bs_mem_host_free(hm, tongs);
}

int bs_tongs_write_batch(bs_tongs_t *tongs, bs_buf_id dst_buf,
                         const bs_tongs_entry_t *entries, uint32_t count) {
    if (!tongs || !tongs->deps.cmd || !tongs->deps.cmd_vt || !tongs->deps.cmd_vt->write_argbuf ||
        !BS_BUF_ID_IS_VALID(dst_buf) || !entries || count == 0u) {
        return BS_TONGS_ERR_INVALID;
    }
    bs_core_cmd_argbuf_entry_t cbatch[BS_TONGS_MAX_BATCH];
    uint32_t pos = 0u;
    while (pos < count) {
        uint32_t n = count - pos;
        if (n > BS_TONGS_MAX_BATCH) n = BS_TONGS_MAX_BATCH;
        (void)bs_mem_copy(tongs->deps.host_mem, cbatch, sizeof(cbatch),
                          entries + pos, (uint64_t)n * sizeof(cbatch[0]));
        int rc = tongs->deps.cmd_vt->write_argbuf(tongs->deps.cmd, dst_buf, 0u, 0u, cbatch, n);
        if (rc != BS_CORE_OK) return BS_TONGS_ERR_INVALID;
        pos += n;
    }
    return BS_TONGS_OK;
}

int bs_tongs_guard_fill_slice(bs_tongs_t *tongs, bs_buf_id dst_buf,
                              uint32_t dst_byte_off, uint32_t byte_len) {
    if (!tongs || !BS_BUF_ID_IS_VALID(dst_buf)) return BS_TONGS_ERR_INVALID;
    uint32_t entry_count = byte_len / 8u;
    if (entry_count == 0u) return BS_TONGS_OK;
    if ((uint64_t)dst_byte_off + (uint64_t)entry_count * 8ull > 0xFFFFFFFFull) {
        return BS_TONGS_ERR_INVALID;
    }

    /* Fast path: retained UMA copy inside core_resource via core_memory_contract.update_buf. */
    if (tongs->deps.res && tongs->deps.mem_vt &&
        tongs->deps.mem_vt->update_buf && tongs->deps.mem_vt->guard_buf_addr) {
        uint64_t guard_addr = tongs->deps.mem_vt->guard_buf_addr(tongs->deps.res);
        uint64_t pat[256];
        uint32_t pat_n = (entry_count < 256u) ? entry_count : 256u;
        for (uint32_t i = 0u; i < pat_n; i++) pat[i] = guard_addr;
        uint32_t pos = 0u;
        while (pos < entry_count) {
            uint32_t n = entry_count - pos;
            if (n > 256u) n = 256u;
            int urc = tongs->deps.mem_vt->update_buf(
                tongs->deps.res, dst_buf, dst_byte_off + pos * 8u, pat, n * 8u);
            if (urc != BS_CORE_OK) return BS_TONGS_ERR_INVALID;
            pos += n;
        }
        return BS_TONGS_OK;
    }

    bs_tongs_entry_t batch[BS_TONGS_MAX_BATCH];
    uint32_t pos = 0u;
    while (pos < entry_count) {
        uint32_t n = entry_count - pos;
        if (n > BS_TONGS_MAX_BATCH) n = BS_TONGS_MAX_BATCH;
        for (uint32_t i = 0u; i < n; i++) {
            batch[i].kind        = BS_TONGS_KIND_BUFFER;
            batch[i].byte_offset = dst_byte_off + (pos + i) * 8u;
            batch[i].handle_raw  = 0ull; /* Core guard_buf */
            batch[i].extra_u64   = 0ull;
            batch[i].diag_slot   = 0u;
            batch[i].diag_gen    = 0u;
        }
        int rc = bs_tongs_write_batch(tongs, dst_buf, batch, n);
        if (rc != BS_TONGS_OK) return rc;
        pos += n;
    }
    return BS_TONGS_OK;
}

int bs_tongs_init_gpu(bs_tongs_t *tongs) {
    if (!tongs || !tongs->deps.res || !tongs->deps.mem_vt || !tongs->deps.mem_vt->create_buf) {
        bs_nibbler_fault(tongs ? tongs->deps.nibbler : NULL, "engine.desc", BS_NIB_LEVEL_ERROR,
                         "desc_heap_init_fail", __func__, 0u, 0u,
                         BS_NIB_FMT_I32, "rc", (uint32_t)BS_TONGS_ERR_INVALID);
        return BS_TONGS_ERR_INVALID;
    }
    if (__atomic_load_n(&tongs->heap_buf.raw, __ATOMIC_ACQUIRE) != 0ull) return BS_TONGS_OK;
    bs_lock_lock(&tongs->static_lock);
    if (BS_BUF_ID_IS_VALID(tongs->heap_buf)) {
        bs_lock_unlock(&tongs->static_lock);
        return BS_TONGS_OK;
    }
    uint64_t total_bytes = (uint64_t)tongs->static_total_bytes +
                           (uint64_t)tongs->ring_bytes_per_frame * (uint64_t)tongs->ring_frame_count;
    if (total_bytes == 0ull || total_bytes > 0xFFFFFFFFull) {
        bs_lock_unlock(&tongs->static_lock);
        bs_nibbler_fault(tongs->deps.nibbler, "engine.desc", BS_NIB_LEVEL_ERROR,
                         "desc_heap_init_fail", __func__, 0u, 0u,
                         BS_NIB_FMT_I32, "rc", (uint32_t)BS_TONGS_ERR_INVALID);
        return BS_TONGS_ERR_INVALID;
    }
    bs_buf_id bid = tongs->deps.mem_vt->create_buf(tongs->deps.res, total_bytes, NULL, 0u);
    if (!BS_BUF_ID_IS_VALID(bid)) {
        bs_lock_unlock(&tongs->static_lock);
        bs_nibbler_fault(tongs->deps.nibbler, "engine.desc", BS_NIB_LEVEL_ERROR,
                         "desc_heap_init_fail", __func__, 0u, 0u,
                         BS_NIB_FMT_I32, "rc", (uint32_t)BS_TONGS_ERR_NOMEM);
        return BS_TONGS_ERR_NOMEM;
    }
    if (tongs->static_reserve_bytes > 0u) {
        int rc = bs_tongs_guard_fill_slice(tongs, bid, 0u, tongs->static_reserve_bytes);
        if (rc != BS_TONGS_OK) {
            if (tongs->deps.mem_vt->destroy_buf) {
                tongs->deps.mem_vt->destroy_buf(tongs->deps.res, bid, 0ull);
            }
            bs_lock_unlock(&tongs->static_lock);
            bs_nibbler_fault(tongs->deps.nibbler, "engine.desc", BS_NIB_LEVEL_ERROR,
                             "desc_heap_init_fail", __func__, 0u, 0u,
                             BS_NIB_FMT_I32, "rc", (uint32_t)rc);
            return rc;
        }
    }
    uint64_t gpu_addr = 0ull;
    if (tongs->deps.mem_vt->get_buf_meta) {
        bs_core_res_meta_t meta;
        if (!tongs->deps.mem_vt->get_buf_meta(tongs->deps.res, bid, &meta) || meta.gpu_id == 0ull) {
            if (tongs->deps.mem_vt->destroy_buf) {
                tongs->deps.mem_vt->destroy_buf(tongs->deps.res, bid, 0ull);
            }
            bs_lock_unlock(&tongs->static_lock);
            bs_nibbler_fault(tongs->deps.nibbler, "engine.desc", BS_NIB_LEVEL_ERROR,
                             "desc_heap_init_fail", __func__, 0u, 0u,
                             BS_NIB_FMT_I32, "rc", (uint32_t)BS_TONGS_ERR_INVALID);
            return BS_TONGS_ERR_INVALID;
        }
        gpu_addr = meta.gpu_id;
    }
    __atomic_store_n(&tongs->heap_gpu_addr, gpu_addr, __ATOMIC_RELEASE);
    __atomic_store_n(&tongs->heap_buf.raw, bid.raw, __ATOMIC_RELEASE);
    bs_lock_unlock(&tongs->static_lock);
    return BS_TONGS_OK;
}

bs_buf_id bs_tongs_heap_buf(const bs_tongs_t *tongs) {
    bs_buf_id out = { tongs ? __atomic_load_n(&tongs->heap_buf.raw, __ATOMIC_ACQUIRE) : 0ull };
    return out;
}

uint64_t bs_tongs_heap_gpu_addr(const bs_tongs_t *tongs) {
    return tongs ? __atomic_load_n(&tongs->heap_gpu_addr, __ATOMIC_ACQUIRE) : 0ull;
}

int bs_tongs_table_create(bs_tongs_t *tongs, uint32_t entry_count, uint32_t flags,
                          bs_buf_id *out_buf) {
    if (!tongs || !out_buf || !tongs->deps.res || !tongs->deps.mem_vt ||
        !tongs->deps.mem_vt->create_buf || entry_count == 0u ||
        entry_count > (0xFFFFFFFFu / 8u)) {
        return BS_TONGS_ERR_INVALID;
    }
    out_buf->raw = 0ull;
    uint32_t byte_size = entry_count * 8u;
    bs_buf_id bid = tongs->deps.mem_vt->create_buf(tongs->deps.res, (uint64_t)byte_size, NULL, 0u);
    if (!BS_BUF_ID_IS_VALID(bid)) return BS_TONGS_ERR_NOMEM;
    if (flags & BS_TONGS_TABLE_FLAG_GUARD_FILL) {
        int rc = bs_tongs_guard_fill_slice(tongs, bid, 0u, byte_size);
        if (rc != BS_TONGS_OK) {
            if (tongs->deps.mem_vt->destroy_buf) {
                tongs->deps.mem_vt->destroy_buf(tongs->deps.res, bid, 0ull);
            }
            return rc;
        }
    }
    *out_buf = bid;
    return BS_TONGS_OK;
}

void bs_tongs_table_destroy(bs_tongs_t *tongs, bs_buf_id buf_id, uint64_t retire_serial) {
    if (!tongs || !BS_BUF_ID_IS_VALID(buf_id) || !tongs->deps.res ||
        !tongs->deps.mem_vt || !tongs->deps.mem_vt->destroy_buf) {
        return;
    }
    tongs->deps.mem_vt->destroy_buf(tongs->deps.res, buf_id, retire_serial);
}

int bs_tongs_buf_gpu_addr(const bs_tongs_t *tongs, bs_buf_id buf_id, uint64_t *out_gpu_addr) {
    if (!tongs || !out_gpu_addr || !BS_BUF_ID_IS_VALID(buf_id) ||
        !tongs->deps.res || !tongs->deps.mem_vt || !tongs->deps.mem_vt->get_buf_meta) {
        return BS_TONGS_ERR_INVALID;
    }
    bs_core_res_meta_t meta;
    if (!tongs->deps.mem_vt->get_buf_meta(tongs->deps.res, buf_id, &meta)) {
        return BS_TONGS_ERR_INVALID;
    }
    *out_gpu_addr = meta.gpu_id;
    return BS_TONGS_OK;
}

int bs_tongs_table_bind(bs_tongs_t *tongs, struct bs_core_cmd_enc *enc,
                        uint32_t binding_index, bs_buf_id buf_id, uint32_t byte_offset) {
    if (!tongs || !tongs->deps.cmd_vt || !tongs->deps.cmd_vt->enc_set_arg ||
        !enc || binding_index >= 31u || !BS_BUF_ID_IS_VALID(buf_id)) {
        return BS_TONGS_ERR_INVALID;
    }
    bs_core_cmd_arg_ids_t arg;
    (void)bs_mem_zero(NULL, &arg, sizeof(arg));
    arg.arg_kind      = BS_CORE_ARG_BUFFER;
    arg.binding_index = binding_index;
    arg.byte_offset   = byte_offset;
    arg.handle_raw    = buf_id.raw;
    tongs->deps.cmd_vt->enc_set_arg(enc, &arg);
    return BS_TONGS_OK;
}

/* ============================================================================
 * Lock-Protected Static Descriptor Heap Region Allocator
 * ============================================================================ */

static int tongs_range_overlaps_locked(const bs_tongs_t *t, uint32_t offset, uint32_t size) {
    uint64_t req_end = (uint64_t)offset + (uint64_t)size;
    uint32_t lo = 0u, hi = t->free_cnt;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (t->free_list[mid].offset < offset) lo = mid + 1u;
        else                                   hi = mid;
    }
    if (lo > 0u && (uint64_t)t->free_list[lo - 1u].offset + (uint64_t)t->free_list[lo - 1u].size > offset) {
        return 1;
    }
    if (lo < t->free_cnt && req_end > (uint64_t)t->free_list[lo].offset) return 1;
    for (uint32_t i = 0u; i < t->retire_cnt; i++) {
        uint64_t r0 = (uint64_t)t->retire_list[i].offset;
        uint64_t r1 = r0 + (uint64_t)t->retire_list[i].size;
        if ((uint64_t)offset < r1 && r0 < req_end) return 1;
    }
    return 0;
}

static int tongs_free_list_insert_locked(bs_tongs_t *t, uint32_t offset, uint32_t size) {
    if (offset < t->static_reserve_bytes || offset > t->static_off ||
        size == 0u || size > t->static_off - offset) {
        bs_nibbler_fault(t->deps.nibbler, "engine.desc", BS_NIB_LEVEL_ERROR,
                         "desc_static_double_free", __func__, offset, size, BS_NIB_FMT_U32,
                         "static_off", t->static_off);
        return BS_TONGS_ERR_INVALID;
    }
    uint32_t lo = 0u, hi = t->free_cnt;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (t->free_list[mid].offset < offset) lo = mid + 1u;
        else                                   hi = mid;
    }
    uint32_t idx = lo;
    if (idx > 0u && t->free_list[idx - 1u].offset + t->free_list[idx - 1u].size > offset) {
        bs_nibbler_fault(t->deps.nibbler, "engine.desc", BS_NIB_LEVEL_ERROR,
                         "desc_static_double_free", __func__, offset, size, BS_NIB_FMT_U32,
                         "prev_end", t->free_list[idx - 1u].offset + t->free_list[idx - 1u].size);
        return BS_TONGS_ERR_INVALID;
    }
    if (idx < t->free_cnt && offset + size > t->free_list[idx].offset) {
        bs_nibbler_fault(t->deps.nibbler, "engine.desc", BS_NIB_LEVEL_ERROR,
                         "desc_static_double_free", __func__, offset, size, BS_NIB_FMT_U32,
                         "next_off", t->free_list[idx].offset);
        return BS_TONGS_ERR_INVALID;
    }
    int mp = (idx > 0u && t->free_list[idx - 1u].offset + t->free_list[idx - 1u].size == offset);
    int mn = (idx < t->free_cnt && offset + size == t->free_list[idx].offset);
    if (mp && mn) {
        t->free_list[idx - 1u].size += size + t->free_list[idx].size;
        uint32_t tail = t->free_cnt - idx - 1u;
        if (tail > 0u) {
            (void)bs_mem_copy(t->deps.host_mem, &t->free_list[idx],
                              (uint64_t)tail * sizeof(tongs_free_blk_t), &t->free_list[idx + 1u],
                              (uint64_t)tail * sizeof(tongs_free_blk_t));
        }
        t->free_cnt--;
    } else if (mp) {
        t->free_list[idx - 1u].size += size;
    } else if (mn) {
        t->free_list[idx].offset = offset;
        t->free_list[idx].size  += size;
    } else {
        if (t->free_cnt == t->free_cap) {
            uint32_t ncap = t->free_cap ? (t->free_cap * 2u) : 64u;
            tongs_free_blk_t *nf = (tongs_free_blk_t *)bs_mem_host_realloc(
                t->deps.host_mem, t->free_list, (uint64_t)ncap * sizeof(tongs_free_blk_t), 16u);
            if (!nf) return BS_TONGS_ERR_NOMEM;
            t->free_list = nf;
            t->free_cap  = ncap;
        }
        uint32_t tail = t->free_cnt - idx;
        if (tail > 0u) {
            (void)bs_mem_copy(t->deps.host_mem, &t->free_list[idx + 1u],
                              (uint64_t)tail * sizeof(tongs_free_blk_t), &t->free_list[idx],
                              (uint64_t)tail * sizeof(tongs_free_blk_t));
        }
        t->free_list[idx].offset = offset;
        t->free_list[idx].size   = size;
        t->free_cnt++;
    }
    t->static_free_bytes += size;
    while (t->free_cnt > 0u) {
        const tongs_free_blk_t *last = &t->free_list[t->free_cnt - 1u];
        if (last->offset + last->size != t->static_off) break;
        t->static_off         = last->offset;
        t->static_free_bytes -= last->size;
        t->free_cnt--;
    }
    return BS_TONGS_OK;
}

static int tongs_free_list_take_locked(bs_tongs_t *t, uint32_t byte_size, uint32_t *out_offset) {
    uint32_t best    = UINT32_MAX;
    uint32_t best_sz = UINT32_MAX;
    for (uint32_t i = 0u; i < t->free_cnt; i++) {
        uint32_t sz = t->free_list[i].size;
        if (sz >= byte_size && sz < best_sz) {
            best    = i;
            best_sz = sz;
            if (sz == byte_size) break;
        }
    }
    if (best == UINT32_MAX) return 0;
    *out_offset = t->free_list[best].offset;
    if (best_sz == byte_size) {
        uint32_t tail = t->free_cnt - best - 1u;
        if (tail > 0u) {
            (void)bs_mem_copy(t->deps.host_mem, &t->free_list[best],
                              (uint64_t)tail * sizeof(tongs_free_blk_t), &t->free_list[best + 1u],
                              (uint64_t)tail * sizeof(tongs_free_blk_t));
        }
        t->free_cnt--;
    } else {
        t->free_list[best].offset += byte_size;
        t->free_list[best].size   -= byte_size;
    }
    t->static_free_bytes -= byte_size;
    return 1;
}

int bs_tongs_alloc_static(bs_tongs_t *tongs, uint32_t byte_size, uint32_t *out_offset) {
    if (!tongs || !out_offset || byte_size == 0u) {
        bs_nibbler_fault(tongs ? tongs->deps.nibbler : NULL, "engine.desc", BS_NIB_LEVEL_ERROR,
                         "desc_invalid_alloc", __func__, 0u, 0u,
                         BS_NIB_FMT_U32, "req_bytes", byte_size);
        return BS_TONGS_ERR_INVALID;
    }
    bs_lock_lock(&tongs->static_lock);
    if (tongs_free_list_take_locked(tongs, byte_size, out_offset)) {
        tongs->static_allocs++;
        bs_lock_unlock(&tongs->static_lock);
        return BS_TONGS_OK;
    }
    if (byte_size > tongs->static_total_bytes ||
        tongs->static_off > tongs->static_total_bytes - byte_size) {
        uint32_t off = tongs->static_off;
        uint32_t tot = tongs->static_total_bytes;
        bs_lock_unlock(&tongs->static_lock);
        bs_nibbler_fault(tongs->deps.nibbler, "engine.desc", BS_NIB_LEVEL_ERROR,
                         "desc_static_full", __func__, off, tot,
                         BS_NIB_FMT_U32, "req_bytes", byte_size);
        return BS_TONGS_ERR_FULL;
    }
    *out_offset        = tongs->static_off;
    tongs->static_off += byte_size;
    tongs->static_allocs++;
    bs_lock_unlock(&tongs->static_lock);
    return BS_TONGS_OK;
}

int bs_tongs_free_static(bs_tongs_t *tongs, uint32_t offset,
                         uint32_t byte_size, uint64_t retire_frame) {
    if (!tongs || byte_size == 0u) return BS_TONGS_ERR_INVALID;
    bs_lock_lock(&tongs->static_lock);
    if (offset < tongs->static_reserve_bytes || offset > tongs->static_off ||
        byte_size > tongs->static_off - offset) {
        bs_lock_unlock(&tongs->static_lock);
        return BS_TONGS_ERR_INVALID;
    }
    if (retire_frame == 0ull) {
        if (tongs_range_overlaps_locked(tongs, offset, byte_size)) {
            uint32_t rcnt = tongs->retire_cnt;
            bs_lock_unlock(&tongs->static_lock);
            bs_nibbler_fault(tongs->deps.nibbler, "engine.desc", BS_NIB_LEVEL_ERROR,
                             "desc_static_double_free", __func__, offset, byte_size, BS_NIB_FMT_U32,
                             "retire_cnt", rcnt);
            return BS_TONGS_ERR_INVALID;
        }
        int rc = tongs_free_list_insert_locked(tongs, offset, byte_size);
        if (rc == BS_TONGS_OK) tongs->static_reclaimed_bytes += byte_size;
        bs_lock_unlock(&tongs->static_lock);
        return rc;
    }
    if (tongs_range_overlaps_locked(tongs, offset, byte_size)) {
        uint32_t rcnt = tongs->retire_cnt;
        bs_lock_unlock(&tongs->static_lock);
        bs_nibbler_fault(tongs->deps.nibbler, "engine.desc", BS_NIB_LEVEL_ERROR,
                         "desc_static_double_free", __func__, offset, byte_size, BS_NIB_FMT_U32,
                         "retire_cnt", rcnt);
        return BS_TONGS_ERR_INVALID;
    }
    if (tongs->retire_cnt == tongs->retire_cap) {
        uint32_t ncap = tongs->retire_cap ? (tongs->retire_cap * 2u) : 128u;
        tongs_retire_blk_t *nr = (tongs_retire_blk_t *)bs_mem_host_realloc(
            tongs->deps.host_mem, tongs->retire_list,
            (uint64_t)ncap * sizeof(tongs_retire_blk_t), 16u);
        if (!nr) {
            bs_lock_unlock(&tongs->static_lock);
            return BS_TONGS_ERR_NOMEM;
        }
        tongs->retire_list = nr;
        tongs->retire_cap  = ncap;
    }
    uint32_t rcnt = tongs->retire_cnt;
    tongs_retire_blk_t *rb = &tongs->retire_list[rcnt];
    rb->offset       = offset;
    rb->size         = byte_size;
    rb->retire_frame = retire_frame;
    __atomic_store_n(&tongs->retire_cnt, rcnt + 1u, __ATOMIC_RELEASE);
    tongs->static_pending_retire_bytes += byte_size;
    bs_lock_unlock(&tongs->static_lock);
    return BS_TONGS_OK;
}

uint32_t bs_tongs_reclaim_static(bs_tongs_t *tongs, uint64_t done_frame) {
    if (!tongs || __atomic_load_n(&tongs->retire_cnt, __ATOMIC_ACQUIRE) == 0u) return 0u;
    bs_lock_lock(&tongs->static_lock);
    if (tongs->retire_cnt == 0u) {
        bs_lock_unlock(&tongs->static_lock);
        return 0u;
    }
    uint32_t reclaimed = 0u;
    uint32_t keep      = 0u;
    int      nomem_hit = 0;
    for (uint32_t i = 0u; i < tongs->retire_cnt; i++) {
        tongs_retire_blk_t rb = tongs->retire_list[i];
        if (rb.retire_frame <= done_frame) {
            int irc = tongs_free_list_insert_locked(tongs, rb.offset, rb.size);
            if (irc == BS_TONGS_ERR_NOMEM) {
                if (keep != i) tongs->retire_list[keep] = rb;
                keep++;
                nomem_hit = 1;
                continue;
            }
            if (tongs->static_pending_retire_bytes >= rb.size) {
                tongs->static_pending_retire_bytes -= rb.size;
            } else {
                tongs->static_pending_retire_bytes = 0u;
            }
            if (irc == BS_TONGS_OK) {
                reclaimed += rb.size;
                tongs->static_reclaimed_bytes += rb.size;
            }
        } else {
            if (keep != i) tongs->retire_list[keep] = rb;
            keep++;
        }
    }
    __atomic_store_n(&tongs->retire_cnt, keep, __ATOMIC_RELEASE);
    bs_lock_unlock(&tongs->static_lock);
    if (nomem_hit) {
        bs_nibbler_fault(tongs->deps.nibbler, "engine.desc", BS_NIB_LEVEL_ERROR,
                         "desc_reclaim_nomem", __func__, keep, reclaimed,
                         BS_NIB_FMT_U32, "kept", keep);
    }
    return reclaimed;
}

void bs_tongs_get_stats(const bs_tongs_t *tongs, bs_tongs_stats_t *out_stats) {
    if (!out_stats) return;
    (void)bs_mem_zero(tongs ? tongs->deps.host_mem : NULL, out_stats, sizeof(*out_stats));
    if (!tongs) return;
    bs_tongs_t *mut = (bs_tongs_t *)(uintptr_t)tongs;
    bs_lock_lock(&mut->static_lock);
    out_stats->static_used_bytes           = (tongs->static_off >= tongs->static_free_bytes)
                                                 ? (tongs->static_off - tongs->static_free_bytes)
                                                 : 0u;
    out_stats->static_total_bytes          = tongs->static_total_bytes;
    out_stats->static_free_bytes           = tongs->static_free_bytes;
    out_stats->static_pending_retire_bytes = tongs->static_pending_retire_bytes;
    out_stats->static_allocs               = tongs->static_allocs;
    out_stats->static_reclaimed_bytes      = tongs->static_reclaimed_bytes;
    bs_lock_unlock(&mut->static_lock);

    bs_lock_lock(&mut->stream_lock);
    uint64_t r_allocs = tongs->retired_ring_allocs;
    uint64_t r_wraps  = tongs->retired_ring_wraps;
    uint64_t c_hits   = tongs->retired_cache_hits;
    uint64_t c_misses = tongs->retired_cache_misses;
    for (const bs_tongs_stream_t *s = tongs->streams_head; s != NULL; s = s->list_next) {
        r_allocs += __atomic_load_n(&s->tot_ring_allocs, __ATOMIC_RELAXED);
        r_wraps  += __atomic_load_n(&s->tot_ring_wraps, __ATOMIC_RELAXED);
        c_hits   += __atomic_load_n(&s->tot_cache_hits, __ATOMIC_RELAXED);
        c_misses += __atomic_load_n(&s->tot_cache_misses, __ATOMIC_RELAXED);
    }
    bs_lock_unlock(&mut->stream_lock);
    out_stats->ring_allocs       = r_allocs;
    out_stats->ring_wraps        = r_wraps;
    out_stats->pass_cache_hits   = c_hits;
    out_stats->pass_cache_misses = c_misses;
}

/* ============================================================================
 * Per-Recording-Stream Handle [A4]: Disjoint Ring Slices, Pass Cache & Writer
 * ============================================================================ */

static void tongs_pass_cache_clear(bs_tongs_stream_t *s) {
    s->pass_cache_cnt = 0u;
    if (++s->cache_gen == 0u) {
        for (uint32_t i = 0u; i < TONGS_PASS_CACHE_SLOTS; i++) s->pass_cache[i].cache_gen = 0u;
        s->cache_gen = 1u;
    }
}

static uint32_t tongs_pass_key_slot(const bs_tongs_pass_key_t *k) {
    uint64_t h = k->handle ^ ((uint64_t)k->version << 32) ^
                 ((uint64_t)k->set_idx << 48) ^ (uint64_t)k->dyn_count ^ k->dyn_hash;
    return (uint32_t)(bs_hash_mix64(h) & TONGS_PASS_CACHE_MASK);
}

static int tongs_pass_key_eq(const tongs_pass_ent_t *e, const bs_tongs_pass_key_t *k) {
    return (e->handle == k->handle && e->version == k->version &&
            e->set_idx == k->set_idx && e->dyn_count == k->dyn_count &&
            e->dyn_hash == k->dyn_hash) ? 1 : 0;
}

bs_tongs_stream_t *bs_tongs_stream_create(bs_tongs_t *tongs) {
    if (!tongs) return NULL;
    bs_tongs_stream_t *s = (bs_tongs_stream_t *)bs_mem_host_calloc(
        tongs->deps.host_mem, 1u, sizeof(*s));
    if (!s) return NULL;
    s->host_mem        = tongs->deps.host_mem;
    s->active_ring     = 0u;
    s->slice_base_off  = tongs->static_total_bytes;
    s->slice_cap_bytes = tongs->ring_bytes_per_frame;
    s->epoch_seq       = tongs->ring_frame_count;
    s->cache_gen       = 1u;
    for (uint32_t i = 0u; i < tongs->ring_frame_count; i++) {
        s->ring_epoch[i] = i + 1u;
    }
    bs_lock_lock(&tongs->stream_lock);
    __atomic_store_n(&s->tongs, tongs, __ATOMIC_RELEASE);
    s->list_next = tongs->streams_head;
    if (tongs->streams_head) tongs->streams_head->list_prev = s;
    tongs->streams_head = s;
    bs_lock_unlock(&tongs->stream_lock);
    return s;
}

static void tongs_stream_flush_nibbler(bs_tongs_stream_t *s, bs_tongs_t *t) {
    if (!s || !t || !t->deps.nibbler) return;
    bs_nibbler_t *nib = t->deps.nibbler;
    if (s->s_ring_allocs)  { bs_nibbler_add_counter(nib, "engine.desc", "desc_ring_allocs", s->s_ring_allocs); s->s_ring_allocs = 0ull; }
    if (s->s_ring_bytes)   { bs_nibbler_add_counter(nib, "engine.desc", "desc_ring_bytes", s->s_ring_bytes); s->s_ring_bytes = 0ull; }
    if (s->s_cache_hits)   { bs_nibbler_add_counter(nib, "engine.desc", "desc_cache_hits", s->s_cache_hits); s->s_cache_hits = 0ull; }
    if (s->s_cache_misses) { bs_nibbler_add_counter(nib, "engine.desc", "desc_cache_misses", s->s_cache_misses); s->s_cache_misses = 0ull; }
}

void bs_tongs_stream_destroy(bs_tongs_stream_t *stream) {
    if (!stream) return;
    bs_mem_t *hm = stream->host_mem;
    bs_tongs_t *t = __atomic_load_n(&stream->tongs, __ATOMIC_ACQUIRE);
    if (t) {
        bs_lock_lock(&t->stream_lock);
        if (__atomic_load_n(&stream->tongs, __ATOMIC_RELAXED) == t) {
            tongs_stream_flush_nibbler(stream, t);
            if (stream->list_prev) stream->list_prev->list_next = stream->list_next;
            else if (t->streams_head == stream) t->streams_head = stream->list_next;
            if (stream->list_next) stream->list_next->list_prev = stream->list_prev;
            t->retired_ring_allocs  += __atomic_load_n(&stream->tot_ring_allocs, __ATOMIC_RELAXED);
            t->retired_ring_wraps   += __atomic_load_n(&stream->tot_ring_wraps, __ATOMIC_RELAXED);
            t->retired_cache_hits   += __atomic_load_n(&stream->tot_cache_hits, __ATOMIC_RELAXED);
            t->retired_cache_misses += __atomic_load_n(&stream->tot_cache_misses, __ATOMIC_RELAXED);
            __atomic_store_n(&stream->tongs, NULL, __ATOMIC_RELEASE);
            stream->list_prev = NULL;
            stream->list_next = NULL;
        }
        bs_lock_unlock(&t->stream_lock);
    }
    bs_mem_host_free(hm, stream);
}

uint32_t bs_tongs_stream_begin(bs_tongs_stream_t *stream, uint32_t frame_idx,
                               uint32_t stream_idx, uint32_t stream_count) {
    bs_tongs_t *t = stream ? __atomic_load_n(&stream->tongs, __ATOMIC_ACQUIRE) : NULL;
    if (!stream || !t || t->ring_frame_count == 0u ||
        stream_count == 0u || stream_idx >= stream_count) {
        return 0u;
    }
    tongs_stream_flush_nibbler(stream, t);
    uint32_t r          = frame_idx % t->ring_frame_count;
    uint32_t per_stream = (t->ring_bytes_per_frame / stream_count) & ~15u;
    if (per_stream == 0u) {
        stream->active_ring      = r;
        stream->slice_base_off   = t->static_total_bytes + r * t->ring_bytes_per_frame;
        stream->slice_cap_bytes  = 0u;
        stream->slice_used_bytes = 0u;
        tongs_pass_cache_clear(stream);
        return 0u;
    }
    uint32_t sub_base   = stream_idx * per_stream;
    uint32_t sub_cap    = (stream_idx + 1u == stream_count)
                              ? ((t->ring_bytes_per_frame - sub_base) & ~15u)
                              : per_stream;
    stream->active_ring      = r;
    stream->slice_base_off   = t->static_total_bytes + r * t->ring_bytes_per_frame + sub_base;
    stream->slice_cap_bytes  = sub_cap;
    stream->slice_used_bytes = 0u;
    stream->ring_epoch[r]    = tongs_next_epoch(&stream->epoch_seq);
    tongs_pass_cache_clear(stream);
    return stream->ring_epoch[r];
}

int bs_tongs_stream_can_alloc(const bs_tongs_stream_t *stream, uint32_t byte_size) {
    if (!stream || byte_size == 0u || byte_size > stream->slice_cap_bytes) return 0;
    return (stream->slice_used_bytes <= stream->slice_cap_bytes - byte_size) ? 1 : 0;
}

int bs_tongs_stream_alloc(bs_tongs_stream_t *stream, uint32_t byte_size,
                          uint32_t *out_offset, uint32_t *out_ring_idx, uint32_t *out_epoch) {
    bs_tongs_t *t = stream ? __atomic_load_n(&stream->tongs, __ATOMIC_ACQUIRE) : NULL;
    if (!stream || !t || !out_offset ||
        byte_size == 0u || byte_size > stream->slice_cap_bytes) {
        bs_nibbler_fault(t ? t->deps.nibbler : NULL,
                         "engine.desc", BS_NIB_LEVEL_ERROR, "desc_invalid_alloc", __func__,
                         0u, 0u, BS_NIB_FMT_U32, "req_bytes", byte_size);
        return BS_TONGS_ERR_INVALID;
    }
    uint32_t r = stream->active_ring;
    if (__builtin_expect(stream->slice_used_bytes > stream->slice_cap_bytes - byte_size, 0)) {
        stream->slice_used_bytes = 0u;
        stream->ring_epoch[r]    = tongs_next_epoch(&stream->epoch_seq);
        tongs_pass_cache_clear(stream);
        tongs_atomic_inc_u64(&stream->tot_ring_wraps);
        bs_nibbler_fault(t->deps.nibbler, "engine.desc", BS_NIB_LEVEL_WARN,
                         "desc_ring_wrap", __func__, r, stream->ring_epoch[r],
                         BS_NIB_FMT_HI8_LO24, "ring_epoch",
                         ((r & 0xFFu) << 24) | (stream->ring_epoch[r] & 0xFFFFFFu));
    }
    uint32_t off = stream->slice_base_off + stream->slice_used_bytes;
    stream->slice_used_bytes += byte_size;
    tongs_atomic_inc_u64(&stream->tot_ring_allocs);
    stream->s_ring_allocs++;
    stream->s_ring_bytes += (uint64_t)byte_size;
    *out_offset = off;
    if (out_ring_idx) *out_ring_idx = r;
    if (out_epoch)    *out_epoch    = stream->ring_epoch[r];
    return BS_TONGS_OK;
}

uint32_t bs_tongs_stream_ring_idx(const bs_tongs_stream_t *stream) {
    return stream ? stream->active_ring : 0u;
}

uint32_t bs_tongs_stream_ring_epoch(const bs_tongs_stream_t *stream, uint32_t ring_idx) {
    if (!stream || !stream->tongs || ring_idx >= stream->tongs->ring_frame_count) return 0u;
    return stream->ring_epoch[ring_idx];
}

uint32_t bs_tongs_stream_used_bytes(const bs_tongs_stream_t *stream) {
    return stream ? stream->slice_used_bytes : 0u;
}

uint32_t bs_tongs_stream_cap_bytes(const bs_tongs_stream_t *stream) {
    return stream ? stream->slice_cap_bytes : 0u;
}

void bs_tongs_stream_pass_cache_begin(bs_tongs_stream_t *stream) {
    if (!stream) return;
    tongs_pass_cache_clear(stream);
    stream->pass_cache_active = 1u;
}

void bs_tongs_stream_pass_cache_end(bs_tongs_stream_t *stream) {
    if (!stream) return;
    stream->pass_cache_active = 0u;
    tongs_pass_cache_clear(stream);
}

void bs_tongs_stream_pass_cache_invalidate(bs_tongs_stream_t *stream) {
    if (!stream) return;
    tongs_pass_cache_clear(stream);
}

int bs_tongs_stream_pass_cache_lookup(bs_tongs_stream_t *stream,
                                      const bs_tongs_pass_key_t *key,
                                      uint32_t *out_offset) {
    if (!stream || !__atomic_load_n(&stream->tongs, __ATOMIC_ACQUIRE) ||
        !key || !out_offset || !stream->pass_cache_active) {
        return 0;
    }
    uint32_t cur_epoch = stream->ring_epoch[stream->active_ring];
    uint32_t gen       = stream->cache_gen;
    uint32_t idx       = tongs_pass_key_slot(key);
    for (uint32_t probe = 0u; probe < TONGS_PASS_CACHE_SLOTS; probe++) {
        const tongs_pass_ent_t *e = &stream->pass_cache[(idx + probe) & TONGS_PASS_CACHE_MASK];
        if (e->cache_gen != gen) break;
        if (tongs_pass_key_eq(e, key) && e->ring_epoch == cur_epoch &&
            (!key->check_tex || e->tex_epoch == key->tex_epoch)) {
            tongs_atomic_inc_u64(&stream->tot_cache_hits);
            stream->s_cache_hits++;
            *out_offset = e->dst_off;
            return 1;
        }
    }
    tongs_atomic_inc_u64(&stream->tot_cache_misses);
    stream->s_cache_misses++;
    return 0;
}

void bs_tongs_stream_pass_cache_insert(bs_tongs_stream_t *stream,
                                       const bs_tongs_pass_key_t *key,
                                       uint32_t heap_offset) {
    if (!stream || !key || !stream->pass_cache_active) return;
    uint32_t gen = stream->cache_gen;
    uint32_t idx = tongs_pass_key_slot(key);
    for (uint32_t probe = 0u; probe < TONGS_PASS_CACHE_SLOTS; probe++) {
        tongs_pass_ent_t *e = &stream->pass_cache[(idx + probe) & TONGS_PASS_CACHE_MASK];
        if (e->cache_gen != gen) {
            if (stream->pass_cache_cnt >= TONGS_PASS_CACHE_CAP) return;
            e->handle     = key->handle;
            e->dyn_hash   = key->dyn_hash;
            e->version    = key->version;
            e->set_idx    = key->set_idx;
            e->dyn_count  = key->dyn_count;
            e->ring_epoch = stream->ring_epoch[stream->active_ring];
            e->tex_epoch  = key->tex_epoch;
            e->dst_off    = heap_offset;
            e->cache_gen  = gen;
            stream->pass_cache_cnt++;
            return;
        }
        if (tongs_pass_key_eq(e, key)) {
            e->ring_epoch = stream->ring_epoch[stream->active_ring];
            e->tex_epoch  = key->tex_epoch;
            e->dst_off    = heap_offset;
            return;
        }
    }
}

int bs_tongs_stream_writer_begin(bs_tongs_stream_t *stream, bs_buf_id dst_buf,
                                 uint32_t base_offset) {
    if (!stream || !__atomic_load_n(&stream->tongs, __ATOMIC_ACQUIRE) ||
        !BS_BUF_ID_IS_VALID(dst_buf)) {
        return BS_TONGS_ERR_INVALID;
    }
    stream->writer_dst_buf  = dst_buf;
    stream->writer_base_off = base_offset;
    stream->writer_count    = 0u;
    return BS_TONGS_OK;
}

int bs_tongs_stream_writer_flush(bs_tongs_stream_t *stream) {
    if (!stream) return BS_TONGS_ERR_INVALID;
    uint32_t cnt = stream->writer_count;
    stream->writer_count = 0u;
    bs_tongs_t *t = __atomic_load_n(&stream->tongs, __ATOMIC_ACQUIRE);
    if (!t || !BS_BUF_ID_IS_VALID(stream->writer_dst_buf)) return BS_TONGS_ERR_INVALID;
    if (cnt == 0u) return BS_TONGS_OK;
    if (cnt > BS_TONGS_MAX_BATCH) cnt = BS_TONGS_MAX_BATCH;
    return bs_tongs_write_batch(t, stream->writer_dst_buf, stream->writer_batch, cnt);
}

int bs_tongs_stream_writer_push(bs_tongs_stream_t *stream, const bs_tongs_entry_t *rel_entry) {
    if (!stream || !rel_entry || !__atomic_load_n(&stream->tongs, __ATOMIC_ACQUIRE) ||
        !BS_BUF_ID_IS_VALID(stream->writer_dst_buf) ||
        stream->writer_count >= BS_TONGS_MAX_BATCH) {
        return BS_TONGS_ERR_INVALID;
    }
    uint64_t abs_off = (uint64_t)rel_entry->byte_offset + (uint64_t)stream->writer_base_off;
    if (abs_off > 0xFFFFFFFFull) return BS_TONGS_ERR_INVALID;
    bs_tongs_entry_t e = *rel_entry;
    e.byte_offset = (uint32_t)abs_off;
    stream->writer_batch[stream->writer_count++] = e;
    if (stream->writer_count == BS_TONGS_MAX_BATCH) {
        return bs_tongs_stream_writer_flush(stream);
    }
    return BS_TONGS_OK;
}

int bs_tongs_stream_writer_push_inline_bytes(bs_tongs_stream_t *stream,
                                             uint32_t arg_id, uint32_t arg_span,
                                             const uint8_t *data, uint32_t byte_len) {
    if (!stream || !__atomic_load_n(&stream->tongs, __ATOMIC_ACQUIRE) ||
        !BS_BUF_ID_IS_VALID(stream->writer_dst_buf) ||
        byte_len > BS_TONGS_MAX_INLINE_BYTES) {
        return BS_TONGS_ERR_INVALID;
    }
    for (uint32_t qi = 0u; qi < arg_span; qi++) {
        bs_tongs_entry_t e;
        (void)bs_mem_zero(NULL, &e, sizeof(e));
        e.byte_offset = (arg_id + qi) * 8u;
        e.kind        = BS_TONGS_KIND_RAW_U64;
        if (data && qi * 8u < byte_len) {
            uint64_t word  = 0ull;
            uint32_t avail = byte_len - qi * 8u;
            if (avail > 8u) avail = 8u;
            (void)bs_mem_copy(NULL, &word, sizeof(word), data + qi * 8u, avail);
            e.extra_u64 = word;
        }
        int rc = bs_tongs_stream_writer_push(stream, &e);
        if (rc != BS_TONGS_OK) return rc;
    }
    return BS_TONGS_OK;
}

int bs_tongs_stream_writer_push_size_table(bs_tongs_stream_t *stream,
                                           uint32_t size_table_id, uint32_t size_table_off,
                                           const uint32_t *sizes, uint32_t slot_count) {
    if (!stream || !__atomic_load_n(&stream->tongs, __ATOMIC_ACQUIRE) ||
        size_table_id == 0u || size_table_id > BS_TONGS_MAX_SIZE_TBL_SLOTS ||
        slot_count > size_table_id || !BS_BUF_ID_IS_VALID(stream->writer_dst_buf)) {
        return BS_TONGS_ERR_INVALID;
    }
    uint32_t sz_qwords = (size_table_id + 1u) / 2u;
    bs_tongs_entry_t ep;
    (void)bs_mem_zero(NULL, &ep, sizeof(ep));
    ep.byte_offset = size_table_id * 8u;
    ep.kind        = BS_TONGS_KIND_BUFFER;
    ep.handle_raw  = stream->writer_dst_buf.raw;
    ep.extra_u64   = (uint64_t)stream->writer_base_off + (uint64_t)size_table_off;
    int rc = bs_tongs_stream_writer_push(stream, &ep);
    if (rc != BS_TONGS_OK) return rc;

    for (uint32_t qi = 0u; qi < sz_qwords; qi++) {
        bs_tongs_entry_t es;
        (void)bs_mem_zero(NULL, &es, sizeof(es));
        es.byte_offset = size_table_off + qi * 8u;
        es.kind        = BS_TONGS_KIND_RAW_U64;
        uint64_t lo    = (sizes && qi * 2u < slot_count) ? (uint64_t)sizes[qi * 2u] : 0ull;
        uint64_t hi    = (sizes && qi * 2u + 1u < slot_count) ? (uint64_t)sizes[qi * 2u + 1u] : 0ull;
        es.extra_u64   = lo | (hi << 32);
        rc = bs_tongs_stream_writer_push(stream, &es);
        if (rc != BS_TONGS_OK) return rc;
    }
    return BS_TONGS_OK;
}
