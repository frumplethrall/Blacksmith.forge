/*
 * Blacksmith/forge/tests/test_bs_forge_host.c
 * Pure-C23 automated test suite for the encapsulated Forge Host (bs_forge):
 *   T1: Lifecycle + Option A "forge.resource.v1" doorway (creates real Metal 4 buffer!)
 *   T2: Subsystem registration + duplicate subsys_id rejection
 *   T3: Cross-subsystem service discovery via bs_forge_lookup_service() (zero globals)
 *   T4: Event routing to multiple subsystems via bs_forge_dispatch_event() + svc->emit_event()
 *   T5: Multi-producer parallel P-core async worker pool (4 producer threads x 64 jobs) + flush
 *   T6: Multi-instance bs_forge_t isolation (proves 0 mutable globals)
 */
#include "bs_forge.h"
#include "bs_core.h"
#include "bs_core_shader_contract.h"
#include "bs_bellows_mem_ops.h"
#include "bs_forge_display_contract.h"
#include "bs_forge_frame_contract.h"
#include "bs_forge_resource_contract.h"
#include "bs_forge_sync_contract.h"
#include "bs_forge_temper_contract.h"
#include "bs_forge_window_contract.h"
#include "bs_bellows_os.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SUBSYS_ID_ALPHA 0x1001u
#define SUBSYS_ID_BETA  0x1002u

typedef struct alpha_service_v1 {
    uint32_t size;
    int (*add_and_record)(void *ctx, int a, int b);
    void *ctx;
} alpha_service_v1_t;

typedef struct alpha_ctx {
    bs_forge_services_v1_t svc;
    alpha_service_v1_t     api;
    uint32_t               events_seen;
    uint32_t               last_event_kind;
    uint32_t               async_jobs_done;
    uint64_t               async_payload_sum;
    uint32_t               conc_now;
    uint32_t               conc_peak;
    int                    add_calls;
    int                    core_buf_ok;
    int                    consume_events;
} alpha_ctx_t;

static int alpha_add_fn(void *ctx, int a, int b) {
    alpha_ctx_t *st = (alpha_ctx_t *)ctx;
    __atomic_fetch_add(&st->add_calls, 1, __ATOMIC_RELAXED);
    return a + b;
}

static int alpha_init(const bs_forge_services_v1_t *svc, void **out_ctx) {
    alpha_ctx_t *st = (alpha_ctx_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*st));
    if (!st) return BS_FORGE_ERR_NOMEM;
    st->svc = *svc;
    st->api.size = (uint32_t)sizeof(st->api);
    st->api.add_and_record = alpha_add_fn;
    st->api.ctx = st;

    /* Exercise real boot-published "forge.resource.v1" doorway if core is provided */
    const bs_forge_resource_service_v1_t *rs = bs_forge_lookup_resource_v1(svc);
    if (rs && rs->res && rs->vt && rs->vt->create_buf && rs->vt->get_buf_meta && rs->vt->destroy_buf) {
        uint32_t seed = 0xCAFEBABEu;
        bs_buf_id bid = rs->vt->create_buf(rs->res, 256ull, &seed, sizeof(seed));
        if (BS_BUF_ID_IS_VALID(bid)) {
            bs_core_res_meta_t bm;
            bs_mem_zero(NULL, &bm, sizeof(bm));
            if (rs->vt->get_buf_meta(rs->res, bid, &bm) && bm.cpu_ptr &&
                *(const uint32_t *)bm.cpu_ptr == 0xCAFEBABEu) {
                st->core_buf_ok = 1;
            }
            rs->vt->destroy_buf(rs->res, bid, 0ull);
        }
    }
    *out_ctx = st;
    return BS_FORGE_OK;
}

static void alpha_shutdown(void *ctx) {
    bs_mem_host_free(NULL, ctx);
}

static int alpha_on_event(void *ctx, uint32_t event_kind, const void *body, uint32_t len) {
    alpha_ctx_t *st = (alpha_ctx_t *)ctx;
    (void)body; (void)len;
    __atomic_fetch_add(&st->events_seen, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&st->last_event_kind, event_kind, __ATOMIC_RELEASE);
    return st->consume_events ? BS_FORGE_CONSUMED : BS_FORGE_OK;
}

static int alpha_on_async(void *ctx, uint32_t job_kind, const void *data, uint32_t len) {
    alpha_ctx_t *st = (alpha_ctx_t *)ctx;
    if (job_kind == 99u) {
        uint32_t cur = __atomic_fetch_add(&st->conc_now, 1u, __ATOMIC_ACQ_REL) + 1u;
        uint32_t pk  = __atomic_load_n(&st->conc_peak, __ATOMIC_ACQUIRE);
        while (cur > pk && !__atomic_compare_exchange_n(&st->conc_peak, &pk, cur, 1, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {}
        usleep(35000);
        __atomic_fetch_sub(&st->conc_now, 1u, __ATOMIC_ACQ_REL);
    }
    if (data && len == sizeof(uint32_t)) {
        uint32_t v = 0u;
        bs_mem_copy(NULL, &v, sizeof(v), data, sizeof(v));
        __atomic_fetch_add(&st->async_payload_sum, (uint64_t)v, __ATOMIC_RELAXED);
    }
    __atomic_fetch_add(&st->async_jobs_done, 1u, __ATOMIC_RELAXED);
    return BS_FORGE_OK;
}

static void *alpha_query_service(void *ctx, const char *service_name) {
    alpha_ctx_t *st = (alpha_ctx_t *)ctx;
    if (service_name && strcmp(service_name, "alpha.v1") == 0) {
        return &st->api;
    }
    return NULL;
}

static const bs_forge_services_contract_v1_t *get_alpha_abi(void) {
    static const bs_forge_services_contract_v1_t kAbi = {
        (uint32_t)sizeof(bs_forge_services_contract_v1_t),
        BS_FORGE_ABI_VERSION,
        SUBSYS_ID_ALPHA,
        "alpha.v1",
        alpha_init,
        alpha_shutdown,
        alpha_on_event,
        alpha_on_async,
        alpha_query_service,
        BS_FORGE_PRIO_NORMAL,
        0u,
        "Alpha Test Patron",
    };
    return &kAbi;
}

typedef struct beta_ctx {
    bs_forge_services_v1_t svc;
    uint32_t               events_seen;
    int                    sum_from_alpha;
} beta_ctx_t;

static int beta_init(const bs_forge_services_v1_t *svc, void **out_ctx) {
    beta_ctx_t *st = (beta_ctx_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*st));
    if (!st) return BS_FORGE_ERR_NOMEM;
    st->svc = *svc;
    *out_ctx = st;
    return BS_FORGE_OK;
}

static void beta_shutdown(void *ctx) {
    bs_mem_host_free(NULL, ctx);
}

static int beta_on_event(void *ctx, uint32_t event_kind, const void *body, uint32_t len) {
    beta_ctx_t *st = (beta_ctx_t *)ctx;
    (void)body; (void)len;
    __atomic_fetch_add(&st->events_seen, 1u, __ATOMIC_RELAXED);
    if (event_kind == BS_FORGE_EVENT_USER_BASE + 1u) {
        alpha_service_v1_t *alpha = (alpha_service_v1_t *)st->svc.lookup_service(st->svc.host_ctx, "alpha.v1");
        if (alpha && alpha->add_and_record) {
            st->sum_from_alpha = alpha->add_and_record(alpha->ctx, 19, 23);
        }
    }
    return BS_FORGE_OK;
}

static void *beta_query_service(void *ctx, const char *service_name) {
    if (service_name && strcmp(service_name, "beta.state") == 0) {
        return ctx;
    }
    return NULL;
}

static const bs_forge_services_contract_v1_t *get_beta_abi(void) {
    static const bs_forge_services_contract_v1_t kAbi = {
        (uint32_t)sizeof(bs_forge_services_contract_v1_t),
        BS_FORGE_ABI_VERSION,
        SUBSYS_ID_BETA,
        "beta.v1",
        beta_init,
        beta_shutdown,
        beta_on_event,
        NULL,
        beta_query_service,
        BS_FORGE_PRIO_NORMAL,
        0u,
        "Beta Test Patron",
    };
    return &kAbi;
}

typedef struct prod_arg {
    bs_forge_t *forge;
    uint32_t    tid;
} prod_arg_t;

static void *producer_fn(void *arg) {
    prod_arg_t *pa = (prod_arg_t *)arg;
    for (uint32_t i = 1u; i <= 64u; i++) {
        uint32_t val = pa->tid * 1000u + i;
        (void)bs_forge_submit_async(pa->forge, SUBSYS_ID_ALPHA, 1u, &val, sizeof(val));
    }
    return NULL;
}

static int auth_dummy_init_vk(const bs_forge_services_v1_t *svc, void **out_ctx) {
    uint32_t *tok = (uint32_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*tok));
    if (!tok) return BS_FORGE_ERR_NOMEM;
    *tok = 0x1111u;
    bs_cap_desc_v1_t c = { (uint32_t)sizeof(c), BS_CAP_DOMAIN_DRIVER, "driver.vk", "vk.1.4",
                           BS_CAP_VERSION(1u, 4u, 0u), BS_CAP_PRIO_BUILTIN, 1u, 0u, tok };
    (void)svc->register_capability(svc->host_ctx, svc->self_service_id, &c);
    *out_ctx = tok;
    return BS_FORGE_OK;
}
static int auth_dummy_init_d3d10(const bs_forge_services_v1_t *svc, void **out_ctx) {
    uint32_t *tok = (uint32_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*tok));
    if (!tok) return BS_FORGE_ERR_NOMEM;
    *tok = 0x2222u;
    bs_cap_desc_v1_t c = { (uint32_t)sizeof(c), BS_CAP_DOMAIN_DRIVER, "driver.d3d10", "d3d10.native.1.0",
                           BS_CAP_VERSION(1u, 0u, 0u), BS_CAP_PRIO_BUILTIN, 1u, 0u, tok };
    (void)svc->register_capability(svc->host_ctx, svc->self_service_id, &c);
    *out_ctx = tok;
    return BS_FORGE_OK;
}
static int auth_dummy_init_dxvk(const bs_forge_services_v1_t *svc, void **out_ctx) {
    uint32_t *tok = (uint32_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*tok));
    if (!tok) return BS_FORGE_ERR_NOMEM;
    *tok = 0x3333u;
    const char *caps[3] = { "driver.d3d9", "driver.d3d10", "driver.d3d11" };
    for (uint32_t i = 0u; i < 3u; i++) {
        bs_cap_desc_v1_t c = { (uint32_t)sizeof(c), BS_CAP_DOMAIN_DRIVER, caps[i], "dxvk.2.0",
                               BS_CAP_VERSION(2u, 0u, 0u), BS_CAP_PRIO_BUILTIN, 1u, 0u, tok };
        (void)svc->register_capability(svc->host_ctx, svc->self_service_id, &c);
    }
    *out_ctx = tok;
    return BS_FORGE_OK;
}
static void auth_dummy_shutdown(void *ctx) { bs_mem_host_free(NULL, ctx); }

static int cap_fail_init(const bs_forge_services_v1_t *svc, void **out_ctx) {
    (void)out_ctx;
    static const int kDummyCast = 1;
    if (svc && svc->register_capability) {
        bs_cap_desc_v1_t d = {
            (uint32_t)sizeof(bs_cap_desc_v1_t), BS_CAP_DOMAIN_CAST,
            "cast.vol", "cast.vol.failed.9.9", BS_CAP_VERSION(9u, 9u, 0u),
            BS_CAP_PRIO_OVERRIDE, 1u, 0u, (void *)(uintptr_t)&kDummyCast
        };
        (void)svc->register_capability(svc->host_ctx, svc->self_service_id, &d);
    }
    return BS_FORGE_ERR_NOMEM;
}

static void cap_fail_shutdown(void *ctx) { (void)ctx; }

/* ---- T16: Kind 5A hardening helpers (re-entrant callback + dup-ID race + prio overlay) ---- */
typedef struct t16_ovl_ctx {
    uint32_t hits;
    int      consume;
} t16_ovl_ctx_t;

static int t16_ovl_init(const bs_forge_services_v1_t *svc, void **out_ctx) {
    (void)svc;
    t16_ovl_ctx_t *st = (t16_ovl_ctx_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*st));
    if (!st) return BS_FORGE_ERR_NOMEM;
    *out_ctx = st;
    return BS_FORGE_OK;
}
static void t16_ovl_shutdown(void *ctx) { bs_mem_host_free(NULL, ctx); }
static int t16_ovl_on_event(void *ctx, uint32_t kind, const void *body, uint32_t len) {
    (void)kind; (void)body; (void)len;
    t16_ovl_ctx_t *st = (t16_ovl_ctx_t *)ctx;
    __atomic_fetch_add(&st->hits, 1u, __ATOMIC_RELAXED);
    return st->consume ? BS_FORGE_CONSUMED : BS_FORGE_OK;
}
static void *t16_ovl_query(void *ctx, const char *name) {
    return (name && strcmp(name, "t16.ovl") == 0) ? ctx : NULL;
}

typedef struct t16_reent_ctx {
    bs_forge_t *f;
    int         dummy;
    int         reg_rc;
    void       *looked_up;
} t16_reent_ctx_t;

static int t16_reent_init(const bs_forge_services_v1_t *svc, void **out_ctx) {
    t16_reent_ctx_t *st = (t16_reent_ctx_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*st));
    if (!st) return BS_FORGE_ERR_NOMEM;
    st->f = (bs_forge_t *)svc->host_ctx;
    st->reg_rc = -99;
    *out_ctx = st;
    return BS_FORGE_OK;
}
static void t16_reent_shutdown(void *ctx) { bs_mem_host_free(NULL, ctx); }
static int t16_reent_on_event(void *ctx, uint32_t kind, const void *body, uint32_t len) {
    (void)kind; (void)body; (void)len;
    t16_reent_ctx_t *st = (t16_reent_ctx_t *)ctx;
    st->reg_rc    = bs_forge_register_host_service(st->f, "t16.reentrant.v1", &st->dummy);
    st->looked_up = bs_forge_lookup_service(st->f, "t16.reentrant.v1");
    return BS_FORGE_OK;
}
static void *t16_reent_query(void *ctx, const char *name) {
    return (name && strcmp(name, "t16.reent.st") == 0) ? ctx : NULL;
}

typedef struct t16_dup_race {
    bs_forge_t *f;
    uint32_t    in_init;
    uint32_t    release_a;
    uint32_t    release_b;
    int         rc_a;
    int         rc_b;
    int         cap_tok;
} t16_dup_race_t;

static int t16_dup_init_a(const bs_forge_services_v1_t *svc, void **out_ctx) {
    t16_dup_race_t *r = (t16_dup_race_t *)svc->lookup_service(svc->host_ctx, "t16.dup.race");
    if (!r) return BS_FORGE_ERR_INVALID;
    *out_ctx = r;
    bs_cap_desc_v1_t d = {
        (uint32_t)sizeof(d), BS_CAP_DOMAIN_FEATURE, "feature.t16_win", "t16_win",
        BS_CAP_VERSION(1u, 0u, 0u), BS_CAP_PRIO_DROPIN, 1u, 0u, &r->cap_tok
    };
    (void)svc->register_capability(svc->host_ctx, svc->self_service_id, &d);
    __atomic_fetch_add(&r->in_init, 1u, __ATOMIC_ACQ_REL);
    while (__atomic_load_n(&r->release_a, __ATOMIC_ACQUIRE) == 0u) bs_os_thread_yield();
    return BS_FORGE_OK;
}
static int t16_dup_init_b(const bs_forge_services_v1_t *svc, void **out_ctx) {
    t16_dup_race_t *r = (t16_dup_race_t *)svc->lookup_service(svc->host_ctx, "t16.dup.race");
    if (!r) return BS_FORGE_ERR_INVALID;
    *out_ctx = r;
    __atomic_fetch_add(&r->in_init, 1u, __ATOMIC_ACQ_REL);
    while (__atomic_load_n(&r->release_b, __ATOMIC_ACQUIRE) == 0u) bs_os_thread_yield();
    return BS_FORGE_OK;
}
static void t16_dup_shutdown(void *ctx) { (void)ctx; }
static void t16_dup_thr_a(void *arg) {
    t16_dup_race_t *r = (t16_dup_race_t *)arg;
    static const bs_forge_services_contract_v1_t kA = {
        (uint32_t)sizeof(kA), BS_FORGE_ABI_VERSION, 0x7777u, "t16_dup_a",
        t16_dup_init_a, t16_dup_shutdown, NULL, NULL, NULL, BS_FORGE_PRIO_NORMAL, 0u, "Dup A"
    };
    r->rc_a = bs_forge_register_contract_ex(r->f, &kA, NULL);
}
static void t16_dup_thr_b(void *arg) {
    t16_dup_race_t *r = (t16_dup_race_t *)arg;
    static const bs_forge_services_contract_v1_t kB = {
        (uint32_t)sizeof(kB), BS_FORGE_ABI_VERSION, 0x7777u, "t16_dup_b",
        t16_dup_init_b, t16_dup_shutdown, NULL, NULL, NULL, BS_FORGE_PRIO_NORMAL, 0u, "Dup B"
    };
    r->rc_b = bs_forge_register_contract_ex(r->f, &kB, NULL);
}

static int run_t16_kind5a_hardening(void) {
    int ok = 1;

    /* (a) Env table underflow guard + strict numeric/tuple parsing */
    uint8_t tiny[16];
    for (uint32_t i = 0u; i < 16u; i++) tiny[i] = 0xAAu;
    (void)bs_os_setenv("BS_T16_U32", "7", 1);
    (void)bs_os_setenv("BS_T16_JUNK", "42abc", 1);
    (void)bs_os_setenv("BS_T16_PATH", "OVERFLOW!", 1);
    const bs_forge_env_spec_t specs[2] = {
        { "BS_T16_U32",  BS_FORGE_ENV_U32,      0u, sizeof(uint32_t), 1u, 100u, NULL },
        { "BS_T16_PATH", BS_FORGE_ENV_PATH_BUF, 0u, 8u,               0u, 0u,   NULL },
    };
    bs_forge_env_load_table(tiny, 2u, specs, 2u);
    float fv[2] = { -1.0f, -1.0f };
    uint32_t fn = bs_forge_env_parse_f32_tuple("0.25xyz:0.75", fv, 2u);
    if (tiny[2] != 0xAAu || tiny[3] != 0xAAu || bs_forge_env_u32("BS_T16_JUNK", 99u) != 99u ||
        fn != 1u || fabsf(fv[1] - 0.75f) > 0.001f) {
        ok = 0;
    }
    (void)bs_os_unsetenv("BS_T16_U32");
    (void)bs_os_unsetenv("BS_T16_JUNK");
    (void)bs_os_unsetenv("BS_T16_PATH");

    /* (b) Async NULL+len>0 reject, re-entrant callback non-deadlock, dup-ID race, file profile */
    bs_forge_create_info_t ci;
    (void)bs_mem_zero(NULL, &ci, sizeof(ci));
    ci.enable_profile = 1;
    ci.temper_override = "apple_m3_pro";
    bs_forge_t *f = bs_forge_create(&ci);
    if (!f) return 0;

    static const bs_forge_services_contract_v1_t kReent = {
        (uint32_t)sizeof(kReent), BS_FORGE_ABI_VERSION, 0x7701u, "t16_reent",
        t16_reent_init, t16_reent_shutdown, t16_reent_on_event, NULL, t16_reent_query,
        BS_FORGE_PRIO_NORMAL, 0u, "Reent"
    };
    if (bs_forge_submit_async(f, 0x7701u, 1u, NULL, 512u) != BS_FORGE_ERR_INVALID ||
        bs_forge_register_contract_ex(f, &kReent, NULL) != BS_FORGE_OK) {
        ok = 0;
    }
    (void)bs_forge_dispatch_event(f, BS_FORGE_EVENT_USER_BASE, NULL, 0u);
    t16_reent_ctx_t *rst = (t16_reent_ctx_t *)bs_forge_lookup_service(f, "t16.reent.st");
    if (!rst || rst->reg_rc != BS_FORGE_OK || rst->looked_up != &rst->dummy) ok = 0;

    /* Concurrent duplicate explicit service_id registration preserves winner capabilities */
    t16_dup_race_t race;
    (void)bs_mem_zero(NULL, &race, sizeof(race));
    race.f = f;
    (void)bs_forge_register_host_service(f, "t16.dup.race", &race);
    bs_os_thread_t *ta = bs_os_thread_spawn(t16_dup_thr_a, &race);
    uint64_t t0 = bs_os_uptime_ns();
    while (__atomic_load_n(&race.in_init, __ATOMIC_ACQUIRE) < 1u &&
           (bs_os_uptime_ns() - t0) < 200000000ull) {
        bs_os_thread_yield();
    }
    bs_os_thread_t *tb = bs_os_thread_spawn(t16_dup_thr_b, &race);
    bs_os_thread_join(tb);
    __atomic_store_n(&race.release_a, 1u, __ATOMIC_RELEASE);
    bs_os_thread_join(ta);
    bs_cap_info_v1_t ci_win;
    if (race.rc_a != BS_FORGE_OK || race.rc_b != BS_FORGE_ERR_DUP_ID ||
        bs_forge_resolve_capability(f, BS_CAP_DOMAIN_FEATURE, "feature.t16_win", &ci_win) != BS_FORGE_OK) {
        ok = 0;
    }

    /* Window v1 additive-tail size + overlong service/cap reject + pin normalization */
    bs_forge_window_service_v1_t ws;
    (void)bs_mem_zero(NULL, &ws, sizeof(ws));
    ws.size = (uint32_t)offsetof(bs_forge_window_service_v1_t, set_window_title);
    ws.abi_version = BS_FORGE_WINDOW_CONTRACT_ABI_V1;
    (void)bs_forge_register_host_service(f, BS_FORGE_SERVICE_WINDOW_V1, &ws);
    bs_forge_services_v1_t svc;
    (void)bs_mem_zero(NULL, &svc, sizeof(svc));
    svc.host_ctx = f;
    svc.lookup_service = (void *(*)(void *, const char *))bs_forge_lookup_service;
    const bs_forge_window_service_v1_t *got_ws = bs_forge_lookup_window_v1(&svc);
    const bs_forge_temper_service_v1_t *got_ts = bs_forge_lookup_temper_v1(&svc);
    int d1 = 1, d2 = 2;
    bs_cap_desc_v1_t c1 = { (uint32_t)sizeof(c1), BS_CAP_DOMAIN_FEATURE, "feature.t16_pin",
                            "P_Winner.v1", BS_CAP_VERSION(1u, 0u, 0u), BS_CAP_PRIO_BUILTIN, 1u, 0u, &d1 };
    bs_cap_desc_v1_t c2 = { (uint32_t)sizeof(c2), BS_CAP_DOMAIN_FEATURE, "feature.t16_pin",
                            "other_hi", BS_CAP_VERSION(2u, 0u, 0u), BS_CAP_PRIO_OVERRIDE, 1u, 0u, &d2 };
    bs_cap_desc_v1_t clong = c1;
    clong.cap_name = "feature.cap.name.that.is.way.longer.than.forty.eight.chars";
    (void)bs_forge_register_capability(f, 0u, &c1);
    (void)bs_forge_register_capability(f, 0u, &c2);
    (void)bs_forge_set_cap_authority(f, "feature.t16_pin", "winner");
    bs_cap_info_v1_t pi;
    (void)bs_forge_resolve_capability(f, BS_CAP_DOMAIN_FEATURE, "feature.t16_pin", &pi);
    const char *long_svc = "host.service.name.that.exceeds.forty.eight.bytes.v1";
    if (!got_ws || !got_ts || !got_ts->profile ||
        strcmp(got_ts->profile->win_gpu.win_gpu_id, "rtx_5070") != 0 ||
        bs_forge_register_host_service(f, long_svc, &d1) != BS_FORGE_ERR_INVALID ||
        bs_forge_register_capability(f, 0u, &clong) != BS_FORGE_ERR_INVALID ||
        pi.service_ptr != &d1) {
        ok = 0;
    }

    /* Profile file output exercises unlocked Bellows-backed p99 sort */
    char ppath[256];
    if (bs_os_write_temp_file("/tmp/bs_t16_prof_", "", 0u, ppath, sizeof(ppath)) == 0) {
        bs_os_file_t *pf = bs_os_file_open(ppath, BS_OS_FILE_WRITE_TRUNC);
        if (pf) {
            bs_forge_print_profile(f, pf);
            bs_os_file_close(pf);
        }
        size_t plen = 0u;
        char *pbuf = (char *)bs_os_read_file_alloc(NULL, ppath, 65536u, &plen);
        if (!pbuf || strstr(pbuf, "BS_FORGE PROFILE:") == NULL || strstr(pbuf, "t16_reent") == NULL) {
            ok = 0;
        }
        if (pbuf) bs_mem_host_free(NULL, pbuf);
        (void)bs_os_unlink(ppath);
    } else {
        ok = 0;
    }

    bs_forge_destroy(f);
    if (!ok) fprintf(stderr, "[FAIL] T16_KIND5A_FORGE_HARDENING\n");
    else printf("[PASS] T16_KIND5A_FORGE_HARDENING: env/async/reent/dup-race/caps/profile/temper exact\n");
    return ok;
}

int main(void) {
    int fails = 0;

    /* T1: Real bs_core + boot-published Option A Forge doorways */
    bs_core_create_info_t cci;
    bs_mem_zero(NULL, &cci, sizeof(cci));
    bs_core_t *core = bs_core_create(&cci);
    if (!core) { fprintf(stderr, "[FAIL] bs_core_create\n"); return 2; }

    bs_forge_create_info_t fci;
    bs_mem_zero(NULL, &fci, sizeof(fci));
    fci.core           = core;
    fci.async_workers  = 2u;
    fci.enable_profile = 1;

    bs_forge_t *f = bs_forge_create(&fci);
    if (!f) { fprintf(stderr, "[FAIL] bs_forge_create\n"); bs_core_destroy(core); return 2; }

    /* T2: Register subsystems + reject duplicate subsys_id */
    if (bs_forge_register_contract(f, get_alpha_abi()) != BS_FORGE_OK ||
        bs_forge_register_contract(f, get_beta_abi()) != BS_FORGE_OK) {
        fprintf(stderr, "[FAIL] T2_REGISTER\n");
        fails++;
    } else if (bs_forge_register_contract(f, get_alpha_abi()) != BS_FORGE_ERR_DUP_ID) {
        fprintf(stderr, "[FAIL] T2_DUP_ID_NOT_REJECTED\n");
        fails++;
    } else {
        printf("[PASS] T2_REGISTER_AND_DUP_REJECT\n");
    }

    alpha_service_v1_t *alpha_svc = (alpha_service_v1_t *)bs_forge_lookup_service(f, "alpha.v1");
    alpha_ctx_t *alpha_st = alpha_svc ? (alpha_ctx_t *)alpha_svc->ctx : NULL;
    if (!alpha_st || !alpha_st->core_buf_ok) {
        fprintf(stderr, "[FAIL] T1_FORGE_RESOURCE_DOORWAY\n");
        fails++;
    } else {
        printf("[PASS] T1_FORGE_RESOURCE_DOORWAY: real Metal 4 buffer created & read via forge.resource.v1\n");
    }

    /* T3 + T4: Event routing + cross-subsystem service lookup */
    uint32_t payload = 77u;
    (void)bs_forge_dispatch_event(f, BS_FORGE_EVENT_USER_BASE + 1u, &payload, sizeof(payload));
    beta_ctx_t *beta_st = (beta_ctx_t *)bs_forge_lookup_service(f, "beta.state");
    if (!beta_st || beta_st->events_seen != 1u || alpha_st->events_seen != 1u ||
        beta_st->sum_from_alpha != 42 || alpha_st->add_calls != 1) {
        fprintf(stderr, "[FAIL] T3_T4_SERVICE_AND_EVENTS: beta_ev=%u alpha_ev=%u sum=%d calls=%d\n",
                beta_st ? beta_st->events_seen : 0u,
                alpha_st ? alpha_st->events_seen : 0u,
                beta_st ? beta_st->sum_from_alpha : -1,
                alpha_st ? alpha_st->add_calls : -1);
        fails++;
    } else {
        printf("[PASS] T3_T4_SERVICE_AND_EVENTS: cross-subsys call=42 events=(%u,%u)\n",
               alpha_st->events_seen, beta_st->events_seen);
    }

    /* T5: 4 concurrent producer threads -> 256 async jobs -> 2 P-core worker threads */
    pthread_t thrs[4];
    prod_arg_t pargs[4];
    uint64_t expected_sum = 0ull;
    for (uint32_t t = 0u; t < 4u; t++) {
        pargs[t].forge = f;
        pargs[t].tid   = t + 1u;
        for (uint32_t i = 1u; i <= 64u; i++) expected_sum += (uint64_t)((t + 1u) * 1000u + i);
        pthread_create(&thrs[t], NULL, producer_fn, &pargs[t]);
    }
    for (uint32_t t = 0u; t < 4u; t++) pthread_join(thrs[t], NULL);
    bs_forge_flush_async(f);

    bs_forge_stats_t stats;
    bs_forge_get_stats(f, &stats);
    if (alpha_st->async_jobs_done != 256u || alpha_st->async_payload_sum != expected_sum ||
        stats.async_jobs_completed != 256ull) {
        fprintf(stderr, "[FAIL] T5_ASYNC_POOL: done=%u sum=%llu expected=%llu stats=%llu\n",
                alpha_st->async_jobs_done, (unsigned long long)alpha_st->async_payload_sum,
                (unsigned long long)expected_sum, (unsigned long long)stats.async_jobs_completed);
        fails++;
    } else {
        printf("[PASS] T5_ASYNC_POOL: 4 producers x 64 jobs = 256 done, sum=%llu exact\n",
               (unsigned long long)expected_sum);
    }

    /* T6: Second independent bs_forge_t instance (0 globals isolation) */
    bs_forge_create_info_t fci2;
    bs_mem_zero(NULL, &fci2, sizeof(fci2));
    fci2.async_workers = 1u;
    bs_forge_t *f2 = bs_forge_create(&fci2);
    if (!f2 || bs_forge_register_contract(f2, get_alpha_abi()) != BS_FORGE_OK) {
        fprintf(stderr, "[FAIL] T6_MULTI_INSTANCE\n");
        fails++;
    } else {
        alpha_service_v1_t *a2 = (alpha_service_v1_t *)bs_forge_lookup_service(f2, "alpha.v1");
        alpha_ctx_t *a2_st = a2 ? (alpha_ctx_t *)a2->ctx : NULL;
        if (!a2_st || a2_st == alpha_st || a2_st->async_jobs_done != 0u || a2_st->events_seen != 0u) {
            fprintf(stderr, "[FAIL] T6_MULTI_INSTANCE_STATE_LEAK\n");
            fails++;
        } else {
            printf("[PASS] T6_MULTI_INSTANCE: independent Forge instances isolated\n");
        }
    }

    bs_forge_print_profile(f, NULL);
    bs_forge_destroy(f2);
    bs_forge_destroy(f);

    /* T7: Dynamic worker scaling on burst load + idle scale-down (non_eff-1 <= 16) */
    {
        bs_forge_create_info_t fci_dyn;
        bs_mem_zero(NULL, &fci_dyn, sizeof(fci_dyn));
        fci_dyn.async_workers = 0u;
        bs_forge_t *fd = bs_forge_create(&fci_dyn);
        if (!fd || bs_forge_register_contract(fd, get_alpha_abi()) != BS_FORGE_OK) {
            fprintf(stderr, "[FAIL] T7_DYNAMIC_SCALING_INIT\n");
            fails++;
        } else {
            bs_forge_stats_t st0, st1, st2;
            bs_forge_get_stats(fd, &st0);
            alpha_service_v1_t *ad = (alpha_service_v1_t *)bs_forge_lookup_service(fd, "alpha.v1");
            alpha_ctx_t *ad_st = ad ? (alpha_ctx_t *)ad->ctx : NULL;
            for (uint32_t i = 0u; i < 12u; i++) {
                uint32_t val = i + 1u;
                (void)bs_forge_submit_async(fd, SUBSYS_ID_ALPHA, 99u, &val, (uint32_t)sizeof(val));
            }
            bs_forge_flush_async(fd);
            bs_forge_get_stats(fd, &st1);
            /* Wait past BS_FORGE_IDLE_RETIRE_MS (500ms) for burst workers to retire cleanly */
            usleep(650000);
            bs_forge_get_stats(fd, &st2);

            /* Second burst after idle retire exercises unlocked pthread_join slot reclaim (state 2->3->1) */
            for (uint32_t i = 0u; i < 12u; i++) {
                uint32_t val = i + 101u;
                (void)bs_forge_submit_async(fd, SUBSYS_ID_ALPHA, 99u, &val, (uint32_t)sizeof(val));
            }
            bs_forge_flush_async(fd);
            bs_forge_stats_t st3;
            bs_forge_get_stats(fd, &st3);

            uint32_t peak_c = ad_st ? __atomic_load_n(&ad_st->conc_peak, __ATOMIC_ACQUIRE) : 0u;
            uint32_t want_peak = (st1.async_workers_max < 8u) ? st1.async_workers_max : 8u;
            if (want_peak < 2u) want_peak = 2u;
            if (st0.async_workers_active != 2u ||
                peak_c < want_peak ||
                st1.async_workers_peak < want_peak ||
                st1.async_workers_max == 0u || st1.async_workers_max > BS_FORGE_MAX_WORKERS ||
                st2.async_workers_active != 2u ||
                st3.async_jobs_completed != 24ull) {
                fprintf(stderr, "[FAIL] T7_DYNAMIC_SCALING: init_act=%u peak_c=%u peak_w=%u max_w=%u after_idle_act=%u done2=%llu\n",
                        st0.async_workers_active, peak_c, st1.async_workers_peak,
                        st1.async_workers_max, st2.async_workers_active,
                        (unsigned long long)st3.async_jobs_completed);
                fails++;
            } else {
                printf("[PASS] T7_DYNAMIC_SCALING: baseline=%u -> burst_peak=%u (conc=%u, cap=%u) -> idle=%u -> reclaim_burst_done=%llu\n",
                       st0.async_workers_active, st1.async_workers_peak, peak_c,
                       st1.async_workers_max, st2.async_workers_active,
                       (unsigned long long)st3.async_jobs_completed);
            }
            bs_forge_destroy(fd);
        }
    }

    /* T8: Hard cap of 16 enforced on both Forge async_workers and subsystem claim_workers() */
    {
        bs_forge_create_info_t fci_cap;
        bs_mem_zero(NULL, &fci_cap, sizeof(fci_cap));
        fci_cap.async_workers = 64u;
        bs_forge_t *fc = bs_forge_create(&fci_cap);
        if (!fc || bs_forge_register_contract(fc, get_alpha_abi()) != BS_FORGE_OK) {
            fprintf(stderr, "[FAIL] T8_HARD_CAP_INIT\n");
            fails++;
        } else {
            bs_forge_stats_t stc;
            bs_forge_get_stats(fc, &stc);
            alpha_service_v1_t *ac = (alpha_service_v1_t *)bs_forge_lookup_service(fc, "alpha.v1");
            alpha_ctx_t *ac_st = ac ? (alpha_ctx_t *)ac->ctx : NULL;
            uint32_t g1 = (ac_st && ac_st->svc.claim_workers) ? ac_st->svc.claim_workers(ac_st->svc.host_ctx, 12u) : 99u;
            uint32_t g2 = (ac_st && ac_st->svc.claim_workers) ? ac_st->svc.claim_workers(ac_st->svc.host_ctx, 12u) : 99u;
            uint32_t g3 = (ac_st && ac_st->svc.claim_workers) ? ac_st->svc.claim_workers(ac_st->svc.host_ctx, 4u)  : 99u;
            bs_forge_stats_t st_full;
            bs_forge_get_stats(fc, &st_full);
            if (ac_st && ac_st->svc.release_workers) {
                ac_st->svc.release_workers(ac_st->svc.host_ctx, g1);
            }
            uint32_t g4 = (ac_st && ac_st->svc.claim_workers) ? ac_st->svc.claim_workers(ac_st->svc.host_ctx, 10u) : 99u;
            if (ac_st && ac_st->svc.release_workers) {
                ac_st->svc.release_workers(ac_st->svc.host_ctx, g2 + g4);
            }
            bs_forge_stats_t st_rel;
            bs_forge_get_stats(fc, &st_rel);
            if (stc.async_workers_max != BS_FORGE_MAX_WORKERS ||
                g1 != 12u || g2 != 4u || g3 != 0u ||
                st_full.subsys_workers_claimed != BS_FORGE_MAX_WORKERS ||
                g4 != 10u || st_rel.subsys_workers_claimed != 0u) {
                fprintf(stderr, "[FAIL] T8_HARD_CAP_16: max=%u g=(%u,%u,%u,%u) claimed=(%u,%u)\n",
                        stc.async_workers_max, g1, g2, g3, g4,
                        st_full.subsys_workers_claimed, st_rel.subsys_workers_claimed);
                fails++;
            } else {
                printf("[PASS] T8_HARD_CAP_16: async_max=%u subsys_grants=(%u+%u+%u=16, after_rel=%u, final=%u)\n",
                       stc.async_workers_max, g1, g2, g3, g4, st_rel.subsys_workers_claimed);
            }
            bs_forge_destroy(fc);
        }
    }

    /* T9: Boot-published Forge doorways + host-service override/restore */
    {
        bs_forge_create_info_t fci_v2;
        bs_mem_zero(NULL, &fci_v2, sizeof(fci_v2));
        fci_v2.core = core;
        bs_forge_t *fv2 = bs_forge_create(&fci_v2);
        if (!fv2 || bs_forge_register_contract(fv2, get_alpha_abi()) != BS_FORGE_OK) {
            fprintf(stderr, "[FAIL] T9_DOORWAY_INIT\n");
            fails++;
        } else {
            alpha_service_v1_t *av2 = (alpha_service_v1_t *)bs_forge_lookup_service(fv2, "alpha.v1");
            alpha_ctx_t *av2_st = av2 ? (alpha_ctx_t *)av2->ctx : NULL;
            const bs_forge_resource_service_v1_t *rs_host =
                (const bs_forge_resource_service_v1_t *)bs_forge_lookup_service(fv2, BS_FORGE_SERVICE_RESOURCE_V1);
            const bs_forge_resource_service_v1_t *rs_sub  = av2_st ? bs_forge_lookup_resource_v1(&av2_st->svc) : NULL;
            uint32_t custom_tok = 0x51525354u;
            int rc_reg = bs_forge_register_host_service(fv2, "custom.host.v1", &custom_tok);
            int rc_dup = bs_forge_register_host_service(fv2, "custom.host.v1", &custom_tok);
            void *got_custom = bs_forge_lookup_service(fv2, "custom.host.v1");
            bs_forge_unregister_host_service(fv2, "custom.host.v1");
            void *got_unreg  = bs_forge_lookup_service(fv2, "custom.host.v1");
            if (!rs_host || rs_sub != rs_host || rc_reg != BS_FORGE_OK ||
                rc_dup != BS_FORGE_ERR_DUP_ID || got_custom != &custom_tok || got_unreg != NULL) {
                fprintf(stderr, "[FAIL] T9_DOORWAY_DISCOVERY: rs=(%p,%p) rc=(%d,%d) custom=(%p,%p)\n",
                        (const void *)rs_host, (const void *)rs_sub, rc_reg, rc_dup, got_custom, got_unreg);
                fails++;
            } else {
                printf("[PASS] T9_DOORWAY_DISCOVERY: forge.resource.v1 + host service register/unregister exact\n");
            }
            bs_forge_destroy(fv2);
        }
    }

    /* T10 (Wave D D1b): bs_forge_env_{bool,u32,path,parse_f32_tuple} canonical grammar */
    {
        unsetenv("BS_TEST_ENV_BOOL");
        int b_unset0 = bs_forge_env_bool("BS_TEST_ENV_BOOL", 0);
        int b_unset1 = bs_forge_env_bool("BS_TEST_ENV_BOOL", 1);
        setenv("BS_TEST_ENV_BOOL", "", 1);
        int b_empty0 = bs_forge_env_bool("BS_TEST_ENV_BOOL", 0);
        int b_empty1 = bs_forge_env_bool("BS_TEST_ENV_BOOL", 1);
        setenv("BS_TEST_ENV_BOOL", "FALSE", 1);
        int b_false  = bs_forge_env_bool("BS_TEST_ENV_BOOL", 1);
        setenv("BS_TEST_ENV_BOOL", "No", 1);
        int b_no     = bs_forge_env_bool("BS_TEST_ENV_BOOL", 1);
        setenv("BS_TEST_ENV_BOOL", "oFf", 1);
        int b_off    = bs_forge_env_bool("BS_TEST_ENV_BOOL", 1);
        setenv("BS_TEST_ENV_BOOL", "true", 1);
        int b_true   = bs_forge_env_bool("BS_TEST_ENV_BOOL", 0);
        setenv("BS_TEST_ENV_BOOL", "0.25:0.85", 1);
        int b_tuple  = bs_forge_env_bool("BS_TEST_ENV_BOOL", 0);
        unsetenv("BS_TEST_ENV_BOOL");

        setenv("BS_TEST_ENV_U32", "42", 1);
        uint32_t u_ok = bs_forge_env_u32("BS_TEST_ENV_U32", 7u);
        setenv("BS_TEST_ENV_U32", "-5", 1);
        uint32_t u_neg = bs_forge_env_u32("BS_TEST_ENV_U32", 7u);
        setenv("BS_TEST_ENV_U32", "abc", 1);
        uint32_t u_bad = bs_forge_env_u32("BS_TEST_ENV_U32", 7u);
        unsetenv("BS_TEST_ENV_U32");

        setenv("BS_TEST_ENV_PATH", "", 1);
        const char *p_empty = bs_forge_env_path("BS_TEST_ENV_PATH");
        setenv("BS_TEST_ENV_PATH", "/tmp/bs_test", 1);
        const char *p_ok = bs_forge_env_path("BS_TEST_ENV_PATH");
        int p_match = (p_ok && strcmp(p_ok, "/tmp/bs_test") == 0);
        unsetenv("BS_TEST_ENV_PATH");

        float tv[3] = { 1.0f, 2.0f, 3.0f };
        uint32_t tn = bs_forge_env_parse_f32_tuple("0.25::0.72", tv, 3u);
        float ev[3] = { 1.0f, 0.5f, 9.0f };
        uint32_t en = bs_forge_env_parse_f32_tuple("2.0:0.8:p3", ev, 3u);

        int ok = (b_unset0 == 0 && b_unset1 == 1 && b_empty0 == 0 && b_empty1 == 1 &&
                  b_false == 0 && b_no == 0 && b_off == 0 && b_true == 1 && b_tuple == 1 &&
                  u_ok == 42u && u_neg == 7u && u_bad == 7u && p_empty == NULL && p_match &&
                  tn == 2u && fabsf(tv[0] - 0.25f) < 1e-5f && fabsf(tv[1] - 2.0f) < 1e-5f &&
                  fabsf(tv[2] - 0.72f) < 1e-5f &&
                  en == 2u && fabsf(ev[0] - 2.0f) < 1e-5f && fabsf(ev[1] - 0.8f) < 1e-5f &&
                  fabsf(ev[2] - 9.0f) < 1e-5f);
        if (!ok) {
            fprintf(stderr, "[FAIL] T10_ENV_UNIT_AND_TUPLE\n");
            fails++;
        } else {
            printf("[PASS] T10_ENV_UNIT_AND_TUPLE: bool/u32/path/f32_tuple exact\n");
        }

        typedef struct test_cfg_tbl {
            int      flag_on;
            int      flag_inv;
            uint32_t clamped;
            uint32_t unclamped;
            char     dir[32];
            char     fallback[32];
        } test_cfg_tbl_t;

        static const bs_forge_env_spec_t kTestSpecs[] = {
            { "BS_TEST_TBL_ON",  BS_FORGE_ENV_BOOL,     (uint32_t)offsetof(test_cfg_tbl_t, flag_on),   sizeof(int),      0u, 0u,   NULL },
            { "BS_TEST_TBL_OFF", BS_FORGE_ENV_BOOL_INV, (uint32_t)offsetof(test_cfg_tbl_t, flag_inv),  sizeof(int),      0u, 0u,   NULL },
            { "BS_TEST_TBL_CLM", BS_FORGE_ENV_U32,      (uint32_t)offsetof(test_cfg_tbl_t, clamped),   sizeof(uint32_t), 16u, 256u, NULL },
            { "BS_TEST_TBL_U32", BS_FORGE_ENV_U32,      (uint32_t)offsetof(test_cfg_tbl_t, unclamped), sizeof(uint32_t), 9u, 0u,   NULL },
            { "BS_TEST_TBL_DIR", BS_FORGE_ENV_PATH_BUF, (uint32_t)offsetof(test_cfg_tbl_t, dir),       32u,              0u, 0u,   NULL },
            { "BS_TEST_TBL_FB",  BS_FORGE_ENV_PATH_BUF, (uint32_t)offsetof(test_cfg_tbl_t, fallback),  32u,              0u, 0u,   "./def" },
            { "BS_TEST_TBL_OOB", BS_FORGE_ENV_U32,      9999u,                                         sizeof(uint32_t), 1u, 0u,   NULL },
        };
        setenv("BS_TEST_TBL_ON", "true", 1);
        setenv("BS_TEST_TBL_OFF", "1", 1);
        setenv("BS_TEST_TBL_CLM", "999", 1);
        unsetenv("BS_TEST_TBL_U32");
        setenv("BS_TEST_TBL_DIR", "/tmp/tbl", 1);
        unsetenv("BS_TEST_TBL_FB");
        test_cfg_tbl_t tcfg = { 0 };
        bs_forge_env_load_table(&tcfg, sizeof(tcfg), kTestSpecs,
                                (uint32_t)(sizeof(kTestSpecs) / sizeof(kTestSpecs[0])));
        unsetenv("BS_TEST_TBL_ON"); unsetenv("BS_TEST_TBL_OFF");
        unsetenv("BS_TEST_TBL_CLM"); unsetenv("BS_TEST_TBL_DIR");
        int tok = (tcfg.flag_on == 1 && tcfg.flag_inv == 0 && tcfg.clamped == 256u &&
                   tcfg.unclamped == 9u && strcmp(tcfg.dir, "/tmp/tbl") == 0 &&
                   strcmp(tcfg.fallback, "./def") == 0);
        if (!tok) {
            fprintf(stderr, "[FAIL] T10B_ENV_LOAD_TABLE\n");
            fails++;
        } else {
            printf("[PASS] T10B_ENV_LOAD_TABLE: declarative table loader exact\n");
        }
    }

    /* T11: Real-GPU forge.sync.v1 ABI validation, sync_wait_frame_done, frame/display commit, topology, clocks */
    {
        bs_forge_create_info_t fci_w;
        bs_mem_zero(NULL, &fci_w, sizeof(fci_w));
        fci_w.core = core;
        bs_forge_t *fw = bs_forge_create(&fci_w);
        int reg_ok = (fw && bs_forge_register_contract(fw, get_alpha_abi()) == BS_FORGE_OK);
        alpha_service_v1_t *aw = reg_ok ? (alpha_service_v1_t *)bs_forge_lookup_service(fw, "alpha.v1") : NULL;
        alpha_ctx_t *aw_st = aw ? (alpha_ctx_t *)aw->ctx : NULL;

        const bs_forge_sync_service_v1_t    *r_ver = NULL, *r_sz = NULL, *r_ok = NULL;
        const bs_forge_frame_service_v1_t   *fs_w  = aw_st ? bs_forge_lookup_frame_v1(&aw_st->svc)   : NULL;
        const bs_forge_display_service_v1_t *ds_w  = aw_st ? bs_forge_lookup_display_v1(&aw_st->svc) : NULL;
        if (fw && aw_st) {
            const bs_forge_sync_service_v1_t *real_ss = bs_forge_lookup_sync_v1(&aw_st->svc);
            if (real_ss) {
                bs_forge_sync_service_v1_t bad_ver = *real_ss;
                bad_ver.abi_version = 999u;
                bs_forge_sync_service_v1_t bad_sz = *real_ss;
                bad_sz.size = 8u;

                (void)bs_forge_register_host_service(fw, BS_FORGE_SERVICE_SYNC_V1, &bad_ver);
                r_ver = bs_forge_lookup_sync_v1(&aw_st->svc);
                bs_forge_unregister_host_service(fw, BS_FORGE_SERVICE_SYNC_V1);

                (void)bs_forge_register_host_service(fw, BS_FORGE_SERVICE_SYNC_V1, &bad_sz);
                r_sz = bs_forge_lookup_sync_v1(&aw_st->svc);
                bs_forge_unregister_host_service(fw, BS_FORGE_SERVICE_SYNC_V1);

                r_ok = bs_forge_lookup_sync_v1(&aw_st->svc);
            }
        }

        /* Commit real Metal 4 GPU frames 1 & 2 via Core-only forge.frame.v1 + forge.display.v1 + forge.sync.v1 */
        uint64_t d_v1 = 0ull, d_fast = 0ull, d_v2 = 0ull, d_idle = 0ull;
        if (fs_w && ds_w && r_ok && fs_w->vt->enc_primary && ds_w->vt->commit_encoders) {
            struct bs_core_cmd_enc *enc = fs_w->vt->enc_primary(fs_w->cmd);
            fs_w->vt->enc_begin(enc);
            fs_w->vt->enc_end(enc);
            ds_w->vt->commit_encoders(ds_w->display, &enc, 1u, 1ull);
            d_v1   = bs_forge_sync_wait_frame_done(r_ok->sync, r_ok->vt, 1ull, 5000u);
            d_fast = bs_forge_sync_wait_frame_done(r_ok->sync, r_ok->vt, 1ull, 5000u);

            fs_w->vt->enc_begin(enc);
            fs_w->vt->enc_end(enc);
            ds_w->vt->commit_encoders(ds_w->display, &enc, 1u, 2ull);
            d_v2   = bs_forge_sync_wait_frame_done(r_ok->sync, r_ok->vt, 2ull, 5000u);
            d_idle = bs_forge_sync_wait_frame_done(r_ok->sync, r_ok->vt, 0ull, 5000u);
        }

        uint32_t non_eff = 0u, super_c = 0u;
        bs_forge_cpu_topology(&non_eff, &super_c);
        uint64_t ns1 = bs_forge_now_ns();
        uint64_t ns2 = bs_forge_now_ns();
        uint64_t ms1 = bs_forge_now_ms();

        int ok = (reg_ok && r_ver == NULL && r_sz == NULL && r_ok != NULL &&
                  d_v1 >= 1ull && d_fast >= 1ull && d_v2 >= 2ull && d_idle >= 2ull &&
                  non_eff >= 1u && super_c >= 1u && ns1 > 0ull && ns2 >= ns1 && ms1 > 0ull);
        if (!ok) {
            fprintf(stderr, "[FAIL] T11_REAL_GPU_SYNC_AND_WAIT: sync=(%p,%p,%p) d=(%llu,%llu,%llu,%llu) cpu=(%u,%u)\n",
                    (const void *)r_ver, (const void *)r_sz, (const void *)r_ok,
                    (unsigned long long)d_v1, (unsigned long long)d_fast,
                    (unsigned long long)d_v2, (unsigned long long)d_idle, non_eff, super_c);
            fails++;
        } else {
            printf("[PASS] T11_REAL_GPU_SYNC_AND_WAIT: ABI guard + sync/fast/idle real GPU frames (%llu->%llu) + cpu=(%u,%u)\n",
                   (unsigned long long)d_v1, (unsigned long long)d_idle, non_eff, super_c);
        }
        bs_forge_destroy(fw);
    }

    /* T12: Unified Capability & Provider Registry (priority > impl_version > reg order + failed-init purge) */
    {
        bs_forge_t *fc = bs_forge_create(NULL);
        int s22 = 22, s31 = 31, s30d = 30, scast = 100;
        bs_cap_desc_v1_t d22 = {
            (uint32_t)sizeof(bs_cap_desc_v1_t), BS_CAP_DOMAIN_POLISH,
            "polish.fsr", "fsr.builtin.2.2", BS_CAP_VERSION(2u, 2u, 0u),
            BS_CAP_PRIO_BUILTIN, 1u, 0u, &s22
        };
        bs_cap_desc_v1_t d31 = {
            (uint32_t)sizeof(bs_cap_desc_v1_t), BS_CAP_DOMAIN_POLISH,
            "polish.fsr", "fsr.builtin.3.1", BS_CAP_VERSION(3u, 1u, 0u),
            BS_CAP_PRIO_BUILTIN, 1u, 0u, &s31
        };
        bs_cap_desc_v1_t d30_drop = {
            (uint32_t)sizeof(bs_cap_desc_v1_t), BS_CAP_DOMAIN_POLISH,
            "polish.fsr", "fsr.dropin.3.0", BS_CAP_VERSION(3u, 0u, 0u),
            BS_CAP_PRIO_DROPIN, 1u, 0u, &s30d
        };
        bs_cap_desc_v1_t dcast = {
            (uint32_t)sizeof(bs_cap_desc_v1_t), BS_CAP_DOMAIN_CAST,
            "cast.custom", "cast.custom.1.0", BS_CAP_VERSION(1u, 0u, 0u),
            BS_CAP_PRIO_BUILTIN, 1u, 0u, &scast
        };
        bs_cap_desc_v1_t dbad = d22;
        dbad.domain = BS_CAP_DOMAIN_ANY;

        bs_cap_info_v1_t r1, r2, r3, rfail, list[8];
        bs_mem_zero(NULL, &r1, sizeof(r1));
        bs_mem_zero(NULL, &r2, sizeof(r2));
        bs_mem_zero(NULL, &r3, sizeof(r3));
        bs_mem_zero(NULL, &rfail, sizeof(rfail));
        bs_mem_zero(NULL, list, sizeof(list));

        int rc_bad  = bs_forge_register_capability(fc, 0u, &dbad);
        int rc_22   = bs_forge_register_capability(fc, 0u, &d22);
        int rc_dup  = bs_forge_register_capability(fc, 0u, &d22);
        int res_1   = bs_forge_resolve_capability(fc, BS_CAP_DOMAIN_POLISH, "polish.fsr", &r1);
        int rc_31   = bs_forge_register_capability(fc, 0u, &d31);
        int res_2   = bs_forge_resolve_capability(fc, BS_CAP_DOMAIN_POLISH, "polish.fsr", &r2);
        int rc_drop = bs_forge_register_capability(fc, 0u, &d30_drop);
        int res_3   = bs_forge_resolve_capability(fc, BS_CAP_DOMAIN_POLISH, "polish.fsr", &r3);
        int rc_cast = bs_forge_register_capability(fc, 0u, &dcast);
        bs_cap_info_v1_t r_any;
        bs_mem_zero(NULL, &r_any, sizeof(r_any));
        int res_any = bs_forge_resolve_capability(fc, BS_CAP_DOMAIN_ANY, "cast.custom", &r_any);
        uint32_t n_fsr  = bs_forge_list_capabilities(fc, BS_CAP_DOMAIN_POLISH, "polish.fsr", list, 8u);
        uint32_t n_cast = bs_forge_list_capabilities(fc, BS_CAP_DOMAIN_CAST, NULL, NULL, 0u);
        uint32_t n_all  = bs_forge_list_capabilities(fc, BS_CAP_DOMAIN_ANY, NULL, NULL, 0u);

        static const bs_forge_services_contract_v1_t kFailAbi = {
            (uint32_t)sizeof(bs_forge_services_contract_v1_t), BS_FORGE_ABI_VERSION, 0u,
            "cast.fail.v1", cap_fail_init, cap_fail_shutdown, NULL, NULL, NULL, BS_FORGE_PRIO_NORMAL, 0u, NULL
        };
        int rc_fail = bs_forge_register_contract(fc, &kFailAbi);
        int res_fail = bs_forge_resolve_capability(fc, BS_CAP_DOMAIN_CAST, "cast.vol", &rfail);

        int ok = (fc != NULL && rc_bad == BS_FORGE_ERR_INVALID && rc_22 == BS_FORGE_OK &&
                  rc_dup == BS_FORGE_ERR_DUP_ID && res_1 == BS_FORGE_OK && r1.service_ptr == &s22 &&
                  rc_31 == BS_FORGE_OK && res_2 == BS_FORGE_OK && r2.service_ptr == &s31 &&
                  rc_drop == BS_FORGE_OK && res_3 == BS_FORGE_OK && r3.service_ptr == &s30d &&
                  rc_cast == BS_FORGE_OK && res_any == BS_FORGE_OK && r_any.service_ptr == &scast &&
                  n_fsr == 3u && n_cast == 1u && n_all == 4u &&
                  list[0].service_ptr == &s30d && list[1].service_ptr == &s31 && list[2].service_ptr == &s22 &&
                  rc_fail == BS_FORGE_ERR_NOMEM && res_fail == BS_FORGE_ERR_NOENT);
        if (!ok) {
            fprintf(stderr, "[FAIL] T12_CAPABILITY_REGISTRY: rcs=(%d,%d,%d,%d,%d,%d,%d) n=(%u,%u,%u) res_fail=%d\n",
                    rc_bad, rc_22, rc_dup, rc_31, rc_drop, rc_cast, rc_fail, n_fsr, n_cast, n_all, res_fail);
            fails++;
        } else {
            printf("[PASS] T12_CAPABILITY_REGISTRY: priority > version > order exact (3 FSR ranks + failed-init purge)\n");
        }
        bs_forge_destroy(fc);
    }

    /* T13: BS_FORGE_CONSUMED event arbitration + BS_FORGE_PRIO_OVERLAY priority ordering */
    {
        bs_forge_t *fe = bs_forge_create(NULL);
        static const bs_forge_services_contract_v1_t kOvl = {
            (uint32_t)sizeof(kOvl), BS_FORGE_ABI_VERSION, 0u, "t13_ovl",
            t16_ovl_init, t16_ovl_shutdown, t16_ovl_on_event, NULL, t16_ovl_query,
            BS_FORGE_PRIO_OVERLAY, 0u, "Overlay Prio Test"
        };
        int ok = 0;
        if (fe &&
            bs_forge_register_contract(fe, get_alpha_abi()) == BS_FORGE_OK &&
            bs_forge_register_contract(fe, get_beta_abi()) == BS_FORGE_OK &&
            bs_forge_register_contract(fe, &kOvl) == BS_FORGE_OK) {
            alpha_service_v1_t *as = (alpha_service_v1_t *)bs_forge_lookup_service(fe, "alpha.v1");
            alpha_ctx_t *ast = as ? (alpha_ctx_t *)as->ctx : NULL;
            beta_ctx_t *bst = (beta_ctx_t *)bs_forge_lookup_service(fe, "beta.state");
            t16_ovl_ctx_t *ost = (t16_ovl_ctx_t *)bs_forge_lookup_service(fe, "t16.ovl");
            if (ast && bst && ost) {
                /* Overlay registered LAST still runs FIRST and consumes before alpha/beta */
                ost->consume = 1;
                int rc0 = bs_forge_dispatch_event(fe, BS_FORGE_EVENT_INPUT, NULL, 0u);
                uint32_t o0 = ost->hits, a0 = ast->events_seen, b0 = bst->events_seen;
                ost->consume = 0;
                ast->consume_events = 1;
                int rc1 = bs_forge_dispatch_event(fe, BS_FORGE_EVENT_INPUT, NULL, 0u);
                uint32_t a1 = ast->events_seen, b1 = bst->events_seen;
                ast->consume_events = 0;
                int rc2 = bs_forge_dispatch_event(fe, BS_FORGE_EVENT_INPUT, NULL, 0u);
                uint32_t a2 = ast->events_seen, b2 = bst->events_seen;
                ok = (rc0 == BS_FORGE_CONSUMED && o0 == 1u && a0 == 0u && b0 == 0u &&
                      rc1 == BS_FORGE_CONSUMED && a1 == 1u && b1 == 0u &&
                      rc2 == BS_FORGE_OK && a2 == 2u && b2 == 1u);
            }
        }
        bs_forge_destroy(fe);
        if (!ok) {
            fprintf(stderr, "[FAIL] T13_EVENT_CONSUMED_ARBITRATION\n");
            fails++;
        } else {
            printf("[PASS] T13_EVENT_CONSUMED_ARBITRATION: OVERLAY priority + BS_FORGE_CONSUMED halt propagation exact\n");
        }
    }

    /* T14: Patron Load Authority (vk > d3d10 > dxvk -> d3d10 wins DX10, dxvk wins DX9/11; live flip + cap pin) */
    {
        bs_forge_t *fa = bs_forge_create(NULL);
        static const bs_forge_services_contract_v1_t kVkA = {
            .size = (uint32_t)sizeof(bs_forge_services_contract_v1_t), .abi_version = BS_FORGE_ABI_VERSION,
            .service_id = 0u, .name = "vk.v1", .init = auth_dummy_init_vk, .shutdown = auth_dummy_shutdown,
            .display_name = "Vulkan Test",
        };
        static const bs_forge_services_contract_v1_t kD10A = {
            .size = (uint32_t)sizeof(bs_forge_services_contract_v1_t), .abi_version = BS_FORGE_ABI_VERSION,
            .service_id = 0u, .name = "d3d10.v1", .init = auth_dummy_init_d3d10, .shutdown = auth_dummy_shutdown,
            .display_name = "D3D10 Future Patron",
        };
        static const bs_forge_services_contract_v1_t kDxvkA = {
            .size = (uint32_t)sizeof(bs_forge_services_contract_v1_t), .abi_version = BS_FORGE_ABI_VERSION,
            .service_id = 0u, .name = "dxvk.v1", .init = auth_dummy_init_dxvk, .shutdown = auth_dummy_shutdown,
            .display_name = "DXVK Test",
        };
        int ok = 0;
        if (fa &&
            bs_forge_register_contract(fa, &kVkA) == BS_FORGE_OK &&
            bs_forge_register_contract(fa, &kDxvkA) == BS_FORGE_OK &&
            bs_forge_register_contract(fa, &kD10A) == BS_FORGE_OK) {
            const char *ord1[3] = { "vk", "d3d10", "dxvk" };
            const char *ord2[3] = { "vk", "dxvk", "d3d10" };
            bs_cap_info_v1_t rvk, rd9, rd10_1, rd11, rd10_2, rd10_pin, rd10_clr;
            int s1 = bs_forge_set_patron_authority(fa, ord1, 3u);
            (void)bs_forge_resolve_capability(fa, BS_CAP_DOMAIN_DRIVER, "driver.vk", &rvk);
            (void)bs_forge_resolve_capability(fa, BS_CAP_DOMAIN_DRIVER, "driver.d3d9", &rd9);
            (void)bs_forge_resolve_capability(fa, BS_CAP_DOMAIN_DRIVER, "driver.d3d10", &rd10_1);
            (void)bs_forge_resolve_capability(fa, BS_CAP_DOMAIN_DRIVER, "driver.d3d11", &rd11);

            int s2 = bs_forge_set_patron_authority(fa, ord2, 3u);
            (void)bs_forge_resolve_capability(fa, BS_CAP_DOMAIN_DRIVER, "driver.d3d10", &rd10_2);

            int sp = bs_forge_set_cap_authority(fa, "driver.d3d10", "p_d3d10.dylib");
            (void)bs_forge_resolve_capability(fa, BS_CAP_DOMAIN_DRIVER, "driver.d3d10", &rd10_pin);

            bs_forge_clear_authority(fa);
            (void)bs_forge_resolve_capability(fa, BS_CAP_DOMAIN_DRIVER, "driver.d3d10", &rd10_clr);

            ok = (s1 == BS_FORGE_OK && s2 == BS_FORGE_OK && sp == BS_FORGE_OK &&
                  *(uint32_t *)rvk.service_ptr == 0x1111u &&
                  *(uint32_t *)rd9.service_ptr == 0x3333u &&
                  *(uint32_t *)rd10_1.service_ptr == 0x2222u &&
                  *(uint32_t *)rd11.service_ptr == 0x3333u &&
                  *(uint32_t *)rd10_2.service_ptr == 0x3333u &&
                  *(uint32_t *)rd10_pin.service_ptr == 0x2222u &&
                  *(uint32_t *)rd10_clr.service_ptr == 0x3333u);
        }
        bs_forge_destroy(fa);
        if (!ok) {
            fprintf(stderr, "[FAIL] T14_PATRON_LOAD_AUTHORITY\n");
            fails++;
        } else {
            printf("[PASS] T14_PATRON_LOAD_AUTHORITY: vk>d3d10>dxvk, live reorder, cap pin, and clear exact\n");
        }
    }

    /* T15: Hardware-Family Temper live probe, preset override, .temper file clamp & env override */
    {
        bs_forge_create_info_t tci;
        (void)bs_mem_zero(NULL, &tci, sizeof(tci));
        tci.core = core;
        bs_forge_t *ft_live = bs_forge_create(&tci);
        const bs_forge_temper_service_v1_t *ts_live = ft_live
            ? (const bs_forge_temper_service_v1_t *)bs_forge_lookup_service(ft_live, BS_FORGE_SERVICE_TEMPER_V1)
            : NULL;
        const bs_temper_profile_t *pl = (ts_live && ts_live->vt) ? ts_live->vt->get_profile(ts_live->temper) : NULL;
        char summary[256] = { 0 };
        bs_temper_preset_info_t presets[32];
        bs_temper_win_gpu_preset_t wg_presets[8];
        uint32_t preset_cnt = (ts_live && ts_live->vt) ? ts_live->vt->list_presets(presets, 32u) : 0u;
        uint32_t wg_cnt     = (ts_live && ts_live->vt && ts_live->vt->list_win_gpu_presets)
                                  ? ts_live->vt->list_win_gpu_presets(wg_presets, 8u) : 0u;
        uint32_t exp_d2 = (pl && pl->apple_gpu_family >= 10u) ? 32768u : 16384u;
        const bs_forge_display_service_v1_t *ds_live = ft_live
            ? (const bs_forge_display_service_v1_t *)bs_forge_lookup_service(ft_live, BS_FORGE_SERVICE_DISPLAY_V1)
            : NULL;
        bs_core_live_perf_t lp_live;
        (void)bs_mem_zero(NULL, &lp_live, sizeof(lp_live));
        if (ds_live && ds_live->vt && ds_live->vt->get_live_perf) {
            ds_live->vt->get_live_perf(ds_live->display, &lp_live);
        }
        int live_ok = (ts_live && pl && pl == ts_live->profile &&
                       pl->abi_version == BS_TEMPER_ABI_VERSION &&
                       pl->is_overridden == 0u && pl->temper_id[0] != '\0' &&
                       pl->chip_name[0] != '\0' && pl->gpu_arch[0] != '\0' &&
                       strcmp(lp_live.gpu_name, pl->chip_name) == 0 &&
                       pl->apple_gpu_family >= 7u && pl->phys_mem_bytes > 0ull &&
                       pl->cache_line_bytes >= 64u &&
                       (pl->super_cores + pl->perf_cores + pl->eff_cores) > 0u &&
                       pl->max_buffer_bytes >= (256ull << 20) &&
                       pl->max_tex_dim_2d >= exp_d2 &&
                       ts_live->vt->clamp_buffer_bytes(ts_live->temper, UINT64_MAX) == pl->max_buffer_bytes &&
                       ts_live->vt->validate_tex_dims(ts_live->temper, BS_TEMPER_TEX_DIM_2D, pl->max_tex_dim_2d, 1u, 1u) == 1 &&
                       ts_live->vt->validate_tex_dims(ts_live->temper, BS_TEMPER_TEX_DIM_2D, pl->max_tex_dim_2d + 1u, 1u, 1u) == 0 &&
                       ts_live->vt->recommend_workers(ts_live->temper, 0u) >= 1u &&
                       preset_cnt >= 17u && wg_cnt == 3u &&
                       wg_presets[0].device_id == 0x2D05u && wg_presets[1].device_id == 0x2F04u &&
                       wg_presets[2].device_id == 0x2C02u && pl->win_gpu.vendor_id == 0x10DEu &&
                       pl->win_gpu.effective_vram_bytes <= pl->recommended_working_set &&
                       ts_live->vt->format_summary(ts_live->temper, summary, sizeof(summary)) == BS_FORGE_OK &&
                       summary[0] != '\0');
        uint64_t live_max_buf = pl ? pl->max_buffer_bytes : 0ull;
        uint32_t live_non_eff = pl ? (pl->super_cores + pl->perf_cores) : 0u;
        uint32_t live_phys    = pl ? pl->total_physical_cpus : 0u;
        uint32_t live_workers = (ts_live && ts_live->vt) ? ts_live->vt->recommend_workers(ts_live->temper, 0u) : 0u;
        bs_forge_destroy(ft_live);

        /* Preset dev override: simulate Apple M1 (Apple7, 16K tex2D, 64B/px, 3 async workers, Core fenced) */
        bs_core_t *core_m1 = bs_core_create(NULL);
        tci.core            = core_m1;
        tci.temper_override = "apple_m1";
        bs_forge_t *ft_m1 = core_m1 ? bs_forge_create(&tci) : NULL;
        const bs_forge_temper_service_v1_t *ts_m1 = ft_m1
            ? (const bs_forge_temper_service_v1_t *)bs_forge_lookup_service(ft_m1, BS_FORGE_SERVICE_TEMPER_V1)
            : NULL;
        const bs_temper_profile_t *pm1 = ts_m1 ? ts_m1->profile : NULL;
        bs_core_caps_t cm1;
        (void)bs_mem_zero(NULL, &cm1, sizeof(cm1));
        if (core_m1) bs_core_get_caps(core_m1, &cm1);
        bs_forge_stats_t stm1;
        (void)bs_mem_zero(NULL, &stm1, sizeof(stm1));
        if (ft_m1) bs_forge_get_stats(ft_m1, &stm1);
        const bs_forge_display_service_v1_t *ds_m1 = ft_m1
            ? (const bs_forge_display_service_v1_t *)bs_forge_lookup_service(ft_m1, BS_FORGE_SERVICE_DISPLAY_V1)
            : NULL;
        bs_core_live_perf_t lp_m1;
        (void)bs_mem_zero(NULL, &lp_m1, sizeof(lp_m1));
        if (ds_m1 && ds_m1->vt && ds_m1->vt->get_live_perf) {
            ds_m1->vt->get_live_perf(ds_m1->display, &lp_m1);
        }
        bs_core_shader_build_stats_t sh_st_m1;
        (void)bs_mem_zero(NULL, &sh_st_m1, sizeof(sh_st_m1));
        if (core_m1 && bs_core_get_shader_lane(core_m1)) {
            bs_core_shader_get_contract_v1()->get_build_stats(
                bs_core_get_shader_lane(core_m1), &sh_st_m1);
        }
        int m1_ok = (ts_m1 && pm1 && pm1->is_overridden == 1u &&
                     strcmp(pm1->temper_id, "apple_m1") == 0 &&
                     strcmp(lp_m1.gpu_name, "Apple M1") == 0 &&
                     sh_st_m1.pool_workers == 3u &&
                     pm1->apple_gpu_family == 7u && pm1->max_tex_dim_2d == 16384u &&
                     pm1->max_color_bpp_per_sample == 64u &&
                     pm1->max_buffer_bytes <= live_max_buf &&
                     pm1->max_buffer_bytes <= (4096ull << 20) &&
                     cm1.gpu_family == 7u && cm1.hw_scope.max_tex_dim_2d == 16384u &&
                     cm1.hw_scope.max_color_bpp_per_sample == 64u &&
                     (cm1.flags & BS_CORE_CAP_TENSOR) == 0u &&
                     stm1.async_workers_max == 3u &&
                     ts_m1->vt->query_feature(ts_m1->temper, BS_TEMPER_FEAT_RAYTRACING_HW) == BS_TEMPER_MODE_SW_EMULATE &&
                     ts_m1->vt->has_feature(ts_m1->temper, BS_TEMPER_FEAT_RAYTRACING_HW) == 1 &&
                     ts_m1->vt->query_feature(ts_m1->temper, BS_TEMPER_FEAT_DYNAMIC_CACHING) == BS_TEMPER_MODE_UNSUPPORTED &&
                     ts_m1->vt->query_feature(ts_m1->temper, BS_TEMPER_FEAT_TENSOR_NEURAL) == BS_TEMPER_MODE_UNSUPPORTED &&
                     pm1->win_gpu.is_overridden == 0u && strcmp(pm1->win_gpu.win_gpu_id, "rtx_5060") == 0 &&
                     pm1->win_gpu.vendor_id == 0x10DEu && pm1->win_gpu.device_id == 0x2D05u);
        bs_forge_destroy(ft_m1);
        bs_core_destroy(core_m1);

        /* Custom .temper file override: verify downward-only clamp (cannot inflate max_buffer_bytes or cores above live HW) */
        const char *tmp_temper = "/tmp/bs_test_t1_override.temper";
        const char *tmp_body =
            "# Dev override test\n"
            "base = apple_m3_max\n"
            "max_buffer_bytes = 999999999999999\n"
            "max_tex_dim_2d = 8192\n"
            "super_cores = 99\n"
            "perf_cores = 99\n"
            "eff_cores = 99\n"
            "fence_off = mesh_shaders\n"
            "sw_emulate = raytracing_hw\n";
        int wrote = (bs_os_write_file_atomic(tmp_temper, tmp_body, strlen(tmp_body)) == 0);
        bs_core_t *core_file = wrote ? bs_core_create(NULL) : NULL;
        tci.core            = core_file;
        tci.temper_override = tmp_temper;
        bs_forge_t *ft_file = core_file ? bs_forge_create(&tci) : NULL;
        const bs_forge_temper_service_v1_t *ts_file = ft_file
            ? (const bs_forge_temper_service_v1_t *)bs_forge_lookup_service(ft_file, BS_FORGE_SERVICE_TEMPER_V1)
            : NULL;
        const bs_temper_profile_t *pf2 = ts_file ? ts_file->profile : NULL;
        bs_core_caps_t cfile;
        (void)bs_mem_zero(NULL, &cfile, sizeof(cfile));
        if (core_file) bs_core_get_caps(core_file, &cfile);
        int file_ok = (wrote && ts_file && pf2 && pf2->is_overridden == 1u &&
                       pf2->max_buffer_bytes <= live_max_buf &&
                       pf2->max_tex_dim_2d == 8192u &&
                       cfile.hw_scope.max_tex_dim_2d == 8192u &&
                       (cfile.flags & BS_CORE_CAP_MESH) == 0u &&
                       (pf2->super_cores + pf2->perf_cores) <= live_non_eff &&
                       pf2->total_physical_cpus <= live_phys &&
                       pf2->total_physical_cpus == (pf2->super_cores + pf2->perf_cores + pf2->eff_cores) &&
                       ts_file->vt->recommend_workers(ts_file->temper, 0u) <= live_workers &&
                       ts_file->vt->validate_tex_dims(ts_file->temper, BS_TEMPER_TEX_DIM_2D, 8192u, 8192u, 1u) == 1 &&
                       ts_file->vt->validate_tex_dims(ts_file->temper, BS_TEMPER_TEX_DIM_2D, 16384u, 16384u, 1u) == 0 &&
                       ts_file->vt->query_feature(ts_file->temper, BS_TEMPER_FEAT_MESH_SHADERS) == BS_TEMPER_MODE_UNSUPPORTED &&
                       ts_file->vt->query_feature(ts_file->temper, BS_TEMPER_FEAT_RAYTRACING_HW) == BS_TEMPER_MODE_SW_EMULATE);
        bs_forge_destroy(ft_file);
        bs_core_destroy(core_file);
        (void)bs_os_unlink(tmp_temper);

        /* Downward .temper core reduction keeps total_physical_cpus & recommend_workers in sync */
        const char *tmp_cores = "/tmp/bs_test_t1_cores.temper";
        const char *tmp_cores_body = "super_cores = 0\nperf_cores = 2\neff_cores = 2\n";
        int wrote_c = (bs_os_write_file_atomic(tmp_cores, tmp_cores_body, strlen(tmp_cores_body)) == 0);
        tci.core            = NULL;
        tci.temper_override = tmp_cores;
        bs_forge_t *ft_c = wrote_c ? bs_forge_create(&tci) : NULL;
        const bs_forge_temper_service_v1_t *ts_c = ft_c
            ? (const bs_forge_temper_service_v1_t *)bs_forge_lookup_service(ft_c, BS_FORGE_SERVICE_TEMPER_V1)
            : NULL;
        const bs_temper_profile_t *pc = ts_c ? ts_c->profile : NULL;
        int cores_ok = (wrote_c && ts_c && pc &&
                        pc->super_cores == 0u && pc->perf_cores == 2u && pc->eff_cores == 2u &&
                        pc->total_physical_cpus == 4u &&
                        ts_c->vt->recommend_workers(ts_c->temper, 0u) == 1u);
        bs_forge_destroy(ft_c);
        (void)bs_os_unlink(tmp_cores);
        file_ok = file_ok && cores_ok;

        /* Env override: BLACKSMITH_TEMPER=family:apple8 */
        bs_core_t *core_env = bs_core_create(NULL);
        (void)bs_os_setenv("BLACKSMITH_TEMPER", "family:apple8", 1);
        tci.core            = core_env;
        tci.temper_override = NULL;
        bs_forge_t *ft_env = core_env ? bs_forge_create(&tci) : NULL;
        (void)bs_os_unsetenv("BLACKSMITH_TEMPER");
        const bs_forge_temper_service_v1_t *ts_env = ft_env
            ? (const bs_forge_temper_service_v1_t *)bs_forge_lookup_service(ft_env, BS_FORGE_SERVICE_TEMPER_V1)
            : NULL;
        int env_ok = (ts_env && ts_env->profile && ts_env->profile->is_overridden == 1u &&
                      ts_env->profile->apple_gpu_family == 8u &&
                      ts_env->vt->query_feature(ts_env->temper, BS_TEMPER_FEAT_ATOMIC_U64_MINMAX) == BS_TEMPER_MODE_NATIVE_HW &&
                      ts_env->vt->query_feature(ts_env->temper, BS_TEMPER_FEAT_DYNAMIC_CACHING) == BS_TEMPER_MODE_UNSUPPORTED);
        bs_forge_destroy(ft_env);
        bs_core_destroy(core_env);

        /* Explicit Windows GPU Temper override: rtx_5080 (0x10DE:0x2C02, UMA-clamped VRAM) */
        (void)bs_os_setenv("BLACKSMITH_WIN_GPU_TEMPER", "rtx_5080", 1);
        tci.core             = NULL;
        tci.temper_override  = "apple_m1";
        tci.win_gpu_override = NULL;
        bs_forge_t *ft_wg = bs_forge_create(&tci);
        (void)bs_os_unsetenv("BLACKSMITH_WIN_GPU_TEMPER");
        const bs_forge_temper_service_v1_t *ts_wg = ft_wg
            ? (const bs_forge_temper_service_v1_t *)bs_forge_lookup_service(ft_wg, BS_FORGE_SERVICE_TEMPER_V1) : NULL;
        int wg_ok = (ts_wg && ts_wg->profile && ts_wg->profile->win_gpu.is_overridden == 1u &&
                     strcmp(ts_wg->profile->win_gpu.win_gpu_id, "rtx_5080") == 0 &&
                     ts_wg->profile->win_gpu.device_id == 0x2C02u &&
                     ts_wg->profile->win_gpu.effective_vram_bytes <= ts_wg->profile->recommended_working_set);
        bs_forge_destroy(ft_wg);
        env_ok = env_ok && wg_ok;

        if (!live_ok || !m1_ok || !file_ok || !env_ok) {
            fprintf(stderr, "[FAIL] T15_FORGE_TEMPER_LIVE_AND_OVERRIDES: live=%d m1=%d file=%d env=%d summary='%s'\n",
                    live_ok, m1_ok, file_ok, env_ok, summary);
            fails++;
        } else {
            printf("[PASS] T15_FORGE_TEMPER_LIVE_AND_OVERRIDES: %s (presets=%u, M1/file/env fences exact)\n",
                   summary, preset_cnt);
        }
    }

    if (!run_t16_kind5a_hardening()) fails++;

    bs_core_destroy(core);

    printf("BS_FORGE_HOST_SUMMARY: fails=%d\n", fails);
    return (fails == 0) ? 0 : 1;
}
