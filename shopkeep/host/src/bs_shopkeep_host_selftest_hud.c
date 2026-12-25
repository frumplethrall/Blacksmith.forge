/* Blacksmith/shopkeep/host/src/bs_shopkeep_host_selftest_hud.c */
#include "bs_shopkeep_host_selftest_hud.h"
#include "bs_shopkeep_host_selftest_ui.h"
#include "bs_bellows_mem_ops.h"
#include "bs_forge_frame_contract.h"
#include <stdio.h>
#include <string.h>

int st_core_fb_render(void *vctx, const bs_selftest_gfx_frame_req_t *req, bs_tex_id *out_tex,
                      char *label, uint32_t lcap, char *detail, uint32_t dcap) {
    st_core_fb_t *f = (st_core_fb_t *)vctx;
    if (!f || !f->res || !f->res->vt || !f->res->vt->create_tex || !f->res->vt->update_tex ||
        !req || !out_tex || !req->width || !req->height) {
        return -1;
    }
    if (label && lcap) (void)snprintf(label, lcap, "Blacksmith Metal 4 Core");
    if (f->w != req->width || f->h != req->height || !BS_TEX_ID_IS_VALID(f->tex)) {
        st_core_fb_cleanup(f);
        bs_core_texture_desc_t td; (void)bs_mem_zero(NULL, &td, sizeof(td));
        td.width = req->width; td.height = req->height; td.pixel_format = BS_CORE_FMT_BGRA8_UNORM;
        td.mip_levels = 1u; td.sample_count = 1u; td.usage_flags = 1u | 2u | 8u;
        f->tex = f->res->vt->create_tex(f->res->res, &td);
        f->px  = (uint8_t *)bs_mem_host_calloc(NULL, (uint64_t)req->width * req->height, 4u);
        if (!BS_TEX_ID_IS_VALID(f->tex) || !f->px) { st_core_fb_cleanup(f); return -2; }
        f->w = req->width; f->h = req->height;
    }
    bs_selftest_draw_rgb_triangle(f->px, f->w, f->h, f->w * 4u, req->phase_rad);
    bs_core_upload_tex_desc_t ud; (void)bs_mem_zero(NULL, &ud, sizeof(ud));
    ud.width = f->w; ud.height = f->h; ud.bytes_per_row = f->w * 4u;
    if (f->res->vt->update_tex(f->res->res, f->tex, &ud, f->px, f->w * f->h * 4u) != BS_CORE_OK) {
        if (detail && dcap) (void)snprintf(detail, dcap, "Core texture upload failed");
        return -3;
    }
    *out_tex = f->tex;
    if (detail && dcap) (void)snprintf(detail, dcap, "Metal 4 standalone RGB triangle");
    return 0;
}

void st_core_fb_cleanup(void *vctx) {
    st_core_fb_t *f = (st_core_fb_t *)vctx;
    if (!f) return;
    if (BS_TEX_ID_IS_VALID(f->tex) && f->res && f->res->vt && f->res->vt->destroy_tex)
        f->res->vt->destroy_tex(f->res->res, f->tex, 0ull);
    bs_mem_host_free(NULL, f->px);
    f->tex = (bs_tex_id){ 0ull }; f->px = NULL; f->w = 0u; f->h = 0u;
}

void st_ovl_hud_init(st_ovl_hud_t *oh, bs_host_t *host, uint32_t show_huds) {
    if (!oh) return;
    (void)bs_mem_zero(NULL, oh, sizeof(*oh));
    if (!host || !show_huds) return;
    const p_overlay_service_v1_t *ovl = (const p_overlay_service_v1_t *)bs_host_lookup_service(host, P_OVERLAY_SERVICE_NAME);
    if (!ovl || !ovl->create_overlay || !ovl->lock_cpu_frame || !ovl->present_cpu_frame) return;
    p_overlay_create_desc_t d; (void)bs_mem_zero(NULL, &d, sizeof(d));
    d.size = (uint32_t)sizeof(d); d.surface_kind = P_OVL_SURFACE_CPU_BGRA;
    d.anchor = BS_OVERLAY_ANCHOR_CUSTOM_RECT; d.z_order = 50;
    d.width = 760u; d.height = 76u; d.opacity = 0.96f; d.name = "Blacksmith Test Build HUD";
    uint32_t id = 0u;
    if (ovl->create_overlay(ovl->ctx, &d, NULL, NULL, &id) == P_OVL_OK && id != 0u) {
        if (ovl->set_custom_rect) (void)ovl->set_custom_rect(ovl->ctx, id, 0.04f, 0.80f, 0.92f, 0.16f);
        oh->ovl = ovl; oh->ovl_id = id;
    }
}

void st_ovl_hud_update(st_ovl_hud_t *oh, uint32_t idx, uint32_t total, uint32_t pass_m,
                       uint32_t fail_m, float prog, const char *l1, const char *l2) {
    if (!oh || !oh->ovl || !oh->ovl_id) return;
    p_overlay_frame_map_t fm; (void)bs_mem_zero(NULL, &fm, sizeof(fm));
    if (oh->ovl->lock_cpu_frame(oh->ovl->ctx, oh->ovl_id, &fm) != P_OVL_OK || !fm.pixels) return;
    bs_selftest_draw_overlay_banner((uint8_t *)fm.pixels, fm.width, fm.height, fm.pitch,
                                    idx, total, pass_m, fail_m, prog, l1, l2);
    (void)oh->ovl->present_cpu_frame(oh->ovl->ctx, oh->ovl_id);
}

void st_ovl_hud_destroy(st_ovl_hud_t *oh) {
    if (oh && oh->ovl && oh->ovl_id && oh->ovl->destroy_overlay) oh->ovl->destroy_overlay(oh->ovl->ctx, oh->ovl_id);
    if (oh) (void)bs_mem_zero(NULL, oh, sizeof(*oh));
}

void st_verify_frame(const bs_forge_display_service_v1_t *disp, bs_nibbler_t *nib,
                     uint64_t base_faults, bs_tex_id tex, bs_selftest_gfx_stage_result_t *res) {
    bs_core_tex_stats_t ts; (void)bs_mem_zero(NULL, &ts, sizeof(ts));
    if (!disp || !disp->vt || !disp->vt->inspect_texture ||
        disp->vt->inspect_texture(disp->display, tex, 0u, 0u, 0u, &ts) != BS_CORE_OK) {
        res->err_kind = BS_SELFTEST_ERR_RENDER;
        (void)snprintf(res->detail, sizeof(res->detail), "Unable to inspect rendered GPU texture");
        return;
    }
    res->sampled_texels   = ts.sampled_texels;
    res->non_black_texels = (ts.sampled_texels >= ts.zero_texels) ? (ts.sampled_texels - ts.zero_texels) : 0u;
    res->nan_texels = ts.nan_texels; res->inf_texels = ts.inf_texels;
    if (nib) {
        bs_nibbler_stats_t ns; bs_nibbler_get_stats(nib, NULL, &ns);
        res->nibbler_faults = (ns.total_emitted > base_faults) ? (uint32_t)(ns.total_emitted - base_faults) : 0u;
    }
    if (res->nan_texels || res->inf_texels) {
        res->err_kind = BS_SELFTEST_ERR_NAN_INF;
        (void)snprintf(res->detail, sizeof(res->detail), "Output had %u NaN / %u Inf pixels", res->nan_texels, res->inf_texels);
    } else if (!res->sampled_texels || !res->non_black_texels) {
        res->err_kind = BS_SELFTEST_ERR_BLACK_FRAME;
        (void)snprintf(res->detail, sizeof(res->detail), "Rendered frame was completely black (0/%u lit pixels)", res->sampled_texels);
    } else if ((ts.max_rgba[0] - ts.min_rgba[0]) < 0.15f &&
               (ts.max_rgba[1] - ts.min_rgba[1]) < 0.15f &&
               (ts.max_rgba[2] - ts.min_rgba[2]) < 0.15f) {
        res->err_kind = BS_SELFTEST_ERR_BLACK_FRAME;
        (void)snprintf(res->detail, sizeof(res->detail), "Output was a flat solid frame (no visible triangle geometry)");
    } else if (res->nibbler_faults) {
        res->err_kind = BS_SELFTEST_ERR_FAULTS;
        (void)snprintf(res->detail, sizeof(res->detail), "Renderer tripped %u Core/Nibbler fault(s)", res->nibbler_faults);
    } else {
        res->passed = 1u; res->err_kind = BS_SELFTEST_ERR_NONE;
    }
}

void st_present_and_banner(const bs_forge_display_service_v1_t *disp, const bs_forge_frame_service_v1_t *frm,
                           const bs_forge_sync_service_v1_t *sync, st_ovl_hud_t *hud, uint32_t windowed,
                           bs_tex_id tex, uint64_t *seq, uint32_t idx, uint32_t cnt, uint32_t pm,
                           uint32_t fm, float prog, const char *gpu, const bs_selftest_gfx_stage_result_t *sr) {
    if (windowed && disp && disp->vt && disp->vt->present_copy && disp->vt->commit_encoders &&
        frm && frm->vt && frm->vt->enc_primary) {
        struct bs_core_cmd_enc *enc = frm->vt->enc_primary(frm->cmd);
        if (enc != NULL) {
            uint64_t sub = (sync && sync->vt && sync->vt->submitted_serial) ? sync->vt->submitted_serial(sync->sync) : 0ull;
            uint64_t s = (sub >= *seq) ? (sub + 1ull) : (*seq + 1ull);
            *seq = s;
            disp->vt->present_copy(disp->display, enc, tex, s);
            disp->vt->commit_encoders(disp->display, &enc, 1u, s);
        }
    }
    char l1[96], l2[96];
    (void)snprintf(l1, sizeof(l1), "TEST BUILD %u/%u: %s", idx + 1u, cnt, sr->patron_label[0] ? sr->patron_label : sr->cap_name);
    (void)snprintf(l2, sizeof(l2), "%s - %s", (gpu && gpu[0]) ? gpu : "METAL 4", sr->passed ? "PASS" : "CHECK FAILED");
    st_ovl_hud_update(hud, idx, cnt, pm, fm, prog, l1, l2);
}

uint32_t st_collect_stages(bs_host_t *host, const bs_selftest_gfx_service_v1_t **svcs,
                           bs_selftest_showcase_report_t *out, const bs_selftest_gfx_service_v1_t *fb) {
    bs_cap_info_v1_t caps[64];
    uint32_t nc = bs_host_list_capabilities(host, BS_CAP_DOMAIN_ANY, NULL, caps, 64u);
    uint32_t cnt = 0u;
    size_t plen = strlen(BS_SELFTEST_GFX_CAP_PREFIX);
    for (uint32_t i = 0u; i < nc && cnt < BS_SELFTEST_MAX_STAGES; i++) {
        if (strncmp(caps[i].cap_name, BS_SELFTEST_GFX_CAP_PREFIX, plen) != 0 || !caps[i].service_ptr) continue;
        int dup = 0;
        for (uint32_t j = 0u; j < cnt; j++) if (strcmp(out->stages[j].cap_name, caps[i].cap_name) == 0) dup = 1;
        if (dup) continue;
        svcs[cnt] = (const bs_selftest_gfx_service_v1_t *)caps[i].service_ptr;
        (void)snprintf(out->stages[cnt++].cap_name, sizeof(out->stages[0].cap_name), "%s", caps[i].cap_name);
    }
    if (cnt == 0u && fb) {
        svcs[0] = fb;
        (void)snprintf(out->stages[0].cap_name, sizeof(out->stages[0].cap_name), "selftest.gfx.core");
        cnt = 1u;
    }
    return cnt;
}
