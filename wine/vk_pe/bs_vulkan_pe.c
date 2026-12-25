/*
 * Blacksmith/wine/vk_pe/bs_vulkan_pe.c
 * Self-contained ARM64EC / x86_64 PE Khronos Vulkan Frontend DLL (vulkan-1.dll)
 * for Parallel In-Process Blacksmith C4.
 *
 * ZERO Ring A/B, ZERO mtlf_port, ZERO mtlf_store, ZERO bs_m*.bin, ZERO wayback/ includes.
 * All Vulkan packets, queries, UMA mappings, and Win32 display relays flow directly
 * in-process through bs_vk_ingress_client -> bs_forge_ingress.dll -> bs_forge_ingress.so
 * -> bs_forge_ingress on the calling thread.
 */
#include <stdbool.h>
#include <stddef.h>
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>

#include "bs_vk_ingress_client.h"
#include "bs_vk_os.h"
#include "bs_vk_wsi.h"
#include "bs_abi_vk_wire.h"
#include "bs_vk_fe_core.h"
#include "bs_vk_fe_pnext.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "bs_bellows_mem_ops.h"
#include <string.h>

#define VK_STATS_MAX_SAMPLES   16384u

typedef struct vk_dev_obj       vk_dev_obj_t;
typedef struct vk_inst_obj      vk_inst_obj_t;
typedef struct vk_phys_dev_obj  vk_phys_dev_obj_t;
typedef struct vk_queue_obj     vk_queue_obj_t;

#define VK_TRACE(...) bs_vk_wsi_tracef(__VA_ARGS__)
#define VK_DIAG(...)  bs_vk_wsi_diagf(__VA_ARGS__)

struct vk_phys_dev_obj {
    VK_LOADER_DATA  loader_data;
    vk_inst_obj_t  *inst;
};

struct vk_queue_obj {
    VK_LOADER_DATA  loader_data;
    vk_dev_obj_t   *dev;
    uint32_t        family;
    uint32_t        index;
};

struct vk_inst_obj {
    VK_LOADER_DATA    loader_data;
    vk_phys_dev_obj_t phys_dev;
    bs_vk_client_t   *cli;
    uint32_t        in_flight;
    int             force_headless;
    int             force_readback;
    int             keep_host;
    int             stats_enable;
    uint32_t        stats_active;
    uint64_t        prof_ask_ns[BS_VK_FE_ASK_HIST_CAP];
    uint64_t        prof_ask_calls[BS_VK_FE_ASK_HIST_CAP];
    uint32_t          force_w;
    uint32_t          force_h;
    bs_vk_wsi_t      *wsi;
    /* Atomic cached Vulkan 1.4 feature bitmask updated on each live VK_ASK_PROPS query */
    uint32_t          feat_v14;
    char             *ext_buf; /* double-NUL-terminated list of enabled instance extensions */
    /* Immutable per-instance host caps blob cached on first query under substate_lock */
    vk_wire_caps_blob_t *cached_caps_blob;
    /* DIP opaque per-instance domain substates (resources, rt_ext) */
    bs_vk_mutex_t        substate_lock;
    void                *substates[BS_VK_FE_INST_SUB_MAX];
    bs_vk_fe_sub_dtor_fn substate_dtors[BS_VK_FE_INST_SUB_MAX];
};

struct vk_dev_obj {
    VK_LOADER_DATA       loader_data;
    vk_queue_obj_t       queue;
    vk_inst_obj_t       *inst;
    uint64_t             present_n;
    bs_vk_mutex_t        drain_lock;
    uint32_t             swap_w;
    uint32_t             swap_h;
    /* Optional MTLF_VK_STATS=1 per-frame latency telemetry (0 overhead when disabled) */
    uint64_t             t_prev_ns;
    uint64_t             t_first_meas_ns;
    uint64_t             t_last_meas_ns;
    uint32_t             stats_warmup;
    uint32_t             stats_count;
    double              *stats_ms;
    uint64_t             prof_wait_ns;
    uint64_t             prof_pump_ns;
    uint64_t             prof_b_ns[BS_VK_FE_PROF_COUNT];
    uint64_t             prof_b_calls[BS_VK_FE_PROF_COUNT];
    bs_vk_fe_par_stats_t par_stats;
    char                *ext_buf; /* double-NUL-terminated list of enabled device extensions */
    uint8_t              robust_buf_enabled; /* bit0=robustBufferAccess[2]/nullDesc, bit1=nullDescriptor */
    /* DIP opaque per-device domain substates (resources, desc, pipeline, sync, priv) */
    bs_vk_mutex_t        substate_lock;
    void                *substates[BS_VK_FE_DEV_SUB_MAX];
    bs_vk_fe_sub_dtor_fn substate_dtors[BS_VK_FE_DEV_SUB_MAX];
};

_Static_assert(offsetof(vk_inst_obj_t,     loader_data) == 0u, "VkInstance loader_data must be at offset 0");
_Static_assert(offsetof(vk_phys_dev_obj_t, loader_data) == 0u, "VkPhysicalDevice loader_data must be at offset 0");
_Static_assert(offsetof(vk_dev_obj_t,      loader_data) == 0u, "VkDevice loader_data must be at offset 0");
_Static_assert(offsetof(vk_queue_obj_t,    loader_data) == 0u, "VkQueue loader_data must be at offset 0");

static inline vk_inst_obj_t *vk_phys_to_inst(VkPhysicalDevice p) {
    vk_phys_dev_obj_t *pd = (vk_phys_dev_obj_t *)p;
    return pd ? pd->inst : NULL;
}

static inline vk_dev_obj_t *vk_queue_to_dev(VkQueue q) {
    vk_queue_obj_t *qo = (vk_queue_obj_t *)q;
    return qo ? qo->dev : NULL;
}

static void vk_store_ensure_free_chunks(vk_dev_obj_t *dev, uint32_t min_free);

/* ============================================================================
 * Authoritative Forge Layout & Memory-Property Queries (Store-Memoized)
 * ============================================================================ */
static int vk_mem_type_is_host_visible(vk_inst_obj_t *inst, uint32_t mem_type);
static void vk_query_host_mem_req(vk_dev_obj_t *dev, const vk_ask_mem_req_in_t *in, VkMemoryRequirements *out);
static void vk_query_host_subres_layout(vk_dev_obj_t *dev, const vk_ask_subres_layout_in_t *in, VkSubresourceLayout *out);

/* ============================================================================
 * Forge-Owned Sync, Staging & Readback Helpers
 * ============================================================================ */
static int vk_ask_host_sync(vk_inst_obj_t *inst, const vk_ask_pkt_t *req_tpl,
                            void *out_ans, uint32_t out_cap, uint32_t *out_len);

static inline void vk_note_forge_seq(vk_inst_obj_t *inst, uint64_t seq) {
    if (inst && inst->cli) bs_vk_client_note_forge_seq(inst->cli, seq);
}

static inline uint64_t vk_live_retire_epoch(vk_inst_obj_t *inst, uint64_t lead) {
    uint64_t base = (inst && inst->cli) ? bs_vk_client_done_frame(inst->cli) : 0ull;
    uint64_t seq  = (inst && inst->cli) ? bs_vk_client_last_forge_seq(inst->cli) : 0ull;
    if (seq > base) base = seq;
    return base + lead;
}

static int vk_inst_ask_query(vk_inst_obj_t *inst, uint32_t query_type, uint32_t arg0,
                             uint32_t arg1, uint64_t aux_u64, const bs_vk_bulk_ref_t *ref,
                             void *ans, uint32_t ans_size) {
    if (!inst || !inst->cli || !ans || ans_size == 0u) return 0;
    vk_ask_pkt_t req;
    bs_mem_zero(NULL, &req, sizeof(req));
    req.query_type = query_type;
    req.arg0       = arg0;
    req.arg1       = arg1;
    req.aux_u64    = aux_u64;
    if (ref) req.bulk_ref = *ref;
    uint32_t alen = 0u;
    bs_mem_zero(NULL, ans, ans_size);
    return (vk_ask_host_sync(inst, &req, ans, ans_size, &alen) == BS_VK_CLI_OK &&
            alen >= ans_size) ? 1 : 0;
}

static void vk_inst_sync_drain(vk_inst_obj_t *inst, uint32_t force_advance) {
    if (!inst || !inst->cli) return;
    vk_ans_sync_pkt_t ans;
    if (!vk_inst_ask_query(inst, VK_ASK_SYNC_COMMIT, 1u, force_advance, 0ull,
                           NULL, &ans, (uint32_t)sizeof(ans))) {
        return;
    }
    vk_note_forge_seq(inst, ans.committed_fn);
    if (ans.wait_fn > 0ull) {
        (void)bs_vk_client_wait_frame(inst->cli, ans.wait_fn, 30000u);
        bs_vk_client_retire_up_to(inst->cli, bs_vk_client_done_frame(inst->cli));
    }
}

static void *vk_inst_alloc_staging_sync(vk_inst_obj_t *inst, uint32_t bytes, uint32_t align,
                                        bs_vk_bulk_ref_t *out_ref, uint64_t *out_pin) {
    if (out_pin) *out_pin = 0ull;
    if (!inst || !inst->cli || bytes == 0u || !out_ref) return NULL;
    bs_mem_zero(NULL, out_ref, sizeof(*out_ref));
    void *p = bs_vk_client_alloc_staging_pinned(inst->cli, bytes, align, 0ull, out_ref, out_pin);
    if (!p) {
        vk_inst_sync_drain(inst, 1u);
        p = bs_vk_client_alloc_staging_pinned(inst->cli, bytes, align, 0ull, out_ref, out_pin);
    }
    return p;
}

static uint64_t vk_ask_sync_commit_ex(vk_dev_obj_t *dev, uint32_t mode, uint32_t arg1,
                                      uint64_t aux_u64, uint64_t *out_wait_fn, int *out_ok) {
    if (out_wait_fn) *out_wait_fn = 0ull;
    if (out_ok) *out_ok = 0;
    if (!dev || !dev->inst) return 0ull;
    vk_ans_sync_pkt_t ans;
    if (!vk_inst_ask_query(dev->inst, VK_ASK_SYNC_COMMIT, mode, arg1, aux_u64,
                           NULL, &ans, (uint32_t)sizeof(ans))) {
        return 0ull;
    }
    vk_note_forge_seq(dev->inst, ans.committed_fn);
    if (out_wait_fn) *out_wait_fn = ans.wait_fn;
    if (out_ok) *out_ok = 1;
    return ans.committed_fn;
}

static uint64_t vk_ask_sync_commit(vk_dev_obj_t *dev, uint32_t mode, uint32_t arg1, uint64_t *out_wait_fn) {
    return vk_ask_sync_commit_ex(dev, mode, arg1, 0ull, out_wait_fn, NULL);
}

static void vk_sync_drain_ex(vk_dev_obj_t *dev, uint32_t force_advance) {
    if (!dev || !dev->inst) return;
    bs_vk_mutex_lock(&dev->drain_lock);
    uint64_t t0_ns = bs_vk_fe_dev_prof_begin((VkDevice)dev);
    uint64_t dw0 = bs_vk_client_done_frame(dev->inst->cli);
    uint64_t wait_fn = 0ull;
    uint64_t fn = vk_ask_sync_commit(dev, 1u, force_advance, &wait_fn);
    VK_TRACE("vk_sync_drain fn=%llu wait=%llu tid=%llu dw0=%llu",
             (unsigned long long)fn, (unsigned long long)wait_fn,
             (unsigned long long)bs_vk_os_tid(), (unsigned long long)dw0);
    if (wait_fn > 0ull) {
        int rc = bs_vk_client_wait_frame(dev->inst->cli, wait_fn, 30000u);
        uint64_t dw1 = bs_vk_client_done_frame(dev->inst->cli);
        VK_TRACE("vk_sync_drain WAIT_RET fn=%llu rc=%d dw1=%llu", (unsigned long long)fn, rc, (unsigned long long)dw1);
        bs_vk_client_retire_up_to(dev->inst->cli, dw1);
    }
    VK_TRACE("vk_sync_drain DONE fn=%llu", (unsigned long long)fn);
    bs_vk_fe_dev_prof_end((VkDevice)dev, BS_VK_FE_PROF_DRAIN, t0_ns);
    bs_vk_mutex_unlock(&dev->drain_lock);
}

static void vk_sync_drain(vk_dev_obj_t *dev) {
    vk_sync_drain_ex(dev, 0u);
}

static void *vk_alloc_staging_pinned_retry(vk_dev_obj_t *dev, uint32_t bytes, uint32_t align,
                                           uint64_t lead, bs_vk_bulk_ref_t *ref, uint64_t *out_pin) {
    if (!dev || !dev->inst || !dev->inst->cli) return NULL;
    uint64_t rframe = (lead == 0ull) ? 0ull : vk_live_retire_epoch(dev->inst, lead);
    void *p = bs_vk_client_alloc_staging_pinned(dev->inst->cli, bytes, align, rframe, ref, out_pin);
    if (!p) {
        vk_sync_drain_ex(dev, 1u);
        rframe = (lead == 0ull) ? 0ull : vk_live_retire_epoch(dev->inst, lead);
        p = bs_vk_client_alloc_staging_pinned(dev->inst->cli, bytes, align, rframe, ref, out_pin);
    }
    return p;
}

static void *vk_alloc_staging_retry(vk_dev_obj_t *dev, uint32_t bytes, uint32_t align,
                                    uint64_t lead, bs_vk_bulk_ref_t *ref) {
    if (!dev || !dev->inst || !dev->inst->cli) return NULL;
    void *p = bs_vk_client_alloc_staging(dev->inst->cli,
                                       bytes, align, vk_live_retire_epoch(dev->inst, lead), ref);
    if (!p) {
        vk_sync_drain_ex(dev, 1u);
        p = bs_vk_client_alloc_staging(dev->inst->cli,
                                     bytes, align, vk_live_retire_epoch(dev->inst, lead), ref);
    }
    return p;
}

static void vk_store_ensure_free_chunks(vk_dev_obj_t *dev, uint32_t min_free) {
    if (!dev || !dev->inst || !dev->inst->cli) return;
    bs_vk_uma_stats_t st;
    bs_vk_client_get_uma_stats(dev->inst->cli, &st);
    if (st.free_chunks > min_free) return;
    for (int tries = 0; tries < 8; tries++) {
        uint64_t dw = bs_vk_client_done_frame(dev->inst->cli);
        bs_vk_client_retire_up_to(dev->inst->cli, dw);
        bs_vk_client_get_uma_stats(dev->inst->cli, &st);
        if (st.free_chunks > min_free || st.retired_chunks_pending == 0u) break;
        vk_sync_drain_ex(dev, 1u);
    }
}

/* ============================================================================
 * Instance & Physical Device
 * ============================================================================ */
static int vk_query_host_caps(vk_inst_obj_t *inst, vk_ans_props_pkt_t *out);
static const vk_wire_caps_blob_t *vk_get_caps_blob(vk_inst_obj_t *inst);

static int vk_ext_buf_has(const char *buf, const char *want) {
    if (!buf || !want) return 0;
    for (const char *p = buf; *p != '\0'; p += strlen(p) + 1u) {
        if (strcmp(p, want) == 0) return 1;
    }
    return 0;
}

static char *vk_ext_buf_merge(const char *old_buf, uint32_t count, const char *const *names) {
    if (count == 0u || !names) return NULL;
    size_t old_len = 0u;
    if (old_buf) for (const char *p = old_buf; *p; p += strlen(p) + 1u) old_len += strlen(p) + 1u;
    size_t tot = old_len + 1u;
    for (uint32_t i = 0u; i < count; i++) {
        if (names[i] && names[i][0] && !vk_ext_buf_has(old_buf, names[i])) tot += strlen(names[i]) + 1u;
    }
    char *buf = (char *)bs_mem_host_alloc(NULL, (uint64_t)tot, 16u);
    if (!buf) return NULL;
    size_t pos = 0u;
    if (old_len > 0u) { bs_mem_copy(NULL, buf, tot, old_buf, old_len); pos = old_len; }
    for (uint32_t i = 0u; i < count; i++) {
        if (!names[i] || !names[i][0] || vk_ext_buf_has(old_buf, names[i])) continue;
        size_t n = strlen(names[i]);
        bs_mem_copy(NULL, buf + pos, tot - pos, names[i], n);
        buf[pos + n] = '\0'; pos += n + 1u;
    }
    buf[pos] = '\0';
    return buf;
}

int bs_vk_fe_inst_has_ext(VkInstance inst, const char *ext_name) {
    vk_inst_obj_t *io = (vk_inst_obj_t *)inst;
    if (!io || !ext_name) return 0;
    bs_vk_mutex_lock(&io->substate_lock);
    int has = vk_ext_buf_has(io->ext_buf, ext_name);
    bs_vk_mutex_unlock(&io->substate_lock);
    return has;
}

int bs_vk_fe_dev_has_ext(VkDevice dev, const char *ext_name) {
    const vk_dev_obj_t *d = (const vk_dev_obj_t *)dev;
    if (!d || !ext_name) return 0;
    return (vk_ext_buf_has(d->ext_buf, ext_name) || bs_vk_fe_inst_has_ext((VkInstance)d->inst, ext_name)) ? 1 : 0;
}

void bs_vk_fe_inst_attach_native_window(VkInstance vk_instance, void *native_handle) {
    vk_inst_obj_t *inst = (vk_inst_obj_t *)vk_instance;
    if (!inst) return;
    if (native_handle) inst->force_headless = 0;
    else if (bs_vk_wsi_default_headless()) inst->force_headless = 1;
    if (inst->wsi) bs_vk_wsi_attach_native_window(inst->wsi, native_handle);
}

static void vk_destroy_inst_raw(void *p_inst) {
    vk_inst_obj_t *inst = (vk_inst_obj_t *)p_inst;
    if (!inst) return;
    bs_vk_wsi_destroy(inst->wsi);
    inst->wsi = NULL;
    bs_mem_host_free(NULL, inst->cached_caps_blob);
    inst->cached_caps_blob = NULL;
    bs_mem_host_free(NULL, inst->ext_buf);
    inst->ext_buf = NULL;
    for (uint32_t i = 0u; i < BS_VK_FE_INST_SUB_MAX; i++) {
        if (inst->substates[i] && inst->substate_dtors[i]) {
            inst->substate_dtors[i](inst->substates[i]);
            inst->substates[i] = NULL;
        }
    }
    bs_vk_mutex_destroy(&inst->substate_lock);
    if (inst->cli) {
        bs_vk_client_destroy(inst->cli);
        inst->cli = NULL;
    }
    bs_mem_host_free(NULL, inst);
}

static int vk_detach_inst_cb(void *p_inst, int process_exit) {
    vk_inst_obj_t *inst = (vk_inst_obj_t *)p_inst;
    if (!inst) return 0;
    if (!process_exit && inst->keep_host) return 1;
    if (process_exit) {
        bs_vk_wsi_mark_stopped(inst->wsi);
        if (inst->cli) {
            bs_vk_client_shutdown_for_exit(inst->cli);
            inst->cli = NULL;
        }
        return 0;
    }
    if (inst->wsi) {
        bs_vk_wsi_destroy(inst->wsi);
        inst->wsi = NULL;
    }
    if (inst->cli) {
        bs_vk_client_destroy(inst->cli);
        inst->cli = NULL;
    }
    return 0;
}

static void vk_inst_apply_env_flags(vk_inst_obj_t *inst, uint32_t iw, uint32_t ih, int has_force_ext) {
    char env_tmp[64] = {0};
    if (bs_vk_os_getenv("MTLF_VK_IN_FLIGHT", env_tmp, sizeof(env_tmp))) {
        inst->in_flight = (uint32_t)strtoul(env_tmp, NULL, 10);
        if (inst->in_flight < 1u) inst->in_flight = 1u;
    }
    if (bs_vk_os_getenv("MTLF_VK_READBACK", env_tmp, sizeof(env_tmp))) inst->force_readback = atoi(env_tmp);
    if (bs_vk_os_getenv("MTLF_KEEP_HOST",   env_tmp, sizeof(env_tmp))) inst->keep_host      = atoi(env_tmp);
    if (inst->keep_host) bs_vk_wsi_pin_module((const void *)&vkCreateInstance);
    if (bs_vk_os_getenv("MTLF_VK_STATS",    env_tmp, sizeof(env_tmp))) inst->stats_enable   = atoi(env_tmp);
    if (iw > 0u && ih > 0u && has_force_ext) {
        inst->force_w = iw;
        inst->force_h = ih;
    }
}

static vk_inst_obj_t *vk_init_inst_from_client(bs_vk_client_t *cli, int force_headless,
                                               uint32_t iw, uint32_t ih, int has_force_ext) {
    if (!cli) return NULL;
    vk_inst_obj_t *inst = (vk_inst_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(vk_inst_obj_t));
    if (!inst) { bs_vk_client_destroy(cli); return NULL; }
    set_loader_magic_value(inst); set_loader_magic_value(&inst->phys_dev);
    inst->phys_dev.inst = inst; inst->cli = cli; inst->force_headless = force_headless;
    bs_vk_mutex_init(&inst->substate_lock);
    vk_inst_apply_env_flags(inst, iw, ih, has_force_ext);
    inst->wsi = bs_vk_wsi_create(cli, force_headless);
    return inst;
}

static void *vk_create_inst_raw(void) {
    char uma_env[32] = {0}, ext_env[32] = {0}, w_env[32] = {0}, h_env[32] = {0}, env_tmp[64] = {0};
    char pso_env[512], reg_env[240] = {0}, disp_path[256] = {0};
    pso_env[0] = '\0';
    uint32_t uma_mb = (bs_vk_os_getenv("MTLF_INPROC_UMA_MB", uma_env, sizeof(uma_env)) && atoi(uma_env) > 0)
        ? (uint32_t)atoi(uma_env) : 0u;
    unsigned iw = 0u, ih = 0u;
    if (bs_vk_os_getenv("MTLF_VK_FORCE_EXTENT", ext_env, sizeof(ext_env))) {
        sscanf(ext_env, "%ux%u", &iw, &ih);
    } else if (bs_vk_os_getenv("MTLF_INPROC_WIDTH", w_env, sizeof(w_env)) &&
               bs_vk_os_getenv("MTLF_INPROC_HEIGHT", h_env, sizeof(h_env))) {
        iw = (unsigned)atoi(w_env);
        ih = (unsigned)atoi(h_env);
    }

    int force_headless = bs_vk_wsi_default_headless();
    if (bs_vk_os_getenv("MTLF_VK_HEADLESS", env_tmp, sizeof(env_tmp))) force_headless = atoi(env_tmp);
    int disable_vsync = 1;
    if (bs_vk_os_getenv("MTLF_DISABLE_VSYNC", env_tmp, sizeof(env_tmp))) {
        disable_vsync = atoi(env_tmp);
    } else if (bs_vk_os_getenv("MTLF_INPROC_VSYNC", env_tmp, sizeof(env_tmp))) {
        disable_vsync = (atoi(env_tmp) == 0) ? 1 : 0;
    }

    bs_vk_client_cfg_t ccfg;
    bs_mem_zero(NULL, &ccfg, sizeof(ccfg));
    ccfg.uma_mb        = uma_mb;
    ccfg.width         = iw;
    ccfg.height        = ih;
    ccfg.windowed      = force_headless ? 0u : 1u;
    ccfg.disable_vsync = disable_vsync ? 1u : 0u;
    ccfg.async_workers = 2u;
    ccfg.window_title  = NULL;
    if (bs_vk_os_getenv("MTLF_REGION", reg_env, sizeof(reg_env))) {
        snprintf(disp_path, sizeof(disp_path), "%s.display", reg_env);
        ccfg.display_state_path = disp_path;
    }
    if (bs_vk_os_getenv("BS_CORE_PSO_CACHE_PATH", pso_env, sizeof(pso_env)) ||
        bs_vk_os_getenv("MTLF_CORE_PSO_CACHE_PATH", pso_env, sizeof(pso_env))) {
        ccfg.pso_cache_path = pso_env;
    }

    return vk_init_inst_from_client(bs_vk_client_create(&ccfg), force_headless, iw, ih, ext_env[0] != '\0');
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceVersion(uint32_t *pApiVersion) {
    bs_vk_wsi_trace_init_once();
    VK_TRACE("vkEnumerateInstanceVersion");
    if (pApiVersion) {
        vk_inst_obj_t *inst = (vk_inst_obj_t *)bs_vk_wsi_ensure_probe_inst(
            vk_create_inst_raw, vk_destroy_inst_raw, vk_detach_inst_cb);
        vk_ans_props_pkt_t caps;
        int ok = inst ? vk_query_host_caps(inst, &caps) : 0;
        *pApiVersion = (ok && caps.api_version) ? caps.api_version : VK_MAKE_API_VERSION(0u, 1u, 4u, 0u);
    }
    return VK_SUCCESS;
}

static int vk_has_platform_inst_ext(const char *want) {
    const char *names[8];
    uint32_t vers[8];
    uint32_t n = bs_vk_wsi_platform_inst_exts(names, vers, 8u);
    for (uint32_t i = 0u; i < n; i++) {
        if (names[i] && strcmp(want, names[i]) == 0) return 1;
    }
    return 0;
}

static void vk_append_platform_inst_exts(VkExtensionProperties *dst, uint32_t *total, uint32_t cap) {
    const char *names[8];
    uint32_t vers[8];
    uint32_t n = bs_vk_wsi_platform_inst_exts(names, vers, 8u);
    for (uint32_t i = 0u; i < n && *total < cap; i++) {
        if (!names[i] || !bs_vk_wsi_allow_inst_ext(names[i])) continue;
        int dup = 0;
        for (uint32_t j = 0u; j < *total; j++) {
            if (strcmp(dst[j].extensionName, names[i]) == 0) { dup = 1; break; }
        }
        if (dup) continue;
        bs_mem_zero(NULL, &dst[*total], sizeof(dst[*total]));
        strncpy(dst[*total].extensionName, names[i], VK_MAX_EXTENSION_NAME_SIZE - 1u);
        dst[*total].specVersion = vers[i];
        (*total)++;
    }
}

static VkResult vk_validate_inst_create(vk_inst_obj_t *inst, const VkInstanceCreateInfo *ci) {
    if (!ci) return VK_SUCCESS;
    if (ci->enabledLayerCount > 0u) {
        bs_vk_fe_nibbler_emit_inst((VkInstance)inst, VK_FE_NIB_VK_ERROR, VK_FE_OP_CREATE_INSTANCE,
                                   ci->enabledLayerCount, 0u, (uint32_t)VK_ERROR_LAYER_NOT_PRESENT);
        return VK_ERROR_LAYER_NOT_PRESENT;
    }
    if (ci->enabledExtensionCount == 0u) return VK_SUCCESS;
    if (!ci->ppEnabledExtensionNames) {
        bs_vk_fe_nibbler_emit_inst((VkInstance)inst, VK_FE_NIB_VK_ERROR, VK_FE_OP_CREATE_INSTANCE,
                                   ci->enabledExtensionCount, 0u, (uint32_t)VK_ERROR_EXTENSION_NOT_PRESENT);
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    }
    const vk_wire_caps_blob_t *blob = vk_get_caps_blob(inst);
    uint32_t avail_n = (blob && blob->inst_ext_count <= VK_WIRE_MAX_INST_EXTS) ? blob->inst_ext_count : 0u;
    VkResult vr = VK_SUCCESS;
    for (uint32_t i = 0u; i < ci->enabledExtensionCount; i++) {
        const char *want = ci->ppEnabledExtensionNames[i];
        int found = 0;
        if (want && bs_vk_wsi_allow_inst_ext(want)) {
            for (uint32_t j = 0u; j < avail_n; j++) {
                if (strcmp(want, blob->inst_exts[j].name) == 0) { found = 1; break; }
            }
            if (!found && vk_has_platform_inst_ext(want)) found = 1;
        }
        if (!found) {
            bs_vk_fe_nibbler_emit_inst((VkInstance)inst, VK_FE_NIB_VK_ERROR, VK_FE_OP_CREATE_INSTANCE,
                                       i, avail_n, (uint32_t)VK_ERROR_EXTENSION_NOT_PRESENT);
            vr = VK_ERROR_EXTENSION_NOT_PRESENT;
            break;
        }
    }
    return vr;
}

static VkResult vk_finalize_inst_create(vk_inst_obj_t *inst, const VkInstanceCreateInfo *pCreateInfo,
                                        int use_wsi_destroy, VkInstance *pInstance) {
    VkResult vrc = vk_validate_inst_create(inst, pCreateInfo);
    if (vrc != VK_SUCCESS) {
        if (use_wsi_destroy) vkDestroyInstance((VkInstance)inst, NULL);
        else vk_destroy_inst_raw(inst);
        *pInstance = VK_NULL_HANDLE;
        return vrc;
    }
    if (pCreateInfo && pCreateInfo->enabledExtensionCount > 0u) {
        bs_vk_mutex_lock(&inst->substate_lock);
        char *merged = vk_ext_buf_merge(inst->ext_buf, pCreateInfo->enabledExtensionCount, pCreateInfo->ppEnabledExtensionNames);
        if (merged) { bs_mem_host_free(NULL, inst->ext_buf); inst->ext_buf = merged; }
        bs_vk_mutex_unlock(&inst->substate_lock);
        if (!merged) {
            if (use_wsi_destroy) vkDestroyInstance((VkInstance)inst, NULL);
            else vk_destroy_inst_raw(inst);
            *pInstance = VK_NULL_HANDLE;
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
    }
    *pInstance = (VkInstance)inst;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateInstance(const VkInstanceCreateInfo *pCreateInfo,
                                                const VkAllocationCallbacks *pAllocator,
                                                VkInstance *pInstance) {
    (void)pAllocator;
    bs_vk_wsi_trace_init_once();
    VK_TRACE("vkCreateInstance exts=%u", pCreateInfo ? pCreateInfo->enabledExtensionCount : 0u);
    if (!pInstance) return VK_ERROR_INITIALIZATION_FAILED;
    vk_inst_obj_t *inst = (vk_inst_obj_t *)bs_vk_wsi_acquire_inst(
        vk_create_inst_raw, vk_destroy_inst_raw, vk_detach_inst_cb);
    return inst ? vk_finalize_inst_create(inst, pCreateInfo, 1, pInstance) : VK_ERROR_INITIALIZATION_FAILED;
}

VkResult bs_vk_fe_create_instance_with_client(const VkInstanceCreateInfo *pCreateInfo,
                                              bs_vk_client_t *cli,
                                              int force_headless, VkInstance *pInstance) {
    if (!pInstance || !cli) {
        if (cli) bs_vk_client_destroy(cli);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    *pInstance = VK_NULL_HANDLE;
    bs_vk_wsi_trace_init_once();
    vk_inst_obj_t *inst = vk_init_inst_from_client(cli, force_headless, 0u, 0u, 0);
    return inst ? vk_finalize_inst_create(inst, pCreateInfo, 0, pInstance) : VK_ERROR_OUT_OF_HOST_MEMORY;
}

VkResult bs_vk_fe_create_host_surface(VkInstance instance, VkSurfaceKHR *pSurface) {
    if (!instance || !pSurface) return VK_ERROR_INITIALIZATION_FAILED;
    *pSurface = (VkSurfaceKHR)(uintptr_t)instance;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceLayerProperties(uint32_t *pPropertyCount,
                                                                  VkLayerProperties *pProperties) {
    (void)pProperties;
    if (!pPropertyCount) return VK_ERROR_INITIALIZATION_FAILED;
    *pPropertyCount = 0u;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceExtensionProperties(const char *pLayerName,
                                                                      uint32_t *pPropertyCount,
                                                                      VkExtensionProperties *pProperties) {
    (void)pLayerName;
    if (!pPropertyCount) return VK_ERROR_INITIALIZATION_FAILED;
    static const struct { const char *name; uint32_t ver; } kFallbackExts[] = {
        { "VK_KHR_surface",                         25u },
        { "VK_KHR_get_physical_device_properties2",  2u },
        { "VK_KHR_device_group_creation",            1u },
        { "VK_KHR_get_surface_capabilities2",        1u },
        { "VK_EXT_swapchain_colorspace",             4u },
        { "VK_EXT_debug_utils",                      2u },
        { "VK_EXT_debug_report",                    10u },
    };
    vk_inst_obj_t *inst = (vk_inst_obj_t *)bs_vk_wsi_ensure_probe_inst(
        vk_create_inst_raw, vk_destroy_inst_raw, vk_detach_inst_cb);
    const vk_wire_caps_blob_t *blob = inst ? vk_get_caps_blob(inst) : NULL;
    VkExtensionProperties filtered[VK_WIRE_MAX_INST_EXTS];
    uint32_t total = 0u;
    if (blob && blob->inst_ext_count <= VK_WIRE_MAX_INST_EXTS) {
        for (uint32_t i = 0u; i < blob->inst_ext_count; i++) {
            if (!bs_vk_wsi_allow_inst_ext(blob->inst_exts[i].name)) continue;
            bs_mem_zero(NULL, &filtered[total], sizeof(filtered[total]));
            strncpy(filtered[total].extensionName, blob->inst_exts[i].name, VK_MAX_EXTENSION_NAME_SIZE - 1u);
            filtered[total].specVersion = blob->inst_exts[i].spec_version;
            total++;
        }
    } else {
        uint32_t fn = (uint32_t)(sizeof(kFallbackExts) / sizeof(kFallbackExts[0]));
        for (uint32_t i = 0u; i < fn; i++) {
            if (!bs_vk_wsi_allow_inst_ext(kFallbackExts[i].name)) continue;
            bs_mem_zero(NULL, &filtered[total], sizeof(filtered[total]));
            strncpy(filtered[total].extensionName, kFallbackExts[i].name, VK_MAX_EXTENSION_NAME_SIZE - 1u);
            filtered[total].specVersion = kFallbackExts[i].ver;
            total++;
        }
    }
    vk_append_platform_inst_exts(filtered, &total, VK_WIRE_MAX_INST_EXTS);
    uint32_t n = 0u;
    VkResult vr = bs_vk_fe_enum_prepare(pPropertyCount, pProperties, total, &n);
    if (n > 0u && pProperties) {
        (void)bs_mem_copy(NULL, pProperties, (uint64_t)n * sizeof(pProperties[0]),
                          filtered, (uint64_t)n * sizeof(filtered[0]));
    }
    return vr;
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceExtensionProperties(VkPhysicalDevice physicalDevice,
                                                                    const char *pLayerName,
                                                                    uint32_t *pPropertyCount,
                                                                    VkExtensionProperties *pProperties) {
    (void)pLayerName;
    if (!pPropertyCount) return VK_ERROR_INITIALIZATION_FAILED;
    vk_inst_obj_t *inst = physicalDevice ? vk_phys_to_inst(physicalDevice) : (vk_inst_obj_t *)bs_vk_wsi_get_shared_inst();
    const vk_wire_caps_blob_t *blob = vk_get_caps_blob(inst);
    uint32_t raw_n = (blob && blob->dev_ext_count <= VK_WIRE_MAX_DEV_EXTS) ? blob->dev_ext_count : 0u;
    uint32_t total = 0u, idx[VK_WIRE_MAX_DEV_EXTS];
    for (uint32_t i = 0u; i < raw_n; i++) {
        if (bs_vk_wsi_allow_dev_ext(blob->dev_exts[i].name)) idx[total++] = i;
    }
    uint32_t n = 0u;
    VkResult vr = bs_vk_fe_enum_prepare(pPropertyCount, pProperties, total, &n);
    for (uint32_t i = 0u; i < n; i++) {
        bs_mem_zero(NULL, &pProperties[i], sizeof(pProperties[i]));
        strncpy(pProperties[i].extensionName, blob->dev_exts[idx[i]].name, VK_MAX_EXTENSION_NAME_SIZE - 1u);
        pProperties[i].specVersion = blob->dev_exts[idx[i]].spec_version;
    }
    return vr;
}

/* Direct synchronous in-process ASK via ingress transport */
static int vk_ask_host_sync(vk_inst_obj_t *inst, const vk_ask_pkt_t *req_tpl,
                            void *out_ans, uint32_t out_cap, uint32_t *out_len) {
    if (!inst || !inst->cli || !req_tpl) return BS_VK_CLI_ERR_INVALID;
    int prof = __builtin_expect(__atomic_load_n(&inst->stats_active, __ATOMIC_RELAXED) != 0u, 0);
    uint64_t t0 = prof ? bs_vk_os_time_ns() : 0ull;
    vk_ask_pkt_t req = *req_tpl;
    req.qid = 1u;
    int rc = bs_vk_client_exec(inst->cli, VK_KIND_ASK, &req, (uint32_t)sizeof(req),
                               out_ans, out_cap, out_len);
    if (prof) {
        uint64_t t1 = bs_vk_os_time_ns();
        uint32_t qt = (req.query_type < BS_VK_FE_ASK_HIST_CAP) ? req.query_type : 0u;
        __atomic_fetch_add(&inst->prof_ask_ns[qt], (t1 >= t0) ? (t1 - t0) : 0ull, __ATOMIC_RELAXED);
        __atomic_fetch_add(&inst->prof_ask_calls[qt], 1ull, __ATOMIC_RELAXED);
    }
    return rc;
}

static int vk_query_host_caps(vk_inst_obj_t *inst, vk_ans_props_pkt_t *out) {
    if (!inst || !inst->cli || !out) return 0;
    vk_ask_pkt_t req;
    bs_mem_zero(NULL, &req, sizeof(req));
    req.query_type = VK_ASK_PROPS;
    bs_vk_os_prog_name(req.proc_name, sizeof(req.proc_name));
    uint32_t alen = 0u;
    bs_mem_zero(NULL, out, sizeof(*out));
    if (vk_ask_host_sync(inst, &req, out, (uint32_t)sizeof(*out), &alen) == BS_VK_CLI_OK &&
        alen >= sizeof(*out)) {
        __atomic_store_n(&inst->feat_v14, out->feat_v14, __ATOMIC_RELEASE);
        return 1;
    }
    return 0;
}

static int vk_query_host_surface_caps(vk_inst_obj_t *inst, vk_ans_surface_caps_pkt_t *out) {
    if (!inst || !inst->cli || !out) return 0;
    bs_mem_zero(NULL, out, sizeof(*out));
    vk_ask_pkt_t req;
    bs_mem_zero(NULL, &req, sizeof(req));
    req.query_type = VK_ASK_SURFACE_CAPS;
    uint32_t alen = 0u;
    if (vk_ask_host_sync(inst, &req, out, (uint32_t)sizeof(*out), &alen) == BS_VK_CLI_OK &&
        alen >= 32u) {
        return 1;
    }
    return 0;
}

static const vk_wire_caps_blob_t *vk_get_caps_blob(vk_inst_obj_t *inst) {
    if (!inst || !inst->cli) return NULL;
    const vk_wire_caps_blob_t *cached = __atomic_load_n(&inst->cached_caps_blob, __ATOMIC_ACQUIRE);
    if (cached) return cached;
    bs_vk_mutex_lock(&inst->substate_lock);
    cached = inst->cached_caps_blob;
    if (!cached) {
        uint32_t bsz = (uint32_t)((sizeof(vk_wire_caps_blob_t) + 15u) & ~15u);
        bs_vk_bulk_ref_t ref;
        uint64_t pin = 0ull;
        void *stg = vk_inst_alloc_staging_sync(inst, bsz, 16u, &ref, &pin);
        if (stg) {
            bs_mem_zero(NULL, stg, bsz);
            vk_ans_cache_pkt_t ans;
            if (vk_inst_ask_query(inst, VK_ASK_CAPS_BLOB, (uint32_t)sizeof(vk_wire_caps_blob_t),
                                  0u, 0ull, &ref, &ans, (uint32_t)sizeof(ans)) && ans.status == 0u) {
                vk_wire_caps_blob_t *out = (vk_wire_caps_blob_t *)bs_mem_host_alloc(NULL, sizeof(vk_wire_caps_blob_t), 16u);
                if (out) {
                    bs_mem_copy(NULL, out, sizeof(vk_wire_caps_blob_t), stg, sizeof(vk_wire_caps_blob_t));
                    __atomic_store_n(&inst->cached_caps_blob, out, __ATOMIC_RELEASE);
                    cached = out;
                }
            }
            bs_vk_client_unpin_staging(inst->cli, pin);
        }
    }
    bs_vk_mutex_unlock(&inst->substate_lock);
    return cached;
}

static void vk_query_host_fmt_feats(vk_inst_obj_t *inst, VkFormat format,
                                    uint64_t *out_lin, uint64_t *out_opt, uint64_t *out_buf) {
    if (out_lin) *out_lin = 0ull;
    if (out_opt) *out_opt = 0ull;
    if (out_buf) *out_buf = 0ull;
    vk_ans_fmt_props_pkt_t ans;
    if (vk_inst_ask_query(inst, VK_ASK_FMT_PROPS, (uint32_t)format, 0u, 0ull,
                          NULL, &ans, (uint32_t)sizeof(ans))) {
        if (out_lin) *out_lin = ans.linear;
        if (out_opt) *out_opt = ans.optimal;
        if (out_buf) *out_buf = ans.buffer;
    }
}

static int vk_mem_type_is_host_visible(vk_inst_obj_t *inst, uint32_t mem_type) {
    vk_ans_props_pkt_t caps;
    if (!vk_query_host_caps(inst, &caps) || mem_type >= caps.mem_type_count || mem_type >= 4u) return 0;
    return (caps.mem_type_flags[mem_type] & (uint32_t)VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0u ? 1 : 0;
}

static void vk_query_host_mem_req(vk_dev_obj_t *dev, const vk_ask_mem_req_in_t *in, VkMemoryRequirements *out) {
    if (!out || !in) return;
    bs_mem_zero(NULL, out, sizeof(*out));
    vk_inst_obj_t *inst = dev ? dev->inst : (vk_inst_obj_t *)bs_vk_wsi_get_shared_inst();
    if (!inst || !inst->cli) return;

    uint32_t psz = (uint32_t)((sizeof(*in) + 15u) & ~15u);
    bs_vk_bulk_ref_t ref;
    uint64_t pin = 0ull;
    vk_ask_mem_req_in_t *pl = (vk_ask_mem_req_in_t *)vk_inst_alloc_staging_sync(inst, psz, 16u, &ref, &pin);
    if (!pl) return;
    *pl = *in;
    vk_ans_mem_req_pkt_t ans;
    if (vk_inst_ask_query(inst, in->kind ? VK_ASK_IMG_MEM_REQ : VK_ASK_BUF_MEM_REQ,
                          0u, 0u, 0ull, &ref, &ans, (uint32_t)sizeof(ans))) {
        out->size           = ans.size;
        out->alignment      = ans.alignment;
        out->memoryTypeBits = ans.memory_type_bits;
    }
    bs_vk_client_unpin_staging(inst->cli, pin);
}

static void vk_query_host_img_mem_req(vk_dev_obj_t *dev, uint32_t img_id,
                                      uint32_t plane_aspect, VkMemoryRequirements *out) {
    if (!out) return;
    bs_mem_zero(NULL, out, sizeof(*out));
    vk_inst_obj_t *inst = dev ? dev->inst : (vk_inst_obj_t *)bs_vk_wsi_get_shared_inst();
    vk_ans_mem_req_pkt_t ans;
    if (vk_inst_ask_query(inst, VK_ASK_IMG_MEM_REQ, img_id, plane_aspect, 0ull,
                          NULL, &ans, (uint32_t)sizeof(ans))) {
        out->size           = ans.size;
        out->alignment      = ans.alignment;
        out->memoryTypeBits = ans.memory_type_bits;
    }
}

static void vk_query_host_subres_layout_id(vk_dev_obj_t *dev, uint32_t img_id,
                                           const vk_ask_subres_layout_in_t *in, VkSubresourceLayout *out) {
    if (!out || !in) return;
    bs_mem_zero(NULL, out, sizeof(*out));
    vk_inst_obj_t *inst = dev ? dev->inst : (vk_inst_obj_t *)bs_vk_wsi_get_shared_inst();
    if (!inst || !inst->cli) return;

    uint32_t psz = (uint32_t)((sizeof(*in) + 15u) & ~15u);
    bs_vk_bulk_ref_t ref;
    uint64_t pin = 0ull;
    vk_ask_subres_layout_in_t *pl = (vk_ask_subres_layout_in_t *)vk_inst_alloc_staging_sync(inst, psz, 16u, &ref, &pin);
    if (!pl) return;
    *pl = *in;
    vk_ans_subres_layout_pkt_t ans;
    if (vk_inst_ask_query(inst, VK_ASK_IMG_SUBRES_LAYOUT, img_id, 0u, 0ull,
                          &ref, &ans, (uint32_t)sizeof(ans))) {
        out->offset     = ans.offset;
        out->size       = ans.size;
        out->rowPitch   = ans.row_pitch;
        out->arrayPitch = ans.array_pitch;
        out->depthPitch = ans.depth_pitch;
    }
    bs_vk_client_unpin_staging(inst->cli, pin);
}

static void vk_query_host_subres_layout(vk_dev_obj_t *dev, const vk_ask_subres_layout_in_t *in, VkSubresourceLayout *out) {
    vk_query_host_subres_layout_id(dev, 0u, in, out);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice physicalDevice,
                                                               VkFormat format,
                                                               VkFormatProperties *pFormatProperties) {
    if (!pFormatProperties) return;
    bs_mem_zero(NULL, pFormatProperties, sizeof(*pFormatProperties));
    uint64_t lin = 0ull, opt = 0ull, buf = 0ull;
    vk_query_host_fmt_feats(vk_phys_to_inst(physicalDevice), format, &lin, &opt, &buf);
    pFormatProperties->linearTilingFeatures  = (VkFormatFeatureFlags)lin;
    pFormatProperties->optimalTilingFeatures = (VkFormatFeatureFlags)opt;
    pFormatProperties->bufferFeatures        = (VkFormatFeatureFlags)buf;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyInstance(VkInstance instance, const VkAllocationCallbacks *pAllocator) {
    (void)pAllocator;
    vk_inst_obj_t *inst = (vk_inst_obj_t *)instance;
    if (!inst) return;
    int rel = bs_vk_wsi_release_inst(inst, inst->keep_host);
    if (rel == BS_VK_WSI_RELEASE_IDLE) {
        bs_vk_wsi_stop_input(inst->wsi);
        return;
    }
    if (rel != BS_VK_WSI_RELEASE_DESTROY) return;
    vk_destroy_inst_raw(inst);
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumeratePhysicalDevices(VkInstance instance, uint32_t *pCount,
                                                          VkPhysicalDevice *pPhysicalDevices) {
    VK_TRACE("vkEnumeratePhysicalDevices pDevs=%p", (void *)pPhysicalDevices);
    vk_inst_obj_t *inst = (vk_inst_obj_t *)instance;
    if (!pCount || !inst) return VK_ERROR_INITIALIZATION_FAILED;
    uint32_t n = 0u;
    VkResult vr = bs_vk_fe_enum_prepare(pCount, pPhysicalDevices, 1u, &n);
    if (n > 0u) pPhysicalDevices[0] = (VkPhysicalDevice)&inst->phys_dev;
    return vr;
}

static void fill_limits_resources_and_stages(VkPhysicalDeviceLimits *dst, const vk_ans_props_pkt_t *ans,
                                             const vk_wire_limits_t *lm) {
    uint32_t dim2d  = ans->max_image_dim_2d;
    uint32_t cwg    = ans->max_compute_wg_invocations;

    dst->maxImageDimension1D              = dim2d;
    dst->maxImageDimension2D              = dim2d;
    dst->maxImageDimension3D              = ans->max_image_dim_3d;
    dst->maxImageDimensionCube            = dim2d;
    dst->maxImageArrayLayers              = ans->max_array_layers;
    dst->maxTexelBufferElements           = lm->max_texel_buffer_elements;
    dst->maxUniformBufferRange            = ans->max_uniform_buf_range;
    dst->maxStorageBufferRange            = ans->max_storage_buf_range;
    dst->maxPushConstantsSize             = ans->max_push_constants;
    dst->maxMemoryAllocationCount         = ans->max_memory_allocations;
    dst->maxSamplerAllocationCount        = ans->max_sampler_allocations;
    dst->maxBoundDescriptorSets           = ans->max_bound_desc_sets;
    dst->maxPerStageDescriptorSamplers         = lm->max_per_stage_samplers;
    dst->maxPerStageDescriptorUniformBuffers   = lm->max_per_stage_ubos;
    dst->maxPerStageDescriptorStorageBuffers   = lm->max_per_stage_ssbos;
    dst->maxPerStageDescriptorSampledImages    = lm->max_per_stage_sampled_imgs;
    dst->maxPerStageDescriptorStorageImages    = lm->max_per_stage_storage_imgs;
    dst->maxPerStageDescriptorInputAttachments = lm->max_per_stage_input_atts;
    dst->maxPerStageResources                  = lm->max_per_stage_resources;
    dst->maxDescriptorSetSamplers              = lm->max_desc_set_samplers;
    dst->maxDescriptorSetUniformBuffers        = lm->max_desc_set_ubos;
    dst->maxDescriptorSetUniformBuffersDynamic = lm->max_desc_set_ubos_dyn;
    dst->maxDescriptorSetStorageBuffers        = lm->max_desc_set_ssbos;
    dst->maxDescriptorSetStorageBuffersDynamic = lm->max_desc_set_ssbos_dyn;
    dst->maxDescriptorSetSampledImages         = lm->max_desc_set_sampled_imgs;
    dst->maxDescriptorSetStorageImages         = lm->max_desc_set_storage_imgs;
    dst->maxDescriptorSetInputAttachments      = lm->max_desc_set_input_atts;
    dst->maxVertexInputAttributes              = ans->max_vtx_attrs;
    dst->maxVertexInputBindings                = ans->max_vtx_binds;
    dst->maxVertexInputAttributeOffset         = lm->max_vtx_attr_offset;
    dst->maxVertexInputBindingStride           = lm->max_vtx_bind_stride;
    dst->maxTessellationGenerationLevel        = lm->max_tess_gen_level;
    dst->maxTessellationPatchSize              = lm->max_tess_patch_size;
    dst->maxTessellationControlPerVertexInputComponents  = lm->max_tess_ctrl_in_comp;
    dst->maxTessellationControlPerVertexOutputComponents = lm->max_tess_ctrl_out_comp;
    dst->maxTessellationControlPerPatchOutputComponents  = lm->max_tess_ctrl_patch_out_comp;
    dst->maxTessellationControlTotalOutputComponents     = lm->max_tess_ctrl_total_out_comp;
    dst->maxTessellationEvaluationInputComponents        = lm->max_tess_eval_in_comp;
    dst->maxTessellationEvaluationOutputComponents       = lm->max_tess_eval_out_comp;
    dst->maxGeometryShaderInvocations                    = lm->max_geom_invocations;
    dst->maxGeometryInputComponents                      = lm->max_geom_in_comp;
    dst->maxGeometryOutputComponents                     = lm->max_geom_out_comp;
    dst->maxGeometryOutputVertices                       = lm->max_geom_out_verts;
    dst->maxGeometryTotalOutputComponents                = lm->max_geom_total_out_comp;
    dst->maxVertexOutputComponents             = lm->max_vtx_out_comp;
    dst->maxFragmentInputComponents            = lm->max_frag_in_comp;
    dst->maxFragmentOutputAttachments          = ans->max_color_attachments;
    dst->maxComputeSharedMemorySize            = ans->max_compute_shared_mem;
    dst->maxComputeWorkGroupCount[0]           = lm->max_compute_wg_count[0];
    dst->maxComputeWorkGroupCount[1]           = lm->max_compute_wg_count[1];
    dst->maxComputeWorkGroupCount[2]           = lm->max_compute_wg_count[2];
    dst->maxComputeWorkGroupInvocations        = cwg;
    dst->maxComputeWorkGroupSize[0]            = cwg;
    dst->maxComputeWorkGroupSize[1]            = cwg;
    dst->maxComputeWorkGroupSize[2]            = lm->max_compute_wg_size_z;
}

static void fill_limits_fb_align_and_precision(VkPhysicalDeviceLimits *dst, const vk_ans_props_pkt_t *ans,
                                               const vk_wire_limits_t *lm) {
    uint32_t dim2d  = ans->max_image_dim_2d;
    uint32_t sc     = ans->sample_counts;

    dst->maxViewportDimensions[0]              = dim2d;
    dst->maxViewportDimensions[1]              = dim2d;
    dst->viewportBoundsRange[0]                = -(float)(dim2d * 2u);
    dst->viewportBoundsRange[1]                = (float)(dim2d * 2u - 1u);
    dst->maxViewports                          = ans->max_viewports;
    dst->maxFramebufferWidth                   = dim2d;
    dst->maxFramebufferHeight                  = dim2d;
    dst->maxFramebufferLayers                  = ans->max_array_layers;
    dst->framebufferColorSampleCounts          = sc;
    dst->framebufferDepthSampleCounts          = sc;
    dst->framebufferStencilSampleCounts        = sc;
    dst->framebufferNoAttachmentsSampleCounts  = sc;
    dst->maxColorAttachments                   = ans->max_color_attachments;
    dst->sampledImageColorSampleCounts         = sc;
    dst->sampledImageIntegerSampleCounts       = sc;
    dst->sampledImageDepthSampleCounts         = sc;
    dst->sampledImageStencilSampleCounts       = sc;
    dst->storageImageSampleCounts              = lm->storage_img_sample_counts;
    dst->minTexelBufferOffsetAlignment         = lm->min_texel_buf_offset_align;
    dst->minUniformBufferOffsetAlignment       = ans->min_ubo_align;
    dst->minStorageBufferOffsetAlignment       = ans->min_ssbo_align;
    dst->minMemoryMapAlignment                 = lm->min_mem_map_align;
    dst->bufferImageGranularity                = lm->buf_img_granularity;
    dst->optimalBufferCopyOffsetAlignment      = lm->opt_buf_copy_offset_align;
    dst->optimalBufferCopyRowPitchAlignment    = lm->opt_buf_copy_row_pitch_align;
    dst->nonCoherentAtomSize                   = lm->non_coherent_atom_size;
    dst->maxSamplerAnisotropy                  = (float)ans->max_sampler_anisotropy;
    dst->maxSamplerLodBias                     = lm->max_sampler_lod_bias;
    dst->maxDrawIndexedIndexValue              = lm->max_draw_indexed_index_val;
    dst->maxDrawIndirectCount                  = lm->max_draw_indirect_count;
    dst->maxFragmentDualSrcAttachments         = lm->max_frag_dual_src_atts;
    dst->maxFragmentCombinedOutputResources    = lm->max_frag_combined_out_res;
    dst->subPixelPrecisionBits                 = lm->sub_pixel_prec_bits;
    dst->subTexelPrecisionBits                 = lm->sub_texel_prec_bits;
    dst->mipmapPrecisionBits                   = lm->mipmap_prec_bits;
    dst->viewportSubPixelBits                  = lm->viewport_sub_pixel_bits;
    dst->minTexelOffset                        = lm->min_texel_offset;
    dst->maxTexelOffset                        = lm->max_texel_offset;
    dst->minTexelGatherOffset                  = lm->min_texel_gather_offset;
    dst->maxTexelGatherOffset                  = lm->max_texel_gather_offset;
    dst->minInterpolationOffset                = lm->min_interp_offset;
    dst->maxInterpolationOffset                = lm->max_interp_offset;
    dst->subPixelInterpolationOffsetBits       = lm->sub_pixel_interp_offset_bits;
    dst->maxSampleMaskWords                    = lm->max_sample_mask_words;
    dst->maxClipDistances                      = lm->max_clip_distances;
    dst->maxCullDistances                      = lm->max_cull_distances;
    dst->maxCombinedClipAndCullDistances       = lm->max_combined_clip_cull_dist;
    dst->discreteQueuePriorities               = lm->discrete_queue_priorities;
    dst->pointSizeRange[0]                     = lm->point_size_range[0];
    dst->pointSizeRange[1]                     = lm->point_size_range[1];
    dst->lineWidthRange[0]                     = lm->line_width_range[0];
    dst->lineWidthRange[1]                     = lm->line_width_range[1];
    dst->pointSizeGranularity                  = lm->point_size_granularity;
    dst->lineWidthGranularity                  = lm->line_width_granularity;
    dst->standardSampleLocations               = lm->standard_sample_locations ? VK_TRUE : VK_FALSE;
    dst->timestampPeriod                       = lm->timestamp_period;
    dst->timestampComputeAndGraphics           = lm->timestamp_compute_and_gfx ? VK_TRUE : VK_FALSE;
}

static void fill_phys_dev_limits(VkPhysicalDeviceProperties *p, const vk_ans_props_pkt_t *ans,
                                 const vk_wire_caps_blob_t *blob) {
    if (!p || !ans || !blob) return;
    fill_limits_resources_and_stages(&p->limits, ans, &blob->limits);
    fill_limits_fb_align_and_precision(&p->limits, ans, &blob->limits);
}

static void vk_get_phys_dev_props_impl(VkPhysicalDevice pd, VkPhysicalDeviceProperties *pProps, void *pNext) {
    vk_inst_obj_t *inst = vk_phys_to_inst(pd);
    if (!inst || !pProps) return;
    bs_mem_zero(NULL, pProps, sizeof(*pProps));
    vk_ans_props_pkt_t ans;
    int has_caps = vk_query_host_caps(inst, &ans);
    const vk_wire_caps_blob_t *blob = vk_get_caps_blob(inst);
    if (!has_caps) return;
    pProps->apiVersion = ans.api_version; pProps->driverVersion = ans.driver_version;
    pProps->vendorID = ans.vendor_id; pProps->deviceID = ans.device_id;
    pProps->deviceType = (VkPhysicalDeviceType)ans.device_type;
    bs_mem_copy(NULL, pProps->pipelineCacheUUID, VK_UUID_SIZE, ans.pipeline_cache_uuid, VK_UUID_SIZE);
    strncpy(pProps->deviceName, ans.device_name, VK_MAX_PHYSICAL_DEVICE_NAME_SIZE - 1u);
    fill_phys_dev_limits(pProps, &ans, blob);
    if (pNext && blob) bs_vk_fe_pnext_fill_props(pNext, &ans, &blob->ext_props);
}
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties(VkPhysicalDevice pd, VkPhysicalDeviceProperties *pProps) {
    vk_get_phys_dev_props_impl(pd, pProps, NULL);
}
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties2(VkPhysicalDevice p, VkPhysicalDeviceProperties2 *p2) {
    if (p2) vk_get_phys_dev_props_impl(p, &p2->properties, p2->pNext);
}
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFeatures(VkPhysicalDevice p, VkPhysicalDeviceFeatures *f) {
    if (!f) return;
    vk_ans_props_pkt_t caps;
    bs_vk_fe_pnext_fill_core_feats(f, vk_query_host_caps(vk_phys_to_inst(p), &caps) ? &caps : NULL);
}
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFeatures2(VkPhysicalDevice p, VkPhysicalDeviceFeatures2 *f2) {
    if (!f2) return;
    vk_ans_props_pkt_t caps;
    int ok = vk_query_host_caps(vk_phys_to_inst(p), &caps);
    bs_vk_fe_pnext_fill_core_feats(&f2->features, ok ? &caps : NULL);
    if (ok && f2->pNext) bs_vk_fe_pnext_fill_feats(f2->pNext, &caps);
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceImageFormatProperties(
    VkPhysicalDevice physicalDevice, VkFormat format, VkImageType type, VkImageTiling tiling,
    VkImageUsageFlags usage, VkImageCreateFlags flags, VkImageFormatProperties *pProps) {
    vk_inst_obj_t *inst = vk_phys_to_inst(physicalDevice);
    if (!inst || !inst->cli) {
        if (pProps) bs_mem_zero(NULL, pProps, sizeof(*pProps));
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    }
    vk_ask_img_fmt_props_in_t in;
    bs_mem_zero(NULL, &in, sizeof(in));
    in.format     = (uint32_t)format;
    in.image_type = (uint32_t)type;
    in.tiling     = (uint32_t)tiling;
    in.usage      = (uint32_t)usage;
    in.flags      = (uint32_t)flags;

    vk_ans_img_fmt_props_pkt_t ans;
    bs_mem_zero(NULL, &ans, sizeof(ans));
    ans.vk_result = (int32_t)VK_ERROR_FORMAT_NOT_SUPPORTED;
    uint32_t psz = (uint32_t)((sizeof(in) + 15u) & ~15u);
    bs_vk_bulk_ref_t ref;
    uint64_t pin = 0ull;
    vk_ask_img_fmt_props_in_t *pl = (vk_ask_img_fmt_props_in_t *)vk_inst_alloc_staging_sync(inst, psz, 16u, &ref, &pin);
    if (pl) {
        *pl = in;
        vk_ans_img_fmt_props_pkt_t qans;
        if (vk_inst_ask_query(inst, VK_ASK_IMG_FMT_PROPS, 0u, 0u, 0ull, &ref, &qans, (uint32_t)sizeof(qans))) {
            ans = qans;
        }
        bs_vk_client_unpin_staging(inst->cli, pin);
    }

    if (ans.vk_result != (int32_t)VK_SUCCESS) {
        if (pProps) bs_mem_zero(NULL, pProps, sizeof(*pProps));
        return (VkResult)ans.vk_result;
    }
    if (pProps) {
        pProps->maxExtent.width  = ans.max_w;
        pProps->maxExtent.height = ans.max_h;
        pProps->maxExtent.depth  = ans.max_d;
        pProps->maxMipLevels     = ans.max_mips;
        pProps->maxArrayLayers   = ans.max_layers;
        pProps->sampleCounts     = (VkSampleCountFlags)ans.sample_counts;
        pProps->maxResourceSize  = ans.max_resource_size;
    }
    return VK_SUCCESS;
}

static void vk_fill_mem_props_from_caps(const vk_ans_props_pkt_t *caps,
                                        VkPhysicalDeviceMemoryProperties *pMem) {
    bs_mem_zero(NULL, pMem, sizeof(*pMem));
    if (caps && caps->mem_type_count > 0u) {
        uint32_t cnt = (caps->mem_type_count <= 4u) ? caps->mem_type_count : 4u;
        pMem->memoryTypeCount = cnt;
        for (uint32_t i = 0u; i < cnt; i++) {
            pMem->memoryTypes[i].propertyFlags = (VkMemoryPropertyFlags)caps->mem_type_flags[i];
            pMem->memoryTypes[i].heapIndex     = 0u;
        }
        pMem->memoryHeapCount       = 1u;
        pMem->memoryHeaps[0].size   = caps->uma_heap_bytes ? caps->uma_heap_bytes : (4ull * 1024ull * 1024ull * 1024ull);
        pMem->memoryHeaps[0].flags  = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
        return;
    }
    pMem->memoryTypeCount = 1u;
    pMem->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
                                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                         VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    pMem->memoryTypes[0].heapIndex = 0u;
    pMem->memoryHeapCount          = 1u;
    pMem->memoryHeaps[0].size      = 4ull * 1024ull * 1024ull * 1024ull;
    pMem->memoryHeaps[0].flags     = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice physicalDevice,
                                                               VkPhysicalDeviceMemoryProperties *pMem) {
    if (!pMem) return;
    vk_ans_props_pkt_t caps;
    vk_fill_mem_props_from_caps(vk_query_host_caps(vk_phys_to_inst(physicalDevice), &caps) ? &caps : NULL, pMem);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice physicalDevice,
                                                                    uint32_t *pCount,
                                                                    VkQueueFamilyProperties *pProps) {
    if (!pCount) return;
    vk_inst_obj_t *inst = vk_phys_to_inst(physicalDevice);
    vk_ans_props_pkt_t caps;
    (void)vk_query_host_caps(inst, &caps);
    const vk_wire_caps_blob_t *blob = vk_get_caps_blob(inst);
    uint32_t total = (blob && blob->queue_family_count <= 4u) ? blob->queue_family_count : 0u;
    uint32_t n = 0u;
    (void)bs_vk_fe_enum_prepare(pCount, pProps, total, &n);
    for (uint32_t i = 0u; i < n; i++) {
        bs_mem_zero(NULL, &pProps[i], sizeof(pProps[i]));
        pProps[i].queueFlags         = (VkQueueFlags)blob->queue_families[i].queue_flags;
        pProps[i].queueCount         = blob->queue_families[i].queue_count;
        pProps[i].timestampValidBits = blob->queue_families[i].timestamp_valid_bits;
        pProps[i].minImageTransferGranularity.width  = blob->queue_families[i].gran_w;
        pProps[i].minImageTransferGranularity.height = blob->queue_families[i].gran_h;
        pProps[i].minImageTransferGranularity.depth  = blob->queue_families[i].gran_d;
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceLayerProperties(VkPhysicalDevice p, uint32_t *n,
                                                                VkLayerProperties *props) {
    (void)p; (void)props;
    if (n) *n = 0u;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceSparseImageFormatProperties(
    VkPhysicalDevice p, VkFormat f, VkImageType t, VkSampleCountFlagBits s,
    VkImageUsageFlags u, VkImageTiling ti, uint32_t *n, VkSparseImageFormatProperties *props) {
    (void)p; (void)f; (void)t; (void)s; (void)u; (void)ti; (void)props;
    if (n) *n = 0u;
}

/* ============================================================================
 * Device Lifecycle & Stats
 * ============================================================================ */
static int cmp_double_asc(const void *a, const void *b) {
    double da = *(const double *)a, db = *(const double *)b;
    return (da > db) - (da < db);
}

static int vk_validate_core_feats(VkPhysicalDevice pd, vk_inst_obj_t *inst, const VkPhysicalDeviceFeatures *req_f) {
    if (!req_f) return 1;
    VkPhysicalDeviceFeatures supp;
    vkGetPhysicalDeviceFeatures(pd, &supp);
    const VkBool32 *rb = (const VkBool32 *)req_f;
    const VkBool32 *sb = (const VkBool32 *)&supp;
    uint32_t cnt = (uint32_t)(sizeof(VkPhysicalDeviceFeatures) / sizeof(VkBool32));
    int ok = 1;
    for (uint32_t i = 0u; i < cnt; i++) {
        if (rb[i] && !sb[i]) {
            bs_vk_fe_nibbler_emit_inst((VkInstance)inst, VK_FE_NIB_UNSUPPORTED_FEAT, VK_FE_OP_CREATE_DEVICE,
                                       0u, i, (uint32_t)VK_ERROR_FEATURE_NOT_PRESENT);
            ok = 0;
        }
    }
    return ok;
}

static VkResult vk_validate_dev_create(VkPhysicalDevice pd, vk_inst_obj_t *inst, const VkDeviceCreateInfo *ci) {
    if (!ci) return VK_SUCCESS;
    const vk_wire_caps_blob_t *blob = vk_get_caps_blob(inst);
    uint32_t qf_cnt = (blob && blob->queue_family_count > 0u && blob->queue_family_count <= 4u)
                          ? blob->queue_family_count : 1u;
    for (uint32_t qi = 0u; qi < ci->queueCreateInfoCount; qi++) {
        if (!ci->pQueueCreateInfos || ci->pQueueCreateInfos[qi].queueFamilyIndex >= qf_cnt) {
            uint32_t bad_qf = ci->pQueueCreateInfos ? ci->pQueueCreateInfos[qi].queueFamilyIndex : 0xFFFFFFFFu;
            bs_vk_fe_nibbler_emit_inst((VkInstance)inst, VK_FE_NIB_VK_ERROR, VK_FE_OP_CREATE_DEVICE,
                                       bad_qf, qf_cnt, (uint32_t)VK_ERROR_INITIALIZATION_FAILED);
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        const VkDeviceQueueGlobalPriorityCreateInfo *gp =
            (const VkDeviceQueueGlobalPriorityCreateInfo *)bs_vk_fe_find_pnext_const(
                ci->pQueueCreateInfos[qi].pNext, VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO);
        if (gp && gp->globalPriority != VK_QUEUE_GLOBAL_PRIORITY_MEDIUM) {
            bs_vk_fe_nibbler_emit_inst((VkInstance)inst, VK_FE_NIB_VK_ERROR, VK_FE_OP_CREATE_DEVICE,
                                       (uint32_t)gp->globalPriority, qi, (uint32_t)VK_ERROR_INITIALIZATION_FAILED);
            return VK_ERROR_INITIALIZATION_FAILED;
        }
    }
    uint32_t ext_cnt = (blob && blob->dev_ext_count <= VK_WIRE_MAX_DEV_EXTS) ? blob->dev_ext_count : 0u;
    for (uint32_t i = 0u; i < ci->enabledExtensionCount; i++) {
        const char *want = ci->ppEnabledExtensionNames ? ci->ppEnabledExtensionNames[i] : NULL;
        int found = 0;
        if (want && bs_vk_wsi_allow_dev_ext(want)) {
            for (uint32_t j = 0u; j < ext_cnt; j++) {
                if (strcmp(want, blob->dev_exts[j].name) == 0) { found = 1; break; }
            }
        }
        if (!found) {
            bs_vk_fe_nibbler_emit_inst((VkInstance)inst, VK_FE_NIB_VK_ERROR, VK_FE_OP_CREATE_DEVICE,
                                       i, ext_cnt, (uint32_t)VK_ERROR_EXTENSION_NOT_PRESENT);
            return VK_ERROR_EXTENSION_NOT_PRESENT;
        }
    }
    if (!vk_validate_core_feats(pd, inst, ci->pEnabledFeatures)) return VK_ERROR_FEATURE_NOT_PRESENT;
    const VkPhysicalDeviceFeatures2 *f2 = (const VkPhysicalDeviceFeatures2 *)
        bs_vk_fe_find_pnext_const(ci->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
    if (f2 && !vk_validate_core_feats(pd, inst, &f2->features)) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (ci->pNext) {
        vk_ans_props_pkt_t caps;
        bs_vk_fe_pnext_feat_fail_t ffail;
        if (vk_query_host_caps(inst, &caps) && !bs_vk_fe_pnext_validate_feats(ci->pNext, &caps, &ffail)) {
            bs_vk_fe_nibbler_emit_inst((VkInstance)inst, VK_FE_NIB_UNSUPPORTED_FEAT, VK_FE_OP_CREATE_DEVICE,
                                       ffail.sType, ffail.field_idx, (uint32_t)VK_ERROR_FEATURE_NOT_PRESENT);
            return VK_ERROR_FEATURE_NOT_PRESENT;
        }
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateDevice(VkPhysicalDevice physicalDevice,
                                              const VkDeviceCreateInfo *pCreateInfo,
                                              const VkAllocationCallbacks *pAllocator,
                                              VkDevice *pDevice) {
    (void)pAllocator;
    VK_TRACE("vkCreateDevice exts=%u", pCreateInfo ? pCreateInfo->enabledExtensionCount : 0u);
    if (!physicalDevice || !pDevice) return VK_ERROR_INITIALIZATION_FAILED;
    vk_inst_obj_t *inst = vk_phys_to_inst(physicalDevice);
    if (!inst) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult vrc = vk_validate_dev_create(physicalDevice, inst, pCreateInfo);
    if (vrc != VK_SUCCESS) {
        *pDevice = VK_NULL_HANDLE;
        return vrc;
    }
    vk_dev_obj_t *dev = (vk_dev_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(vk_dev_obj_t));
    if (!dev) return VK_ERROR_OUT_OF_HOST_MEMORY;
    set_loader_magic_value(dev);
    set_loader_magic_value(&dev->queue);
    dev->queue.dev            = dev;
    dev->inst                 = inst;
    if (pCreateInfo && pCreateInfo->enabledExtensionCount > 0u) {
        dev->ext_buf = vk_ext_buf_merge(NULL, pCreateInfo->enabledExtensionCount, pCreateInfo->ppEnabledExtensionNames);
        if (!dev->ext_buf) { bs_mem_host_free(NULL, dev); *pDevice = VK_NULL_HANDLE; return VK_ERROR_OUT_OF_HOST_MEMORY; }
    }
    if (pCreateInfo) {
        const VkPhysicalDeviceFeatures2 *f2 = (const VkPhysicalDeviceFeatures2 *)bs_vk_fe_find_pnext_const(
            pCreateInfo->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
        const VkPhysicalDeviceFeatures *pf = f2 ? &f2->features : pCreateInfo->pEnabledFeatures;
        const VkPhysicalDeviceRobustness2FeaturesEXT *r2 = (const VkPhysicalDeviceRobustness2FeaturesEXT *)
            bs_vk_fe_find_pnext_const(pCreateInfo->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT);
        dev->robust_buf_enabled = (uint8_t)((((pf && pf->robustBufferAccess) || (r2 && (r2->robustBufferAccess2 || r2->nullDescriptor))) ? 1u : 0u) | ((r2 && r2->nullDescriptor) ? 2u : 0u));
    }
    bs_vk_mutex_init(&dev->drain_lock);
    bs_vk_mutex_init(&dev->substate_lock);
    if (dev->inst && dev->inst->stats_enable) {
        dev->stats_warmup = 100u;
        char wenv[16];
        if (bs_vk_os_getenv("MTLF_VK_STATS_WARMUP", wenv, sizeof(wenv))) {
            int wv = atoi(wenv);
            if (wv >= 0) dev->stats_warmup = (uint32_t)wv;
        }
        dev->stats_ms     = (double *)bs_mem_host_calloc(NULL, VK_STATS_MAX_SAMPLES, sizeof(double));
    }
    *pDevice = (VkDevice)dev;
    return VK_SUCCESS;
}

static void vk_top3_u64(const uint64_t *vals, uint32_t n, uint32_t top_id[3], uint64_t top_val[3]) {
    for (uint32_t k = 0u; k < 3u; k++) { top_id[k] = 0u; top_val[k] = 0ull; }
    for (uint32_t i = 0u; i < n; i++) {
        uint64_t c = vals[i];
        if (c == 0ull) continue;
        for (uint32_t k = 0u; k < 3u; k++) {
            if (c > top_val[k]) {
                for (uint32_t m = 2u; m > k; m--) { top_val[m] = top_val[m - 1u]; top_id[m] = top_id[m - 1u]; }
                top_val[k] = c; top_id[k] = i;
                break;
            }
        }
    }
}

static void vk_format_par_stats(const vk_dev_obj_t *dev, char *buf, size_t cap) {
    bs_vk_fe_par_stats_t ps;
    bs_vk_fe_dev_get_par_stats((VkDevice)dev, &ps);
    uint32_t top_op[3]; uint64_t top_cn[3];
    vk_top3_u64(ps.reject_op_hist, BS_VK_FE_PAR_OP_HIST_CAP, top_op, top_cn);
    snprintf(buf, cap,
             "VK_FACADE_PAR   end_cb=%llu elig=%llu enc_ok=%llu skip_non_ot=%llu skip_empty=%llu "
             "rej_no_dyn=%llu rej_op=%llu(other=%llu) top_rej_ops=%u:%llu,%u:%llu,%u:%llu\n",
             (unsigned long long)ps.end_cb_total, (unsigned long long)ps.eligible,
             (unsigned long long)ps.encoded_ok, (unsigned long long)ps.skip_non_onetime,
             (unsigned long long)ps.skip_empty, (unsigned long long)ps.reject_no_dyn_rp,
             (unsigned long long)ps.reject_op_cnt, (unsigned long long)ps.reject_op_other,
             top_op[0], (unsigned long long)top_cn[0], top_op[1], (unsigned long long)top_cn[1],
             top_op[2], (unsigned long long)top_cn[2]);
}

static void vk_format_wait_stats(const vk_dev_obj_t *dev, double nf, char *buf, size_t cap) {
    double us = 1.0 / (1000.0 * nf);
    uint64_t bns[BS_VK_FE_PROF_COUNT], bc[BS_VK_FE_PROF_COUNT];
    uint64_t ans[BS_VK_FE_ASK_HIST_CAP], ac[BS_VK_FE_ASK_HIST_CAP], ask_ns = 0ull, ask_c = 0ull;
    for (uint32_t i = 0u; i < BS_VK_FE_PROF_COUNT; i++) {
        bns[i] = __atomic_load_n(&dev->prof_b_ns[i], __ATOMIC_RELAXED);
        bc[i]  = __atomic_load_n(&dev->prof_b_calls[i], __ATOMIC_RELAXED);
    }
    for (uint32_t q = 0u; q < BS_VK_FE_ASK_HIST_CAP; q++) {
        ans[q] = __atomic_load_n(&dev->inst->prof_ask_ns[q], __ATOMIC_RELAXED);
        ac[q]  = __atomic_load_n(&dev->inst->prof_ask_calls[q], __ATOMIC_RELAXED);
        ask_ns += ans[q]; ask_c += ac[q];
    }
    uint32_t tq[3]; uint64_t tns[3];
    vk_top3_u64(ans, BS_VK_FE_ASK_HIST_CAP, tq, tns);
    snprintf(buf, cap,
             "VK_FACADE_WAIT  commit=%.1fus(%.1f/f) fence_ask=%.1fus(%.1f/f) fence_gpu=%.1fus(%.1f/f) "
             "end_cb=%.1fus(%.1f/f) acq=%.1fus(%.1f/f) ask_sync=%.1fus(%.1f/f) "
             "top_ask=q%u:%.1fus(%.1f/f),q%u:%.1fus(%.1f/f),q%u:%.1fus(%.1f/f)\n",
             (double)bns[BS_VK_FE_PROF_COMMIT] * us, (double)bc[BS_VK_FE_PROF_COMMIT] / nf,
             (double)bns[BS_VK_FE_PROF_FENCE_ASK] * us, (double)bc[BS_VK_FE_PROF_FENCE_ASK] / nf,
             (double)bns[BS_VK_FE_PROF_FENCE_GPU] * us, (double)bc[BS_VK_FE_PROF_FENCE_GPU] / nf,
             (double)bns[BS_VK_FE_PROF_END_CB] * us, (double)bc[BS_VK_FE_PROF_END_CB] / nf,
             (double)bns[BS_VK_FE_PROF_ACQUIRE] * us, (double)bc[BS_VK_FE_PROF_ACQUIRE] / nf,
             (double)ask_ns * us, (double)ask_c / nf,
             tq[0], (double)tns[0] * us, (double)ac[tq[0]] / nf,
             tq[1], (double)tns[1] * us, (double)ac[tq[1]] / nf,
             tq[2], (double)tns[2] * us, (double)ac[tq[2]] / nf);
}

static void vk_dump_stats(vk_dev_obj_t *dev) {
    if (!dev || !dev->inst || !dev->inst->stats_enable || !dev->stats_ms || dev->stats_count <= 1u) return;
    double total_s = (dev->t_last_meas_ns >= dev->t_first_meas_ns)
                     ? ((double)(dev->t_last_meas_ns - dev->t_first_meas_ns) / 1e9) : 0.0;
    double fps = (total_s > 0.0) ? ((double)dev->stats_count / total_s) : 0.0;
    double mean_ms = (total_s * 1000.0) / (double)dev->stats_count;
    double *tmp = (double *)bs_mem_host_alloc(NULL, (size_t)dev->stats_count * sizeof(double), 16u);
    if (!tmp) return;
    bs_mem_copy(NULL, tmp, (size_t)dev->stats_count * sizeof(double), dev->stats_ms, (size_t)dev->stats_count * sizeof(double));
    qsort(tmp, dev->stats_count, sizeof(double), cmp_double_asc);
    double p50 = tmp[dev->stats_count / 2u], p99 = tmp[(dev->stats_count * 99u) / 100u], mx = tmp[dev->stats_count - 1u];
    bs_mem_host_free(NULL, tmp);
    char line[512], wait_line[384], par_line[256];
    double nf = (double)dev->stats_count, us = 1.0 / (1000.0 * nf);
    uint64_t sub_ns = __atomic_load_n(&dev->prof_b_ns[BS_VK_FE_PROF_SUBMIT], __ATOMIC_RELAXED);
    uint64_t sub_c  = __atomic_load_n(&dev->prof_b_calls[BS_VK_FE_PROF_SUBMIT], __ATOMIC_RELAXED);
    uint64_t drn_ns = __atomic_load_n(&dev->prof_b_ns[BS_VK_FE_PROF_DRAIN], __ATOMIC_RELAXED);
    uint64_t drn_c  = __atomic_load_n(&dev->prof_b_calls[BS_VK_FE_PROF_DRAIN], __ATOMIC_RELAXED);
    snprintf(line, sizeof(line),
             "VK_FACADE_STATS %ux%u total_frames=%llu meas_frames=%u fps=%.1f mean_ms=%.3f p50=%.3fms p99=%.3fms max=%.3fms\n"
             "VK_FACADE_PROF  submit=%.1fus(%.1f/f) wait=%.1fus pump=%.1fus drain=%.1fus(n=%llu)\n",
             dev->swap_w, dev->swap_h, (unsigned long long)dev->present_n, dev->stats_count, fps, mean_ms, p50, p99, mx,
             (double)sub_ns * us, (double)sub_c / nf, (double)dev->prof_wait_ns * us,
             (double)dev->prof_pump_ns * us, (double)drn_ns * us, (unsigned long long)drn_c);
    vk_format_wait_stats(dev, nf, wait_line, sizeof(wait_line));
    vk_format_par_stats(dev, par_line, sizeof(par_line));
    fputs(line, stderr); fputs(wait_line, stderr); fputs(par_line, stderr); fflush(stderr);
    char spath[260];
    if (bs_vk_os_getenv("MTLF_VK_STATS_PATH", spath, sizeof(spath))) {
        FILE *sfp = fopen(spath, "wb");
        if (sfp) { fputs(line, sfp); fputs(wait_line, sfp); fputs(par_line, sfp); fclose(sfp); }
    }
}

VKAPI_ATTR void VKAPI_CALL vkDestroyDevice(VkDevice device, const VkAllocationCallbacks *pAllocator) {
    (void)pAllocator;
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    if (!dev) return;
    if (dev->inst) __atomic_store_n(&dev->inst->stats_active, 0u, __ATOMIC_RELEASE);
    vk_sync_drain(dev);
    vk_dump_stats(dev);
    bs_mem_host_free(NULL, dev->ext_buf);
    bs_mem_host_free(NULL, dev->stats_ms);
    for (uint32_t i = 0u; i < BS_VK_FE_DEV_SUB_MAX; i++) {
        if (dev->substates[i] && dev->substate_dtors[i]) {
            dev->substate_dtors[i](dev->substates[i]);
            dev->substates[i] = NULL;
        }
    }
    bs_vk_mutex_destroy(&dev->substate_lock);
    bs_vk_mutex_destroy(&dev->drain_lock);
    bs_mem_zero(NULL, &dev->queue.loader_data, sizeof(dev->queue.loader_data));
    bs_mem_zero(NULL, &dev->loader_data, sizeof(dev->loader_data));
    bs_mem_host_free(NULL, dev);
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceQueue(VkDevice device, uint32_t qfi, uint32_t qi, VkQueue *pQueue) {
    (void)qfi; (void)qi;
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    if (pQueue) *pQueue = dev ? (VkQueue)&dev->queue : VK_NULL_HANDLE;
}

/* ============================================================================
 * Opaque-Handle Frontend API for Domain Modules (bs_vk_fe_api.h)
 * ============================================================================ */
bs_vk_client_t *bs_vk_fe_dev_cli(VkDevice device) {
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    return (dev && dev->inst) ? dev->inst->cli : NULL;
}

void *bs_vk_fe_alloc_staging_retry(VkDevice device, uint32_t bytes, uint32_t align,
                                   uint64_t lead, bs_vk_bulk_ref_t *out_ref) {
    return vk_alloc_staging_retry((vk_dev_obj_t *)device, bytes, align, lead, out_ref);
}

void *bs_vk_fe_alloc_staging_pinned_retry(VkDevice device, uint32_t bytes, uint32_t align,
                                          uint64_t lead, bs_vk_bulk_ref_t *out_ref,
                                          uint64_t *out_pin) {
    return vk_alloc_staging_pinned_retry((vk_dev_obj_t *)device, bytes, align, lead, out_ref, out_pin);
}

void *bs_vk_fe_staging_alloc(VkDevice device, uint32_t bytes, uint32_t align,
                             uint64_t lead, uint32_t min_free_chunks,
                             bs_vk_bulk_ref_t *out_ref) {
    if (out_ref) bs_mem_zero(NULL, out_ref, sizeof(*out_ref));
    if (bytes == 0u || !out_ref) return NULL;
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    if (min_free_chunks > 0u) vk_store_ensure_free_chunks(dev, min_free_chunks);
    return vk_alloc_staging_retry(dev, bytes, align ? align : 16u, lead ? lead : 1ull, out_ref);
}

VkPhysicalDevice bs_vk_fe_inst_phys_dev(VkInstance instance) {
    vk_inst_obj_t *inst = (vk_inst_obj_t *)instance;
    return inst ? (VkPhysicalDevice)&inst->phys_dev : VK_NULL_HANDLE;
}

void bs_vk_fe_phys_fmt_feats(VkPhysicalDevice pd, VkFormat fmt,
                             uint64_t *lin, uint64_t *opt, uint64_t *buf) {
    vk_query_host_fmt_feats(vk_phys_to_inst(pd), fmt, lin, opt, buf);
}

uint32_t bs_vk_fe_phys_sample_counts(VkPhysicalDevice pd) {
    vk_ans_props_pkt_t caps;
    if (vk_query_host_caps(vk_phys_to_inst(pd), &caps) && caps.sample_counts != 0u) return caps.sample_counts;
    return 0x7u;
}

void bs_vk_fe_phys_mem_props_budget(VkPhysicalDevice pd,
                                    VkPhysicalDeviceMemoryProperties *out_mp,
                                    uint64_t *out_budget, uint64_t *out_usage) {
    vk_inst_obj_t *inst = vk_phys_to_inst(pd);
    vk_ans_props_pkt_t caps_buf;
    const vk_ans_props_pkt_t *caps = vk_query_host_caps(inst, &caps_buf) ? &caps_buf : NULL;
    if (out_mp) vk_fill_mem_props_from_caps(caps, out_mp);
    if (!out_budget && !out_usage) return;
    uint64_t budget = (caps && caps->uma_budget_bytes) ? caps->uma_budget_bytes
                    : ((caps && caps->uma_heap_bytes) ? caps->uma_heap_bytes : (4ull * 1024ull * 1024ull * 1024ull));
    uint64_t usage = 0ull;
    if (inst && inst->cli) {
        vk_ans_mem_budget_pkt_t ans;
        if (vk_inst_ask_query(inst, VK_ASK_MEM_BUDGET, 0u, 0u, 0ull, NULL, &ans, (uint32_t)sizeof(ans))) {
            if (ans.heap_budget > 0ull) budget = ans.heap_budget;
            usage = ans.heap_usage;
        }
    }
    if (out_budget) *out_budget = budget;
    if (out_usage)  *out_usage  = usage;
}

int bs_vk_fe_phys_surface_caps(VkPhysicalDevice pd, vk_ans_surface_caps_pkt_t *out_sc) { return vk_query_host_surface_caps(vk_phys_to_inst(pd), out_sc); }

int bs_vk_fe_phys_surface_extent(VkPhysicalDevice pd, VkSurfaceKHR surf, uint32_t *out_w, uint32_t *out_h) {
    vk_inst_obj_t *inst = vk_phys_to_inst(pd);
    if (!inst) return 0;
    if (inst->force_w > 0u && inst->force_h > 0u) {
        if (out_w) *out_w = inst->force_w;
        if (out_h) *out_h = inst->force_h;
        return 1;
    }
    uint32_t hw = 0u, hh = 0u;
    if (surf != VK_NULL_HANDLE && bs_vk_wsi_query_extent(inst->wsi, &hw, &hh)) {
        if (out_w) *out_w = hw;
        if (out_h) *out_h = hh;
        return 1;
    }
    return 0;
}

int bs_vk_fe_ask_host_sync(VkDevice device, const vk_ask_pkt_t *req,
                           void *ans, uint32_t ans_cap, uint32_t *out_len) {
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    vk_inst_obj_t *inst = dev ? dev->inst : (vk_inst_obj_t *)bs_vk_wsi_get_shared_inst();
    if (!inst || !inst->cli) return BS_VK_CLI_ERR_INVALID;
    return vk_ask_host_sync(inst, req, ans, ans_cap, out_len);
}

int bs_vk_fe_ask_query(VkDevice device, uint32_t query_type, uint32_t arg0,
                       uint32_t arg1, uint64_t aux_u64, const bs_vk_bulk_ref_t *ref,
                       void *ans, uint32_t ans_size) {
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    vk_inst_obj_t *inst = dev ? dev->inst : (vk_inst_obj_t *)bs_vk_wsi_get_shared_inst();
    return vk_inst_ask_query(inst, query_type, arg0, arg1, aux_u64, ref, ans, ans_size);
}

int bs_vk_fe_ask_cache_ok(VkDevice device, uint32_t query_type, uint32_t arg0,
                          uint32_t arg1, uint64_t aux_u64, const bs_vk_bulk_ref_t *ref,
                          vk_ans_cache_pkt_t *out_ans) {
    vk_ans_cache_pkt_t tmp;
    vk_ans_cache_pkt_t *dst = out_ans ? out_ans : &tmp;
    if (!bs_vk_fe_ask_query(device, query_type, arg0, arg1, aux_u64, ref,
                            dst, (uint32_t)sizeof(*dst))) {
        return 0;
    }
    return (dst->status == 0u) ? 1 : 0;
}

void bs_vk_fe_store_ensure_free_chunks(VkDevice device, uint32_t need) { vk_store_ensure_free_chunks((vk_dev_obj_t *)device, need); }
bs_vk_handle_t bs_vk_fe_alloc_handle(VkDevice device, uint32_t kind, uint32_t mode, uint32_t wanted_id) {
    bs_vk_handle_t h = { 0u, 0u };
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    vk_ans_cache_pkt_t ans;
    if (dev && dev->inst &&
        vk_inst_ask_query(dev->inst, VK_ASK_ALLOC_ID, kind, mode, (uint64_t)wanted_id,
                          NULL, &ans, (uint32_t)sizeof(ans)) &&
        ans.status == 0u && ans.entry_count != 0u) {
        h.slot = ans.entry_count;
        h.gen  = ans.byte_size ? ans.byte_size : 1u;
    }
    return h;
}
uint32_t bs_vk_fe_alloc_id(VkDevice device, uint32_t kind) { return bs_vk_fe_alloc_handle(device, kind, 0u, 0u).slot; }
uint32_t bs_vk_fe_alloc_id_ex(VkDevice device, uint32_t kind, uint32_t arg1) { return bs_vk_fe_alloc_handle(device, kind, arg1, 0u).slot; }

const void *bs_vk_fe_find_pnext_const(const void *pNext, VkStructureType sType) {
    uint32_t hops = 0u;
    for (const VkBaseInStructure *st = (const VkBaseInStructure *)pNext;
         st && hops < BS_VK_FE_PNEXT_MAX_HOPS; st = st->pNext, hops++) {
        if (st->sType == sType) return (const void *)st;
    }
    return NULL;
}

void *bs_vk_fe_find_pnext_mut(void *pNext, VkStructureType sType) {
    uint32_t hops = 0u;
    for (VkBaseOutStructure *st = (VkBaseOutStructure *)pNext;
         st && hops < BS_VK_FE_PNEXT_MAX_HOPS; st = st->pNext, hops++) {
        if (st->sType == sType) return (void *)st;
    }
    return NULL;
}

void *bs_vk_fe_check_magic_handle(uint64_t raw_handle, uint32_t expected_magic) {
    if (raw_handle < (uint64_t)BS_VK_MIN_PTR_HANDLE) return NULL;
    const uint32_t *hdr = (const uint32_t *)(uintptr_t)raw_handle;
    return (*hdr == expected_magic) ? (void *)(uintptr_t)raw_handle : NULL;
}

VkAccelerationStructureKHR bs_vk_fe_as_pack(uint32_t slot, uint32_t gen) {
    if (slot == 0u) return VK_NULL_HANDLE;
    return (VkAccelerationStructureKHR)(((uint64_t)(gen ? gen : 1u) << 32) | (uint64_t)slot);
}

void bs_vk_fe_as_unpack(VkAccelerationStructureKHR handle, uint32_t *out_slot, uint32_t *out_gen) {
    uint64_t raw  = (uint64_t)handle;
    uint32_t slot = (uint32_t)(raw & 0xFFFFFFFFull);
    uint32_t gen  = (uint32_t)(raw >> 32);
    if (slot != 0u && gen == 0u) gen = 1u;
    if (out_slot) *out_slot = slot;
    if (out_gen)  *out_gen  = slot ? gen : 0u;
}

VkResult bs_vk_fe_enum_prepare(uint32_t *pCount, void *pOut, uint32_t total, uint32_t *out_n) {
    if (out_n) *out_n = 0u;
    if (!pCount) return VK_ERROR_INITIALIZATION_FAILED;
    if (!pOut) {
        *pCount = total;
        return VK_SUCCESS;
    }
    uint32_t n = (*pCount < total) ? *pCount : total;
    *pCount = n;
    if (out_n) *out_n = n;
    return (n < total) ? VK_INCOMPLETE : VK_SUCCESS;
}

int bs_vk_fe_remaining_wait_ms(uint64_t timeout_ns, uint64_t start_ns, uint32_t *out_ms) {
    if (!out_ms) return 0;
    if (timeout_ns == 0ull) {
        *out_ms = 0u;
        return 0;
    }
    if (timeout_ns == UINT64_MAX || start_ns == 0ull) {
        *out_ms = BS_VK_OS_WAIT_INFINITE;
        return 1;
    }
    uint64_t now_ns = bs_vk_os_time_ns();
    uint64_t elapsed_ns = (now_ns >= start_ns) ? (now_ns - start_ns) : 0ull;
    if (elapsed_ns >= timeout_ns) {
        *out_ms = 0u;
        return 0;
    }
    uint64_t rem_ms = ((timeout_ns - elapsed_ns) + 999999ull) / 1000000ull;
    if (rem_ms < 1ull) rem_ms = 1ull;
    if (rem_ms > (uint64_t)(BS_VK_OS_WAIT_INFINITE - 1u)) {
        rem_ms = (uint64_t)(BS_VK_OS_WAIT_INFINITE - 1u);
    }
    *out_ms = (uint32_t)rem_ms;
    return 1;
}

void bs_vk_fe_retire_completed(VkDevice device) {
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (!cli) return;
    bs_vk_client_retire_up_to(cli, bs_vk_client_done_frame(cli));
}

int bs_vk_fe_wait_frame_timeout_ex(VkDevice device, uint64_t target_fn,
                                   uint64_t timeout_ns, uint64_t start_ns, uint32_t *out_flags) {
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(device);
    if (out_flags) *out_flags = 0u;
    if (!cli) return BS_VK_CLI_ERR_INVALID;
    uint32_t wait_ms = 0u;
    if (!bs_vk_fe_remaining_wait_ms(timeout_ns, start_ns, &wait_ms)) return BS_VK_CLI_ERR_FAILED;
    if (wait_ms == BS_VK_OS_WAIT_INFINITE) wait_ms = 30000u;
    int rc = bs_vk_client_wait_frame_ex(cli, target_fn, wait_ms, out_flags);
    bs_vk_client_retire_up_to(cli, bs_vk_client_done_frame(cli));
    return rc;
}
int bs_vk_fe_wait_frame_timeout(VkDevice device, uint64_t target_fn, uint64_t timeout_ns, uint64_t start_ns) { return bs_vk_fe_wait_frame_timeout_ex(device, target_fn, timeout_ns, start_ns, NULL); }

int bs_vk_fe_dev_mem_type_is_host_visible(VkDevice device, uint32_t mem_type) {
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    vk_inst_obj_t *inst = dev ? dev->inst : (vk_inst_obj_t *)bs_vk_wsi_get_shared_inst();
    return vk_mem_type_is_host_visible(inst, mem_type);
}

static void *vk_substate_get_or_init(bs_vk_mutex_t *mtx, void **slots, bs_vk_fe_sub_dtor_fn *dtors,
                                     uint32_t slot, uint32_t max_slots,
                                     bs_vk_fe_sub_ctor_fn ctor, bs_vk_fe_sub_dtor_fn dtor) {
    if (slot >= max_slots) return NULL;
    void *cur = __atomic_load_n(&slots[slot], __ATOMIC_ACQUIRE);
    if (cur || !ctor) return cur;
    bs_vk_mutex_lock(mtx);
    cur = slots[slot];
    if (!cur) {
        cur = ctor();
        if (cur) {
            dtors[slot] = dtor;
            __atomic_store_n(&slots[slot], cur, __ATOMIC_RELEASE);
        }
    }
    bs_vk_mutex_unlock(mtx);
    return cur;
}

void *bs_vk_fe_inst_substate(VkInstance instance, uint32_t slot,
                             bs_vk_fe_sub_ctor_fn ctor, bs_vk_fe_sub_dtor_fn dtor) {
    vk_inst_obj_t *inst = (vk_inst_obj_t *)instance;
    if (!inst) return NULL;
    return vk_substate_get_or_init(&inst->substate_lock, inst->substates, inst->substate_dtors,
                                   slot, BS_VK_FE_INST_SUB_MAX, ctor, dtor);
}

void *bs_vk_fe_dev_substate(VkDevice device, uint32_t slot,
                            bs_vk_fe_sub_ctor_fn ctor, bs_vk_fe_sub_dtor_fn dtor) {
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    if (!dev) return NULL;
    return vk_substate_get_or_init(&dev->substate_lock, dev->substates, dev->substate_dtors,
                                   slot, BS_VK_FE_DEV_SUB_MAX, ctor, dtor);
}

void *bs_vk_fe_dev_inst_substate(VkDevice device, uint32_t slot,
                                 bs_vk_fe_sub_ctor_fn ctor, bs_vk_fe_sub_dtor_fn dtor) {
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    if (!dev || !dev->inst) return NULL;
    return vk_substate_get_or_init(&dev->inst->substate_lock, dev->inst->substates, dev->inst->substate_dtors,
                                   slot, BS_VK_FE_INST_SUB_MAX, ctor, dtor);
}

void bs_vk_fe_dev_render_area_granularity(VkDevice device, VkExtent2D *out_gran) {
    if (!out_gran) return;
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    vk_inst_obj_t *inst = dev ? dev->inst : (vk_inst_obj_t *)bs_vk_wsi_get_shared_inst();
    vk_ans_props_pkt_t caps;
    (void)vk_query_host_caps(inst, &caps);
    const vk_wire_caps_blob_t *blob = vk_get_caps_blob(inst);
    out_gran->width  = blob ? blob->render_area_gran_w : 1u;
    out_gran->height = blob ? blob->render_area_gran_h : 1u;
}

void bs_vk_fe_query_mem_req(VkDevice device, const vk_ask_mem_req_in_t *in, VkMemoryRequirements *out) { vk_query_host_mem_req((vk_dev_obj_t *)device, in, out); }
void bs_vk_fe_query_img_mem_req(VkDevice device, uint32_t img_id, VkMemoryRequirements *out) { vk_query_host_img_mem_req((vk_dev_obj_t *)device, img_id, 0u, out); }
void bs_vk_fe_query_img_mem_req_plane(VkDevice device, uint32_t img_id, uint32_t plane_aspect, VkMemoryRequirements *out) { vk_query_host_img_mem_req((vk_dev_obj_t *)device, img_id, plane_aspect, out); }
void bs_vk_fe_fill_mem_req2_pnext(VkMemoryRequirements2 *req) {
    if (!req) return;
    VkMemoryDedicatedRequirements *ded =
        (VkMemoryDedicatedRequirements *)bs_vk_fe_find_pnext_mut(
            req->pNext, VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS);
    if (ded) {
        ded->prefersDedicatedAllocation  = VK_FALSE;
        ded->requiresDedicatedAllocation = VK_FALSE;
    }
}
void bs_vk_fe_query_subres_layout(VkDevice device, const vk_ask_subres_layout_in_t *in, VkSubresourceLayout *out) { vk_query_host_subres_layout((vk_dev_obj_t *)device, in, out); }
void bs_vk_fe_query_subres_layout_id(VkDevice device, uint32_t img_id, const vk_ask_subres_layout_in_t *in, VkSubresourceLayout *out) { vk_query_host_subres_layout_id((vk_dev_obj_t *)device, img_id, in, out); }
VkDevice bs_vk_fe_queue_dev(VkQueue queue) { return (VkDevice)vk_queue_to_dev(queue); }
int bs_vk_fe_dev_robust_buf(VkDevice device) { const vk_dev_obj_t *d = (const vk_dev_obj_t *)device; return d ? (int)d->robust_buf_enabled : 0; }
VkQueue bs_vk_fe_dev_default_queue(VkDevice device) { vk_dev_obj_t *dev = (vk_dev_obj_t *)device; return dev ? (VkQueue)&dev->queue : VK_NULL_HANDLE; }
uint64_t bs_vk_fe_dev_next_present_n(VkDevice device) { vk_dev_obj_t *dev = (vk_dev_obj_t *)device; return dev ? __atomic_add_fetch(&dev->present_n, 1ull, __ATOMIC_RELAXED) : 0ull; }
uint64_t bs_vk_fe_dev_present_n(VkDevice device) { vk_dev_obj_t *dev = (vk_dev_obj_t *)device; return dev ? dev->present_n : 0ull; }
uint64_t bs_vk_fe_dev_live_retire_epoch(VkDevice device, uint64_t lead) { vk_dev_obj_t *dev = (vk_dev_obj_t *)device; return (dev && dev->inst) ? vk_live_retire_epoch(dev->inst, lead) : lead; }
void bs_vk_fe_sync_drain(VkDevice device) { vk_dev_obj_t *dev = (vk_dev_obj_t *)device; if (dev) vk_sync_drain(dev); }
uint64_t bs_vk_fe_sync_commit_present(VkDevice device, uint32_t in_flight, uint64_t *out_wait_fn) { return vk_ask_sync_commit_ex((vk_dev_obj_t *)device, 0u, in_flight, 0ull, out_wait_fn, NULL); }
int bs_vk_fe_sync_commit_submit(VkDevice device, uint32_t force_advance, uint64_t min_seq, uint64_t *out_wait_fn) { int ok = 0; (void)vk_ask_sync_commit_ex((vk_dev_obj_t *)device, 2u, force_advance, min_seq, out_wait_fn, &ok); return ok; }
uint64_t bs_vk_fe_dev_last_forge_seq(VkDevice device) { vk_dev_obj_t *dev = (vk_dev_obj_t *)device; return (dev && dev->inst && dev->inst->cli) ? bs_vk_client_last_forge_seq(dev->inst->cli) : 0ull; }
void bs_vk_fe_dev_note_forge_seq(VkDevice device, uint64_t seq) { vk_dev_obj_t *dev = (vk_dev_obj_t *)device; if (dev && dev->inst) vk_note_forge_seq(dev->inst, seq); }

void bs_vk_fe_dev_swapchain_config(VkDevice device, const bs_vk_fe_swap_cfg_in_t *in,
                                   bs_vk_fe_swap_cfg_out_t *out) {
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    if (!dev || !in) return;
    dev->swap_w = in->width;
    dev->swap_h = in->height;
    bs_vk_wsi_on_swapchain(dev->inst ? dev->inst->wsi : NULL, in->req_width, in->req_height);
    if (out) {
        out->windowed = (dev->inst && dev->inst->force_headless) ? 0u : 1u;
        out->flags    = (dev->inst && dev->inst->force_readback) ? 1u : 0u;
    }
}

void bs_vk_fe_dev_wsi_nudge(VkDevice device) {
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    if (dev && dev->inst) bs_vk_wsi_nudge(dev->inst->wsi);
}

void bs_vk_fe_dev_wsi_on_present(VkDevice device, uint32_t *out_in_flight) {
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    if (dev && dev->inst) bs_vk_wsi_on_present(dev->inst->wsi);
    if (out_in_flight) *out_in_flight = (dev && dev->inst) ? dev->inst->in_flight : 2u;
}

uint64_t bs_vk_fe_dev_prof_begin(VkDevice device) {
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    if (!dev || !dev->inst ||
        !__builtin_expect(__atomic_load_n(&dev->inst->stats_active, __ATOMIC_RELAXED), 0)) {
        return 0ull;
    }
    return bs_vk_os_time_ns();
}

void bs_vk_fe_dev_prof_end(VkDevice device, uint32_t bucket, uint64_t t_start_ns) {
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    if (!dev || t_start_ns == 0ull || bucket >= BS_VK_FE_PROF_COUNT) return;
    uint64_t now_ns = bs_vk_os_time_ns();
    __atomic_fetch_add(&dev->prof_b_ns[bucket], (now_ns >= t_start_ns) ? (now_ns - t_start_ns) : 0ull, __ATOMIC_RELAXED);
    __atomic_fetch_add(&dev->prof_b_calls[bucket], 1ull, __ATOMIC_RELAXED);
}

uint64_t bs_vk_fe_dev_prof_submit_begin(VkDevice device) { return bs_vk_fe_dev_prof_begin(device); }
void bs_vk_fe_dev_prof_submit_end(VkDevice device, uint64_t t_start_ns) { bs_vk_fe_dev_prof_end(device, BS_VK_FE_PROF_SUBMIT, t_start_ns); }

uint64_t bs_vk_fe_dev_prof_present_begin(VkDevice device, uint64_t pn) {
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    if (!dev || !dev->inst || !dev->inst->stats_enable || pn <= (uint64_t)dev->stats_warmup || dev->stats_count >= VK_STATS_MAX_SAMPLES) return 0ull;
    return bs_vk_os_time_ns();
}

void bs_vk_fe_dev_prof_present_end(VkDevice device, uint64_t t_wait_start_ns, uint64_t t_wait_end_ns, uint64_t fn) {
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    if (!dev || !dev->inst) return;
    if (t_wait_start_ns != 0ull) {
        uint64_t tp1_ns = bs_vk_os_time_ns();
        dev->prof_wait_ns += (t_wait_end_ns >= t_wait_start_ns) ? (t_wait_end_ns - t_wait_start_ns) : 0ull;
        dev->prof_pump_ns += (tp1_ns >= t_wait_end_ns) ? (tp1_ns - t_wait_end_ns) : 0ull;
    }
    if (!__builtin_expect(dev->inst->stats_enable, 0)) return;
    uint64_t now_ns = bs_vk_os_time_ns();
    if (dev->t_first_meas_ns == 0ull && fn >= (uint64_t)dev->stats_warmup) {
        dev->t_first_meas_ns = now_ns; dev->t_prev_ns = now_ns;
        __atomic_store_n(&dev->inst->stats_active, 1u, __ATOMIC_RELEASE);
    } else if (dev->t_first_meas_ns != 0ull && dev->stats_ms && dev->stats_count < VK_STATS_MAX_SAMPLES) {
        double dt_ms = (now_ns >= dev->t_prev_ns) ? ((double)(now_ns - dev->t_prev_ns) / 1e6) : 0.0;
        dev->t_prev_ns = now_ns; dev->t_last_meas_ns = now_ns;
        dev->stats_ms[dev->stats_count++] = dt_ms;
        if (dev->stats_count == VK_STATS_MAX_SAMPLES) __atomic_store_n(&dev->inst->stats_active, 0u, __ATOMIC_RELEASE);
        if ((dev->stats_count % 300u) == 0u || dev->stats_count == VK_STATS_MAX_SAMPLES) vk_dump_stats(dev);
    }
}

uint32_t bs_vk_fe_dev_feat_v14(VkDevice device) {
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    if (!dev || !dev->inst) return 0u;
    return __atomic_load_n(&dev->inst->feat_v14, __ATOMIC_ACQUIRE);
}

void bs_vk_fe_dev_prof_par_encode(VkDevice device, uint32_t outcome, uint16_t reject_op) {
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    if (!dev) return;
    if (outcome != BS_VK_FE_PAR_ENCODED_OK) __atomic_fetch_add(&dev->par_stats.end_cb_total, 1ull, __ATOMIC_RELAXED);
    static const size_t kParOffs[6] = {
        offsetof(bs_vk_fe_par_stats_t, skip_non_onetime), offsetof(bs_vk_fe_par_stats_t, skip_empty),
        offsetof(bs_vk_fe_par_stats_t, eligible),         offsetof(bs_vk_fe_par_stats_t, encoded_ok),
        offsetof(bs_vk_fe_par_stats_t, reject_no_dyn_rp), offsetof(bs_vk_fe_par_stats_t, reject_op_cnt)
    };
    if (outcome < 6u) {
        uint64_t *ctr = (uint64_t *)(void *)((uint8_t *)&dev->par_stats + kParOffs[outcome]);
        __atomic_fetch_add(ctr, 1ull, __ATOMIC_RELAXED);
    }
    if (outcome == BS_VK_FE_PAR_REJECT_OP) {
        uint64_t *h = (reject_op < BS_VK_FE_PAR_OP_HIST_CAP) ? &dev->par_stats.reject_op_hist[reject_op] : &dev->par_stats.reject_op_other;
        __atomic_fetch_add(h, 1ull, __ATOMIC_RELAXED);
    }
}

void bs_vk_fe_dev_get_par_stats(VkDevice device, bs_vk_fe_par_stats_t *out) {
    if (!out) return;
    bs_mem_zero(NULL, out, sizeof(*out));
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    if (!dev) return;
    _Static_assert(sizeof(bs_vk_fe_par_stats_t) % sizeof(uint64_t) == 0u, "par_stats must be u64 array");
    const uint64_t *src = (const uint64_t *)(const void *)&dev->par_stats;
    uint64_t *dst = (uint64_t *)(void *)out;
    for (size_t i = 0u; i < sizeof(bs_vk_fe_par_stats_t) / sizeof(uint64_t); i++) dst[i] = __atomic_load_n(&src[i], __ATOMIC_RELAXED);
}

void bs_vk_fe_nibbler_emit_inst(VkInstance instance, uint32_t code, uint32_t op_id,
                                uint32_t slot, uint32_t gen, uint32_t detail_u) {
    vk_inst_obj_t *inst = (vk_inst_obj_t *)instance;
    if (!inst || !inst->cli) return;
    vk_nibbler_event_pkt_t pkt = { code, op_id, slot, gen, detail_u };
    (void)bs_vk_client_send_pkt(inst->cli, VK_KIND_NIBBLER_EVENT, &pkt, (uint32_t)sizeof(pkt));
}

void bs_vk_fe_nibbler_emit_dev(VkDevice device, uint32_t code, uint32_t op_id,
                               uint32_t slot, uint32_t gen, uint32_t detail_u) {
    vk_dev_obj_t *dev = (vk_dev_obj_t *)device;
    bs_vk_fe_nibbler_emit_inst(dev ? (VkInstance)dev->inst : VK_NULL_HANDLE, code, op_id, slot, gen, detail_u);
}
