/* Blacksmith/shopkeep/host/src/bs_shopkeep_host_selftest.c — Sequential Patron GPU Showcase. */
#include "bs_shopkeep_host.h"
#include "bs_shopkeep_host_selftest_hud.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"
#include "bs_forge_sync_contract.h"
#include <stdio.h>
typedef struct st_run_ctx {
    const bs_selftest_gfx_service_v1_t  *svcs[BS_SELFTEST_MAX_STAGES];
    bs_selftest_showcase_report_t       *out;
    const bs_forge_display_service_v1_t *disp;
    const bs_forge_frame_service_v1_t   *frm;
    const bs_forge_sync_service_v1_t    *sync;
    bs_nibbler_t *nib; st_ovl_hud_t hud;
    uint32_t w, h, windowed, frames_cap, stage_ms, count, cur, sframes, pass_m, fail_m;
    uint64_t t0_ns, base_faults, seq;
} st_run_ctx_t;
static int st_tick(bs_host_t *host, void *vctx, uint64_t fidx, double dt) {
    (void)fidx; (void)dt;
    st_run_ctx_t *c = (st_run_ctx_t *)vctx;
    if (!c || c->cur >= c->count) return 1;
    const bs_selftest_gfx_service_v1_t *sv = c->svcs[c->cur];
    bs_selftest_gfx_stage_result_t *sr = &c->out->stages[c->cur];
    uint64_t now = bs_os_uptime_ns();
    if (c->sframes == 0u) {
        c->t0_ns = now; c->base_faults = 0ull;
        if (c->nib) { bs_nibbler_stats_t ns; bs_nibbler_get_stats(c->nib, NULL, &ns); c->base_faults = ns.total_emitted; }
        char ttl[96]; (void)snprintf(ttl, sizeof(ttl), "Test Build (%u/%u) - %s", c->cur + 1u, c->count, sr->cap_name);
        bs_host_set_window_title(host, ttl); bs_host_set_active_patron(host, sr->cap_name, "");
    }
    bs_selftest_gfx_frame_req_t req = { (uint32_t)sizeof(req), c->w, c->h, c->sframes, (float)((double)(now - c->t0_ns) * 1.6e-9) };
    bs_tex_id tex = { 0ull };
    int rc = (sv && sv->render_frame) ? sv->render_frame(sv->ctx, &req, &tex, sr->patron_label, sizeof(sr->patron_label), sr->detail, sizeof(sr->detail)) : -1;
    if (sr->patron_label[0] && c->sframes == 0u) bs_host_set_active_patron(host, sr->patron_label, "");
    if (rc != 0 || !BS_TEX_ID_IS_VALID(tex)) {
        sr->rc = rc; sr->err_kind = BS_SELFTEST_ERR_RENDER; c->fail_m |= (1u << c->cur);
        if (!sr->detail[0]) (void)snprintf(sr->detail, sizeof(sr->detail), "render_frame returned error %d", rc);
        if (sv && sv->cleanup) sv->cleanup(sv->ctx);
        c->cur++; c->sframes = 0u; return (c->cur >= c->count) ? 1 : 0;
    }
    if (c->sframes == 0u) {
        if (c->sync && c->sync->vt && c->sync->vt->wait_idle) (void)c->sync->vt->wait_idle(c->sync->sync, 2000u);
        st_verify_frame(c->disp, c->nib, c->base_faults, tex, sr);
        if (sr->passed) c->pass_m |= (1u << c->cur); else c->fail_m |= (1u << c->cur);
    }
    c->sframes++; sr->frames_rendered = c->sframes;
    double ms = (double)(bs_os_uptime_ns() - c->t0_ns) / 1e6;
    float prog = c->windowed ? (float)(ms / (double)c->stage_ms) : (float)c->sframes / (float)c->frames_cap;
    st_present_and_banner(c->disp, c->frm, c->sync, &c->hud, c->windowed, tex, &c->seq, c->cur, c->count, c->pass_m, c->fail_m, prog, c->out->win_gpu_name, sr);
    if (!sr->passed || (c->windowed && ms >= (double)c->stage_ms) || (!c->windowed && c->sframes >= c->frames_cap)) {
        sr->avg_fps = (ms > 1.0) ? (float)((double)c->sframes * 1000.0 / ms) : 60.0f;
        if (sv && sv->cleanup) sv->cleanup(sv->ctx);
        c->cur++; c->sframes = 0u;
    }
    return (c->cur >= c->count) ? 1 : 0;
}

int bs_host_run_gfx_showcase_on_host(bs_host_t *host, const bs_selftest_showcase_cfg_t *cfg, bs_selftest_showcase_report_t *out) {
    if (!host || !out) return BS_FORGE_ERR_INVALID;
    (void)bs_mem_zero(NULL, out, sizeof(*out)); st_run_ctx_t c; (void)bs_mem_zero(NULL, &c, sizeof(c));
    c.out = out; c.nib = bs_host_get_nibbler(host); c.windowed = cfg ? cfg->windowed : 0u;
    c.disp = (const bs_forge_display_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_DISPLAY_V1);
    c.frm  = (const bs_forge_frame_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_FRAME_V1);
    c.sync = (const bs_forge_sync_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_SYNC_V1);
    c.w = (cfg && cfg->width) ? cfg->width : (c.windowed ? 1280u : 256u); c.h = (cfg && cfg->height) ? cfg->height : (c.windowed ? 720u : 256u);
    c.frames_cap = (cfg && cfg->frames_per_stage) ? cfg->frames_per_stage : 3u; c.stage_ms = (cfg && cfg->stage_ms) ? cfg->stage_ms : 2600u;
    const bs_temper_profile_t *tp = bs_host_get_temper_profile(host);
    if (tp && tp->win_gpu.gpu_name[0]) (void)snprintf(out->win_gpu_name, sizeof(out->win_gpu_name), "%s", tp->win_gpu.gpu_name);
    st_core_fb_t fb = { (const bs_forge_resource_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_RESOURCE_V1), { 0ull }, NULL, 0u, 0u };
    const bs_selftest_gfx_service_v1_t fb_svc = { (uint32_t)sizeof(fb_svc), BS_SELFTEST_GFX_ABI_V1, &fb, st_core_fb_render, st_core_fb_cleanup };
    c.count = st_collect_stages(host, c.svcs, out, &fb_svc); out->stage_count = c.count;
    st_ovl_hud_init(&c.hud, host, cfg ? cfg->show_huds : 0u);
    out->overlay_hud_active = c.hud.ovl_id ? 1u : 0u; out->profiler_hud_active = (c.windowed && cfg && cfg->show_huds) ? 1u : 0u;
    if (c.windowed) { bs_host_run_desc_t rd = { st_tick, &c, 0u }; (void)bs_host_run(host, &rd); }
    else { while (st_tick(host, &c, c.seq, 0.016) == 0) {} }
    if (c.cur < c.count && c.svcs[c.cur] && c.svcs[c.cur]->cleanup) c.svcs[c.cur]->cleanup(c.svcs[c.cur]->ctx);
    st_ovl_hud_destroy(&c.hud); out->passed = (c.count > 0u && c.cur == c.count && c.fail_m == 0u && c.pass_m != 0u) ? 1u : 0u;
    for (uint32_t i = 0u; i < c.count && !out->err_kind; i++)
        if (!out->stages[i].passed) out->err_kind = out->stages[i].err_kind ? out->stages[i].err_kind : BS_SELFTEST_ERR_RENDER;
    (void)snprintf(out->summary, sizeof(out->summary), out->passed ? "All %u renderer stage(s) passed." : "One or more renderer stages failed.", c.count);
    return BS_FORGE_OK;
}

int bs_host_run_gfx_showcase(const bs_selftest_showcase_cfg_t *cfg, bs_selftest_showcase_report_t *out) {
    if (!out) return BS_FORGE_ERR_INVALID;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    bs_host_create_info_t hci; (void)bs_mem_zero(NULL, &hci, sizeof(hci));
    hci.size = (uint32_t)sizeof(hci); hci.abi_version = BS_HOST_ABI_VERSION;
    hci.width = (cfg && cfg->width) ? cfg->width : ((cfg && cfg->windowed) ? 1280u : 256u);
    hci.height = (cfg && cfg->height) ? cfg->height : ((cfg && cfg->windowed) ? 720u : 256u);
    hci.window_mode = (cfg && cfg->windowed) ? BS_HOST_WINDOW_FULL : BS_HOST_WINDOW_HEADLESS;
    hci.enable_profile = (cfg && cfg->show_huds) ? 1u : 0u; hci.uma_pool_bytes = 4u * 1024u * 1024u;
    hci.window_title = "Blacksmith Test Build"; hci.patrons_dir = cfg ? cfg->patrons_dir : NULL;
    hci.casts_dir = cfg ? cfg->casts_dir : NULL; hci.patrons_conf_path = cfg ? cfg->patrons_conf_path : NULL;
    bs_host_t *host = bs_host_create(&hci);
    if (!host) { out->err_kind = BS_SELFTEST_ERR_BOOT; (void)snprintf(out->summary, sizeof(out->summary), "Couldn't boot Metal 4 window."); return BS_FORGE_ERR_INVALID; }
    int rc = bs_host_run_gfx_showcase_on_host(host, cfg, out);
    bs_host_fence_callbacks(host, 2000u); bs_host_destroy(host); return rc;
}
