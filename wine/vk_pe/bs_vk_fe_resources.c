/*
 * Blacksmith/wine/vk_pe/bs_vk_fe_resources.c
 * Standalone Vulkan 1.4 DeviceMemory (zero-copy UMA), Buffer, BufferView,
 * Image, ImageView, Sampler, QueryPool, and Event translation unit.
 *
 * Owns private vk_buf_obj_t, vk_mem_obj_t, vk_query_pool_obj_t,
 * and vk_event_obj_t (VkSampler is packed as a tagged non-dispatchable integer handle).
 * Communicates with the core frontend strictly via opaque-handle bs_vk_fe_api.h.
 */
#include "bs_abi_binding.h"
#include "bs_vk_fe_core.h"
#include "bs_vk_fe_resources.h"
#include "bs_vk_id_pool.h"
#include "bs_vk_os.h"
#include "bs_vk_wsi.h"

#include <stdint.h>
#include <stdlib.h>
#include "bs_bellows_mem_ops.h"
#include <string.h>

_Static_assert(VK_MEM_OPAQUE_ADDR_BASE >= BS_BDA_VA_BASE + ((uint64_t)BS_BDA_MAX_SLOTS << BS_BDA_SLOT_SHIFT),
               "BDA and opaque memory VA ranges overlap");

#define VK_TRACE(...) bs_vk_wsi_tracef(__VA_ARGS__)
#define VK_DIAG(...)  bs_vk_wsi_diagf(__VA_ARGS__)

typedef struct vk_extmem_rec {
    struct vk_extmem_rec *next;
    uint32_t              refcount;
    uint32_t              mem_id;
    uint32_t              mem_gen;
    uint64_t              byte_size;
    uint64_t              aligned_size;
    uint32_t              mem_type;
    int                   is_shared_uma;
    uint8_t              *cpu_buf;
    void                 *guest_vm_ptr;
    uint64_t              guest_vm_size;
    uint32_t              allowed_types;
    uint32_t              export_access;
    uint16_t             *export_name;
    uint32_t              kmt_res;
    uint32_t              kmt_handle;
    uint32_t              nt_res;
    uint64_t              nt_handle;
} vk_extmem_rec_t;

typedef struct vk_mem_obj {
    VkDevice         dev;
    uint32_t         mem_id;
    uint32_t         mem_gen;
    uint64_t         byte_size;
    uint64_t         aligned_size;
    uint32_t         mem_type;
    uint8_t         *cpu_buf;       /* True zero-copy shared UMA mapping (MTLBuffer.contents) */
    void            *guest_vm_ptr;  /* 32-bit WoW64 guest-VA page backing (freed frame-deferred) */
    uint64_t         guest_vm_size;
    int              is_shared_uma; /* 1 when cpu_buf is backed by Metal 4 storageModeShared */
    vk_extmem_rec_t *ext_rec;       /* Non-NULL for exported/imported shared VkDeviceMemory */
    uint64_t         map_off;
    uint64_t         map_size;
    uint32_t         map_gen;
    int              is_mapped;
} vk_mem_obj_t;

typedef struct vk_buf_obj {
    VkDevice            dev;
    bs_vk_handle_t      handle;
    uint32_t            byte_size;
    uint64_t            raw_size;
    VkBufferUsageFlags  usage;
    VkBufferCreateFlags flags;
    vk_mem_obj_t       *bound_mem;
    uint32_t            mem_offset;
} vk_buf_obj_t;

#define VK_SMP_HANDLE_TAG 0x534Du

static VkSampler vk_sampler_pack(uint32_t slot, uint32_t gen) {
    uint64_t raw = ((uint64_t)VK_SMP_HANDLE_TAG << 48) | ((uint64_t)gen << 16) | (uint64_t)(slot & 0xFFFFu);
#if UINTPTR_MAX == UINT64_MAX
    return (VkSampler)(uintptr_t)raw;
#else
    return (VkSampler)raw;
#endif
}

#define VK_QPOOL_MAGIC 0x51504F4Cu
typedef struct vk_query_pool_obj {
    uint32_t    magic;
    uint32_t    qp_id;
    VkQueryType type;
    uint32_t    count;
    uint32_t    val_count;
} vk_query_pool_obj_t;

#define VK_EVENT_MAGIC 0x45564E54u
typedef struct vk_event_obj {
    uint32_t magic;
    uint32_t ev_id;
} vk_event_obj_t;

#define VK_VM_RETIRE_SOFT_BYTES (64ull * 1024ull * 1024ull)

typedef struct vk_vm_retire_entry {
    void    *ptr;
    uint64_t byte_size;
    uint64_t retire_frame;
} vk_vm_retire_entry_t;

typedef struct vk_res_dev_state {
    bs_vk_mutex_t         vm_ret_mtx;
    vk_vm_retire_entry_t *vm_ret;
    uint32_t              vm_ret_cnt;
    uint32_t              vm_ret_cap;
    uint64_t              vm_ret_bytes;
} vk_res_dev_state_t;

typedef struct vk_res_inst_state {
    bs_vk_gen_pool_t   *vbuf_pool;
    bs_vk_gen_pool_t   *vsmp_pool;
    bs_vk_gen_pool_t   *mem_pool;
    bs_vk_pool16_t     *qp_pool;
    bs_vk_pool16_t     *ev_pool;
    bs_vk_mutex_t       ext_mtx;
    bs_vk_wsi_extmem_t *extmem;
    vk_extmem_rec_t    *ext_recs;
    uint32_t           *ext_img_bits;
    volatile int32_t    img_diag_count;
} vk_res_inst_state_t;

static void *vk_res_dev_ctor(void) {
    vk_res_dev_state_t *st = (vk_res_dev_state_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*st));
    if (!st) return NULL;
    bs_vk_mutex_init(&st->vm_ret_mtx);
    return st;
}

static void vk_res_dev_dtor(void *p) {
    vk_res_dev_state_t *st = (vk_res_dev_state_t *)p;
    if (!st) return;
    /* vkDestroyDevice calls vk_sync_drain() before substate destructors, so GPU is idle here. */
    for (uint32_t i = 0u; i < st->vm_ret_cnt; i++) {
        bs_mem_host_vm_free(NULL, st->vm_ret[i].ptr, st->vm_ret[i].byte_size);
    }
    bs_mem_host_free(NULL, st->vm_ret);
    bs_vk_mutex_destroy(&st->vm_ret_mtx);
    bs_mem_host_free(NULL, st);
}

static void *vk_res_inst_ctor(void) {
    vk_res_inst_state_t *st = (vk_res_inst_state_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*st));
    if (!st) return NULL;
    bs_vk_mutex_init(&st->ext_mtx);
    st->vbuf_pool    = bs_vk_gen_pool_create(VK_MAX_HOST_BUF, VK_WIRE_RESERVED_BUF_LO, VK_WIRE_RESERVED_BUF_HI, 256u);
    st->vsmp_pool    = bs_vk_gen_pool_create(VK_MAX_HOST_SMP, VK_WIRE_RESERVED_SMP_LO, VK_WIRE_RESERVED_SMP_HI, 128u);
    st->mem_pool     = bs_vk_gen_pool_create(VK_MAX_HOST_MEM, 0u, 0u, 64u);
    st->qp_pool      = bs_vk_pool16_create(VK_MAX_HOST_QPOOL);
    st->ev_pool      = bs_vk_pool16_create(VK_MAX_HOST_EVENT);
    st->extmem       = bs_vk_wsi_extmem_create();
    st->ext_img_bits = (uint32_t *)bs_mem_host_calloc(NULL, VK_MAX_HOST_TEX / 32u, sizeof(uint32_t));
    if (!st->vbuf_pool || !st->vsmp_pool || !st->mem_pool || !st->qp_pool || !st->ev_pool || !st->ext_img_bits) {
        bs_vk_gen_pool_destroy(st->vbuf_pool);
        bs_vk_gen_pool_destroy(st->vsmp_pool);
        bs_vk_gen_pool_destroy(st->mem_pool);
        bs_vk_pool16_destroy(st->qp_pool);
        bs_vk_pool16_destroy(st->ev_pool);
        bs_vk_wsi_extmem_destroy(st->extmem);
        bs_mem_host_free(NULL, st->ext_img_bits);
        bs_vk_mutex_destroy(&st->ext_mtx);
        bs_mem_host_free(NULL, st);
        return NULL;
    }
    return st;
}

static void vk_res_inst_dtor(void *p) {
    vk_res_inst_state_t *st = (vk_res_inst_state_t *)p;
    if (!st) return;
    vk_extmem_rec_t *cur = st->ext_recs;
    while (cur) {
        vk_extmem_rec_t *nx = cur->next;
        if (cur->guest_vm_ptr) bs_mem_host_vm_free(NULL, cur->guest_vm_ptr, cur->guest_vm_size);
        bs_vk_wsi_extmem_close_nt(cur->nt_handle);
        bs_vk_wsi_extmem_free(st->extmem, cur->kmt_res);
        bs_vk_wsi_extmem_free(st->extmem, cur->nt_res);
        bs_mem_host_free(NULL, cur->export_name);
        bs_mem_host_free(NULL, cur);
        cur = nx;
    }
    bs_vk_wsi_extmem_destroy(st->extmem);
    bs_mem_host_free(NULL, st->ext_img_bits);
    bs_vk_mutex_destroy(&st->ext_mtx);
    bs_vk_gen_pool_destroy(st->vbuf_pool);
    bs_vk_gen_pool_destroy(st->vsmp_pool);
    bs_vk_gen_pool_destroy(st->mem_pool);
    bs_vk_pool16_destroy(st->qp_pool);
    bs_vk_pool16_destroy(st->ev_pool);
    bs_mem_host_free(NULL, st);
}

static vk_res_dev_state_t *vk_res_dev(VkDevice dev) {
    return (vk_res_dev_state_t *)bs_vk_fe_dev_substate(dev, BS_VK_FE_DEV_SUB_RES, vk_res_dev_ctor, vk_res_dev_dtor);
}

static vk_res_inst_state_t *vk_res_inst(VkDevice dev) {
    return (vk_res_inst_state_t *)bs_vk_fe_dev_inst_substate(dev, BS_VK_FE_INST_SUB_RES, vk_res_inst_ctor, vk_res_inst_dtor);
}

/* ============================================================================
 * Buffers & BufferViews
 * ============================================================================ */
static VkResult vk_buf_alloc_handle(VkDevice device, const VkBufferCreateInfo *ci, bs_vk_handle_t *out) {
    out->slot = 0u; out->gen = 0u;
    vk_res_inst_state_t *is = vk_res_inst(device);
    if (!is || !is->vbuf_pool) return VK_ERROR_TOO_MANY_OBJECTS;
    uint64_t req_addr = 0ull;
    const VkBufferOpaqueCaptureAddressCreateInfo *oci = (const VkBufferOpaqueCaptureAddressCreateInfo *)
        bs_vk_fe_find_pnext_const(ci->pNext, VK_STRUCTURE_TYPE_BUFFER_OPAQUE_CAPTURE_ADDRESS_CREATE_INFO);
    if (oci && oci->opaqueCaptureAddress != 0ull) req_addr = oci->opaqueCaptureAddress;
    if (req_addr == 0ull) {
        const VkBufferDeviceAddressCreateInfoEXT *eci = (const VkBufferDeviceAddressCreateInfoEXT *)
            bs_vk_fe_find_pnext_const(ci->pNext, VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_CREATE_INFO_EXT);
        if (eci && eci->deviceAddress != 0ull) req_addr = (uint64_t)eci->deviceAddress;
    }
    if (req_addr != 0ull) {
        if (req_addr < BS_BDA_VA_BASE) return VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS;
        uint64_t rel  = req_addr - BS_BDA_VA_BASE;
        uint64_t slot = rel >> BS_BDA_SLOT_SHIFT;
        if ((rel & BS_BDA_OFF_MASK) != 0ull || slot == 0ull || slot >= (uint64_t)VK_MAX_HOST_BUF) {
            return VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS;
        }
        *out = bs_vk_gen_pool_claim(is->vbuf_pool, (uint32_t)slot);
        return (out->slot != 0u) ? VK_SUCCESS : VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS;
    }
    *out = (ci->flags & VK_BUFFER_CREATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT)
               ? bs_vk_gen_pool_alloc_top(is->vbuf_pool)
               : bs_vk_gen_pool_alloc(is->vbuf_pool);
    return (out->slot != 0u) ? VK_SUCCESS : VK_ERROR_TOO_MANY_OBJECTS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateBuffer(VkDevice device, const VkBufferCreateInfo *ci,
                                              const VkAllocationCallbacks *al, VkBuffer *pBuf) {
    (void)al;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (!cli || !ci || !pBuf) return VK_ERROR_INITIALIZATION_FAILED;
    vk_buf_obj_t *b = (vk_buf_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(vk_buf_obj_t));
    if (!b) return VK_ERROR_OUT_OF_HOST_MEMORY;
    b->dev = device;
    VkResult hrc = vk_buf_alloc_handle(device, ci, &b->handle);
    if (hrc != VK_SUCCESS) {
        bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_VK_ERROR, VK_FE_OP_CREATE_BUFFER,
                                  0u, (uint32_t)ci->usage, (uint32_t)(int32_t)hrc);
        bs_mem_host_free(NULL, b);
        return hrc;
    }
    b->byte_size = (ci->size > 0xFFFFFFFCull) ? 0xFFFFFFFCu : (uint32_t)ci->size;
    b->raw_size  = (uint64_t)ci->size;
    b->usage     = ci->usage;
    b->flags     = ci->flags;

    vk_create_buf_pkt_t pkt;
    bs_mem_zero(NULL, &pkt, sizeof(pkt));
    pkt.slot      = b->handle.slot;
    pkt.gen       = b->handle.gen;
    pkt.byte_size = b->byte_size ? ((b->byte_size + 3u) & ~3u) : 256u;
    pkt.usage     = b->usage;
    if (bs_vk_client_send_pkt(cli, VK_KIND_CREATE_BUFFER, &pkt, (uint32_t)sizeof(pkt)) != BS_VK_CLI_OK) {
        if (vk_res_inst(device)) bs_vk_gen_pool_free(vk_res_inst(device)->vbuf_pool, b->handle.slot);
        bs_mem_host_free(NULL, b);
        return VK_ERROR_DEVICE_LOST;
    }

    *pBuf = (VkBuffer)(uintptr_t)b;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyBuffer(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks *al) {
    (void)al;
    vk_buf_obj_t *b = (vk_buf_obj_t *)(uintptr_t)buffer;
    if (!b) return;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    bs_vk_client_send_destroy_res(cli, 0u, b->handle.slot, b->handle.gen);
    if (vk_res_inst(device)) bs_vk_gen_pool_free(vk_res_inst(device)->vbuf_pool, b->handle.slot);
    bs_mem_host_free(NULL, b);
}

VKAPI_ATTR void VKAPI_CALL vkGetBufferMemoryRequirements(VkDevice d, VkBuffer buf, VkMemoryRequirements *req) {
    vk_buf_obj_t *b = (vk_buf_obj_t *)(uintptr_t)buf;
    if (!req) return;
    vk_ask_mem_req_in_t in;
    bs_mem_zero(NULL, &in, sizeof(in));
    in.kind      = 0u;
    in.byte_size = b ? (b->raw_size ? b->raw_size : (uint64_t)b->byte_size) : 0ull;
    in.usage     = b ? (uint32_t)b->usage : 0u;
    in.flags     = b ? (uint32_t)b->flags : 0u;
    bs_vk_fe_query_mem_req(d, &in, req);
}

VKAPI_ATTR void VKAPI_CALL vkGetBufferMemoryRequirements2(VkDevice d, const VkBufferMemoryRequirementsInfo2 *info,
                                                          VkMemoryRequirements2 *req) {
    if (!info || !req) return;
    vkGetBufferMemoryRequirements(d, info->buffer, &req->memoryRequirements);
    bs_vk_fe_fill_mem_req2_pnext(req);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateBufferView(VkDevice d, const VkBufferViewCreateInfo *ci,
                                                  const VkAllocationCallbacks *a, VkBufferView *v) {
    (void)a;
    if (!v || !ci) return VK_SUCCESS;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(d);
    if (!cli) return VK_ERROR_INITIALIZATION_FAILED;
    vk_buf_obj_t *buf = (vk_buf_obj_t *)(uintptr_t)ci->buffer;
    uint32_t vid = bs_vk_fe_alloc_id(d, VK_ALLOC_ID_TEX);
    if (vid == 0u) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    uint32_t off = (uint32_t)ci->offset;
    uint32_t rng = (ci->range == VK_WHOLE_SIZE || ci->range == 0u)
                     ? ((buf && buf->byte_size > off) ? (buf->byte_size - off) : 4u)
                     : (uint32_t)ci->range;
    if (buf) {
        vk_create_bufview_pkt_t pkt;
        bs_mem_zero(NULL, &pkt, sizeof(pkt));
        pkt.tex_slot     = vid;
        pkt.tex_gen      = 1u;
        pkt.buf_slot     = buf->handle.slot;
        pkt.buf_gen      = buf->handle.gen;
        pkt.byte_offset  = off;
        pkt.pixel_format = (uint32_t)ci->format;
        pkt.reserved     = rng;
        if (bs_vk_client_send_pkt(cli, VK_KIND_CREATE_BUFVIEW, &pkt, (uint32_t)sizeof(pkt)) != BS_VK_CLI_OK) {
            bs_vk_client_send_destroy_res(cli, 1u, vid, 1u);
            *v = VK_NULL_HANDLE;
            return VK_ERROR_DEVICE_LOST;
        }
    }
    *v = (VkBufferView)(uintptr_t)vid;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyBufferView(VkDevice d, VkBufferView v, const VkAllocationCallbacks *a) {
    (void)a;
    uint32_t vid = (uint32_t)(uintptr_t)v;
    if (vid == 0u) return;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(d);
    bs_vk_client_send_destroy_res(cli, 1u, vid, 1u);
}

/* ============================================================================
 * DeviceMemory (Zero-Copy Metal 4 Shared UMA)
 * ============================================================================ */
static void vk_mem_send_destroy(bs_vk_client_t *cli, uint32_t mem_id, uint32_t mem_gen) {
    if (!cli || mem_id == 0u) return;
    vk_mem_ctrl_pkt_t mc;
    bs_mem_zero(NULL, &mc, sizeof(mc));
    mc.op      = VK_MEM_CTRL_DESTROY_MEM;
    mc.mem_id  = mem_id;
    mc.mem_gen = mem_gen;
    (void)bs_vk_client_send_pkt(cli, VK_KIND_MEM_CTRL, &mc, (uint32_t)sizeof(mc));
}

static void vk_res_reclaim_vm_retired(VkDevice device, int drain_all) {
    vk_res_dev_state_t *ds = vk_res_dev(device);
    bs_vk_client_t *cli    = bs_vk_fe_dev_cli(device);
    if (!ds || !cli) return;
    if (drain_all) bs_vk_client_wait_idle(cli, 5000u);
    uint64_t done_fn = drain_all ? UINT64_MAX : bs_vk_client_done_frame(cli);

    vk_vm_retire_entry_t batch[32];
    for (;;) {
        uint32_t bn = 0u;
        bs_vk_mutex_lock(&ds->vm_ret_mtx);
        uint32_t keep = 0u;
        for (uint32_t i = 0u; i < ds->vm_ret_cnt; i++) {
            vk_vm_retire_entry_t e = ds->vm_ret[i];
            if ((drain_all || e.retire_frame <= done_fn) && bn < 32u) {
                batch[bn++] = e;
                ds->vm_ret_bytes = (ds->vm_ret_bytes > e.byte_size)
                                       ? (ds->vm_ret_bytes - e.byte_size) : 0ull;
            } else {
                ds->vm_ret[keep++] = e;
            }
        }
        ds->vm_ret_cnt = keep;
        bs_vk_mutex_unlock(&ds->vm_ret_mtx);
        if (bn == 0u) break;
        for (uint32_t i = 0u; i < bn; i++) {
            bs_mem_host_vm_free(NULL, batch[i].ptr, batch[i].byte_size);
        }
    }
}

static void vk_res_enqueue_vm_retire(VkDevice device, void *ptr, uint64_t byte_size) {
    if (!ptr || byte_size == 0ull) return;
    vk_res_dev_state_t *ds = vk_res_dev(device);
    bs_vk_client_t *cli    = bs_vk_fe_dev_cli(device);
    if (!ds || !cli) {
        bs_mem_host_vm_free(NULL, ptr, byte_size);
        return;
    }
    vk_res_reclaim_vm_retired(device, 0);
    uint64_t retire_fn = bs_vk_fe_dev_live_retire_epoch(device, 2ull);

    bs_vk_mutex_lock(&ds->vm_ret_mtx);
    int over_soft = (ds->vm_ret_bytes + byte_size > VK_VM_RETIRE_SOFT_BYTES && ds->vm_ret_cnt > 0u);
    bs_vk_mutex_unlock(&ds->vm_ret_mtx);
    if (over_soft) vk_res_reclaim_vm_retired(device, 1);

    int queued = 0;
    bs_vk_mutex_lock(&ds->vm_ret_mtx);
    if (ds->vm_ret_cnt >= ds->vm_ret_cap) {
        uint32_t ncap = ds->vm_ret_cap ? (ds->vm_ret_cap * 2u) : 64u;
        vk_vm_retire_entry_t *na = (vk_vm_retire_entry_t *)bs_mem_host_realloc(
            NULL, ds->vm_ret, (uint64_t)ncap * sizeof(*na), 16u);
        if (na) {
            ds->vm_ret     = na;
            ds->vm_ret_cap = ncap;
        }
    }
    if (ds->vm_ret_cnt < ds->vm_ret_cap) {
        ds->vm_ret[ds->vm_ret_cnt++] = (vk_vm_retire_entry_t){ ptr, byte_size, retire_fn };
        ds->vm_ret_bytes += byte_size;
        queued = 1;
    }
    bs_vk_mutex_unlock(&ds->vm_ret_mtx);

    if (!queued) {
        bs_vk_client_wait_idle(cli, 5000u);
        bs_mem_host_vm_free(NULL, ptr, byte_size);
    }
}

static int vk_mem_init_shared_uma(VkDevice device, vk_mem_obj_t *m) {
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (!cli || !m) return 0;
    if (m->is_shared_uma && m->cpu_buf) return 1;
    uint64_t raw_sz = m->byte_size ? m->byte_size : 4096ull;

    void    *guest_vm    = NULL;
    uint64_t guest_vm_sz = 0ull;
    if (bs_vk_os_needs_guest_uma_backing()) {
        vk_res_reclaim_vm_retired(device, 0);
        guest_vm = bs_mem_host_vm_alloc(NULL, raw_sz, &guest_vm_sz);
        if (!guest_vm) {
            vk_res_reclaim_vm_retired(device, 1);
            guest_vm = bs_mem_host_vm_alloc(NULL, raw_sz, &guest_vm_sz);
            if (!guest_vm) return 0;
        }
    }

    /* Direct in-process Blacksmith zero-copy UMA: on 64-bit, host_ptr==0 allocates a native
     * Metal 4 storageModeShared buffer; on 32-bit WoW64, host_ptr wraps guest_vm zero-copy. */
    vk_mem_ctrl_pkt_t mc;
    bs_mem_zero(NULL, &mc, sizeof(mc));
    mc.op        = VK_MEM_CTRL_CREATE_SHARED;
    mc.mem_id    = m->mem_id;
    mc.mem_gen   = m->mem_gen;
    mc.byte_size = guest_vm ? guest_vm_sz : raw_sz;
    mc.host_ptr  = (uint64_t)(uintptr_t)guest_vm;
    if (bs_vk_client_exec(cli, VK_KIND_MEM_CTRL, &mc, (uint32_t)sizeof(mc),
                          NULL, 0u, NULL) != BS_VK_CLI_OK) {
        if (guest_vm) bs_mem_host_vm_free(NULL, guest_vm, guest_vm_sz);
        return 0;
    }
    uint64_t actual_sz = 0ull;
    void *ptr = bs_vk_client_map_mem_uma(cli, m->mem_id, &actual_sz);
    if (!ptr) {
        vk_mem_send_destroy(cli, m->mem_id, m->mem_gen);
        if (guest_vm) {
            bs_vk_client_wait_idle(cli, 5000u);
            bs_mem_host_vm_free(NULL, guest_vm, guest_vm_sz);
        }
        return 0;
    }
    m->cpu_buf       = (uint8_t *)ptr;
    m->guest_vm_ptr  = guest_vm;
    m->guest_vm_size = guest_vm_sz;
    m->aligned_size  = actual_sz ? actual_sz : (guest_vm ? guest_vm_sz : raw_sz);
    m->is_shared_uma = 1;
    return 1;
}

static void vk_send_sync_bound_img(VkDevice device, uint32_t mem_id, uint32_t mem_gen) {
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (!cli || mem_id == 0u) return;
    vk_mem_ctrl_pkt_t mc;
    bs_mem_zero(NULL, &mc, sizeof(mc));
    mc.op      = VK_MEM_CTRL_SYNC_BOUND_IMG;
    mc.mem_id  = mem_id;
    mc.mem_gen = mem_gen;
    (void)bs_vk_client_send_pkt(cli, VK_KIND_MEM_CTRL, &mc, (uint32_t)sizeof(mc));
}

static VkResult vk_mem_alloc_handle(VkDevice device, const VkMemoryAllocateInfo *ai, bs_vk_handle_t *out) {
    out->slot = 0u; out->gen = 0u;
    vk_res_inst_state_t *is = vk_res_inst(device);
    if (!is || !is->mem_pool) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    const VkMemoryOpaqueCaptureAddressAllocateInfo *oci = ai ? (const VkMemoryOpaqueCaptureAddressAllocateInfo *)
        bs_vk_fe_find_pnext_const(ai->pNext, VK_STRUCTURE_TYPE_MEMORY_OPAQUE_CAPTURE_ADDRESS_ALLOCATE_INFO) : NULL;
    if (oci && oci->opaqueCaptureAddress != 0ull) {
        uint64_t addr = oci->opaqueCaptureAddress;
        if (addr < VK_MEM_OPAQUE_ADDR_BASE) return VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS;
        uint64_t rel = addr - VK_MEM_OPAQUE_ADDR_BASE;
        uint64_t id  = rel >> 32;
        if ((rel & 0xFFFFFFFFull) != 0ull || id == 0ull || id >= (uint64_t)VK_MAX_HOST_MEM) {
            return VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS;
        }
        *out = bs_vk_gen_pool_claim(is->mem_pool, (uint32_t)id);
        return (out->slot != 0u) ? VK_SUCCESS : VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS;
    }
    const VkMemoryAllocateFlagsInfo *fi = ai ? (const VkMemoryAllocateFlagsInfo *)
        bs_vk_fe_find_pnext_const(ai->pNext, VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO) : NULL;
    int is_cr = (fi && (fi->flags & VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT)) ? 1 : 0;
    *out = is_cr ? bs_vk_gen_pool_alloc_top(is->mem_pool) : bs_vk_gen_pool_alloc(is->mem_pool);
    return (out->slot != 0u) ? VK_SUCCESS : VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

#define VK_EXTMEM_WIN32_MASK \
    ((uint32_t)(VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT | VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT))

static uint16_t *vk_u16_dup(const uint16_t *src) {
    if (!src || src[0] == 0u) return NULL;
    size_t n = 0u;
    while (n < 255u && src[n] != 0u) n++;
    uint16_t *dst = (uint16_t *)bs_mem_host_alloc(NULL, (n + 1u) * sizeof(uint16_t), 4u);
    if (!dst) return NULL;
    (void)bs_mem_copy(NULL, dst, n * sizeof(uint16_t), src, n * sizeof(uint16_t));
    dst[n] = 0u;
    return dst;
}

static int vk_u16_eq(const uint16_t *a, const uint16_t *b) {
    if (!a || !b) return 0;
    for (size_t i = 0u; i < 256u; i++) {
        if (a[i] != b[i]) return 0;
        if (a[i] == 0u) return 1;
    }
    return 0;
}

static vk_extmem_rec_t *vk_extmem_find_locked(vk_res_inst_state_t *is, uint32_t handle_type,
                                              uint64_t handle, const uint16_t *name) {
    for (vk_extmem_rec_t *r = is->ext_recs; r; r = r->next) {
        if ((r->allowed_types & handle_type) == 0u) continue;
        if (handle_type == VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT) {
            if (handle != 0ull && (uint64_t)r->kmt_handle == handle) return r;
        } else if (handle_type == VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT) {
            if (handle != 0ull && bs_vk_wsi_extmem_same_nt(handle, r->nt_handle)) return r;
            if (handle == 0ull && name && r->export_name && vk_u16_eq(name, r->export_name)) return r;
        }
    }
    return NULL;
}

static VkResult vk_mem_alloc_import_win32(VkDevice device, const bs_vk_wsi_win32_mem_pnext_t *w32,
                                          VkDeviceMemory *pMem) {
    vk_res_inst_state_t *is = vk_res_inst(device);
    uint32_t ht = w32->import_type;
    if (!is || !bs_vk_wsi_extmem_supported() || (ht & ~VK_EXTMEM_WIN32_MASK) != 0u ||
        (ht & (ht - 1u)) != 0u || (w32->import_handle == 0ull && !w32->import_name)) {
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    }
    bs_vk_mutex_lock(&is->ext_mtx);
    vk_extmem_rec_t *rec = vk_extmem_find_locked(is, ht, w32->import_handle, w32->import_name);
    if (rec) rec->refcount++;
    bs_vk_mutex_unlock(&is->ext_mtx);
    if (!rec) return VK_ERROR_INVALID_EXTERNAL_HANDLE;

    vk_mem_obj_t *m = (vk_mem_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*m));
    if (!m) {
        bs_vk_mutex_lock(&is->ext_mtx);
        if (rec->refcount > 0u) rec->refcount--;
        bs_vk_mutex_unlock(&is->ext_mtx);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    m->dev           = device;
    m->mem_id        = rec->mem_id;
    m->mem_gen       = rec->mem_gen;
    m->byte_size     = rec->byte_size;
    m->aligned_size  = rec->aligned_size;
    m->mem_type      = rec->mem_type;
    m->cpu_buf       = rec->cpu_buf;
    m->is_shared_uma = rec->is_shared_uma;
    m->ext_rec       = rec;
    *pMem = (VkDeviceMemory)(uintptr_t)m;
    return VK_SUCCESS;
}

static VkResult vk_mem_attach_export(VkDevice device, vk_mem_obj_t *m, uint32_t exp_types,
                                     const bs_vk_wsi_win32_mem_pnext_t *w32) {
    vk_res_inst_state_t *is = vk_res_inst(device);
    if (!is || !bs_vk_wsi_extmem_supported() || (exp_types & ~VK_EXTMEM_WIN32_MASK) != 0u) {
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    }
    vk_extmem_rec_t *rec = (vk_extmem_rec_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*rec));
    if (!rec) return VK_ERROR_OUT_OF_HOST_MEMORY;
    rec->refcount      = 1u;
    rec->mem_id        = m->mem_id;
    rec->mem_gen       = m->mem_gen;
    rec->byte_size     = m->byte_size;
    rec->aligned_size  = m->aligned_size;
    rec->mem_type      = m->mem_type;
    rec->is_shared_uma = m->is_shared_uma;
    rec->cpu_buf       = m->cpu_buf;
    rec->allowed_types = exp_types;
    rec->export_access = w32->export_access;
    rec->export_name   = vk_u16_dup(w32->export_name);

    int ok = 1;
    if (exp_types & VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT) {
        ok = bs_vk_wsi_extmem_alloc(is->extmem, m->byte_size, 0, NULL, 0u, NULL,
                                    &rec->kmt_res, &rec->kmt_handle, NULL);
    }
    if (ok && (exp_types & VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT)) {
        ok = bs_vk_wsi_extmem_alloc(is->extmem, m->byte_size, 1, w32->export_sec_attr,
                                    w32->export_access, w32->export_name,
                                    &rec->nt_res, NULL, &rec->nt_handle);
    }
    if (!ok) {
        bs_vk_wsi_extmem_close_nt(rec->nt_handle);
        bs_vk_wsi_extmem_free(is->extmem, rec->kmt_res);
        bs_vk_wsi_extmem_free(is->extmem, rec->nt_res);
        bs_mem_host_free(NULL, rec->export_name);
        bs_mem_host_free(NULL, rec);
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    rec->guest_vm_ptr  = m->guest_vm_ptr;
    rec->guest_vm_size = m->guest_vm_size;
    m->guest_vm_ptr    = NULL;
    m->guest_vm_size   = 0ull;
    bs_vk_mutex_lock(&is->ext_mtx);
    rec->next    = is->ext_recs;
    is->ext_recs = rec;
    bs_vk_mutex_unlock(&is->ext_mtx);
    m->ext_rec = rec;
    return VK_SUCCESS;
}

static void vk_mem_release_ext_rec(VkDevice d, vk_extmem_rec_t *rec) {
    vk_res_inst_state_t *is = (d != VK_NULL_HANDLE) ? vk_res_inst(d) : NULL;
    if (!is) return;
    int last = 0;
    bs_vk_mutex_lock(&is->ext_mtx);
    if (rec->refcount > 0u) rec->refcount--;
    if (rec->refcount == 0u) {
        last = 1;
        vk_extmem_rec_t **pp = &is->ext_recs;
        while (*pp) {
            if (*pp == rec) { *pp = rec->next; break; }
            pp = &(*pp)->next;
        }
    }
    bs_vk_mutex_unlock(&is->ext_mtx);
    if (!last) return;
    if (rec->mem_id != 0u) {
        vk_mem_send_destroy(bs_vk_fe_dev_cli(d), rec->mem_id, rec->mem_gen);
        bs_vk_gen_pool_free(is->mem_pool, rec->mem_id);
    }
    if (rec->guest_vm_ptr) vk_res_enqueue_vm_retire(d, rec->guest_vm_ptr, rec->guest_vm_size);
    bs_vk_wsi_extmem_close_nt(rec->nt_handle);
    bs_vk_wsi_extmem_free(is->extmem, rec->kmt_res);
    bs_vk_wsi_extmem_free(is->extmem, rec->nt_res);
    bs_mem_host_free(NULL, rec->export_name);
    bs_mem_host_free(NULL, rec);
}

VkResult bs_vk_fe_mem_get_win32_handle(VkDevice dev, VkDeviceMemory mem,
                                       uint32_t handle_type, uint64_t *out_handle) {
    if (out_handle) *out_handle = 0ull;
    vk_mem_obj_t *m = (vk_mem_obj_t *)(uintptr_t)mem;
    if (!dev || !m || !m->ext_rec || !out_handle || (m->ext_rec->allowed_types & handle_type) == 0u) {
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    }
    if (handle_type == VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT) {
        if (m->ext_rec->kmt_handle == 0u) return VK_ERROR_INVALID_EXTERNAL_HANDLE;
        *out_handle = (uint64_t)m->ext_rec->kmt_handle;
        return VK_SUCCESS;
    }
    if (handle_type == VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT) {
        return bs_vk_wsi_extmem_dup_nt(m->ext_rec->nt_handle, NULL, m->ext_rec->export_access, out_handle)
                   ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    return VK_ERROR_INVALID_EXTERNAL_HANDLE;
}

VkResult bs_vk_fe_mem_query_win32_handle(VkDevice dev, uint32_t handle_type,
                                         uint64_t handle, uint32_t *out_mem_type_bits) {
    if (out_mem_type_bits) *out_mem_type_bits = 0u;
    vk_res_inst_state_t *is = dev ? vk_res_inst(dev) : NULL;
    if (!is || !out_mem_type_bits || handle == 0ull || (handle_type & ~VK_EXTMEM_WIN32_MASK) != 0u ||
        (handle_type & (handle_type - 1u)) != 0u) {
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    }
    bs_vk_mutex_lock(&is->ext_mtx);
    vk_extmem_rec_t *rec = vk_extmem_find_locked(is, handle_type, handle, NULL);
    bs_vk_mutex_unlock(&is->ext_mtx);
    if (!rec) return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    *out_mem_type_bits = 0x7u;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkAllocateMemory(VkDevice device, const VkMemoryAllocateInfo *ai,
                                                const VkAllocationCallbacks *al, VkDeviceMemory *pMem) {
    (void)al;
    if (!pMem) return VK_ERROR_INITIALIZATION_FAILED;
    *pMem = VK_NULL_HANDLE;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (!cli) return VK_ERROR_INITIALIZATION_FAILED;

    bs_vk_wsi_win32_mem_pnext_t w32;
    bs_vk_wsi_parse_win32_mem_pnext(ai ? ai->pNext : NULL, &w32);
    if (w32.import_type != 0u) return vk_mem_alloc_import_win32(device, &w32, pMem);

    const VkExportMemoryAllocateInfo *emai = ai ? (const VkExportMemoryAllocateInfo *)
        bs_vk_fe_find_pnext_const(ai->pNext, VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO) : NULL;
    uint32_t exp_types = emai ? (uint32_t)emai->handleTypes : 0u;
    if (exp_types != 0u && (!bs_vk_wsi_extmem_supported() || (exp_types & ~VK_EXTMEM_WIN32_MASK) != 0u)) {
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    }

    uint64_t raw_sz = ai ? (uint64_t)ai->allocationSize : 4096ull;
    VK_TRACE("vkAllocateMemory sz=%llu type=%u tid=%llu",
             (unsigned long long)raw_sz,
             ai ? ai->memoryTypeIndex : 99u, (unsigned long long)bs_vk_os_tid());
    vk_mem_obj_t *m = (vk_mem_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(vk_mem_obj_t));
    if (!m) return VK_ERROR_OUT_OF_HOST_MEMORY;
    m->dev       = device;
    m->byte_size = raw_sz;
    m->mem_type  = ai ? ai->memoryTypeIndex : 0u;
    bs_vk_handle_t mh;
    VkResult mrc = vk_mem_alloc_handle(device, ai, &mh);
    m->mem_id    = mh.slot;
    m->mem_gen   = mh.gen;
    if (mrc != VK_SUCCESS) {
        bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_VK_ERROR, VK_FE_OP_ALLOC_MEMORY,
                                  m->mem_type, 0u, (uint32_t)mrc);
        bs_mem_host_free(NULL, m);
        return mrc;
    }

    if (bs_vk_fe_dev_mem_type_is_host_visible(device, m->mem_type)) {
        if (!vk_mem_init_shared_uma(device, m)) {
            bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_VK_ERROR, VK_FE_OP_ALLOC_MEMORY,
                                      m->mem_id, m->mem_gen, (uint32_t)VK_ERROR_OUT_OF_DEVICE_MEMORY);
            if (vk_res_inst(device)) bs_vk_gen_pool_free(vk_res_inst(device)->mem_pool, m->mem_id);
            bs_mem_host_free(NULL, m);
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
    } else {
        vk_mem_ctrl_pkt_t mc;
        bs_mem_zero(NULL, &mc, sizeof(mc));
        mc.op        = VK_MEM_CTRL_CREATE_DEV;
        mc.mem_id    = m->mem_id;
        mc.mem_gen   = m->mem_gen;
        mc.byte_size = raw_sz;
        if (bs_vk_client_send_pkt(cli, VK_KIND_MEM_CTRL, &mc, (uint32_t)sizeof(mc)) != BS_VK_CLI_OK) {
            bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_VK_ERROR, VK_FE_OP_ALLOC_MEMORY,
                                      m->mem_id, m->mem_gen, (uint32_t)VK_ERROR_OUT_OF_DEVICE_MEMORY);
            if (vk_res_inst(device)) bs_vk_gen_pool_free(vk_res_inst(device)->mem_pool, m->mem_id);
            bs_mem_host_free(NULL, m);
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
    }
    if (exp_types != 0u) {
        VkResult erc = vk_mem_attach_export(device, m, exp_types, &w32);
        if (erc != VK_SUCCESS) {
            vkFreeMemory(device, (VkDeviceMemory)(uintptr_t)m, NULL);
            return erc;
        }
    }

    *pMem = (VkDeviceMemory)(uintptr_t)m;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkFreeMemory(VkDevice d, VkDeviceMemory mem, const VkAllocationCallbacks *a) {
    (void)a;
    vk_mem_obj_t *m = (vk_mem_obj_t *)(uintptr_t)mem;
    if (!m) return;
    if (m->ext_rec) {
        vk_mem_release_ext_rec(d, m->ext_rec);
        m->ext_rec = NULL;
        m->cpu_buf = NULL;
        bs_mem_host_free(NULL, m);
        return;
    }
    if (d != VK_NULL_HANDLE && m->mem_id != 0u) {
        vk_mem_send_destroy(bs_vk_fe_dev_cli(d), m->mem_id, m->mem_gen);
        if (vk_res_inst(d)) bs_vk_gen_pool_free(vk_res_inst(d)->mem_pool, m->mem_id);
    }
    if (m->guest_vm_ptr) {
        if (d != VK_NULL_HANDLE) vk_res_enqueue_vm_retire(d, m->guest_vm_ptr, m->guest_vm_size);
        else bs_mem_host_vm_free(NULL, m->guest_vm_ptr, m->guest_vm_size);
        m->guest_vm_ptr  = NULL;
        m->guest_vm_size = 0ull;
    }
    /* Direct Metal 4 UMA buffer is owned and released by core_resource on VK_MEM_CTRL_DESTROY_MEM. */
    m->cpu_buf = NULL;
    bs_mem_host_free(NULL, m);
}

VKAPI_ATTR VkResult VKAPI_CALL vkBindBufferMemory(VkDevice d, VkBuffer buf, VkDeviceMemory mem, VkDeviceSize off) {
    vk_buf_obj_t *b = (vk_buf_obj_t *)(uintptr_t)buf;
    vk_mem_obj_t *m = (vk_mem_obj_t *)(uintptr_t)mem;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(d);
    if (cli && b && m) {
        b->bound_mem  = m;
        b->mem_offset = (uint32_t)off;
        vk_mem_ctrl_pkt_t mc;
        bs_mem_zero(NULL, &mc, sizeof(mc));
        mc.op         = VK_MEM_CTRL_BIND_BUF;
        mc.mem_id     = m->mem_id;
        mc.mem_gen    = m->mem_gen;
        mc.vbuf_id    = b->handle.slot;
        mc.vbuf_gen   = b->handle.gen;
        mc.mem_offset = (uint64_t)off;
        if (bs_vk_client_send_pkt(cli, VK_KIND_MEM_CTRL, &mc, (uint32_t)sizeof(mc)) != BS_VK_CLI_OK) {
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkMapMemory(VkDevice device, VkDeviceMemory mem, VkDeviceSize offset,
                                           VkDeviceSize size, VkMemoryMapFlags flags, void **ppData) {
    (void)flags;
    vk_mem_obj_t *m = (vk_mem_obj_t *)(uintptr_t)mem;
    if (!m || !ppData) return VK_ERROR_MEMORY_MAP_FAILED;
    if (!m->cpu_buf) {
        if (!vk_mem_init_shared_uma(device, m)) {
            *ppData = NULL;
            return VK_ERROR_MEMORY_MAP_FAILED;
        }
    }
    m->map_off   = (uint64_t)offset;
    m->map_size  = (size == VK_WHOLE_SIZE || size == 0u)
                     ? ((m->byte_size > m->map_off) ? (m->byte_size - m->map_off) : 0ull)
                     : (uint64_t)size;
    m->map_gen++;
    m->is_mapped = 1;
    *ppData = m->cpu_buf + (size_t)offset;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkUnmapMemory(VkDevice device, VkDeviceMemory mem) {
    vk_mem_obj_t *m = (vk_mem_obj_t *)(uintptr_t)mem;
    if (!m) return;
    m->is_mapped = 0;
    vk_send_sync_bound_img(device, m->mem_id, m->mem_gen);
}

VKAPI_ATTR VkResult VKAPI_CALL vkFlushMappedMemoryRanges(VkDevice d, uint32_t c, const VkMappedMemoryRange *r) {
    if (d == VK_NULL_HANDLE || !r) return VK_SUCCESS;
    for (uint32_t i = 0u; i < c; i++) {
        vk_mem_obj_t *m = (vk_mem_obj_t *)(uintptr_t)r[i].memory;
        if (m) vk_send_sync_bound_img(d, m->mem_id, m->mem_gen);
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkInvalidateMappedMemoryRanges(VkDevice d, uint32_t c, const VkMappedMemoryRange *r) {
    (void)d; (void)c; (void)r;
    /* Apple Silicon UMA (MTLResourceStorageModeShared) is hardware cache-coherent with CPU. */
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceMemoryCommitment(VkDevice d, VkDeviceMemory m, VkDeviceSize *p) {
    (void)d; (void)m;
    if (p) *p = 0u;
}

/* ============================================================================
 * Images & ImageViews
 * ============================================================================ */
VKAPI_ATTR VkResult VKAPI_CALL vkCreateImage(VkDevice device, const VkImageCreateInfo *ci,
                                             const VkAllocationCallbacks *al, VkImage *pImg) {
    (void)al;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (!cli || !ci || !pImg) return VK_ERROR_INITIALIZATION_FAILED;
    uint32_t vid = bs_vk_fe_alloc_id(device, VK_ALLOC_ID_TEX);
    if (vid == 0u) {
        bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_VK_ERROR, VK_FE_OP_CREATE_IMAGE,
                                  (uint32_t)ci->format, 0u, (uint32_t)VK_ERROR_OUT_OF_DEVICE_MEMORY);
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }

    uint32_t w = ci->extent.width  ? ci->extent.width  : 1u;
    uint32_t h = ci->extent.height ? ci->extent.height : 1u;
    uint32_t d = ci->extent.depth  ? ci->extent.depth  : 1u;
    uint32_t m = ci->mipLevels     ? ci->mipLevels     : 1u;
    uint32_t l = ci->arrayLayers   ? ci->arrayLayers   : 1u;
    uint32_t s = (ci->samples > 1u) ? (uint32_t)ci->samples : 1u;

    const VkExternalMemoryImageCreateInfo *emci = (const VkExternalMemoryImageCreateInfo *)
        bs_vk_fe_find_pnext_const(ci->pNext, VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO);
    int is_ext = (emci && emci->handleTypes != 0u) ? 1 : 0;

    vk_create_img_pkt_t pkt;
    bs_mem_zero(NULL, &pkt, sizeof(pkt));
    pkt.slot         = vid;
    pkt.gen          = 1u;
    pkt.width        = w;
    pkt.height       = h;
    pkt.pixel_format = (uint32_t)ci->format;
    pkt.mip_levels   = m;
    pkt.vk_usage     = (uint32_t)ci->usage;
    pkt.vk_flags     = (uint32_t)ci->flags | (is_ext ? VK_WIRE_IMG_CREATE_EXTERNAL : 0u);
    pkt.array_layers = l;
    pkt.image_type   = (uint32_t)ci->imageType;
    pkt.tiling       = (uint32_t)ci->tiling;
    pkt.reserved     = (s & 0xFFu) | ((d & 0xFFFFu) << 8);
    if (bs_vk_client_send_pkt(cli, VK_KIND_CREATE_IMAGE, &pkt, (uint32_t)sizeof(pkt)) != BS_VK_CLI_OK) {
        bs_vk_client_send_destroy_res(cli, 1u, vid, 1u);
        *pImg = VK_NULL_HANDLE;
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    vk_res_inst_state_t *is = vk_res_inst(device);
    if (is && is->ext_img_bits && vid < VK_MAX_HOST_TEX) {
        if (is_ext) __atomic_fetch_or(&is->ext_img_bits[vid >> 5], 1u << (vid & 31u), __ATOMIC_RELEASE);
        else        __atomic_fetch_and(&is->ext_img_bits[vid >> 5], ~(1u << (vid & 31u)), __ATOMIC_RELEASE);
    }

    if (__builtin_expect(bs_vk_wsi_diag_enabled(), 0)) {
        if (ci->imageType == VK_IMAGE_TYPE_3D || (vk_res_inst(device) && bs_vk_os_atomic_inc_i32(&vk_res_inst(device)->img_diag_count) <= 128)) {
            VK_DIAG("IMG vid=%u type=%d %ux%ux%u mips=%u layers=%u vkfmt=%d til=%d usage=0x%x flags=0x%x",
                    vid, (int)ci->imageType, w, h, d, m, l, (int)ci->format, (int)ci->tiling, ci->usage, ci->flags);
        }
    }
    *pImg = (VkImage)(uintptr_t)vid;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks *al) {
    (void)al;
    uint32_t vid = (uint32_t)(uintptr_t)image;
    if (vid == 0u || (vid >= VK_WIRE_SWAPCHAIN_TEX_BASE && vid < VK_WIRE_SWAPCHAIN_TEX_BASE + 8u)) return;
    vk_res_inst_state_t *is = vk_res_inst(device);
    if (is && is->ext_img_bits && vid < VK_MAX_HOST_TEX) {
        __atomic_fetch_and(&is->ext_img_bits[vid >> 5], ~(1u << (vid & 31u)), __ATOMIC_RELEASE);
    }
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    bs_vk_client_send_destroy_res(cli, 1u, vid, 1u);
}

VKAPI_ATTR void VKAPI_CALL vkGetImageMemoryRequirements(VkDevice d, VkImage i, VkMemoryRequirements *r) {
    bs_vk_fe_query_img_mem_req(d, (uint32_t)(uintptr_t)i, r);
}

VKAPI_ATTR void VKAPI_CALL vkGetImageMemoryRequirements2(VkDevice d, const VkImageMemoryRequirementsInfo2 *info,
                                                         VkMemoryRequirements2 *req) {
    if (!info || !req) return;
    const VkImagePlaneMemoryRequirementsInfo *pi =
        (const VkImagePlaneMemoryRequirementsInfo *)bs_vk_fe_find_pnext_const(
            info->pNext, VK_STRUCTURE_TYPE_IMAGE_PLANE_MEMORY_REQUIREMENTS_INFO);
    uint32_t plane_aspect = pi ? (uint32_t)pi->planeAspect : 0u;
    uint32_t vid = (uint32_t)(uintptr_t)info->image;
    bs_vk_fe_query_img_mem_req_plane(d, vid, plane_aspect, &req->memoryRequirements);
    bs_vk_fe_fill_mem_req2_pnext(req);
    vk_res_inst_state_t *is = vk_res_inst(d);
    if (is && is->ext_img_bits && vid > 0u && vid < VK_MAX_HOST_TEX &&
        (__atomic_load_n(&is->ext_img_bits[vid >> 5], __ATOMIC_ACQUIRE) & (1u << (vid & 31u))) != 0u) {
        VkMemoryDedicatedRequirements *ded = (VkMemoryDedicatedRequirements *)bs_vk_fe_find_pnext_mut(
            req->pNext, VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS);
        if (ded) { ded->prefersDedicatedAllocation = VK_TRUE; ded->requiresDedicatedAllocation = VK_TRUE; }
    }
}

VKAPI_ATTR void VKAPI_CALL vkGetImageSparseMemoryRequirements(VkDevice d, VkImage i, uint32_t *n,
                                                              VkSparseImageMemoryRequirements *r) {
    (void)d; (void)i; (void)r;
    if (n) *n = 0u;
}

VKAPI_ATTR VkResult VKAPI_CALL vkQueueBindSparse(VkQueue q, uint32_t c, const VkBindSparseInfo *b, VkFence f) {
    (void)b; (void)f;
    bs_vk_fe_nibbler_emit_dev(bs_vk_fe_queue_dev(q), VK_FE_NIB_STUB_CALLED,
                              VK_FE_OP_QUEUE_BIND_SPARSE, c, 0u, c);
    return VK_SUCCESS;
}

VkResult bs_vk_fe_bind_img_plane(VkDevice d, VkImage i, VkDeviceMemory m, VkDeviceSize o,
                                 uint32_t plane_aspect) {
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(d);
    uint32_t        vid = (uint32_t)(uintptr_t)i;
    vk_mem_obj_t   *mem = (vk_mem_obj_t *)(uintptr_t)m;
    if (cli && vid != 0u && mem && mem->mem_id != 0u) {
        vk_mem_ctrl_pkt_t mc;
        bs_mem_zero(NULL, &mc, sizeof(mc));
        mc.op         = VK_MEM_CTRL_BIND_IMG;
        mc.mem_id     = mem->mem_id;
        mc.mem_gen    = mem->mem_gen;
        mc.vbuf_id    = vid;
        mc.vbuf_gen   = 1u;
        mc.reserved   = plane_aspect;
        mc.mem_offset = (uint64_t)o;
        if (bs_vk_client_send_pkt(cli, VK_KIND_MEM_CTRL, &mc, (uint32_t)sizeof(mc)) != BS_VK_CLI_OK) {
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkBindImageMemory(VkDevice d, VkImage i, VkDeviceMemory m, VkDeviceSize o) {
    return bs_vk_fe_bind_img_plane(d, i, m, o, 0u);
}

VKAPI_ATTR void VKAPI_CALL vkGetImageSubresourceLayout(VkDevice d, VkImage i,
                                                       const VkImageSubresource *sub,
                                                       VkSubresourceLayout *layout) {
    if (!layout) return;
    vk_ask_subres_layout_in_t in;
    bs_mem_zero(NULL, &in, sizeof(in));
    if (sub) {
        in.aspect_mask = (uint32_t)sub->aspectMask;
        in.mip_level   = sub->mipLevel;
        in.array_layer = sub->arrayLayer;
    }
    bs_vk_fe_query_subres_layout_id(d, (uint32_t)(uintptr_t)i, &in, layout);
}

#define VK_YCBCR_CONV_MAGIC 0x59434243u

typedef struct vk_ycbcr_conv_obj {
    uint32_t            magic;
    vk_wire_ycbcr_cfg_t cfg;
} vk_ycbcr_conv_obj_t;

VKAPI_ATTR VkResult VKAPI_CALL vkCreateSamplerYcbcrConversion(VkDevice device,
                                                              const VkSamplerYcbcrConversionCreateInfo *pCreateInfo,
                                                              const VkAllocationCallbacks *pAllocator,
                                                              VkSamplerYcbcrConversion *pYcbcrConversion) {
    (void)device; (void)pAllocator;
    if (!pCreateInfo || !pYcbcrConversion) return VK_ERROR_INITIALIZATION_FAILED;
    vk_ycbcr_conv_obj_t *c = (vk_ycbcr_conv_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*c));
    if (!c) return VK_ERROR_OUT_OF_HOST_MEMORY;
    c->magic              = VK_YCBCR_CONV_MAGIC;
    c->cfg.enabled        = 1u;
    c->cfg.model          = (uint8_t)pCreateInfo->ycbcrModel;
    c->cfg.range          = (uint8_t)pCreateInfo->ycbcrRange;
    c->cfg.x_chroma       = (uint8_t)pCreateInfo->xChromaOffset;
    c->cfg.y_chroma       = (uint8_t)pCreateInfo->yChromaOffset;
    c->cfg.chroma_filter  = (uint8_t)pCreateInfo->chromaFilter;
    c->cfg.force_explicit = pCreateInfo->forceExplicitReconstruction ? 1u : 0u;
    c->cfg.conv_swizzle   = (uint16_t)(((uint32_t)pCreateInfo->components.r & 0xFu) |
                                       (((uint32_t)pCreateInfo->components.g & 0xFu) << 4) |
                                       (((uint32_t)pCreateInfo->components.b & 0xFu) << 8) |
                                       (((uint32_t)pCreateInfo->components.a & 0xFu) << 12));
    c->cfg.conv_format    = (uint32_t)pCreateInfo->format;
    *pYcbcrConversion = (VkSamplerYcbcrConversion)(uintptr_t)c;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroySamplerYcbcrConversion(VkDevice device,
                                                           VkSamplerYcbcrConversion ycbcrConversion,
                                                           const VkAllocationCallbacks *pAllocator) {
    (void)device; (void)pAllocator;
    vk_ycbcr_conv_obj_t *c = (vk_ycbcr_conv_obj_t *)bs_vk_fe_check_magic_handle(
        (uint64_t)(uintptr_t)ycbcrConversion, VK_YCBCR_CONV_MAGIC);
    if (!c) return;
    c->magic = 0u;
    bs_mem_host_free(NULL, c);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateImageView(VkDevice d, const VkImageViewCreateInfo *ci,
                                                 const VkAllocationCallbacks *a, VkImageView *pView) {
    (void)a;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(d);
    if (!cli || !ci || !pView) return VK_ERROR_INITIALIZATION_FAILED;
    uint32_t src_id = (uint32_t)(uintptr_t)ci->image;
    uint32_t vid    = bs_vk_fe_alloc_id(d, VK_ALLOC_ID_TEX);
    if (vid == 0u) return VK_ERROR_OUT_OF_DEVICE_MEMORY;

    uint32_t sr = (uint32_t)ci->components.r & 0xFu;
    uint32_t sg = (uint32_t)ci->components.g & 0xFu;
    uint32_t sb = (uint32_t)ci->components.b & 0xFu;
    uint32_t sa = (uint32_t)ci->components.a & 0xFu;
    uint32_t raw_swiz = sr | (sg << 4) | (sb << 8) | (sa << 12);

    vk_create_img_view_pkt_t vp;
    bs_mem_zero(NULL, &vp, sizeof(vp));
    vp.slot         = vid;
    vp.gen          = 1u;
    vp.src_slot     = src_id;
    vp.src_gen      = 1u;
    vp.pixel_format = (uint32_t)ci->format;
    vp.tex_type     = (uint32_t)ci->viewType;
    vp.base_mip     = ci->subresourceRange.baseMipLevel;
    vp.mip_count    = ci->subresourceRange.levelCount;
    vp.base_layer   = ci->subresourceRange.baseArrayLayer;
    vp.layer_count  = ci->subresourceRange.layerCount;
    vp.swizzle      = raw_swiz;
    vp.reserved     = (uint32_t)ci->subresourceRange.aspectMask;
    const VkSamplerYcbcrConversionInfo *yi =
        (const VkSamplerYcbcrConversionInfo *)bs_vk_fe_find_pnext_const(
            ci->pNext, VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO);
    if (yi && yi->conversion != VK_NULL_HANDLE) {
        const vk_ycbcr_conv_obj_t *c = (const vk_ycbcr_conv_obj_t *)bs_vk_fe_check_magic_handle(
            (uint64_t)(uintptr_t)yi->conversion, VK_YCBCR_CONV_MAGIC);
        if (c) vp.ycbcr = c->cfg;
    }
    const VkImageViewMinLodCreateInfoEXT *ml =
        (const VkImageViewMinLodCreateInfoEXT *)bs_vk_fe_find_pnext_const(
            ci->pNext, VK_STRUCTURE_TYPE_IMAGE_VIEW_MIN_LOD_CREATE_INFO_EXT);
    if (ml) vp.min_lod = ml->minLod;
    if (bs_vk_client_send_pkt(cli, VK_KIND_CREATE_IMG_VIEW, &vp, (uint32_t)sizeof(vp)) != BS_VK_CLI_OK) {
        bs_vk_client_send_destroy_res(cli, 1u, vid, 1u);
        *pView = VK_NULL_HANDLE;
        return VK_ERROR_DEVICE_LOST;
    }

    *pView = (VkImageView)(uintptr_t)vid;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyImageView(VkDevice d, VkImageView v, const VkAllocationCallbacks *a) {
    (void)a;
    uint32_t vid = (uint32_t)(uintptr_t)v;
    if (vid == 0u) return;
    bs_vk_client_send_destroy_res(bs_vk_fe_dev_cli(d), 1u, vid, 1u);
}

/* ============================================================================
 * Samplers
 * ============================================================================ */
VKAPI_ATTR VkResult VKAPI_CALL vkCreateSampler(VkDevice device, const VkSamplerCreateInfo *ci,
                                               const VkAllocationCallbacks *a, VkSampler *pSmp) {
    (void)a;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (!cli || !pSmp) return VK_ERROR_INITIALIZATION_FAILED;
    bs_vk_handle_t h = (vk_res_inst(device) ? bs_vk_gen_pool_alloc(vk_res_inst(device)->vsmp_pool) : (bs_vk_handle_t){0u, 0u});
    if (h.slot == 0u || h.slot >= VK_MAX_HOST_SMP) {
        bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_VK_ERROR, VK_FE_OP_CREATE_SAMPLER,
                                  h.slot, 0u, (uint32_t)(int32_t)VK_ERROR_TOO_MANY_OBJECTS);
        return VK_ERROR_TOO_MANY_OBJECTS;
    }

    vk_create_sampler_pkt_t pkt;
    bs_mem_zero(NULL, &pkt, sizeof(pkt));
    pkt.slot = h.slot;
    pkt.gen  = h.gen;
    if (ci) {
        pkt.has_ci         = 1u;
        pkt.mag_filter     = (uint32_t)ci->magFilter;
        pkt.min_filter     = (uint32_t)ci->minFilter;
        pkt.mipmap_mode    = (uint32_t)ci->mipmapMode;
        pkt.addr_u         = (uint32_t)ci->addressModeU;
        pkt.addr_v         = (uint32_t)ci->addressModeV;
        pkt.addr_w         = (uint32_t)ci->addressModeW;
        pkt.border_color   = (uint32_t)ci->borderColor;
        pkt.aniso_enable   = (uint32_t)ci->anisotropyEnable;
        pkt.max_anisotropy = ci->maxAnisotropy;
        pkt.min_lod        = ci->minLod;
        pkt.max_lod        = ci->maxLod;
        pkt.compare_enable = (uint32_t)ci->compareEnable;
        pkt.compare_op     = (uint32_t)ci->compareOp;
        pkt.mip_lod_bias   = ci->mipLodBias;
        pkt.unnormalized   = (uint32_t)ci->unnormalizedCoordinates;
        const VkSamplerReductionModeCreateInfo *red_ci = (const VkSamplerReductionModeCreateInfo *)
            bs_vk_fe_find_pnext_const(ci->pNext, VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO);
        if (red_ci && !ci->compareEnable) {
            pkt.reduction_mode = (uint32_t)red_ci->reductionMode;
        }
    }
    if (bs_vk_client_send_pkt(cli, VK_KIND_CREATE_SAMPLER, &pkt, (uint32_t)sizeof(pkt)) != BS_VK_CLI_OK) {
        if (vk_res_inst(device)) bs_vk_gen_pool_free(vk_res_inst(device)->vsmp_pool, h.slot);
        *pSmp = VK_NULL_HANDLE;
        return VK_ERROR_DEVICE_LOST;
    }
    *pSmp = vk_sampler_pack(h.slot, h.gen);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroySampler(VkDevice device, VkSampler smp, const VkAllocationCallbacks *a) {
    (void)a;
    uint32_t slot = 0u, gen = 0u;
    if (!bs_vk_fe_sampler_resolve(smp, &slot, &gen)) return;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (cli) {
        bs_vk_client_send_destroy_res(cli, VK_WIRE_RES_KIND_SAMPLER, slot, gen);
        if (vk_res_inst(device)) bs_vk_gen_pool_free(vk_res_inst(device)->vsmp_pool, slot);
    }
}

/* ============================================================================
 * QueryPools & Events
 * ============================================================================ */
static void vk_send_query_ctrl(VkDevice device, uint32_t op, uint32_t qp_id,
                               uint32_t query_type, uint32_t first, uint32_t count, uint32_t flags) {
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (!cli || qp_id == 0u) return;
    vk_query_ctrl_pkt_t pkt;
    bs_mem_zero(NULL, &pkt, sizeof(pkt));
    pkt.op         = op;
    pkt.qp_id      = qp_id;
    pkt.query_type = query_type;
    pkt.first      = first;
    pkt.count      = count;
    pkt.flags      = flags;
    (void)bs_vk_client_send_pkt(cli, VK_KIND_QUERY_CTRL, &pkt, (uint32_t)sizeof(pkt));
}

static void vk_send_event_ctrl(VkDevice device, uint32_t op, uint32_t ev_id, uint32_t flags) {
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (!cli || ev_id == 0u) return;
    vk_event_ctrl_pkt_t pkt;
    bs_mem_zero(NULL, &pkt, sizeof(pkt));
    pkt.op    = op;
    pkt.ev_id = ev_id;
    pkt.flags = flags;
    (void)bs_vk_client_send_pkt(cli, VK_KIND_EVENT_CTRL, &pkt, (uint32_t)sizeof(pkt));
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateQueryPool(VkDevice d, const VkQueryPoolCreateInfo *ci,
                                                 const VkAllocationCallbacks *a, VkQueryPool *qp) {
    (void)a;
    if (!ci || !qp || d == VK_NULL_HANDLE) return VK_ERROR_INITIALIZATION_FAILED;
    uint32_t cnt = ci->queryCount ? ci->queryCount : 1u;
    uint32_t id  = (vk_res_inst(d) ? bs_vk_pool16_alloc(vk_res_inst(d)->qp_pool) : 0u);
    if (id == 0u) return VK_ERROR_OUT_OF_HOST_MEMORY;
    vk_query_pool_obj_t *q = (vk_query_pool_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(vk_query_pool_obj_t));
    if (!q) {
        if (vk_res_inst(d)) bs_vk_pool16_free(vk_res_inst(d)->qp_pool, id);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    q->magic = VK_QPOOL_MAGIC;
    q->qp_id = id;
    q->type  = ci->queryType;
    q->count = cnt;
    if (ci->queryType == VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT) {
        q->val_count = 2u;
    } else if (ci->queryType == VK_QUERY_TYPE_PIPELINE_STATISTICS) {
        uint32_t vc = (uint32_t)__builtin_popcount((uint32_t)ci->pipelineStatistics & VK_PSTAT_MASK_ALL);
        q->val_count = vc ? vc : 1u;
    } else {
        q->val_count = 1u;
    }
    vk_send_query_ctrl(d, VK_QUERY_CTRL_CREATE, id, (uint32_t)ci->queryType, 0u, cnt, (uint32_t)ci->pipelineStatistics);
    *qp = (VkQueryPool)(uintptr_t)q;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyQueryPool(VkDevice d, VkQueryPool qp, const VkAllocationCallbacks *a) {
    (void)a;
    vk_query_pool_obj_t *q = (vk_query_pool_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)qp, VK_QPOOL_MAGIC);
    if (!q) return;
    if (d != VK_NULL_HANDLE && q->qp_id != 0u) {
        vk_send_query_ctrl(d, VK_QUERY_CTRL_DESTROY, q->qp_id, 0u, 0u, 0u, 0u);
        if (vk_res_inst(d)) bs_vk_pool16_free(vk_res_inst(d)->qp_pool, q->qp_id);
    }
    q->magic = 0u;
    bs_mem_host_free(NULL, q);
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetQueryPoolResults(VkDevice d, VkQueryPool qp, uint32_t first, uint32_t count,
                                                     size_t dataSize, void *pData, VkDeviceSize stride,
                                                     VkQueryResultFlags flags) {
    if (!pData || dataSize == 0u || count == 0u) return VK_SUCCESS;
    vk_query_pool_obj_t *q = (vk_query_pool_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)qp, VK_QPOOL_MAGIC);
    if (!q || !bs_vk_fe_dev_cli(d)) {
        bs_mem_zero(NULL, pData, dataSize);
        return VK_SUCCESS;
    }
    const size_t kMaxOut = 2u * 1024u * 1024u - 64u;
    size_t out_sz = (dataSize <= kMaxOut) ? dataSize : kMaxOut;
    uint32_t hdr_sz = (uint32_t)((sizeof(vk_ask_query_results_in_t) + 15u) & ~15u);
    uint32_t alloc_sz = (uint32_t)((hdr_sz + out_sz + 15u) & ~15u);
    bs_vk_bulk_ref_t ref;
    uint8_t *uma = (uint8_t *)bs_vk_fe_staging_alloc(d, alloc_sz, 16u, 1ull, 4u, &ref);
    if (!uma) return VK_ERROR_OUT_OF_HOST_MEMORY;
    vk_ask_query_results_in_t *in = (vk_ask_query_results_in_t *)uma;
    in->qp_id     = q->qp_id;
    in->first     = first;
    in->count     = count;
    in->flags     = (uint32_t)flags;
    in->stride    = (uint64_t)stride;
    in->data_size = (uint64_t)out_sz;
    bs_mem_copy(NULL, uma + hdr_sz, out_sz, pData, out_sz);
    vk_ans_cache_pkt_t ans;
    if (!bs_vk_fe_ask_query(d, VK_ASK_QUERY_RESULTS, q->qp_id, hdr_sz, 0ull, &ref, &ans, (uint32_t)sizeof(ans))) {
        return VK_NOT_READY;
    }
    if (ans.status != 0u && (flags & VK_QUERY_RESULT_WAIT_BIT)) {
        /* Only drain the GPU pipeline when the queried results are genuinely not ready yet. */
        bs_vk_fe_sync_drain(d);
        if (!bs_vk_fe_ask_query(d, VK_ASK_QUERY_RESULTS, q->qp_id, hdr_sz, 0ull, &ref, &ans, (uint32_t)sizeof(ans))) {
            return VK_NOT_READY;
        }
    }
    bs_mem_copy(NULL, pData, out_sz, uma + hdr_sz, out_sz);
    return (ans.status == 0u) ? VK_SUCCESS : VK_NOT_READY;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateEvent(VkDevice d, const VkEventCreateInfo *c,
                                             const VkAllocationCallbacks *a, VkEvent *e) {
    (void)a;
    if (!e || d == VK_NULL_HANDLE) return VK_ERROR_INITIALIZATION_FAILED;
    uint32_t id = (vk_res_inst(d) ? bs_vk_pool16_alloc(vk_res_inst(d)->ev_pool) : 0u);
    if (id == 0u) return VK_ERROR_OUT_OF_HOST_MEMORY;
    vk_event_obj_t *ev = (vk_event_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(vk_event_obj_t));
    if (!ev) {
        if (vk_res_inst(d)) bs_vk_pool16_free(vk_res_inst(d)->ev_pool, id);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    ev->magic = VK_EVENT_MAGIC;
    ev->ev_id = id;
    vk_send_event_ctrl(d, VK_EVENT_CTRL_CREATE, id, c ? (uint32_t)c->flags : 0u);
    *e = (VkEvent)(uintptr_t)ev;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyEvent(VkDevice d, VkEvent e, const VkAllocationCallbacks *a) {
    (void)a;
    vk_event_obj_t *ev = (vk_event_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)e, VK_EVENT_MAGIC);
    if (!ev) return;
    if (d != VK_NULL_HANDLE && ev->ev_id != 0u) {
        vk_send_event_ctrl(d, VK_EVENT_CTRL_DESTROY, ev->ev_id, 0u);
        if (vk_res_inst(d)) bs_vk_pool16_free(vk_res_inst(d)->ev_pool, ev->ev_id);
    }
    ev->magic = 0u;
    bs_mem_host_free(NULL, ev);
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetEventStatus(VkDevice d, VkEvent e) {
    vk_event_obj_t *ev = (vk_event_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)e, VK_EVENT_MAGIC);
    if (!ev || !bs_vk_fe_dev_cli(d)) return VK_EVENT_RESET;
    vk_ans_cache_pkt_t ans;
    if (!bs_vk_fe_ask_query(d, VK_ASK_EVENT_STATUS, ev->ev_id, 0u, 0ull, NULL, &ans, (uint32_t)sizeof(ans))) {
        return VK_EVENT_RESET;
    }
    return ans.status ? VK_EVENT_SET : VK_EVENT_RESET;
}

VKAPI_ATTR VkResult VKAPI_CALL vkSetEvent(VkDevice d, VkEvent e) {
    vk_event_obj_t *ev = (vk_event_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)e, VK_EVENT_MAGIC);
    if (d != VK_NULL_HANDLE && ev) {
        vk_send_event_ctrl(d, VK_EVENT_CTRL_SET, ev->ev_id, 0u);
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkResetEvent(VkDevice d, VkEvent e) {
    vk_event_obj_t *ev = (vk_event_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)e, VK_EVENT_MAGIC);
    if (d != VK_NULL_HANDLE && ev) {
        vk_send_event_ctrl(d, VK_EVENT_CTRL_RESET, ev->ev_id, 0u);
    }
    return VK_SUCCESS;
}

/* ============================================================================
 * Opaque Resource Handle Resolvers (bs_vk_fe_api.h, Layer 3 -> Layer 4/5/6)
 * ============================================================================ */
int bs_vk_fe_buf_resolve(VkBuffer buf, uint32_t *out_slot, uint32_t *out_gen,
                         uint32_t *out_byte_size) {
    vk_buf_obj_t *b = (vk_buf_obj_t *)(uintptr_t)buf;
    if (!b) return 0;
    if (out_slot)      *out_slot      = b->handle.slot;
    if (out_gen)       *out_gen       = b->handle.gen;
    if (out_byte_size) *out_byte_size = b->byte_size;
    return 1;
}

uint64_t bs_vk_fe_mem_opaque_addr(VkDeviceMemory mem) {
    const vk_mem_obj_t *m = (const vk_mem_obj_t *)(uintptr_t)mem;
    if (!m || m->mem_id == 0u) return 0ull;
    return VK_MEM_OPAQUE_ADDR_BASE + ((uint64_t)m->mem_id << 32);
}

int bs_vk_fe_sampler_resolve(VkSampler smp, uint32_t *out_slot, uint32_t *out_gen) {
#if UINTPTR_MAX == UINT64_MAX
    uint64_t raw = (uint64_t)(uintptr_t)smp;
#else
    uint64_t raw = (uint64_t)smp;
#endif
    if ((raw >> 48) != (uint64_t)VK_SMP_HANDLE_TAG) return 0;
    uint32_t slot = (uint32_t)(raw & 0xFFFFull);
    uint32_t gen  = (uint32_t)((raw >> 16) & 0xFFFFFFFFull);
    if (slot == 0u || slot >= VK_MAX_HOST_SMP || gen == 0u) return 0;
    if (out_slot) *out_slot = slot;
    if (out_gen)  *out_gen  = gen;
    return 1;
}

uint32_t bs_vk_fe_query_pool_id(VkQueryPool qp) {
    const vk_query_pool_obj_t *q =
        (const vk_query_pool_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)qp, VK_QPOOL_MAGIC);
    return q ? q->qp_id : 0u;
}

uint32_t bs_vk_fe_query_pool_val_count(VkQueryPool qp) {
    const vk_query_pool_obj_t *q =
        (const vk_query_pool_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)qp, VK_QPOOL_MAGIC);
    return (q && q->val_count > 0u) ? q->val_count : 1u;
}

uint32_t bs_vk_fe_event_id(VkEvent ev) {
    const vk_event_obj_t *e =
        (const vk_event_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)ev, VK_EVENT_MAGIC);
    return e ? e->ev_id : 0u;
}

void bs_vk_fe_reset_query_pool(VkDevice device, VkQueryPool qp, uint32_t first, uint32_t count) {
    if (device == VK_NULL_HANDLE) return;
    const vk_query_pool_obj_t *q =
        (const vk_query_pool_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)qp, VK_QPOOL_MAGIC);
    if (!q || q->qp_id == 0u) return;
    vk_send_query_ctrl(device, VK_QUERY_CTRL_HOST_RESET, q->qp_id, 0u, first, count, 0u);
}
