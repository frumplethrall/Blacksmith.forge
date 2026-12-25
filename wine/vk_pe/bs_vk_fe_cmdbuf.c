/*
 * Blacksmith/wine/vk_pe/bs_vk_fe_cmdbuf.c
 * Standalone Vulkan 1.4 Command Pool, Lock-Free UMA Command Buffer, Parallel
 * Metal 4 Recording, and vkCmd* Recording translation unit.
 *
 * Owns private vk_cmdbuf_obj_t (VK_LOADER_DATA at offset 0).
 * Communicates with lower frontend layers strictly through opaque bs_vk_fe_*.h.
 */
#include <stdbool.h>
#include <stddef.h>
#include <vulkan/vk_icd.h>

#include "bs_vk_fe_core.h"
#include "bs_vk_fe_resources.h"
#include "bs_vk_fe_desc.h"
#include "bs_vk_fe_pipeline.h"
#include "bs_vk_fe_cmdbuf.h"
#include "bs_vk_os.h"
#include "bs_vk_wsi.h"

#include <stdint.h>
#include <stdlib.h>
#include "bs_bellows_mem_ops.h"
#include <string.h>

#define VK_TRACE(...)      bs_vk_wsi_tracef(__VA_ARGS__)
#define VK_CMD_MAX_PKT_SZ  65528u
#define VK_CMDPOOL_MAGIC   0x43504F4Cu

typedef struct vk_cmdpool_obj vk_cmdpool_obj_t;

typedef struct vk_cmdbuf_obj {
    VK_LOADER_DATA     loader_data;
    VkDevice           dev;
    bs_vk_uma_chunk_t *chunks;
    uint32_t           chunk_count;
    uint32_t           chunk_cap;
    bs_vk_uma_chunk_t  chunks_inline[16];
    uint32_t           cb_id;
    uint32_t           level;       /* VkCommandBufferLevel (PRIMARY=0, SECONDARY=1) */
    uint32_t           recording;
    uint32_t           begin_flags; /* Raw VkCommandBufferUsageFlags forwarded verbatim */
    uint32_t           rec_handle;    /* Per-CB parallel Metal 4 encoder handle (lazy) */
    uint32_t           rec_encoded;   /* 1 = pre-encoded into rec_handle on calling thread */
    uint16_t           par_reject_op; /* 0xFFFF = none; first non-parallel opcode recorded */
    uint8_t            par_has_dyn_rp;/* 1 = VK_CMD_BEGIN_RENDERING_HOST recorded */
    uint8_t            par_pad;
    vk_cmdpool_obj_t  *pool;
    struct vk_cmdbuf_obj *pool_prev;
    struct vk_cmdbuf_obj *pool_next;
    VkPipelineLayout  *retained_pls;
    uint32_t           retained_pl_cnt;
    uint32_t           retained_pl_cap;
    VkPipelineLayout   retained_pls_inline[8];
} vk_cmdbuf_obj_t;

struct vk_cmdpool_obj {
    uint32_t         magic;
    uint32_t         pool_id;
    bs_vk_mutex_t    lock;
    vk_cmdbuf_obj_t *cb_head;
};

_Static_assert(offsetof(vk_cmdbuf_obj_t, loader_data) == 0u,
               "VkCommandBuffer loader_data must be at offset 0");
_Static_assert(sizeof(vk_cmd_copy_img_t) == sizeof(vk_cmd_resolve_img_t),
               "vk_cmd_copy_img_t and vk_cmd_resolve_img_t layouts must match");

/* ============================================================================
 * Lock-free UMA Command Buffer Writer (Zero locks, Multi-thread safe!)
 * ============================================================================ */
static __attribute__((noinline)) void *vk_cmd_alloc_slow(vk_cmdbuf_obj_t *cb, uint32_t aligned_sz) {
    if (!cb) return NULL;
    if (!cb->chunks) {
        cb->chunks    = cb->chunks_inline;
        cb->chunk_cap = 16u;
    }
    if (cb->chunk_count >= cb->chunk_cap) {
        uint32_t new_cap = cb->chunk_cap ? cb->chunk_cap * 2u : 32u;
        bs_vk_uma_chunk_t *nc = (bs_vk_uma_chunk_t *)bs_mem_host_alloc(NULL, (size_t)new_cap * sizeof(*nc), 16u);
        if (!nc) return NULL;
        if (cb->chunk_count > 0u) bs_mem_copy(NULL, nc, (size_t)cb->chunk_count * sizeof(*nc), cb->chunks, (size_t)cb->chunk_count * sizeof(*nc));
        if (cb->chunks != cb->chunks_inline) bs_mem_host_free(NULL, cb->chunks);
        cb->chunks    = nc;
        cb->chunk_cap = new_cap;
    }
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(cb->dev);
    if (!cli) return NULL;
    bs_vk_fe_store_ensure_free_chunks(cb->dev, 2u);
    bs_vk_uma_chunk_t *ch = &cb->chunks[cb->chunk_count];
    if (bs_vk_client_acquire_chunk(cli, ch) != BS_VK_CLI_OK) return NULL;
    cb->chunk_count++;
    if (aligned_sz > ch->capacity) return NULL;
    ch->cursor = aligned_sz;
    return ch->base;
}

/* File-local hot-path allocator preserving Gate V1 (0 cross-TU calls in vkCmdDrawIndexed). */
static inline void *vk_cmd_alloc_inline(vk_cmdbuf_obj_t *cb, uint32_t sz) {
    if (__builtin_expect(!cb || sz == 0u || sz > VK_CMD_MAX_PKT_SZ, 0)) return NULL;
    uint32_t asz = (sz + 7u) & ~7u;
    if (__builtin_expect(cb->chunk_count > 0u, 1)) {
        bs_vk_uma_chunk_t *ch = &cb->chunks[cb->chunk_count - 1u];
        if (__builtin_expect(ch->cursor + asz <= ch->capacity, 1)) {
            void *p = ch->base + ch->cursor;
            ch->cursor += asz;
            return p;
        }
    }
    return vk_cmd_alloc_slow(cb, asz);
}

static inline void *vk_cmd_alloc_pkt_fast(vk_cmdbuf_obj_t *cb, uint16_t op, uint32_t bytes) {
    if (__builtin_expect(!cb || bytes < sizeof(vk_cmd_hdr_t) || bytes > VK_CMD_MAX_PKT_SZ, 0)) return NULL;
    uint32_t asz = (bytes + 7u) & ~7u;
    vk_cmd_hdr_t *h = (vk_cmd_hdr_t *)vk_cmd_alloc_inline(cb, asz);
    if (__builtin_expect(!h, 0)) return NULL;
    h->op   = op;
    h->size = (uint16_t)asz;
    return h;
}

static inline void vk_cmd_note_par_op(vk_cmdbuf_obj_t *cb, uint16_t op) {
    if (op == VK_CMD_BEGIN_RENDERING_HOST) {
        cb->par_has_dyn_rp = 1u;
        return;
    }
    if (__builtin_expect(cb->par_reject_op != 0xFFFFu, 1)) return;
    switch (op) {
        case VK_CMD_NOP: case VK_CMD_END_PASS: case VK_CMD_SET_VIEWPORT:
        case VK_CMD_SET_SCISSOR: case VK_CMD_BIND_VB: case VK_CMD_BIND_IB:
        case VK_CMD_PUSH_CONST: case VK_CMD_DRAW: case VK_CMD_DRAW_INDEXED:
        case VK_CMD_COPY_BUF: case VK_CMD_COPY_IMG_TO_BUF: case VK_CMD_BARRIER:
            return;
        default:
            cb->par_reject_op = op;
            return;
    }
}

static void *vk_cmd_alloc_pkt_zero(vk_cmdbuf_obj_t *cb, uint16_t op, uint32_t bytes) {
    if (!cb || bytes < sizeof(vk_cmd_hdr_t) || bytes > VK_CMD_MAX_PKT_SZ) return NULL;
    uint32_t asz = (bytes + 7u) & ~7u;
    void *p = vk_cmd_alloc_inline(cb, asz);
    if (!p) return NULL;
    bs_mem_zero(NULL, p, asz);
    vk_cmd_hdr_t *h = (vk_cmd_hdr_t *)p;
    h->op   = op;
    h->size = (uint16_t)asz;
    vk_cmd_note_par_op(cb, op);
    return p;
}

static void vk_cmd_release_pls(vk_cmdbuf_obj_t *cb) {
    if (!cb || cb->retained_pl_cnt == 0u) return;
    for (uint32_t i = 0u; i < cb->retained_pl_cnt; i++) {
        bs_vk_fe_pipe_layout_release(cb->dev, cb->retained_pls[i]);
    }
    cb->retained_pl_cnt = 0u;
}

uint32_t bs_vk_fe_cmd_retain_pipe_layout(VkCommandBuffer cmd, VkPipelineLayout layout) {
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    if (!cb || layout == VK_NULL_HANDLE) return bs_vk_fe_pipe_layout_id(layout);
    for (uint32_t i = 0u; i < cb->retained_pl_cnt; i++) {
        if (cb->retained_pls[i] == layout) return bs_vk_fe_pipe_layout_id(layout);
    }
    uint32_t pl_id = bs_vk_fe_pipe_layout_retain(layout);
    if (pl_id == 0u) return 0u;
    if (!cb->retained_pls) {
        cb->retained_pls    = cb->retained_pls_inline;
        cb->retained_pl_cap = 8u;
    }
    if (cb->retained_pl_cnt >= cb->retained_pl_cap) {
        uint32_t ncap = cb->retained_pl_cap * 2u;
        VkPipelineLayout *np = (VkPipelineLayout *)bs_mem_host_alloc(NULL, (size_t)ncap * sizeof(*np), 16u);
        if (!np) {
            bs_vk_fe_pipe_layout_release(cb->dev, layout);
            return 0u;
        }
        bs_mem_copy(NULL, np, (size_t)cb->retained_pl_cnt * sizeof(*np),
                    cb->retained_pls, (size_t)cb->retained_pl_cnt * sizeof(*np));
        if (cb->retained_pls != cb->retained_pls_inline) bs_mem_host_free(NULL, cb->retained_pls);
        cb->retained_pls    = np;
        cb->retained_pl_cap = ncap;
    }
    cb->retained_pls[cb->retained_pl_cnt++] = layout;
    return pl_id;
}

static void vk_cmd_release_chunks(vk_cmdbuf_obj_t *cb, uint64_t retire_frame) {
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(cb->dev);
    if (cli) {
        for (uint32_t i = 0u; i < cb->chunk_count; i++) {
            bs_vk_client_retire_chunk(cli, &cb->chunks[i], retire_frame);
        }
    }
    cb->chunk_count = 0u;
}

static void vk_cmd_discard_abandoned_rec(vk_cmdbuf_obj_t *cb) {
    bs_vk_client_t *cli = cb ? bs_vk_fe_dev_cli(cb->dev) : NULL;
    if (cb && cb->rec_handle != 0u && cli) {
        bs_vk_client_rec_destroy(cli, cb->rec_handle);
        cb->rec_handle = 0u;
    }
    if (cb) cb->rec_encoded = 0u;
}

static void vk_send_cmdpool_ctrl(VkDevice d, uint32_t op, uint32_t pool_id, uint32_t flags) {
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(d);
    if (!cli || pool_id == 0u) return;
    vk_cmdpool_ctrl_pkt_t cp;
    bs_mem_zero(NULL, &cp, sizeof(cp));
    cp.op      = op;
    cp.pool_id = pool_id;
    cp.flags   = flags;
    (void)bs_vk_client_send_pkt(cli, VK_KIND_CMDPOOL_CTRL, &cp, (uint32_t)sizeof(cp));
}

static int vk_send_cmdbuf_ctrl(VkDevice dev, uint32_t op, uint32_t cb_id,
                               uint32_t flags, const bs_vk_bulk_ref_t *ref, uint32_t cmd_bytes) {
    if (cb_id == 0u) return BS_VK_CLI_ERR_INVALID;
    vk_cmdbuf_ctrl_pkt_t pkt;
    bs_mem_zero(NULL, &pkt, sizeof(pkt));
    pkt.op        = op;
    pkt.cb_id     = cb_id;
    pkt.flags     = flags;
    pkt.cmd_bytes = cmd_bytes;
    if (ref) pkt.cmd_ref = *ref;
    return bs_vk_client_send_pkt(bs_vk_fe_dev_cli(dev), VK_KIND_CMDBUF_CTRL, &pkt, (uint32_t)sizeof(pkt));
}

static void vk_cmdpool_link_cb(vk_cmdpool_obj_t *cp, vk_cmdbuf_obj_t *cb) {
    if (!cp || !cb) return;
    bs_vk_mutex_lock(&cp->lock);
    cb->pool      = cp;
    cb->pool_prev = NULL;
    cb->pool_next = cp->cb_head;
    if (cp->cb_head) cp->cb_head->pool_prev = cb;
    cp->cb_head = cb;
    bs_vk_mutex_unlock(&cp->lock);
}

static void vk_cmdpool_unlink_cb(vk_cmdbuf_obj_t *cb) {
    if (!cb || !cb->pool) return;
    vk_cmdpool_obj_t *cp = cb->pool;
    bs_vk_mutex_lock(&cp->lock);
    if (cb->pool == cp) {
        if (cb->pool_prev) cb->pool_prev->pool_next = cb->pool_next;
        else if (cp->cb_head == cb) cp->cb_head = cb->pool_next;
        if (cb->pool_next) cb->pool_next->pool_prev = cb->pool_prev;
        cb->pool      = NULL;
        cb->pool_prev = NULL;
        cb->pool_next = NULL;
    }
    bs_vk_mutex_unlock(&cp->lock);
}

static void vk_cmdbuf_destroy_one(vk_cmdbuf_obj_t *cb, int send_host_free) {
    if (!cb) return;
    vk_cmd_release_pls(cb);
    if (cb->retained_pls && cb->retained_pls != cb->retained_pls_inline) {
        bs_mem_host_free(NULL, cb->retained_pls);
        cb->retained_pls = NULL;
    }
    if (cb->chunk_count > 0u) vk_cmd_release_chunks(cb, bs_vk_fe_dev_live_retire_epoch(cb->dev, 1ull));
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(cb->dev);
    if (cb->rec_handle != 0u && cli) {
        bs_vk_client_rec_destroy(cli, cb->rec_handle);
        cb->rec_handle  = 0u;
        cb->rec_encoded = 0u;
    }
    if (send_host_free && cb->cb_id != 0u) {
        vk_send_cmdbuf_ctrl(cb->dev, VK_CMDBUF_CTRL_FREE, cb->cb_id, 0u, NULL, 0u);
    }
    if (cb->chunks && cb->chunks != cb->chunks_inline) bs_mem_host_free(NULL, cb->chunks);
    bs_mem_host_free(NULL, cb);
}

/* ============================================================================
 * Command Pools & Lock-Free UMA Command Buffers
 * ============================================================================ */
VKAPI_ATTR VkResult VKAPI_CALL vkCreateCommandPool(VkDevice d, const VkCommandPoolCreateInfo *ci,
                                                   const VkAllocationCallbacks *a, VkCommandPool *p) {
    (void)a;
    if (!p) return VK_ERROR_INITIALIZATION_FAILED;
    vk_ans_cache_pkt_t ans;
    if (!bs_vk_fe_ask_cache_ok(d, VK_ASK_CMDPOOL_CREATE,
                               ci ? (uint32_t)ci->flags : 0u, ci ? ci->queueFamilyIndex : 0u,
                               0ull, NULL, &ans) ||
        ans.entry_count == 0u) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    vk_cmdpool_obj_t *cp = (vk_cmdpool_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*cp));
    if (!cp) {
        vk_send_cmdpool_ctrl(d, VK_CMDPOOL_CTRL_DESTROY, ans.entry_count, 0u);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    cp->magic   = VK_CMDPOOL_MAGIC;
    cp->pool_id = ans.entry_count;
    bs_vk_mutex_init(&cp->lock);
    *p = (VkCommandPool)(uintptr_t)cp;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyCommandPool(VkDevice d, VkCommandPool p, const VkAllocationCallbacks *a) {
    (void)a;
    vk_cmdpool_obj_t *cp = (vk_cmdpool_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)p, VK_CMDPOOL_MAGIC);
    if (!cp) return;
    bs_vk_mutex_lock(&cp->lock);
    vk_cmdbuf_obj_t *cur = cp->cb_head;
    cp->cb_head = NULL;
    bs_vk_mutex_unlock(&cp->lock);
    while (cur) {
        vk_cmdbuf_obj_t *next = cur->pool_next;
        cur->pool      = NULL;
        cur->pool_prev = NULL;
        cur->pool_next = NULL;
        vk_cmdbuf_destroy_one(cur, 0);
        cur = next;
    }
    uint32_t pool_id = cp->pool_id;
    cp->magic = 0u;
    bs_vk_mutex_destroy(&cp->lock);
    bs_mem_host_free(NULL, cp);
    vk_send_cmdpool_ctrl(d, VK_CMDPOOL_CTRL_DESTROY, pool_id, 0u);
}

VKAPI_ATTR VkResult VKAPI_CALL vkResetCommandPool(VkDevice d, VkCommandPool p, VkCommandPoolResetFlags f) {
    vk_cmdpool_obj_t *cp = (vk_cmdpool_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)p, VK_CMDPOOL_MAGIC);
    if (!cp) return VK_SUCCESS;
    bs_vk_mutex_lock(&cp->lock);
    for (vk_cmdbuf_obj_t *cb = cp->cb_head; cb; cb = cb->pool_next) {
        vk_cmd_discard_abandoned_rec(cb);
        vk_cmd_release_pls(cb);
        if (cb->chunk_count > 0u) vk_cmd_release_chunks(cb, bs_vk_fe_dev_live_retire_epoch(cb->dev, 1ull));
        cb->recording      = 0u;
        cb->par_reject_op  = 0xFFFFu;
        cb->par_has_dyn_rp = 0u;
    }
    bs_vk_mutex_unlock(&cp->lock);
    vk_send_cmdpool_ctrl(d, VK_CMDPOOL_CTRL_RESET, cp->pool_id, (uint32_t)f);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkAllocateCommandBuffers(VkDevice device, const VkCommandBufferAllocateInfo *ai,
                                                        VkCommandBuffer *pCmds) {
    if (!ai || !pCmds) return VK_ERROR_INITIALIZATION_FAILED;
    vk_cmdpool_obj_t *cp = (vk_cmdpool_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)ai->commandPool, VK_CMDPOOL_MAGIC);
    if (!cp) return VK_ERROR_INITIALIZATION_FAILED;
    uint32_t pool_id = cp->pool_id;
    for (uint32_t i = 0u; i < ai->commandBufferCount; i++) {
        vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(vk_cmdbuf_obj_t));
        if (!cb) {
            for (uint32_t j = 0u; j < i; j++) {
                vkFreeCommandBuffers(device, ai->commandPool, 1u, &pCmds[j]);
                pCmds[j] = VK_NULL_HANDLE;
            }
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        set_loader_magic_value(cb);
        cb->dev           = device;
        cb->level         = (uint32_t)ai->level;
        cb->cb_id         = bs_vk_fe_alloc_id_ex(device, VK_ALLOC_ID_CMDBUF, pool_id);
        if (bs_vk_fe_dev_cli(device) && cb->cb_id == 0u) {
            bs_mem_host_free(NULL, cb);
            for (uint32_t j = 0u; j < i; j++) {
                vkFreeCommandBuffers(device, ai->commandPool, 1u, &pCmds[j]);
                pCmds[j] = VK_NULL_HANDLE;
            }
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        cb->chunks        = cb->chunks_inline;
        cb->chunk_cap     = 16u;
        cb->par_reject_op = 0xFFFFu;
        vk_cmdpool_link_cb(cp, cb);
        pCmds[i]          = (VkCommandBuffer)cb;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkFreeCommandBuffers(VkDevice d, VkCommandPool p, uint32_t c, const VkCommandBuffer *cmds) {
    (void)d; (void)p;
    if (!cmds) return;
    for (uint32_t i = 0u; i < c; i++) {
        vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmds[i];
        if (!cb) continue;
        vk_cmdpool_unlink_cb(cb);
        vk_cmdbuf_destroy_one(cb, 1);
    }
}

/* O(1) eligibility check (tracked incrementally on packet alloc, zero EndCB re-walk).
 * Returns 1 if eligible, 0 if rejected by opcode (*out_reject_op), -1 if no dyn rendering. */
static int vk_cmdbuf_can_parallel_encode(const vk_cmdbuf_obj_t *cb, uint16_t *out_reject_op) {
    if (!cb || cb->chunk_count == 0u) return -1;
    if (cb->par_reject_op != 0xFFFFu) {
        if (out_reject_op) *out_reject_op = cb->par_reject_op;
        return 0;
    }
    return cb->par_has_dyn_rp ? 1 : -1;
}

static int vk_cmdbuf_try_parallel_end(vk_cmdbuf_obj_t *cb, bs_vk_client_t *cli) {
    uint16_t rej_op = 0u;
    int verdict = vk_cmdbuf_can_parallel_encode(cb, &rej_op);
    if (verdict <= 0) {
        bs_vk_fe_dev_prof_par_encode(cb->dev,
                                     (verdict == 0) ? BS_VK_FE_PAR_REJECT_OP : BS_VK_FE_PAR_REJECT_NO_DYN_RP,
                                     rej_op);
        return 1; /* keep chunks for submit-time replay */
    }
    bs_vk_fe_dev_prof_par_encode(cb->dev, BS_VK_FE_PAR_ELIGIBLE, 0u);
    if (cb->rec_handle == 0u) cb->rec_handle = bs_vk_client_rec_create(cli);
    if (cb->rec_handle == 0u) return 0;
    int ok = 1;
    uint32_t encoded_chunks = 0u;
    for (uint32_t k = 0u; k < cb->chunk_count; k++) {
        if (cb->chunks[k].cursor == 0u) continue;
        if (bs_vk_client_exec_parallel(cli, cb->rec_handle,
                                       cb->chunks[k].base, cb->chunks[k].cursor) != BS_VK_CLI_OK) {
            ok = 0;
            break;
        }
        encoded_chunks++;
    }
    if (ok && encoded_chunks > 0u) {
        cb->rec_encoded = 1u;
        bs_vk_fe_dev_prof_par_encode(cb->dev, BS_VK_FE_PAR_ENCODED_OK, 0u);
        vk_cmd_release_pls(cb);
        vk_cmd_release_chunks(cb, bs_vk_fe_dev_live_retire_epoch(cb->dev, 1ull));
        return 1;
    }
    vk_cmd_discard_abandoned_rec(cb);
    return 0;
}

VKAPI_ATTR VkResult VKAPI_CALL vkResetCommandBuffer(VkCommandBuffer cmd, VkCommandBufferResetFlags f) {
    (void)f;
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    if (cb) {
        vk_cmd_discard_abandoned_rec(cb);
        vk_cmd_release_pls(cb);
        if (cb->chunk_count > 0u) vk_cmd_release_chunks(cb, bs_vk_fe_dev_live_retire_epoch(cb->dev, 1ull));
        if (cb->cb_id != 0u) vk_send_cmdbuf_ctrl(cb->dev, VK_CMDBUF_CTRL_RESET, cb->cb_id, 0u, NULL, 0u);
        cb->par_reject_op  = 0xFFFFu;
        cb->par_has_dyn_rp = 0u;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkBeginCommandBuffer(VkCommandBuffer cmd, const VkCommandBufferBeginInfo *bi) {
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    if (!cb) return VK_SUCCESS;
    vk_cmd_discard_abandoned_rec(cb);
    vk_cmd_release_pls(cb);
    if (cb->chunk_count > 0u) vk_cmd_release_chunks(cb, bs_vk_fe_dev_live_retire_epoch(cb->dev, 1ull));
    cb->recording      = 1u;
    cb->rec_encoded    = 0u;
    cb->begin_flags    = bi ? (uint32_t)bi->flags : 0u;
    cb->par_reject_op  = 0xFFFFu;
    cb->par_has_dyn_rp = 0u;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkEndCommandBuffer(VkCommandBuffer cmd) {
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    if (!cb) return VK_SUCCESS;
    cb->recording = 0u;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(cb->dev);
    if (cb->level == VK_COMMAND_BUFFER_LEVEL_PRIMARY &&
        (cb->begin_flags & VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT) && cli) {
        if (cb->chunk_count == 0u) {
            bs_vk_fe_dev_prof_par_encode(cb->dev, BS_VK_FE_PAR_SKIP_EMPTY, 0u);
        } else if (vk_cmdbuf_try_parallel_end(cb, cli)) {
            return VK_SUCCESS;
        }
    } else if (cb->level == VK_COMMAND_BUFFER_LEVEL_PRIMARY) {
        bs_vk_fe_dev_prof_par_encode(cb->dev, BS_VK_FE_PAR_SKIP_NON_ONETIME, 0u);
    }
    if (cb->cb_id != 0u && cli) {
        uint64_t te0_ns = bs_vk_fe_dev_prof_begin(cb->dev);
        uint32_t sent = 0u;
        int send_ok = 1;
        for (uint32_t k = 0u; k < cb->chunk_count; k++) {
            if (cb->chunks[k].cursor == 0u) continue;
            bs_vk_bulk_ref_t ref = { 0u, cb->chunks[k].pool_offset, cb->chunks[k].cursor, 0u };
            if (vk_send_cmdbuf_ctrl(cb->dev, VK_CMDBUF_CTRL_UPLOAD_CHUNK, cb->cb_id,
                                    (sent == 0u) ? 1u : 0u, &ref, cb->chunks[k].cursor) != BS_VK_CLI_OK) {
                send_ok = 0;
                break;
            }
            sent++;
        }
        if (send_ok && sent == 0u &&
            vk_send_cmdbuf_ctrl(cb->dev, VK_CMDBUF_CTRL_RESET, cb->cb_id, 0u, NULL, 0u) != BS_VK_CLI_OK) {
            send_ok = 0;
        }
        if (cb->chunk_count > 0u) vk_cmd_release_chunks(cb, bs_vk_fe_dev_live_retire_epoch(cb->dev, 1ull));
        bs_vk_fe_dev_prof_end(cb->dev, BS_VK_FE_PROF_END_CB, te0_ns);
        if (!send_ok) return VK_ERROR_DEVICE_LOST;
    }
    return VK_SUCCESS;
}

/* ============================================================================
 * RenderPass, Pipeline, Viewport, Scissor, Bindings & Draws
 * ============================================================================ */
VKAPI_ATTR void VKAPI_CALL vkCmdBeginRenderPass(VkCommandBuffer cmd, const VkRenderPassBeginInfo *bi,
                                                VkSubpassContents contents) {
    (void)contents;
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    if (!cb || !bi) return;
    const VkRenderPassAttachmentBeginInfo *rabi =
        (const VkRenderPassAttachmentBeginInfo *)bs_vk_fe_find_pnext_const(
            bi->pNext, VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO);
    uint32_t clr_cnt = (bi->pClearValues) ? bi->clearValueCount : 0u;
    uint32_t ov_cnt  = (rabi && rabi->pAttachments) ? rabi->attachmentCount : 0u;
    uint32_t max_pay = (VK_CMD_MAX_PKT_SZ - (uint32_t)sizeof(vk_cmd_begin_rp_host_t)) & ~7u;
    uint32_t max_ov  = max_pay / (uint32_t)sizeof(vk_wire_fb_att_t);
    if (ov_cnt > max_ov) ov_cnt = max_ov;
    uint32_t rem_pay = max_pay - ov_cnt * (uint32_t)sizeof(vk_wire_fb_att_t);
    uint32_t max_clr = rem_pay / (uint32_t)sizeof(vk_wire_clear_val_t);
    if (clr_cnt > max_clr) clr_cnt = max_clr;
    uint32_t pkt_sz = ((uint32_t)sizeof(vk_cmd_begin_rp_host_t) +
                       clr_cnt * (uint32_t)sizeof(vk_wire_clear_val_t) +
                       ov_cnt  * (uint32_t)sizeof(vk_wire_fb_att_t) + 7u) & ~7u;
    vk_cmd_begin_rp_host_t *c = (vk_cmd_begin_rp_host_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_BEGIN_RP_HOST, pkt_sz);
    if (!c) return;
    c->rp_id              = (uint32_t)(uintptr_t)bi->renderPass;
    c->fb_id              = (uint32_t)(uintptr_t)bi->framebuffer;
    c->area_x             = (bi->renderArea.offset.x > 0) ? (uint32_t)bi->renderArea.offset.x : 0u;
    c->area_y             = (bi->renderArea.offset.y > 0) ? (uint32_t)bi->renderArea.offset.y : 0u;
    c->area_w             = bi->renderArea.extent.width;
    c->area_h             = bi->renderArea.extent.height;
    c->clear_count        = (uint16_t)clr_cnt;
    c->override_att_count = (uint16_t)ov_cnt;
    vk_wire_clear_val_t *dst_clr = (vk_wire_clear_val_t *)(c + 1);
    if (clr_cnt > 0u) bs_mem_copy(NULL, dst_clr, clr_cnt * sizeof(vk_wire_clear_val_t), bi->pClearValues, clr_cnt * sizeof(vk_wire_clear_val_t));
    vk_wire_fb_att_t *dst_ov = (vk_wire_fb_att_t *)(dst_clr + clr_cnt);
    for (uint32_t ai = 0u; ai < ov_cnt; ai++) bs_vk_fe_fb_fill_wire_att(&dst_ov[ai], rabi->pAttachments[ai]);
}

VKAPI_ATTR void VKAPI_CALL vkCmdNextSubpass(VkCommandBuffer cmd, VkSubpassContents contents) {
    (void)contents;
    bs_vk_fe_cmd_emit_hdr_only(cmd, VK_CMD_NEXT_SUBPASS_HOST);
}

VKAPI_ATTR void VKAPI_CALL vkCmdEndRenderPass(VkCommandBuffer cmd) {
    bs_vk_fe_cmd_emit_hdr_only(cmd, VK_CMD_END_RP_HOST);
}

VKAPI_ATTR void VKAPI_CALL vkCmdExecuteCommands(VkCommandBuffer cmd, uint32_t count, const VkCommandBuffer *pCmds) {
    vk_cmdbuf_obj_t *dst = (vk_cmdbuf_obj_t *)cmd;
    if (!dst || !pCmds) return;
    for (uint32_t i = 0u; i < count; i++) {
        vk_cmdbuf_obj_t *src = (vk_cmdbuf_obj_t *)pCmds[i];
        if (!src || src->cb_id == 0u) continue;
        vk_cmd_exec_secondary_t *ec =
            (vk_cmd_exec_secondary_t *)vk_cmd_alloc_pkt_zero(dst, VK_CMD_EXEC_SECONDARY, (uint32_t)sizeof(*ec));
        if (ec) ec->cb_id = src->cb_id;
    }
}

static uint32_t vk_cmd_wire_bp(VkPipelineBindPoint bp) {
    if (bp == VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR) return VK_WIRE_BP_RT;
    return (bp == VK_PIPELINE_BIND_POINT_COMPUTE) ? VK_WIRE_BP_COMP : VK_WIRE_BP_GFX;
}

VKAPI_ATTR void VKAPI_CALL vkCmdBindPipeline(VkCommandBuffer cmd, VkPipelineBindPoint bp, VkPipeline pipe) {
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    uint32_t pid = 0u, is_comp = 0u;
    if (!cb || !bs_vk_fe_pipe_resolve(pipe, &pid, &is_comp)) return;
    vk_cmd_bind_pipe_t *c = (vk_cmd_bind_pipe_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_BIND_PIPE, (uint32_t)sizeof(*c));
    if (!c) return;
    c->pso_slot   = pid;
    c->is_compute = is_comp;
    c->bind_point = vk_cmd_wire_bp(bp);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetViewport(VkCommandBuffer cmd, uint32_t first, uint32_t count, const VkViewport *vp) {
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    if (!cb || !vp || count == 0u) return;
    uint32_t max_extra = (VK_CMD_MAX_PKT_SZ - (uint32_t)sizeof(vk_cmd_viewport_t)) / (6u * (uint32_t)sizeof(float));
    uint32_t extra = count - 1u;
    if (extra > max_extra) return;
    uint32_t pkt_sz = ((uint32_t)sizeof(vk_cmd_viewport_t) + extra * 6u * (uint32_t)sizeof(float) + 7u) & ~7u;
    vk_cmd_viewport_t *c = (vk_cmd_viewport_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_SET_VIEWPORT, pkt_sz);
    if (!c) return;
    c->x = vp[0].x; c->y = vp[0].y; c->w = vp[0].width; c->h_vp = vp[0].height;
    c->min_z = vp[0].minDepth; c->max_z = vp[0].maxDepth;
    c->first_vp = first; c->vp_count = count;
    if (extra > 0u) {
        float *ev = (float *)(c + 1);
        for (uint32_t i = 0u; i < extra; i++) {
            ev[i * 6u + 0u] = vp[i + 1u].x;        ev[i * 6u + 1u] = vp[i + 1u].y;
            ev[i * 6u + 2u] = vp[i + 1u].width;    ev[i * 6u + 3u] = vp[i + 1u].height;
            ev[i * 6u + 4u] = vp[i + 1u].minDepth; ev[i * 6u + 5u] = vp[i + 1u].maxDepth;
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetScissor(VkCommandBuffer cmd, uint32_t first, uint32_t count, const VkRect2D *sc) {
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    if (!cb || !sc || count == 0u) return;
    uint32_t max_extra = (VK_CMD_MAX_PKT_SZ - (uint32_t)sizeof(vk_cmd_scissor_t)) / 16u;
    uint32_t extra = count - 1u;
    if (extra > max_extra) return;
    uint32_t pkt_sz = ((uint32_t)sizeof(vk_cmd_scissor_t) + extra * 16u + 7u) & ~7u;
    vk_cmd_scissor_t *c = (vk_cmd_scissor_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_SET_SCISSOR, pkt_sz);
    if (!c) return;
    c->x = sc[0].offset.x; c->y = sc[0].offset.y;
    c->w = sc[0].extent.width; c->h_sc = sc[0].extent.height;
    c->first_sc = first; c->sc_count = count;
    if (extra > 0u) {
        uint32_t *es = (uint32_t *)(c + 1);
        for (uint32_t i = 0u; i < extra; i++) {
            es[i * 4u + 0u] = (uint32_t)sc[i + 1u].offset.x;
            es[i * 4u + 1u] = (uint32_t)sc[i + 1u].offset.y;
            es[i * 4u + 2u] = sc[i + 1u].extent.width;
            es[i * 4u + 3u] = sc[i + 1u].extent.height;
        }
    }
}

static void vk_cmd_bind_vbs_raw(vk_cmdbuf_obj_t *cb, uint32_t first, uint32_t count,
                                const VkBuffer *pBufs, const VkDeviceSize *pOffs, const VkDeviceSize *pSizes) {
    if (!cb || !pBufs || count == 0u) return;
    for (uint32_t i = 0u; i < count; i++) {
        uint32_t bslot = 0u, bgen = 0u;
        int is_null = (pBufs[i] == VK_NULL_HANDLE) ? 1 : 0;
        if (!is_null && !bs_vk_fe_buf_resolve(pBufs[i], &bslot, &bgen, NULL)) continue;
        vk_cmd_bind_vb_t *c = (vk_cmd_bind_vb_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_BIND_VB, (uint32_t)sizeof(*c));
        if (!c) return;
        c->slot        = bslot;
        c->gen         = bgen;
        c->byte_offset = (!is_null && pOffs) ? (uint32_t)pOffs[i] : 0u;
        c->binding     = first + i;
        c->byte_size   = is_null ? (UINT64_MAX - 1ull)
                       : (pSizes ? ((pSizes[i] == 0ull) ? (UINT64_MAX - 1ull) : (uint64_t)pSizes[i]) : UINT64_MAX);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdBindVertexBuffers(VkCommandBuffer cmd, uint32_t first, uint32_t count,
                                                  const VkBuffer *pBufs, const VkDeviceSize *pOffs) {
    vk_cmd_bind_vbs_raw((vk_cmdbuf_obj_t *)cmd, first, count, pBufs, pOffs, NULL);
}

static void vk_cmd_bind_ib_raw(vk_cmdbuf_obj_t *cb, VkBuffer buf, VkDeviceSize off, VkDeviceSize size, VkIndexType it) {
    uint32_t bslot = 0u, bgen = 0u;
    int is_null = (buf == VK_NULL_HANDLE) ? 1 : 0;
    if (!cb || (!is_null && !bs_vk_fe_buf_resolve(buf, &bslot, &bgen, NULL))) return;
    vk_cmd_bind_ib_t *c = (vk_cmd_bind_ib_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_BIND_IB, (uint32_t)sizeof(*c));
    if (!c) return;
    c->slot = bslot; c->gen = bgen;
    c->byte_offset = is_null ? 0u : (uint32_t)off;
    c->index_type  = (uint32_t)it;
    c->byte_size   = (is_null || size == 0ull) ? (UINT64_MAX - 1ull) : (uint64_t)size;
}

VKAPI_ATTR void VKAPI_CALL vkCmdBindIndexBuffer(VkCommandBuffer cmd, VkBuffer buf, VkDeviceSize off, VkIndexType it) {
    vk_cmd_bind_ib_raw((vk_cmdbuf_obj_t *)cmd, buf, off, VK_WHOLE_SIZE, it);
}

static void vk_cmd_bind_ds_one(vk_cmdbuf_obj_t *cb, uint32_t wire_bp,
                               VkPipelineLayout layout, uint32_t firstSet,
                               uint32_t count, const VkDescriptorSet *pSets,
                               uint32_t dynCount, const uint32_t *pDyn) {
    uint32_t pl_id = bs_vk_fe_cmd_retain_pipe_layout((VkCommandBuffer)cb, layout);
    uint32_t inline_dyn_cnt = pDyn ? dynCount : 0u;
    uint16_t fl = (uint16_t)((wire_bp & 0xFu) << 8);
    if (count == 1u) {
        uint32_t ds_id = (uint32_t)(uint64_t)pSets[0];
        if (ds_id == 0u || inline_dyn_cnt > (VK_CMD_MAX_PKT_SZ - (uint32_t)sizeof(vk_cmd_bind_ds_host_t)) / 4u) return;
        uint32_t pkt_sz = ((uint32_t)sizeof(vk_cmd_bind_ds_host_t) + inline_dyn_cnt * 4u + 7u) & ~7u;
        vk_cmd_bind_ds_host_t *dh = (vk_cmd_bind_ds_host_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_BIND_DS_HOST, pkt_sz);
        if (!dh) return;
        dh->set_idx   = (uint16_t)firstSet;
        dh->flags     = fl;
        dh->ds_id     = ds_id;
        dh->pl_id     = pl_id;
        dh->dyn_count = inline_dyn_cnt;
        if (inline_dyn_cnt > 0u) bs_mem_copy(NULL, dh + 1, (size_t)inline_dyn_cnt * 4u, pDyn, (size_t)inline_dyn_cnt * 4u);
        return;
    }
    if (count > 16000u || inline_dyn_cnt > 16000u) return;
    uint32_t pkt_sz = ((uint32_t)sizeof(vk_cmd_bind_ds_host_t) + (count + inline_dyn_cnt) * 4u + 7u) & ~7u;
    vk_cmd_bind_ds_host_t *dh = (vk_cmd_bind_ds_host_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_BIND_DS_HOST, pkt_sz);
    if (!dh) return;
    dh->set_idx   = (uint16_t)firstSet;
    dh->flags     = fl | (uint16_t)VK_BIND_DS_FLAG_MULTI;
    dh->ds_id     = count;
    dh->pl_id     = pl_id;
    dh->dyn_count = inline_dyn_cnt;
    uint32_t *out = (uint32_t *)(dh + 1);
    for (uint32_t s = 0u; s < count; s++) out[s] = (uint32_t)(uint64_t)pSets[s];
    if (inline_dyn_cnt > 0u) bs_mem_copy(NULL, out + count, (size_t)inline_dyn_cnt * 4u, pDyn, (size_t)inline_dyn_cnt * 4u);
}

static void vk_cmd_bind_ds_raw(vk_cmdbuf_obj_t *cb, uint32_t bp_or_flags, int is_stage_flags,
                               VkPipelineLayout layout, uint32_t firstSet,
                               uint32_t count, const VkDescriptorSet *pSets,
                               uint32_t dynCount, const uint32_t *pDyn) {
    if (!cb || !pSets || count == 0u) return;
    if (!is_stage_flags) {
        vk_cmd_bind_ds_one(cb, vk_cmd_wire_bp((VkPipelineBindPoint)bp_or_flags),
                           layout, firstSet, count, pSets, dynCount, pDyn);
        return;
    }
    static const uint32_t kStageMasks[3] = { 0x000000DFu, 0x00000020u, 0x00003F00u };
    int emitted = 0;
    for (uint32_t bp = 0u; bp < 3u; bp++) {
        if ((bp_or_flags & kStageMasks[bp]) != 0u) {
            vk_cmd_bind_ds_one(cb, bp, layout, firstSet, count, pSets, dynCount, pDyn);
            emitted = 1;
        }
    }
    if (!emitted) vk_cmd_bind_ds_one(cb, VK_WIRE_BP_GFX, layout, firstSet, count, pSets, dynCount, pDyn);
}

VKAPI_ATTR void VKAPI_CALL vkCmdBindDescriptorSets(VkCommandBuffer cmd, VkPipelineBindPoint bp,
                                                   VkPipelineLayout layout, uint32_t firstSet,
                                                   uint32_t count, const VkDescriptorSet *pSets,
                                                   uint32_t dynCount, const uint32_t *pDyn) {
    vk_cmd_bind_ds_raw((vk_cmdbuf_obj_t *)cmd, (uint32_t)bp, 0, layout, firstSet, count, pSets, dynCount, pDyn);
}

VKAPI_ATTR void VKAPI_CALL vkCmdPushConstants(VkCommandBuffer cmd, VkPipelineLayout layout,
                                              VkShaderStageFlags stageFlags, uint32_t offset,
                                              uint32_t size, const void *pValues) {
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    if (!cb || !pValues || size == 0u || size > 65000u) return;
    uint32_t total = ((uint32_t)sizeof(vk_cmd_push_const_t) + size + 7u) & ~7u;
    vk_cmd_push_const_t *c = (vk_cmd_push_const_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_PUSH_CONST, total);
    if (!c) return;
    c->offset = offset; c->byte_len = size;
    c->stage_flags = (uint32_t)stageFlags;
    c->pl_id = bs_vk_fe_cmd_retain_pipe_layout((VkCommandBuffer)cb, layout);
    bs_mem_copy(NULL, c + 1, size, pValues, size);
}

/* ============================================================================
 * Barriers (Sync1 + Sync2) & Transfers
 * ============================================================================ */
static void vk_cmd_emit_raw_barrier(vk_cmdbuf_obj_t *cb, uint32_t wire_flags,
                                    uint64_t src_stage, uint64_t dst_stage,
                                    uint64_t src_access, uint64_t dst_access,
                                    uint32_t dep_flags, uint32_t mem_cnt,
                                    uint32_t buf_cnt, uint32_t img_cnt,
                                    uint32_t event_cnt, const uint32_t *img_slots,
                                    uint32_t inline_imgs) {
    if (!cb) return;
    if (inline_imgs > VK_WIRE_BARRIER_MAX_IMGS) {
        inline_imgs = VK_WIRE_BARRIER_MAX_IMGS;
        wire_flags |= VK_WIRE_BARRIER_IMG_OVERFLOW;
    }
    uint32_t pkt_sz = ((uint32_t)sizeof(vk_cmd_barrier_t) + inline_imgs * (uint32_t)sizeof(uint32_t) + 7u) & ~7u;
    vk_cmd_barrier_t *bc = (vk_cmd_barrier_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_BARRIER, pkt_sz);
    if (!bc) return;
    bc->flags           = wire_flags;
    bc->src_stage_mask  = src_stage;
    bc->dst_stage_mask  = dst_stage;
    bc->src_access_mask = src_access;
    bc->dst_access_mask = dst_access;
    bc->dep_flags       = dep_flags;
    bc->mem_cnt         = (uint16_t)(mem_cnt > 0xFFFFu ? 0xFFFFu : mem_cnt);
    bc->buf_cnt         = (uint16_t)(buf_cnt > 0xFFFFu ? 0xFFFFu : buf_cnt);
    bc->img_cnt         = (uint16_t)(img_cnt > 0xFFFFu ? 0xFFFFu : img_cnt);
    bc->event_cnt       = (uint16_t)(event_cnt > 0xFFFFu ? 0xFFFFu : event_cnt);
    if (inline_imgs > 0u && img_slots) bs_mem_copy(NULL, bc + 1, inline_imgs * sizeof(uint32_t), img_slots, inline_imgs * sizeof(uint32_t));
}

static void vk_cmd_emit_barrier_v1(vk_cmdbuf_obj_t *cb, uint32_t wire_flags, uint32_t event_cnt,
                                   VkPipelineStageFlags srcStageMask, VkPipelineStageFlags dstStageMask,
                                   VkDependencyFlags dependencyFlags,
                                   uint32_t memoryBarrierCount, const VkMemoryBarrier *pMemoryBarriers,
                                   uint32_t bufferMemoryBarrierCount, const VkBufferMemoryBarrier *pBufferMemoryBarriers,
                                   uint32_t imageMemoryBarrierCount, const VkImageMemoryBarrier *pImageMemoryBarriers) {
    if (!cb) return;
    uint64_t src_acc = 0ull, dst_acc = 0ull;
    for (uint32_t i = 0u; i < memoryBarrierCount && pMemoryBarriers; i++) {
        src_acc |= (uint64_t)pMemoryBarriers[i].srcAccessMask;
        dst_acc |= (uint64_t)pMemoryBarriers[i].dstAccessMask;
    }
    for (uint32_t i = 0u; i < bufferMemoryBarrierCount && pBufferMemoryBarriers; i++) {
        src_acc |= (uint64_t)pBufferMemoryBarriers[i].srcAccessMask;
        dst_acc |= (uint64_t)pBufferMemoryBarriers[i].dstAccessMask;
    }
    uint32_t img_slots[VK_WIRE_BARRIER_MAX_IMGS];
    uint32_t inline_imgs = 0u;
    for (uint32_t i = 0u; i < imageMemoryBarrierCount && pImageMemoryBarriers; i++) {
        src_acc |= (uint64_t)pImageMemoryBarriers[i].srcAccessMask;
        dst_acc |= (uint64_t)pImageMemoryBarriers[i].dstAccessMask;
        uint32_t slot = (uint32_t)(uintptr_t)pImageMemoryBarriers[i].image;
        if (inline_imgs < VK_WIRE_BARRIER_MAX_IMGS) img_slots[inline_imgs++] = slot;
        else wire_flags |= VK_WIRE_BARRIER_IMG_OVERFLOW;
    }
    vk_cmd_emit_raw_barrier(cb, wire_flags, (uint64_t)srcStageMask, (uint64_t)dstStageMask,
                            src_acc, dst_acc, (uint32_t)dependencyFlags,
                            memoryBarrierCount, bufferMemoryBarrierCount, imageMemoryBarrierCount,
                            event_cnt, img_slots, inline_imgs);
}

VKAPI_ATTR void VKAPI_CALL vkCmdPipelineBarrier(VkCommandBuffer cmd,
                                                VkPipelineStageFlags srcStageMask, VkPipelineStageFlags dstStageMask,
                                                VkDependencyFlags dependencyFlags,
                                                uint32_t memoryBarrierCount, const VkMemoryBarrier *pMemoryBarriers,
                                                uint32_t bufferMemoryBarrierCount, const VkBufferMemoryBarrier *pBufferMemoryBarriers,
                                                uint32_t imageMemoryBarrierCount, const VkImageMemoryBarrier *pImageMemoryBarriers) {
    vk_cmd_emit_barrier_v1((vk_cmdbuf_obj_t *)cmd, 0u, 0u, srcStageMask, dstStageMask, dependencyFlags,
                           memoryBarrierCount, pMemoryBarriers, bufferMemoryBarrierCount, pBufferMemoryBarriers,
                           imageMemoryBarrierCount, pImageMemoryBarriers);
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyBuffer(VkCommandBuffer cmd, VkBuffer srcBuf, VkBuffer dstBuf,
                                           uint32_t count, const VkBufferCopy *pRegions) {
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    uint32_t sslot = 0u, sgen = 0u, dslot = 0u, dgen = 0u;
    if (!cb || !pRegions ||
        !bs_vk_fe_buf_resolve(srcBuf, &sslot, &sgen, NULL) ||
        !bs_vk_fe_buf_resolve(dstBuf, &dslot, &dgen, NULL)) return;
    for (uint32_t i = 0u; i < count; i++) {
        vk_cmd_copy_buf_t *c = (vk_cmd_copy_buf_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_COPY_BUF, (uint32_t)sizeof(*c));
        if (!c) return;
        c->src_slot   = sslot; c->src_gen = sgen;
        c->dst_slot   = dslot; c->dst_gen = dgen;
        c->src_offset = (uint32_t)pRegions[i].srcOffset;
        c->dst_offset = (uint32_t)pRegions[i].dstOffset;
        c->byte_size  = (uint32_t)pRegions[i].size;
    }
}

static void vk_cmd_flush_imm_chunks(VkDevice dev, vk_cmdbuf_obj_t *imm_cb) {
    bs_vk_client_t *imm_cli = bs_vk_fe_dev_cli(dev);
    vk_submit_cmdbuf_pkt_t pkts_stack[16];
    vk_submit_cmdbuf_pkt_t *pkts = (imm_cb->chunk_count <= 16u)
        ? pkts_stack : (vk_submit_cmdbuf_pkt_t *)bs_mem_host_alloc(NULL, (size_t)imm_cb->chunk_count * sizeof(*pkts), 16u);
    if (pkts && imm_cli) {
        uint32_t pcnt = 0u;
        for (uint32_t k = 0u; k < imm_cb->chunk_count; k++) {
            if (imm_cb->chunks[k].cursor == 0u) continue;
            bs_mem_zero(NULL, &pkts[pcnt], sizeof(pkts[pcnt]));
            pkts[pcnt].cmd_ref.offset = imm_cb->chunks[k].pool_offset;
            pkts[pcnt].cmd_ref.length = imm_cb->chunks[k].cursor;
            pkts[pcnt].cmd_bytes      = imm_cb->chunks[k].cursor;
            pkts[pcnt].reserved       = (k > 0u) ? 1u : 0u;
            pcnt++;
        }
        if (pcnt > 0u) (void)bs_vk_client_send_pkt_batch(imm_cli, VK_KIND_SUBMIT_CMDBUF, pkts, (uint32_t)sizeof(*pkts), pcnt);
    }
    if (pkts && pkts != pkts_stack) bs_mem_host_free(NULL, pkts);
    vk_cmd_release_chunks(imm_cb, bs_vk_fe_dev_live_retire_epoch(dev, 2ull));
    if (imm_cb->chunks && imm_cb->chunks != imm_cb->chunks_inline) bs_mem_host_free(NULL, imm_cb->chunks);
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyBufferToImage(VkCommandBuffer cmd, VkBuffer srcBuf, VkImage dstImg,
                                                  VkImageLayout layout, uint32_t regionCount,
                                                  const VkBufferImageCopy *pRegions) {
    (void)layout;
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    uint32_t sslot = 0u, sgen = 0u, dst_id = (uint32_t)(uintptr_t)dstImg;
    if (!cb || dst_id == 0u || regionCount == 0u || !pRegions) return;
    if (!bs_vk_fe_buf_resolve(srcBuf, &sslot, &sgen, NULL) || sslot == 0u) return;

    vk_cmdbuf_obj_t imm_cb;
    vk_cmdbuf_obj_t *target_cb = cb;
    int immediate = (!cb->recording && bs_vk_fe_dev_cli(cb->dev)) ? 1 : 0;
    if (immediate) {
        bs_mem_zero(NULL, &imm_cb, sizeof(imm_cb));
        imm_cb.dev = cb->dev; imm_cb.recording = 1u;
        target_cb = &imm_cb;
    }
    for (uint32_t i = 0u; i < regionCount; i++) {
        const VkBufferImageCopy *r = &pRegions[i];
        vk_cmd_copy_buf_to_img_t *c =
            (vk_cmd_copy_buf_to_img_t *)vk_cmd_alloc_pkt_zero(target_cb, VK_CMD_COPY_BUF_TO_IMG, (uint32_t)sizeof(*c));
        if (!c) break;
        c->src_slot = sslot; c->src_gen = sgen; c->dst_slot = dst_id; c->dst_gen = 1u;
        c->buf_offset = (uint64_t)r->bufferOffset; c->buf_row_length = r->bufferRowLength;
        c->buf_img_height = r->bufferImageHeight; c->aspect_mask = (uint32_t)r->imageSubresource.aspectMask;
        c->mip_level = r->imageSubresource.mipLevel; c->base_layer = r->imageSubresource.baseArrayLayer;
        c->layer_count = r->imageSubresource.layerCount;
        c->off_x = r->imageOffset.x; c->off_y = r->imageOffset.y; c->off_z = r->imageOffset.z;
        c->ext_w = r->imageExtent.width; c->ext_h = r->imageExtent.height; c->ext_d = r->imageExtent.depth;
    }
    if (immediate) vk_cmd_flush_imm_chunks(cb->dev, &imm_cb);
}

VKAPI_ATTR void VKAPI_CALL vkCmdDispatch(VkCommandBuffer cmd, uint32_t gx, uint32_t gy, uint32_t gz) {
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    if (!cb || gx == 0u || gy == 0u || gz == 0u) return;
    VK_TRACE("vkCmdDispatch pn=%llu gx=%u gy=%u gz=%u",
             (unsigned long long)bs_vk_fe_dev_present_n(cb->dev), gx, gy, gz);
    vk_cmd_dispatch_t *c = (vk_cmd_dispatch_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_DISPATCH, (uint32_t)sizeof(*c));
    if (!c) return;
    c->gx = gx; c->gy = gy; c->gz = gz;
}

VKAPI_ATTR void VKAPI_CALL vkCmdDraw(VkCommandBuffer cmd, uint32_t vertexCount, uint32_t instanceCount,
                                     uint32_t firstVertex, uint32_t firstInstance) {
    vk_cmd_draw_t *c = (vk_cmd_draw_t *)vk_cmd_alloc_pkt_fast((vk_cmdbuf_obj_t *)cmd, VK_CMD_DRAW, (uint32_t)sizeof(*c));
    if (__builtin_expect(!c, 0)) return;
    c->vertex_count = vertexCount; c->instance_count = instanceCount;
    c->first_vertex = firstVertex; c->first_instance = firstInstance;
}

/* HOTTEST PATH — Gate V1 verifies 0 cross-DLL / indirect calls via objdump -d vulkan-1.dll! */
__attribute__((noinline))
VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndexed(VkCommandBuffer cmd, uint32_t indexCount, uint32_t instanceCount,
                                            uint32_t firstIndex, int32_t vertexOffset, uint32_t firstInstance) {
    vk_cmd_draw_indexed_t *c =
        (vk_cmd_draw_indexed_t *)vk_cmd_alloc_pkt_fast((vk_cmdbuf_obj_t *)cmd, VK_CMD_DRAW_INDEXED, (uint32_t)sizeof(*c));
    if (__builtin_expect(!c, 0)) return;
    c->index_count    = indexCount;
    c->instance_count = instanceCount;
    c->first_index    = firstIndex;
    c->vertex_offset  = vertexOffset;
    c->first_instance = firstInstance;
    c->reserved       = 0u;
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyImageToBuffer(VkCommandBuffer cmd, VkImage src, VkImageLayout layout,
                                                  VkBuffer dst, uint32_t count, const VkBufferImageCopy *pRegions) {
    (void)layout;
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    uint32_t si = (uint32_t)(uintptr_t)src, dslot = 0u, dgen = 0u;
    if (!cb || si == 0u || !pRegions || count == 0u ||
        !bs_vk_fe_buf_resolve(dst, &dslot, &dgen, NULL)) return;
    for (uint32_t i = 0u; i < count; i++) {
        const VkBufferImageCopy *r = &pRegions[i];
        vk_cmd_copy_img_to_buf_t *c =
            (vk_cmd_copy_img_to_buf_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_COPY_IMG_TO_BUF, (uint32_t)sizeof(*c));
        if (!c) return;
        c->src_slot = si; c->src_gen = 1u; c->dst_slot = dslot; c->dst_gen = dgen;
        c->buf_offset = (uint64_t)r->bufferOffset; c->buf_row_length = r->bufferRowLength;
        c->buf_img_height = r->bufferImageHeight; c->aspect_mask = (uint32_t)r->imageSubresource.aspectMask;
        c->mip_level = r->imageSubresource.mipLevel; c->base_layer = r->imageSubresource.baseArrayLayer;
        c->layer_count = r->imageSubresource.layerCount;
        c->off_x = r->imageOffset.x; c->off_y = r->imageOffset.y; c->off_z = r->imageOffset.z;
        c->ext_w = r->imageExtent.width; c->ext_h = r->imageExtent.height; c->ext_d = r->imageExtent.depth;
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdBlitImage(VkCommandBuffer cmd, VkImage src, VkImageLayout srcL,
                                          VkImage dst, VkImageLayout dstL, uint32_t count,
                                          const VkImageBlit *pRegions, VkFilter filter) {
    (void)srcL; (void)dstL;
    uint32_t si = (uint32_t)(uintptr_t)src, di = (uint32_t)(uintptr_t)dst;
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    if (!cb || si == 0u || di == 0u || count == 0u || !pRegions) return;
    for (uint32_t i = 0u; i < count; i++) {
        const VkImageBlit *r = &pRegions[i];
        vk_cmd_blit_img_t *b = (vk_cmd_blit_img_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_BLIT_IMG, (uint32_t)sizeof(*b));
        if (!b) return;
        b->src_slot = si; b->src_gen = 1u; b->dst_slot = di; b->dst_gen = 1u;
        b->filter = (uint32_t)filter;
        b->src_mip = r->srcSubresource.mipLevel; b->src_base_layer = r->srcSubresource.baseArrayLayer;
        b->src_layer_count = r->srcSubresource.layerCount;
        b->dst_mip = r->dstSubresource.mipLevel; b->dst_base_layer = r->dstSubresource.baseArrayLayer;
        b->dst_layer_count = r->dstSubresource.layerCount;
        b->src_x0 = r->srcOffsets[0].x; b->src_y0 = r->srcOffsets[0].y; b->src_z0 = r->srcOffsets[0].z;
        b->src_x1 = r->srcOffsets[1].x; b->src_y1 = r->srcOffsets[1].y; b->src_z1 = r->srcOffsets[1].z;
        b->dst_x0 = r->dstOffsets[0].x; b->dst_y0 = r->dstOffsets[0].y; b->dst_z0 = r->dstOffsets[0].z;
        b->dst_x1 = r->dstOffsets[1].x; b->dst_y1 = r->dstOffsets[1].y; b->dst_z1 = r->dstOffsets[1].z;
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdClearColorImage(VkCommandBuffer cmd, VkImage img, VkImageLayout layout,
                                                const VkClearColorValue *color, uint32_t count,
                                                const VkImageSubresourceRange *pRanges) {
    (void)layout;
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    uint32_t im = (uint32_t)(uintptr_t)img;
    if (!cb || im == 0u || !color) return;
    uint32_t rcnt = (count > 0u && pRanges) ? count : 1u;
    for (uint32_t ri = 0u; ri < rcnt; ri++) {
        vk_cmd_clear_img_t *c = (vk_cmd_clear_img_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_CLEAR_IMG, (uint32_t)sizeof(*c));
        if (!c) return;
        c->img_slot    = im; c->img_gen = 1u; c->aspect_mask = 1u;
        c->base_mip    = (pRanges && count > 0u) ? pRanges[ri].baseMipLevel : 0u;
        c->mip_count   = (pRanges && count > 0u) ? pRanges[ri].levelCount : 1u;
        c->base_layer  = (pRanges && count > 0u) ? pRanges[ri].baseArrayLayer : 0u;
        c->layer_count = (pRanges && count > 0u) ? pRanges[ri].layerCount : 1u;
        bs_mem_copy(NULL, c->rgba, 16u, color->uint32, 16u);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthBias(VkCommandBuffer cmd, float constantFactor, float clamp, float slopeFactor) {
    vk_cmd_set_raster_state_t r;
    bs_mem_zero(NULL, &r, sizeof(r));
    r.mask        = VK_WIRE_RASTER_DEPTH_BIAS_BIT;
    r.depth_bias  = constantFactor;
    r.slope_scale = slopeFactor;
    r.bias_clamp  = clamp;
    bs_vk_fe_cmd_emit_raster_state(cmd, &r);
}

static void vk_cmd_emit_query_op(vk_cmdbuf_obj_t *cb, VkQueryPool qp, uint32_t op,
                                 uint32_t first, uint32_t count, uint32_t flags,
                                 uint32_t stream_index, uint64_t stage_mask) {
    uint32_t qp_id = bs_vk_fe_query_pool_id(qp);
    if (!cb || qp_id == 0u) return;
    vk_cmd_query_op_t *c = (vk_cmd_query_op_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_QUERY_OP, (uint32_t)sizeof(*c));
    if (!c) return;
    c->op = op; c->qp_id = qp_id; c->first = first; c->count = count;
    c->flags = flags; c->stream_index = stream_index; c->stage_mask = stage_mask;
}

VKAPI_ATTR void VKAPI_CALL vkCmdResetQueryPool(VkCommandBuffer cmd, VkQueryPool qp, uint32_t first, uint32_t count) {
    vk_cmd_emit_query_op((vk_cmdbuf_obj_t *)cmd, qp, VK_QOP_RESET, first, count, 0u, 0u, 0ull);
}

VKAPI_ATTR void VKAPI_CALL vkCmdWriteTimestamp(VkCommandBuffer cmd, VkPipelineStageFlagBits stage,
                                               VkQueryPool qp, uint32_t query) {
    vk_cmd_emit_query_op((vk_cmdbuf_obj_t *)cmd, qp, VK_QOP_WRITE_TIMESTAMP, query, 1u, 0u, 0u, (uint64_t)stage);
}

VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndexedIndirect(VkCommandBuffer cmd, VkBuffer buf, VkDeviceSize off,
                                                    uint32_t drawCount, uint32_t stride) {
    bs_vk_fe_cmd_draw_indirect(cmd, VK_CMD_DRAW_INDEXED_INDIRECT, buf, off, drawCount, stride, 20u);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetLineWidth(VkCommandBuffer cmd, float w) {
    vk_cmd_set_dyn_state_t d;
    bs_mem_zero(NULL, &d, sizeof(d));
    d.mask = VK_DYN_LINE_WIDTH_BIT; d.line_width = w;
    bs_vk_fe_cmd_emit_dyn_state(cmd, &d);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetBlendConstants(VkCommandBuffer cmd, const float b[4]) {
    if (!b) return;
    vk_cmd_set_raster_state_t r;
    bs_mem_zero(NULL, &r, sizeof(r));
    r.mask = VK_WIRE_RASTER_BLEND_COLOR_BIT;
    bs_mem_copy(NULL, r.blend_rgba, 16u, b, 16u);
    bs_vk_fe_cmd_emit_raster_state(cmd, &r);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthBounds(VkCommandBuffer cmd, float mn, float mx) {
    vk_cmd_set_dyn_state_t d;
    bs_mem_zero(NULL, &d, sizeof(d));
    d.mask = VK_DYN_DEPTH_BOUNDS_BIT; d.depth_bounds_min = mn; d.depth_bounds_max = mx;
    bs_vk_fe_cmd_emit_dyn_state(cmd, &d);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilCompareMask(VkCommandBuffer cmd, VkStencilFaceFlags f, uint32_t m) {
    vk_cmd_set_dyn_state_t d;
    bs_mem_zero(NULL, &d, sizeof(d));
    d.mask = VK_DYN_STENCIL_CMP_MASK_BIT; d.stencil_ref = (((uint32_t)f & 3u) << 24) | (m & 0xFFu);
    bs_vk_fe_cmd_emit_dyn_state(cmd, &d);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilWriteMask(VkCommandBuffer cmd, VkStencilFaceFlags f, uint32_t m) {
    vk_cmd_set_dyn_state_t d;
    bs_mem_zero(NULL, &d, sizeof(d));
    d.mask = VK_DYN_STENCIL_WR_MASK_BIT; d.stencil_ref = (((uint32_t)f & 3u) << 24) | (m & 0xFFu);
    bs_vk_fe_cmd_emit_dyn_state(cmd, &d);
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilReference(VkCommandBuffer cmd, VkStencilFaceFlags f, uint32_t r) {
    vk_cmd_set_dyn_state_t d;
    bs_mem_zero(NULL, &d, sizeof(d));
    d.mask = VK_DYN_STENCIL_REF_BIT; d.stencil_ref = (((uint32_t)f & 3u) << 24) | (r & 0xFFu);
    bs_vk_fe_cmd_emit_dyn_state(cmd, &d);
}

static void vk_cmd_emit_event_op(vk_cmdbuf_obj_t *cb, VkEvent e, uint32_t set_val, uint64_t stage_mask) {
    uint32_t ev_id = bs_vk_fe_event_id(e);
    if (!cb || ev_id == 0u) return;
    vk_cmd_event_op_t *c = (vk_cmd_event_op_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_EVENT_OP, (uint32_t)sizeof(*c));
    if (!c) return;
    c->ev_id = ev_id; c->set_val = set_val; c->stage_mask = stage_mask;
}

VKAPI_ATTR void VKAPI_CALL vkCmdSetEvent(VkCommandBuffer c, VkEvent e, VkPipelineStageFlags s) {
    vk_cmd_emit_event_op((vk_cmdbuf_obj_t *)c, e, 1u, (uint64_t)s);
}

VKAPI_ATTR void VKAPI_CALL vkCmdResetEvent(VkCommandBuffer c, VkEvent e, VkPipelineStageFlags s) {
    vk_cmd_emit_event_op((vk_cmdbuf_obj_t *)c, e, 0u, (uint64_t)s);
}

VKAPI_ATTR void VKAPI_CALL vkCmdWaitEvents(VkCommandBuffer c, uint32_t n, const VkEvent *e,
                                           VkPipelineStageFlags ss, VkPipelineStageFlags ds,
                                           uint32_t mc, const VkMemoryBarrier *mb,
                                           uint32_t bc, const VkBufferMemoryBarrier *bb,
                                           uint32_t ic, const VkImageMemoryBarrier *ib) {
    uint32_t valid_ev = 0u;
    for (uint32_t i = 0u; i < n && e; i++) if (e[i] != VK_NULL_HANDLE) valid_ev++;
    vk_cmd_emit_barrier_v1((vk_cmdbuf_obj_t *)c, VK_WIRE_BARRIER_WAIT_EVENT_BIT, valid_ev ? valid_ev : n,
                           ss, ds, 0u, mc, mb, bc, bb, ic, ib);
}

VKAPI_ATTR void VKAPI_CALL vkCmdBeginQuery(VkCommandBuffer c, VkQueryPool qp, uint32_t q, VkQueryControlFlags f) {
    vk_cmd_emit_query_op((vk_cmdbuf_obj_t *)c, qp, VK_QOP_BEGIN, q, 1u, (uint32_t)f, 0u, 0ull);
}

VKAPI_ATTR void VKAPI_CALL vkCmdEndQuery(VkCommandBuffer c, VkQueryPool qp, uint32_t q) {
    vk_cmd_emit_query_op((vk_cmdbuf_obj_t *)c, qp, VK_QOP_END, q, 1u, 0u, 0u, 0ull);
}

static void vk_cmd_emit_ordered_buf_write(vk_cmdbuf_obj_t *cb, uint32_t bslot, uint32_t bgen, uint32_t bsz,
                                          uint32_t off, const uint8_t *src, uint32_t len) {
    if (!cb || !cb->dev || !src || len == 0u || off >= bsz) return;
    if (len > bsz - off) len = bsz - off;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(cb->dev);
    const uint32_t kMaxChunk = (cli && bs_vk_client_uma_bytes(cli) >= 128u * 1024u * 1024u)
                               ? (1024u * 1024u) : (256u * 1024u);
    uint32_t pos = 0u;
    while (pos < len) {
        uint32_t chunk = (len - pos > kMaxChunk) ? kMaxChunk : (len - pos);
        bs_vk_bulk_ref_t ref;
        void *dst = bs_vk_fe_staging_alloc(cb->dev, chunk, 16u, 4ull, 0u, &ref);
        if (!dst) break;
        bs_mem_copy(NULL, dst, chunk, src + pos, chunk);
        vk_cmd_update_buf_t *c = (vk_cmd_update_buf_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_UPDATE_BUF, (uint32_t)sizeof(*c));
        if (!c) break;
        c->dst_slot = bslot; c->dst_gen = bgen;
        c->dst_offset = off + pos; c->byte_size = chunk; c->data_ref = ref;
        pos += chunk;
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyQueryPoolResults(VkCommandBuffer cmd, VkQueryPool qp, uint32_t first,
                                                     uint32_t count, VkBuffer dst, VkDeviceSize off,
                                                     VkDeviceSize stride, VkQueryResultFlags flags) {
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    uint32_t bslot = 0u, bgen = 0u, qp_id = bs_vk_fe_query_pool_id(qp);
    if (!cb || !bs_vk_fe_dev_cli(cb->dev) || !bs_vk_fe_buf_resolve(dst, &bslot, &bgen, NULL) ||
        qp_id == 0u || count == 0u) return;
    uint64_t elem_sz = (flags & VK_QUERY_RESULT_64_BIT) ? 8ull : 4ull;
    uint64_t val_cnt = (uint64_t)bs_vk_fe_query_pool_val_count(qp);
    uint64_t step = stride ? (uint64_t)stride : (elem_sz * (val_cnt + ((flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) ? 1ull : 0ull)));
    const uint64_t kMaxScratch = 1024ull * 1024ull;
    if (step == 0ull || step > kMaxScratch || count > 65536u) return;
    uint32_t max_per_chunk = (uint32_t)(kMaxScratch / step);
    if (max_per_chunk == 0u) return;
    for (uint32_t done = 0u; done < count; ) {
        uint32_t batch = (count - done < max_per_chunk) ? (count - done) : max_per_chunk;
        uint64_t tot64 = (uint64_t)batch * step;
        bs_vk_bulk_ref_t ref;
        bs_mem_zero(NULL, &ref, sizeof(ref));
        uint32_t alloc_sz = (uint32_t)((tot64 + 15ull) & ~15ull);
        void *uma = bs_vk_fe_staging_alloc(cb->dev, alloc_sz, 16u, 4ull, 0u, &ref);
        if (!uma) return;
        bs_mem_zero(NULL, uma, alloc_sz);
        vk_cmd_query_op_t *c = (vk_cmd_query_op_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_QUERY_OP, (uint32_t)sizeof(*c));
        if (!c) return;
        c->op = VK_QOP_COPY_RESULTS; c->qp_id = qp_id; c->first = first + done; c->count = batch;
        c->flags = (uint32_t)flags; c->dst_buf_slot = bslot; c->dst_buf_gen = bgen;
        c->copy_bytes = (uint32_t)tot64; c->dst_offset = (uint64_t)off + (uint64_t)done * step;
        c->stride = (uint64_t)stride; c->scratch_ref = ref;
        done += batch;
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdUpdateBuffer(VkCommandBuffer cmd, VkBuffer dst, VkDeviceSize off,
                                             VkDeviceSize sz, const void *pData) {
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    uint32_t bslot = 0u, bgen = 0u, bsz = 0u;
    if (cb && pData && sz > 0u && bs_vk_fe_buf_resolve(dst, &bslot, &bgen, &bsz) && (uint64_t)off < (uint64_t)bsz) {
        uint64_t rem = (uint64_t)bsz - (uint64_t)off;
        uint32_t clamped = ((uint64_t)sz > rem) ? (uint32_t)rem : (uint32_t)sz;
        vk_cmd_emit_ordered_buf_write(cb, bslot, bgen, bsz, (uint32_t)off, (const uint8_t *)pData, clamped);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdFillBuffer(VkCommandBuffer cmd, VkBuffer dst, VkDeviceSize off,
                                           VkDeviceSize sz, uint32_t data) {
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    uint32_t bslot = 0u, bgen = 0u, bsz = 0u;
    if (!cb || sz == 0ull || !bs_vk_fe_buf_resolve(dst, &bslot, &bgen, &bsz)) return;
    if (sz == VK_WHOLE_SIZE) {
        if ((uint64_t)off >= (uint64_t)bsz) return;
        sz = ((uint64_t)bsz - (uint64_t)off) & ~3ull;
        if (sz == 0ull) return;
    }
    vk_cmd_fill_buf_t *c = (vk_cmd_fill_buf_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_FILL_BUF, (uint32_t)sizeof(*c));
    if (!c) return;
    c->dst_slot = bslot; c->dst_gen = bgen; c->dst_offset = (uint64_t)off;
    c->byte_size = (uint64_t)sz; c->fill_u32 = data;
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyImage(VkCommandBuffer cmd, VkImage s, VkImageLayout sl,
                                          VkImage d, VkImageLayout dl, uint32_t rc, const VkImageCopy *r) {
    (void)sl; (void)dl;
    uint32_t si = (uint32_t)(uintptr_t)s, di = (uint32_t)(uintptr_t)d;
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    if (!cb || si == 0u || di == 0u || rc == 0u || !r) return;
    for (uint32_t i = 0u; i < rc; i++) {
        vk_cmd_copy_img_t *c = (vk_cmd_copy_img_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_COPY_IMG, (uint32_t)sizeof(*c));
        if (!c) return;
        bs_vk_fe_pack_img_copy_region(c, VK_CMD_COPY_IMG, si, di,
                                      &r[i].srcSubresource, &r[i].srcOffset,
                                      &r[i].dstSubresource, &r[i].dstOffset, &r[i].extent);
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdClearDepthStencilImage(VkCommandBuffer cmd, VkImage img, VkImageLayout l,
                                                       const VkClearDepthStencilValue *v, uint32_t rc,
                                                       const VkImageSubresourceRange *r) {
    (void)l;
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    uint32_t im = (uint32_t)(uintptr_t)img;
    if (!cb || im == 0u || !v) return;
    uint32_t rcnt = (rc > 0u && r) ? rc : 1u;
    for (uint32_t ri = 0u; ri < rcnt; ri++) {
        VkImageAspectFlags am = (r && rc > 0u) ? r[ri].aspectMask : (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
        vk_cmd_clear_img_t *c = (vk_cmd_clear_img_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_CLEAR_IMG, (uint32_t)sizeof(*c));
        if (!c) return;
        c->img_slot    = im; c->img_gen = 1u; c->is_depth = 1u;
        c->aspect_mask = ((am & VK_IMAGE_ASPECT_DEPTH_BIT) ? 2u : 0u) |
                         ((am & VK_IMAGE_ASPECT_STENCIL_BIT) ? 4u : 0u);
        c->base_mip    = (r && rc > 0u) ? r[ri].baseMipLevel : 0u;
        c->mip_count   = (r && rc > 0u) ? r[ri].levelCount : 1u;
        c->base_layer  = (r && rc > 0u) ? r[ri].baseArrayLayer : 0u;
        c->layer_count = (r && rc > 0u) ? r[ri].layerCount : 1u;
        c->depth       = v->depth;
        c->stencil     = v->stencil & 0xFFu;
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdClearAttachments(VkCommandBuffer cmd, uint32_t ac, const VkClearAttachment *a,
                                                 uint32_t rc, const VkClearRect *r) {
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    if (!cb || !a || !r || ac == 0u || rc == 0u) return;
    for (uint32_t ai = 0u; ai < ac; ai++) {
        uint32_t mask = ((a[ai].aspectMask & VK_IMAGE_ASPECT_COLOR_BIT) ? 1u : 0u) |
                        ((a[ai].aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT) ? 2u : 0u) |
                        ((a[ai].aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT) ? 4u : 0u);
        if (mask == 0u) continue;
        for (uint32_t ri = 0u; ri < rc; ri++) {
            vk_cmd_clear_att_t *c = (vk_cmd_clear_att_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_CLEAR_ATT, (uint32_t)sizeof(*c));
            if (!c) return;
            c->aspect_mask = mask; c->color_attachment = a[ai].colorAttachment;
            c->base_layer = r[ri].baseArrayLayer; c->layer_count = r[ri].layerCount;
            c->rect_x = r[ri].rect.offset.x; c->rect_y = r[ri].rect.offset.y;
            c->rect_w = r[ri].rect.extent.width; c->rect_h = r[ri].rect.extent.height;
            if (mask & 1u) bs_mem_copy(NULL, c->rgba, 16u, a[ai].clearValue.color.float32, 16u);
            if (mask & 2u) c->depth   = a[ai].clearValue.depthStencil.depth;
            if (mask & 4u) c->stencil = a[ai].clearValue.depthStencil.stencil & 0xFFu;
        }
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdResolveImage(VkCommandBuffer cmd, VkImage s, VkImageLayout sl,
                                             VkImage d, VkImageLayout dl, uint32_t rc, const VkImageResolve *r) {
    (void)sl; (void)dl;
    uint32_t si = (uint32_t)(uintptr_t)s, di = (uint32_t)(uintptr_t)d;
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    if (!cb || si == 0u || di == 0u || rc == 0u || !r) return;
    for (uint32_t i = 0u; i < rc; i++) {
        vk_cmd_copy_img_t tmp;
        bs_vk_fe_pack_img_copy_region(&tmp, VK_CMD_RESOLVE_IMG, si, di,
                                      &r[i].srcSubresource, &r[i].srcOffset,
                                      &r[i].dstSubresource, &r[i].dstOffset, &r[i].extent);
        vk_cmd_resolve_img_t *c = (vk_cmd_resolve_img_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_RESOLVE_IMG, (uint32_t)sizeof(*c));
        if (!c) return;
        bs_mem_copy(NULL, c, sizeof(*c), &tmp, sizeof(*c));
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdDrawIndirect(VkCommandBuffer cmd, VkBuffer buf, VkDeviceSize off,
                                             uint32_t drawCount, uint32_t stride) {
    bs_vk_fe_cmd_draw_indirect(cmd, VK_CMD_DRAW_INDIRECT, buf, off, drawCount, stride, 16u);
}

VKAPI_ATTR void VKAPI_CALL vkCmdDispatchIndirect(VkCommandBuffer cmd, VkBuffer buf, VkDeviceSize off) {
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    uint32_t bslot = 0u, bgen = 0u;
    if (!cb || !buf || !bs_vk_fe_buf_resolve(buf, &bslot, &bgen, NULL)) return;
    vk_cmd_dispatch_indirect_t *c =
        (vk_cmd_dispatch_indirect_t *)vk_cmd_alloc_pkt_zero(cb, VK_CMD_DISPATCH_INDIRECT, (uint32_t)sizeof(*c));
    if (!c) return;
    c->buf_slot = bslot; c->buf_gen = bgen; c->byte_offset = (uint32_t)off;
}

/* ============================================================================
 * Layer-5a Exported CommandBuffer Helpers (bs_vk_fe_cmdbuf.h)
 * ============================================================================ */
void *bs_vk_fe_cmd_alloc_pkt(VkCommandBuffer cmd, uint16_t op, uint32_t bytes) {
    return vk_cmd_alloc_pkt_zero((vk_cmdbuf_obj_t *)cmd, op, bytes);
}

void bs_vk_fe_cmd_emit_hdr_only(VkCommandBuffer cmd, uint16_t op) {
    (void)vk_cmd_alloc_pkt_zero((vk_cmdbuf_obj_t *)cmd, op, (uint32_t)sizeof(vk_cmd_hdr_t));
}

void bs_vk_fe_cmd_emit_dyn_state(VkCommandBuffer cmd, const vk_cmd_set_dyn_state_t *src) {
    if (!cmd || !src) return;
    vk_cmd_set_dyn_state_t *c =
        (vk_cmd_set_dyn_state_t *)vk_cmd_alloc_pkt_zero((vk_cmdbuf_obj_t *)cmd, VK_CMD_SET_DYN_STATE, (uint32_t)sizeof(*c));
    if (!c) return;
    vk_cmd_hdr_t h = c->h;
    (void)bs_mem_copy(NULL, c, sizeof(*c), src, sizeof(*c));
    c->h = h;
}

void bs_vk_fe_cmd_emit_raster_state(VkCommandBuffer cmd, const vk_cmd_set_raster_state_t *src) {
    if (!cmd || !src) return;
    vk_cmd_set_raster_state_t *c =
        (vk_cmd_set_raster_state_t *)vk_cmd_alloc_pkt_zero((vk_cmdbuf_obj_t *)cmd, VK_CMD_SET_RASTER_STATE, (uint32_t)sizeof(*c));
    if (!c) return;
    vk_cmd_hdr_t h = c->h;
    (void)bs_mem_copy(NULL, c, sizeof(*c), src, sizeof(*c));
    c->h = h;
}

void bs_vk_fe_cmd_emit_barrier(VkCommandBuffer cb, const bs_vk_fe_barrier_desc_t *desc) {
    if (!desc) return;
    vk_cmd_emit_raw_barrier((vk_cmdbuf_obj_t *)cb, desc->wire_flags, desc->src_stage, desc->dst_stage,
                            desc->src_access, desc->dst_access, desc->dep_flags, desc->mem_cnt,
                            desc->buf_cnt, desc->img_cnt, desc->event_cnt, desc->img_slots,
                            desc->inline_imgs);
}

void bs_vk_fe_cmd_emit_dep_info2(VkCommandBuffer cb, uint32_t wire_flags,
                                 uint32_t event_cnt, const VkDependencyInfo *pDependencyInfo) {
    if (!cb || !pDependencyInfo) return;
    uint64_t src_stg = 0ull, dst_stg = 0ull, src_acc = 0ull, dst_acc = 0ull;
    for (uint32_t i = 0u; i < pDependencyInfo->memoryBarrierCount && pDependencyInfo->pMemoryBarriers; i++) {
        src_stg |= (uint64_t)pDependencyInfo->pMemoryBarriers[i].srcStageMask;
        dst_stg |= (uint64_t)pDependencyInfo->pMemoryBarriers[i].dstStageMask;
        src_acc |= (uint64_t)pDependencyInfo->pMemoryBarriers[i].srcAccessMask;
        dst_acc |= (uint64_t)pDependencyInfo->pMemoryBarriers[i].dstAccessMask;
    }
    for (uint32_t i = 0u; i < pDependencyInfo->bufferMemoryBarrierCount && pDependencyInfo->pBufferMemoryBarriers; i++) {
        src_stg |= (uint64_t)pDependencyInfo->pBufferMemoryBarriers[i].srcStageMask;
        dst_stg |= (uint64_t)pDependencyInfo->pBufferMemoryBarriers[i].dstStageMask;
        src_acc |= (uint64_t)pDependencyInfo->pBufferMemoryBarriers[i].srcAccessMask;
        dst_acc |= (uint64_t)pDependencyInfo->pBufferMemoryBarriers[i].dstAccessMask;
    }
    uint32_t img_slots[VK_WIRE_BARRIER_MAX_IMGS];
    uint32_t inline_imgs = 0u;
    for (uint32_t i = 0u; i < pDependencyInfo->imageMemoryBarrierCount && pDependencyInfo->pImageMemoryBarriers; i++) {
        src_stg |= (uint64_t)pDependencyInfo->pImageMemoryBarriers[i].srcStageMask;
        dst_stg |= (uint64_t)pDependencyInfo->pImageMemoryBarriers[i].dstStageMask;
        src_acc |= (uint64_t)pDependencyInfo->pImageMemoryBarriers[i].srcAccessMask;
        dst_acc |= (uint64_t)pDependencyInfo->pImageMemoryBarriers[i].dstAccessMask;
        uint32_t slot = (uint32_t)(uintptr_t)pDependencyInfo->pImageMemoryBarriers[i].image;
        if (inline_imgs < VK_WIRE_BARRIER_MAX_IMGS) img_slots[inline_imgs++] = slot;
        else wire_flags |= VK_WIRE_BARRIER_IMG_OVERFLOW;
    }
    vk_cmd_emit_raw_barrier((vk_cmdbuf_obj_t *)cb, wire_flags | VK_WIRE_BARRIER_SYNC2_BIT,
                            src_stg, dst_stg, src_acc, dst_acc, (uint32_t)pDependencyInfo->dependencyFlags,
                            pDependencyInfo->memoryBarrierCount, pDependencyInfo->bufferMemoryBarrierCount,
                            pDependencyInfo->imageMemoryBarrierCount, event_cnt, img_slots, inline_imgs);
}

void bs_vk_fe_cmd_emit_event_op(VkCommandBuffer cb, VkEvent ev, uint32_t set_val, uint64_t stage_mask) {
    vk_cmd_emit_event_op((vk_cmdbuf_obj_t *)cb, ev, set_val, stage_mask);
}

void bs_vk_fe_cmd_write_timestamp(VkCommandBuffer cb, VkQueryPool qp, uint32_t query, uint64_t stage_mask) {
    vk_cmd_emit_query_op((vk_cmdbuf_obj_t *)cb, qp, VK_QOP_WRITE_TIMESTAMP, query, 1u, 0u, 0u, stage_mask);
}

void bs_vk_fe_cmd_emit_query_indexed(VkCommandBuffer cb, VkQueryPool qp, uint32_t op,
                                     uint32_t query, uint32_t flags, uint32_t stream_index) {
    vk_cmd_emit_query_op((vk_cmdbuf_obj_t *)cb, qp, op, query, 1u, flags, stream_index, 0ull);
}

void bs_vk_fe_cmd_bind_vbs(VkCommandBuffer cb, const bs_vk_fe_bind_vbs_desc_t *desc) {
    if (!desc) return;
    vk_cmd_bind_vbs_raw((vk_cmdbuf_obj_t *)cb, desc->first_binding, desc->binding_count,
                        desc->buffers, desc->offsets, desc->sizes);
}

void bs_vk_fe_cmd_bind_ib_raw(VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, VkDeviceSize sz, VkIndexType it) {
    vk_cmd_bind_ib_raw((vk_cmdbuf_obj_t *)cb, buf, off, sz, it);
}

void bs_vk_fe_cmd_bind_ds_stages(VkCommandBuffer cb, const bs_vk_fe_bind_ds_desc_t *desc) {
    if (!desc) return;
    vk_cmd_bind_ds_raw((vk_cmdbuf_obj_t *)cb, (uint32_t)desc->stage_flags, 1, desc->layout,
                       desc->first_set, desc->set_count, desc->sets,
                       desc->dyn_count, desc->dyn_offsets);
}

void bs_vk_fe_cmd_draw_indirect(VkCommandBuffer cb, uint16_t op, VkBuffer buf,
                                VkDeviceSize off, uint32_t draw_count,
                                uint32_t stride, uint32_t default_stride) {
    uint32_t bslot = 0u, bgen = 0u;
    if (!cb || !buf || draw_count == 0u || !bs_vk_fe_buf_resolve(buf, &bslot, &bgen, NULL)) return;
    vk_cmd_draw_indexed_indirect_t *c =
        (vk_cmd_draw_indexed_indirect_t *)vk_cmd_alloc_pkt_zero((vk_cmdbuf_obj_t *)cb, op, (uint32_t)sizeof(*c));
    if (!c) return;
    c->buf_slot    = bslot;
    c->buf_gen     = bgen;
    c->byte_offset = (uint32_t)off;
    c->draw_count  = draw_count;
    c->stride      = stride ? stride : default_stride;
}

void bs_vk_fe_cmd_draw_indirect_count(VkCommandBuffer cb, uint16_t op, VkBuffer buf,
                                      VkDeviceSize off, VkBuffer count_buf,
                                      VkDeviceSize count_off, uint32_t max_draw_count,
                                      uint32_t stride, uint32_t default_stride) {
    uint32_t bslot = 0u, bgen = 0u, kslot = 0u, kgen = 0u;
    if (!cb || !buf || !count_buf || max_draw_count == 0u ||
        !bs_vk_fe_buf_resolve(buf, &bslot, &bgen, NULL) ||
        !bs_vk_fe_buf_resolve(count_buf, &kslot, &kgen, NULL)) return;
    vk_cmd_draw_indirect_count_t *c =
        (vk_cmd_draw_indirect_count_t *)vk_cmd_alloc_pkt_zero((vk_cmdbuf_obj_t *)cb, op, (uint32_t)sizeof(*c));
    if (!c) return;
    c->buf_slot       = bslot;
    c->buf_gen        = bgen;
    c->byte_offset    = (uint32_t)off;
    c->cnt_slot       = kslot;
    c->cnt_gen        = kgen;
    c->cnt_offset     = (uint32_t)count_off;
    c->max_draw_count = max_draw_count;
    c->stride         = stride ? stride : default_stride;
}

void bs_vk_fe_pack_img_copy_region(vk_cmd_copy_img_t *c, uint16_t op,
                                   uint32_t src_slot, uint32_t dst_slot,
                                   const VkImageSubresourceLayers *src_sub,
                                   const VkOffset3D *src_off,
                                   const VkImageSubresourceLayers *dst_sub,
                                   const VkOffset3D *dst_off,
                                   const VkExtent3D *ext) {
    if (!c) return;
    bs_mem_zero(NULL, c, sizeof(*c));
    c->h.op     = op;
    c->h.size   = (uint16_t)((sizeof(*c) + 7u) & ~7u);
    c->src_slot = src_slot; c->src_gen = 1u;
    c->dst_slot = dst_slot; c->dst_gen = 1u;
    if (src_sub) {
        c->src_mip         = src_sub->mipLevel;
        c->src_base_layer  = src_sub->baseArrayLayer;
        c->src_layer_count = src_sub->layerCount;
        c->src_aspect      = (uint32_t)src_sub->aspectMask;
    }
    if (dst_sub) {
        c->dst_mip         = dst_sub->mipLevel;
        c->dst_base_layer  = dst_sub->baseArrayLayer;
        c->dst_layer_count = dst_sub->layerCount;
        c->dst_aspect      = (uint32_t)dst_sub->aspectMask;
    }
    if (src_off) { c->src_x = src_off->x; c->src_y = src_off->y; c->src_z = src_off->z; }
    if (dst_off) { c->dst_x = dst_off->x; c->dst_y = dst_off->y; c->dst_z = dst_off->z; }
    if (ext)     { c->ext_w = ext->width; c->ext_h = ext->height; c->ext_d = ext->depth; }
}

VkDevice bs_vk_fe_cmdbuf_dev(VkCommandBuffer cmd) {
    vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cmd;
    return cb ? cb->dev : VK_NULL_HANDLE;
}

static VkResult vk_cmd_flush_submit_pkts(bs_vk_client_t *cli, vk_submit_cmdbuf_pkt_t *pkts, uint32_t *io_cnt) {
    if (*io_cnt == 0u) return VK_SUCCESS;
    int rc = bs_vk_client_send_pkt_batch(cli, VK_KIND_SUBMIT_CMDBUF, pkts,
                                         (uint32_t)sizeof(vk_submit_cmdbuf_pkt_t), *io_cnt);
    *io_cnt = 0u;
    return (rc == BS_VK_CLI_OK) ? VK_SUCCESS : VK_ERROR_DEVICE_LOST;
}

static VkResult vk_cmd_flush_par_handles(bs_vk_client_t *cli, uint64_t sn,
                                         uint32_t *par_handles, uint32_t *io_par) {
    if (*io_par == 0u) return VK_SUCCESS;
    VK_TRACE("parallel_commit count=%u sn=%llu", *io_par, (unsigned long long)sn);
    int rc = bs_vk_client_commit_parallel(cli, par_handles, *io_par, 0ull);
    *io_par = 0u;
    return (rc == BS_VK_CLI_OK) ? VK_SUCCESS : VK_ERROR_DEVICE_LOST;
}

static VkResult vk_cmd_enqueue_cb_chunks(VkDevice device, bs_vk_client_t *cli, vk_cmdbuf_obj_t *cb,
                                         vk_submit_cmdbuf_pkt_t *pkts, uint32_t *io_cnt) {
    if (cb->cb_id != 0u && cb->chunk_count == 0u) {
        if (*io_cnt == 64u && vk_cmd_flush_submit_pkts(cli, pkts, io_cnt) != VK_SUCCESS) return VK_ERROR_DEVICE_LOST;
        vk_submit_cmdbuf_pkt_t *p = &pkts[(*io_cnt)++];
        bs_mem_zero(NULL, p, sizeof(*p));
        p->cmd_ref.region_id = VK_SUBMIT_REGION_FORGE_CB;
        p->cmd_ref.flags     = cb->begin_flags;
        p->cmd_bytes         = cb->cb_id;
        return VK_SUCCESS;
    }
    for (uint32_t k = 0u; k < cb->chunk_count; k++) {
        if (cb->chunks[k].cursor == 0u) continue;
        if (*io_cnt == 64u && vk_cmd_flush_submit_pkts(cli, pkts, io_cnt) != VK_SUCCESS) return VK_ERROR_DEVICE_LOST;
        vk_submit_cmdbuf_pkt_t *p = &pkts[(*io_cnt)++];
        bs_mem_zero(NULL, p, sizeof(*p));
        p->cmd_ref.offset = cb->chunks[k].pool_offset;
        p->cmd_ref.length = cb->chunks[k].cursor;
        p->cmd_ref.flags  = cb->begin_flags;
        p->cmd_bytes      = cb->chunks[k].cursor;
        p->reserved       = (k > 0u) ? 1u : 0u;
    }
    if ((cb->begin_flags & VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT) && cb->chunk_count > 0u) {
        if (vk_cmd_flush_submit_pkts(cli, pkts, io_cnt) != VK_SUCCESS) return VK_ERROR_DEVICE_LOST;
        vk_cmd_release_pls(cb);
        vk_cmd_release_chunks(cb, bs_vk_fe_dev_live_retire_epoch(device, 2ull));
    }
    return VK_SUCCESS;
}

VkResult bs_vk_fe_cmdbuf_submit_batch(VkDevice device, uint64_t sn,
                                      uint32_t count, const VkCommandBuffer *cbs) {
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (!cli || !cbs || count == 0u) return VK_SUCCESS;
    VkResult submit_err = VK_SUCCESS;
    uint32_t par_handles[64];
    vk_submit_cmdbuf_pkt_t sub_pkts[64];
    uint32_t par_cnt = 0u, sub_cnt = 0u;
    for (uint32_t ci = 0u; ci < count && submit_err == VK_SUCCESS; ci++) {
        vk_cmdbuf_obj_t *cb = (vk_cmdbuf_obj_t *)cbs[ci];
        if (!cb) continue;
        if (cb->rec_encoded && cb->rec_handle != 0u) {
            submit_err = vk_cmd_flush_submit_pkts(cli, sub_pkts, &sub_cnt);
            if (submit_err != VK_SUCCESS) break;
            par_handles[par_cnt++] = cb->rec_handle;
            cb->rec_encoded = 0u;
            if (par_cnt == 64u) submit_err = vk_cmd_flush_par_handles(cli, sn, par_handles, &par_cnt);
            continue;
        }
        submit_err = vk_cmd_flush_par_handles(cli, sn, par_handles, &par_cnt);
        if (submit_err == VK_SUCCESS) {
            submit_err = vk_cmd_enqueue_cb_chunks(device, cli, cb, sub_pkts, &sub_cnt);
        }
    }
    if (submit_err == VK_SUCCESS) submit_err = vk_cmd_flush_submit_pkts(cli, sub_pkts, &sub_cnt);
    if (submit_err == VK_SUCCESS) submit_err = vk_cmd_flush_par_handles(cli, sn, par_handles, &par_cnt);
    return submit_err;
}
