/* Blacksmith/shopkeep/host/src/bs_shopkeep_host_selftest_hud.c */
#include "bs_shopkeep_host_selftest_hud.h"
#include "bs_shopkeep_host_selftest_ui.h"
#include "bs_bellows_mem_ops.h"
#include <stdio.h>

int st_core_fb_render(void *vctx, const bs_selftest_gfx_frame_req_t *req, bs_tex_id *out_tex,
                      char *label, uint32_t lcap, char *detail, uint32_t dcap) {
    st_core_fb_t *f = (st_core_fb_t *)vctx;
    if (!f || !f->res || !req || !out_tex || !req->width || !req->height) return -1;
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
