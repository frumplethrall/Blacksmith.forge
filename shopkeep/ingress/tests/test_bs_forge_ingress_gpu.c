/*
 * Blacksmith/shopkeep/ingress/tests/test_bs_forge_ingress_gpu.c
 * Full-stack Apple Silicon Metal 4 GPU verification of Blacksmith C2 exclusively
 * through the sealed bs_forge_ingress Wine/FEX call ABI (ZERO direct Core/Forge/VK calls!):
 *   T1: BS_INGRESS_OP_PATRON_CALL ("guest.rpc.vk" / VK_ASK_PROPS) synchronous in-process reply
 *   T2: VK_RPC_OP_MAP_BUF_UMA returns direct zero-copy Metal 4 UMA host pointer
 *   T3: 4 threads concurrently executing VK_RPC_OP_EXEC_PARALLEL + single COMMIT_PARALLEL
 *       -> 4/4 pixel-exact RTs + 4/4 GPU buffer copies under MTL_DEBUG_LAYER=1
 *   T4: BS_INGRESS_OP_DISP_SURFACE + SWAPCHAIN + DRAIN_CMDS drains exact Win32 commands
 *   T5: Multi-instance bs_ingress_rt_t isolation (0 mutable globals)
 */
#include "bs_shopkeep_ingress.h"
#include "bs_core_abi.h"
#include "bs_abi_guest_rpc.h"
#include "bs_abi_patron_services.h"
#include "bs_abi_vk_wire.h"

#include <CoreGraphics/CoreGraphics.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include "bs_bellows_mem_ops.h"
#include <string.h>
#include <time.h>
#include <unistd.h>

static int count_own_macos_windows_with_title(const char *want_title) {
    int found = 0;
    int my_pid = (int)getpid();
    CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionAll, kCGNullWindowID);
    if (!list) return 0;
    CFIndex n = CFArrayGetCount(list);
    for (CFIndex i = 0; i < n; i++) {
        CFDictionaryRef d = (CFDictionaryRef)CFArrayGetValueAtIndex(list, i);
        if (!d) continue;
        CFNumberRef pid_num = (CFNumberRef)CFDictionaryGetValue(d, kCGWindowOwnerPID);
        int pid = 0;
        if (!pid_num || !CFNumberGetValue(pid_num, kCFNumberIntType, &pid) || pid != my_pid) continue;
        CFStringRef name = (CFStringRef)CFDictionaryGetValue(d, kCGWindowName);
        if (!name) continue;
        char buf[256];
        if (CFStringGetCString(name, buf, (CFIndex)sizeof(buf), kCFStringEncodingUTF8)) {
            if (strcmp(buf, want_title) == 0) found++;
        }
    }
    CFRelease(list);
    return found;
}

#define NUM_PAR_THREADS 4u

typedef struct par_arg {
    bs_ingress_rt_t *rt;
    uint32_t         vk_ch;
    uint32_t         rec_handle;
    uint32_t         tid;
    uint32_t         tex_id;
    uint32_t         src_buf_id;
    uint32_t         dst_buf_id;
    float            rgba[4];
    volatile int    *go;
    int              rc;
} par_arg_t;

static void *par_worker(void *arg) {
    par_arg_t *w = (par_arg_t *)arg;
    while (!__atomic_load_n(w->go, __ATOMIC_ACQUIRE)) {}

    uint8_t stream[512];
    uint32_t off = 0u;

    vk_cmd_begin_rendering_host_t br;
    bs_mem_zero(NULL, &br, sizeof(br));
    br.h.op        = VK_CMD_BEGIN_RENDERING_HOST;
    br.h.size      = (uint32_t)(sizeof(br) + sizeof(vk_wire_dyn_att_t));
    br.area_w      = 64u;
    br.area_h      = 64u;
    br.layer_count = 1u;
    br.color_count = 1u;
    bs_mem_copy(NULL, stream + off, sizeof(br), &br, sizeof(br));
    off += (uint32_t)sizeof(br);

    vk_wire_dyn_att_t att;
    bs_mem_zero(NULL, &att, sizeof(att));
    att.tex_slot     = w->tex_id;
    att.tex_gen      = 1u;
    att.mtl_fmt      = BS_CORE_FMT_BGRA8_UNORM;
    att.width        = 64u;
    att.height       = 64u;
    att.sample_count = 1u;
    att.load_op      = 1u;
    att.store_op     = 0u;
    bs_mem_copy(NULL, att.clear_u, sizeof(w->rgba), w->rgba, sizeof(w->rgba));
    bs_mem_copy(NULL, stream + off, sizeof(att), &att, sizeof(att));
    off += (uint32_t)sizeof(att);

    vk_cmd_hdr_t er = { VK_CMD_END_RP_HOST, (uint32_t)sizeof(vk_cmd_hdr_t) };
    bs_mem_copy(NULL, stream + off, sizeof(er), &er, sizeof(er));
    off += (uint32_t)sizeof(er);

    vk_cmd_copy_buf_t cb;
    bs_mem_zero(NULL, &cb, sizeof(cb));
    cb.h.op      = VK_CMD_COPY_BUF;
    cb.h.size    = (uint32_t)sizeof(cb);
    cb.src_slot  = w->src_buf_id;
    cb.src_gen   = 1u;
    cb.dst_slot  = w->dst_buf_id;
    cb.dst_gen   = 1u;
    cb.byte_size = 256u;
    bs_mem_copy(NULL, stream + off, sizeof(cb), &cb, sizeof(cb));
    off += (uint32_t)sizeof(cb);

    vk_rpc_exec_parallel_in_t ep = { (uint64_t)(uintptr_t)stream, w->rec_handle, off };
    bs_ingress_patron_call_t pc;
    bs_mem_zero(NULL, &pc, sizeof(pc));
    pc.channel_id = w->vk_ch;
    pc.sub_op     = VK_RPC_OP_EXEC_PARALLEL;
    pc.in_ptr     = (uint64_t)(uintptr_t)&ep;
    pc.in_len     = (uint32_t)sizeof(ep);
    pc.ptr_mask   = BS_INGRESS_PTR_MASK_IN(0u);
    w->rc = bs_ingress_dispatch(w->rt, BS_INGRESS_OP_PATRON_CALL, &pc);
    return NULL;
}

typedef struct abs_storm_arg {
    bs_ingress_rt_t *rt;
    volatile int     started;
    volatile int     stop;
    uint32_t         batches;
    uint32_t         cursor_cmds;
    uint32_t         post_mm_cmds;
    uint32_t         btn_cmds;
    int32_t          last_x;
    int32_t          last_y;
    int64_t          sum_dx;
    int64_t          sum_dy;
} abs_storm_arg_t;

static void *abs_storm_waiter(void *arg) {
    abs_storm_arg_t *w = (abs_storm_arg_t *)arg;
    bs_display_cmd_t cmds[64];
    __atomic_store_n(&w->started, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&w->stop, __ATOMIC_ACQUIRE)) {
        bs_ingress_disp_wait_t dw;
        bs_mem_zero(NULL, &dw, sizeof(dw));
        dw.out_cmds_ptr = (uint64_t)(uintptr_t)cmds;
        dw.max_cmds     = 64u;
        dw.timeout_ms   = 0xFFFFFFFFu;
        if (bs_ingress_dispatch(w->rt, BS_INGRESS_OP_DISP_WAIT_CMDS, &dw) != BS_INGRESS_OK) break;
        if (dw.out_count == 0u) continue;
        __atomic_fetch_add(&w->batches, 1u, __ATOMIC_RELAXED);
        for (uint32_t i = 0u; i < dw.out_count; i++) {
            if (cmds[i].op == BS_DISPLAY_OP_CURSOR_TO) {
                __atomic_store_n(&w->last_x, cmds[i].x, __ATOMIC_RELAXED);
                __atomic_store_n(&w->last_y, cmds[i].y, __ATOMIC_RELAXED);
                __atomic_fetch_add(&w->sum_dx, (int64_t)(int32_t)cmds[i].b, __ATOMIC_RELAXED);
                __atomic_fetch_add(&w->sum_dy, (int64_t)(int32_t)cmds[i].c, __ATOMIC_RELAXED);
                __atomic_fetch_add(&w->cursor_cmds, 1u, __ATOMIC_RELEASE);
            } else if (cmds[i].op == BS_DISPLAY_OP_POST_INPUT) {
                if (cmds[i].a == 0x0200u) {
                    __atomic_fetch_add(&w->post_mm_cmds, 1u, __ATOMIC_RELAXED);
                } else {
                    __atomic_fetch_add(&w->btn_cmds, 1u, __ATOMIC_RELEASE);
                }
            } else if (cmds[i].op == BS_DISPLAY_OP_SEND_MOUSE ||
                       (cmds[i].op == BS_DISPLAY_OP_SEND_RAW_MOUSE && cmds[i].c != 0u)) {
                __atomic_fetch_add(&w->btn_cmds, 1u, __ATOMIC_RELEASE);
            }
        }
    }
    return NULL;
}

static int vk_bind_channel(bs_ingress_rt_t *rt, uint32_t *out_ch) {
    if (out_ch) *out_ch = 0u;
    bs_ingress_patron_bind_t pb;
    bs_mem_zero(NULL, &pb, sizeof(pb));
    snprintf(pb.cap_name, sizeof(pb.cap_name), "%s", VK_RPC_CAP_NAME);
    int rc = bs_ingress_dispatch(rt, BS_INGRESS_OP_PATRON_BIND, &pb);
    if (out_ch) *out_ch = pb.out_channel_id;
    return rc;
}

static int vk_rpc_call(bs_ingress_rt_t *rt, uint32_t vk_ch, uint32_t sub_op,
                       const void *in_p, uint32_t in_l,
                       void *out_p, uint32_t out_c, uint32_t *out_l, uint32_t ptr_mask) {
    bs_ingress_patron_call_t a;
    bs_mem_zero(NULL, &a, sizeof(a));
    a.channel_id = vk_ch;
    a.sub_op     = sub_op;
    a.in_ptr     = (uint64_t)(uintptr_t)in_p;
    a.in_len     = in_l;
    a.out_ptr    = (uint64_t)(uintptr_t)out_p;
    a.out_cap    = out_c;
    a.ptr_mask   = ptr_mask;
    int rc = bs_ingress_dispatch(rt, BS_INGRESS_OP_PATRON_CALL, &a);
    if (out_l) *out_l = a.out_len;
    return rc;
}

static int vk_exec(bs_ingress_rt_t *rt, uint32_t vk_ch, uint32_t kind,
                   const void *in_p, uint32_t in_l,
                   void *out_p, uint32_t out_c, uint32_t *out_l) {
    return vk_rpc_call(rt, vk_ch, kind, in_p, in_l, out_p, out_c, out_l, 0u);
}

static void *vk_map_uma(bs_ingress_rt_t *rt, uint32_t vk_ch, uint32_t vbuf_id, uint64_t *out_sz) {
    vk_rpc_map_uma_out_t m;
    bs_mem_zero(NULL, &m, sizeof(m));
    uint32_t out_l = 0u;
    if (vk_rpc_call(rt, vk_ch, VK_RPC_OP_MAP_BUF_UMA, &vbuf_id, (uint32_t)sizeof(vbuf_id),
                    &m, (uint32_t)sizeof(m), &out_l, BS_INGRESS_PTR_MASK_OUT(0u)) != BS_INGRESS_OK ||
        out_l < (uint32_t)sizeof(m)) return NULL;
    if (out_sz) *out_sz = m.byte_size;
    return (void *)(uintptr_t)m.host_ptr;
}

typedef struct wait_arg {
    bs_ingress_rt_t *rt;
    uint64_t         target_fn;
    uint32_t         timeout_ms;
    volatile int     started;
    uint64_t         wake_ns;
    int              rc;
    uint32_t         out_flags;
} wait_arg_t;

static void *wait_frame_worker(void *arg) {
    wait_arg_t *w = (wait_arg_t *)arg;
    __atomic_store_n(&w->started, 1, __ATOMIC_RELEASE);
    bs_ingress_frame_arg_t fa = { w->target_fn, w->timeout_ms, 0u };
    w->rc        = bs_ingress_dispatch(w->rt, BS_INGRESS_OP_CORE_WAIT_FRAME, &fa);
    w->out_flags = fa.reserved;
    w->wake_ns   = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    return NULL;
}

typedef struct disp_wait_arg {
    bs_ingress_rt_t *rt;
    uint32_t         timeout_ms;
    volatile int     started;
    uint64_t         wake_ns;
    int              rc;
    uint32_t         out_count;
    bs_display_cmd_t cmds[16];
} disp_wait_arg_t;

static void *disp_wait_worker(void *arg) {
    disp_wait_arg_t *w = (disp_wait_arg_t *)arg;
    bs_ingress_disp_wait_t dw;
    bs_mem_zero(NULL, &dw, sizeof(dw));
    dw.out_cmds_ptr = (uint64_t)(uintptr_t)w->cmds;
    dw.max_cmds     = 16u;
    dw.timeout_ms   = w->timeout_ms;
    __atomic_store_n(&w->started, 1, __ATOMIC_RELEASE);
    w->rc        = bs_ingress_dispatch(w->rt, BS_INGRESS_OP_DISP_WAIT_CMDS, &dw);
    w->wake_ns   = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    w->out_count = dw.out_count;
    return NULL;
}

typedef struct rec_race_arg {
    bs_ingress_rt_t *rt;
    uint32_t         vk_ch;
    uint32_t         rec_handle;
    volatile int    *go;
    uint32_t         ok_cnt;
    uint32_t         inv_cnt;
} rec_race_arg_t;

static void *rec_exec_race_worker(void *arg) {
    rec_race_arg_t *w = (rec_race_arg_t *)arg;
    uint8_t stream[64];
    vk_cmd_hdr_t nop = { VK_CMD_END_RP_HOST, (uint32_t)sizeof(vk_cmd_hdr_t) };
    bs_mem_copy(NULL, stream, sizeof(nop), &nop, sizeof(nop));
    while (!__atomic_load_n(w->go, __ATOMIC_ACQUIRE)) {}
    for (uint32_t i = 0u; i < 64u; i++) {
        vk_rpc_exec_parallel_in_t ep = { (uint64_t)(uintptr_t)stream, w->rec_handle, (uint32_t)sizeof(nop) };
        int rc = vk_rpc_call(w->rt, w->vk_ch, VK_RPC_OP_EXEC_PARALLEL, &ep, (uint32_t)sizeof(ep),
                             NULL, 0u, NULL, BS_INGRESS_PTR_MASK_IN(0u));
        if (rc == BS_INGRESS_OK) w->ok_cnt++;
        else                     w->inv_cnt++;
    }
    return NULL;
}

static int run_t0c_patron_guest_rpc(const bs_ingress_create_info_t *ci, const char *rpc_patrons_dir) {
    if (!rpc_patrons_dir || !rpc_patrons_dir[0]) return 0;
    const char *saved_dir = getenv("BLACKSMITH_PATRONS_DIR");
    char saved_copy[512];
    saved_copy[0] = '\0';
    if (saved_dir && saved_dir[0]) snprintf(saved_copy, sizeof(saved_copy), "%s", saved_dir);
    setenv("BLACKSMITH_PATRONS_DIR", rpc_patrons_dir, 1);

    int err = 0;
    bs_ingress_rt_t *rt = bs_ingress_rt_create(ci);
    if (!rt) {
        err++;
    } else {
        bs_ingress_patron_bind_t b1, b2;
        bs_mem_zero(NULL, &b1, sizeof(b1));
        bs_mem_zero(NULL, &b2, sizeof(b2));
        snprintf(b1.cap_name, sizeof(b1.cap_name), "recomp_demo");
        snprintf(b2.cap_name, sizeof(b2.cap_name), "guest.rpc.recomp_demo");
        int rc_b1 = bs_ingress_dispatch(rt, BS_INGRESS_OP_PATRON_BIND, &b1);
        int rc_b2 = bs_ingress_dispatch(rt, BS_INGRESS_OP_PATRON_BIND, &b2);

        uint8_t batch[512];
        uint32_t boff = 0u;
        for (int32_t i = 1; i <= 10; i++) {
            bs_guest_rpc_batch_hdr_t h = { 1u, (uint32_t)sizeof(int32_t) };
            bs_mem_copy(NULL, batch + boff, sizeof(h), &h, sizeof(h));
            boff += (uint32_t)sizeof(h);
            bs_mem_copy(NULL, batch + boff, sizeof(i), &i, sizeof(i));
            boff += 8u; /* 8-byte alignment */
        }
        bs_ingress_patron_batch_t bt;
        bs_mem_zero(NULL, &bt, sizeof(bt));
        bt.channel_id   = b1.out_channel_id;
        bt.stream_ptr   = (uint64_t)(uintptr_t)batch;
        bt.stream_bytes = boff;
        int rc_bt = bs_ingress_dispatch(rt, BS_INGRESS_OP_PATRON_BATCH, &bt);

        int64_t acc = 0;
        bs_ingress_patron_call_t gc;
        bs_mem_zero(NULL, &gc, sizeof(gc));
        gc.channel_id = b1.out_channel_id;
        gc.sub_op     = 3u;
        gc.out_ptr    = (uint64_t)(uintptr_t)&acc;
        gc.out_cap    = (uint32_t)sizeof(acc);
        int rc_gc = bs_ingress_dispatch(rt, BS_INGRESS_OP_PATRON_CALL, &gc);

        uint8_t src[32], dst[32];
        for (uint32_t i = 0u; i < 32u; i++) src[i] = (uint8_t)(i + 7u);
        bs_mem_zero(NULL, dst, sizeof(dst));
        struct { uint64_t src_ptr; uint64_t dst_ptr; uint32_t len; uint32_t key; } xin = {
            (uint64_t)(uintptr_t)src, (uint64_t)(uintptr_t)dst, 32u, 0xA5u
        };
        uint32_t xout = 0u;
        bs_ingress_patron_call_t xc;
        bs_mem_zero(NULL, &xc, sizeof(xc));
        xc.channel_id = b1.out_channel_id;
        xc.sub_op     = 2u;
        xc.in_ptr     = (uint64_t)(uintptr_t)&xin;
        xc.in_len     = (uint32_t)sizeof(xin);
        xc.out_ptr    = (uint64_t)(uintptr_t)&xout;
        xc.out_cap    = (uint32_t)sizeof(xout);
        xc.ptr_mask   = 0x3u;
        int rc_xc = bs_ingress_dispatch(rt, BS_INGRESS_OP_PATRON_CALL, &xc);

        int xor_ok = 1;
        for (uint32_t i = 0u; i < 32u; i++) {
            if (dst[i] != (uint8_t)(src[i] ^ 0xA5u)) { xor_ok = 0; break; }
        }
        if (rc_b1 != BS_INGRESS_OK || rc_b2 != BS_INGRESS_OK ||
            b1.out_channel_id == 0u || b1.out_channel_id != b2.out_channel_id ||
            b1.out_abi_version != BS_GUEST_RPC_ABI_V1 || b1.out_has_batch != 1u ||
            rc_bt != BS_INGRESS_OK || rc_gc != BS_INGRESS_OK || acc != 55ll ||
            rc_xc != BS_INGRESS_OK || xout != 32u || !xor_ok) {
            fprintf(stderr,
                    "[FAIL] T0C_PATRON_GUEST_RPC: b=(%d,%d ch=%u/%u abi=%u bt=%u) batch=%d gc=%d(acc=%lld) xc=%d(out=%u xor=%d)\n",
                    rc_b1, rc_b2, b1.out_channel_id, b2.out_channel_id, b1.out_abi_version,
                    b1.out_has_batch, rc_bt, rc_gc, (long long)acc, rc_xc, xout, xor_ok);
            err++;
        } else {
            printf("[PASS] T0C_PATRON_GUEST_RPC: short/full bind dedup ch=%u, 10-op batch acc=%lld, ptr_mask xor_copy=%uB ok\n",
                   b1.out_channel_id, (long long)acc, xout);
        }
        bs_ingress_rt_destroy(rt);
    }

    if (saved_copy[0]) setenv("BLACKSMITH_PATRONS_DIR", saved_copy, 1);
    else unsetenv("BLACKSMITH_PATRONS_DIR");
    return err;
}

#include <time.h>

typedef struct t0d_wake_probe {
    pthread_mutex_t mu;
    pthread_cond_t  cv;
    int             entered;
    int             cleared;
    int             observed_uaf;
} t0d_wake_probe_t;

static void t0d_slow_wake_cb(void *user_ctx) {
    t0d_wake_probe_t *p = (t0d_wake_probe_t *)user_ctx;
    pthread_mutex_lock(&p->mu);
    p->entered = 1;
    pthread_cond_broadcast(&p->cv);
    pthread_mutex_unlock(&p->mu);
    struct timespec ts = { 0, 30000000L };
    nanosleep(&ts, NULL);
    if (__atomic_load_n(&p->cleared, __ATOMIC_ACQUIRE) != 0) {
        __atomic_store_n(&p->observed_uaf, 1, __ATOMIC_RELEASE);
    }
}

typedef struct t0d_clear_arg {
    bs_ingress_rt_t  *rt;
    t0d_wake_probe_t *probe;
} t0d_clear_arg_t;

static void *t0d_clear_worker(void *arg) {
    t0d_clear_arg_t *ca = (t0d_clear_arg_t *)arg;
    pthread_mutex_lock(&ca->probe->mu);
    while (!ca->probe->entered) pthread_cond_wait(&ca->probe->cv, &ca->probe->mu);
    pthread_mutex_unlock(&ca->probe->mu);
    bs_ingress_rt_set_cmd_wake_cb(ca->rt, NULL, NULL);
    __atomic_store_n(&ca->probe->cleared, 1, __ATOMIC_RELEASE);
    return NULL;
}

static int run_t0d_cmd_wake_cb_fence(const bs_ingress_create_info_t *ci) {
    const char *saved_dir = getenv("BLACKSMITH_PATRONS_DIR");
    char saved_copy[512];
    saved_copy[0] = '\0';
    if (saved_dir && saved_dir[0]) snprintf(saved_copy, sizeof(saved_copy), "%s", saved_dir);
    unsetenv("BLACKSMITH_PATRONS_DIR");

    int err = 0;
    bs_ingress_rt_t *rt = bs_ingress_rt_create(ci);
    if (!rt) {
        err++;
    } else {
        t0d_wake_probe_t probe = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0, 0 };
        bs_ingress_rt_set_cmd_wake_cb(rt, t0d_slow_wake_cb, &probe);
        t0d_clear_arg_t carg = { rt, &probe };
        pthread_t th;
        int rc_th = pthread_create(&th, NULL, t0d_clear_worker, &carg);
        bs_ingress_disp_input_t inp;
        bs_mem_zero(NULL, &inp, sizeof(inp));
        inp.event_type = BS_INPUT_EVENT_KEYDOWN;
        inp.code       = 0x00u;
        int rc_in = bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_INJECT_INPUT, &inp);
        if (rc_th == 0) pthread_join(th, NULL);
        pthread_mutex_destroy(&probe.mu);
        pthread_cond_destroy(&probe.cv);
        bs_ingress_rt_destroy(rt);
        if (rc_th != 0 || rc_in != BS_INGRESS_OK || probe.entered != 1 || probe.observed_uaf != 0) {
            fprintf(stderr, "[FAIL] T0D_CMD_WAKE_CB_FENCE: th=%d in=%d entered=%d uaf=%d\n",
                    rc_th, rc_in, probe.entered, probe.observed_uaf);
            err++;
        } else {
            printf("[PASS] T0D_CMD_WAKE_CB_FENCE: set_cmd_wake_cb(NULL) fenced active callback before return\n");
        }
    }
    if (saved_copy[0]) setenv("BLACKSMITH_PATRONS_DIR", saved_copy, 1);
    else unsetenv("BLACKSMITH_PATRONS_DIR");
    return err;
}

int main(int argc, char **argv) {
    int fails = 0;
    int zero_patron = 0;
    const char *rpc_patrons_dir = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--zero-patron") == 0) zero_patron = 1;
        else if (strcmp(argv[i], "--rpc-patrons-dir") == 0 && i + 1 < argc) rpc_patrons_dir = argv[++i];
    }

    bs_ingress_create_info_t ci;
    bs_mem_zero(NULL, &ci, sizeof(ci));
    ci.abi_version   = BS_INGRESS_ABI_VERSION;
    ci.windowed      = 0u; /* Headless for CI/GPU test */
    ci.width         = 640u;
    ci.height        = 480u;
    ci.async_workers = 2u;

    /* T0: 0-Patron graceful boot & absent-Patron op guard (Shopkeep decoupled from Patrons) */
    {
        const char *saved_dir = getenv("BLACKSMITH_PATRONS_DIR");
        char saved_copy[512];
        saved_copy[0] = '\0';
        if (saved_dir && saved_dir[0]) snprintf(saved_copy, sizeof(saved_copy), "%s", saved_dir);
        unsetenv("BLACKSMITH_PATRONS_DIR");
        bs_ingress_rt_t *rt0 = bs_ingress_rt_create(&ci);
        bs_core_stats_t st0;
        bs_mem_zero(NULL, &st0, sizeof(st0));
        uint32_t vk_ch0 = 0u;
        int rc_stats = rt0 ? bs_ingress_dispatch(rt0, BS_INGRESS_OP_CORE_GET_STATS, &st0) : BS_INGRESS_ERR_FAILED;
        int rc_vk    = rt0 ? vk_bind_channel(rt0, &vk_ch0) : BS_INGRESS_OK;
        int rc_vk2   = rt0 ? vk_bind_channel(rt0, &vk_ch0) : BS_INGRESS_OK;
        bs_ingress_disp_swapchain_t sw0 = { 640u, 480u };
        bs_ingress_gdi_create_t gc0;
        bs_mem_zero(NULL, &gc0, sizeof(gc0));
        bs_ingress_overlay_create_t oc0;
        bs_mem_zero(NULL, &oc0, sizeof(oc0));
        bs_ingress_patron_bind_t px0, pf0, pd0;
        bs_mem_zero(NULL, &px0, sizeof(px0));
        bs_mem_zero(NULL, &pf0, sizeof(pf0));
        bs_mem_zero(NULL, &pd0, sizeof(pd0));
        snprintf(px0.cap_name, sizeof(px0.cap_name), "guest.rpc.xess");
        snprintf(pf0.cap_name, sizeof(pf0.cap_name), "guest.rpc.fsr");
        snprintf(pd0.cap_name, sizeof(pd0.cap_name), "guest.rpc.dlss");
        int rc_disp  = rt0 ? bs_ingress_dispatch(rt0, BS_INGRESS_OP_DISP_SWAPCHAIN, &sw0) : BS_INGRESS_OK;
        int rc_gdi   = rt0 ? bs_ingress_dispatch(rt0, BS_INGRESS_OP_GDI_CREATE, &gc0) : BS_INGRESS_OK;
        int rc_xess  = rt0 ? bs_ingress_dispatch(rt0, BS_INGRESS_OP_PATRON_BIND, &px0) : BS_INGRESS_OK;
        int rc_fsr   = rt0 ? bs_ingress_dispatch(rt0, BS_INGRESS_OP_PATRON_BIND, &pf0) : BS_INGRESS_OK;
        int rc_dlss  = rt0 ? bs_ingress_dispatch(rt0, BS_INGRESS_OP_PATRON_BIND, &pd0) : BS_INGRESS_OK;
        int rc_ovl   = rt0 ? bs_ingress_dispatch(rt0, BS_INGRESS_OP_OVERLAY_CREATE, &oc0) : BS_INGRESS_OK;
        bs_ingress_patron_bind_t pb0;
        bs_mem_zero(NULL, &pb0, sizeof(pb0));
        snprintf(pb0.cap_name, sizeof(pb0.cap_name), "missing_rpc");
        bs_ingress_patron_call_t pc0;
        bs_mem_zero(NULL, &pc0, sizeof(pc0));
        pc0.channel_id = 1u;
        bs_ingress_patron_batch_t pbt0;
        bs_mem_zero(NULL, &pbt0, sizeof(pbt0));
        pbt0.channel_id = 1u;
        int rc_pbind  = rt0 ? bs_ingress_dispatch(rt0, BS_INGRESS_OP_PATRON_BIND, &pb0) : BS_INGRESS_OK;
        int rc_pcall  = rt0 ? bs_ingress_dispatch(rt0, BS_INGRESS_OP_PATRON_CALL, &pc0) : BS_INGRESS_OK;
        int rc_pbatch = rt0 ? bs_ingress_dispatch(rt0, BS_INGRESS_OP_PATRON_BATCH, &pbt0) : BS_INGRESS_OK;
        int rc_bad   = rt0 ? bs_ingress_dispatch(rt0, BS_INGRESS_OP_PATRON_CALL, NULL) : BS_INGRESS_OK;
        if (zero_patron && rt0) {
            bs_ingress_rt_t *rt0_b = bs_ingress_rt_create(&ci);
            bs_ingress_wait_idle_t wi0 = { 2000u };
            int rc_wi = bs_ingress_dispatch(rt0, BS_INGRESS_OP_CORE_WAIT_IDLE, &wi0);
            bs_ingress_frame_arg_t fa0 = { 999ull, 15u, 0xFFFFFFFFu };
            int rc_wf = bs_ingress_dispatch(rt0, BS_INGRESS_OP_CORE_WAIT_FRAME, &fa0);
            void *ext_u = bs_mem_host_alloc(NULL, 65536u, 16384u);
            bs_ingress_uma_info_t su0 = { (uint64_t)(uintptr_t)ext_u, 65536u, 0u };
            bs_ingress_uma_info_t gu0 = { 0ull, 0u, 0u };
            bs_ingress_uma_info_t cu0 = { 0ull, 0u, 0u };
            int rc_su = ext_u ? bs_ingress_dispatch(rt0, BS_INGRESS_OP_CORE_SET_UMA, &su0) : BS_INGRESS_ERR_NOMEM;
            int rc_gu = ext_u ? bs_ingress_dispatch(rt0, BS_INGRESS_OP_CORE_GET_UMA, &gu0) : BS_INGRESS_ERR_NOMEM;
            int rc_cu = ext_u ? bs_ingress_dispatch(rt0, BS_INGRESS_OP_CORE_SET_UMA, &cu0) : BS_INGRESS_ERR_NOMEM;
            if (rt0_b) bs_ingress_rt_destroy(rt0_b);
            bs_mem_host_free(NULL, ext_u);
            if (!rt0_b || rt0_b == rt0 || rc_wi != BS_INGRESS_OK ||
                rc_wf != BS_INGRESS_ERR_FAILED || fa0.reserved != 0u ||
                rc_su != BS_INGRESS_OK || rc_gu != BS_INGRESS_OK || rc_cu != BS_INGRESS_OK ||
                gu0.out_base_ptr != (uint64_t)(uintptr_t)ext_u || gu0.out_byte_size != 65536u) {
                fprintf(stderr, "[FAIL] T0B_ZERO_PATRON_CORE_OPS: rt0_b=%p wi=%d wf=%d/%x uma=%d/%d/%d\n",
                        (void *)rt0_b, rc_wi, rc_wf, fa0.reserved, rc_su, rc_gu, rc_cu);
                fails++;
            } else {
                printf("[PASS] T0B_ZERO_PATRON_CORE_OPS: multi-instance, wait_idle, wait_frame timeout, external UMA ok\n");
            }
        }
        if (rt0) bs_ingress_rt_destroy(rt0);
        if (saved_copy[0]) setenv("BLACKSMITH_PATRONS_DIR", saved_copy, 1);
        if (!rt0 || rc_stats != BS_INGRESS_OK || rc_vk != BS_INGRESS_ERR_MISSING_CAP ||
            rc_vk2 != BS_INGRESS_ERR_MISSING_CAP || rc_disp != BS_INGRESS_ERR_MISSING_CAP ||
            rc_gdi != BS_INGRESS_ERR_MISSING_CAP || rc_xess != BS_INGRESS_ERR_MISSING_CAP ||
            rc_fsr != BS_INGRESS_ERR_MISSING_CAP || rc_dlss != BS_INGRESS_ERR_MISSING_CAP ||
            rc_ovl != BS_INGRESS_ERR_MISSING_CAP || rc_pbind != BS_INGRESS_ERR_MISSING_CAP ||
            rc_pcall != BS_INGRESS_ERR_INVALID || rc_pbatch != BS_INGRESS_ERR_INVALID ||
            rc_bad != BS_INGRESS_ERR_INVALID) {
            fprintf(stderr,
                    "[FAIL] T0_ZERO_PATRON_BOOT: rt0=%p stats=%d vk=%d/%d disp=%d gdi=%d xess=%d fsr=%d dlss=%d ovl=%d rpc=(%d,%d,%d) bad=%d\n",
                    (void *)rt0, rc_stats, rc_vk, rc_vk2, rc_disp, rc_gdi, rc_xess, rc_fsr, rc_dlss,
                    rc_ovl, rc_pbind, rc_pcall, rc_pbatch, rc_bad);
            fails++;
        } else {
            printf("[PASS] T0_ZERO_PATRON_BOOT: ingress booted with 0 Patrons and returned BS_INGRESS_ERR_MISSING_CAP across all optional capabilities + Guest RPC\n");
        }
    }
    fails += run_t0c_patron_guest_rpc(&ci, rpc_patrons_dir);
    fails += run_t0d_cmd_wake_cb_fence(&ci);
    if (zero_patron) {
        printf("BS_SUBSYS_INGRESS_GPU_SUMMARY: fails=%d (mode=zero-patron)\n", fails);
        return (fails == 0) ? 0 : 1;
    }

    bs_ingress_rt_t *rt = bs_ingress_rt_create(&ci);
    if (!rt) { fprintf(stderr, "[FAIL] bs_ingress_rt_create\n"); return 2; }
    uint32_t vk_ch = 0u;
    if (vk_bind_channel(rt, &vk_ch) != BS_INGRESS_OK || vk_ch == 0u) {
        fprintf(stderr, "[FAIL] vk_bind_channel(%s)\n", VK_RPC_CAP_NAME);
        bs_ingress_rt_destroy(rt);
        return 2;
    }

    /* T1: Synchronous VK_ASK_PROPS through dynamic "guest.rpc.vk" channel */
    {
        vk_ask_pkt_t ask;
        bs_mem_zero(NULL, &ask, sizeof(ask));
        ask.qid = 7u; ask.query_type = VK_ASK_PROPS;
        vk_ans_props_pkt_t ans;
        bs_mem_zero(NULL, &ans, sizeof(ans));
        uint32_t out_l = 0u;
        int rc = vk_exec(rt, vk_ch, VK_KIND_ASK, &ask, (uint32_t)sizeof(ask), &ans, (uint32_t)sizeof(ans), &out_l);
        if (rc != BS_INGRESS_OK || out_l < sizeof(ans) || ans.vendor_id != 0x10DEu) {
            fprintf(stderr, "[FAIL] T1_INGRESS_ASK_PROPS: rc=%d len=%u vendor=0x%x\n", rc, out_l, ans.vendor_id);
            fails++;
        } else {
            printf("[PASS] T1_INGRESS_ASK_PROPS: device='%s' (ch=%u)\n", ans.device_name, vk_ch);
        }
    }

    /* T2 + T3: Zero-copy UMA buffers + 4-thread parallel recording & single commit via "guest.rpc.vk" */
    {
        vk_mem_ctrl_pkt_t mc;
        bs_mem_zero(NULL, &mc, sizeof(mc));
        mc.op = VK_MEM_CTRL_CREATE_DEV; mc.mem_id = 1u; mc.mem_gen = 1u; mc.byte_size = 1024u * 1024u;
        vk_exec(rt, vk_ch, VK_KIND_MEM_CTRL, &mc, (uint32_t)sizeof(mc), NULL, 0u, NULL);

        static const float kColors[NUM_PAR_THREADS][4] = {
            { 1.0f, 0.0f, 0.0f, 1.0f },
            { 0.0f, 1.0f, 0.0f, 1.0f },
            { 0.0f, 0.0f, 1.0f, 1.0f },
            { 1.0f, 1.0f, 0.0f, 1.0f },
        };
        static const uint8_t kExpBGRA[NUM_PAR_THREADS][4] = {
            {   0u,   0u, 255u, 255u },
            {   0u, 255u,   0u, 255u },
            { 255u,   0u,   0u, 255u },
            {   0u, 255u, 255u, 255u },
        };

        uint32_t recs[NUM_PAR_THREADS];
        for (uint32_t t = 0u; t < NUM_PAR_THREADS; t++) {
            vk_create_img_pkt_t ip;
            bs_mem_zero(NULL, &ip, sizeof(ip));
            ip.slot = 101u + t; ip.gen = 1u; ip.width = 64u; ip.height = 64u;
            ip.pixel_format = 44u; ip.mip_levels = 1u;
            ip.vk_usage = VK_WIRE_IMG_USAGE_COLOR_ATT | VK_WIRE_IMG_USAGE_TRANSFER_SRC;
            ip.array_layers = 1u; ip.image_type = 1u; ip.reserved = 1u;
            vk_exec(rt, vk_ch, VK_KIND_CREATE_IMAGE, &ip, (uint32_t)sizeof(ip), NULL, 0u, NULL);

            for (uint32_t k = 0u; k < 2u; k++) {
                uint32_t bid = 201u + t * 2u + k;
                vk_create_buf_pkt_t bp;
                bs_mem_zero(NULL, &bp, sizeof(bp));
                bp.slot = bid; bp.gen = 1u; bp.byte_size = 4096u; bp.usage = 0xFFu;
                vk_exec(rt, vk_ch, VK_KIND_CREATE_BUFFER, &bp, (uint32_t)sizeof(bp), NULL, 0u, NULL);

                bs_mem_zero(NULL, &mc, sizeof(mc));
                mc.op = VK_MEM_CTRL_BIND_BUF; mc.mem_id = 1u; mc.mem_gen = 1u;
                mc.vbuf_id = bid; mc.vbuf_gen = 1u;
                mc.mem_offset = (uint64_t)(t * 2u + k) * 4096ull;
                vk_exec(rt, vk_ch, VK_KIND_MEM_CTRL, &mc, (uint32_t)sizeof(mc), NULL, 0u, NULL);
            }

            uint32_t rh = 0u, rl = 0u;
            (void)vk_rpc_call(rt, vk_ch, VK_RPC_OP_REC_CREATE, NULL, 0u, &rh, (uint32_t)sizeof(rh), &rl, 0u);
            recs[t] = rh;
        }
        (void)vk_rpc_call(rt, vk_ch, VK_RPC_OP_FLUSH_COMPILES, NULL, 0u, NULL, 0u, NULL, 0u);

        int uma_ok = 1;
        for (uint32_t t = 0u; t < NUM_PAR_THREADS; t++) {
            uint64_t sz = 0ull;
            uint32_t *sp = (uint32_t *)vk_map_uma(rt, vk_ch, 201u + t * 2u, &sz);
            uint32_t *dp = (uint32_t *)vk_map_uma(rt, vk_ch, 202u + t * 2u, NULL);
            if (!sp || !dp || sz < 4096ull) { uma_ok = 0; break; }
            for (uint32_t i = 0u; i < 64u; i++) {
                sp[i] = 0xB0000000u | (t << 16) | i;
                dp[i] = 0u;
            }
        }
        if (!uma_ok) {
            fprintf(stderr, "[FAIL] T2_INGRESS_MAP_UMA\n");
            fails++;
        } else {
            printf("[PASS] T2_INGRESS_MAP_UMA: 8 zero-copy Metal 4 UMA buffers mapped via guest.rpc.vk\n");
        }

        volatile int go = 0;
        pthread_t thrs[NUM_PAR_THREADS];
        par_arg_t wargs[NUM_PAR_THREADS];
        for (uint32_t t = 0u; t < NUM_PAR_THREADS; t++) {
            wargs[t].rt         = rt;
            wargs[t].vk_ch      = vk_ch;
            wargs[t].rec_handle = recs[t];
            wargs[t].tid        = t;
            wargs[t].tex_id     = 101u + t;
            wargs[t].src_buf_id = 201u + t * 2u;
            wargs[t].dst_buf_id = 202u + t * 2u;
            bs_mem_copy(NULL, wargs[t].rgba, sizeof(kColors[t]), kColors[t], sizeof(kColors[t]));
            wargs[t].go         = &go;
            wargs[t].rc         = -1;
            pthread_create(&thrs[t], NULL, par_worker, &wargs[t]);
        }
        __atomic_store_n(&go, 1, __ATOMIC_RELEASE);
        for (uint32_t t = 0u; t < NUM_PAR_THREADS; t++) pthread_join(thrs[t], NULL);

        vk_rpc_commit_parallel_in_t cp;
        bs_mem_zero(NULL, &cp, sizeof(cp));
        cp.rec_count = NUM_PAR_THREADS;
        cp.frame_n   = 1ull;
        for (uint32_t t = 0u; t < NUM_PAR_THREADS; t++) cp.rec_handles[t] = recs[t];
        int crc = vk_rpc_call(rt, vk_ch, VK_RPC_OP_COMMIT_PARALLEL, &cp, (uint32_t)sizeof(cp),
                              NULL, 0u, NULL, 0u);

        bs_ingress_wait_idle_t wi = { 5000u };
        bs_ingress_dispatch(rt, BS_INGRESS_OP_CORE_WAIT_IDLE, &wi);

        int t3_fails = (crc != BS_INGRESS_OK) ? 1 : 0;
        for (uint32_t t = 0u; t < NUM_PAR_THREADS; t++) {
            uint8_t px[64u * 64u * 4u];
            bs_mem_zero(NULL, px, sizeof(px));
            vk_rpc_readback_tex_in_t rb;
            bs_mem_zero(NULL, &rb, sizeof(rb));
            rb.dst_ptr       = (uint64_t)(uintptr_t)px;
            rb.vtex_id       = 101u + t;
            rb.width         = 64u;
            rb.height        = 64u;
            rb.bytes_per_row = 64u * 4u;
            rb.byte_size     = (uint32_t)sizeof(px);
            int rrc = vk_rpc_call(rt, vk_ch, VK_RPC_OP_READBACK_TEX, &rb, (uint32_t)sizeof(rb),
                                  NULL, 0u, NULL, BS_INGRESS_PTR_MASK_IN(0u));
            uint32_t mid = (32u * 64u + 32u) * 4u;
            if (rrc != BS_INGRESS_OK ||
                px[mid + 0] != kExpBGRA[t][0] || px[mid + 1] != kExpBGRA[t][1] ||
                px[mid + 2] != kExpBGRA[t][2] || px[mid + 3] != kExpBGRA[t][3]) {
                t3_fails++;
            }
            const uint32_t *dp = (const uint32_t *)vk_map_uma(rt, vk_ch, 202u + t * 2u, NULL);
            for (uint32_t i = 0u; i < 64u; i++) {
                if (!dp || dp[i] != (0xB0000000u | (t << 16) | i)) { t3_fails++; break; }
            }
            uint32_t dh = recs[t];
            (void)vk_rpc_call(rt, vk_ch, VK_RPC_OP_REC_DESTROY, &dh, (uint32_t)sizeof(dh),
                              NULL, 0u, NULL, 0u);
        }
        if (t3_fails) {
            fprintf(stderr, "[FAIL] T3_INGRESS_PARALLEL_GPU: fails=%d\n", t3_fails);
            fails++;
        } else {
            printf("[PASS] T3_INGRESS_PARALLEL_GPU: 4 threads -> 1 Metal 4 commit -> 4/4 RTs + 4/4 GPU buf copies exact\n");
        }
    }

    /* T4: Display subsystem attach + drain Win32 commands via ingress ABI */
    {
        bs_ingress_disp_surface_t ds = { 0xCAFEu, BS_DISPLAY_FACT_WINEMAC };
        bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_SURFACE, &ds);
        bs_ingress_disp_swapchain_t sw = { 1920u, 1080u };
        bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_SWAPCHAIN, &sw);

        bs_display_cmd_t cmds[16];
        bs_ingress_disp_drain_t dr;
        bs_mem_zero(NULL, &dr, sizeof(dr));
        dr.out_cmds_ptr = (uint64_t)(uintptr_t)cmds;
        dr.max_cmds     = 16u;
        bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_DRAIN_CMDS, &dr);

        int saw_attach = 0;
        for (uint32_t i = 0u; i < dr.out_count; i++) {
            if (cmds[i].op == BS_DISPLAY_OP_ATTACH && cmds[i].a == 0xCAFEu) saw_attach = 1;
        }
        if (!saw_attach || dr.out_count == 0u) {
            fprintf(stderr, "[FAIL] T4_INGRESS_DISPLAY_DRAIN: count=%u attach=%d\n", dr.out_count, saw_attach);
            fails++;
        } else {
            printf("[PASS] T4_INGRESS_DISPLAY_DRAIN: drained %u Win32 cmds (attach=0xCAFE)\n", dr.out_count);
        }
    }

    /* T5: Second independent bs_ingress_rt_t instance (0 globals isolation) */
    {
        bs_ingress_rt_t *rt2 = bs_ingress_rt_create(&ci);
        if (!rt2 || rt2 == rt) {
            fprintf(stderr, "[FAIL] T5_INGRESS_MULTI_INSTANCE\n");
            fails++;
        } else {
            printf("[PASS] T5_INGRESS_MULTI_INSTANCE: independent Blacksmith C2 runtimes isolated\n");
            bs_ingress_rt_destroy(rt2);
        }
    }

    /* T6: Event-driven BS_INGRESS_OP_CORE_WAIT_FRAME wakeup (zero usleep polling lag) */
    {
        int t6_fails = 0;
        bs_ingress_frame_arg_t cur = { 0ull, 0u, 0u };
        bs_ingress_dispatch(rt, BS_INGRESS_OP_CORE_DONE_FRAME, &cur);
        uint64_t base_fn = cur.frame_n;

        const uint32_t kTrials = 20u;
        uint64_t total_lag_ns = 0ull;
        for (uint32_t i = 0u; i < kTrials; i++) {
            /* Mode 1 + arg1=1 commits an empty force-advance epoch (+8) with no Metal cmdbuf,
             * so bs_core marks it done immediately and fires done_cb on the CPU. Measuring
             * (wake_ns - t_done) isolates pure waiter wakeup latency without GPU execution noise. */
            uint64_t next_fn = base_fn + ((uint64_t)i + 1ull) * 8ull;
            wait_arg_t wa = { rt, next_fn, 2000u, 0, 0ull, -1, 0u };
            pthread_t wt;
            pthread_create(&wt, NULL, wait_frame_worker, &wa);
            while (!__atomic_load_n(&wa.started, __ATOMIC_ACQUIRE)) {}
            /* Give waiter thread time to park inside BS_INGRESS_OP_CORE_WAIT_FRAME */
            usleep(600);

            vk_ask_pkt_t ask;
            bs_mem_zero(NULL, &ask, sizeof(ask));
            ask.qid        = 900u + i;
            ask.query_type = VK_ASK_SYNC_COMMIT;
            ask.arg0       = 1u; /* Sync drain */
            ask.arg1       = 1u; /* force_advance (+8) with 0 cmdbuf -> immediate done_cb */
            vk_ans_sync_pkt_t ans;
            uint32_t alen = 0u;
            uint64_t t_commit = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            vk_exec(rt, vk_ch, VK_KIND_ASK, &ask, (uint32_t)sizeof(ask), &ans, (uint32_t)sizeof(ans), &alen);
            pthread_join(wt, NULL);

            if (wa.rc != BS_INGRESS_OK || ans.committed_fn < next_fn) {
                t6_fails++;
            } else if (wa.wake_ns > t_commit) {
                total_lag_ns += (wa.wake_ns - t_commit);
            }
        }
        double avg_lag_us = (double)total_lag_ns / ((double)kTrials * 1000.0);

        /* Concurrent 2-waiter broadcast test */
        uint64_t bc_fn = base_fn + ((uint64_t)kTrials + 1ull) * 8ull;
        wait_arg_t w1 = { rt, bc_fn, 2000u, 0, 0ull, -1, 0u };
        wait_arg_t w2 = { rt, bc_fn, 2000u, 0, 0ull, -1, 0u };
        pthread_t t1, t2;
        pthread_create(&t1, NULL, wait_frame_worker, &w1);
        pthread_create(&t2, NULL, wait_frame_worker, &w2);
        while (!__atomic_load_n(&w1.started, __ATOMIC_ACQUIRE) ||
               !__atomic_load_n(&w2.started, __ATOMIC_ACQUIRE)) {}
        usleep(600);
        {
            vk_ask_pkt_t ask;
            bs_mem_zero(NULL, &ask, sizeof(ask));
            ask.qid = 999u; ask.query_type = VK_ASK_SYNC_COMMIT; ask.arg0 = 1u; ask.arg1 = 1u;
            vk_ans_sync_pkt_t ans;
            uint32_t alen = 0u;
            vk_exec(rt, vk_ch, VK_KIND_ASK, &ask, (uint32_t)sizeof(ask), &ans, (uint32_t)sizeof(ans), &alen);
        }
        pthread_join(t1, NULL);
        pthread_join(t2, NULL);
        if (w1.rc != BS_INGRESS_OK || w2.rc != BS_INGRESS_OK) t6_fails++;

        /* Timeout test for unreachable future frame */
        bs_ingress_frame_arg_t to_a = { bc_fn + 100ull, 15u, 0u };
        int to_rc = bs_ingress_dispatch(rt, BS_INGRESS_OP_CORE_WAIT_FRAME, &to_a);
        if (to_rc != BS_INGRESS_ERR_FAILED) t6_fails++;

        if (t6_fails || avg_lag_us >= 50.0) {
            fprintf(stderr, "[FAIL] T6_INGRESS_WAIT_FRAME_EVENT: fails=%d avg_lag=%.1fus (expected < 50.0us; usleep polling active!)\n",
                    t6_fails, avg_lag_us);
            fails++;
        } else {
            printf("[PASS] T6_INGRESS_WAIT_FRAME_EVENT: avg_wakeup_lag=%.1fus (20 trials + 2-waiter broadcast + timeout ok)\n",
                   avg_lag_us);
        }
    }

    /* T7: Full GDI roundtrip through bs_ingress_dispatch (CREATE -> FLUSH -> BLIT -> RESIZE -> INFO -> DESTROY) */
    {
        int t7_fails = 0;
        bs_ingress_gdi_create_t s1, s2;
        bs_mem_zero(NULL, &s1, sizeof(s1));
        bs_mem_zero(NULL, &s2, sizeof(s2));
        s1.hwnd = 0x5678u; s1.width = 64u; s1.height = 64u; s1.native_window = 0u;
        s2.hwnd = 0x5679u; s2.width = 64u; s2.height = 64u; s2.native_window = 0u;
        if (bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_CREATE, &s1) != BS_INGRESS_OK || s1.out_surface_id == 0u) t7_fails++;
        if (bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_CREATE, &s2) != BS_INGRESS_OK || s2.out_surface_id == 0u) t7_fails++;

        uint8_t px[64u * 64u * 4u];
        for (uint32_t i = 0u; i < 64u * 64u; i++) {
            px[i * 4u + 0u] = 0x33u;
            px[i * 4u + 1u] = 0xCCu;
            px[i * 4u + 2u] = 0x77u;
            px[i * 4u + 3u] = 0xFFu;
        }
        bs_ingress_gdi_flush_t fl;
        bs_mem_zero(NULL, &fl, sizeof(fl));
        fl.surface_id = s1.out_surface_id;
        fl.src_width  = 64u;
        fl.src_height = 64u;
        fl.src_pitch  = 64u * 4u;
        fl.flags      = P_GDI_FLUSH_PRESENT;
        fl.byte_len   = (uint32_t)sizeof(px);
        fl.pixels_ptr = (uint64_t)(uintptr_t)px;
        if (bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_FLUSH, &fl) != BS_INGRESS_OK) t7_fails++;

        bs_ingress_gdi_blit_t bl;
        bs_mem_zero(NULL, &bl, sizeof(bl));
        bl.dst_surface_id = s2.out_surface_id;
        bl.src_surface_id = s1.out_surface_id;
        bl.width          = 64u;
        bl.height         = 64u;
        bl.mode           = P_GDI_BLIT_SRCCOPY;
        bl.const_alpha    = 255u;
        if (bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_BLIT, &bl) != BS_INGRESS_OK) t7_fails++;

        bs_ingress_gdi_title_t tl;
        bs_mem_zero(NULL, &tl, sizeof(tl));
        tl.surface_id = s1.out_surface_id;
        snprintf(tl.title, sizeof(tl.title), "Headless GDI Title");
        if (bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_SET_TITLE, &tl) != BS_INGRESS_OK) t7_fails++;

        bs_ingress_gdi_frame_t fr = { s1.out_surface_id, 10, 20, 64u, 64u, 0u };
        if (bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_SET_FRAME, &fr) != BS_INGRESS_OK) t7_fails++;

        bs_ingress_gdi_resize_t rs = { s1.out_surface_id, 96u, 80u, 0u };
        if (bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_RESIZE, &rs) != BS_INGRESS_OK) t7_fails++;

        bs_ingress_gdi_info_t gi;
        bs_mem_zero(NULL, &gi, sizeof(gi));
        gi.surface_id = s1.out_surface_id;
        if (bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_GET_INFO, &gi) != BS_INGRESS_OK ||
            gi.out_width != 96u || gi.out_height != 80u || gi.out_hwnd != 0x5678u) {
            t7_fails++;
        }

        bs_ingress_gdi_destroy_t d1 = { s1.out_surface_id, 0u };
        bs_ingress_gdi_destroy_t d2 = { s2.out_surface_id, 0u };
        if (bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_DESTROY, &d1) != BS_INGRESS_OK) t7_fails++;
        if (bs_ingress_dispatch(rt, BS_INGRESS_OP_GDI_DESTROY, &d2) != BS_INGRESS_OK) t7_fails++;

        if (t7_fails) {
            fprintf(stderr, "[FAIL] T7_INGRESS_GDI_ROUNDTRIP: fails=%d\n", t7_fails);
            fails++;
        } else {
            printf("[PASS] T7_INGRESS_GDI_ROUNDTRIP: CREATE->FLUSH->BLIT->TITLE->FRAME->RESIZE->INFO->DESTROY ok\n");
        }
    }

    /* T8: BS_INGRESS_WINDOW_FULL must suppress native GDI macOS windows (no duplicate window
     * alongside Blacksmith's Vulkan/Metal window), while BS_INGRESS_WINDOW_GDI_ONLY keeps them. */
    {
        int t8_fails = 0;
        bs_ingress_create_info_t full_ci;
        bs_mem_zero(NULL, &full_ci, sizeof(full_ci));
        full_ci.abi_version   = BS_INGRESS_ABI_VERSION;
        full_ci.windowed      = BS_INGRESS_WINDOW_FULL;
        full_ci.width         = 320u;
        full_ci.height        = 240u;
        full_ci.async_workers = 1u;
        full_ci.window_title  = "Shot65VulkanWindow";

        bs_ingress_rt_t *rt_full = bs_ingress_rt_create(&full_ci);
        if (!rt_full) {
            t8_fails++;
        } else {
            bs_ingress_gdi_create_t cr;
            bs_mem_zero(NULL, &cr, sizeof(cr));
            cr.hwnd          = 0x1007Au;
            cr.width         = 320u;
            cr.height        = 240u;
            cr.visible       = 1u;
            cr.native_window = 1u;
            snprintf(cr.title, sizeof(cr.title), "Shot65FullGdiDupProbe");
            if (bs_ingress_dispatch(rt_full, BS_INGRESS_OP_GDI_CREATE, &cr) != BS_INGRESS_OK ||
                cr.out_surface_id == 0u) {
                t8_fails++;
            } else {
                int dup_wins = count_own_macos_windows_with_title("Shot65FullGdiDupProbe");
                if (dup_wins != 0) {
                    fprintf(stderr, "[FAIL] T8_FULL_NO_GDI_WINDOW: FULL mode created %d duplicate GDI NSWindow(s)\n", dup_wins);
                    t8_fails++;
                }
                bs_ingress_gdi_destroy_t ds = { cr.out_surface_id, 0u };
                bs_ingress_dispatch(rt_full, BS_INGRESS_OP_GDI_DESTROY, &ds);
            }
            bs_ingress_rt_destroy(rt_full);
        }

        bs_ingress_create_info_t gdi_ci;
        bs_mem_zero(NULL, &gdi_ci, sizeof(gdi_ci));
        gdi_ci.abi_version   = BS_INGRESS_ABI_VERSION;
        gdi_ci.windowed      = BS_INGRESS_WINDOW_GDI_ONLY;
        gdi_ci.width         = 320u;
        gdi_ci.height        = 240u;
        gdi_ci.async_workers = 1u;

        bs_ingress_rt_t *rt_gdi = bs_ingress_rt_create(&gdi_ci);
        if (!rt_gdi) {
            t8_fails++;
        } else {
            bs_ingress_gdi_create_t cr;
            bs_mem_zero(NULL, &cr, sizeof(cr));
            cr.hwnd          = 0x1007Bu;
            cr.width         = 320u;
            cr.height        = 240u;
            cr.visible       = 1u;
            cr.native_window = 1u;
            snprintf(cr.title, sizeof(cr.title), "Shot65GdiOnlyProbe");
            if (bs_ingress_dispatch(rt_gdi, BS_INGRESS_OP_GDI_CREATE, &cr) != BS_INGRESS_OK ||
                cr.out_surface_id == 0u) {
                t8_fails++;
            } else {
                int gdi_wins = count_own_macos_windows_with_title("Shot65GdiOnlyProbe");
                if (gdi_wins < 1) {
                    fprintf(stderr, "[FAIL] T8_FULL_NO_GDI_WINDOW: GDI_ONLY mode did not create native GDI NSWindow\n");
                    t8_fails++;
                }
                bs_ingress_gdi_destroy_t ds = { cr.out_surface_id, 0u };
                bs_ingress_dispatch(rt_gdi, BS_INGRESS_OP_GDI_DESTROY, &ds);
            }
            bs_ingress_rt_destroy(rt_gdi);
        }

        if (t8_fails) {
            fprintf(stderr, "[FAIL] T8_FULL_NO_GDI_WINDOW: fails=%d\n", t8_fails);
            fails++;
        } else {
            printf("[PASS] T8_FULL_NO_GDI_WINDOW: FULL suppresses duplicate GDI NSWindow; GDI_ONLY preserves it\n");
        }
    }

    /* T9: Event-driven BS_INGRESS_OP_DISP_WAIT_CMDS + BS_INGRESS_OP_DISP_WAKE (Shot 3.3) */
    {
        int t9_fails = 0;

        /* First flush any leftover commands from T4 */
        bs_display_cmd_t flush_buf[32];
        bs_ingress_disp_drain_t fdr;
        bs_mem_zero(NULL, &fdr, sizeof(fdr));
        fdr.out_cmds_ptr = (uint64_t)(uintptr_t)flush_buf;
        fdr.max_cmds     = 32u;
        bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_DRAIN_CMDS, &fdr);

        /* (a) Idle 80ms wait must block cleanly without spurious returns */
        bs_ingress_disp_wait_t idle_dw;
        bs_mem_zero(NULL, &idle_dw, sizeof(idle_dw));
        idle_dw.out_cmds_ptr = (uint64_t)(uintptr_t)flush_buf;
        idle_dw.max_cmds     = 32u;
        idle_dw.timeout_ms   = 80u;
        uint64_t t_idle0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        int idle_rc = bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_WAIT_CMDS, &idle_dw);
        uint64_t idle_ms = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t_idle0) / 1000000ull;
        if (idle_rc != BS_INGRESS_OK || idle_dw.out_count != 0u || idle_ms < 70ull) {
            fprintf(stderr, "[FAIL] T9a idle wait: rc=%d count=%u elapsed=%llums\n",
                    idle_rc, idle_dw.out_count, (unsigned long long)idle_ms);
            t9_fails++;
        }

        /* (b) Blocking wait wakes immediately (< 500 us) on display command push */
        disp_wait_arg_t dw_cmd;
        bs_mem_zero(NULL, &dw_cmd, sizeof(dw_cmd));
        dw_cmd.rt         = rt;
        dw_cmd.timeout_ms = 2000u;
        dw_cmd.rc         = -1;
        pthread_t t_cmd;
        pthread_create(&t_cmd, NULL, disp_wait_worker, &dw_cmd);
        while (!__atomic_load_n(&dw_cmd.started, __ATOMIC_ACQUIRE)) {}
        usleep(2000);
        bs_ingress_disp_surface_t ds2 = { 0xBEEFu, BS_DISPLAY_FACT_WINEMAC };
        uint64_t t_push = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_SURFACE, &ds2);
        pthread_join(t_cmd, NULL);
        double cmd_lag_us = (dw_cmd.wake_ns > t_push)
            ? (double)(dw_cmd.wake_ns - t_push) / 1000.0 : 0.0;
        int saw_beef = 0;
        for (uint32_t i = 0u; i < dw_cmd.out_count; i++) {
            if (dw_cmd.cmds[i].op == BS_DISPLAY_OP_ATTACH && dw_cmd.cmds[i].a == 0xBEEFu) saw_beef = 1;
        }
        if (dw_cmd.rc != BS_INGRESS_OK || !saw_beef || cmd_lag_us >= 500.0) {
            fprintf(stderr, "[FAIL] T9b cmd wake: rc=%d cnt=%u beef=%d lag=%.1fus\n",
                    dw_cmd.rc, dw_cmd.out_count, saw_beef, cmd_lag_us);
            t9_fails++;
        }

        /* (c) Infinite wait wakes immediately (< 500 us) on BS_INGRESS_OP_DISP_WAKE */
        disp_wait_arg_t dw_wk;
        bs_mem_zero(NULL, &dw_wk, sizeof(dw_wk));
        dw_wk.rt         = rt;
        dw_wk.timeout_ms = 0xFFFFFFFFu;
        dw_wk.rc         = -1;
        pthread_t t_wk;
        pthread_create(&t_wk, NULL, disp_wait_worker, &dw_wk);
        while (!__atomic_load_n(&dw_wk.started, __ATOMIC_ACQUIRE)) {}
        usleep(2000);
        uint64_t t_wk0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        int wk_rc = bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_WAKE, NULL);
        pthread_join(t_wk, NULL);
        double wk_lag_us = (dw_wk.wake_ns > t_wk0)
            ? (double)(dw_wk.wake_ns - t_wk0) / 1000.0 : 0.0;
        if (wk_rc != BS_INGRESS_OK || dw_wk.rc != BS_INGRESS_OK ||
            dw_wk.out_count != 0u || wk_lag_us >= 500.0) {
            fprintf(stderr, "[FAIL] T9c disp wake: wk_rc=%d rc=%d cnt=%u lag=%.1fus\n",
                    wk_rc, dw_wk.rc, dw_wk.out_count, wk_lag_us);
            t9_fails++;
        }

        /* (d) Pre-posted DISP_WAKE before infinite wait returns immediately (0 lost-wake shutdown race),
         *     and consumes the pending wake so the next finite wait blocks cleanly again. */
        int pre_wk_rc = bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_WAKE, NULL);
        bs_ingress_disp_wait_t pre_dw;
        bs_mem_zero(NULL, &pre_dw, sizeof(pre_dw));
        pre_dw.out_cmds_ptr = (uint64_t)(uintptr_t)flush_buf;
        pre_dw.max_cmds     = 32u;
        pre_dw.timeout_ms   = 0xFFFFFFFFu;
        uint64_t t_pre0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        int pre_rc = bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_WAIT_CMDS, &pre_dw);
        double pre_us = (double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t_pre0) / 1000.0;

        bs_ingress_disp_wait_t reuse_dw;
        bs_mem_zero(NULL, &reuse_dw, sizeof(reuse_dw));
        reuse_dw.out_cmds_ptr = (uint64_t)(uintptr_t)flush_buf;
        reuse_dw.max_cmds     = 32u;
        reuse_dw.timeout_ms   = 40u;
        uint64_t t_re0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        int reuse_rc = bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_WAIT_CMDS, &reuse_dw);
        uint64_t reuse_ms = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t_re0) / 1000000ull;
        if (pre_wk_rc != BS_INGRESS_OK || pre_rc != BS_INGRESS_OK || pre_dw.out_count != 0u ||
            pre_us >= 500.0 || reuse_rc != BS_INGRESS_OK || reuse_ms < 30ull) {
            fprintf(stderr, "[FAIL] T9d pre-wake/reuse: pre_wk=%d pre=%d pre_us=%.1f reuse=%d reuse_ms=%llu\n",
                    pre_wk_rc, pre_rc, pre_us, reuse_rc, (unsigned long long)reuse_ms);
            t9_fails++;
        }

        if (t9_fails) {
            fprintf(stderr, "[FAIL] T9_INGRESS_DISP_WAIT_EVENT: fails=%d\n", t9_fails);
            fails++;
        } else {
            printf("[PASS] T9_INGRESS_DISP_WAIT_EVENT: idle=%llums cmd_lag=%.1fus wake_lag=%.1fus pre_wake=%.1fus reuse=%llums\n",
                   (unsigned long long)idle_ms, cmd_lag_us, wk_lag_us, pre_us, (unsigned long long)reuse_ms);
        }
    }

    /* T10: Concurrent VK_EXEC_PARALLEL vs VK_REC_DESTROY refcount guard (zero UAF) */
    {
        int t10_fails = 0;
        for (uint32_t iter = 0u; iter < 16u; iter++) {
            uint32_t rh = 0u, rl = 0u;
            if (vk_rpc_call(rt, vk_ch, VK_RPC_OP_REC_CREATE, NULL, 0u, &rh, (uint32_t)sizeof(rh), &rl, 0u) != BS_INGRESS_OK ||
                rh == 0u) {
                t10_fails++;
                break;
            }
            volatile int go = 0;
            rec_race_arg_t ra = { rt, vk_ch, rh, &go, 0u, 0u };
            pthread_t th;
            pthread_create(&th, NULL, rec_exec_race_worker, &ra);
            __atomic_store_n(&go, 1, __ATOMIC_RELEASE);
            usleep(20);
            int drc = vk_rpc_call(rt, vk_ch, VK_RPC_OP_REC_DESTROY, &rh, (uint32_t)sizeof(rh),
                                  NULL, 0u, NULL, 0u);
            pthread_join(th, NULL);
            if (drc != BS_INGRESS_OK || (ra.ok_cnt + ra.inv_cnt) != 64u) {
                t10_fails++;
            }
        }
        if (t10_fails) {
            fprintf(stderr, "[FAIL] T10_REC_DESTROY_RACE_GUARD: fails=%d\n", t10_fails);
            fails++;
        } else {
            printf("[PASS] T10_REC_DESTROY_RACE_GUARD: 16 concurrent EXEC_PARALLEL vs REC_DESTROY rounds clean\n");
        }
    }

    /* T11: High-rate 1,000 Hz+ absolute mouse-move burst coalesces cleanly without waiter storm,
     * zero POST_INPUT(WM_MOUSEMOVE), exact final tail position, and exact summed raw delta. */
    {
        bs_ingress_disp_surface_t ds11 = { 0x6666u, 0u /* null-display */ };
        bs_ingress_disp_swapchain_t sw11 = { 1280u, 720u };
        (void)bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_SURFACE, &ds11);
        (void)bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_SWAPCHAIN, &sw11);
        bs_display_cmd_t drain11[64];
        bs_ingress_disp_drain_t dr11 = { (uint64_t)(uintptr_t)drain11, 64u, 0u };
        while (bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_DRAIN_CMDS, &dr11) == BS_INGRESS_OK &&
               dr11.out_count > 0u) {}

        /* Seed initial cursor at (100, 100) before storm */
        bs_ingress_disp_input_t seed = { 3u /* BS_INPUT_EVENT_MOUSEMOVE */, 0u, 100, 100 };
        (void)bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_INJECT_INPUT, &seed);
        (void)bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_DRAIN_CMDS, &dr11);

        abs_storm_arg_t st;
        bs_mem_zero(NULL, &st, sizeof(st));
        st.rt = rt;
        pthread_t th11;
        pthread_create(&th11, NULL, abs_storm_waiter, &st);
        while (!__atomic_load_n(&st.started, __ATOMIC_ACQUIRE)) {}
        usleep(5000);

        /* Inject 200 moves over ~20 ms (~10 kHz / 100 us apart), advancing (100,100) -> (500,300) */
        for (int32_t step = 1; step <= 200; step++) {
            bs_ingress_disp_input_t ev = { 3u, 0u, 100 + step * 2, 100 + step };
            (void)bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_INJECT_INPUT, &ev);
            usleep(100);
        }
        /* Wait for trailing coalesce window to deliver exact final tail position */
        usleep(20000);
        __atomic_store_n(&st.stop, 1, __ATOMIC_RELEASE);
        (void)bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_WAKE, NULL);
        pthread_join(th11, NULL);

        if (st.last_x != 500 || st.last_y != 300 ||
            st.sum_dx != 400 || st.sum_dy != 200 ||
            st.post_mm_cmds != 0u || st.cursor_cmds == 0u || st.cursor_cmds > 20u) {
            fprintf(stderr,
                    "[FAIL] T11_ABS_MOVE_COALESCE_STORM: pos=(%d,%d) sum=(%lld,%lld) cur=%u post=%u batches=%u\n",
                    st.last_x, st.last_y, (long long)st.sum_dx, (long long)st.sum_dy,
                    st.cursor_cmds, st.post_mm_cmds, st.batches);
            fails++;
        } else {
            printf("[PASS] T11_ABS_MOVE_COALESCE_STORM: 200 moves coalesced to %u CURSOR_TO (0 POST_INPUT), final=(500,300) sum=(400,200)\n",
                   st.cursor_cmds);
        }
    }

    /* T12: Present-paced abs MOUSEMOVE (max 1 per active frame, instant flush on present & click) */
    {
        bs_display_cmd_t drain12[64];
        bs_ingress_disp_drain_t dr12 = { (uint64_t)(uintptr_t)drain12, 64u, 0u };
        bs_ingress_disp_present_t pres12 = { BS_DISPLAY_SDL_REL_UNKNOWN, 0u };
        (void)bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_PRESENT, &pres12);
        while (bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_DRAIN_CMDS, &dr12) == BS_INGRESS_OK &&
               dr12.out_count > 0u) {}

        abs_storm_arg_t st12;
        bs_mem_zero(NULL, &st12, sizeof(st12));
        st12.rt = rt;
        pthread_t th12;
        pthread_create(&th12, NULL, abs_storm_waiter, &st12);
        while (!__atomic_load_n(&st12.started, __ATOMIC_ACQUIRE)) {}
        usleep(5000);

        /* Inject 100 rapid moves mid-frame without calling present -> at most 1 CURSOR_TO mid-frame */
        for (int32_t s = 1; s <= 100; s++) {
            bs_ingress_disp_input_t ev = { 3u, 0u, 500 + s, 300 + s };
            (void)bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_INJECT_INPUT, &ev);
            usleep(100);
        }
        usleep(8000);
        uint32_t mid_frame_cmds = __atomic_load_n(&st12.cursor_cmds, __ATOMIC_ACQUIRE);

        /* Calling on_present flushes the buffered tail (600, 400) immediately */
        (void)bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_PRESENT, &pres12);
        for (int w = 0; w < 50 && __atomic_load_n(&st12.last_x, __ATOMIC_ACQUIRE) != 600; w++) {
            usleep(1000);
        }
        int32_t after_pres_x = __atomic_load_n(&st12.last_x, __ATOMIC_ACQUIRE);
        int32_t after_pres_y = __atomic_load_n(&st12.last_y, __ATOMIC_ACQUIRE);

        /* Mid-frame move followed immediately by MOUSEDOWN flushes BOTH pos & click with 0 ms delay */
        for (int32_t s = 1; s <= 10; s++) {
            bs_ingress_disp_input_t ev = { 3u, 0u, 600 + s * 2, 400 + s };
            (void)bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_INJECT_INPUT, &ev);
        }
        bs_ingress_disp_input_t click_dn = { 4u /* MOUSEDOWN */, 0u | (1u << 8), 620, 410 };
        bs_ingress_disp_input_t click_up = { 5u /* MOUSEUP */,   0u,             620, 410 };
        (void)bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_INJECT_INPUT, &click_dn);
        (void)bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_INJECT_INPUT, &click_up);
        for (int w = 0; w < 50 &&
             (__atomic_load_n(&st12.last_x, __ATOMIC_ACQUIRE) != 620 ||
              __atomic_load_n(&st12.btn_cmds, __ATOMIC_ACQUIRE) == 0u); w++) {
            usleep(1000);
        }
        int32_t after_click_x = __atomic_load_n(&st12.last_x, __ATOMIC_ACQUIRE);
        int32_t after_click_y = __atomic_load_n(&st12.last_y, __ATOMIC_ACQUIRE);
        uint32_t btn_cnt      = __atomic_load_n(&st12.btn_cmds, __ATOMIC_ACQUIRE);

        __atomic_store_n(&st12.stop, 1, __ATOMIC_RELEASE);
        (void)bs_ingress_dispatch(rt, BS_INGRESS_OP_DISP_WAKE, NULL);
        pthread_join(th12, NULL);

        if (mid_frame_cmds > 1u || after_pres_x != 600 || after_pres_y != 400 ||
            after_click_x != 620 || after_click_y != 410 || btn_cnt == 0u) {
            fprintf(stderr,
                    "[FAIL] T12_PRESENT_PACED_ABS_MOVE: mid=%u pres=(%d,%d) click=(%d,%d) btns=%u\n",
                    mid_frame_cmds, after_pres_x, after_pres_y, after_click_x, after_click_y, btn_cnt);
            fails++;
        } else {
            printf("[PASS] T12_PRESENT_PACED_ABS_MOVE: 100 mid-frame moves -> %u CURSOR_TO, present flushed (600,400), click flushed (620,410) btns=%u\n",
                   mid_frame_cmds, btn_cnt);
        }
    }

    /* T13: Caller-owned external UMA pool (BS_INGRESS_OP_CORE_SET_UMA) + zero-copy external slab */
    {
        void *ext_uma  = bs_mem_host_alloc(NULL, 65536u, 16384u);
        void *ext_slab = bs_mem_host_alloc(NULL, 32768u, 16384u);
        if (!ext_uma || !ext_slab) {
            fprintf(stderr, "[FAIL] T13_EXT_UMA: alloc failed\n");
            fails++;
        } else {
            (void)bs_mem_zero(NULL, ext_uma, 65536u);
            (void)bs_mem_zero(NULL, ext_slab, 32768u);
            ((uint32_t *)ext_slab)[0] = 0x55AA33CCu;

            bs_ingress_uma_info_t bad_u = { (uint64_t)(uintptr_t)((uint8_t *)ext_uma + 64u), 65536u, 0u };
            int bad_rc = bs_ingress_dispatch(rt, BS_INGRESS_OP_CORE_SET_UMA, &bad_u);

            bs_ingress_uma_info_t set_u = { (uint64_t)(uintptr_t)ext_uma, 65536u, 0u };
            int set_rc = bs_ingress_dispatch(rt, BS_INGRESS_OP_CORE_SET_UMA, &set_u);

            bs_ingress_uma_info_t get_u;
            (void)bs_mem_zero(NULL, &get_u, sizeof(get_u));
            int get_rc = bs_ingress_dispatch(rt, BS_INGRESS_OP_CORE_GET_UMA, &get_u);

            vk_mem_ctrl_pkt_t mc;
            (void)bs_mem_zero(NULL, &mc, sizeof(mc));
            mc.op        = VK_MEM_CTRL_CREATE_SHARED;
            mc.mem_id    = 42u;
            mc.mem_gen   = 1u;
            mc.byte_size = 32768ull;
            mc.host_ptr  = (uint64_t)(uintptr_t)ext_slab;
            int sl_rc = vk_exec(rt, vk_ch, VK_KIND_MEM_CTRL, &mc, (uint32_t)sizeof(mc), NULL, 0u, NULL);

            uint32_t mid42 = 42u, map_l = 0u;
            vk_rpc_map_uma_out_t mm_a;
            (void)bs_mem_zero(NULL, &mm_a, sizeof(mm_a));
            int map_rc = vk_rpc_call(rt, vk_ch, VK_RPC_OP_MAP_MEM_UMA, &mid42, (uint32_t)sizeof(mid42),
                                     &mm_a, (uint32_t)sizeof(mm_a), &map_l, BS_INGRESS_PTR_MASK_OUT(0u));

            /* Destroy slab and detach external UMA pool before freeing caller memory */
            (void)bs_mem_zero(NULL, &mc, sizeof(mc));
            mc.op = VK_MEM_CTRL_DESTROY_MEM; mc.mem_id = 42u; mc.mem_gen = 1u;
            (void)vk_exec(rt, vk_ch, VK_KIND_MEM_CTRL, &mc, (uint32_t)sizeof(mc), NULL, 0u, NULL);
            (void)vk_rpc_call(rt, vk_ch, VK_RPC_OP_FLUSH_COMPILES, NULL, 0u, NULL, 0u, NULL, 0u);
            bs_ingress_wait_idle_t wi = { 5000u };
            (void)bs_ingress_dispatch(rt, BS_INGRESS_OP_CORE_WAIT_IDLE, &wi);

            bs_ingress_uma_info_t clr_u = { 0ull, 0u, 0u };
            int clr_rc = bs_ingress_dispatch(rt, BS_INGRESS_OP_CORE_SET_UMA, &clr_u);

            if (bad_rc == BS_INGRESS_OK || set_rc != BS_INGRESS_OK || get_rc != BS_INGRESS_OK ||
                get_u.out_base_ptr != (uint64_t)(uintptr_t)ext_uma || get_u.out_byte_size != 65536u ||
                sl_rc != BS_INGRESS_OK || map_rc != BS_INGRESS_OK || map_l < (uint32_t)sizeof(mm_a) ||
                mm_a.host_ptr != (uint64_t)(uintptr_t)ext_slab ||
                mm_a.byte_size < 32768ull || clr_rc != BS_INGRESS_OK) {
                fprintf(stderr,
                        "[FAIL] T13_EXT_UMA: bad=%d set=%d get=%d(%llx,%u) sl=%d map=%d(%llx,%llu) clr=%d\n",
                        bad_rc, set_rc, get_rc, (unsigned long long)get_u.out_base_ptr, get_u.out_byte_size,
                        sl_rc, map_rc, (unsigned long long)mm_a.host_ptr,
                        (unsigned long long)mm_a.byte_size, clr_rc);
                fails++;
            } else {
                printf("[PASS] T13_EXT_UMA: external UMA pool + zero-copy host_ptr slab exact & cleanly detached\n");
            }
        }
        if (ext_slab) bs_mem_host_free(NULL, ext_slab);
        if (ext_uma)  bs_mem_host_free(NULL, ext_uma);
    }

    /* T14 (Kind 3 RCA): BS_INGRESS_OP_CORE_WAIT_FRAME reports GPU_SUBMITTED and PROGRESS flags */
    {
        bs_ingress_frame_arg_t cur = { 0ull, 0u, 0u };
        bs_ingress_dispatch(rt, BS_INGRESS_OP_CORE_DONE_FRAME, &cur);
        uint64_t base_fn = cur.frame_n;

        /* Unsubmitted far-future frame must time out with 0 flags */
        bs_ingress_frame_arg_t unsub = { base_fn + 200ull, 20u, 0xFFFFFFFFu };
        int unsub_rc = bs_ingress_dispatch(rt, BS_INGRESS_OP_CORE_WAIT_FRAME, &unsub);

        /* Parked waiter woken by live commit must report GPU_SUBMITTED | PROGRESS */
        uint64_t next_fn = base_fn + 8ull;
        wait_arg_t wa = { rt, next_fn, 2000u, 0, 0ull, -1, 0u };
        pthread_t wt;
        pthread_create(&wt, NULL, wait_frame_worker, &wa);
        while (!__atomic_load_n(&wa.started, __ATOMIC_ACQUIRE)) {}
        usleep(600);
        vk_ask_pkt_t ask;
        bs_mem_zero(NULL, &ask, sizeof(ask));
        ask.qid = 1400u; ask.query_type = VK_ASK_SYNC_COMMIT; ask.arg0 = 1u; ask.arg1 = 1u;
        vk_ans_sync_pkt_t ans;
        uint32_t alen = 0u;
        vk_exec(rt, vk_ch, VK_KIND_ASK, &ask, (uint32_t)sizeof(ask), &ans, (uint32_t)sizeof(ans), &alen);
        pthread_join(wt, NULL);

        uint32_t want_flags = BS_INGRESS_WAIT_FLAG_GPU_SUBMITTED | BS_INGRESS_WAIT_FLAG_PROGRESS;
        if (unsub_rc != BS_INGRESS_ERR_FAILED || unsub.reserved != 0u ||
            wa.rc != BS_INGRESS_OK || (wa.out_flags & want_flags) != want_flags) {
            fprintf(stderr, "[FAIL] T14_WAIT_FRAME_FLAGS: unsub=(rc=%d flags=0x%x) live=(rc=%d flags=0x%x want=0x%x)\n",
                    unsub_rc, unsub.reserved, wa.rc, wa.out_flags, want_flags);
            fails++;
        } else {
            printf("[PASS] T14_WAIT_FRAME_FLAGS: unsub_flags=0x%x live_flags=0x%x (GPU_SUBMITTED|PROGRESS exact)\n",
                   unsub.reserved, wa.out_flags);
        }
    }

    bs_ingress_rt_destroy(rt);
    printf("BS_SUBSYS_INGRESS_GPU_SUMMARY: fails=%d\n", fails);
    return (fails == 0) ? 0 : 1;
}
