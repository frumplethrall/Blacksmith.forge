/*
 * Blacksmith/wine/vk_pe/bs_vk_ingress_client.c
 * Portable Pure-C11 Direct In-Process Ingress Client (UMA pool + handle manager).
 *
 * Transport is dependency-injected via bs_vk_transport_ops_t (Win32 PE DLL bridge
 * or Darwin direct bs_ingress_rt_*). ZERO <windows.h>, ZERO mutable globals.
 */
#include "bs_vk_ingress_client.h"
#include "bs_vk_os.h"
#include "bs_shopkeep_ingress.h"
#include "bs_abi_guest_rpc.h"
#include "bs_bellows_mem_ops.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(offsetof(vk_mem_ctrl_pkt_t, host_ptr) == 14u * 8u,
               "vk_mem_ctrl_pkt_t::host_ptr qword index must match BS_INGRESS_PTR_MASK_IN(14)");

#define BS_CLI_MAX_CHUNKS        512u
#define BS_CLI_STG_RET_INIT_CAP  4096u
#define BS_CLI_STG_RET_MAX_CAP   65536u
#define BS_CLI_STG_PIN_INIT_CAP  512u
#define BS_CLI_STG_PIN_MAX_CAP   4096u
#define BS_CLI_FL_INIT_CAP       2048u
#define BS_CLI_FL_MAX_CAP        32768u
#define BS_CLI_STG_SYNC_PIN_BIT  (1ull << 63)
#define BS_CLI_VK_ERR_OOM_HOST   0xFFFFFFFFu /* VK_ERROR_OUT_OF_HOST_MEMORY (-1) */

typedef struct bs_chunk_slot {
    uint32_t pool_offset;
    uint32_t capacity;
    uint8_t  state; /* 0 = free, 1 = in-use, 2 = retired pending GPU */
    uint64_t retire_frame;
} bs_chunk_slot_t;

typedef struct bs_stg_ret_entry {
    uint32_t end_off;
    uint32_t bytes;
    uint64_t retire_frame;
    uint64_t seq;
} bs_stg_ret_entry_t;

typedef struct bs_fl_node {
    uint32_t offset;
    uint32_t length;
    uint8_t  state; /* 0 = unused, 1 = free, 2 = in-use, 3 = retired pending GPU */
    uint64_t retire_frame;
} bs_fl_node_t;

typedef struct cli_freelist {
    uint32_t      base;
    uint32_t      size;
    uint32_t      used;
    uint32_t      retired_cnt;
    uint32_t      cap;
    uint32_t      high_water;
    bs_fl_node_t *nodes;
} cli_freelist_t;

struct bs_vk_client {
    uint32_t              ref_cnt;
    uint64_t              last_forge_seq;
    bs_vk_transport_ops_t t_ops;
    void                 *t_ctx;
    uint32_t              vk_channel_id;

    bs_vk_rmutex_t        uma_mtx;
    bs_vk_rmutex_t        port_mtx;

    uint8_t              *uma_base;
    uint32_t              uma_bytes;

    /* Partition 1: Persistent region (10% UMA) */
    cli_freelist_t        pers_fl;

    /* Partition 2: Out-of-order sync-pinned scratch (10% UMA, retire_frame == 0 pins) */
    cli_freelist_t        sync_fl;

    /* Partition 3: GPU staging ring (40% UMA) with dynamically grown retire/pin tables */
    uint32_t              stg_base;
    uint32_t              stg_size;
    uint32_t              stg_head; /* oldest live byte offset relative to stg_base */
    uint32_t              stg_tail; /* next write byte offset relative to stg_base */
    uint32_t              stg_used;
    bs_stg_ret_entry_t   *stg_ret;
    uint32_t              stg_ret_cap;
    uint32_t              stg_ret_head;
    uint32_t              stg_ret_tail;
    uint32_t              stg_ret_cnt;
    uint64_t              stg_seq_next;
    uint64_t             *stg_pins;
    uint32_t              stg_pin_cap;
    uint32_t              stg_pin_cnt;

    /* Partition 4: Fixed-size command buffer chunks (40% UMA) */
    uint32_t              chunk_count;
    uint32_t              chunk_cap_bytes;
    uint32_t              retired_chunks;
    bs_chunk_slot_t       chunks[BS_CLI_MAX_CHUNKS];
};

static int align_up_u32_checked(uint32_t v, uint32_t a, uint32_t *out) {
    if (!out) return 0;
    if (a <= 1u) { *out = v; return 1; }
    if ((a & (a - 1u)) != 0u) return 0;
    uint32_t mask = a - 1u;
    if (v > UINT32_MAX - mask) return 0;
    *out = (v + mask) & ~mask;
    return 1;
}

static int cli_fl_init(cli_freelist_t *fl, uint32_t base, uint32_t size) {
    (void)bs_mem_zero(NULL, fl, sizeof(*fl));
    fl->nodes = (bs_fl_node_t *)bs_mem_host_calloc(NULL, BS_CLI_FL_INIT_CAP, sizeof(bs_fl_node_t));
    if (!fl->nodes) return 0;
    fl->base            = base;
    fl->size            = size;
    fl->cap             = BS_CLI_FL_INIT_CAP;
    fl->high_water      = 1u;
    fl->nodes[0].offset = 0u;
    fl->nodes[0].length = size;
    fl->nodes[0].state  = 1u;
    return 1;
}

static void cli_fl_destroy(cli_freelist_t *fl) {
    if (fl->nodes) bs_mem_host_free(NULL, fl->nodes);
    (void)bs_mem_zero(NULL, fl, sizeof(*fl));
}

static int cli_fl_grow(cli_freelist_t *fl) {
    if (fl->cap >= BS_CLI_FL_MAX_CAP) return 0;
    uint32_t new_cap = fl->cap * 2u;
    if (new_cap > BS_CLI_FL_MAX_CAP) new_cap = BS_CLI_FL_MAX_CAP;
    bs_fl_node_t *nn = (bs_fl_node_t *)bs_mem_host_calloc(NULL, new_cap, sizeof(bs_fl_node_t));
    if (!nn) return 0;
    (void)bs_mem_copy(NULL, nn, (uint64_t)new_cap * sizeof(bs_fl_node_t),
                      fl->nodes, (uint64_t)fl->cap * sizeof(bs_fl_node_t));
    bs_mem_host_free(NULL, fl->nodes);
    fl->nodes = nn;
    fl->cap   = new_cap;
    return 1;
}

static uint32_t cli_fl_alloc_slot(cli_freelist_t *fl) {
    for (uint32_t j = 0u; j < fl->high_water; j++) {
        if (fl->nodes[j].state == 0u) return j;
    }
    if (fl->high_water < fl->cap) return fl->high_water++;
    if (!cli_fl_grow(fl)) return UINT32_MAX;
    return fl->high_water++;
}

static void cli_fl_coalesce(cli_freelist_t *fl, uint32_t idx) {
    bs_fl_node_t *cur = &fl->nodes[idx];
    int merged = 1;
    while (merged) {
        merged = 0;
        for (uint32_t j = 0u; j < fl->high_water; j++) {
            if (j == idx || fl->nodes[j].state != 1u) continue;
            bs_fl_node_t *nb = &fl->nodes[j];
            if (nb->offset + nb->length == cur->offset) {
                cur->offset  = nb->offset;
                cur->length += nb->length;
                nb->state = 0u; nb->offset = 0u; nb->length = 0u;
                merged = 1;
            } else if (cur->offset + cur->length == nb->offset) {
                cur->length += nb->length;
                nb->state = 0u; nb->offset = 0u; nb->length = 0u;
                merged = 1;
            }
        }
    }
    while (fl->high_water > 1u && fl->nodes[fl->high_water - 1u].state == 0u) {
        fl->high_water--;
    }
}

static int cli_fl_alloc(cli_freelist_t *fl, uint32_t bytes, uint32_t align,
                        uint32_t *out_pool_off, uint32_t *out_node_idx) {
    uint32_t asz = 0u;
    if (bytes == 0u || !align_up_u32_checked(bytes, align, &asz) || asz > fl->size) return 0;
    for (uint32_t i = 0u; i < fl->high_water; i++) {
        bs_fl_node_t *n = &fl->nodes[i];
        if (n->state != 1u || n->length < asz) continue;
        uint32_t aligned_off = 0u;
        if (!align_up_u32_checked(n->offset, align, &aligned_off)) continue;
        uint32_t pad = aligned_off - n->offset;
        if (pad > n->length || asz > n->length - pad) continue;

        uint32_t rem = n->length - (pad + asz);
        if (rem >= 64u) {
            uint32_t split_idx = cli_fl_alloc_slot(fl);
            if (split_idx != UINT32_MAX) {
                fl->nodes[split_idx].offset       = aligned_off + asz;
                fl->nodes[split_idx].length       = rem;
                fl->nodes[split_idx].state        = 1u;
                fl->nodes[split_idx].retire_frame = 0ull;
                fl->nodes[i].length               = pad + asz;
            }
        }
        fl->nodes[i].state        = 2u;
        fl->nodes[i].retire_frame = 0ull;
        fl->used                 += fl->nodes[i].length;
        *out_pool_off             = fl->base + aligned_off;
        if (out_node_idx) *out_node_idx = i;
        return 1;
    }
    return 0;
}

static void cli_fl_free_idx(cli_freelist_t *fl, uint32_t idx) {
    if (idx >= fl->high_water || fl->nodes[idx].state != 2u) return;
    fl->nodes[idx].state        = 1u;
    fl->nodes[idx].retire_frame = 0ull;
    fl->used = (fl->nodes[idx].length <= fl->used) ? (fl->used - fl->nodes[idx].length) : 0u;
    cli_fl_coalesce(fl, idx);
}

static void cli_fl_retire_idx(cli_freelist_t *fl, uint32_t idx, uint64_t retire_frame) {
    if (idx >= fl->high_water || fl->nodes[idx].state != 2u) return;
    fl->nodes[idx].state        = 3u;
    fl->nodes[idx].retire_frame = retire_frame;
    fl->retired_cnt++;
}

static void cli_fl_retire_by_offset(cli_freelist_t *fl, uint32_t pool_off, uint64_t retire_frame) {
    for (uint32_t i = 0u; i < fl->high_water; i++) {
        bs_fl_node_t *n = &fl->nodes[i];
        if (n->state == 2u && pool_off >= fl->base + n->offset &&
            pool_off < fl->base + n->offset + n->length) {
            cli_fl_retire_idx(fl, i, retire_frame);
            return;
        }
    }
}

static void cli_fl_reclaim(cli_freelist_t *fl, uint64_t done_frame) {
    if (fl->retired_cnt == 0u) return;
    for (uint32_t i = 0u; i < fl->high_water && fl->retired_cnt > 0u; i++) {
        if (fl->nodes[i].state == 3u && fl->nodes[i].retire_frame <= done_frame) {
            fl->nodes[i].state        = 1u;
            fl->nodes[i].retire_frame = 0ull;
            fl->used = (fl->nodes[i].length <= fl->used) ? (fl->used - fl->nodes[i].length) : 0u;
            fl->retired_cnt--;
            cli_fl_coalesce(fl, i);
        }
    }
}

static uint64_t cli_min_stg_pin_locked(const bs_vk_client_t *cli) {
    uint64_t mp = UINT64_MAX;
    for (uint32_t i = 0u; i < cli->stg_pin_cnt; i++) {
        if (cli->stg_pins[i] < mp) mp = cli->stg_pins[i];
    }
    return mp;
}

static int cli_is_stg_pinned_locked(const bs_vk_client_t *cli, uint64_t seq) {
    for (uint32_t i = 0u; i < cli->stg_pin_cnt; i++) {
        if (cli->stg_pins[i] == seq) return 1;
    }
    return 0;
}

static int cli_stg_ret_grow_locked(bs_vk_client_t *cli) {
    if (cli->stg_ret_cap >= BS_CLI_STG_RET_MAX_CAP) return 0;
    uint32_t new_cap = cli->stg_ret_cap * 2u;
    if (new_cap > BS_CLI_STG_RET_MAX_CAP) new_cap = BS_CLI_STG_RET_MAX_CAP;
    bs_stg_ret_entry_t *nb = (bs_stg_ret_entry_t *)bs_mem_host_calloc(
        NULL, new_cap, sizeof(bs_stg_ret_entry_t));
    if (!nb) return 0;
    if (cli->stg_ret_cnt > 0u) {
        uint32_t first = cli->stg_ret_cap - cli->stg_ret_head;
        if (first > cli->stg_ret_cnt) first = cli->stg_ret_cnt;
        (void)bs_mem_copy(NULL, nb, (uint64_t)new_cap * sizeof(bs_stg_ret_entry_t),
                          &cli->stg_ret[cli->stg_ret_head],
                          (uint64_t)first * sizeof(bs_stg_ret_entry_t));
        uint32_t second = cli->stg_ret_cnt - first;
        if (second > 0u) {
            (void)bs_mem_copy(NULL, &nb[first],
                              (uint64_t)(new_cap - first) * sizeof(bs_stg_ret_entry_t),
                              &cli->stg_ret[0],
                              (uint64_t)second * sizeof(bs_stg_ret_entry_t));
        }
    }
    bs_mem_host_free(NULL, cli->stg_ret);
    cli->stg_ret      = nb;
    cli->stg_ret_cap  = new_cap;
    cli->stg_ret_head = 0u;
    cli->stg_ret_tail = cli->stg_ret_cnt;
    return 1;
}

static int cli_stg_pin_grow_locked(bs_vk_client_t *cli) {
    if (cli->stg_pin_cap >= BS_CLI_STG_PIN_MAX_CAP) return 0;
    uint32_t new_cap = cli->stg_pin_cap * 2u;
    if (new_cap > BS_CLI_STG_PIN_MAX_CAP) new_cap = BS_CLI_STG_PIN_MAX_CAP;
    uint64_t *np = (uint64_t *)bs_mem_host_calloc(NULL, new_cap, sizeof(uint64_t));
    if (!np) return 0;
    if (cli->stg_pin_cnt > 0u) {
        (void)bs_mem_copy(NULL, np, (uint64_t)new_cap * sizeof(uint64_t),
                          cli->stg_pins, (uint64_t)cli->stg_pin_cnt * sizeof(uint64_t));
    }
    bs_mem_host_free(NULL, cli->stg_pins);
    cli->stg_pins    = np;
    cli->stg_pin_cap = new_cap;
    return 1;
}

/* LIFO-reclaim trailing unpinned retire_frame==0 synchronous slices from the ring fallback. */
static void cli_reclaim_sync_tail_locked(bs_vk_client_t *cli) {
    while (cli->stg_ret_cnt > 0u) {
        uint32_t tail_idx = (cli->stg_ret_tail + cli->stg_ret_cap - 1u) % cli->stg_ret_cap;
        const bs_stg_ret_entry_t *e = &cli->stg_ret[tail_idx];
        if (e->retire_frame != 0ull || cli_is_stg_pinned_locked(cli, e->seq)) break;
        cli->stg_used     = (e->bytes <= cli->stg_used) ? (cli->stg_used - e->bytes) : 0u;
        cli->stg_ret_tail = tail_idx;
        cli->stg_ret_cnt--;
        if (cli->stg_ret_cnt == 0u) {
            cli->stg_head = 0u;
            cli->stg_tail = 0u;
            cli->stg_used = 0u;
        } else {
            uint32_t prev_idx = (tail_idx + cli->stg_ret_cap - 1u) % cli->stg_ret_cap;
            cli->stg_tail = cli->stg_ret[prev_idx].end_off;
        }
    }
}

static void cli_retire_locked(bs_vk_client_t *cli, uint64_t done_frame) {
    /* 1. Reclaim retired command chunks (skip O(512) scan when none pending) */
    if (cli->retired_chunks > 0u) {
        for (uint32_t i = 0u; i < cli->chunk_count && cli->retired_chunks > 0u; i++) {
            if (cli->chunks[i].state == 2u && cli->chunks[i].retire_frame <= done_frame) {
                cli->chunks[i].state = 0u;
                cli->chunks[i].retire_frame = 0ull;
                cli->retired_chunks--;
            }
        }
    }

    /* 2. Reclaim retired staging slices in FIFO order (never reclaim pinned slices) */
    uint64_t min_pin = cli_min_stg_pin_locked(cli);
    while (cli->stg_ret_cnt > 0u) {
        bs_stg_ret_entry_t *e = &cli->stg_ret[cli->stg_ret_head];
        if (e->retire_frame > done_frame || e->seq >= min_pin) break;
        cli->stg_head = e->end_off;
        cli->stg_used = (e->bytes <= cli->stg_used) ? (cli->stg_used - e->bytes) : 0u;
        cli->stg_ret_head = (cli->stg_ret_head + 1u) % cli->stg_ret_cap;
        cli->stg_ret_cnt--;
    }
    if (cli->stg_ret_cnt == 0u) {
        cli->stg_head = 0u;
        cli->stg_tail = 0u;
        cli->stg_used = 0u;
    } else {
        cli_reclaim_sync_tail_locked(cli);
    }

    /* 3. Reclaim retired sync-pinned and persistent free-list spans */
    cli_fl_reclaim(&cli->sync_fl, done_frame);
    cli_fl_reclaim(&cli->pers_fl, done_frame);
}

static void cli_free_pools(bs_vk_client_t *cli) {
    cli_fl_destroy(&cli->pers_fl);
    cli_fl_destroy(&cli->sync_fl);
    if (cli->stg_ret) {
        bs_mem_host_free(NULL, cli->stg_ret);
        cli->stg_ret = NULL;
    }
    if (cli->stg_pins) {
        bs_mem_host_free(NULL, cli->stg_pins);
        cli->stg_pins = NULL;
    }
    cli->stg_ret_cap = 0u;
    cli->stg_pin_cap = 0u;
}

static bs_vk_client_t *cli_init_from_transport(void *t_ctx, const bs_vk_transport_ops_t *ops) {
    if (!t_ctx || !ops || !ops->dispatch) {
        if (ops && ops->close && t_ctx) ops->close(t_ctx);
        return NULL;
    }

    bs_ingress_uma_info_t ui;
    (void)bs_mem_zero(NULL, &ui, sizeof(ui));
    if (ops->dispatch(t_ctx, BS_INGRESS_OP_CORE_GET_UMA, &ui) != BS_INGRESS_OK ||
        ui.out_base_ptr == 0ull || ui.out_byte_size < 4u * 1024u * 1024u) {
        if (ops->close) ops->close(t_ctx);
        return NULL;
    }

    bs_ingress_patron_bind_t vkb;
    (void)bs_mem_zero(NULL, &vkb, sizeof(vkb));
    (void)bs_mem_copy(NULL, vkb.cap_name, sizeof(vkb.cap_name),
                      VK_RPC_CAP_NAME, sizeof(VK_RPC_CAP_NAME));
    if (ops->dispatch(t_ctx, BS_INGRESS_OP_PATRON_BIND, &vkb) != BS_INGRESS_OK ||
        vkb.out_channel_id == 0u) {
        if (ops->close) ops->close(t_ctx);
        return NULL;
    }

    bs_vk_client_t *cli = (bs_vk_client_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*cli));
    if (!cli) {
        if (ops->close) ops->close(t_ctx);
        return NULL;
    }
    cli->ref_cnt       = 1u;
    cli->t_ops         = *ops;
    cli->t_ctx         = t_ctx;
    cli->vk_channel_id = vkb.out_channel_id;
    cli->uma_base      = (uint8_t *)(uintptr_t)ui.out_base_ptr;
    cli->uma_bytes     = ui.out_byte_size;
    bs_vk_rmutex_init(&cli->uma_mtx);
    bs_vk_rmutex_init(&cli->port_mtx);

    /* Partition UMA pool: 10% persistent, 10% OOO sync-pinned scratch,
     * 40% GPU staging ring, 40% fixed-size command chunks. */
    uint32_t pers_sz = 0u, sync_sz = 0u, stg_sz = 0u;
    (void)align_up_u32_checked((cli->uma_bytes / 100u) * 10u, 4096u, &pers_sz);
    (void)align_up_u32_checked((cli->uma_bytes / 100u) * 10u, 4096u, &sync_sz);
    (void)align_up_u32_checked((cli->uma_bytes / 100u) * 40u, 4096u, &stg_sz);
    uint32_t used_sz = pers_sz + sync_sz + stg_sz;
    uint32_t rem_sz  = (cli->uma_bytes > used_sz) ? (cli->uma_bytes - used_sz) : 0u;

    cli->stg_ret  = (bs_stg_ret_entry_t *)bs_mem_host_calloc(
        NULL, BS_CLI_STG_RET_INIT_CAP, sizeof(bs_stg_ret_entry_t));
    cli->stg_pins = (uint64_t *)bs_mem_host_calloc(
        NULL, BS_CLI_STG_PIN_INIT_CAP, sizeof(uint64_t));
    if (!cli->stg_ret || !cli->stg_pins ||
        !cli_fl_init(&cli->pers_fl, 0u, pers_sz) ||
        !cli_fl_init(&cli->sync_fl, pers_sz, sync_sz)) {
        cli_free_pools(cli);
        bs_vk_rmutex_destroy(&cli->port_mtx);
        bs_vk_rmutex_destroy(&cli->uma_mtx);
        bs_mem_host_free(NULL, cli);
        if (ops->close) ops->close(t_ctx);
        return NULL;
    }
    cli->stg_ret_cap = BS_CLI_STG_RET_INIT_CAP;
    cli->stg_pin_cap = BS_CLI_STG_PIN_INIT_CAP;
    cli->stg_base    = pers_sz + sync_sz;
    cli->stg_size    = stg_sz;

    /* Use 256 KiB chunks so 256 MiB UMA pools yield ~408 chunks (up to BS_CLI_MAX_CHUNKS=512). */
    uint32_t chunk_cap = 256u * 1024u;
    uint32_t n_chunks = rem_sz / chunk_cap;
    if (n_chunks > BS_CLI_MAX_CHUNKS) n_chunks = BS_CLI_MAX_CHUNKS;
    cli->chunk_cap_bytes = chunk_cap;
    cli->chunk_count     = n_chunks;
    for (uint32_t i = 0u; i < n_chunks; i++) {
        cli->chunks[i].pool_offset = used_sz + i * chunk_cap;
        cli->chunks[i].capacity    = chunk_cap;
        cli->chunks[i].state       = 0u;
    }
    return cli;
}

bs_vk_client_t *bs_vk_client_create_with_transport(const bs_vk_client_cfg_t *cfg,
                                                   const bs_vk_transport_ops_t *ops) {
    if (!ops || !ops->open || !ops->dispatch || !ops->close) return NULL;
    bs_vk_client_cfg_t c;
    if (cfg) c = *cfg;
    else (void)bs_mem_zero(NULL, &c, sizeof(c));

    int is_32bit_guest = bs_vk_os_needs_guest_uma_backing();
    uint32_t uma_mb = c.uma_mb ? c.uma_mb : (is_32bit_guest ? 64u : 256u);
    uint32_t max_mb = is_32bit_guest ? 256u : 1024u;
    if (uma_mb < 32u) uma_mb = 32u;
    if (uma_mb > max_mb) uma_mb = max_mb;

    void *t_ctx = ops->open(&c, uma_mb * 1024u * 1024u);
    if (!t_ctx) return NULL;
    return cli_init_from_transport(t_ctx, ops);
}

bs_vk_client_t *bs_vk_client_create_borrowed(void *borrowed_t_ctx,
                                             const bs_vk_transport_ops_t *ops) {
    return cli_init_from_transport(borrowed_t_ctx, ops);
}

bs_vk_client_t *bs_vk_client_create(const bs_vk_client_cfg_t *cfg) {
    return bs_vk_client_create_with_transport(cfg, bs_vk_transport_default_ops());
}

void bs_vk_client_retain(bs_vk_client_t *cli) {
    if (!cli) return;
    (void)__atomic_fetch_add(&cli->ref_cnt, 1u, __ATOMIC_RELAXED);
}

void bs_vk_client_note_forge_seq(bs_vk_client_t *cli, uint64_t seq) {
    if (!cli || seq == 0ull) return;
    uint64_t cur = __atomic_load_n(&cli->last_forge_seq, __ATOMIC_ACQUIRE);
    while (seq > cur) {
        if (__atomic_compare_exchange_n(&cli->last_forge_seq, &cur, seq, 1,
                                        __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
            break;
        }
    }
}

uint64_t bs_vk_client_last_forge_seq(const bs_vk_client_t *cli) {
    return cli ? __atomic_load_n(&cli->last_forge_seq, __ATOMIC_ACQUIRE) : 0ull;
}

void bs_vk_client_destroy(bs_vk_client_t *cli) {
    if (!cli) return;
    if (__atomic_sub_fetch(&cli->ref_cnt, 1u, __ATOMIC_ACQ_REL) != 0u) return;
    __atomic_store_n(&cli->uma_base, NULL, __ATOMIC_RELEASE);
    void *t_ctx = __atomic_exchange_n(&cli->t_ctx, NULL, __ATOMIC_ACQ_REL);
    if (cli->t_ops.close && t_ctx) cli->t_ops.close(t_ctx);
    cli->uma_bytes = 0u;
    cli_free_pools(cli);
    bs_vk_rmutex_destroy(&cli->port_mtx);
    bs_vk_rmutex_destroy(&cli->uma_mtx);
    bs_mem_host_free(NULL, cli);
}

void bs_vk_client_shutdown_for_exit(bs_vk_client_t *cli) {
    if (!cli) return;
    __atomic_store_n(&cli->uma_base, NULL, __ATOMIC_RELEASE);
    void *t_ctx = __atomic_exchange_n(&cli->t_ctx, NULL, __ATOMIC_ACQ_REL);
    if (!t_ctx) return;
    if (cli->t_ops.shutdown_for_exit) {
        cli->t_ops.shutdown_for_exit(t_ctx);
    } else if (cli->t_ops.close) {
        cli->t_ops.close(t_ctx);
    }
    cli->uma_bytes = 0u;
}

static void *cli_load_tctx(const bs_vk_client_t *cli) {
    return (cli && cli->t_ops.dispatch) ? __atomic_load_n(&cli->t_ctx, __ATOMIC_ACQUIRE) : NULL;
}

static uint8_t *cli_load_uma(const bs_vk_client_t *cli) {
    return cli ? __atomic_load_n(&cli->uma_base, __ATOMIC_ACQUIRE) : NULL;
}

static int cli_vk_call(bs_vk_client_t *cli, uint32_t sub_op,
                       const void *in_body, uint32_t in_len,
                       void *out_reply, uint32_t out_cap, uint32_t *out_len,
                       uint32_t ptr_mask) {
    void *t_ctx = cli_load_tctx(cli);
    if (!t_ctx || cli->vk_channel_id == 0u) return BS_VK_CLI_ERR_INVALID;
    bs_ingress_patron_call_t c;
    (void)bs_mem_zero(NULL, &c, sizeof(c));
    c.channel_id = cli->vk_channel_id;
    c.sub_op     = sub_op;
    c.in_ptr     = (uint64_t)(uintptr_t)in_body;
    c.in_len     = in_len;
    c.out_ptr    = (uint64_t)(uintptr_t)out_reply;
    c.out_cap    = out_cap;
    c.ptr_mask   = ptr_mask;
    int rc = cli->t_ops.dispatch(t_ctx, BS_INGRESS_OP_PATRON_CALL, &c);
    if (out_len) *out_len = c.out_len;
    return (rc == BS_INGRESS_OK) ? BS_VK_CLI_OK : BS_VK_CLI_ERR_FAILED;
}

int bs_vk_client_exec(bs_vk_client_t *cli, uint32_t vk_kind,
                      const void *in_body, uint32_t in_len,
                      void *out_reply, uint32_t out_cap, uint32_t *out_len) {
    uint32_t ptr_mask = 0u;
    if (vk_kind == VK_KIND_MEM_CTRL && in_body && in_len >= (uint32_t)sizeof(vk_mem_ctrl_pkt_t)) {
        vk_mem_ctrl_pkt_t mc;
        (void)bs_mem_copy(NULL, &mc, sizeof(mc), in_body, sizeof(mc));
        if (mc.op == VK_MEM_CTRL_CREATE_SHARED && mc.host_ptr != 0ull) {
            ptr_mask = BS_INGRESS_PTR_MASK_IN((uint32_t)(offsetof(vk_mem_ctrl_pkt_t, host_ptr) / 8u));
        }
    }
    return cli_vk_call(cli, vk_kind, in_body, in_len, out_reply, out_cap, out_len, ptr_mask);
}

int bs_vk_client_send_pkt(bs_vk_client_t *cli, uint32_t vk_kind,
                          const void *pkt, uint32_t len) {
    if (!cli || vk_kind == 0u || (!pkt && len > 0u)) return BS_VK_CLI_ERR_INVALID;
    bs_vk_rmutex_lock(&cli->port_mtx);
    int rc = bs_vk_client_exec(cli, vk_kind, pkt, len, NULL, 0u, NULL);
    bs_vk_rmutex_unlock(&cli->port_mtx);
    return rc;
}

int bs_vk_client_send_pkt_batch(bs_vk_client_t *cli, uint32_t vk_kind,
                                const void *pkts, uint32_t elem_bytes, uint32_t count) {
    if (!cli || vk_kind == 0u || (!pkts && count > 0u) || elem_bytes == 0u) return BS_VK_CLI_ERR_INVALID;
    bs_vk_rmutex_lock(&cli->port_mtx);
    int rc = BS_VK_CLI_OK;
    const uint8_t *base = (const uint8_t *)pkts;
    for (uint32_t i = 0u; i < count; i++) {
        rc = bs_vk_client_exec(cli, vk_kind, base + (size_t)i * elem_bytes, elem_bytes, NULL, 0u, NULL);
        if (rc != BS_VK_CLI_OK) break;
    }
    bs_vk_rmutex_unlock(&cli->port_mtx);
    return rc;
}

void bs_vk_client_send_destroy_res(bs_vk_client_t *cli, uint32_t slot_kind,
                                   uint32_t slot, uint32_t gen) {
    if (!cli || slot == 0u) return;
    vk_destroy_res_pkt_t dp;
    (void)bs_mem_zero(NULL, &dp, sizeof(dp));
    dp.slot_kind = slot_kind;
    dp.slot      = slot;
    dp.gen       = gen;
    (void)bs_vk_client_send_pkt(cli, VK_KIND_DESTROY_RES, &dp, (uint32_t)sizeof(dp));
}

void *bs_vk_client_map_mem_uma(bs_vk_client_t *cli, uint32_t mem_id, uint64_t *out_byte_size) {
    if (out_byte_size) *out_byte_size = 0ull;
    if (!cli || !cli->t_ops.dispatch || mem_id == 0u) return NULL;
    vk_rpc_map_uma_out_t out;
    (void)bs_mem_zero(NULL, &out, sizeof(out));
    uint32_t out_l = 0u;
    if (cli_vk_call(cli, VK_RPC_OP_MAP_MEM_UMA, &mem_id, (uint32_t)sizeof(mem_id),
                    &out, (uint32_t)sizeof(out), &out_l, BS_INGRESS_PTR_MASK_OUT(0u)) != BS_VK_CLI_OK ||
        out_l < (uint32_t)sizeof(out) || !out.host_ptr) {
        return NULL;
    }
    if (out_byte_size) *out_byte_size = out.byte_size;
    return (void *)(uintptr_t)out.host_ptr;
}

void *bs_vk_client_map_buf_uma(bs_vk_client_t *cli, uint32_t vbuf_id, uint64_t *out_byte_size) {
    if (out_byte_size) *out_byte_size = 0ull;
    if (!cli || !cli->t_ops.dispatch || vbuf_id == 0u) return NULL;
    vk_rpc_map_uma_out_t out;
    (void)bs_mem_zero(NULL, &out, sizeof(out));
    uint32_t out_l = 0u;
    if (cli_vk_call(cli, VK_RPC_OP_MAP_BUF_UMA, &vbuf_id, (uint32_t)sizeof(vbuf_id),
                    &out, (uint32_t)sizeof(out), &out_l, BS_INGRESS_PTR_MASK_OUT(0u)) != BS_VK_CLI_OK ||
        out_l < (uint32_t)sizeof(out) || !out.host_ptr) {
        return NULL;
    }
    if (out_byte_size) *out_byte_size = out.byte_size;
    return (void *)(uintptr_t)out.host_ptr;
}

uint32_t bs_vk_client_rec_create(bs_vk_client_t *cli) {
    if (!cli || !cli->t_ops.dispatch) return 0u;
    uint32_t handle = 0u, out_l = 0u;
    if (cli_vk_call(cli, VK_RPC_OP_REC_CREATE, NULL, 0u,
                    &handle, (uint32_t)sizeof(handle), &out_l, 0u) != BS_VK_CLI_OK ||
        out_l < (uint32_t)sizeof(handle)) {
        return 0u;
    }
    return handle;
}

void bs_vk_client_rec_destroy(bs_vk_client_t *cli, uint32_t rec_handle) {
    if (!cli || !cli->t_ops.dispatch || rec_handle == 0u) return;
    (void)cli_vk_call(cli, VK_RPC_OP_REC_DESTROY, &rec_handle, (uint32_t)sizeof(rec_handle),
                      NULL, 0u, NULL, 0u);
}

int bs_vk_client_exec_parallel(bs_vk_client_t *cli, uint32_t rec_handle,
                               const void *cmd_bytes, uint32_t cmd_len) {
    if (!cli || !cli->t_ops.dispatch || rec_handle == 0u || !cmd_bytes || cmd_len == 0u) {
        return BS_VK_CLI_ERR_INVALID;
    }
    vk_rpc_exec_parallel_in_t a = { (uint64_t)(uintptr_t)cmd_bytes, rec_handle, cmd_len };
    return cli_vk_call(cli, VK_RPC_OP_EXEC_PARALLEL, &a, (uint32_t)sizeof(a),
                       NULL, 0u, NULL, BS_INGRESS_PTR_MASK_IN(0u));
}

int bs_vk_client_commit_parallel(bs_vk_client_t *cli, const uint32_t *rec_handles,
                                 uint32_t rec_count, uint64_t frame_n) {
    if (!cli || !cli->t_ops.dispatch || !rec_handles || rec_count == 0u || rec_count > VK_RPC_MAX_PAR_RECS) {
        return BS_VK_CLI_ERR_INVALID;
    }
    vk_rpc_commit_parallel_in_t a;
    (void)bs_mem_zero(NULL, &a, sizeof(a));
    a.rec_count = rec_count;
    a.frame_n   = frame_n;
    (void)bs_mem_copy(NULL, a.rec_handles, sizeof(a.rec_handles), rec_handles, (uint64_t)rec_count * sizeof(uint32_t));
    return cli_vk_call(cli, VK_RPC_OP_COMMIT_PARALLEL, &a, (uint32_t)sizeof(a),
                       NULL, 0u, NULL, 0u);
}

uint64_t bs_vk_client_done_frame(const bs_vk_client_t *cli) {
    void *t_ctx = cli_load_tctx(cli);
    if (!t_ctx) return 0ull;
    bs_ingress_frame_arg_t a = { 0ull, 0u, 0u };
    if (cli->t_ops.dispatch(t_ctx, BS_INGRESS_OP_CORE_DONE_FRAME, &a) != BS_INGRESS_OK) return 0ull;
    return a.frame_n;
}

int bs_vk_client_wait_frame_ex(bs_vk_client_t *cli, uint64_t target_frame_n,
                               uint32_t timeout_ms, uint32_t *out_flags) {
    if (out_flags) *out_flags = 0u;
    void *t_ctx = cli_load_tctx(cli);
    if (!t_ctx) return BS_VK_CLI_ERR_INVALID;
    bs_ingress_frame_arg_t a = { target_frame_n, timeout_ms, 0u };
    int rc = cli->t_ops.dispatch(t_ctx, BS_INGRESS_OP_CORE_WAIT_FRAME, &a);
    if (out_flags) *out_flags = a.reserved;
    return (rc == BS_INGRESS_OK) ? BS_VK_CLI_OK : BS_VK_CLI_ERR_FAILED;
}

int bs_vk_client_wait_frame(bs_vk_client_t *cli, uint64_t target_frame_n, uint32_t timeout_ms) {
    return bs_vk_client_wait_frame_ex(cli, target_frame_n, timeout_ms, NULL);
}

int bs_vk_client_wait_idle(bs_vk_client_t *cli, uint32_t timeout_ms) {
    void *t_ctx = cli_load_tctx(cli);
    if (!t_ctx) return BS_VK_CLI_ERR_INVALID;
    bs_ingress_wait_idle_t a = { timeout_ms };
    return (cli->t_ops.dispatch(t_ctx, BS_INGRESS_OP_CORE_WAIT_IDLE, &a) == BS_INGRESS_OK)
               ? BS_VK_CLI_OK : BS_VK_CLI_ERR_FAILED;
}

void bs_vk_client_disp_surface(bs_vk_client_t *cli, uint32_t hwnd, uint32_t facts) {
    void *t_ctx = cli_load_tctx(cli);
    if (!t_ctx) return;
    bs_ingress_disp_surface_t a = { hwnd, facts };
    (void)cli->t_ops.dispatch(t_ctx, BS_INGRESS_OP_DISP_SURFACE, &a);
}

int bs_vk_client_disp_attach_layer(bs_vk_client_t *cli, uint64_t metal_layer_ptr,
                                   uint32_t disable_vsync, uint32_t flags,
                                   uint32_t *out_w, uint32_t *out_h) {
    void *t_ctx = cli_load_tctx(cli);
    if (!t_ctx) return BS_VK_CLI_ERR_INVALID;
    bs_ingress_disp_attach_layer_t a = { metal_layer_ptr, disable_vsync, flags, 0u, 0u };
    int rc = cli->t_ops.dispatch(t_ctx, BS_INGRESS_OP_DISP_ATTACH_LAYER, &a);
    if (out_w) *out_w = a.out_width;
    if (out_h) *out_h = a.out_height;
    return (rc == BS_INGRESS_OK) ? BS_VK_CLI_OK : BS_VK_CLI_ERR_FAILED;
}

void bs_vk_client_disp_swapchain(bs_vk_client_t *cli, uint32_t width, uint32_t height) {
    void *t_ctx = cli_load_tctx(cli);
    if (!t_ctx) return;
    bs_ingress_disp_swapchain_t a = { width, height };
    (void)cli->t_ops.dispatch(t_ctx, BS_INGRESS_OP_DISP_SWAPCHAIN, &a);
}

void bs_vk_client_disp_present(bs_vk_client_t *cli, uint32_t sdl_relative) {
    void *t_ctx = cli_load_tctx(cli);
    if (!t_ctx) return;
    bs_ingress_disp_present_t a = { sdl_relative, 0u };
    (void)cli->t_ops.dispatch(t_ctx, BS_INGRESS_OP_DISP_PRESENT, &a);
}

uint32_t bs_vk_client_disp_drain(bs_vk_client_t *cli, struct bs_display_cmd *out_cmds, uint32_t max_cmds) {
    void *t_ctx = cli_load_tctx(cli);
    if (!t_ctx || !out_cmds || max_cmds == 0u) return 0u;
    bs_ingress_disp_drain_t a;
    a.out_cmds_ptr = (uint64_t)(uintptr_t)out_cmds;
    a.max_cmds     = max_cmds;
    a.out_count    = 0u;
    if (cli->t_ops.dispatch(t_ctx, BS_INGRESS_OP_DISP_DRAIN_CMDS, &a) != BS_INGRESS_OK) return 0u;
    return a.out_count;
}

int bs_vk_client_disp_wait(bs_vk_client_t *cli, struct bs_display_cmd *out_cmds,
                           uint32_t max_cmds, uint32_t timeout_ms) {
    void *t_ctx = cli_load_tctx(cli);
    if (!t_ctx || !out_cmds || max_cmds == 0u) return BS_VK_CLI_ERR_INVALID;
    bs_ingress_disp_wait_t a;
    a.out_cmds_ptr = (uint64_t)(uintptr_t)out_cmds;
    a.max_cmds     = max_cmds;
    a.timeout_ms   = timeout_ms;
    a.out_count    = 0u;
    a.reserved     = 0u;
    if (cli->t_ops.dispatch(t_ctx, BS_INGRESS_OP_DISP_WAIT_CMDS, &a) != BS_INGRESS_OK) {
        return BS_VK_CLI_ERR_FAILED;
    }
    return (int)a.out_count;
}

void bs_vk_client_disp_wake(bs_vk_client_t *cli) {
    void *t_ctx = cli_load_tctx(cli);
    if (!t_ctx) return;
    (void)cli->t_ops.dispatch(t_ctx, BS_INGRESS_OP_DISP_WAKE, NULL);
}

static void cli_emit_staging_oom(bs_vk_client_t *cli, uint32_t bytes, uint32_t reason_code) {
    if (!cli) return;
    vk_nibbler_event_pkt_t np;
    (void)bs_mem_zero(NULL, &np, sizeof(np));
    np.code     = VK_FE_NIB_VK_ERROR;
    np.op_id    = VK_FE_OP_STAGING_ALLOC;
    np.slot     = bytes;
    np.gen      = reason_code;
    np.detail_u = BS_CLI_VK_ERR_OOM_HOST;
    (void)bs_vk_client_send_pkt(cli, VK_KIND_NIBBLER_EVENT, &np, (uint32_t)sizeof(np));
}

static int cli_has_gpu_pending_retire_locked(const bs_vk_client_t *cli) {
    for (uint32_t k = 0u; k < cli->stg_ret_cnt; k++) {
        uint32_t idx = (cli->stg_ret_head + k) % cli->stg_ret_cap;
        if (cli->stg_ret[idx].retire_frame > 0ull) return 1;
    }
    return cli->sync_fl.retired_cnt > 0u ? 1 : 0;
}

static void *cli_alloc_staging_ring_locked(bs_vk_client_t *cli, uint32_t bytes, uint32_t asz,
                                           uint32_t align, uint64_t retire_frame,
                                           bs_vk_bulk_ref_t *out_ref, uint64_t *out_pin,
                                           uint32_t *out_fail_reason) {
    uint32_t tail_a = 0u;
    if (!align_up_u32_checked(cli->stg_tail, align, &tail_a)) {
        *out_fail_reason = 2u;
        return NULL;
    }
    int      wrap     = (tail_a > cli->stg_size || asz > cli->stg_size - tail_a);
    uint32_t wrap_pad = wrap ? (cli->stg_size - cli->stg_tail) : (tail_a - cli->stg_tail);
    uint32_t off      = wrap ? 0u : tail_a;
    if (wrap_pad > cli->stg_size || asz > cli->stg_size - wrap_pad) {
        *out_fail_reason = 2u;
        return NULL;
    }
    uint32_t need = wrap_pad + asz;
    if (need > cli->stg_size - cli->stg_used) {
        *out_fail_reason = 2u; /* ring bytes full */
        return NULL;
    }
    int can_coalesce = 0;
    uint32_t prev_idx = 0u;
    if (!out_pin && cli->stg_ret_cnt > 0u) {
        prev_idx = (cli->stg_ret_tail + cli->stg_ret_cap - 1u) % cli->stg_ret_cap;
        uint64_t min_pin = cli_min_stg_pin_locked(cli);
        if (cli->stg_ret[prev_idx].retire_frame == retire_frame &&
            cli->stg_ret[prev_idx].seq < min_pin) {
            can_coalesce = 1;
        }
    }
    if (out_pin && cli->stg_pin_cnt >= cli->stg_pin_cap && !cli_stg_pin_grow_locked(cli)) {
        *out_fail_reason = 3u; /* pin table cap exhausted */
        return NULL;
    }
    if (!can_coalesce && cli->stg_ret_cnt >= cli->stg_ret_cap && !cli_stg_ret_grow_locked(cli)) {
        *out_fail_reason = 4u; /* retire ring cap exhausted */
        return NULL;
    }
    uint32_t end_off = off + asz;
    cli->stg_tail = end_off;
    cli->stg_used += need;
    if (can_coalesce) {
        cli->stg_ret[prev_idx].end_off = end_off;
        cli->stg_ret[prev_idx].bytes  += need;
    } else {
        uint64_t seq = ++cli->stg_seq_next;
        cli->stg_ret[cli->stg_ret_tail].end_off      = end_off;
        cli->stg_ret[cli->stg_ret_tail].bytes        = need;
        cli->stg_ret[cli->stg_ret_tail].retire_frame = retire_frame;
        cli->stg_ret[cli->stg_ret_tail].seq          = seq;
        cli->stg_ret_tail = (cli->stg_ret_tail + 1u) % cli->stg_ret_cap;
        cli->stg_ret_cnt++;
        if (out_pin) {
            cli->stg_pins[cli->stg_pin_cnt++] = seq;
            *out_pin = seq;
        }
    }
    uint8_t *uma = cli_load_uma(cli);
    if (!uma) { *out_fail_reason = 2u; return NULL; }
    uint32_t pool_off  = cli->stg_base + off;
    out_ref->region_id = 0u;
    out_ref->offset    = pool_off;
    out_ref->length    = bytes;
    out_ref->flags     = 0u;
    return uma + pool_off;
}

static void *cli_alloc_staging_impl(bs_vk_client_t *cli, uint32_t bytes, uint32_t align,
                                    uint64_t retire_frame, bs_vk_bulk_ref_t *out_ref,
                                    uint64_t *out_pin) {
    if (out_pin) *out_pin = 0ull;
    uint8_t *uma = cli_load_uma(cli);
    if (!uma || bytes == 0u || !out_ref) return NULL;
    if (align < 16u) align = 16u;
    uint32_t asz = 0u;
    if ((align & (align - 1u)) != 0u || !align_up_u32_checked(bytes, 16u, &asz)) {
        cli_emit_staging_oom(cli, bytes, 1u);
        return NULL;
    }
    if (asz > cli->stg_size && (!out_pin || retire_frame != 0ull || asz > cli->sync_fl.size)) {
        cli_emit_staging_oom(cli, bytes, 1u);
        return NULL;
    }

    uint32_t fail_reason = 2u;
    int unrecoverable = 0;
    bs_vk_rmutex_lock(&cli->uma_mtx);
    for (int pass = 0; pass < 2; pass++) {
        if (out_pin && retire_frame == 0ull) {
            uint32_t pool_off = 0u, node_idx = 0u;
            if (cli_fl_alloc(&cli->sync_fl, bytes, align, &pool_off, &node_idx)) {
                out_ref->region_id = 0u;
                out_ref->offset    = pool_off;
                out_ref->length    = bytes;
                out_ref->flags     = 0u;
                *out_pin           = BS_CLI_STG_SYNC_PIN_BIT | ((uint64_t)node_idx + 1ull);
                bs_vk_rmutex_unlock(&cli->uma_mtx);
                return uma + pool_off;
            }
        }
        if (asz <= cli->stg_size) {
            void *ptr = cli_alloc_staging_ring_locked(
                cli, bytes, asz, align, retire_frame, out_ref, out_pin, &fail_reason);
            if (ptr) {
                bs_vk_rmutex_unlock(&cli->uma_mtx);
                return ptr;
            }
        }
        if (pass == 0) {
            bs_vk_rmutex_unlock(&cli->uma_mtx);
            uint64_t dw = bs_vk_client_done_frame(cli);
            bs_vk_rmutex_lock(&cli->uma_mtx);
            cli_retire_locked(cli, dw);
        }
    }
    unrecoverable = (fail_reason >= 3u) || !cli_has_gpu_pending_retire_locked(cli);
    bs_vk_rmutex_unlock(&cli->uma_mtx);
    if (unrecoverable) cli_emit_staging_oom(cli, bytes, fail_reason);
    return NULL;
}

void *bs_vk_client_alloc_staging(bs_vk_client_t *cli, uint32_t bytes, uint32_t align,
                                 uint64_t retire_frame, bs_vk_bulk_ref_t *out_ref) {
    return cli_alloc_staging_impl(cli, bytes, align, retire_frame, out_ref, NULL);
}

void *bs_vk_client_alloc_staging_pinned(bs_vk_client_t *cli, uint32_t bytes, uint32_t align,
                                        uint64_t retire_frame, bs_vk_bulk_ref_t *out_ref,
                                        uint64_t *out_pin) {
    return cli_alloc_staging_impl(cli, bytes, align, retire_frame, out_ref, out_pin);
}

void bs_vk_client_unpin_staging_at(bs_vk_client_t *cli, uint64_t pin, uint64_t min_retire_frame) {
    if (!cli || pin == 0ull) return;
    bs_vk_rmutex_lock(&cli->uma_mtx);
    if ((pin & BS_CLI_STG_SYNC_PIN_BIT) != 0ull) {
        uint64_t raw = pin & ~BS_CLI_STG_SYNC_PIN_BIT;
        if (raw > 0ull) {
            uint32_t idx = (uint32_t)(raw - 1ull);
            if (min_retire_frame == 0ull) cli_fl_free_idx(&cli->sync_fl, idx);
            else                          cli_fl_retire_idx(&cli->sync_fl, idx, min_retire_frame);
        }
        bs_vk_rmutex_unlock(&cli->uma_mtx);
        return;
    }
    if (min_retire_frame > 0ull) {
        for (uint32_t k = 0u; k < cli->stg_ret_cnt; k++) {
            uint32_t idx = (cli->stg_ret_head + k) % cli->stg_ret_cap;
            if (cli->stg_ret[idx].seq == pin) {
                if (min_retire_frame > cli->stg_ret[idx].retire_frame) {
                    cli->stg_ret[idx].retire_frame = min_retire_frame;
                }
                break;
            }
        }
    }
    for (uint32_t i = 0u; i < cli->stg_pin_cnt; i++) {
        if (cli->stg_pins[i] == pin) {
            cli->stg_pins[i] = cli->stg_pins[--cli->stg_pin_cnt];
            break;
        }
    }
    /* Immediately reclaim retire_frame==0 ring-fallback slices once unpinned. */
    cli_retire_locked(cli, 0ull);
    bs_vk_rmutex_unlock(&cli->uma_mtx);
}

void bs_vk_client_unpin_staging(bs_vk_client_t *cli, uint64_t pin) {
    bs_vk_client_unpin_staging_at(cli, pin, 0ull);
}

void *bs_vk_client_alloc_persistent(bs_vk_client_t *cli, uint32_t bytes, uint32_t align,
                                    bs_vk_bulk_ref_t *out_ref) {
    uint8_t *uma = cli_load_uma(cli);
    if (!uma || bytes == 0u || !out_ref) return NULL;
    if (align < 16u) align = 16u;
    if ((align & (align - 1u)) != 0u) return NULL;

    bs_vk_rmutex_lock(&cli->uma_mtx);
    for (int pass = 0; pass < 2; pass++) {
        uint32_t pool_off = 0u;
        if (cli_fl_alloc(&cli->pers_fl, bytes, align, &pool_off, NULL)) {
            out_ref->region_id = 0u;
            out_ref->offset    = pool_off;
            out_ref->length    = bytes;
            out_ref->flags     = 0u;
            bs_vk_rmutex_unlock(&cli->uma_mtx);
            return uma + pool_off;
        }
        if (pass == 0) {
            bs_vk_rmutex_unlock(&cli->uma_mtx);
            uint64_t dw = bs_vk_client_done_frame(cli);
            bs_vk_rmutex_lock(&cli->uma_mtx);
            cli_retire_locked(cli, dw);
        }
    }
    bs_vk_rmutex_unlock(&cli->uma_mtx);
    return NULL;
}

void bs_vk_client_retire_persistent(bs_vk_client_t *cli, const bs_vk_bulk_ref_t *ref,
                                    uint64_t retire_frame) {
    if (!cli || !ref || ref->length == 0u) return;
    bs_vk_rmutex_lock(&cli->uma_mtx);
    cli_fl_retire_by_offset(&cli->pers_fl, ref->offset, retire_frame);
    bs_vk_rmutex_unlock(&cli->uma_mtx);
}

int bs_vk_client_acquire_chunk(bs_vk_client_t *cli, bs_vk_uma_chunk_t *out_chunk) {
    uint8_t *uma = cli_load_uma(cli);
    if (!uma || !out_chunk) return BS_VK_CLI_ERR_INVALID;
    bs_vk_rmutex_lock(&cli->uma_mtx);
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t i = 0u; i < cli->chunk_count; i++) {
            if (cli->chunks[i].state == 0u) {
                cli->chunks[i].state = 1u;
                out_chunk->base        = uma + cli->chunks[i].pool_offset;
                out_chunk->pool_offset = cli->chunks[i].pool_offset;
                out_chunk->capacity    = cli->chunks[i].capacity;
                out_chunk->cursor      = 0u;
                out_chunk->chunk_id    = i;
                bs_vk_rmutex_unlock(&cli->uma_mtx);
                return BS_VK_CLI_OK;
            }
        }
        if (pass == 0) {
            bs_vk_rmutex_unlock(&cli->uma_mtx);
            uint64_t dw = bs_vk_client_done_frame(cli);
            bs_vk_rmutex_lock(&cli->uma_mtx);
            cli_retire_locked(cli, dw);
        }
    }
    bs_vk_rmutex_unlock(&cli->uma_mtx);
    return BS_VK_CLI_ERR_NOMEM;
}

void bs_vk_client_retire_chunk(bs_vk_client_t *cli, const bs_vk_uma_chunk_t *chunk,
                               uint64_t retire_frame) {
    if (!cli || !chunk || chunk->chunk_id >= cli->chunk_count) return;
    bs_vk_rmutex_lock(&cli->uma_mtx);
    bs_chunk_slot_t *slot = &cli->chunks[chunk->chunk_id];
    if (slot->state == 1u) {
        cli->retired_chunks++;
        slot->state        = 2u;
        slot->retire_frame = retire_frame;
    } else if (slot->state == 2u && retire_frame > slot->retire_frame) {
        slot->retire_frame = retire_frame;
    }
    bs_vk_rmutex_unlock(&cli->uma_mtx);
}

void bs_vk_client_retire_up_to(bs_vk_client_t *cli, uint64_t done_frame) {
    if (!cli) return;
    bs_vk_rmutex_lock(&cli->uma_mtx);
    cli_retire_locked(cli, done_frame);
    bs_vk_rmutex_unlock(&cli->uma_mtx);
}

void bs_vk_client_get_uma_stats(bs_vk_client_t *cli, bs_vk_uma_stats_t *out_stats) {
    if (!out_stats) return;
    (void)bs_mem_zero(NULL, out_stats, sizeof(*out_stats));
    if (!cli) return;
    bs_vk_rmutex_lock(&cli->uma_mtx);
    out_stats->total_chunks = cli->chunk_count;
    for (uint32_t i = 0u; i < cli->chunk_count; i++) {
        if (cli->chunks[i].state == 0u) out_stats->free_chunks++;
        else if (cli->chunks[i].state == 2u) out_stats->retired_chunks_pending++;
    }
    out_stats->staging_bytes_used     = cli->stg_used + cli->sync_fl.used;
    out_stats->staging_bytes_total    = cli->stg_size + cli->sync_fl.size;
    out_stats->persistent_bytes_used  = cli->pers_fl.used;
    out_stats->persistent_bytes_total = cli->pers_fl.size;
    bs_vk_rmutex_unlock(&cli->uma_mtx);
}

uint32_t bs_vk_client_uma_bytes(const bs_vk_client_t *cli) {
    return cli ? cli->uma_bytes : 0u;
}
