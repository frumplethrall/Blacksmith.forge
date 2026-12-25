/*
 * Blacksmith/shopkeep/host/tests/test_bs_host_recomp_gpu.c
 * End-to-end Wine/Vulkan-free Recomp Host & .dylib Plugin Metal 4 GPU Test.
 *
 * Linked with ZERO patron_vk, ZERO patron_gdi, ZERO patron_display, ZERO shopkeep/ingress,
 * ZERO wine/ code. Proves a dynamically loaded Recomp .dylib plugin can:
 *   - Allocate Option A handles directly via "forge.resource.v1" (zero legacy slot broker)
 *   - Emit neutral shaders with custom entry names ("vs_recomp"/"fs_recomp") via Smelter
 *   - Render on Metal 4 via bs_mem + Anvil ("forge.frame.v1")
 *   - Run "forge.polish.v1" + Anvil Tonemap (ACES) cleanly under MTL_DEBUG_LAYER=1
 *   - Run inside bs_host_run() and tear down strictly in reverse-DAG order before dlclose
 */
#include "bs_forge.h"
#include "bs_shopkeep_host.h"
#include "bs_bellows_mem_ops.h"
#include "bs_abi_polish_types.h"
#include "bs_forge_frame_contract.h"
#include "bs_forge_polish_contract.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct recomp_demo_service_v1 {
    uint32_t size;
    uint32_t abi_version;
    void    *ctx;
    int    (*render_frame)(void *ctx, uint64_t frame_n,
                           bs_tex_id *out_src_id, bs_tex_id *out_dst_id);
} recomp_demo_service_v1_t;

typedef struct tick_state {
    const recomp_demo_service_v1_t *recomp;
    uint64_t                        ticks;
    bs_tex_id                       src_id;
    bs_tex_id                       dst_id;
} tick_state_t;

static int test_tick_fn(bs_host_t *host, void *user_ctx, uint64_t frame_idx, double dt_sec) {
    (void)host;
    (void)dt_sec;
    tick_state_t *st = (tick_state_t *)user_ctx;
    st->ticks++;
    int rc = st->recomp->render_frame(st->recomp->ctx, frame_idx + 1ull, &st->src_id, &st->dst_id);
    return (rc == BS_FORGE_OK) ? 0 : -1;
}

typedef struct prio_probe_ctx {
    uint32_t self_id;
    uint32_t hits;
    int      consume;
} prio_probe_ctx_t;

static int prio_probe_init_low(const bs_forge_services_v1_t *svc, void **out_ctx) {
    prio_probe_ctx_t *p = (prio_probe_ctx_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*p));
    if (!p) return BS_FORGE_ERR_NOMEM;
    p->self_id = svc ? svc->self_service_id : 0u;
    p->consume = 0;
    *out_ctx = p;
    return BS_FORGE_OK;
}

static int prio_probe_init_hi(const bs_forge_services_v1_t *svc, void **out_ctx) {
    prio_probe_ctx_t *p = (prio_probe_ctx_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*p));
    if (!p) return BS_FORGE_ERR_NOMEM;
    p->self_id = svc ? svc->self_service_id : 0u;
    p->consume = 1;
    *out_ctx = p;
    return BS_FORGE_OK;
}

static void prio_probe_shutdown(void *ctx) { bs_mem_host_free(NULL, ctx); }

static int prio_probe_on_event(void *ctx, uint32_t kind, const void *body, uint32_t len) {
    (void)kind; (void)body; (void)len;
    prio_probe_ctx_t *p = (prio_probe_ctx_t *)ctx;
    if (!p) return BS_FORGE_OK;
    p->hits++;
    return p->consume ? BS_FORGE_CONSUMED : BS_FORGE_OK;
}

static void *prio_probe_query(void *ctx, const char *name) {
    if (!ctx || !name) return NULL;
    const prio_probe_ctx_t *p = (const prio_probe_ctx_t *)ctx;
    if (p->consume && name[0] == 'h') return ctx;
    if (!p->consume && name[0] == 'l') return ctx;
    return NULL;
}

typedef struct fsr_dropin_ctx {
    uint32_t tag;
} fsr_dropin_ctx_t;

static int mock_base_init(const bs_forge_services_v1_t *svc, void **out_ctx) {
    if (!svc || !out_ctx || !svc->register_capability) return BS_FORGE_ERR_INVALID;
    fsr_dropin_ctx_t *p = (fsr_dropin_ctx_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*p));
    if (!p) return BS_FORGE_ERR_NOMEM;
    p->tag = 0xF5330100u;
    bs_cap_desc_v1_t cap_fsr = {
        (uint32_t)sizeof(bs_cap_desc_v1_t), BS_CAP_DOMAIN_POLISH,
        "polish.fsr", "fsr.base.3.1", BS_CAP_VERSION(3u, 1u, 0u),
        BS_CAP_PRIO_BUILTIN, BS_FORGE_ABI_VERSION, 0u, p
    };
    bs_cap_desc_v1_t cap_drv = {
        (uint32_t)sizeof(bs_cap_desc_v1_t), BS_CAP_DOMAIN_DRIVER,
        "driver.mock", "mock.drv.1.0", BS_CAP_VERSION(1u, 0u, 0u),
        BS_CAP_PRIO_BUILTIN, BS_FORGE_ABI_VERSION, 0u, p
    };
    if (svc->register_capability(svc->host_ctx, svc->self_service_id, &cap_fsr) != BS_FORGE_OK ||
        svc->register_capability(svc->host_ctx, svc->self_service_id, &cap_drv) != BS_FORGE_OK) {
        bs_mem_host_free(NULL, p);
        return BS_FORGE_ERR_INVALID;
    }
    *out_ctx = p;
    return BS_FORGE_OK;
}

static int fsr_dropin_init(const bs_forge_services_v1_t *svc, void **out_ctx) {
    if (!svc || !out_ctx || !svc->register_capability) return BS_FORGE_ERR_INVALID;
    fsr_dropin_ctx_t *p = (fsr_dropin_ctx_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*p));
    if (!p) return BS_FORGE_ERR_NOMEM;
    p->tag = 0xF5340000u;
    bs_cap_desc_v1_t cap = {
        (uint32_t)sizeof(bs_cap_desc_v1_t), BS_CAP_DOMAIN_POLISH,
        "polish.fsr", "fsr.dropin.4.0", BS_CAP_VERSION(4u, 0u, 0u),
        BS_CAP_PRIO_DROPIN, BS_FORGE_ABI_VERSION, 0u, p
    };
    int rc = svc->register_capability(svc->host_ctx, svc->self_service_id, &cap);
    if (rc != BS_FORGE_OK) {
        bs_mem_host_free(NULL, p);
        return rc;
    }
    *out_ctx = p;
    return BS_FORGE_OK;
}

static void fsr_dropin_shutdown(void *ctx) {
    bs_mem_host_free(NULL, ctx);
}

static int test_t5_drag_drop_patrons(const char *patrons_dir) {
    /* T5A: Auto-scan real .patron MH_BUNDLE dir + build/casts/ into a fresh Wine/Vulkan-free bs_host_t */
    bs_host_create_info_t hci;
    (void)bs_mem_zero(NULL, &hci, sizeof(hci));
    hci.size         = (uint32_t)sizeof(hci);
    hci.abi_version  = BS_HOST_ABI_VERSION;
    hci.width        = 320u;
    hci.height       = 240u;
    hci.window_mode  = BS_HOST_WINDOW_HEADLESS;
    hci.patrons_dir  = patrons_dir;
    hci.casts_dir    = "build/casts";
    bs_host_t *dh = bs_host_create(&hci);
    if (!dh) {
        fprintf(stderr, "[FAIL] T5_DROPIN_PATRONS: bs_host_create(%s + build/casts) failed\n", patrons_dir);
        return 1;
    }
    int found_recomp = (bs_host_lookup_service(dh, "recomp.demo.v1") != NULL) ? 1 : 0;
    uint32_t reloaded = 99u, casts_reloaded = 99u;
    int rc_rescan      = bs_host_load_patrons_dir(dh, patrons_dir, &reloaded);
    int rc_noent       = bs_host_load_patrons_dir(dh, "build/nonexistent_patrons_dir", NULL);
    int rc_cast_rescan = bs_host_load_casts_dir(dh, "build/casts", &casts_reloaded);
    int rc_cast_noent  = bs_host_load_casts_dir(dh, "build/nonexistent_casts_dir", NULL);

    /* Register baseline mock driver + FSR 3.1 contract so all 4 capability domains are exercised */
    static const bs_forge_services_contract_v1_t kMockBase = {
        .size = (uint32_t)sizeof(bs_forge_services_contract_v1_t),
        .abi_version = BS_FORGE_ABI_VERSION, .service_id = 0u, .name = "mock.base.v1",
        .init = mock_base_init, .shutdown = fsr_dropin_shutdown,
        .on_event = NULL, .on_async_job = NULL, .query_service = NULL,
        .event_priority = BS_FORGE_PRIO_NORMAL,
    };
    int rc_base = bs_host_register_contract(dh, &kMockBase);

    /* Verify unified capability registry across all 4 domains + Forge Polish contract baseline */
    void *forge_polish_ptr = bs_host_lookup_service(dh, BS_FORGE_SERVICE_POLISH_V1);
    bs_cap_info_v1_t c_vol, c_mfx, c_pfx, c_fsr_pre, c_fsr_post, c_drv, c_feat, c_rpc;
    bs_cap_info_v1_t fsr_ranks[4];
    (void)bs_mem_zero(NULL, fsr_ranks, sizeof(fsr_ranks));
    int cap_ok =
        (rc_base == BS_FORGE_OK &&
         bs_host_resolve_capability(dh, BS_CAP_DOMAIN_CAST,    "cast.vol",              &c_vol)     == BS_FORGE_OK &&
         c_vol.service_ptr != NULL && c_vol.impl_version == BS_CAP_VERSION(1u, 0u, 0u) &&
         bs_host_resolve_capability(dh, BS_CAP_DOMAIN_POLISH,  "polish.metalfx",        &c_mfx)     == BS_FORGE_OK &&
         c_mfx.service_ptr == forge_polish_ptr &&
         bs_host_resolve_capability(dh, BS_CAP_DOMAIN_POLISH,  "polish.postfx",         &c_pfx)     == BS_FORGE_OK &&
         c_pfx.service_ptr == forge_polish_ptr &&
         bs_host_resolve_capability(dh, BS_CAP_DOMAIN_POLISH,  "polish.fsr",            &c_fsr_pre) == BS_FORGE_OK &&
         c_fsr_pre.impl_version == BS_CAP_VERSION(3u, 1u, 0u) &&
         bs_host_resolve_capability(dh, BS_CAP_DOMAIN_DRIVER,  "driver.mock",           &c_drv)     == BS_FORGE_OK &&
         c_drv.impl_version == BS_CAP_VERSION(1u, 0u, 0u) &&
         bs_host_resolve_capability(dh, BS_CAP_DOMAIN_FEATURE, "feature.recomp_demo",   &c_feat)    == BS_FORGE_OK &&
         c_feat.service_ptr != NULL &&
         bs_host_resolve_capability(dh, BS_CAP_DOMAIN_FEATURE, "guest.rpc.recomp_demo", &c_rpc)     == BS_FORGE_OK &&
         c_rpc.service_ptr != NULL &&
         bs_host_list_capabilities(dh, BS_CAP_DOMAIN_POLISH,  NULL, NULL, 0u) == 3u &&
         bs_host_list_capabilities(dh, BS_CAP_DOMAIN_DRIVER,  NULL, NULL, 0u) == 1u &&
         bs_host_list_capabilities(dh, BS_CAP_DOMAIN_CAST,    NULL, NULL, 0u) == 1u &&
         bs_host_list_capabilities(dh, BS_CAP_DOMAIN_FEATURE, NULL, NULL, 0u) == 2u);

    /* Drop-in FSR 4.0 upgrade overrides baseline FSR 3.1 while keeping both discoverable in rank order */
    static const bs_forge_services_contract_v1_t kFsr4Dropin = {
        .size = (uint32_t)sizeof(bs_forge_services_contract_v1_t),
        .abi_version = BS_FORGE_ABI_VERSION, .service_id = 0u, .name = "fsr.dropin.v4",
        .init = fsr_dropin_init, .shutdown = fsr_dropin_shutdown,
        .on_event = NULL, .on_async_job = NULL, .query_service = NULL,
        .event_priority = BS_FORGE_PRIO_NORMAL,
    };
    int rc_fsr4 = bs_host_register_contract(dh, &kFsr4Dropin);
    int res_fsr4 = bs_host_resolve_capability(dh, BS_CAP_DOMAIN_POLISH, "polish.fsr", &c_fsr_post);
    uint32_t n_fsr_ranks = bs_host_list_capabilities(dh, BS_CAP_DOMAIN_POLISH, "polish.fsr", fsr_ranks, 4u);
    int ovr_ok = (rc_fsr4 == BS_FORGE_OK && res_fsr4 == BS_FORGE_OK &&
                  c_fsr_post.impl_version == BS_CAP_VERSION(4u, 0u, 0u) &&
                  c_fsr_post.priority == BS_CAP_PRIO_DROPIN &&
                  c_fsr_post.service_ptr != c_fsr_pre.service_ptr &&
                  n_fsr_ranks == 2u &&
                  fsr_ranks[0].impl_version == BS_CAP_VERSION(4u, 0u, 0u) &&
                  fsr_ranks[1].impl_version == BS_CAP_VERSION(3u, 1u, 0u));
    bs_host_destroy(dh);

    /* T5B: Dynamic service_id == 0 auto-assign, duplicate-name guard, and declarative event_priority */
    bs_forge_t *pf = bs_forge_create(NULL);
    if (!pf) {
        fprintf(stderr, "[FAIL] T5_DROPIN_PATRONS: bs_forge_create failed\n");
        return 1;
    }
    static const bs_forge_services_contract_v1_t kLowAbi = {
        .size = (uint32_t)sizeof(bs_forge_services_contract_v1_t),
        .abi_version = BS_FORGE_ABI_VERSION, .service_id = 0u, .name = "prio.low.v1",
        .init = prio_probe_init_low, .shutdown = prio_probe_shutdown,
        .on_event = prio_probe_on_event, .on_async_job = NULL, .query_service = prio_probe_query,
        .event_priority = BS_FORGE_PRIO_NORMAL,
    };
    static const bs_forge_services_contract_v1_t kDupNameAbi = {
        .size = (uint32_t)sizeof(bs_forge_services_contract_v1_t),
        .abi_version = BS_FORGE_ABI_VERSION, .service_id = 0u, .name = "prio.low.v1",
        .init = prio_probe_init_low, .shutdown = prio_probe_shutdown,
        .on_event = prio_probe_on_event, .on_async_job = NULL, .query_service = prio_probe_query,
        .event_priority = BS_FORGE_PRIO_NORMAL,
    };
    static const bs_forge_services_contract_v1_t kHiAbi = {
        .size = (uint32_t)sizeof(bs_forge_services_contract_v1_t),
        .abi_version = BS_FORGE_ABI_VERSION, .service_id = 0u, .name = "prio.overlay.v1",
        .init = prio_probe_init_hi, .shutdown = prio_probe_shutdown,
        .on_event = prio_probe_on_event, .on_async_job = NULL, .query_service = prio_probe_query,
        .event_priority = BS_FORGE_PRIO_OVERLAY,
    };
    uint32_t id1 = 0u, id2 = 0u;
    int r1 = bs_forge_register_contract_ex(pf, &kLowAbi, &id1);
    int rdup = bs_forge_register_contract_ex(pf, &kDupNameAbi, NULL);
    int r2 = bs_forge_register_contract_ex(pf, &kHiAbi, &id2);
    uint32_t dummy = 1u;
    int ev_rc = bs_forge_dispatch_event(pf, BS_FORGE_EVENT_INPUT, &dummy, (uint32_t)sizeof(dummy));
    const prio_probe_ctx_t *clow = (const prio_probe_ctx_t *)bs_forge_lookup_service(pf, "low");
    const prio_probe_ctx_t *chi  = (const prio_probe_ctx_t *)bs_forge_lookup_service(pf, "hi");
    int ok = (found_recomp == 1 && rc_rescan == BS_FORGE_OK && reloaded == 0u &&
              rc_noent == BS_FORGE_ERR_NOENT &&
              rc_cast_rescan == BS_FORGE_OK && casts_reloaded == 0u &&
              rc_cast_noent == BS_FORGE_ERR_NOENT && cap_ok && ovr_ok &&
              r1 == BS_FORGE_OK && rdup == BS_FORGE_ERR_DUP_ID && r2 == BS_FORGE_OK &&
              id1 >= BS_FORGE_DYNAMIC_ID_BASE && id2 > id1 &&
              clow && chi && clow->self_id == id1 && chi->self_id == id2 &&
              ev_rc == BS_FORGE_CONSUMED && chi->hits == 1u && clow->hits == 0u);
    bs_forge_destroy(pf);
    if (!ok) {
        fprintf(stderr, "[FAIL] T5_DROPIN_PATRONS: found=%d rescan=%d/%u cast=%d/%u cap=%d ovr=%d r=(%d,%d,%d) ids=(0x%x,0x%x) ev=%d\n",
                found_recomp, rc_rescan, reloaded, rc_cast_rescan, casts_reloaded, cap_ok, ovr_ok, r1, rdup, r2, id1, id2, ev_rc);
        return 1;
    }
    printf("[PASS] T5_DROPIN_PATRONS: MH_BUNDLE .patron + 1/1 Cast auto-loaded, 4-domain registry + FSR 4.0 drop-in override + prio OVERLAY > NORMAL exact\n");
    return 0;
}

typedef struct t6_bad_frame_ctx {
    bs_host_frame_service_v1_t svc;
    int                        dummy;
} t6_bad_frame_ctx_t;

static void *t6_lookup_bad_frame(void *ctx, const char *name) {
    t6_bad_frame_ctx_t *bc = (t6_bad_frame_ctx_t *)ctx;
    if (bc && name && strcmp(name, BS_HOST_SERVICE_FRAME_V1) == 0) return &bc->svc;
    return NULL;
}

static int test_t6_kind5b_host_hardening(void) {
    bs_host_create_info_t hci;
    (void)bs_mem_zero(NULL, &hci, sizeof(hci));
    hci.size        = (uint32_t)sizeof(hci);
    hci.abi_version = BS_HOST_ABI_VERSION;
    hci.width       = 320u;
    hci.height      = 240u;
    hci.window_mode = BS_HOST_WINDOW_HEADLESS;
    bs_host_t *h = bs_host_create(&hci);
    if (!h) {
        fprintf(stderr, "[FAIL] T6_KIND5B_HOST_HARDENING: bs_host_create failed\n");
        return 1;
    }

    /* 1. bs_host_lookup_frame_v1 must reject a frame service with cmd == NULL */
    t6_bad_frame_ctx_t bc;
    (void)bs_mem_zero(NULL, &bc, sizeof(bc));
    bc.svc.size        = (uint32_t)sizeof(bc.svc);
    bc.svc.abi_version = BS_HOST_FRAME_ABI_V1;
    bc.svc.anvil       = (struct bs_anvil *)&bc.dummy;
    bc.svc.cmd         = NULL;
    bc.svc.vt          = (const struct bs_forge_frame_contract_v1 *)&bc.dummy;
    bs_forge_services_v1_t msvc;
    (void)bs_mem_zero(NULL, &msvc, sizeof(msvc));
    msvc.host_ctx       = &bc;
    msvc.lookup_service = t6_lookup_bad_frame;
    int bad_frame_ok = (bs_host_lookup_frame_v1(&msvc) == NULL);

    /* 2. Missing hotkeys file returns BS_FORGE_ERR_NOENT without crashing */
    int hk_rc = bs_host_load_hotkeys_file(h, "/tmp/bs_kind5b_missing_hotkeys_99999.conf");
    int hk_ok = (hk_rc == BS_FORGE_ERR_NOENT);

    /* 3. Non-.patron directory fails closed before dlopen */
    uint32_t bad_sid = 0xDEADBEEFu;
    int dir_rc = bs_host_load_plugin(h, "build", &bad_sid);
    int dir_ok = (dir_rc == BS_FORGE_ERR_INVALID && bad_sid == 0u);

    /* 4. Invalid window promotion preserves headless display metrics */
    bs_host_create_info_t bad_win = hci;
    int win_rc = bs_host_enable_window(h, &bad_win);
    const bs_display_metrics_t *dm = bs_host_get_display_metrics(h);
    int win_ok = (win_rc == BS_FORGE_ERR_INVALID && dm != NULL && dm->headless == 1u);

    /* 5. Non-AppKit shutdown frees HUD/Forge/Core cleanly and destroy stays safe */
    bs_host_shutdown_non_appkit(h);
    bs_host_destroy(h);

    if (!bad_frame_ok || !hk_ok || !dir_ok || !win_ok) {
        fprintf(stderr, "[FAIL] T6_KIND5B_HOST_HARDENING: frame=%d hk=%d(%d) dir=%d(%d) win=%d(%d)\n",
                bad_frame_ok, hk_ok, hk_rc, dir_ok, dir_rc, win_ok, win_rc);
        return 1;
    }
    printf("[PASS] T6_KIND5B_HOST_HARDENING: null-cmd frame rejected, missing hotkeys NOENT, non-patron dir fail-closed, headless metrics preserved\n");
    return 0;
}

int main(int argc, char **argv) {
    int fails = 0;
    const char *plugin_path = (argc > 1 && argv[1][0]) ? argv[1] : "build/tests/libtest_bs_recomp_plugin.dylib";
    const char *patrons_dir = (argc > 2 && argv[2][0]) ? argv[2] : "build/tests/patrons";

    bs_host_create_info_t hci;
    (void)bs_mem_zero(NULL, &hci, sizeof(hci));
    hci.size         = (uint32_t)sizeof(hci);
    hci.abi_version  = BS_HOST_ABI_VERSION;
    hci.width        = 640u;
    hci.height       = 480u;
    hci.window_mode  = BS_HOST_WINDOW_HEADLESS;
    hci.renderer_tag = "RECOMP->MTL4";
    bs_host_t *host = bs_host_create(&hci);
    if (!host) {
        fprintf(stderr, "[FAIL] bs_host_create failed\n");
        return 1;
    }

    /* Configure Post-FX directly via "forge.polish.v1" (zero legacy subsys_postfx / Vulkan / Wine!) */
    const bs_forge_polish_service_v1_t *pol =
        (const bs_forge_polish_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_POLISH_V1);
    bs_polish_pfx_stage_params_t tm_p;
    (void)bs_mem_zero(NULL, &tm_p, sizeof(tm_p));
    tm_p.tonemap.op       = BS_POLISH_PFX_TONEMAP_ACES;
    tm_p.tonemap.exposure = 1.0f;
    int tm_rc = (pol && pol->vt && pol->vt->pfx_configure_stage)
                    ? pol->vt->pfx_configure_stage(pol->polish, BS_POLISH_PFX_STAGE_TONEMAP, 1u, &tm_p)
                    : -1;

    /* T1: Missing plugin rejected cleanly; valid .dylib loads and rejects duplicate ID */
    uint32_t bad_id = 99u;
    int rc_miss = bs_host_load_plugin(host, "build/tests/nonexistent_recomp_plugin.dylib", &bad_id);
    uint32_t subsys_id = 0u;
    int rc_load = bs_host_load_plugin(host, plugin_path, &subsys_id);
    int rc_dup  = bs_host_load_plugin(host, plugin_path, NULL);
    const recomp_demo_service_v1_t *recomp =
        (const recomp_demo_service_v1_t *)bs_host_lookup_service(host, "recomp.demo.v1");

    if (tm_rc != BS_FORGE_OK || rc_miss != BS_FORGE_ERR_NOENT ||
        rc_load != BS_FORGE_OK || subsys_id != 0x6101u ||
        rc_dup != BS_FORGE_ERR_DUP_ID || !recomp) {
        fprintf(stderr, "[FAIL] T1_RECOMP_PLUGIN_LOAD: tm=%d miss=%d load=%d id=0x%x dup=%d svc=%p\n",
                tm_rc, rc_miss, rc_load, subsys_id, rc_dup, (const void *)recomp);
        fails++;
    } else {
        printf("[PASS] T1_RECOMP_PLUGIN_LOAD: loaded %s (id=0x%x), dup rejected\n", plugin_path, subsys_id);
    }

    /* T2: Drive 3 frames via bs_host_run() and read back raw + Post-FX golden pixels */
    if (recomp) {
        tick_state_t st;
        (void)bs_mem_zero(NULL, &st, sizeof(st));
        st.recomp = recomp;
        bs_host_run_desc_t rdesc = { test_tick_fn, &st, 3ull };
        int rrc = bs_host_run(host, &rdesc);

        uint8_t src_px[64u * 64u * 4u];
        uint8_t dst_px[64u * 64u * 4u];
        (void)bs_mem_zero(NULL, src_px, sizeof(src_px));
        (void)bs_mem_zero(NULL, dst_px, sizeof(dst_px));
        const bs_forge_frame_service_v1_t *fsvc2 =
            (const bs_forge_frame_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_FRAME_V1);
        int rb1 = (fsvc2 && fsvc2->cmd && fsvc2->vt && fsvc2->vt->readback_texture)
            ? fsvc2->vt->readback_texture(fsvc2->cmd, st.src_id, 0u, 0u, 0u, 64u, 64u, 64u * 4u, src_px, (uint32_t)sizeof(src_px))
            : BS_CORE_ERR_INVALID;
        int rb2 = (fsvc2 && fsvc2->cmd && fsvc2->vt && fsvc2->vt->readback_texture)
            ? fsvc2->vt->readback_texture(fsvc2->cmd, st.dst_id, 0u, 0u, 0u, 64u, 64u, 64u * 4u, dst_px, (uint32_t)sizeof(dst_px))
            : BS_CORE_ERR_INVALID;

        size_t mid = (32u * 64u + 32u) * 4u;
        int raw_ok = (src_px[mid + 0u] >= 250u && src_px[mid + 1u] >= 122u && src_px[mid + 1u] <= 134u &&
                      src_px[mid + 2u] >= 58u  && src_px[mid + 2u] <= 70u  && src_px[mid + 3u] == 255u);
        /* ACES tonemap + sRGB encode compresses linear (1.0, 0.5, 0.25) smoothly with R > G > B > 0 */
        int pfx_ok = (dst_px[mid + 0u] > dst_px[mid + 1u] && dst_px[mid + 1u] > dst_px[mid + 2u] &&
                      dst_px[mid + 2u] > 40u && dst_px[mid + 0u] < 255u && dst_px[mid + 3u] == 255u);

        if (rrc != BS_FORGE_OK || st.ticks != 3ull || rb1 != BS_CORE_OK || rb2 != BS_CORE_OK ||
            !raw_ok || !pfx_ok) {
            fprintf(stderr,
                    "[FAIL] T2_RECOMP_DIRECTAIR_AND_POSTFX_GPU: rrc=%d ticks=%llu rb=(%d,%d) "
                    "raw=(%u,%u,%u,%u) pfx=(%u,%u,%u,%u)\n",
                    rrc, (unsigned long long)st.ticks, rb1, rb2,
                    src_px[mid], src_px[mid + 1u], src_px[mid + 2u], src_px[mid + 3u],
                    dst_px[mid], dst_px[mid + 1u], dst_px[mid + 2u], dst_px[mid + 3u]);
            fails++;
        } else {
            printf("[PASS] T2_RECOMP_DIRECTAIR_AND_POSTFX_GPU: 3 frames via bs_host_run, custom vs_recomp/fs_recomp, "
                   "raw=(%u,%u,%u,%u) -> ACES=(%u,%u,%u,%u)\n",
                   src_px[mid], src_px[mid + 1u], src_px[mid + 2u], src_px[mid + 3u],
                   dst_px[mid], dst_px[mid + 1u], dst_px[mid + 2u], dst_px[mid + 3u]);
        }
    }

    /* T3: Legacy "forge.slots.v1" integer slot broker is retired (Option A handles only) */
    if (bs_host_lookup_service(host, "forge.slots.v1") != NULL) {
        fprintf(stderr, "[FAIL] T3_LEGACY_SLOT_BROKER_RETIRED: forge.slots.v1 still registered\n");
        fails++;
    } else {
        printf("[PASS] T3_LEGACY_SLOT_BROKER_RETIRED: forge.slots.v1 removed; Option A doorways only\n");
    }

    bs_host_destroy(host);
    fails += test_t5_drag_drop_patrons(patrons_dir);
    fails += test_t6_kind5b_host_hardening();
    printf("BS_HOST_RECOMP_GPU_SUMMARY: fails=%d\n", fails);
    return (fails == 0) ? 0 : 1;
}
