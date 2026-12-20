/*
 * Blacksmith/wine/vk_pe/bs_vk_fe_pipeline.c
 * Standalone Vulkan 1.4 Shader Module, Pipeline Cache, and Graphics/Compute
 * Pipeline translation unit.
 *
 * Owns private vk_shader_obj_t, vk_pipe_cache_obj_t, and vk_pipe_obj_t.
 * Communicates with lower frontend layers strictly through opaque bs_vk_fe_api.h.
 */
#include "bs_vk_fe_core.h"
#include "bs_vk_fe_desc.h"
#include "bs_vk_fe_pipeline.h"
#include "bs_vk_id_pool.h"
#include "bs_vk_os.h"
#include "bs_vk_wsi.h"

#include <stdint.h>
#include <stdlib.h>
#include "bs_bellows_mem_ops.h"
#include <string.h>

#define VK_TRACE(...) bs_vk_wsi_tracef(__VA_ARGS__)

typedef struct vk_shader_obj {
    uint32_t mod_id;
} vk_shader_obj_t;

/* Thin frontend pipeline handle: static state & LRU physical slot mapping live in Forge subsys_vk. */
typedef struct vk_pipe_obj {
    uint32_t pipe_id;    /* Virtual GPSO ID (1..VK_MAX_HOST_GPSO-1) or Virtual CPSO ID (1..VK_MAX_HOST_CPSO-1) */
    uint32_t is_compute; /* 0 = graphics, 1 = compute */
} vk_pipe_obj_t;

typedef struct vk_pipe_inst_state {
    bs_vk_pool16_t *vgpso_pool;
    bs_vk_pool16_t *vcpso_pool;
    bs_vk_pool16_t *vrt_pool;
} vk_pipe_inst_state_t;

static void *vk_pipe_inst_ctor(void) {
    vk_pipe_inst_state_t *st = (vk_pipe_inst_state_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*st));
    if (!st) return NULL;
    st->vgpso_pool = bs_vk_pool16_create(VK_MAX_HOST_GPSO);
    st->vcpso_pool = bs_vk_pool16_create(VK_MAX_HOST_CPSO);
    st->vrt_pool   = bs_vk_pool16_create(VK_MAX_HOST_RT_PSO);
    if (!st->vgpso_pool || !st->vcpso_pool || !st->vrt_pool) {
        bs_vk_pool16_destroy(st->vgpso_pool);
        bs_vk_pool16_destroy(st->vcpso_pool);
        bs_vk_pool16_destroy(st->vrt_pool);
        bs_mem_host_free(NULL, st);
        return NULL;
    }
    return st;
}

static void vk_pipe_inst_dtor(void *p) {
    vk_pipe_inst_state_t *st = (vk_pipe_inst_state_t *)p;
    if (!st) return;
    bs_vk_pool16_destroy(st->vgpso_pool);
    bs_vk_pool16_destroy(st->vcpso_pool);
    bs_vk_pool16_destroy(st->vrt_pool);
    bs_mem_host_free(NULL, st);
}

static vk_pipe_inst_state_t *vk_pipe_inst(VkDevice d) {
    return (vk_pipe_inst_state_t *)bs_vk_fe_dev_inst_substate(d, BS_VK_FE_INST_SUB_PIPE, vk_pipe_inst_ctor, vk_pipe_inst_dtor);
}
static uint32_t vk_pipe_alloc_vgpso(VkDevice d) {
    vk_pipe_inst_state_t *st = vk_pipe_inst(d);
    return st ? bs_vk_pool16_alloc(st->vgpso_pool) : 0u;
}
static void vk_pipe_free_vgpso(VkDevice d, uint32_t id) {
    vk_pipe_inst_state_t *st = vk_pipe_inst(d);
    if (st) bs_vk_pool16_free(st->vgpso_pool, id);
}
static uint32_t vk_pipe_alloc_vcpso(VkDevice d) {
    vk_pipe_inst_state_t *st = vk_pipe_inst(d);
    return st ? bs_vk_pool16_alloc(st->vcpso_pool) : 0u;
}
static void vk_pipe_free_vcpso(VkDevice d, uint32_t id) {
    vk_pipe_inst_state_t *st = vk_pipe_inst(d);
    if (st) bs_vk_pool16_free(st->vcpso_pool, id);
}
static uint32_t vk_pipe_alloc_vrt(VkDevice d) {
    vk_pipe_inst_state_t *st = vk_pipe_inst(d);
    return st ? bs_vk_pool16_alloc(st->vrt_pool) : 0u;
}
static void vk_pipe_free_vrt(VkDevice d, uint32_t id) {
    vk_pipe_inst_state_t *st = vk_pipe_inst(d);
    if (st) bs_vk_pool16_free(st->vrt_pool, id);
}

static int vk_query_host_pipe_cache_has(VkDevice dev, int is_compute,
                                        uint32_t mod0, uint32_t mod1,
                                        const vk_wire_spec_const_t *sp0, uint32_t sc0,
                                        const vk_wire_spec_const_t *sp1, uint32_t sc1,
                                        uint32_t cache_valid, uint32_t cache_had_init, uint32_t cache_built_cnt) {
    if (!bs_vk_fe_dev_cli(dev) || mod0 == 0u) return 0;
    uint32_t psz = (uint32_t)((sizeof(vk_ask_pipe_cache_has_payload_t) + 15u) & ~15u);
    bs_vk_bulk_ref_t ref;
    vk_ask_pipe_cache_has_payload_t *pl =
        (vk_ask_pipe_cache_has_payload_t *)bs_vk_fe_staging_alloc(dev, psz, 16u, 1ull, 0u, &ref);
    if (!pl) return 0;
    bs_mem_zero(NULL, pl, sizeof(*pl));
    pl->is_compute      = is_compute ? 1u : 0u;
    pl->mod0            = mod0;
    pl->mod1            = is_compute ? 0u : mod1;
    pl->spec0_cnt       = sc0 > VK_WIRE_MAX_SPECS ? VK_WIRE_MAX_SPECS : sc0;
    pl->spec1_cnt       = sc1 > VK_WIRE_MAX_SPECS ? VK_WIRE_MAX_SPECS : sc1;
    pl->cache_valid     = cache_valid;
    pl->cache_had_init  = cache_had_init;
    pl->cache_built_cnt = cache_built_cnt;
    if (pl->spec0_cnt > 0u && sp0) bs_mem_copy(NULL, pl->spec0, pl->spec0_cnt * sizeof(vk_wire_spec_const_t), sp0, pl->spec0_cnt * sizeof(vk_wire_spec_const_t));
    if (pl->spec1_cnt > 0u && sp1) bs_mem_copy(NULL, pl->spec1, pl->spec1_cnt * sizeof(vk_wire_spec_const_t), sp1, pl->spec1_cnt * sizeof(vk_wire_spec_const_t));

    return bs_vk_fe_ask_cache_ok(dev, VK_ASK_PIPE_CACHE_HAS, mod0,
                                 is_compute ? 0xFFFFFFFFu : mod1, 0ull, &ref, NULL);
}

static void vk_shader_send_destroy(bs_vk_client_t *cli, uint32_t mod_id) {
    if (!cli || mod_id == 0u) return;
    vk_destroy_shader_pkt_t dp;
    bs_mem_zero(NULL, &dp, sizeof(dp));
    dp.mod_id = mod_id;
    (void)bs_vk_client_send_pkt(cli, VK_KIND_DESTROY_SHADER, &dp, (uint32_t)sizeof(dp));
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateShaderModule(VkDevice device, const VkShaderModuleCreateInfo *ci,
                                                    const VkAllocationCallbacks *a, VkShaderModule *pMod) {
    (void)a;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (!cli || !ci || !ci->pCode || ci->codeSize == 0u || !pMod) return VK_ERROR_INITIALIZATION_FAILED;
    *pMod = VK_NULL_HANDLE;
    vk_shader_obj_t *sm = (vk_shader_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(vk_shader_obj_t));
    if (!sm) {
        bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_VK_ERROR, VK_FE_OP_CREATE_SHADER_MODULE,
                                  (uint32_t)ci->codeSize, 1u, (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    uint32_t mid = bs_vk_fe_alloc_id(device, VK_ALLOC_ID_SHADER);
    VK_TRACE("vkCreateShaderModule bytes=%zu mid=%u", ci->codeSize, mid);
    if (mid == 0u) {
        bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_VK_ERROR, VK_FE_OP_CREATE_SHADER_MODULE,
                                  (uint32_t)ci->codeSize, 2u, (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY);
        bs_mem_host_free(NULL, sm);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }

    const uint32_t kMaxSpvChunk = 256u * 1024u;
    uint32_t total_words = (uint32_t)(ci->codeSize / 4u);
    VkResult err = VK_SUCCESS;
    if (ci->codeSize <= kMaxSpvChunk) {
        bs_vk_bulk_ref_t ref;
        uint64_t pin = 0ull;
        void *dst = bs_vk_fe_alloc_staging_pinned_retry(device, (uint32_t)ci->codeSize, 16u, 0ull, &ref, &pin);
        if (!dst) {
            err = VK_ERROR_OUT_OF_HOST_MEMORY;
        } else {
            bs_mem_copy(NULL, dst, ci->codeSize, ci->pCode, ci->codeSize);
            vk_create_shader_pkt_t pkt;
            bs_mem_zero(NULL, &pkt, sizeof(pkt));
            pkt.mod_id     = mid;
            pkt.word_count = total_words;
            pkt.spv_ref    = ref;
            int send_rc = bs_vk_client_send_pkt(cli, VK_KIND_CREATE_SHADER, &pkt, (uint32_t)sizeof(pkt));
            bs_vk_client_unpin_staging(cli, pin);
            if (send_rc != BS_VK_CLI_OK) err = VK_ERROR_DEVICE_LOST;
        }
    } else {
        uint32_t max_words_per_chunk = kMaxSpvChunk / 4u;
        uint32_t word_off = 0u;
        while (word_off < total_words && err == VK_SUCCESS) {
            uint32_t cw = total_words - word_off;
            if (cw > max_words_per_chunk) cw = max_words_per_chunk;
            uint32_t cb = cw * 4u;
            bs_vk_bulk_ref_t ref;
            uint64_t pin = 0ull;
            void *dst = bs_vk_fe_alloc_staging_pinned_retry(device, cb, 16u, 0ull, &ref, &pin);
            if (!dst) { err = VK_ERROR_OUT_OF_HOST_MEMORY; break; }
            bs_mem_copy(NULL, dst, cb, ci->pCode + word_off, cb);

            vk_create_shader_chunk_pkt_t cp;
            bs_mem_zero(NULL, &cp, sizeof(cp));
            cp.mod_id      = mid;
            cp.total_words = total_words;
            cp.word_offset = word_off;
            cp.chunk_words = cw;
            cp.spv_ref     = ref;
            int send_rc = bs_vk_client_send_pkt(cli, VK_KIND_CREATE_SHADER_CHUNK, &cp, (uint32_t)sizeof(cp));
            bs_vk_client_unpin_staging(cli, pin);
            if (send_rc != BS_VK_CLI_OK) { err = VK_ERROR_DEVICE_LOST; break; }
            word_off += cw;
        }
    }
    if (err != VK_SUCCESS) {
        bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_VK_ERROR, VK_FE_OP_CREATE_SHADER_MODULE,
                                  mid, (uint32_t)ci->codeSize, (uint32_t)err);
        vk_shader_send_destroy(cli, mid);
        bs_mem_host_free(NULL, sm);
        return err;
    }

    sm->mod_id = mid;
    *pMod = (VkShaderModule)(uintptr_t)sm;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyShaderModule(VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) {
    (void)a;
    vk_shader_obj_t *sm = (vk_shader_obj_t *)(uintptr_t)m;
    if (!sm) return;
    /* ARM64 subsys_vk refcounts SPIR-V modules against live virtual compute pipelines! */
    vk_shader_send_destroy(bs_vk_fe_dev_cli(d), sm->mod_id);
    bs_mem_host_free(NULL, sm);
}

#define VK_PCACHE_MAGIC 0x50434148u /* "PCAH" */
typedef struct vk_pipe_cache_obj {
    uint32_t magic;
    uint32_t had_initial_data;
    uint32_t pipelines_built;
} vk_pipe_cache_obj_t;

static inline vk_pipe_cache_obj_t *vk_pipe_cache_from_handle(VkPipelineCache c) {
    return (vk_pipe_cache_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)c, VK_PCACHE_MAGIC);
}

static const VkPipelineCreationFeedbackCreateInfo *vk_find_pipe_feedback(const void *pNext) {
    return (const VkPipelineCreationFeedbackCreateInfo *)bs_vk_fe_find_pnext_const(
        pNext, VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO);
}

static void vk_fill_pipe_feedback(const VkPipelineCreationFeedbackCreateInfo *fb,
                                  uint64_t t0_ns, int app_cache_hit) {
    if (!fb) return;
    uint64_t t1_ns = bs_vk_os_time_ns();
    uint64_t ns = (t1_ns > t0_ns) ? (t1_ns - t0_ns) : 1ull;
    VkPipelineCreationFeedbackFlags fl = VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT |
        (app_cache_hit ? VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT : 0u);
    if (fb->pPipelineCreationFeedback) {
        fb->pPipelineCreationFeedback->flags    = fl;
        fb->pPipelineCreationFeedback->duration = ns;
    }
    if (fb->pPipelineStageCreationFeedbacks) {
        for (uint32_t k = 0u; k < fb->pipelineStageCreationFeedbackCount; k++) {
            fb->pPipelineStageCreationFeedbacks[k].flags    = fl;
            fb->pPipelineStageCreationFeedbacks[k].duration = ns;
        }
    }
}

static void *vk_pcache_alloc_chunk_buf(VkDevice d, bs_vk_client_t *cli, uint32_t want_bytes,
                                       int try_staging_first, uint32_t *out_chunk_max,
                                       int *out_persist, bs_vk_bulk_ref_t *out_ref) {
    uint32_t chunk_max = want_bytes;
    uint32_t alloc_sz  = (chunk_max + 15u) & ~15u;
    void *uma = NULL;
    int persist = 0;
    if (try_staging_first && alloc_sz <= 1024u * 1024u) {
        uma = bs_vk_fe_staging_alloc(d, alloc_sz, 16u, 2ull, 0, out_ref);
    }
    if (!uma) {
        uma = bs_vk_client_alloc_persistent(cli, alloc_sz, 16u, out_ref);
        if (uma) persist = 1;
    }
    if (!uma && alloc_sz > 256u * 1024u) {
        chunk_max = 256u * 1024u;
        alloc_sz  = chunk_max;
        uma = bs_vk_fe_staging_alloc(d, alloc_sz, 16u, 2ull, 0, out_ref);
        if (!uma) {
            uma = bs_vk_client_alloc_persistent(cli, alloc_sz, 16u, out_ref);
            if (uma) persist = 1;
        }
    }
    *out_chunk_max = chunk_max;
    *out_persist   = persist;
    return uma;
}

static void vk_pcache_upload_initial(VkDevice d, bs_vk_client_t *cli, const void *data, size_t total_sz) {
    if (total_sz <= 1024u * 1024u) {
        uint32_t bsz = (uint32_t)total_sz;
        uint32_t alloc_sz = (bsz + 15u) & ~15u;
        bs_vk_bulk_ref_t ref;
        void *dst = bs_vk_fe_alloc_staging_retry(d, alloc_sz, 16u, 2ull, &ref);
        int persist = 0;
        if (!dst) {
            dst = bs_vk_client_alloc_persistent(cli, alloc_sz, 16u, &ref);
            if (dst) persist = 1;
        }
        if (!dst) return;
        bs_mem_copy(NULL, dst, bsz, data, bsz);
        vk_pipe_cache_ctrl_pkt_t pkt;
        bs_mem_zero(NULL, &pkt, sizeof(pkt));
        pkt.op        = 1u;
        pkt.byte_size = bsz;
        pkt.data_ref  = ref;
        (void)bs_vk_client_send_pkt(cli, VK_KIND_PIPE_CACHE_CTRL, &pkt, (uint32_t)sizeof(pkt));
        if (persist) {
            bs_vk_fe_sync_drain(d);
            bs_vk_client_retire_persistent(cli, &ref, bs_vk_fe_dev_live_retire_epoch(d, 1ull));
        }
        return;
    }
    /* Stream large saved shader caches in bounded <= 2 MiB UMA chunks without exhausting the pool. */
    uint32_t chunk_max = 0u;
    int persist = 0;
    bs_vk_bulk_ref_t ref;
    void *uma = vk_pcache_alloc_chunk_buf(d, cli, 2u * 1024u * 1024u, 0, &chunk_max, &persist, &ref);
    if (!uma) return;
    const uint8_t *src_bytes = (const uint8_t *)data;
    size_t sent = 0u;
    while (sent < total_sz) {
        size_t rem = total_sz - sent;
        uint32_t n = (rem < (size_t)chunk_max) ? (uint32_t)rem : chunk_max;
        bs_mem_copy(NULL, uma, n, src_bytes + sent, n);
        uint32_t flags = (sent == 0u ? 1u : 0u) | ((sent + (size_t)n >= total_sz) ? 2u : 0u);
        if (!bs_vk_fe_ask_cache_ok(d, VK_ASK_PIPE_CACHE_UPLOAD, n, flags, (uint64_t)total_sz, &ref, NULL)) {
            break;
        }
        sent += (size_t)n;
    }
    if (persist) {
        bs_vk_client_retire_persistent(cli, &ref, bs_vk_fe_dev_live_retire_epoch(d, 1ull));
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreatePipelineCache(VkDevice d, const VkPipelineCacheCreateInfo *ci, const VkAllocationCallbacks *a, VkPipelineCache *c) {
    (void)a;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(d);
    vk_pipe_cache_obj_t *pc = (vk_pipe_cache_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*pc));
    if (!pc) return VK_ERROR_OUT_OF_HOST_MEMORY;
    pc->magic = VK_PCACHE_MAGIC;
    if (cli && ci && ci->initialDataSize > 0u && ci->pInitialData &&
        ci->initialDataSize <= (size_t)(1024u * 1024u * 1024u)) {
        if (ci->initialDataSize > 32u) pc->had_initial_data = 1u;
        vk_pcache_upload_initial(d, cli, ci->pInitialData, ci->initialDataSize);
    }
    *c = (VkPipelineCache)(uintptr_t)pc;
    VK_TRACE("vkCreatePipelineCache pc=%p init_sz=%zu had_init=%u", (void *)pc, ci ? ci->initialDataSize : 0u, pc->had_initial_data);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyPipelineCache(VkDevice d, VkPipelineCache c, const VkAllocationCallbacks *a) {
    (void)d; (void)a;
    vk_pipe_cache_obj_t *pc = vk_pipe_cache_from_handle(c);
    if (pc) {
        pc->magic = 0u;
        bs_mem_host_free(NULL, pc);
    }
}

static void extract_spec_consts(const VkSpecializationInfo *si, vk_wire_spec_const_t *out, uint32_t *out_n) {
    *out_n = 0u;
    if (!si || si->mapEntryCount == 0u || !si->pMapEntries || si->dataSize == 0u || !si->pData) return;
    uint32_t n = (si->mapEntryCount < VK_WIRE_MAX_SPECS) ? si->mapEntryCount : VK_WIRE_MAX_SPECS;
    const uint8_t *bytes = (const uint8_t *)si->pData;
    for (uint32_t k = 0u; k < n; k++) {
        out[k].constant_id = si->pMapEntries[k].constantID;
        uint64_t v = 0ull;
        size_t sz = si->pMapEntries[k].size;
        if (sz > 8u) sz = 8u;
        if (si->pMapEntries[k].offset + sz <= si->dataSize) {
            bs_mem_copy(NULL, &v, sz, bytes + si->pMapEntries[k].offset, sz);
        }
        out[k].byte_size = (uint32_t)sz;
        out[k].value_u64 = v;
    }
    *out_n = n;
}

static uint32_t vk_resolve_stage_shader_id(VkDevice device, const VkPipelineShaderStageCreateInfo *st,
                                           VkShaderModule *out_tmp_mod) {
    if (out_tmp_mod) *out_tmp_mod = VK_NULL_HANDLE;
    if (!st) return 0u;
    if (st->module != VK_NULL_HANDLE) {
        vk_shader_obj_t *sm = (vk_shader_obj_t *)(uintptr_t)st->module;
        return sm->mod_id;
    }
    /* Vulkan 1.4 maintenance5: inline VkShaderModuleCreateInfo chained on stage.pNext.
     * Caller destroys *out_tmp_mod AFTER committing VK_KIND_CREATE_*_PIPE so Forge never
     * processes VK_KIND_DESTROY_SHADER before pipeline creation increments shader refs! */
    const VkShaderModuleCreateInfo *smci =
        (const VkShaderModuleCreateInfo *)bs_vk_fe_find_pnext_const(
            st->pNext, VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    if (smci) {
        VkShaderModule tmp = VK_NULL_HANDLE;
        if (vkCreateShaderModule(device, smci, NULL, &tmp) == VK_SUCCESS && tmp) {
            uint32_t mid = ((vk_shader_obj_t *)(uintptr_t)tmp)->mod_id;
            if (out_tmp_mod) *out_tmp_mod = tmp;
            else vkDestroyShaderModule(device, tmp, NULL);
            return mid;
        }
    }
    return 0u;
}

static void vk_ask_wait_compile(VkDevice dev) {
    (void)bs_vk_fe_ask_cache_ok(dev, VK_ASK_WAIT_COMPILE, 0u, 0u, 0ull, NULL, NULL);
}

typedef struct vk_pipe_batch_fb {
    uint64_t                                    qstack[64];
    const VkPipelineCreationFeedbackCreateInfo *fbstack[64];
    uint8_t                                     hitstack[64];
    uint64_t                                   *q0s;
    const VkPipelineCreationFeedbackCreateInfo **fbs;
    uint8_t                                    *hits;
} vk_pipe_batch_fb_t;

static void vk_pipe_batch_fb_init(vk_pipe_batch_fb_t *b, uint32_t count) {
    if (count <= 64u) {
        b->q0s  = b->qstack;
        b->fbs  = b->fbstack;
        b->hits = b->hitstack;
    } else {
        b->q0s  = (uint64_t *)bs_mem_host_alloc(NULL, (size_t)count * sizeof(uint64_t), 16u);
        b->fbs  = (const VkPipelineCreationFeedbackCreateInfo **)bs_mem_host_alloc(NULL, (size_t)count * sizeof(*b->fbs), 16u);
        b->hits = (uint8_t *)bs_mem_host_alloc(NULL, (size_t)count, 16u);
    }
}

static void vk_pipe_batch_fb_finish(vk_pipe_batch_fb_t *b, VkDevice device, uint32_t count, uint32_t created_n) {
    if (created_n > 0u) vk_ask_wait_compile(device);
    if (b->fbs && b->q0s) {
        for (uint32_t i = 0u; i < count; i++) {
            if (b->fbs[i]) vk_fill_pipe_feedback(b->fbs[i], b->q0s[i], b->hits ? b->hits[i] : 0);
        }
    }
    if (b->q0s && b->q0s != b->qstack)    bs_mem_host_free(NULL, b->q0s);
    if (b->fbs && b->fbs != b->fbstack)   bs_mem_host_free(NULL, b->fbs);
    if (b->hits && b->hits != b->hitstack) bs_mem_host_free(NULL, b->hits);
}

VkPipelineCreateFlags2 bs_vk_fe_resolve_pipe_flags2(const void *pNext, VkPipelineCreateFlags legacy_flags) {
    const VkPipelineCreateFlags2CreateInfo *f2 =
        (const VkPipelineCreateFlags2CreateInfo *)bs_vk_fe_find_pnext_const(
            pNext, VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO);
    return f2 ? f2->flags : (VkPipelineCreateFlags2)legacy_flags;
}

typedef struct vk_pipe_cache_probe {
    int                         is_compute;
    uint32_t                    mod0;
    uint32_t                    mod1;
    const vk_wire_spec_const_t *sp0;
    uint32_t                    sc0;
    const vk_wire_spec_const_t *sp1;
    uint32_t                    sc1;
    VkPipelineCreateFlags2      flags;
} vk_pipe_cache_probe_t;

static int vk_pipe_check_cache(VkDevice device, vk_pipe_cache_obj_t *pc, const vk_pipe_cache_probe_t *pr,
                               const VkPipelineCreationFeedbackCreateInfo *fb, uint8_t *out_hit) {
    int fail_on_compile = (pr->flags & (uint64_t)VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) != 0ull;
    if (!fail_on_compile && !fb) return 1;
    uint32_t c_valid = pc ? 1u : 0u;
    uint32_t c_init  = pc ? pc->had_initial_data : 0u;
    uint32_t c_built = pc ? __atomic_load_n(&pc->pipelines_built, __ATOMIC_ACQUIRE) : 0u;
    int forge_hit = vk_query_host_pipe_cache_has(
        device, pr->is_compute, pr->mod0, pr->mod1,
        pr->sp0, pr->sc0, pr->sp1, pr->sc1, c_valid, c_init, c_built);
    int app_hit = (pc != NULL && forge_hit) ? 1 : 0;
    if (out_hit) *out_hit = (uint8_t)app_hit;
    VK_TRACE("vkCreate%sPipelines cache_check pc=%p forge_hit=%d app_hit=%d m0=%u m1=%u fail=%d",
             pr->is_compute ? "Compute" : "Graphics",
             (void *)pc, forge_hit, app_hit, pr->mod0, pr->mod1, fail_on_compile);
    return (!fail_on_compile || forge_hit) ? 1 : 0;
}

static void vk_copy_entry_name(char dst[VK_WIRE_MAX_ENTRY_NAME], const char *src) {
    bs_mem_zero(NULL, dst, VK_WIRE_MAX_ENTRY_NAME);
    if (!src || !src[0]) return;
    size_t n = 0u;
    while (n + 1u < VK_WIRE_MAX_ENTRY_NAME && src[n] != '\0') n++;
    if (n > 0u) bs_mem_copy(NULL, dst, VK_WIRE_MAX_ENTRY_NAME - 1u, src, n);
}

static uint8_t vk_rob_buf_active(VkPipelineRobustnessBufferBehavior b, int dev_rob) {
    if (b == VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED) return 0u;
    if (b == VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS ||
        b == VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_2) {
        return 1u;
    }
    return dev_rob ? 1u : 0u;
}

static uint8_t vk_resolve_stage_robust(int dev_rob, const VkPipelineRobustnessCreateInfo *pipe_rob,
                                       const void *stage_pnext) {
    int buf_rob = (dev_rob & 1) ? 1 : 0;
    int null_d  = (dev_rob & 2) ? 1 : 0;
    const VkPipelineRobustnessCreateInfo *sr =
        (const VkPipelineRobustnessCreateInfo *)bs_vk_fe_find_pnext_const(
            stage_pnext, VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO);
    const VkPipelineRobustnessCreateInfo *eff = sr ? sr : pipe_rob;
    if (!eff) {
        uint8_t f = buf_rob ? (uint8_t)(VK_WIRE_ROBUST_UBO | VK_WIRE_ROBUST_SSBO | VK_WIRE_ROBUST_VTX) : 0u;
        return null_d ? (uint8_t)(f | VK_WIRE_ROBUST_NULL_TEX) : f;
    }
    uint8_t f = 0u;
    if (null_d || vk_rob_buf_active(eff->uniformBuffers, buf_rob)) f |= (uint8_t)VK_WIRE_ROBUST_UBO;
    if (null_d || vk_rob_buf_active(eff->storageBuffers, buf_rob)) f |= (uint8_t)VK_WIRE_ROBUST_SSBO;
    if (null_d || vk_rob_buf_active(eff->vertexInputs,   buf_rob)) f |= (uint8_t)VK_WIRE_ROBUST_VTX;
    if (null_d) f |= (uint8_t)VK_WIRE_ROBUST_NULL_TEX;
    return f;
}

enum { VK_GS_VS = 0u, VK_GS_FS, VK_GS_TCS, VK_GS_TES, VK_GS_TASK, VK_GS_MESH, VK_GS_GS, VK_GS_COUNT };

typedef struct vk_gfx_stages {
    uint32_t             id[VK_GS_COUNT];
    uint32_t             sc[VK_GS_COUNT];
    vk_wire_spec_const_t sp[VK_GS_COUNT][VK_WIRE_MAX_SPECS];
    char                 ep[VK_GS_COUNT][VK_WIRE_MAX_ENTRY_NAME];
    uint8_t              rob[VK_GS_COUNT];
    VkShaderModule       inline_mods[8];
    uint32_t             inline_mod_cnt;
} vk_gfx_stages_t;

static void vk_gfx_free_inline_mods(VkDevice device, const vk_gfx_stages_t *st) {
    for (uint32_t i = 0u; i < st->inline_mod_cnt; i++) {
        vkDestroyShaderModule(device, st->inline_mods[i], NULL);
    }
}

typedef struct vk_gfx_stage_slot {
    VkShaderStageFlagBits bit;
    uint32_t              idx;
} vk_gfx_stage_slot_t;

static void vk_gfx_collect_stages(VkDevice device, const VkGraphicsPipelineCreateInfo *ci, vk_gfx_stages_t *st) {
    static constexpr vk_gfx_stage_slot_t kGfxStageSlots[VK_GS_COUNT] = {
        { VK_SHADER_STAGE_VERTEX_BIT,                  VK_GS_VS   },
        { VK_SHADER_STAGE_FRAGMENT_BIT,                VK_GS_FS   },
        { VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,    VK_GS_TCS  },
        { VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, VK_GS_TES  },
        { VK_SHADER_STAGE_TASK_BIT_EXT,                VK_GS_TASK },
        { VK_SHADER_STAGE_MESH_BIT_EXT,                VK_GS_MESH },
        { VK_SHADER_STAGE_GEOMETRY_BIT,                VK_GS_GS   },
    };
    bs_mem_zero(NULL, st, sizeof(*st));
    int dev_rob = bs_vk_fe_dev_robust_buf(device);
    const VkPipelineRobustnessCreateInfo *pipe_rob =
        (const VkPipelineRobustnessCreateInfo *)bs_vk_fe_find_pnext_const(
            ci->pNext, VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO);
    for (uint32_t s = 0u; s < ci->stageCount; s++) {
        VkShaderModule tmp_sm = VK_NULL_HANDLE;
        uint32_t mid = vk_resolve_stage_shader_id(device, &ci->pStages[s], &tmp_sm);
        if (tmp_sm != VK_NULL_HANDLE) {
            if (st->inline_mod_cnt < 8u) st->inline_mods[st->inline_mod_cnt++] = tmp_sm;
            else vkDestroyShaderModule(device, tmp_sm, NULL);
        }
        if (mid == 0u) continue;
        for (uint32_t k = 0u; k < VK_GS_COUNT; k++) {
            if (ci->pStages[s].stage == kGfxStageSlots[k].bit) {
                uint32_t idx = kGfxStageSlots[k].idx;
                st->id[idx]  = mid;
                st->rob[idx] = vk_resolve_stage_robust(dev_rob, pipe_rob, ci->pStages[s].pNext);
                extract_spec_consts(ci->pStages[s].pSpecializationInfo, st->sp[idx], &st->sc[idx]);
                vk_copy_entry_name(st->ep[idx], ci->pStages[s].pName);
                break;
            }
        }
    }
}

static void vk_gfx_fill_stages_and_tess(const VkGraphicsPipelineCreateInfo *ci, const vk_gfx_stages_t *st,
                                        vk_wire_gfx_pipe_desc_t *d) {
    d->vs_mod_id       = st->id[VK_GS_VS];   d->fs_mod_id       = st->id[VK_GS_FS];
    d->vs_spec_count   = st->sc[VK_GS_VS];   d->fs_spec_count   = st->sc[VK_GS_FS];
    bs_mem_copy(NULL, d->vs_specs, sizeof(d->vs_specs), st->sp[VK_GS_VS], sizeof(d->vs_specs));
    bs_mem_copy(NULL, d->fs_specs, sizeof(d->fs_specs), st->sp[VK_GS_FS], sizeof(d->fs_specs));
    d->tcs_mod_id      = st->id[VK_GS_TCS];  d->tes_mod_id      = st->id[VK_GS_TES];
    d->tcs_spec_count  = st->sc[VK_GS_TCS];  d->tes_spec_count  = st->sc[VK_GS_TES];
    bs_mem_copy(NULL, d->tcs_specs, sizeof(d->tcs_specs), st->sp[VK_GS_TCS], sizeof(d->tcs_specs));
    bs_mem_copy(NULL, d->tes_specs, sizeof(d->tes_specs), st->sp[VK_GS_TES], sizeof(d->tes_specs));
    d->task_mod_id     = st->id[VK_GS_TASK]; d->mesh_mod_id     = st->id[VK_GS_MESH];
    d->task_spec_count = st->sc[VK_GS_TASK]; d->mesh_spec_count = st->sc[VK_GS_MESH];
    bs_mem_copy(NULL, d->task_specs, sizeof(d->task_specs), st->sp[VK_GS_TASK], sizeof(d->task_specs));
    bs_mem_copy(NULL, d->mesh_specs, sizeof(d->mesh_specs), st->sp[VK_GS_MESH], sizeof(d->mesh_specs));
    d->gs_mod_id       = st->id[VK_GS_GS];   d->gs_spec_count   = st->sc[VK_GS_GS];
    bs_mem_copy(NULL, d->gs_specs, sizeof(d->gs_specs), st->sp[VK_GS_GS], sizeof(d->gs_specs));
    bs_mem_copy(NULL, d->vs_entry_name,   sizeof(d->vs_entry_name),   st->ep[VK_GS_VS],   sizeof(d->vs_entry_name));
    bs_mem_copy(NULL, d->fs_entry_name,   sizeof(d->fs_entry_name),   st->ep[VK_GS_FS],   sizeof(d->fs_entry_name));
    bs_mem_copy(NULL, d->tcs_entry_name,  sizeof(d->tcs_entry_name),  st->ep[VK_GS_TCS],  sizeof(d->tcs_entry_name));
    bs_mem_copy(NULL, d->tes_entry_name,  sizeof(d->tes_entry_name),  st->ep[VK_GS_TES],  sizeof(d->tes_entry_name));
    bs_mem_copy(NULL, d->task_entry_name, sizeof(d->task_entry_name), st->ep[VK_GS_TASK], sizeof(d->task_entry_name));
    bs_mem_copy(NULL, d->mesh_entry_name, sizeof(d->mesh_entry_name), st->ep[VK_GS_MESH], sizeof(d->mesh_entry_name));
    bs_mem_copy(NULL, d->gs_entry_name,   sizeof(d->gs_entry_name),   st->ep[VK_GS_GS],   sizeof(d->gs_entry_name));
    d->vs_robust_flags   = st->rob[VK_GS_VS];   d->fs_robust_flags   = st->rob[VK_GS_FS];
    d->tcs_robust_flags  = st->rob[VK_GS_TCS];  d->tes_robust_flags  = st->rob[VK_GS_TES];
    d->task_robust_flags = st->rob[VK_GS_TASK]; d->mesh_robust_flags = st->rob[VK_GS_MESH];
    d->gs_robust_flags   = st->rob[VK_GS_GS];
    if (st->id[VK_GS_TCS] != 0u && st->id[VK_GS_TES] != 0u && ci->pTessellationState) {
        d->patch_control_points = ci->pTessellationState->patchControlPoints;
        const VkPipelineTessellationDomainOriginStateCreateInfo *doci =
            (const VkPipelineTessellationDomainOriginStateCreateInfo *)bs_vk_fe_find_pnext_const(
                ci->pTessellationState->pNext,
                VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_DOMAIN_ORIGIN_STATE_CREATE_INFO);
        if (doci) d->tess_domain_origin = (uint32_t)doci->domainOrigin;
    }
}

static void vk_gfx_fill_vertex_input(const VkPipelineVertexInputStateCreateInfo *vi, vk_wire_gfx_pipe_desc_t *d) {
    if (!vi) return;
    uint32_t nb = (vi->pVertexBindingDescriptions != NULL) ? vi->vertexBindingDescriptionCount : 0u;
    if (nb > 16u) nb = 16u;
    d->vtx_bind_count = nb;
    for (uint32_t b = 0u; b < nb; b++) {
        d->vtx_binds[b].binding    = vi->pVertexBindingDescriptions[b].binding;
        d->vtx_binds[b].stride     = vi->pVertexBindingDescriptions[b].stride;
        d->vtx_binds[b].input_rate = (uint32_t)vi->pVertexBindingDescriptions[b].inputRate;
    }
    const VkPipelineVertexInputDivisorStateCreateInfo *dci =
        (const VkPipelineVertexInputDivisorStateCreateInfo *)bs_vk_fe_find_pnext_const(
            vi->pNext, VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO);
    if (dci && dci->vertexBindingDivisorCount > 0u && dci->pVertexBindingDivisors) {
        for (uint32_t di = 0u; di < dci->vertexBindingDivisorCount; di++) {
            uint32_t bi  = dci->pVertexBindingDivisors[di].binding;
            uint32_t div = dci->pVertexBindingDivisors[di].divisor;
            for (uint32_t b = 0u; b < nb; b++) {
                if (d->vtx_binds[b].binding == bi) {
                    d->vtx_binds[b].divisor = (div == 0u) ? 0xFFFFFFFFu : div;
                }
            }
        }
    }
    uint32_t na = (vi->pVertexAttributeDescriptions != NULL) ? vi->vertexAttributeDescriptionCount : 0u;
    if (na > 16u) na = 16u;
    d->vtx_attr_count = na;
    for (uint32_t k = 0u; k < na; k++) {
        const VkVertexInputAttributeDescription *ad = &vi->pVertexAttributeDescriptions[k];
        d->vtx_attrs[k].location  = ad->location;
        d->vtx_attrs[k].binding   = ad->binding;
        d->vtx_attrs[k].vk_format = (uint32_t)ad->format;
        d->vtx_attrs[k].offset    = ad->offset;
    }
}

static void vk_gfx_fill_stencil_face(const VkStencilOpState *src, vk_wire_stencil_op_t *dst) {
    dst->fail_op       = (uint32_t)src->failOp;
    dst->pass_op       = (uint32_t)src->passOp;
    dst->depth_fail_op = (uint32_t)src->depthFailOp;
    dst->compare_op    = (uint32_t)src->compareOp;
    dst->compare_mask  = src->compareMask;
    dst->write_mask    = src->writeMask;
    dst->reference     = src->reference;
}

static void vk_gfx_fill_dynamic_state(const VkPipelineDynamicStateCreateInfo *dyn, vk_wire_gfx_pipe_desc_t *d) {
    if (!dyn || dyn->dynamicStateCount == 0u || !dyn->pDynamicStates) return;
    for (uint32_t di = 0u; di < dyn->dynamicStateCount; di++) {
        switch (dyn->pDynamicStates[di]) {
            case VK_DYNAMIC_STATE_VIEWPORT:                    d->dyn_state_mask |= VK_WIRE_DYN_VIEWPORT; break;
            case VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT:         d->dyn_state_mask |= VK_WIRE_DYN_VIEWPORT | VK_WIRE_DYN_VP_WITH_COUNT; break;
            case VK_DYNAMIC_STATE_SCISSOR:                     d->dyn_state_mask |= VK_WIRE_DYN_SCISSOR; break;
            case VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT:          d->dyn_state_mask |= VK_WIRE_DYN_SCISSOR | VK_WIRE_DYN_SC_WITH_COUNT; break;
            case VK_DYNAMIC_STATE_DEPTH_BIAS:                  d->dyn_state_mask |= VK_WIRE_DYN_DEPTH_BIAS; break;
            case VK_DYNAMIC_STATE_BLEND_CONSTANTS:             d->dyn_state_mask |= VK_WIRE_DYN_BLEND_CONSTANTS; break;
            case VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK:        d->dyn_state_mask |= VK_WIRE_DYN_STENCIL_CMP_MASK; break;
            case VK_DYNAMIC_STATE_STENCIL_WRITE_MASK:          d->dyn_state_mask |= VK_WIRE_DYN_STENCIL_WR_MASK; break;
            case VK_DYNAMIC_STATE_STENCIL_REFERENCE:           d->dyn_state_mask |= VK_WIRE_DYN_STENCIL_REF; break;
            case VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE: d->dyn_state_mask |= VK_WIRE_DYN_VTX_INPUT_STRIDE; break;
            case VK_DYNAMIC_STATE_CULL_MODE:                   d->dyn_state_mask |= VK_WIRE_DYN_CULL_MODE; break;
            case VK_DYNAMIC_STATE_FRONT_FACE:                  d->dyn_state_mask |= VK_WIRE_DYN_FRONT_FACE; break;
            case VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY:          d->dyn_state_mask |= VK_WIRE_DYN_PRIMITIVE_TOPOLOGY; break;
            case VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE:           d->dyn_state_mask |= VK_WIRE_DYN_DEPTH_TEST_ENABLE; break;
            case VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE:          d->dyn_state_mask |= VK_WIRE_DYN_DEPTH_WRITE_ENABLE; break;
            case VK_DYNAMIC_STATE_DEPTH_COMPARE_OP:            d->dyn_state_mask |= VK_WIRE_DYN_DEPTH_COMPARE_OP; break;
            case VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE:    d->dyn_state_mask |= VK_WIRE_DYN_DEPTH_BOUNDS_ENABLE; break;
            case VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE:         d->dyn_state_mask |= VK_WIRE_DYN_STENCIL_TEST_ENABLE; break;
            case VK_DYNAMIC_STATE_STENCIL_OP:                  d->dyn_state_mask |= VK_WIRE_DYN_STENCIL_OP; break;
            case VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE:   d->dyn_state_mask |= VK_WIRE_DYN_RASTER_DISCARD; break;
            case VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE:           d->dyn_state_mask |= VK_WIRE_DYN_DEPTH_BIAS_ENABLE; break;
            case VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE:    d->dyn_state_mask |= VK_WIRE_DYN_PRIM_RESTART_ENABLE; break;
            case VK_DYNAMIC_STATE_LINE_WIDTH:                  d->dyn_state_mask |= VK_WIRE_DYN_LINE_WIDTH; break;
            case VK_DYNAMIC_STATE_DEPTH_BOUNDS:                d->dyn_state_mask |= VK_WIRE_DYN_DEPTH_BOUNDS; break;
            case VK_DYNAMIC_STATE_LINE_STIPPLE:                d->dyn_state_mask |= VK_WIRE_DYN_LINE_STIPPLE; break;
            case VK_DYNAMIC_STATE_SAMPLE_LOCATIONS_EXT:        d->dyn_state_mask |= VK_WIRE_DYN_SAMPLE_LOCATIONS; break;
            default: break;
        }
    }
}

static void vk_gfx_fill_viewport_state(const VkPipelineViewportStateCreateInfo *vp_st,
                                       vk_wire_gfx_pipe_desc_t *d) {
    if (!vp_st) return;
    if ((d->dyn_state_mask & VK_WIRE_DYN_VP_WITH_COUNT) == 0ull) {
        uint32_t vc = vp_st->viewportCount;
        if (vc > BS_CORE_MAX_VIEWPORTS) vc = BS_CORE_MAX_VIEWPORTS;
        d->vp_count = vc;
        if (vc > 0u && (d->dyn_state_mask & VK_WIRE_DYN_VIEWPORT) == 0ull && vp_st->pViewports) {
            const VkViewport *vp = &vp_st->pViewports[0];
            d->has_vp = 1u; d->vp_x = vp->x; d->vp_y = vp->y;
            d->vp_w = vp->width; d->vp_h = vp->height; d->vp_min_z = vp->minDepth; d->vp_max_z = vp->maxDepth;
            for (uint32_t i = 1u; i < vc; i++) {
                const VkViewport *ev = &vp_st->pViewports[i];
                d->extra_vps[i - 1u] = (vk_wire_vp_t){ ev->x, ev->y, ev->width, ev->height, ev->minDepth, ev->maxDepth };
            }
        }
    }
    if ((d->dyn_state_mask & VK_WIRE_DYN_SC_WITH_COUNT) == 0ull) {
        uint32_t sc_n = vp_st->scissorCount;
        if (sc_n > BS_CORE_MAX_VIEWPORTS) sc_n = BS_CORE_MAX_VIEWPORTS;
        d->sc_count = sc_n;
        if (sc_n > 0u && (d->dyn_state_mask & VK_WIRE_DYN_SCISSOR) == 0ull && vp_st->pScissors) {
            const VkRect2D *sc = &vp_st->pScissors[0];
            d->has_sc = 1u; d->sc_x = sc->offset.x; d->sc_y = sc->offset.y;
            d->sc_w = sc->extent.width; d->sc_h = sc->extent.height;
            for (uint32_t i = 1u; i < sc_n; i++) {
                const VkRect2D *es = &vp_st->pScissors[i];
                d->extra_scs[i - 1u] = (vk_wire_sc_t){ es->offset.x, es->offset.y, es->extent.width, es->extent.height };
            }
        }
    }
}

static void vk_gfx_fill_raster_ds(const VkGraphicsPipelineCreateInfo *ci, int has_mesh,
                                  const VkPipelineRenderingCreateInfo *dr, vk_wire_gfx_pipe_desc_t *d) {
    d->topology = (!has_mesh && ci->pInputAssemblyState)
        ? (uint32_t)ci->pInputAssemblyState->topology
        : (uint32_t)VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    d->prim_restart_enable = (!has_mesh && ci->pInputAssemblyState && ci->pInputAssemblyState->primitiveRestartEnable) ? 1u : 0u;
    if (ci->pRasterizationState) {
        const VkPipelineRasterizationStateCreateInfo *rs = ci->pRasterizationState;
        d->has_raster                = 1u;
        d->depth_clamp_enable        = rs->depthClampEnable ? 1u : 0u;
        d->rasterizer_discard_enable = rs->rasterizerDiscardEnable ? 1u : 0u;
        d->polygon_mode              = (uint32_t)rs->polygonMode;
        d->cull_mode                 = (uint32_t)rs->cullMode;
        d->front_face                = (uint32_t)rs->frontFace;
        d->depth_bias_enable         = rs->depthBiasEnable ? 1u : 0u;
        d->depth_bias_const          = rs->depthBiasConstantFactor;
        d->depth_bias_clamp          = rs->depthBiasClamp;
        d->depth_bias_slope          = rs->depthBiasSlopeFactor;
        d->line_width                = rs->lineWidth;
        const VkPipelineRasterizationLineStateCreateInfo *ls =
            (const VkPipelineRasterizationLineStateCreateInfo *)bs_vk_fe_find_pnext_const(
                rs->pNext, VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO);
        if (ls) d->line_raster_mode = (uint32_t)ls->lineRasterizationMode;
        const VkPipelineRasterizationDepthClipStateCreateInfoEXT *dc =
            (const VkPipelineRasterizationDepthClipStateCreateInfoEXT *)bs_vk_fe_find_pnext_const(
                rs->pNext, VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT);
        if (dc) {
            d->has_depth_clip_state = 1u;
            d->depth_clip_enable    = dc->depthClipEnable ? 1u : 0u;
        }
        const VkPipelineRasterizationStateStreamCreateInfoEXT *rs_st =
            (const VkPipelineRasterizationStateStreamCreateInfoEXT *)bs_vk_fe_find_pnext_const(
                rs->pNext, VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_STREAM_CREATE_INFO_EXT);
        if (rs_st && rs_st->rasterizationStream < VK_XFB_MAX_STREAMS) {
            d->rasterization_stream = rs_st->rasterizationStream;
        }
    }
    /* Vulkan 10.2: viewport, multisample, depth-stencil, and color-blend pointers are
     * ignored (and may be invalid non-NULL sentinels) when rasterization is statically disabled. */
    d->sample_count = 1u;
    int rast_disabled = (d->rasterizer_discard_enable != 0u &&
                         (d->dyn_state_mask & VK_WIRE_DYN_RASTER_DISCARD) == 0ull) ? 1 : 0;
    if (rast_disabled) return;

    vk_gfx_fill_viewport_state(ci->pViewportState, d);
    if (ci->pMultisampleState) {
        if (ci->pMultisampleState->rasterizationSamples > 1u) {
            d->sample_count = (uint32_t)ci->pMultisampleState->rasterizationSamples;
        }
        d->alpha_to_coverage_enable = ci->pMultisampleState->alphaToCoverageEnable ? 1u : 0u;
        d->alpha_to_one_enable      = ci->pMultisampleState->alphaToOneEnable ? 1u : 0u;
        d->sample_shading           = (ci->pMultisampleState->sampleShadingEnable &&
                                       ci->pMultisampleState->minSampleShading > 0.0f) ? 1u : 0u;
        if (ci->pMultisampleState->pSampleMask != NULL) {
            uint32_t valid_mask = (d->sample_count > 0u && d->sample_count < 32u)
                                      ? ((1u << d->sample_count) - 1u) : 0xFFFFFFFFu;
            d->sample_mask_kill = (~ci->pMultisampleState->pSampleMask[0]) & valid_mask;
        } else {
            d->sample_mask_kill = 0u;
        }
        const VkPipelineSampleLocationsStateCreateInfoEXT *sl =
            (const VkPipelineSampleLocationsStateCreateInfoEXT *)bs_vk_fe_find_pnext_const(
                ci->pMultisampleState->pNext, VK_STRUCTURE_TYPE_PIPELINE_SAMPLE_LOCATIONS_STATE_CREATE_INFO_EXT);
        if (sl && sl->sampleLocationsEnable) {
            d->sample_locs_enable = 1u;
            uint32_t scnt = sl->sampleLocationsInfo.sampleLocationsCount;
            if (scnt > 8u) scnt = 8u;
            if (scnt > 0u && sl->sampleLocationsInfo.pSampleLocations) {
                d->sample_locs_count = (uint8_t)scnt;
                for (uint32_t si = 0u; si < scnt; si++) {
                    d->sample_locs[si].x = sl->sampleLocationsInfo.pSampleLocations[si].x;
                    d->sample_locs[si].y = sl->sampleLocationsInfo.pSampleLocations[si].y;
                }
            }
        }
    }
    int dr_no_depth   = (ci->renderPass == VK_NULL_HANDLE && dr &&
                         dr->depthAttachmentFormat == VK_FORMAT_UNDEFINED) ? 1 : 0;
    int dr_no_stencil = (ci->renderPass == VK_NULL_HANDLE && dr &&
                         dr->stencilAttachmentFormat == VK_FORMAT_UNDEFINED) ? 1 : 0;
    if (!(dr_no_depth && dr_no_stencil) && ci->pDepthStencilState) {
        const VkPipelineDepthStencilStateCreateInfo *ds = ci->pDepthStencilState;
        d->has_ds                   = 1u;
        d->depth_test_enable        = (!dr_no_depth && ds->depthTestEnable) ? 1u : 0u;
        d->depth_write_enable       = (!dr_no_depth && ds->depthWriteEnable) ? 1u : 0u;
        d->depth_compare_op         = (uint32_t)ds->depthCompareOp;
        d->depth_bounds_test_enable = (!dr_no_depth && ds->depthBoundsTestEnable) ? 1u : 0u;
        d->min_depth_bounds         = ds->minDepthBounds;
        d->max_depth_bounds         = ds->maxDepthBounds;
        d->stencil_test_enable      = (!dr_no_stencil && ds->stencilTestEnable) ? 1u : 0u;
        vk_gfx_fill_stencil_face(&ds->front, &d->stencil_front);
        vk_gfx_fill_stencil_face(&ds->back, &d->stencil_back);
    }
}

static void vk_gfx_fill_blend(const VkGraphicsPipelineCreateInfo *ci,
                              const VkPipelineRenderingCreateInfo *dr, vk_wire_gfx_pipe_desc_t *d) {
    int rast_disabled = (d->rasterizer_discard_enable != 0u &&
                         (d->dyn_state_mask & VK_WIRE_DYN_RASTER_DISCARD) == 0ull) ? 1 : 0;
    int dr_no_color   = (ci->renderPass == VK_NULL_HANDLE && dr && dr->colorAttachmentCount == 0u) ? 1 : 0;
    if (rast_disabled || dr_no_color || !ci->pColorBlendState) return;
    d->has_blend = 1u;
    d->logic_op_enable = ci->pColorBlendState->logicOpEnable ? 1u : 0u;
    d->logic_op        = d->logic_op_enable ? (uint8_t)((uint32_t)ci->pColorBlendState->logicOp & 15u) : 0u;
    bs_mem_copy(NULL, d->blend_constants, sizeof(d->blend_constants),
                ci->pColorBlendState->blendConstants, sizeof(d->blend_constants));
    uint32_t ba_n = ci->pColorBlendState->attachmentCount;
    if (ba_n > VK_WIRE_MAX_COLOR_ATTS) ba_n = VK_WIRE_MAX_COLOR_ATTS;
    if (ba_n > 0u && ci->pColorBlendState->pAttachments) {
        d->blend_att_count = ba_n;
        for (uint32_t bi = 0u; bi < ba_n; bi++) {
            const VkPipelineColorBlendAttachmentState *ba = &ci->pColorBlendState->pAttachments[bi];
            d->blend_atts[bi].blend_enable     = ba->blendEnable ? 1u : 0u;
            d->blend_atts[bi].src_color_factor = (uint32_t)ba->srcColorBlendFactor;
            d->blend_atts[bi].dst_color_factor = (uint32_t)ba->dstColorBlendFactor;
            d->blend_atts[bi].color_blend_op   = (uint32_t)ba->colorBlendOp;
            d->blend_atts[bi].src_alpha_factor = (uint32_t)ba->srcAlphaBlendFactor;
            d->blend_atts[bi].dst_alpha_factor = (uint32_t)ba->dstAlphaBlendFactor;
            d->blend_atts[bi].alpha_blend_op   = (uint32_t)ba->alphaBlendOp;
            d->blend_atts[bi].color_write_mask = (uint32_t)ba->colorWriteMask;
        }
    }
}

static void vk_gfx_fill_render_target(const VkGraphicsPipelineCreateInfo *ci,
                                      const VkPipelineRenderingCreateInfo *dr, vk_wire_gfx_pipe_desc_t *d) {
    d->pl_id = bs_vk_fe_pipe_layout_id(ci->layout);
    uint32_t rp_id = (uint32_t)(uintptr_t)ci->renderPass;
    if (rp_id != 0u) {
        d->rp_id   = rp_id;
        d->subpass = ci->subpass;
        return;
    }
    const VkRenderingAttachmentLocationInfo *rali =
        (const VkRenderingAttachmentLocationInfo *)bs_vk_fe_find_pnext_const(
            ci->pNext, VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_LOCATION_INFO);
    if (!dr) return;
    d->has_dyn_ren = 1u;
    d->view_mask   = dr->viewMask;
    uint32_t dc = dr->colorAttachmentCount;
    if (dc > VK_WIRE_MAX_COLOR_ATTS) dc = VK_WIRE_MAX_COLOR_ATTS;
    if (dc == 0u || !dr->pColorAttachmentFormats) return;
    if (rali && rali->colorAttachmentCount > 0u && rali->pColorAttachmentLocations) {
        vk_wire_blend_att_t orig_b[VK_WIRE_MAX_COLOR_ATTS];
        bs_mem_copy(NULL, orig_b, sizeof(orig_b), d->blend_atts, sizeof(orig_b));
        uint32_t orig_bc = d->blend_att_count;
        bs_mem_zero(NULL, d->blend_atts, sizeof(d->blend_atts));
        uint32_t max_c = 0u;
        for (uint32_t k = 0u; k < dc; k++) {
            uint32_t loc = (k < rali->colorAttachmentCount) ? rali->pColorAttachmentLocations[k] : k;
            if (loc != VK_ATTACHMENT_UNUSED && loc < VK_WIRE_MAX_COLOR_ATTS) {
                d->dyn_color_formats[loc] = (uint32_t)dr->pColorAttachmentFormats[k];
                if (k < orig_bc) d->blend_atts[loc] = orig_b[k];
                if (loc + 1u > max_c) max_c = loc + 1u;
            }
        }
        d->dyn_color_count = max_c;
        if (orig_bc > 0u) d->blend_att_count = max_c;
    } else {
        d->dyn_color_count = dc;
        for (uint32_t k = 0u; k < dc; k++) {
            d->dyn_color_formats[k] = (uint32_t)dr->pColorAttachmentFormats[k];
        }
    }
}

static VkResult vk_gfx_create_one(VkDevice device, bs_vk_client_t *cli, vk_pipe_cache_obj_t *pc,
                                  const VkGraphicsPipelineCreateInfo *ci, const vk_gfx_stages_t *st,
                                  VkPipeline *out_pipe) {
    *out_pipe = VK_NULL_HANDLE;
    uint32_t vgpso_id = vk_pipe_alloc_vgpso(device);
    if (vgpso_id == 0u) {
        bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_VK_ERROR, VK_FE_OP_CREATE_GFX_PIPELINES,
                                  st->id[VK_GS_VS], 1u, (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    vk_pipe_obj_t *po = (vk_pipe_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(vk_pipe_obj_t));
    if (!po) {
        bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_VK_ERROR, VK_FE_OP_CREATE_GFX_PIPELINES,
                                  vgpso_id, 2u, (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY);
        vk_pipe_free_vgpso(device, vgpso_id);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    po->pipe_id    = vgpso_id;
    po->is_compute = 0u;

    uint32_t dsz = (uint32_t)((sizeof(vk_wire_gfx_pipe_desc_t) + 15u) & ~15u);
    bs_vk_bulk_ref_t dref;
    uint64_t dpin = 0ull;
    vk_wire_gfx_pipe_desc_t *d = (vk_wire_gfx_pipe_desc_t *)bs_vk_fe_alloc_staging_pinned_retry(device, dsz, 16u, 0ull, &dref, &dpin);
    if (!d) {
        bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_VK_ERROR, VK_FE_OP_CREATE_GFX_PIPELINES,
                                  vgpso_id, 3u, (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY);
        vk_pipe_free_vgpso(device, vgpso_id);
        bs_mem_host_free(NULL, po);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }

    bs_mem_zero(NULL, d, sizeof(*d));
    d->vgpso_id = vgpso_id;
    int has_mesh = (st->id[VK_GS_MESH] != 0u) ? 1 : 0;
    const VkPipelineRenderingCreateInfo *dr = (ci->renderPass == VK_NULL_HANDLE)
        ? (const VkPipelineRenderingCreateInfo *)bs_vk_fe_find_pnext_const(
              ci->pNext, VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO)
        : NULL;
    vk_gfx_fill_dynamic_state(ci->pDynamicState, d);
    vk_gfx_fill_stages_and_tess(ci, st, d);
    if (!has_mesh) vk_gfx_fill_vertex_input(ci->pVertexInputState, d);
    vk_gfx_fill_raster_ds(ci, has_mesh, dr, d);
    vk_gfx_fill_blend(ci, dr, d);
    vk_gfx_fill_render_target(ci, dr, d);
    uint32_t log_rp = d->rp_id, log_sub = d->subpass;

    vk_create_pipeline_pkt_t pkt;
    bs_mem_zero(NULL, &pkt, sizeof(pkt));
    pkt.vgpso_id   = vgpso_id;
    pkt.fence_slot = VK_FENCE_NONE;
    pkt.desc_bytes = (uint32_t)sizeof(vk_wire_gfx_pipe_desc_t);
    pkt.desc_ref   = dref;
    int send_rc = bs_vk_client_send_pkt(cli, VK_KIND_CREATE_PIPELINE, &pkt, (uint32_t)sizeof(pkt));
    bs_vk_client_unpin_staging(cli, dpin);
    if (send_rc != BS_VK_CLI_OK) {
        bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_VK_ERROR, VK_FE_OP_CREATE_GFX_PIPELINES,
                                  vgpso_id, 4u, (uint32_t)VK_ERROR_DEVICE_LOST);
        vk_pipe_free_vgpso(device, vgpso_id);
        bs_mem_host_free(NULL, po);
        return VK_ERROR_DEVICE_LOST;
    }
    *out_pipe = (VkPipeline)(uintptr_t)po;
    if (pc) __atomic_fetch_add(&pc->pipelines_built, 1u, __ATOMIC_RELEASE);
    VK_TRACE("vkCreateGraphicsPipelines vid=%u vs=%u fs=%u rp=%u sub=%u",
             vgpso_id, st->id[VK_GS_VS], st->id[VK_GS_FS], log_rp, log_sub);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateGraphicsPipelines(VkDevice device, VkPipelineCache cache,
                                                         uint32_t createInfoCount,
                                                         const VkGraphicsPipelineCreateInfo *pCreateInfos,
                                                         const VkAllocationCallbacks *a,
                                                         VkPipeline *pPipelines) {
    (void)a;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    vk_pipe_cache_obj_t *pc = vk_pipe_cache_from_handle(cache);
    vk_pipe_batch_fb_t b;
    vk_pipe_batch_fb_init(&b, createInfoCount);
    VkResult ret = VK_SUCCESS;
    uint32_t created_n = 0u;

    for (uint32_t i = 0u; i < createInfoCount; i++) {
        const VkGraphicsPipelineCreateInfo *ci = &pCreateInfos[i];
        const VkPipelineCreationFeedbackCreateInfo *fb = vk_find_pipe_feedback(ci->pNext);
        if (b.fbs)  b.fbs[i]  = fb;
        if (b.hits) b.hits[i] = 0u;
        if (fb && b.q0s) b.q0s[i] = bs_vk_os_time_ns();

        vk_gfx_stages_t st;
        vk_gfx_collect_stages(device, ci, &st);
        VkPipelineCreateFlags2 pflags = bs_vk_fe_resolve_pipe_flags2(ci->pNext, ci->flags);
        vk_pipe_cache_probe_t probe = {
            0, st.id[VK_GS_VS], st.id[VK_GS_FS], st.sp[VK_GS_VS], st.sc[VK_GS_VS], st.sp[VK_GS_FS], st.sc[VK_GS_FS], pflags
        };
        if (!vk_pipe_check_cache(device, pc, &probe, fb, b.hits ? &b.hits[i] : NULL)) {
            vk_gfx_free_inline_mods(device, &st);
            pPipelines[i] = VK_NULL_HANDLE;
            if (fb && b.q0s) vk_fill_pipe_feedback(fb, b.q0s[i], 0);
            if (b.fbs) b.fbs[i] = NULL;
            ret = VK_PIPELINE_COMPILE_REQUIRED;
            if ((pflags & (uint64_t)VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT) != 0ull) {
                for (uint32_t r = i + 1u; r < createInfoCount; r++) {
                    pPipelines[r] = VK_NULL_HANDLE;
                    if (b.fbs) b.fbs[r] = NULL;
                }
                break;
            }
            continue;
        }
        VkResult r = vk_gfx_create_one(device, cli, pc, ci, &st, &pPipelines[i]);
        vk_gfx_free_inline_mods(device, &st);
        if (r == VK_SUCCESS) {
            created_n++;
        } else {
            ret = r;
            if (r == VK_ERROR_DEVICE_LOST) break;
        }
    }

    vk_pipe_batch_fb_finish(&b, device, createInfoCount, created_n);
    return ret;
}

static VkResult vk_comp_create_one(VkDevice device, bs_vk_client_t *cli, vk_pipe_cache_obj_t *pc,
                                   const VkComputePipelineCreateInfo *ci, uint32_t cs_mid,
                                   const vk_wire_spec_const_t *cs_sp, uint32_t cs_sc,
                                   VkPipelineCreateFlags2 pflags,
                                   VkPipeline *out_pipe, uint32_t *created_n) {
    *out_pipe = VK_NULL_HANDLE;
    vk_pipe_obj_t *po = (vk_pipe_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(vk_pipe_obj_t));
    if (!po) {
        bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_VK_ERROR, VK_FE_OP_CREATE_COMP_PIPELINES,
                                  cs_mid, 1u, (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    po->is_compute = 1u;
    if (cs_mid != 0u && cli) {
        uint32_t vid = vk_pipe_alloc_vcpso(device);
        if (vid == 0u) {
            bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_VK_ERROR, VK_FE_OP_CREATE_COMP_PIPELINES,
                                      cs_mid, 2u, (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY);
            bs_mem_host_free(NULL, po);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        vk_create_compute_pipe_pkt_t pkt;
        bs_mem_zero(NULL, &pkt, sizeof(pkt));
        pkt.pso_slot   = vid;
        pkt.pso_gen    = 1u;
        pkt.cs_mod_id  = cs_mid;
        pkt.spec_count = cs_sc;
        pkt.fence_slot = VK_FENCE_NONE;
        bs_mem_copy(NULL, pkt.specs, sizeof(pkt.specs), cs_sp, sizeof(pkt.specs));
        pkt.pl_id = bs_vk_fe_pipe_layout_id(ci->layout);
        vk_copy_entry_name(pkt.cs_entry_name, ci->stage.pName);
        const VkPipelineRobustnessCreateInfo *pipe_rob =
            (const VkPipelineRobustnessCreateInfo *)bs_vk_fe_find_pnext_const(
                ci->pNext, VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO);
        pkt.robust_flags = (uint32_t)vk_resolve_stage_robust(
            bs_vk_fe_dev_robust_buf(device), pipe_rob, ci->stage.pNext);
        if ((pflags & (uint64_t)VK_PIPELINE_CREATE_DISPATCH_BASE_BIT) != 0ull) {
            pkt.comp_flags |= VK_WIRE_COMP_FLAG_DISPATCH_BASE;
        }
        if (bs_vk_client_send_pkt(cli, VK_KIND_CREATE_COMPUTE_PIPE, &pkt, (uint32_t)sizeof(pkt)) != BS_VK_CLI_OK) {
            bs_vk_fe_nibbler_emit_dev(device, VK_FE_NIB_VK_ERROR, VK_FE_OP_CREATE_COMP_PIPELINES,
                                      vid, 3u, (uint32_t)VK_ERROR_DEVICE_LOST);
            vk_pipe_free_vcpso(device, vid);
            bs_mem_host_free(NULL, po);
            return VK_ERROR_DEVICE_LOST;
        }
        po->pipe_id = vid;
        (*created_n)++;
    }
    *out_pipe = (VkPipeline)(uintptr_t)po;
    if (pc) __atomic_fetch_add(&pc->pipelines_built, 1u, __ATOMIC_RELEASE);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateComputePipelines(VkDevice device, VkPipelineCache cache,
                                                        uint32_t count, const VkComputePipelineCreateInfo *pInfos,
                                                        const VkAllocationCallbacks *a, VkPipeline *pPipes) {
    (void)a;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    vk_pipe_cache_obj_t *pc = vk_pipe_cache_from_handle(cache);
    vk_pipe_batch_fb_t b;
    vk_pipe_batch_fb_init(&b, count);
    VkResult ret = VK_SUCCESS;
    uint32_t created_n = 0u;
    VK_TRACE("vkCreateComputePipelines count=%u", count);

    for (uint32_t i = 0u; i < count; i++) {
        const VkComputePipelineCreateInfo *ci = &pInfos[i];
        const VkPipelineCreationFeedbackCreateInfo *fb = vk_find_pipe_feedback(ci->pNext);
        if (b.fbs)  b.fbs[i]  = fb;
        if (b.hits) b.hits[i] = 0u;
        if (fb && b.q0s) b.q0s[i] = bs_vk_os_time_ns();

        VkShaderModule cs_inline_mod = VK_NULL_HANDLE;
        uint32_t cs_mid = vk_resolve_stage_shader_id(device, &ci->stage, &cs_inline_mod);
        vk_wire_spec_const_t cs_sp[VK_WIRE_MAX_SPECS];
        uint32_t cs_sc = 0u;
        bs_mem_zero(NULL, cs_sp, sizeof(cs_sp));
        extract_spec_consts(ci->stage.pSpecializationInfo, cs_sp, &cs_sc);

        VkPipelineCreateFlags2 pflags = bs_vk_fe_resolve_pipe_flags2(ci->pNext, ci->flags);
        vk_pipe_cache_probe_t probe = { 1, cs_mid, 0u, cs_sp, cs_sc, NULL, 0u, pflags };
        if (!vk_pipe_check_cache(device, pc, &probe, fb, b.hits ? &b.hits[i] : NULL)) {
            if (cs_inline_mod != VK_NULL_HANDLE) vkDestroyShaderModule(device, cs_inline_mod, NULL);
            pPipes[i] = VK_NULL_HANDLE;
            if (fb && b.q0s) vk_fill_pipe_feedback(fb, b.q0s[i], 0);
            if (b.fbs) b.fbs[i] = NULL;
            ret = VK_PIPELINE_COMPILE_REQUIRED;
            if ((pflags & (uint64_t)VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT) != 0ull) {
                for (uint32_t r = i + 1u; r < count; r++) {
                    pPipes[r] = VK_NULL_HANDLE;
                    if (b.fbs) b.fbs[r] = NULL;
                }
                break;
            }
            continue;
        }
        VkResult r = vk_comp_create_one(device, cli, pc, ci, cs_mid, cs_sp, cs_sc, pflags, &pPipes[i], &created_n);
        if (cs_inline_mod != VK_NULL_HANDLE) vkDestroyShaderModule(device, cs_inline_mod, NULL);
        if (r != VK_SUCCESS) {
            ret = r;
            if (r == VK_ERROR_DEVICE_LOST) break;
        }
    }

    vk_pipe_batch_fb_finish(&b, device, count, created_n);
    return ret;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyPipeline(VkDevice d, VkPipeline p, const VkAllocationCallbacks *a) {
    (void)a;
    vk_pipe_obj_t *po = (vk_pipe_obj_t *)(uintptr_t)p;
    if (d && po && po->pipe_id != 0u) {
        uint32_t dk = (po->is_compute == 2u) ? VK_DESTROY_KIND_RT_PSO
                    : (po->is_compute ? VK_DESTROY_KIND_CPSO : VK_DESTROY_KIND_GPSO);
        bs_vk_client_send_destroy_res(bs_vk_fe_dev_cli(d), dk, po->pipe_id, 1u);
        if (po->is_compute == 2u)      vk_pipe_free_vrt(d, po->pipe_id);
        else if (po->is_compute == 1u) vk_pipe_free_vcpso(d, po->pipe_id);
        else                           vk_pipe_free_vgpso(d, po->pipe_id);
        po->pipe_id = 0u;
    }
    bs_mem_host_free(NULL, po);
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPipelineCacheData(VkDevice d, VkPipelineCache c, size_t *sz, void *data) {
    if (!sz) return VK_SUCCESS;
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(d);
    if (!cli) { *sz = 0u; return VK_SUCCESS; }
    vk_pipe_cache_obj_t *pc = vk_pipe_cache_from_handle(c);
    uint32_t empty_only = (pc && !pc->had_initial_data &&
                           __atomic_load_n(&pc->pipelines_built, __ATOMIC_ACQUIRE) == 0u) ? 1u : 0u;

    /* Query real compiled shader/AIR pipeline cache directly from ARM64 Forge (zero fake headers!). */
    if (!data) {
        vk_ans_cache_pkt_t ans;
        if (bs_vk_fe_ask_query(d, VK_ASK_PIPE_CACHE_SIZE, 0u, empty_only, 0ull,
                               NULL, &ans, (uint32_t)sizeof(ans))) {
            *sz = (size_t)ans.byte_size;
        } else {
            *sz = 0u;
        }
        return VK_SUCCESS;
    }

    size_t req_cap = *sz;
    if (req_cap == 0u) { *sz = 0u; return VK_INCOMPLETE; }
    if (req_cap < 32u) { *sz = 0u; return VK_INCOMPLETE; }
    if (req_cap > (size_t)1024u * 1024u * 1024u) req_cap = (size_t)1024u * 1024u * 1024u;

    /* Stream serialized pipeline cache from ARM64 Forge in bounded UMA chunks (<= 2 MiB). */
    uint32_t want_chunk = (req_cap < (size_t)(2u * 1024u * 1024u)) ? (uint32_t)req_cap : (2u * 1024u * 1024u);
    uint32_t chunk_max = 0u;
    int persist = 0;
    bs_vk_bulk_ref_t ref;
    void *uma = vk_pcache_alloc_chunk_buf(d, cli, want_chunk, 1, &chunk_max, &persist, &ref);
    if (!uma) {
        bs_vk_fe_nibbler_emit_dev(d, VK_FE_NIB_VK_ERROR, VK_FE_OP_STAGING_ALLOC,
                                  want_chunk, 5u, (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY);
        *sz = 0u;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }

    size_t   total_copied = 0u;
    uint32_t last_status  = 0u;
    uint8_t *out_bytes    = (uint8_t *)data;
    while (total_copied < req_cap) {
        size_t rem = req_cap - total_copied;
        uint32_t want = (rem < (size_t)chunk_max) ? (uint32_t)rem : chunk_max;

        vk_ans_cache_pkt_t ans;
        if (!bs_vk_fe_ask_query(d, VK_ASK_PIPE_CACHE_DATA, want, empty_only,
                                (uint64_t)total_copied, &ref, &ans, (uint32_t)sizeof(ans))) {
            break;
        }

        uint32_t copy_n = (ans.byte_size <= want) ? ans.byte_size : want;
        if (copy_n > 0u) {
            bs_mem_copy(NULL, out_bytes + total_copied, copy_n, uma, copy_n);
            total_copied += (size_t)copy_n;
        }
        last_status = ans.status;
        if (empty_only || copy_n == 0u || last_status == 0u) break;
    }

    if (persist) {
        bs_vk_client_retire_persistent(cli, &ref, bs_vk_fe_dev_live_retire_epoch(d, 1ull));
    }
    *sz = total_copied;
    return (last_status == 1u) ? VK_INCOMPLETE : VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkMergePipelineCaches(VkDevice d, VkPipelineCache dst, uint32_t n, const VkPipelineCache *src) {
    (void)d;
    vk_pipe_cache_obj_t *dpc = vk_pipe_cache_from_handle(dst);
    if (dpc && src) {
        for (uint32_t i = 0u; i < n; i++) {
            vk_pipe_cache_obj_t *spc = vk_pipe_cache_from_handle(src[i]);
            if (spc) {
                if (spc->had_initial_data) dpc->had_initial_data = 1u;
                uint32_t built = __atomic_load_n(&spc->pipelines_built, __ATOMIC_ACQUIRE);
                if (built > 0u) __atomic_fetch_add(&dpc->pipelines_built, built, __ATOMIC_RELEASE);
            }
        }
    }
    return VK_SUCCESS;
}

int bs_vk_fe_pipe_resolve(VkPipeline pipe, uint32_t *out_id, uint32_t *out_is_compute) {
    vk_pipe_obj_t *po = (vk_pipe_obj_t *)(uintptr_t)pipe;
    if (!po || po->pipe_id == 0u) return 0;
    if (out_id)         *out_id         = po->pipe_id;
    if (out_is_compute) *out_is_compute = po->is_compute;
    return 1;
}

VkResult bs_vk_fe_pipe_alloc_rt(VkDevice device, uint32_t *out_vrt_id, VkPipeline *out_pipe) {
    if (!out_vrt_id || !out_pipe) return VK_ERROR_INITIALIZATION_FAILED;
    *out_vrt_id = 0u;
    *out_pipe   = VK_NULL_HANDLE;
    vk_pipe_obj_t *po = (vk_pipe_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*po));
    if (!po) return VK_ERROR_OUT_OF_HOST_MEMORY;
    uint32_t vrt_id = vk_pipe_alloc_vrt(device);
    if (vrt_id == 0u) {
        bs_mem_host_free(NULL, po);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    po->pipe_id    = vrt_id;
    po->is_compute = 2u;
    *out_vrt_id    = vrt_id;
    *out_pipe      = (VkPipeline)(uintptr_t)po;
    return VK_SUCCESS;
}

void bs_vk_fe_pipe_free_rt_handle(VkDevice device, VkPipeline pipe) {
    vk_pipe_obj_t *po = (vk_pipe_obj_t *)(uintptr_t)pipe;
    if (!po) return;
    if (device && po->pipe_id != 0u) {
        vk_pipe_free_vrt(device, po->pipe_id);
        po->pipe_id = 0u;
    }
    bs_mem_host_free(NULL, po);
}

void bs_vk_fe_pipe_pack_stage_common(VkDevice device, const VkPipelineShaderStageCreateInfo *st,
                                     const void *pipe_pnext, uint32_t *out_mod_id,
                                     VkShaderModule *out_tmp_mod, uint32_t *out_spec_cnt,
                                     vk_wire_spec_const_t out_specs[VK_WIRE_MAX_SPECS],
                                     uint32_t *out_robust, char out_entry[VK_WIRE_MAX_ENTRY_NAME]) {
    if (out_mod_id)   *out_mod_id   = 0u;
    if (out_tmp_mod)  *out_tmp_mod  = VK_NULL_HANDLE;
    if (out_spec_cnt) *out_spec_cnt = 0u;
    if (out_robust)   *out_robust   = 0u;
    if (!st) return;
    uint32_t mid = vk_resolve_stage_shader_id(device, st, out_tmp_mod);
    if (out_mod_id) *out_mod_id = mid;
    if (out_specs && out_spec_cnt) {
        bs_mem_zero(NULL, out_specs, VK_WIRE_MAX_SPECS * sizeof(out_specs[0]));
        extract_spec_consts(st->pSpecializationInfo, out_specs, out_spec_cnt);
    }
    if (out_robust) {
        const VkPipelineRobustnessCreateInfo *pipe_rob =
            (const VkPipelineRobustnessCreateInfo *)bs_vk_fe_find_pnext_const(
                pipe_pnext, VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO);
        *out_robust = vk_resolve_stage_robust(bs_vk_fe_dev_robust_buf(device), pipe_rob, st->pNext);
    }
    if (out_entry) vk_copy_entry_name(out_entry, st->pName);
}
