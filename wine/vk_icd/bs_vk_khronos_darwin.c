/*
 * Blacksmith/wine/vk_icd/bs_vk_khronos_darwin.c
 * Engine-free macOS ARM64 Khronos Vulkan 1.4 borrowed-transport bridge.
 *
 * Linked strictly with the platform-neutral Vulkan 1.4 frontend + libbs_mem_host.a
 * (ZERO Metal, Core, Forge, Patrons, or Shopkeep Runtime linked) into
 * blacksmith_vk_khronos.bsmith, exporting strictly _bs_vk_khronos_get_factory_v1.
 *
 * Unborrowed vkCreateInstance fails closed (never double-boots Shopkeep/Core).
 * ZERO mutable globals.
 */
#include <vulkan/vulkan.h>

#include "bs_abi_guest_rpc.h"
#include "bs_abi_vk_wire.h"
#include "bs_bellows_mem_ops.h"
#include "bs_shopkeep_ingress.h"
#include "bs_vk_fe_core.h"
#include "bs_vk_ingress_client.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define BS_KHRONOS_EXPORT  __attribute__((visibility("default")))
#define BS_KHRONOS_VK_CH   1u

typedef struct bs_vk_borrowed_ctx {
    bs_vk_borrowed_backend_v1_t b;
} bs_vk_borrowed_ctx_t;

typedef int (*borrowed_op_fn_t)(const bs_vk_borrowed_backend_v1_t *b, void *args);
typedef int (*borrowed_rpc_fn_t)(const bs_vk_borrowed_backend_v1_t *b,
                                 const void *in_buf, uint32_t in_len,
                                 void *out_buf, uint32_t out_cap, uint32_t *out_len);

static int br_rpc_rec_create(const bs_vk_borrowed_backend_v1_t *b,
                             const void *in_buf, uint32_t in_len,
                             void *out_buf, uint32_t out_cap, uint32_t *out_len) {
    (void)in_buf;
    (void)in_len;
    if (!out_buf || out_cap < (uint32_t)sizeof(uint32_t) || !b->rec_create) {
        return BS_INGRESS_ERR_INVALID;
    }
    uint32_t h = b->rec_create(b->ctx);
    if (h == 0u) return BS_INGRESS_ERR_FULL;
    (void)bs_mem_copy(NULL, out_buf, out_cap, &h, sizeof(h));
    if (out_len) *out_len = (uint32_t)sizeof(h);
    return BS_INGRESS_OK;
}

static int br_rpc_rec_destroy(const bs_vk_borrowed_backend_v1_t *b,
                              const void *in_buf, uint32_t in_len,
                              void *out_buf, uint32_t out_cap, uint32_t *out_len) {
    (void)out_buf;
    (void)out_cap;
    (void)out_len;
    if (!in_buf || in_len < (uint32_t)sizeof(uint32_t) || !b->rec_destroy) {
        return BS_INGRESS_ERR_INVALID;
    }
    uint32_t h = 0u;
    (void)bs_mem_copy(NULL, &h, sizeof(h), in_buf, sizeof(h));
    if (h == 0u) return BS_INGRESS_ERR_INVALID;
    b->rec_destroy(b->ctx, h);
    return BS_INGRESS_OK;
}

static int br_rpc_exec_parallel(const bs_vk_borrowed_backend_v1_t *b,
                                const void *in_buf, uint32_t in_len,
                                void *out_buf, uint32_t out_cap, uint32_t *out_len) {
    (void)out_buf;
    (void)out_cap;
    (void)out_len;
    if (!in_buf || in_len < (uint32_t)sizeof(vk_rpc_exec_parallel_in_t) || !b->exec_parallel) {
        return BS_INGRESS_ERR_INVALID;
    }
    vk_rpc_exec_parallel_in_t a;
    (void)bs_mem_copy(NULL, &a, sizeof(a), in_buf, sizeof(a));
    if (!a.cmd_ptr || a.cmd_len == 0u) return BS_INGRESS_ERR_INVALID;
    int rc = b->exec_parallel(b->ctx, a.rec_handle, (const void *)(uintptr_t)a.cmd_ptr, a.cmd_len);
    return (rc == 0) ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static int br_rpc_commit_parallel(const bs_vk_borrowed_backend_v1_t *b,
                                  const void *in_buf, uint32_t in_len,
                                  void *out_buf, uint32_t out_cap, uint32_t *out_len) {
    (void)out_buf;
    (void)out_cap;
    (void)out_len;
    if (!in_buf || in_len < (uint32_t)sizeof(vk_rpc_commit_parallel_in_t) || !b->commit_parallel) {
        return BS_INGRESS_ERR_INVALID;
    }
    vk_rpc_commit_parallel_in_t a;
    (void)bs_mem_copy(NULL, &a, sizeof(a), in_buf, sizeof(a));
    if (a.rec_count == 0u || a.rec_count > VK_RPC_MAX_PAR_RECS) return BS_INGRESS_ERR_INVALID;
    int rc = b->commit_parallel(b->ctx, a.rec_handles, a.rec_count, a.frame_n);
    return (rc == 0) ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static int br_rpc_map_buf_uma(const bs_vk_borrowed_backend_v1_t *b,
                              const void *in_buf, uint32_t in_len,
                              void *out_buf, uint32_t out_cap, uint32_t *out_len) {
    if (!in_buf || in_len < (uint32_t)sizeof(uint32_t) ||
        !out_buf || out_cap < (uint32_t)sizeof(vk_rpc_map_uma_out_t) || !b->map_buf_uma) {
        return BS_INGRESS_ERR_INVALID;
    }
    uint32_t vbuf_id = 0u;
    (void)bs_mem_copy(NULL, &vbuf_id, sizeof(vbuf_id), in_buf, sizeof(vbuf_id));
    uint64_t bsz = 0ull;
    void *p = b->map_buf_uma(b->ctx, vbuf_id, &bsz);
    vk_rpc_map_uma_out_t out = { (uint64_t)(uintptr_t)p, bsz };
    (void)bs_mem_copy(NULL, out_buf, out_cap, &out, sizeof(out));
    if (out_len) *out_len = (uint32_t)sizeof(out);
    return p ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static int br_rpc_map_mem_uma(const bs_vk_borrowed_backend_v1_t *b,
                              const void *in_buf, uint32_t in_len,
                              void *out_buf, uint32_t out_cap, uint32_t *out_len) {
    if (!in_buf || in_len < (uint32_t)sizeof(uint32_t) ||
        !out_buf || out_cap < (uint32_t)sizeof(vk_rpc_map_uma_out_t) || !b->map_mem_uma) {
        return BS_INGRESS_ERR_INVALID;
    }
    uint32_t mem_id = 0u;
    (void)bs_mem_copy(NULL, &mem_id, sizeof(mem_id), in_buf, sizeof(mem_id));
    uint64_t bsz = 0ull;
    void *p = b->map_mem_uma(b->ctx, mem_id, &bsz);
    vk_rpc_map_uma_out_t out = { (uint64_t)(uintptr_t)p, bsz };
    (void)bs_mem_copy(NULL, out_buf, out_cap, &out, sizeof(out));
    if (out_len) *out_len = (uint32_t)sizeof(out);
    return p ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static constexpr uint32_t kBrRpcBase = VK_RPC_OP_REC_CREATE;
static constexpr uint32_t kBrRpcCap  = (VK_RPC_OP_MAP_MEM_UMA - VK_RPC_OP_REC_CREATE) + 1u;

static const borrowed_rpc_fn_t k_borrowed_rpc_ops[6] = {
    [VK_RPC_OP_REC_CREATE      - kBrRpcBase] = br_rpc_rec_create,
    [VK_RPC_OP_REC_DESTROY     - kBrRpcBase] = br_rpc_rec_destroy,
    [VK_RPC_OP_EXEC_PARALLEL   - kBrRpcBase] = br_rpc_exec_parallel,
    [VK_RPC_OP_COMMIT_PARALLEL - kBrRpcBase] = br_rpc_commit_parallel,
    [VK_RPC_OP_MAP_BUF_UMA     - kBrRpcBase] = br_rpc_map_buf_uma,
    [VK_RPC_OP_MAP_MEM_UMA     - kBrRpcBase] = br_rpc_map_mem_uma,
};
_Static_assert(sizeof(k_borrowed_rpc_ops) / sizeof(k_borrowed_rpc_ops[0]) == kBrRpcCap,
               "k_borrowed_rpc_ops size mismatch");

static int br_op_patron_bind(const bs_vk_borrowed_backend_v1_t *b, void *args) {
    (void)b;
    bs_ingress_patron_bind_t *a = (bs_ingress_patron_bind_t *)args;
    if (!a || (strcmp(a->cap_name, VK_RPC_CAP_NAME) != 0 && strcmp(a->cap_name, "vk") != 0)) {
        return BS_INGRESS_ERR_MISSING_CAP;
    }
    a->out_channel_id  = BS_KHRONOS_VK_CH;
    a->out_abi_version = BS_GUEST_RPC_ABI_V1;
    a->out_has_batch   = 0u;
    return BS_INGRESS_OK;
}

static int br_op_patron_call(const bs_vk_borrowed_backend_v1_t *b, void *args) {
    bs_ingress_patron_call_t *a = (bs_ingress_patron_call_t *)args;
    if (!a || a->channel_id != BS_KHRONOS_VK_CH) return BS_INGRESS_ERR_INVALID;
    a->out_len = 0u;
    if (a->sub_op >= VK_KIND_CREATE_SWAPCHAIN && a->sub_op <= VK_KIND_CREATE_RT_PIPE) {
        if (!b->exec_op) return BS_INGRESS_ERR_INVALID;
        uint32_t out_l = 0u;
        int rc = b->exec_op(b->ctx, a->sub_op,
                            (const void *)(uintptr_t)a->in_ptr, a->in_len,
                            (void *)(uintptr_t)a->out_ptr, a->out_cap, &out_l);
        a->out_len = out_l;
        return (rc == 0) ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
    }
    uint32_t idx = a->sub_op - kBrRpcBase;
    if (a->sub_op >= kBrRpcBase && idx < kBrRpcCap && k_borrowed_rpc_ops[idx]) {
        uint32_t out_l = 0u;
        int rc = k_borrowed_rpc_ops[idx](b, (const void *)(uintptr_t)a->in_ptr, a->in_len,
                                         (void *)(uintptr_t)a->out_ptr, a->out_cap, &out_l);
        a->out_len = out_l;
        return rc;
    }
    return BS_INGRESS_ERR_INVALID;
}

static int br_op_core_wait_idle(const bs_vk_borrowed_backend_v1_t *b, void *args) {
    const bs_ingress_wait_idle_t *a = (const bs_ingress_wait_idle_t *)args;
    if (!b->wait_idle) return BS_INGRESS_ERR_INVALID;
    b->wait_idle(b->ctx, a ? a->timeout_ms : 5000u);
    return BS_INGRESS_OK;
}

static int br_op_core_get_uma(const bs_vk_borrowed_backend_v1_t *b, void *args) {
    bs_ingress_uma_info_t *a = (bs_ingress_uma_info_t *)args;
    if (!a || !b->get_uma_pool) return BS_INGRESS_ERR_INVALID;
    uint8_t *base = NULL;
    uint32_t bytes = 0u;
    if (b->get_uma_pool(b->ctx, &base, &bytes) != 0 || !base || bytes < 4u * 1024u * 1024u) {
        return BS_INGRESS_ERR_FAILED;
    }
    a->out_base_ptr  = (uint64_t)(uintptr_t)base;
    a->out_byte_size = bytes;
    return BS_INGRESS_OK;
}

static int br_op_core_done_frame(const bs_vk_borrowed_backend_v1_t *b, void *args) {
    bs_ingress_frame_arg_t *a = (bs_ingress_frame_arg_t *)args;
    if (!a || !b->done_frame) return BS_INGRESS_ERR_INVALID;
    a->frame_n = b->done_frame(b->ctx);
    return BS_INGRESS_OK;
}

static int br_op_core_wait_frame(const bs_vk_borrowed_backend_v1_t *b, void *args) {
    bs_ingress_frame_arg_t *a = (bs_ingress_frame_arg_t *)args;
    if (!a || !b->wait_frame) return BS_INGRESS_ERR_INVALID;
    uint64_t pre_done = b->done_frame ? b->done_frame(b->ctx) : 0ull;
    uint32_t ms = a->timeout_ms ? a->timeout_ms : 5000u;
    int rc = b->wait_frame(b->ctx, a->frame_n, ms);
    uint64_t post_done = b->done_frame ? b->done_frame(b->ctx) : 0ull;
    a->frame_n  = post_done;
    a->reserved = (post_done > pre_done) ? BS_INGRESS_WAIT_FLAG_PROGRESS : 0u;
    return (rc == 0) ? BS_INGRESS_OK : BS_INGRESS_ERR_FAILED;
}

static const borrowed_op_fn_t k_borrowed_ops[BS_INGRESS_OP_PATRON_CALL + 1u] = {
    [BS_INGRESS_OP_CORE_WAIT_IDLE]  = br_op_core_wait_idle,
    [BS_INGRESS_OP_CORE_GET_UMA]    = br_op_core_get_uma,
    [BS_INGRESS_OP_CORE_DONE_FRAME] = br_op_core_done_frame,
    [BS_INGRESS_OP_CORE_WAIT_FRAME] = br_op_core_wait_frame,
    [BS_INGRESS_OP_PATRON_BIND]     = br_op_patron_bind,
    [BS_INGRESS_OP_PATRON_CALL]     = br_op_patron_call,
};

static int borrowed_transport_dispatch(void *ctx, uint32_t op, void *args) {
    const bs_vk_borrowed_ctx_t *bt = (const bs_vk_borrowed_ctx_t *)ctx;
    if (!bt || op >= (uint32_t)(sizeof(k_borrowed_ops) / sizeof(k_borrowed_ops[0]))) {
        return BS_INGRESS_ERR_INVALID;
    }
    borrowed_op_fn_t fn = k_borrowed_ops[op];
    return fn ? fn(&bt->b, args) : BS_INGRESS_ERR_INVALID;
}

static void borrowed_transport_close(void *ctx) {
    if (!ctx) return;
    bs_mem_host_free(NULL, ctx);
}

static const bs_vk_transport_ops_t k_borrowed_transport_ops = {
    NULL,
    borrowed_transport_dispatch,
    borrowed_transport_close,
    borrowed_transport_close
};

/* Fail-closed default transport: unborrowed vkCreateInstance in blacksmith_vk_khronos.bsmith
 * can NEVER double-boot Shopkeep/Core (bs_ingress_rt_create is not even linked). */
static void *fail_closed_open(const bs_vk_client_cfg_t *cfg, uint32_t uma_bytes) {
    (void)cfg;
    (void)uma_bytes;
    return NULL;
}

static int fail_closed_dispatch(void *ctx, uint32_t op, void *args) {
    (void)ctx;
    (void)op;
    (void)args;
    return BS_INGRESS_ERR_INVALID;
}

static void fail_closed_close(void *ctx) {
    (void)ctx;
}

static const bs_vk_transport_ops_t k_fail_closed_ops = {
    fail_closed_open,
    fail_closed_dispatch,
    fail_closed_close,
    fail_closed_close
};

const bs_vk_transport_ops_t *bs_vk_transport_default_ops(void) {
    return &k_fail_closed_ops;
}

static bs_vk_abi_proc_fn_t khronos_get_instance_proc_addr(void *vk_instance, const char *name) {
    return (bs_vk_abi_proc_fn_t)(void *)vkGetInstanceProcAddr((VkInstance)vk_instance, name);
}

typedef struct bs_vk_borrowed_session {
    bs_vk_client_t             *cli;
    bs_vk_borrowed_backend_v1_t b;
} bs_vk_borrowed_session_t;

static int khronos_backend_valid(const bs_vk_borrowed_backend_v1_t *backend) {
    return (backend && backend->size >= (uint32_t)sizeof(*backend) &&
            backend->abi_version == BS_VK_BORROWED_ABI_V1 &&
            backend->get_uma_pool && backend->exec_op) ? 1 : 0;
}

static bs_vk_client_t *khronos_open_client(const bs_vk_borrowed_backend_v1_t *backend) {
    if (!khronos_backend_valid(backend)) return NULL;
    bs_vk_borrowed_ctx_t *bt = (bs_vk_borrowed_ctx_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*bt));
    if (!bt) return NULL;
    bt->b = *backend;
    return bs_vk_client_create_borrowed(bt, &k_borrowed_transport_ops);
}

static void *khronos_create_borrowed_session(const bs_vk_borrowed_backend_v1_t *backend) {
    if (!khronos_backend_valid(backend)) return NULL;
    bs_vk_borrowed_session_t *sess = (bs_vk_borrowed_session_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*sess));
    if (!sess) return NULL;
    sess->b   = *backend;
    sess->cli = khronos_open_client(backend);
    if (!sess->cli) {
        bs_mem_host_free(NULL, sess);
        return NULL;
    }
    return sess;
}

static void khronos_destroy_borrowed_session(void *session) {
    bs_vk_borrowed_session_t *sess = (bs_vk_borrowed_session_t *)session;
    if (!sess) return;
    if (sess->cli) {
        bs_vk_client_destroy(sess->cli);
        sess->cli = NULL;
    }
    bs_mem_host_free(NULL, sess);
}

static int khronos_create_session_instance(void *session,
                                           const void *vk_create_info_or_null,
                                           void **out_vk_instance) {
    bs_vk_borrowed_session_t *sess = (bs_vk_borrowed_session_t *)session;
    if (!sess || !sess->cli || !out_vk_instance) return (int)VK_ERROR_INITIALIZATION_FAILED;
    *out_vk_instance = NULL;
    bs_vk_client_retain(sess->cli);
    int force_headless = (sess->b.is_windowed && sess->b.is_windowed(sess->b.ctx)) ? 0 : 1;
    VkInstance inst = VK_NULL_HANDLE;
    VkResult vr = bs_vk_fe_create_instance_with_client(
        (const VkInstanceCreateInfo *)vk_create_info_or_null, sess->cli, force_headless, &inst);
    if (vr == VK_SUCCESS) *out_vk_instance = (void *)inst;
    return (int)vr;
}

static int khronos_create_borrowed_instance(const bs_vk_borrowed_backend_v1_t *backend,
                                            const void *vk_create_info_or_null,
                                            void **out_vk_instance) {
    if (!khronos_backend_valid(backend) || !out_vk_instance) {
        return (int)VK_ERROR_INITIALIZATION_FAILED;
    }
    *out_vk_instance = NULL;
    bs_vk_client_t *cli = khronos_open_client(backend);
    if (!cli) return (int)VK_ERROR_INITIALIZATION_FAILED;
    int force_headless = (backend->is_windowed && backend->is_windowed(backend->ctx)) ? 0 : 1;
    VkInstance inst = VK_NULL_HANDLE;
    VkResult vr = bs_vk_fe_create_instance_with_client(
        (const VkInstanceCreateInfo *)vk_create_info_or_null, cli, force_headless, &inst);
    if (vr == VK_SUCCESS) *out_vk_instance = (void *)inst;
    return (int)vr;
}

static int khronos_create_host_surface(void *vk_instance, void **out_vk_surface) {
    if (!vk_instance || !out_vk_surface) return (int)VK_ERROR_INITIALIZATION_FAILED;
    *out_vk_surface = NULL;
    VkSurfaceKHR surf = VK_NULL_HANDLE;
    VkResult vr = bs_vk_fe_create_host_surface((VkInstance)vk_instance, &surf);
    if (vr == VK_SUCCESS) *out_vk_surface = (void *)(uintptr_t)surf;
    return (int)vr;
}

BS_KHRONOS_EXPORT const bs_vk_khronos_factory_v1_t *bs_vk_khronos_get_factory_v1(void) {
    static const bs_vk_khronos_factory_v1_t k_factory = {
        (uint32_t)sizeof(bs_vk_khronos_factory_v1_t),
        BS_VK_BORROWED_ABI_V1,
        khronos_get_instance_proc_addr,
        khronos_create_borrowed_instance,
        khronos_create_host_surface,
        khronos_create_borrowed_session,
        khronos_destroy_borrowed_session,
        khronos_create_session_instance
    };
    return &k_factory;
}
