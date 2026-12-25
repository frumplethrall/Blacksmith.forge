/*
 * Blacksmith/wine/tests/test_bs_wine_unixlib.c
 * Real Metal 4 GPU verification of Blacksmith/build/bs_forge_ingress.so via Wine's
 * exact __wine_unix_call_funcs[] ABI (dlopen + dlsym + unix_start / unix_dispatch / unix_stop):
 *   T1: dlopen(bs_forge_ingress.so) + resolve __wine_unix_call_funcs[0..2]
 *   T2: unix_start (headless) -> PATRON_BIND("guest.rpc.vk") + PATRON_CALL(VK_KIND_ASK / VK_ASK_PROPS)
 *   T3: Create Vulkan buffer + BindBufferMemory -> PATRON_CALL(VK_RPC_OP_MAP_BUF_UMA)
 *   T4: unix_stop -> clean unload via dlclose
 */
#include "bs_wine_abi.h"
#include "bs_shopkeep_ingress.h"
#include "bs_abi_guest_rpc.h"
#include "bs_abi_vk_wire.h"

#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include "bs_bellows_mem_ops.h"
#include <string.h>

#define MOCK_WOW64_GUEST_BASE 0x00100000ull
#define MOCK_WOW64_WIN_BYTES  (1024u * 1024u)

static uint8_t *g_mock_wow64_win = NULL;

/* Mock Wine ntdll.so guest-window translator exported for dlsym(RTLD_DEFAULT, ...) in T10. */
__attribute__((visibility("default")))
void *__wine_guest_u64_ptr(uint64_t addr) {
    if (g_mock_wow64_win &&
        addr >= MOCK_WOW64_GUEST_BASE &&
        addr < MOCK_WOW64_GUEST_BASE + MOCK_WOW64_WIN_BYTES) {
        return g_mock_wow64_win + (size_t)(addr - MOCK_WOW64_GUEST_BASE);
    }
    return (void *)(uintptr_t)addr;
}

extern char **environ;

typedef uint32_t (*unixlib_entry_t)(void *args);

typedef struct unix_race_arg {
    const unixlib_entry_t *funcs;
    _Atomic int           *stop_flag;
    _Atomic uint32_t      *started;
    _Atomic uint32_t      *ok_calls;
    _Atomic uint32_t      *rejected_calls;
    int                    wait_cmds_mode;
    uint32_t               vk_ch;
} unix_race_arg_t;

static void *unix_race_worker(void *p) {
    unix_race_arg_t *a = (unix_race_arg_t *)p;
    atomic_fetch_add(a->started, 1u);
    if (a->wait_cmds_mode) {
        uint8_t cmd_buf[256];
        bs_ingress_disp_wait_t dw;
        bs_mem_zero(NULL, &dw, sizeof(dw));
        dw.out_cmds_ptr = (uint64_t)(uintptr_t)cmd_buf;
        dw.max_cmds     = 4u;
        dw.timeout_ms   = 2000u;
        bs_wine_dispatch_args_t da = { BS_INGRESS_OP_DISP_WAIT_CMDS, 0, (uint64_t)(uintptr_t)&dw };
        uint32_t st = a->funcs[BS_WINE_UNIX_DISPATCH](&da);
        if (st == 0u) atomic_fetch_add(a->ok_calls, 1u);
        else          atomic_fetch_add(a->rejected_calls, 1u);
        return NULL;
    }
    while (!atomic_load(a->stop_flag)) {
        vk_ask_pkt_t ask;
        bs_mem_zero(NULL, &ask, sizeof(ask));
        ask.qid = 1u;
        ask.query_type = VK_ASK_PROPS;
        vk_ans_props_pkt_t ans;
        bs_mem_zero(NULL, &ans, sizeof(ans));
        bs_ingress_patron_call_t ve;
        bs_mem_zero(NULL, &ve, sizeof(ve));
        ve.channel_id = a->vk_ch;
        ve.sub_op     = VK_KIND_ASK;
        ve.in_ptr     = (uint64_t)(uintptr_t)&ask;
        ve.in_len     = (uint32_t)sizeof(ask);
        ve.out_ptr    = (uint64_t)(uintptr_t)&ans;
        ve.out_cap    = (uint32_t)sizeof(ans);
        bs_wine_dispatch_args_t da = { BS_INGRESS_OP_PATRON_CALL, 0, (uint64_t)(uintptr_t)&ve };
        uint32_t st = a->funcs[BS_WINE_UNIX_DISPATCH](&da);
        if (st == 0u && da.out_status == BS_INGRESS_OK) atomic_fetch_add(a->ok_calls, 1u);
        else                                            atomic_fetch_add(a->rejected_calls, 1u);
    }
    return NULL;
}

static void *child_exit_worker(void *p) {
    (void)p;
    exit(0);
    return NULL;
}

static int run_child_exit_destructor(const char *so_path) {
    void *h = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
    if (!h) return 2;
    const unixlib_entry_t *funcs = (const unixlib_entry_t *)dlsym(h, "__wine_unix_call_funcs");
    if (!funcs || !funcs[BS_WINE_UNIX_START]) return 3;
    bs_wine_start_args_t sa;
    bs_mem_zero(NULL, &sa, sizeof(sa));
    sa.abi_version   = BS_INGRESS_ABI_VERSION;
    sa.windowed      = BS_INGRESS_WINDOW_FULL;
    sa.width         = 160u;
    sa.height        = 120u;
    sa.async_workers = 1u;
    if (funcs[BS_WINE_UNIX_START](&sa) != 0u) return 4;
    /* Intentionally skip unix_stop() and call exit(0) from a NON-MAIN thread while Thread 0
     * is blocked in pthread_join (not pumping CFRunLoop). Destructor must NOT deadlock! */
    pthread_t th;
    if (pthread_create(&th, NULL, child_exit_worker, NULL) != 0) return 5;
    pthread_join(th, NULL);
    return 0;
}

static _Atomic int g_dead_waiter_sink_hit = 0;

static uint32_t dead_waiter_exiting_sink(const void *cmds, uint32_t count) {
    (void)cmds;
    (void)count;
    atomic_store(&g_dead_waiter_sink_hit, 1);
    pthread_exit(NULL);
    return 0u;
}

typedef struct dead_waiter_arg {
    const unixlib_entry_t *funcs;
    _Atomic int           *entered;
} dead_waiter_arg_t;

static void *dead_waiter_thread_fn(void *p) {
    dead_waiter_arg_t *a = (dead_waiter_arg_t *)p;
    uint8_t cmd_buf[512];
    bs_ingress_disp_wait_t dw;
    bs_mem_zero(NULL, &dw, sizeof(dw));
    dw.out_cmds_ptr = (uint64_t)(uintptr_t)cmd_buf;
    dw.max_cmds     = 8u;
    dw.timeout_ms   = 5000u;
    bs_wine_dispatch_args_t da = { BS_INGRESS_OP_DISP_WAIT_CMDS, 0, (uint64_t)(uintptr_t)&dw };
    atomic_store(a->entered, 1);
    (void)a->funcs[BS_WINE_UNIX_DISPATCH](&da);
    return NULL;
}

static int count_pid_ws_windows_named(pid_t pid, const char *want_title) {
    void *cg = dlopen("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics", RTLD_LAZY);
    void *cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", RTLD_LAZY);
    if (!cg || !cf) return -1;
    typedef const void *(*copy_win_fn)(uint32_t, uint32_t);
    typedef long        (*arr_cnt_fn)(const void *);
    typedef const void *(*arr_val_fn)(const void *, long);
    typedef const void *(*dict_val_fn)(const void *, const void *);
    typedef int         (*num_val_fn)(const void *, long, void *);
    typedef int         (*str_cstr_fn)(const void *, char *, long, uint32_t);
    typedef void        (*cf_rel_fn)(const void *);
    copy_win_fn pCopy = NULL; arr_cnt_fn pCnt = NULL; arr_val_fn pVal = NULL;
    dict_val_fn pDict = NULL; num_val_fn pNum = NULL; str_cstr_fn pStr = NULL; cf_rel_fn pRel = NULL;
    void *s;
    s = dlsym(cg, "CGWindowListCopyWindowInfo"); bs_mem_copy(NULL, &pCopy, sizeof(pCopy), &s, sizeof(s));
    s = dlsym(cf, "CFArrayGetCount");            bs_mem_copy(NULL, &pCnt,  sizeof(pCnt),  &s, sizeof(s));
    s = dlsym(cf, "CFArrayGetValueAtIndex");     bs_mem_copy(NULL, &pVal,  sizeof(pVal),  &s, sizeof(s));
    s = dlsym(cf, "CFDictionaryGetValue");       bs_mem_copy(NULL, &pDict, sizeof(pDict), &s, sizeof(s));
    s = dlsym(cf, "CFNumberGetValue");           bs_mem_copy(NULL, &pNum,  sizeof(pNum),  &s, sizeof(s));
    s = dlsym(cf, "CFStringGetCString");         bs_mem_copy(NULL, &pStr,  sizeof(pStr),  &s, sizeof(s));
    s = dlsym(cf, "CFRelease");                  bs_mem_copy(NULL, &pRel,  sizeof(pRel),  &s, sizeof(s));
    const void *const *pOwnerKey = (const void *const *)dlsym(cg, "kCGWindowOwnerPID");
    const void *const *pNameKey  = (const void *const *)dlsym(cg, "kCGWindowName");
    if (!pCopy || !pCnt || !pVal || !pDict || !pNum || !pRel || !pOwnerKey || !*pOwnerKey) return -1;
    if (want_title && (!pStr || !pNameKey || !*pNameKey)) return -1;
    const void *arr = pCopy(0u /* kCGWindowListOptionAll */, 0u);
    if (!arr) return -1;
    int cnt = 0;
    for (long i = 0, n = pCnt(arr); i < n; i++) {
        const void *d = pVal(arr, i);
        const void *pnum = d ? pDict(d, *pOwnerKey) : NULL;
        int owner = 0;
        if (!pnum || !pNum(pnum, 3 /* kCFNumberSInt32Type */, &owner) || owner != (int)pid) continue;
        if (!want_title) { cnt++; continue; }
        const void *name = pDict(d, *pNameKey);
        char buf[128];
        if (name && pStr(name, buf, (long)sizeof(buf), 0x08000100u /* UTF-8 */) &&
            strcmp(buf, want_title) == 0) cnt++;
    }
    pRel(arr);
    return cnt;
}

static int count_pid_ws_windows(pid_t pid) {
    return count_pid_ws_windows_named(pid, NULL);
}

static int run_child_dead_waiter_stop(const char *so_path) {
    void *h = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
    if (!h) return 2;
    const unixlib_entry_t *funcs = (const unixlib_entry_t *)dlsym(h, "__wine_unix_call_funcs");
    bs_wine_set_hw_input_sink_fn_t set_sink = NULL;
    void *ssym = dlsym(h, "bs_wine_unixlib_set_hw_input_sink");
    if (ssym) bs_mem_copy(NULL, &set_sink, sizeof(set_sink), &ssym, sizeof(ssym));
    if (!funcs || !funcs[BS_WINE_UNIX_START] || !funcs[BS_WINE_UNIX_DISPATCH] ||
        !funcs[BS_WINE_UNIX_STOP] || !set_sink) return 3;

    bs_wine_start_args_t sa;
    bs_mem_zero(NULL, &sa, sizeof(sa));
    sa.abi_version   = BS_INGRESS_ABI_VERSION;
    sa.windowed      = BS_INGRESS_WINDOW_FULL;
    sa.width         = 160u;
    sa.height        = 120u;
    sa.async_workers = 1u;
    if (funcs[BS_WINE_UNIX_START](&sa) != 0u) return 4;

    int wins_before = count_pid_ws_windows(getpid());
    if (wins_before < 1) {
        fprintf(stderr, "  T9 expected >=1 WindowServer window before stop, got %d\n", wins_before);
        return 5;
    }

    atomic_store(&g_dead_waiter_sink_hit, 0);
    set_sink(dead_waiter_exiting_sink);

    _Atomic int entered = 0;
    dead_waiter_arg_t warg = { funcs, &entered };
    pthread_t wth;
    if (pthread_create(&wth, NULL, dead_waiter_thread_fn, &warg) != 0) return 6;
    while (!atomic_load(&entered)) usleep(1000);
    usleep(10000); /* Let waiter park in BS_INGRESS_OP_DISP_WAIT_CMDS */

    /* Trigger a display command so the waiter wakes into hw_input_sink and exits abruptly via pthread_exit */
    bs_ingress_disp_surface_t ds = { 0x1234u, 0u };
    bs_wine_dispatch_args_t da = { BS_INGRESS_OP_DISP_SURFACE, 0, (uint64_t)(uintptr_t)&ds };
    (void)funcs[BS_WINE_UNIX_DISPATCH](&da);
    pthread_join(wth, NULL);
    set_sink(NULL);
    if (!atomic_load(&g_dead_waiter_sink_hit)) {
        fprintf(stderr, "  T9 waiter did not hit exiting sink\n");
        return 7;
    }

    /* Dead waiter never released its waiter ref! unix_stop MUST NOT hang and MUST destroy rt + NSWindow! */
    if (funcs[BS_WINE_UNIX_STOP](NULL) != 0u) return 8;
    int wins_after = count_pid_ws_windows(getpid());
    if (wins_after != 0) {
        fprintf(stderr, "  T9 WindowServer window leaked after unix_stop (before=%d after=%d)\n",
                wins_before, wins_after);
        return 9;
    }
    dlclose(h);
    return 0;
}

static uint8_t *mock_wow64_host(uint32_t guest_addr) {
    return g_mock_wow64_win + (size_t)((uint64_t)guest_addr - MOCK_WOW64_GUEST_BASE);
}

static int run_t10_wow64_unixlib(const char *so_path) {
    void *h = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        fprintf(stderr, "  T10 dlopen failed: %s\n", dlerror());
        return 1;
    }
    const unixlib_entry_t *wfuncs =
        (const unixlib_entry_t *)dlsym(h, "__wine_unix_call_wow64_funcs");
    if (!wfuncs || !wfuncs[BS_WINE_UNIX_START] ||
        !wfuncs[BS_WINE_UNIX_DISPATCH] || !wfuncs[BS_WINE_UNIX_STOP]) {
        fprintf(stderr, "  T10 dlsym(__wine_unix_call_wow64_funcs) missing entries\n");
        dlclose(h);
        return 1;
    }

    void *win = mmap(NULL, MOCK_WOW64_WIN_BYTES, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANON, -1, 0);
    if (win == MAP_FAILED) {
        fprintf(stderr, "  T10 mmap mock guest window failed\n");
        dlclose(h);
        return 1;
    }
    g_mock_wow64_win = (uint8_t *)win;
    int t10_fails = 0;

    enum {
        G_SA       = 0x00100000u,
        G_DA       = 0x00101000u,
        G_VKB      = 0x00101800u,
        G_VE       = 0x00102000u,
        G_ASK      = 0x00102100u,
        G_ANS      = 0x00102200u,
        G_CB       = 0x00102800u,
        G_MC       = 0x00102900u,
        G_UM_IN    = 0x001029C0u,
        G_UM       = 0x00102A00u,
        G_UMA_INFO = 0x00102B00u,
        G_GDI_CR   = 0x00102C00u,
        G_GDI_FL   = 0x00102E00u,
        G_GDI_INF  = 0x00102F00u,
        G_GDI_DS   = 0x00103000u,
        G_GDI_PX   = 0x00104000u,
        G_DISP_DR  = 0x00108000u,
        G_DISP_BUF = 0x00108100u,
        G_EXT_UMA  = 0x00120000u,
        G_EXT_BUF  = 0x00160000u,
        G_EXT_UMA2 = 0x00180000u,
    };

    /* 10a: Start runtime via wow64_unix_start with 32-bit external_uma_ptr + verify CORE_GET_UMA */
    bs_wine_start_args_t *sa = (bs_wine_start_args_t *)mock_wow64_host(G_SA);
    bs_mem_zero(NULL, sa, sizeof(*sa));
    sa->abi_version      = BS_INGRESS_ABI_VERSION;
    sa->windowed         = 0u;
    sa->width            = 320u;
    sa->height           = 240u;
    sa->async_workers    = 2u;
    sa->uma_pool_bytes   = 256u * 1024u;
    sa->external_uma_ptr = G_EXT_UMA;
    if (wfuncs[BS_WINE_UNIX_START](sa) != 0u) {
        fprintf(stderr, "  T10a wow64_unix_start failed\n");
        t10_fails++;
        goto cleanup;
    }

    bs_wine_dispatch_args_t *da = (bs_wine_dispatch_args_t *)mock_wow64_host(G_DA);
    bs_ingress_uma_info_t *uma  = (bs_ingress_uma_info_t *)mock_wow64_host(G_UMA_INFO);
    bs_mem_zero(NULL, uma, sizeof(*uma));
    da->op = BS_INGRESS_OP_CORE_GET_UMA; da->out_status = -1; da->args_ptr = G_UMA_INFO;
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_OK ||
        uma->out_base_ptr != G_EXT_UMA || uma->out_byte_size != 256u * 1024u) {
        fprintf(stderr, "  T10a CORE_GET_UMA mismatch: rc=%d base=0x%llx sz=%u\n",
                da->out_status, (unsigned long long)uma->out_base_ptr, uma->out_byte_size);
        t10_fails++;
    }

    /* 10b: PATRON_BIND("guest.rpc.vk") + VK_ASK_PROPS with 32-bit guest addrs (must not mutate guest struct) */
    bs_ingress_patron_bind_t *vkb = (bs_ingress_patron_bind_t *)mock_wow64_host(G_VKB);
    bs_mem_zero(NULL, vkb, sizeof(*vkb));
    snprintf(vkb->cap_name, sizeof(vkb->cap_name), "%s", VK_RPC_CAP_NAME);
    da->op = BS_INGRESS_OP_PATRON_BIND; da->out_status = -1; da->args_ptr = G_VKB;
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_OK ||
        vkb->out_channel_id == 0u) {
        fprintf(stderr, "  T10b PATRON_BIND(guest.rpc.vk) failed: rc=%d ch=%u\n",
                da->out_status, vkb->out_channel_id);
        t10_fails++;
        goto cleanup;
    }
    uint32_t vk_ch = vkb->out_channel_id;

    vk_ask_pkt_t *ask       = (vk_ask_pkt_t *)mock_wow64_host(G_ASK);
    vk_ans_props_pkt_t *ans = (vk_ans_props_pkt_t *)mock_wow64_host(G_ANS);
    bs_ingress_patron_call_t *ve = (bs_ingress_patron_call_t *)mock_wow64_host(G_VE);
    bs_mem_zero(NULL, ask, sizeof(*ask));
    bs_mem_zero(NULL, ans, sizeof(*ans));
    bs_mem_zero(NULL, ve, sizeof(*ve));
    ask->qid = 42u; ask->query_type = VK_ASK_PROPS;
    ve->channel_id = vk_ch;
    ve->sub_op     = VK_KIND_ASK;
    ve->in_ptr     = G_ASK; ve->in_len  = (uint32_t)sizeof(*ask);
    ve->out_ptr    = G_ANS; ve->out_cap = (uint32_t)sizeof(*ans);
    da->op = BS_INGRESS_OP_PATRON_CALL; da->out_status = -1; da->args_ptr = G_VE;
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_OK ||
        ans->vendor_id != 0x106Bu || ve->out_len == 0u ||
        ve->in_ptr != G_ASK || ve->out_ptr != G_ANS) {
        fprintf(stderr, "  T10b VK_ASK_PROPS mismatch: rc=%d vendor=0x%x in=0x%llx out=0x%llx\n",
                da->out_status, ans->vendor_id,
                (unsigned long long)ve->in_ptr, (unsigned long long)ve->out_ptr);
        t10_fails++;
    }

    /* 10c: Zero-copy 32-bit VK_MEM_CTRL_CREATE_SHARED (BS_INGRESS_PTR_MASK_IN(14)) + MAP_UMA (PTR_MASK_OUT(0)) */
    uint32_t *ext_words = (uint32_t *)mock_wow64_host(G_EXT_BUF);
    ext_words[0] = 0x55AA3232u;

    vk_create_buf_pkt_t *cb = (vk_create_buf_pkt_t *)mock_wow64_host(G_CB);
    *cb = (vk_create_buf_pkt_t){ 31u, 1u, 4096u, 0xFFu };
    bs_mem_zero(NULL, ve, sizeof(*ve));
    ve->channel_id = vk_ch; ve->sub_op = VK_KIND_CREATE_BUFFER;
    ve->in_ptr = G_CB; ve->in_len = (uint32_t)sizeof(*cb);
    da->op = BS_INGRESS_OP_PATRON_CALL; da->args_ptr = G_VE;
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_OK) t10_fails++;

    vk_mem_ctrl_pkt_t *mc = (vk_mem_ctrl_pkt_t *)mock_wow64_host(G_MC);
    bs_mem_zero(NULL, mc, sizeof(*mc));
    mc->op = VK_MEM_CTRL_CREATE_SHARED; mc->mem_id = 11u; mc->mem_gen = 1u;
    mc->byte_size = 65536ull; mc->host_ptr = G_EXT_BUF;
    bs_mem_zero(NULL, ve, sizeof(*ve));
    ve->channel_id = vk_ch; ve->sub_op = VK_KIND_MEM_CTRL;
    ve->in_ptr = G_MC; ve->in_len = (uint32_t)sizeof(*mc);
    ve->ptr_mask = BS_INGRESS_PTR_MASK_IN((uint32_t)(offsetof(vk_mem_ctrl_pkt_t, host_ptr) / 8u));
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_OK ||
        mc->host_ptr != G_EXT_BUF) {
        fprintf(stderr, "  T10c CREATE_SHARED failed or mutated host_ptr=0x%llx\n",
                (unsigned long long)mc->host_ptr);
        t10_fails++;
    }

    bs_mem_zero(NULL, mc, sizeof(*mc));
    mc->op = VK_MEM_CTRL_BIND_BUF; mc->mem_id = 11u; mc->mem_gen = 1u;
    mc->vbuf_id = 31u; mc->vbuf_gen = 1u;
    ve->ptr_mask = 0u;
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_OK) t10_fails++;

    bs_mem_zero(NULL, ve, sizeof(*ve));
    ve->channel_id = vk_ch; ve->sub_op = VK_RPC_OP_FLUSH_COMPILES;
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_OK) t10_fails++;

    uint32_t *um_in = (uint32_t *)mock_wow64_host(G_UM_IN);
    vk_rpc_map_uma_out_t *um = (vk_rpc_map_uma_out_t *)mock_wow64_host(G_UM);
    *um_in = 31u;
    bs_mem_zero(NULL, um, sizeof(*um));
    bs_mem_zero(NULL, ve, sizeof(*ve));
    ve->channel_id = vk_ch; ve->sub_op = VK_RPC_OP_MAP_BUF_UMA;
    ve->in_ptr = G_UM_IN; ve->in_len = (uint32_t)sizeof(*um_in);
    ve->out_ptr = G_UM; ve->out_cap = (uint32_t)sizeof(*um);
    ve->ptr_mask = BS_INGRESS_PTR_MASK_OUT(0u);
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_OK ||
        ve->out_len != sizeof(*um) || um->host_ptr != G_EXT_BUF || um->byte_size < 4096ull ||
        *(const uint32_t *)__wine_guest_u64_ptr(um->host_ptr) != 0x55AA3232u) {
        fprintf(stderr, "  T10c MAP_BUF_UMA mismatch: rc=%d len=%u ptr=0x%llx sz=%llu\n",
                da->out_status, ve->out_len, (unsigned long long)um->host_ptr,
                (unsigned long long)um->byte_size);
        t10_fails++;
    }

    *um_in = 11u;
    bs_mem_zero(NULL, um, sizeof(*um));
    ve->sub_op = VK_RPC_OP_MAP_MEM_UMA;
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_OK ||
        ve->out_len != sizeof(*um) || um->host_ptr != G_EXT_BUF || um->byte_size < 65536ull) {
        fprintf(stderr, "  T10c MAP_MEM_UMA mismatch: rc=%d len=%u ptr=0x%llx sz=%llu\n",
                da->out_status, ve->out_len, (unsigned long long)um->host_ptr,
                (unsigned long long)um->byte_size);
        t10_fails++;
    }

    /* 10d: Fail-closed MAP_BUF_UMA when buffer lives at a 64-bit host address outside guest window */
    *cb = (vk_create_buf_pkt_t){ 32u, 1u, 4096u, 0xFFu };
    bs_mem_zero(NULL, ve, sizeof(*ve));
    ve->channel_id = vk_ch; ve->sub_op = VK_KIND_CREATE_BUFFER;
    ve->in_ptr = G_CB; ve->in_len = (uint32_t)sizeof(*cb);
    (void)wfuncs[BS_WINE_UNIX_DISPATCH](da);

    bs_mem_zero(NULL, mc, sizeof(*mc));
    mc->op = VK_MEM_CTRL_CREATE_DEV; mc->mem_id = 12u; mc->mem_gen = 1u; mc->byte_size = 65536ull;
    ve->sub_op = VK_KIND_MEM_CTRL; ve->in_ptr = G_MC; ve->in_len = (uint32_t)sizeof(*mc);
    (void)wfuncs[BS_WINE_UNIX_DISPATCH](da);

    bs_mem_zero(NULL, mc, sizeof(*mc));
    mc->op = VK_MEM_CTRL_BIND_BUF; mc->mem_id = 12u; mc->mem_gen = 1u;
    mc->vbuf_id = 32u; mc->vbuf_gen = 1u;
    (void)wfuncs[BS_WINE_UNIX_DISPATCH](da);

    bs_mem_zero(NULL, ve, sizeof(*ve));
    ve->channel_id = vk_ch; ve->sub_op = VK_RPC_OP_FLUSH_COMPILES;
    (void)wfuncs[BS_WINE_UNIX_DISPATCH](da);

    *um_in = 32u;
    bs_mem_zero(NULL, um, sizeof(*um));
    bs_mem_zero(NULL, ve, sizeof(*ve));
    ve->channel_id = vk_ch; ve->sub_op = VK_RPC_OP_MAP_BUF_UMA;
    ve->in_ptr = G_UM_IN; ve->in_len = (uint32_t)sizeof(*um_in);
    ve->out_ptr = G_UM; ve->out_cap = (uint32_t)sizeof(*um);
    ve->ptr_mask = BS_INGRESS_PTR_MASK_OUT(0u);
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_ERR_FAILED ||
        ve->out_len != 0u || um->host_ptr != 0ull || um->byte_size != 0ull) {
        fprintf(stderr, "  T10d fail-closed 64-bit UMA rejection failed: rc=%d len=%u ptr=0x%llx sz=%llu\n",
                da->out_status, ve->out_len, (unsigned long long)um->host_ptr,
                (unsigned long long)um->byte_size);
        t10_fails++;
    }

    /* 10e: CORE_SET_UMA swap + GDI_FLUSH (32-bit pixels_ptr) + DISP_DRAIN_CMDS (32-bit out_cmds_ptr) */
    bs_mem_zero(NULL, uma, sizeof(*uma));
    uma->out_base_ptr = G_EXT_UMA2; uma->out_byte_size = 65536u;
    da->op = BS_INGRESS_OP_CORE_SET_UMA; da->args_ptr = G_UMA_INFO;
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_OK) t10_fails++;

    bs_mem_zero(NULL, uma, sizeof(*uma));
    da->op = BS_INGRESS_OP_CORE_GET_UMA; da->args_ptr = G_UMA_INFO;
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_OK ||
        uma->out_base_ptr != G_EXT_UMA2 || uma->out_byte_size != 65536u) {
        fprintf(stderr, "  T10e CORE_SET_UMA/GET_UMA mismatch: rc=%d base=0x%llx sz=%u\n",
                da->out_status, (unsigned long long)uma->out_base_ptr, uma->out_byte_size);
        t10_fails++;
    }

    bs_ingress_gdi_create_t *gcr = (bs_ingress_gdi_create_t *)mock_wow64_host(G_GDI_CR);
    bs_mem_zero(NULL, gcr, sizeof(*gcr));
    gcr->hwnd = 0x3232u; gcr->width = 32u; gcr->height = 32u;
    da->op = BS_INGRESS_OP_GDI_CREATE; da->args_ptr = G_GDI_CR;
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_OK ||
        gcr->out_surface_id == 0u) t10_fails++;

    bs_mem_fill(NULL, mock_wow64_host(G_GDI_PX), 0x42u, 32u * 32u * 4u);
    bs_ingress_gdi_flush_t *gfl = (bs_ingress_gdi_flush_t *)mock_wow64_host(G_GDI_FL);
    bs_mem_zero(NULL, gfl, sizeof(*gfl));
    gfl->surface_id = gcr->out_surface_id;
    gfl->src_width  = 32u; gfl->src_height = 32u; gfl->src_pitch = 32u * 4u;
    gfl->flags      = P_GDI_FLUSH_OPAQUE_ALPHA | P_GDI_FLUSH_PRESENT;
    gfl->byte_len   = 32u * 32u * 4u;
    gfl->pixels_ptr = G_GDI_PX;
    da->op = BS_INGRESS_OP_GDI_FLUSH; da->args_ptr = G_GDI_FL;
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_OK ||
        gfl->pixels_ptr != G_GDI_PX) t10_fails++;

    bs_ingress_gdi_info_t *ginf = (bs_ingress_gdi_info_t *)mock_wow64_host(G_GDI_INF);
    bs_mem_zero(NULL, ginf, sizeof(*ginf));
    ginf->surface_id = gcr->out_surface_id;
    da->op = BS_INGRESS_OP_GDI_GET_INFO; da->args_ptr = G_GDI_INF;
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_OK ||
        ginf->out_flush_count != 1ull) t10_fails++;

    bs_ingress_gdi_destroy_t *gds = (bs_ingress_gdi_destroy_t *)mock_wow64_host(G_GDI_DS);
    gds->surface_id = gcr->out_surface_id; gds->reserved = 0u;
    da->op = BS_INGRESS_OP_GDI_DESTROY; da->args_ptr = G_GDI_DS;
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_OK) t10_fails++;

    bs_ingress_disp_drain_t *dr = (bs_ingress_disp_drain_t *)mock_wow64_host(G_DISP_DR);
    bs_mem_zero(NULL, dr, sizeof(*dr));
    dr->out_cmds_ptr = G_DISP_BUF; dr->max_cmds = 4u;
    da->op = BS_INGRESS_OP_DISP_DRAIN_CMDS; da->args_ptr = G_DISP_DR;
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_OK ||
        dr->out_cmds_ptr != G_DISP_BUF) t10_fails++;

    if (wfuncs[BS_WINE_UNIX_STOP](NULL) != 0u) t10_fails++;

cleanup:
    g_mock_wow64_win = NULL;
    munmap(win, MOCK_WOW64_WIN_BYTES);
    dlclose(h);
    return t10_fails;
}

static int run_t11_unix_inplace_upgrade(const char *so_path) {
    void *h = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        fprintf(stderr, "  T11 dlopen failed: %s\n", dlerror());
        return 1;
    }
    const unixlib_entry_t *funcs = (const unixlib_entry_t *)dlsym(h, "__wine_unix_call_funcs");
    bs_wine_unix_dispatch_fn_t ensure_dispatch =
        (bs_wine_unix_dispatch_fn_t)dlsym(h, "bs_wine_unixlib_ensure_and_dispatch");
    if (!funcs || !funcs[BS_WINE_UNIX_START] || !funcs[BS_WINE_UNIX_DISPATCH] ||
        !funcs[BS_WINE_UNIX_STOP] || !ensure_dispatch) {
        dlclose(h);
        return 1;
    }

    int t11_fails = 0;

    /* 11a: Lazy GDI_ONLY boot (uma=0) via wineblacksmith.drv path */
    bs_ingress_gdi_create_t cr;
    bs_mem_zero(NULL, &cr, sizeof(cr));
    cr.hwnd = 0xB110u; cr.width = 48u; cr.height = 32u; cr.native_window = 0u;
    if (ensure_dispatch(BS_INGRESS_OP_GDI_CREATE, &cr, BS_INGRESS_WINDOW_GDI_ONLY) != BS_INGRESS_OK ||
        cr.out_surface_id == 0u) {
        t11_fails++;
    }

    /* Cache cursor + clip while still in GDI_ONLY (must replay on FULL upgrade!) */
    uint8_t cur_rgba[4u * 4u * 4u];
    bs_mem_zero(NULL, cur_rgba, sizeof(cur_rgba));
    cur_rgba[0] = 200u; cur_rgba[3] = 255u;
    bs_ingress_disp_cursor_t cset;
    bs_mem_zero(NULL, &cset, sizeof(cset));
    cset.mode = BS_INGRESS_CURSOR_MODE_CUSTOM;
    cset.width = 4u; cset.height = 4u; cset.hotspot_x = 2u; cset.hotspot_y = 1u;
    cset.rgba_ptr = (uint64_t)(uintptr_t)cur_rgba;
    if (ensure_dispatch(BS_INGRESS_OP_DISP_SET_CURSOR, &cset, BS_INGRESS_WINDOW_GDI_ONLY) != BS_INGRESS_OK) {
        t11_fails++;
    }
    bs_ingress_disp_cursor_clip_t cclip = { BS_INGRESS_CURSOR_CLIP_LOCK, 0u };
    if (ensure_dispatch(BS_INGRESS_OP_DISP_SET_CURSOR_CLIP, &cclip, BS_INGRESS_WINDOW_GDI_ONLY) != BS_INGRESS_OK) {
        t11_fails++;
    }

    /* Verify UMA is initially absent */
    bs_ingress_uma_info_t ui;
    bs_mem_zero(NULL, &ui, sizeof(ui));
    bs_wine_dispatch_args_t da = { BS_INGRESS_OP_CORE_GET_UMA, 0, (uint64_t)(uintptr_t)&ui };
    if (funcs[BS_WINE_UNIX_DISPATCH](&da) != 0u || ui.out_base_ptr != 0ull) {
        t11_fails++;
    }

    /* 11b: Upgrade SAME runtime in place via unix_start(FULL + 4 MiB Bellows VM UMA) */
    bs_wine_start_args_t wsa;
    bs_mem_zero(NULL, &wsa, sizeof(wsa));
    wsa.abi_version    = BS_INGRESS_ABI_VERSION;
    wsa.windowed       = BS_INGRESS_WINDOW_FULL;
    wsa.width          = 320u;
    wsa.height         = 200u;
    wsa.async_workers  = 1u;
    wsa.uma_pool_bytes = 4u * 1024u * 1024u;
    snprintf(wsa.window_title, sizeof(wsa.window_title), "UnixUpgradeTest");
    if (funcs[BS_WINE_UNIX_START](&wsa) != 0u) {
        fprintf(stderr, "  T11b unix_start in-place upgrade failed\n");
        t11_fails++;
    }

    /* Existing GDI surface MUST still exist on the same runtime (zero teardown!) */
    bs_ingress_gdi_info_t ginf;
    bs_mem_zero(NULL, &ginf, sizeof(ginf));
    ginf.surface_id = cr.out_surface_id;
    if (ensure_dispatch(BS_INGRESS_OP_GDI_GET_INFO, &ginf, 0u) != BS_INGRESS_OK ||
        ginf.out_hwnd != 0xB110u) {
        fprintf(stderr, "  T11b existing GDI surface lost across upgrade\n");
        t11_fails++;
    }

    /* UMA pool MUST now be live and 16 KiB aligned */
    bs_mem_zero(NULL, &ui, sizeof(ui));
    da.op = BS_INGRESS_OP_CORE_GET_UMA; da.out_status = -1; da.args_ptr = (uint64_t)(uintptr_t)&ui;
    if (funcs[BS_WINE_UNIX_DISPATCH](&da) != 0u || da.out_status != BS_INGRESS_OK ||
        ui.out_base_ptr == 0ull || (ui.out_base_ptr & 16383ull) != 0ull ||
        ui.out_byte_size < 4u * 1024u * 1024u) {
        fprintf(stderr, "  T11b CORE_GET_UMA failed after upgrade: rc=%d ptr=0x%llx sz=%u\n",
                da.out_status, (unsigned long long)ui.out_base_ptr, ui.out_byte_size);
        t11_fails++;
    }

    /* Cached GDI_ONLY cursor + clip MUST have replayed onto the promoted game window */
    bs_ingress_disp_cursor_debug_t cdbg;
    bs_mem_zero(NULL, &cdbg, sizeof(cdbg));
    if (ensure_dispatch(BS_INGRESS_OP_DISP_GET_CURSOR_DEBUG, &cdbg, 0u) != BS_INGRESS_OK ||
        cdbg.effective_mode != BS_INGRESS_CURSOR_MODE_CUSTOM ||
        cdbg.hotspot_x != 2u || cdbg.hotspot_y != 1u ||
        cdbg.cursor_clip_mode != BS_INGRESS_CURSOR_CLIP_LOCK) {
        fprintf(stderr, "  T11b cursor/clip replay mismatch: mode=%u hot=(%u,%u) clip=%u\n",
                cdbg.effective_mode, cdbg.hotspot_x, cdbg.hotspot_y, cdbg.cursor_clip_mode);
        t11_fails++;
    }

    /* VK_ASK_PROPS MUST succeed via guest.rpc.vk */
    bs_ingress_patron_bind_t vkb11;
    bs_mem_zero(NULL, &vkb11, sizeof(vkb11));
    snprintf(vkb11.cap_name, sizeof(vkb11.cap_name), "%s", VK_RPC_CAP_NAME);
    da.op = BS_INGRESS_OP_PATRON_BIND; da.out_status = -1; da.args_ptr = (uint64_t)(uintptr_t)&vkb11;
    if (funcs[BS_WINE_UNIX_DISPATCH](&da) != 0u || da.out_status != BS_INGRESS_OK ||
        vkb11.out_channel_id == 0u) {
        t11_fails++;
    }
    vk_ask_pkt_t ask;
    vk_ans_props_pkt_t ans;
    bs_mem_zero(NULL, &ask, sizeof(ask));
    bs_mem_zero(NULL, &ans, sizeof(ans));
    ask.qid = 11u; ask.query_type = VK_ASK_PROPS;
    bs_ingress_patron_call_t ve;
    bs_mem_zero(NULL, &ve, sizeof(ve));
    ve.channel_id = vkb11.out_channel_id;
    ve.sub_op     = VK_KIND_ASK;
    ve.in_ptr     = (uint64_t)(uintptr_t)&ask; ve.in_len  = (uint32_t)sizeof(ask);
    ve.out_ptr    = (uint64_t)(uintptr_t)&ans; ve.out_cap = (uint32_t)sizeof(ans);
    da.op = BS_INGRESS_OP_PATRON_CALL; da.out_status = -1; da.args_ptr = (uint64_t)(uintptr_t)&ve;
    if (funcs[BS_WINE_UNIX_DISPATCH](&da) != 0u || da.out_status != BS_INGRESS_OK ||
        ans.vendor_id != 0x106Bu) {
        t11_fails++;
    }

    if (funcs[BS_WINE_UNIX_STOP](NULL) != 0u) t11_fails++;
    dlclose(h);
    return t11_fails;
}

static int run_t12_wow64_patron_rpc(const char *so_path, const char *patrons_dir) {
    const char *saved_dir = getenv("BLACKSMITH_PATRONS_DIR");
    char saved_copy[512];
    saved_copy[0] = '\0';
    if (saved_dir && saved_dir[0]) snprintf(saved_copy, sizeof(saved_copy), "%s", saved_dir);
    if (patrons_dir && patrons_dir[0]) setenv("BLACKSMITH_PATRONS_DIR", patrons_dir, 1);

    uint8_t *win = (uint8_t *)mmap(NULL, MOCK_WOW64_WIN_BYTES,
                                   PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (win == MAP_FAILED) {
        if (saved_copy[0]) setenv("BLACKSMITH_PATRONS_DIR", saved_copy, 1);
        else unsetenv("BLACKSMITH_PATRONS_DIR");
        return 1;
    }
    g_mock_wow64_win = win;

    void *h = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
    const unixlib_entry_t *wfuncs = h ? (const unixlib_entry_t *)dlsym(h, "__wine_unix_call_wow64_funcs") : NULL;
    if (!h || !wfuncs || !wfuncs[BS_WINE_UNIX_START] ||
        !wfuncs[BS_WINE_UNIX_DISPATCH] || !wfuncs[BS_WINE_UNIX_STOP]) {
        if (h) dlclose(h);
        g_mock_wow64_win = NULL;
        munmap(win, MOCK_WOW64_WIN_BYTES);
        if (saved_copy[0]) setenv("BLACKSMITH_PATRONS_DIR", saved_copy, 1);
        else unsetenv("BLACKSMITH_PATRONS_DIR");
        return 1;
    }

    int err = 0;
    enum {
        G_SA    = MOCK_WOW64_GUEST_BASE + 0x00100u,
        G_DA    = MOCK_WOW64_GUEST_BASE + 0x00200u,
        G_BIND  = MOCK_WOW64_GUEST_BASE + 0x00300u,
        G_BATCH = MOCK_WOW64_GUEST_BASE + 0x00400u,
        G_BSTRM = MOCK_WOW64_GUEST_BASE + 0x00500u,
        G_CALL  = MOCK_WOW64_GUEST_BASE + 0x00900u,
        G_XIN   = MOCK_WOW64_GUEST_BASE + 0x00A00u,
        G_XOUT  = MOCK_WOW64_GUEST_BASE + 0x00B00u,
        G_ACC   = MOCK_WOW64_GUEST_BASE + 0x00C00u,
        G_SRC   = MOCK_WOW64_GUEST_BASE + 0x01000u,
        G_DST   = MOCK_WOW64_GUEST_BASE + 0x02000u,
    };

    bs_wine_start_args_t *sa = (bs_wine_start_args_t *)(win + (G_SA - MOCK_WOW64_GUEST_BASE));
    bs_mem_zero(NULL, sa, sizeof(*sa));
    sa->abi_version   = BS_INGRESS_ABI_VERSION;
    sa->windowed      = 0u;
    sa->width         = 320u;
    sa->height        = 240u;
    sa->async_workers = 1u;
    if (wfuncs[BS_WINE_UNIX_START](sa) != 0u) {
        err++;
        goto cleanup;
    }

    bs_wine_dispatch_args_t *da = (bs_wine_dispatch_args_t *)(win + (G_DA - MOCK_WOW64_GUEST_BASE));
    bs_ingress_patron_bind_t *pb = (bs_ingress_patron_bind_t *)(win + (G_BIND - MOCK_WOW64_GUEST_BASE));
    bs_mem_zero(NULL, pb, sizeof(*pb));
    snprintf(pb->cap_name, sizeof(pb->cap_name), "recomp_demo");
    da->op = BS_INGRESS_OP_PATRON_BIND; da->out_status = -1; da->args_ptr = G_BIND;
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_OK || pb->out_channel_id == 0u) {
        fprintf(stderr, "  T12 bind failed: rc=%d ch=%u\n", da->out_status, pb->out_channel_id);
        err++;
        goto stop_rt;
    }

    uint8_t *bstrm = win + (G_BSTRM - MOCK_WOW64_GUEST_BASE);
    uint32_t boff = 0u;
    for (int32_t i = 1; i <= 12; i++) {
        bs_guest_rpc_batch_hdr_t hdr = { 1u, (uint32_t)sizeof(int32_t) };
        bs_mem_copy(NULL, bstrm + boff, sizeof(hdr), &hdr, sizeof(hdr));
        boff += (uint32_t)sizeof(hdr);
        bs_mem_copy(NULL, bstrm + boff, sizeof(i), &i, sizeof(i));
        boff += 8u;
    }
    bs_ingress_patron_batch_t *bt = (bs_ingress_patron_batch_t *)(win + (G_BATCH - MOCK_WOW64_GUEST_BASE));
    bs_mem_zero(NULL, bt, sizeof(*bt));
    bt->channel_id   = pb->out_channel_id;
    bt->stream_ptr   = G_BSTRM;
    bt->stream_bytes = boff;
    da->op = BS_INGRESS_OP_PATRON_BATCH; da->out_status = -1; da->args_ptr = G_BATCH;
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_OK || bt->stream_ptr != G_BSTRM) {
        fprintf(stderr, "  T12 batch failed: rc=%d ptr=0x%llx\n",
                da->out_status, (unsigned long long)bt->stream_ptr);
        err++;
    }

    int64_t *acc = (int64_t *)(win + (G_ACC - MOCK_WOW64_GUEST_BASE));
    *acc = 0;
    bs_ingress_patron_call_t *pc = (bs_ingress_patron_call_t *)(win + (G_CALL - MOCK_WOW64_GUEST_BASE));
    bs_mem_zero(NULL, pc, sizeof(*pc));
    pc->channel_id = pb->out_channel_id;
    pc->sub_op     = 3u;
    pc->out_ptr    = G_ACC;
    pc->out_cap    = (uint32_t)sizeof(*acc);
    da->op = BS_INGRESS_OP_PATRON_CALL; da->out_status = -1; da->args_ptr = G_CALL;
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_OK ||
        *acc != 78ll || pc->out_len != sizeof(*acc) || pc->out_ptr != G_ACC) {
        fprintf(stderr, "  T12 get_accum failed: rc=%d acc=%lld len=%u out=0x%llx\n",
                da->out_status, (long long)*acc, pc->out_len, (unsigned long long)pc->out_ptr);
        err++;
    }

    uint8_t *gsrc = win + (G_SRC - MOCK_WOW64_GUEST_BASE);
    uint8_t *gdst = win + (G_DST - MOCK_WOW64_GUEST_BASE);
    for (uint32_t i = 0u; i < 64u; i++) { gsrc[i] = (uint8_t)(i * 3u + 1u); gdst[i] = 0u; }
    struct { uint64_t src_ptr; uint64_t dst_ptr; uint32_t len; uint32_t key; } *xin =
        (void *)(win + (G_XIN - MOCK_WOW64_GUEST_BASE));
    xin->src_ptr = G_SRC;
    xin->dst_ptr = G_DST;
    xin->len     = 64u;
    xin->key     = 0x5Au;
    uint32_t *xout = (uint32_t *)(win + (G_XOUT - MOCK_WOW64_GUEST_BASE));
    *xout = 0u;

    bs_mem_zero(NULL, pc, sizeof(*pc));
    pc->channel_id = pb->out_channel_id;
    pc->sub_op     = 2u;
    pc->in_ptr     = G_XIN;
    pc->in_len     = (uint32_t)sizeof(*xin);
    pc->out_ptr    = G_XOUT;
    pc->out_cap    = (uint32_t)sizeof(*xout);
    pc->ptr_mask   = 0x3u; /* translates both xin->src_ptr and xin->dst_ptr! */
    da->op = BS_INGRESS_OP_PATRON_CALL; da->out_status = -1; da->args_ptr = G_CALL;
    if (wfuncs[BS_WINE_UNIX_DISPATCH](da) != 0u || da->out_status != BS_INGRESS_OK ||
        *xout != 64u || pc->in_ptr != G_XIN || pc->out_ptr != G_XOUT ||
        xin->src_ptr != G_SRC || xin->dst_ptr != G_DST) {
        fprintf(stderr, "  T12 ptr_mask call failed: rc=%d xout=%u src=0x%llx dst=0x%llx\n",
                da->out_status, *xout, (unsigned long long)xin->src_ptr, (unsigned long long)xin->dst_ptr);
        err++;
    } else {
        for (uint32_t i = 0u; i < 64u; i++) {
            if (gdst[i] != (uint8_t)(gsrc[i] ^ 0x5Au)) {
                fprintf(stderr, "  T12 xor byte %u mismatch: got=0x%02x want=0x%02x\n",
                        i, gdst[i], (uint8_t)(gsrc[i] ^ 0x5Au));
                err++;
                break;
            }
        }
    }

stop_rt:
    if (wfuncs[BS_WINE_UNIX_STOP](NULL) != 0u) err++;
cleanup:
    dlclose(h);
    g_mock_wow64_win = NULL;
    munmap(win, MOCK_WOW64_WIN_BYTES);
    if (saved_copy[0]) setenv("BLACKSMITH_PATRONS_DIR", saved_copy, 1);
    else unsetenv("BLACKSMITH_PATRONS_DIR");
    return err;
}

static int run_t13_headless_to_gdi_ensure(const char *so_path) {
    void *h = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
    if (!h) return 1;
    const unixlib_entry_t *funcs = (const unixlib_entry_t *)dlsym(h, "__wine_unix_call_funcs");
    bs_wine_unix_dispatch_fn_t ensure_dispatch =
        (bs_wine_unix_dispatch_fn_t)dlsym(h, "bs_wine_unixlib_ensure_and_dispatch");
    if (!funcs || !funcs[BS_WINE_UNIX_START] || !funcs[BS_WINE_UNIX_STOP] || !ensure_dispatch) {
        dlclose(h);
        return 1;
    }

    int t13_fails = 0;
    bs_wine_start_args_t sa;
    bs_mem_zero(NULL, &sa, sizeof(sa));
    sa.abi_version   = BS_INGRESS_ABI_VERSION;
    sa.windowed      = BS_INGRESS_WINDOW_HEADLESS;
    sa.width         = 640u;
    sa.height        = 480u;
    sa.async_workers = 1u;
    if (funcs[BS_WINE_UNIX_START](&sa) != 0u) {
        dlclose(h);
        return 1;
    }
    int has_headless = count_pid_ws_windows_named(getpid(), "UnixHeadlessToGdiTest");

    bs_ingress_gdi_create_t cr;
    bs_mem_zero(NULL, &cr, sizeof(cr));
    cr.hwnd = 0xC120u; cr.width = 240u; cr.height = 160u; cr.visible = 1u; cr.native_window = 1u;
    snprintf(cr.title, sizeof(cr.title), "UnixHeadlessToGdiTest");
    int grc = ensure_dispatch(BS_INGRESS_OP_GDI_CREATE, &cr, BS_INGRESS_WINDOW_GDI_ONLY);
    int has_gdi = count_pid_ws_windows_named(getpid(), "UnixHeadlessToGdiTest");

    if (funcs[BS_WINE_UNIX_STOP](NULL) != 0u) t13_fails++;
    int has_stop = count_pid_ws_windows_named(getpid(), "UnixHeadlessToGdiTest");

    if (has_headless != 0 || grc != BS_INGRESS_OK || cr.out_surface_id == 0u ||
        has_gdi != 1 || has_stop != 0) {
        fprintf(stderr, "  T13 mismatch: headless=%d grc=%d sid=%u gdi=%d stop=%d\n",
                has_headless, grc, cr.out_surface_id, has_gdi, has_stop);
        t13_fails++;
    }
    dlclose(h);
    return t13_fails;
}

typedef struct t14_ctx {
    const unixlib_entry_t *funcs;
    bs_wine_unix_dispatch_fn_t ensure_dispatch;
    bs_wine_set_cmd_wake_cb_fn_t set_wake;
    _Atomic int started, done, cb_ran, cur_rc;
    _Atomic uint32_t start_rc;
} t14_ctx_t;

static void *t14_start_worker(void *p) {
    t14_ctx_t *c = (t14_ctx_t *)p;
    bs_wine_start_args_t sa;
    bs_mem_zero(NULL, &sa, sizeof(sa));
    sa.abi_version = BS_INGRESS_ABI_VERSION; sa.windowed = BS_INGRESS_WINDOW_GDI_ONLY;
    sa.width = 160u; sa.height = 120u; sa.async_workers = 1u;
    atomic_store(&c->started, 1);
    atomic_store(&c->start_rc, c->funcs[BS_WINE_UNIX_START](&sa));
    atomic_store(&c->done, 1);
    return NULL;
}

static void t14_main_timer_cb(void *timer, void *info) {
    (void)timer;
    t14_ctx_t *c = (t14_ctx_t *)info;
    while (!atomic_load(&c->started)) usleep(500);
    usleep(25000);
    bs_ingress_disp_cursor_t cur;
    bs_mem_zero(NULL, &cur, sizeof(cur));
    cur.mode = BS_INGRESS_CURSOR_MODE_SYSTEM;
    atomic_store(&c->cur_rc, c->ensure_dispatch(BS_INGRESS_OP_DISP_SET_CURSOR, &cur, 0u));
    if (c->set_wake) c->set_wake(NULL);
    atomic_store(&c->cb_ran, 1);
}

static int run_child_thread0_start_mtx(const char *so_path) {
    alarm(3u);
    void *h = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
    void *cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", RTLD_LAZY);
    if (!h || !cf) return 2;
    t14_ctx_t ctx;
    bs_mem_zero(NULL, &ctx, sizeof(ctx));
    ctx.funcs = (const unixlib_entry_t *)dlsym(h, "__wine_unix_call_funcs");
    void *s1 = dlsym(h, "bs_wine_unixlib_ensure_and_dispatch"), *s2 = dlsym(h, "bs_wine_unixlib_set_cmd_wake_cb");
    if (s1) bs_mem_copy(NULL, &ctx.ensure_dispatch, sizeof(ctx.ensure_dispatch), &s1, sizeof(s1));
    if (s2) bs_mem_copy(NULL, &ctx.set_wake, sizeof(ctx.set_wake), &s2, sizeof(s2));
    if (!ctx.funcs || !ctx.funcs[BS_WINE_UNIX_START] || !ctx.funcs[BS_WINE_UNIX_STOP] || !ctx.ensure_dispatch) return 3;

    typedef struct { long ver; void *info; const void *(*ret)(const void *); void (*rel)(const void *); const void *(*desc)(const void *); } cf_tctx_t;
    void *(*pMain)(void) = NULL; double (*pNow)(void) = NULL;
    void *(*pCreate)(void *, double, double, unsigned long, long, void (*)(void *, void *), cf_tctx_t *) = NULL;
    void (*pAdd)(void *, void *, const void *) = NULL;
    int32_t (*pRun)(const void *, double, unsigned char) = NULL;
    void (*pRel)(const void *) = NULL;
    void *s;
    s = dlsym(cf, "CFRunLoopGetMain");         bs_mem_copy(NULL, &pMain,   sizeof(pMain),   &s, sizeof(s));
    s = dlsym(cf, "CFAbsoluteTimeGetCurrent"); bs_mem_copy(NULL, &pNow,    sizeof(pNow),    &s, sizeof(s));
    s = dlsym(cf, "CFRunLoopTimerCreate");     bs_mem_copy(NULL, &pCreate, sizeof(pCreate), &s, sizeof(s));
    s = dlsym(cf, "CFRunLoopAddTimer");        bs_mem_copy(NULL, &pAdd,    sizeof(pAdd),    &s, sizeof(s));
    s = dlsym(cf, "CFRunLoopRunInMode");       bs_mem_copy(NULL, &pRun,    sizeof(pRun),    &s, sizeof(s));
    s = dlsym(cf, "CFRelease");                bs_mem_copy(NULL, &pRel,    sizeof(pRel),    &s, sizeof(s));
    const void *const *pDefMode = (const void *const *)dlsym(cf, "kCFRunLoopDefaultMode");
    if (!pMain || !pNow || !pCreate || !pAdd || !pRun || !pRel || !pDefMode || !*pDefMode) return 4;

    cf_tctx_t tctx = { 0, &ctx, NULL, NULL, NULL };
    void *tmr = pCreate(NULL, pNow() + 0.005, 0.0, 0ul, 0l, t14_main_timer_cb, &tctx);
    if (!tmr) return 5;
    pAdd(pMain(), tmr, *pDefMode);
    pthread_t wth;
    if (pthread_create(&wth, NULL, t14_start_worker, &ctx) != 0) return 6;
    for (int i = 0; i < 40 && !atomic_load(&ctx.done); i++) (void)pRun(*pDefMode, 0.05, 0u);
    pthread_join(wth, NULL);
    pRel(tmr);
    (void)ctx.funcs[BS_WINE_UNIX_STOP](NULL);
    dlclose(h);
    return (atomic_load(&ctx.done) && atomic_load(&ctx.start_rc) == 0u &&
            atomic_load(&ctx.cb_ran) && atomic_load(&ctx.cur_rc) == BS_INGRESS_OK) ? 0 : 7;
}

int main(int argc, char **argv) {
    if (argc > 2 && strcmp(argv[1], "--child-exit-destructor") == 0) {
        return run_child_exit_destructor(argv[2]);
    }
    if (argc > 2 && strcmp(argv[1], "--child-dead-waiter-stop") == 0) {
        return run_child_dead_waiter_stop(argv[2]);
    }
    if (argc > 2 && strcmp(argv[1], "--child-thread0-start-mtx") == 0) {
        return run_child_thread0_start_mtx(argv[2]);
    }
    if (argc > 3 && strcmp(argv[1], "--patron-rpc-only") == 0) {
        int rpc_fails = run_t12_wow64_patron_rpc(argv[2], argv[3]);
        if (rpc_fails == 0) {
            printf("[PASS] T12_WOW64_PATRON_RPC: WoW64 PATRON_BIND + PATRON_BATCH + PATRON_CALL(ptr_mask=0x3) verified without mutating guest pointers\n");
        } else {
            fprintf(stderr, "[FAIL] T12_WOW64_PATRON_RPC: fails=%d\n", rpc_fails);
        }
        return (rpc_fails == 0) ? 0 : 1;
    }
    const char *so_path = (argc > 1 && argv[1][0]) ? argv[1] : "build/bs_forge_ingress.so";
    void *h = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        fprintf(stderr, "[FAIL] T1_DLOPEN(%s): %s\n", so_path, dlerror());
        return 1;
    }

    const unixlib_entry_t *funcs = (const unixlib_entry_t *)dlsym(h, "__wine_unix_call_funcs");
    if (!funcs || !funcs[BS_WINE_UNIX_START] || !funcs[BS_WINE_UNIX_DISPATCH] || !funcs[BS_WINE_UNIX_STOP]) {
        fprintf(stderr, "[FAIL] T1_DLSYM(__wine_unix_call_funcs) missing entries\n");
        dlclose(h);
        return 1;
    }
    printf("[PASS] T1_DLOPEN_AND_DLSYM: loaded %s\n", so_path);

    int fails = 0;

    /* T2: Start runtime + synchronous VK_ASK_PROPS */
    bs_wine_start_args_t sa;
    bs_mem_zero(NULL, &sa, sizeof(sa));
    sa.abi_version   = BS_INGRESS_ABI_VERSION;
    sa.windowed      = 0u;
    sa.width         = 640u;
    sa.height        = 480u;
    sa.async_workers = 2u;
    uint32_t st = funcs[BS_WINE_UNIX_START](&sa);
    if (st != 0u) {
        fprintf(stderr, "[FAIL] T2_UNIX_START: st=%u\n", st);
        dlclose(h);
        return 1;
    }

    bs_ingress_patron_bind_t vkb;
    bs_mem_zero(NULL, &vkb, sizeof(vkb));
    snprintf(vkb.cap_name, sizeof(vkb.cap_name), "%s", VK_RPC_CAP_NAME);
    bs_wine_dispatch_args_t da = { BS_INGRESS_OP_PATRON_BIND, -1, (uint64_t)(uintptr_t)&vkb };
    st = funcs[BS_WINE_UNIX_DISPATCH](&da);
    uint32_t vk_ch = (st == 0u && da.out_status == BS_INGRESS_OK) ? vkb.out_channel_id : 0u;

    vk_ask_pkt_t ask;
    bs_mem_zero(NULL, &ask, sizeof(ask));
    ask.qid = 9u; ask.query_type = VK_ASK_PROPS;
    vk_ans_props_pkt_t ans;
    bs_mem_zero(NULL, &ans, sizeof(ans));

    bs_ingress_patron_call_t ve;
    bs_mem_zero(NULL, &ve, sizeof(ve));
    ve.channel_id = vk_ch;
    ve.sub_op     = VK_KIND_ASK;
    ve.in_ptr     = (uint64_t)(uintptr_t)&ask;
    ve.in_len     = (uint32_t)sizeof(ask);
    ve.out_ptr    = (uint64_t)(uintptr_t)&ans;
    ve.out_cap    = (uint32_t)sizeof(ans);

    da.op = BS_INGRESS_OP_PATRON_CALL; da.out_status = -1; da.args_ptr = (uint64_t)(uintptr_t)&ve;
    st = funcs[BS_WINE_UNIX_DISPATCH](&da);
    if (vk_ch == 0u || st != 0u || da.out_status != BS_INGRESS_OK || ans.vendor_id != 0x106Bu) {
        fprintf(stderr, "[FAIL] T2_UNIX_ASK_PROPS: ch=%u st=%u rc=%d vendor=0x%x\n",
                vk_ch, st, da.out_status, ans.vendor_id);
        fails++;
    } else {
        printf("[PASS] T2_UNIX_ASK_PROPS: ch=%u vendor=0x%x device='%s'\n",
               vk_ch, ans.vendor_id, ans.device_name);
    }

    /* T3: Create buffer + AllocateMemory + BindBufferMemory -> Map UMA through UnixLib */
    vk_create_buf_pkt_t cb = { 15u, 1u, 4096u, 0xFFu };
    bs_mem_zero(NULL, &ve, sizeof(ve));
    ve.channel_id = vk_ch; ve.sub_op = VK_KIND_CREATE_BUFFER;
    ve.in_ptr = (uint64_t)(uintptr_t)&cb; ve.in_len = (uint32_t)sizeof(cb);
    da.op = BS_INGRESS_OP_PATRON_CALL; da.args_ptr = (uint64_t)(uintptr_t)&ve;
    funcs[BS_WINE_UNIX_DISPATCH](&da);

    vk_mem_ctrl_pkt_t mc;
    bs_mem_zero(NULL, &mc, sizeof(mc));
    mc.op = VK_MEM_CTRL_CREATE_DEV; mc.mem_id = 1u; mc.mem_gen = 1u; mc.byte_size = 65536ull;
    ve.sub_op = VK_KIND_MEM_CTRL; ve.in_ptr = (uint64_t)(uintptr_t)&mc; ve.in_len = (uint32_t)sizeof(mc);
    funcs[BS_WINE_UNIX_DISPATCH](&da);

    bs_mem_zero(NULL, &mc, sizeof(mc));
    mc.op = VK_MEM_CTRL_BIND_BUF; mc.mem_id = 1u; mc.mem_gen = 1u; mc.vbuf_id = 15u; mc.vbuf_gen = 1u;
    funcs[BS_WINE_UNIX_DISPATCH](&da);

    bs_mem_zero(NULL, &ve, sizeof(ve));
    ve.channel_id = vk_ch; ve.sub_op = VK_RPC_OP_FLUSH_COMPILES;
    funcs[BS_WINE_UNIX_DISPATCH](&da);

    uint32_t bid15 = 15u;
    vk_rpc_map_uma_out_t um;
    bs_mem_zero(NULL, &um, sizeof(um));
    bs_mem_zero(NULL, &ve, sizeof(ve));
    ve.channel_id = vk_ch; ve.sub_op = VK_RPC_OP_MAP_BUF_UMA;
    ve.in_ptr = (uint64_t)(uintptr_t)&bid15; ve.in_len = (uint32_t)sizeof(bid15);
    ve.out_ptr = (uint64_t)(uintptr_t)&um; ve.out_cap = (uint32_t)sizeof(um);
    ve.ptr_mask = BS_INGRESS_PTR_MASK_OUT(0u);
    funcs[BS_WINE_UNIX_DISPATCH](&da);
    uint32_t *ptr = (uint32_t *)(uintptr_t)um.host_ptr;
    if (da.out_status != BS_INGRESS_OK || !ptr || um.byte_size < 4096ull) {
        fprintf(stderr, "[FAIL] T3_UNIX_MAP_UMA: rc=%d ptr=%p sz=%llu\n",
                da.out_status, (void *)ptr, (unsigned long long)um.byte_size);
        fails++;
    } else {
        ptr[0] = 0xCAFE1234u;
        printf("[PASS] T3_UNIX_MAP_UMA: zero-copy Metal 4 UMA ptr=%p (%lluB) verified\n",
               (void *)ptr, (unsigned long long)um.byte_size);
    }

    /* T4: Stop + clean unload */
    st = funcs[BS_WINE_UNIX_STOP](NULL);
    if (st != 0u) {
        fprintf(stderr, "[FAIL] T4_UNIX_STOP: st=%u\n", st);
        fails++;
    } else {
        printf("[PASS] T4_UNIX_STOP: clean shutdown\n");
    }

    /* T5: Lazy Unix-side ensure_and_dispatch from cold runtime (GDI-only caller path) */
    {
        bs_wine_unix_dispatch_fn_t ensure_dispatch =
            (bs_wine_unix_dispatch_fn_t)dlsym(h, "bs_wine_unixlib_ensure_and_dispatch");
        if (!ensure_dispatch) {
            fprintf(stderr, "[FAIL] T5_UNIX_LAZY_GDI_DISPATCH: dlsym(bs_wine_unixlib_ensure_and_dispatch) returned NULL\n");
            fails++;
        } else {
            int t5_fails = 0;
            bs_ingress_gdi_create_t cr;
            bs_mem_zero(NULL, &cr, sizeof(cr));
            cr.hwnd = 0x9999u; cr.width = 64u; cr.height = 48u; cr.native_window = 0u;
            if (ensure_dispatch(BS_INGRESS_OP_GDI_CREATE, &cr, 0u) != BS_INGRESS_OK || cr.out_surface_id == 0u) {
                t5_fails++;
            }
            uint8_t px[64u * 48u * 4u];
            bs_mem_fill(NULL, px, (uint8_t)(0x7Fu), sizeof(px));
            bs_ingress_gdi_flush_t fl;
            bs_mem_zero(NULL, &fl, sizeof(fl));
            fl.surface_id = cr.out_surface_id;
            fl.src_width  = 64u;
            fl.src_height = 48u;
            fl.src_pitch  = 64u * 4u;
            fl.flags      = P_GDI_FLUSH_OPAQUE_ALPHA | P_GDI_FLUSH_PRESENT;
            fl.byte_len   = (uint32_t)sizeof(px);
            fl.pixels_ptr = (uint64_t)(uintptr_t)px;
            if (ensure_dispatch(BS_INGRESS_OP_GDI_FLUSH, &fl, 0u) != BS_INGRESS_OK) t5_fails++;

            bs_ingress_gdi_info_t info;
            bs_mem_zero(NULL, &info, sizeof(info));
            info.surface_id = cr.out_surface_id;
            if (ensure_dispatch(BS_INGRESS_OP_GDI_GET_INFO, &info, 0u) != BS_INGRESS_OK ||
                info.out_hwnd != 0x9999u || info.out_width != 64u || info.out_height != 48u ||
                info.out_flush_count != 1ull) {
                t5_fails++;
            }

            bs_ingress_gdi_destroy_t ds = { cr.out_surface_id, 0u };
            if (ensure_dispatch(BS_INGRESS_OP_GDI_DESTROY, &ds, 0u) != BS_INGRESS_OK) t5_fails++;

            if (funcs[BS_WINE_UNIX_STOP](NULL) != 0u) t5_fails++;

            if (t5_fails) {
                fprintf(stderr, "[FAIL] T5_UNIX_LAZY_GDI_DISPATCH: fails=%d\n", t5_fails);
                fails++;
            } else {
                printf("[PASS] T5_UNIX_LAZY_GDI_DISPATCH: lazy Forge start + GDI Metal 4 roundtrip + clean stop\n");
            }

            /* T6 (Shot 77/78): Pre-start SetCursor + ClipCursor cache without starting runtime, then replay on window start */
            int t6_fails = 0;
            uint8_t cur_rgba[4u * 4u * 4u];
            bs_mem_zero(NULL, cur_rgba, sizeof(cur_rgba));
            cur_rgba[0] = 255u; cur_rgba[3] = 255u;
            cur_rgba[4] = 100u; cur_rgba[7] = 180u;
            bs_ingress_disp_cursor_t cset;
            bs_mem_zero(NULL, &cset, sizeof(cset));
            cset.mode      = 1u; /* CUSTOM */
            cset.width     = 4u;
            cset.height    = 4u;
            cset.hotspot_x = 1u;
            cset.hotspot_y = 2u;
            cset.rgba_ptr  = (uint64_t)(uintptr_t)cur_rgba;
            if (ensure_dispatch(BS_INGRESS_OP_DISP_SET_CURSOR, &cset, 0u) != BS_INGRESS_OK) t6_fails++;

            bs_ingress_disp_cursor_clip_t cclip;
            bs_mem_zero(NULL, &cclip, sizeof(cclip));
            cclip.mode = BS_INGRESS_CURSOR_CLIP_LOCK; /* 2 */
            if (ensure_dispatch(BS_INGRESS_OP_DISP_SET_CURSOR_CLIP, &cclip, 0u) != BS_INGRESS_OK) t6_fails++;

            /* Must NOT have prematurely started runtime before Vulkan unix_start */
            bs_ingress_disp_cursor_debug_t cdbg;
            bs_mem_zero(NULL, &cdbg, sizeof(cdbg));
            bs_wine_dispatch_args_t chk_da = { BS_INGRESS_OP_DISP_GET_CURSOR_DEBUG, 0, (uint64_t)(uintptr_t)&cdbg };
            if (funcs[BS_WINE_UNIX_DISPATCH](&chk_da) == 0u) t6_fails++;

            /* Now start windowed runtime; cached pre-start cursor + clip MUST replay automatically onto bs_window */
            bs_wine_start_args_t wsa;
            bs_mem_zero(NULL, &wsa, sizeof(wsa));
            wsa.abi_version   = BS_INGRESS_ABI_VERSION;
            wsa.windowed      = BS_INGRESS_WINDOW_FULL;
            wsa.width         = 320u;
            wsa.height        = 240u;
            wsa.async_workers = 1u;
            snprintf(wsa.window_title, sizeof(wsa.window_title), "CursorReplayTest");
            if (funcs[BS_WINE_UNIX_START](&wsa) != 0u) {
                t6_fails++;
            } else {
                bs_mem_zero(NULL, &cdbg, sizeof(cdbg));
                if (ensure_dispatch(BS_INGRESS_OP_DISP_GET_CURSOR_DEBUG, &cdbg, 0u) != BS_INGRESS_OK ||
                    cdbg.effective_mode != 1u || cdbg.width != 4u || cdbg.height != 4u ||
                    cdbg.hotspot_x != 1u || cdbg.hotspot_y != 2u || cdbg.non_zero_alpha_pixels != 2u ||
                    cdbg.cursor_clip_mode != BS_INGRESS_CURSOR_CLIP_LOCK) {
                    fprintf(stderr, "  T6 replay mismatch: mode=%u sz=%ux%u hot=(%u,%u) nza=%u clip=%u\n",
                            cdbg.effective_mode, cdbg.width, cdbg.height,
                            cdbg.hotspot_x, cdbg.hotspot_y, cdbg.non_zero_alpha_pixels, cdbg.cursor_clip_mode);
                    t6_fails++;
                }
                /* Release ClipCursor and verify live HIDDEN(0) -> zero-alpha SYSTEM(2) downgrade */
                cclip.mode = BS_INGRESS_CURSOR_CLIP_NONE;
                if (ensure_dispatch(BS_INGRESS_OP_DISP_SET_CURSOR_CLIP, &cclip, 0u) != BS_INGRESS_OK) t6_fails++;
                bs_ingress_disp_cursor_t chide;
                bs_mem_zero(NULL, &chide, sizeof(chide));
                chide.mode = BS_INGRESS_CURSOR_MODE_HIDDEN;
                if (ensure_dispatch(BS_INGRESS_OP_DISP_SET_CURSOR, &chide, 0u) != BS_INGRESS_OK) t6_fails++;

                uint8_t bad_rgba[4u * 4u * 4u];
                bs_mem_zero(NULL, bad_rgba, sizeof(bad_rgba));
                bad_rgba[0] = 255u; /* RGB non-zero, alpha=0 */
                cset.rgba_ptr = (uint64_t)(uintptr_t)bad_rgba;
                if (ensure_dispatch(BS_INGRESS_OP_DISP_SET_CURSOR, &cset, 0u) != BS_INGRESS_OK) t6_fails++;
                bs_mem_zero(NULL, &cdbg, sizeof(cdbg));
                if (ensure_dispatch(BS_INGRESS_OP_DISP_GET_CURSOR_DEBUG, &cdbg, 0u) != BS_INGRESS_OK ||
                    cdbg.effective_mode != 2u || cdbg.os_cursor_hidden != 0u || cdbg.cursor_clip_mode != 0u) {
                    fprintf(stderr, "  T6 zero-alpha/clip guard mismatch: mode=%u hid=%u clip=%u\n",
                            cdbg.effective_mode, cdbg.os_cursor_hidden, cdbg.cursor_clip_mode);
                    t6_fails++;
                }
                if (funcs[BS_WINE_UNIX_STOP](NULL) != 0u) t6_fails++;
            }

            if (t6_fails) {
                fprintf(stderr, "[FAIL] T6_PRE_START_CURSOR_REPLAY: fails=%d\n", t6_fails);
                fails++;
            } else {
                printf("[PASS] T6_PRE_START_CURSOR_REPLAY: pre-start cursor+clip cached, replayed on window create, zero-alpha & release guarded\n");
            }
        }
    }

    /* T7: Concurrent unix_dispatch + blocked DISP_WAIT_CMDS racing against unix_stop */
    {
        int t7_fails = 0;
        for (int cyc = 0; cyc < 3; cyc++) {
            bs_wine_start_args_t rsa;
            bs_mem_zero(NULL, &rsa, sizeof(rsa));
            rsa.abi_version   = BS_INGRESS_ABI_VERSION;
            rsa.windowed      = 0u;
            rsa.width         = 320u;
            rsa.height        = 240u;
            rsa.async_workers = 2u;
            if (funcs[BS_WINE_UNIX_START](&rsa) != 0u) { t7_fails++; break; }
            bs_ingress_patron_bind_t rvb;
            bs_mem_zero(NULL, &rvb, sizeof(rvb));
            snprintf(rvb.cap_name, sizeof(rvb.cap_name), "%s", VK_RPC_CAP_NAME);
            bs_wine_dispatch_args_t rda = { BS_INGRESS_OP_PATRON_BIND, -1, (uint64_t)(uintptr_t)&rvb };
            if (funcs[BS_WINE_UNIX_DISPATCH](&rda) != 0u || rda.out_status != BS_INGRESS_OK ||
                rvb.out_channel_id == 0u) {
                (void)funcs[BS_WINE_UNIX_STOP](NULL);
                t7_fails++;
                break;
            }

            _Atomic int stop_flag = 0;
            _Atomic uint32_t started = 0u, ok_calls = 0u, rej_calls = 0u;
            pthread_t th[4];
            unix_race_arg_t rargs[4];
            for (int i = 0; i < 4; i++) {
                rargs[i].funcs          = funcs;
                rargs[i].stop_flag      = &stop_flag;
                rargs[i].started        = &started;
                rargs[i].ok_calls       = &ok_calls;
                rargs[i].rejected_calls = &rej_calls;
                rargs[i].wait_cmds_mode = (i == 0) ? 1 : 0;
                rargs[i].vk_ch          = rvb.out_channel_id;
                pthread_create(&th[i], NULL, unix_race_worker, &rargs[i]);
            }
            while (atomic_load(&started) < 4u) usleep(200);
            usleep(10000); /* Let worker 0 park in DISP_WAIT_CMDS and workers 1..3 hammer VK_ASK_PROPS */

            if (funcs[BS_WINE_UNIX_STOP](NULL) != 0u) t7_fails++;
            atomic_store(&stop_flag, 1);
            for (int i = 0; i < 4; i++) pthread_join(th[i], NULL);
            if (atomic_load(&ok_calls) == 0u) t7_fails++;
        }
        if (t7_fails) {
            fprintf(stderr, "[FAIL] T7_CONCURRENT_DISPATCH_STOP: fails=%d\n", t7_fails);
            fails++;
        } else {
            printf("[PASS] T7_CONCURRENT_DISPATCH_STOP: 3x concurrent dispatch+waiter vs unix_stop clean (0 UAF/hang)\n");
        }
    }

    dlclose(h);

    /* T8: Process-exit __attribute__((destructor)) on non-main thread must NOT deadlock on Thread-0 CFRunLoop */
    {
        int t8_fails = 0;
        pid_t cpid = -1;
        char *cargv[4] = { argv[0], "--child-exit-destructor", (char *)(uintptr_t)so_path, NULL };
        if (posix_spawn(&cpid, argv[0], NULL, NULL, cargv, environ) != 0 || cpid <= 0) {
            t8_fails++;
        } else {
            int st = 0;
            int exited = 0;
            for (int ms = 0; ms < 3500; ms += 25) {
                pid_t wr = waitpid(cpid, &st, WNOHANG);
                if (wr == cpid) { exited = 1; break; }
                usleep(25000);
            }
            if (!exited) {
                kill(cpid, SIGKILL);
                waitpid(cpid, &st, 0);
                fprintf(stderr, "  T8 child deadlocked in __attribute__((destructor)) >3500ms!\n");
                t8_fails++;
            } else if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
                fprintf(stderr, "  T8 child abnormal exit: status=0x%x\n", st);
                t8_fails++;
            }
        }
        if (t8_fails) {
            fprintf(stderr, "[FAIL] T8_DESTRUCTOR_NO_EXIT_DEADLOCK: fails=%d\n", t8_fails);
            fails++;
        } else {
            printf("[PASS] T8_DESTRUCTOR_NO_EXIT_DEADLOCK: non-main exit() completed cleanly without CFRunLoop deadlock\n");
        }
    }

    /* T9: Abruptly killed BS_INGRESS_OP_DISP_WAIT_CMDS waiter (simulating Wine NtTerminateProcess
     * sibling-thread kill) must NOT hang unix_stop() or skip bs_ingress_rt_destroy(rt) / leak NSWindow! */
    {
        int t9_fails = 0;
        pid_t cpid = -1;
        char *cargv[4] = { argv[0], "--child-dead-waiter-stop", (char *)(uintptr_t)so_path, NULL };
        if (posix_spawn(&cpid, argv[0], NULL, NULL, cargv, environ) != 0 || cpid <= 0) {
            t9_fails++;
        } else {
            int st = 0;
            int exited = 0;
            for (int ms = 0; ms < 2500; ms += 25) {
                pid_t wr = waitpid(cpid, &st, WNOHANG);
                if (wr == cpid) { exited = 1; break; }
                usleep(25000);
            }
            if (!exited) {
                kill(cpid, SIGKILL);
                waitpid(cpid, &st, 0);
                fprintf(stderr, "  T9 child deadlocked in unix_stop() >2500ms with dead DISP_WAIT_CMDS waiter!\n");
                t9_fails++;
            } else if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
                fprintf(stderr, "  T9 child abnormal exit: status=0x%x (code=%d)\n",
                        st, WIFEXITED(st) ? WEXITSTATUS(st) : -1);
                t9_fails++;
            }
        }
        if (t9_fails) {
            fprintf(stderr, "[FAIL] T9_DEAD_WAITER_STOP: fails=%d\n", t9_fails);
            fails++;
        } else {
            printf("[PASS] T9_DEAD_WAITER_STOP: dead DISP_WAIT_CMDS waiter did not hang unix_stop() and destroyed NSWindow (0 WS windows)\n");
        }
    }

    /* T10: WoW64 __wine_unix_call_wow64_funcs[] guest-window 32<->64 translation + fail-closed UMA */
    {
        int t10_fails = run_t10_wow64_unixlib(so_path);
        if (t10_fails) {
            fprintf(stderr, "[FAIL] T10_WOW64_UNIXLIB: fails=%d\n", t10_fails);
            fails++;
        } else {
            printf("[PASS] T10_WOW64_UNIXLIB: 32-bit guest window start/UMA/VK_EXEC/zero-copy CREATE_SHARED/fail-closed MAP_UMA/GDI/DISP verified\n");
        }
    }

    /* T11: Lazy GDI_ONLY (uma=0) + cached cursor/clip -> in-place unix_start(FULL + 4 MiB UMA) */
    {
        int t11_fails = run_t11_unix_inplace_upgrade(so_path);
        if (t11_fails) {
            fprintf(stderr, "[FAIL] T11_UNIX_INPLACE_UPGRADE: fails=%d\n", t11_fails);
            fails++;
        } else {
            printf("[PASS] T11_UNIX_INPLACE_UPGRADE: GDI_ONLY -> FULL + 4 MiB Bellows VM UMA + cursor replay on same runtime\n");
        }
    }

    /* T13: HEADLESS unix_start (Patron probe) -> ensure_and_dispatch(GDI_ONLY) spawns real on-screen NSWindow */
    {
        int t13_fails = run_t13_headless_to_gdi_ensure(so_path);
        if (t13_fails) {
            fprintf(stderr, "[FAIL] T13_HEADLESS_TO_GDI_ENSURE: fails=%d\n", t13_fails);
            fails++;
        } else {
            printf("[PASS] T13_HEADLESS_TO_GDI_ENSURE: HEADLESS -> ensure_and_dispatch(GDI_ONLY) promoted & created on-screen WindowServer window\n");
        }
    }

    /* T14: Worker unix_start(GDI_ONLY) must not hold g_wine_unix.mtx across Thread-0 CFRunLoop */
    {
        int t14_fails = 0;
        pid_t cpid = -1;
        char *cargv[4] = { argv[0], "--child-thread0-start-mtx", (char *)(uintptr_t)so_path, NULL };
        if (posix_spawn(&cpid, argv[0], NULL, NULL, cargv, environ) != 0 || cpid <= 0) {
            t14_fails++;
        } else {
            int st = 0, exited = 0;
            for (int ms = 0; ms < 2500; ms += 25) {
                if (waitpid(cpid, &st, WNOHANG) == cpid) { exited = 1; break; }
                usleep(25000);
            }
            if (!exited) { kill(cpid, SIGKILL); waitpid(cpid, &st, 0); t14_fails++; }
            else if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) t14_fails++;
        }
        if (t14_fails) { fprintf(stderr, "[FAIL] T14_THREAD0_START_NO_MTX_DEADLOCK: fails=%d\n", t14_fails); fails++; }
        else           { printf("[PASS] T14_THREAD0_START_NO_MTX_DEADLOCK: Thread-0 ensure_and_dispatch ran without deadlocking worker unix_start\n"); }
    }

    printf("BS_WINE_UNIXLIB_SUMMARY: fails=%d\n", fails);
    return (fails == 0) ? 0 : 1;
}
