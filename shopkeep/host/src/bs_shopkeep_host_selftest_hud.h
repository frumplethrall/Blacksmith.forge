/* Blacksmith/shopkeep/host/src/bs_shopkeep_host_selftest_hud.h */
#ifndef BS_SHOPKEEP_HOST_SELFTEST_HUD_H
#define BS_SHOPKEEP_HOST_SELFTEST_HUD_H

#include "bs_abi_patron_services.h"
#include "bs_abi_selftest.h"
#include "bs_forge_display_contract.h"
#include "bs_forge_frame_contract.h"
#include "bs_forge_resource_contract.h"
#include "bs_forge_sync_contract.h"
#include "bs_nibbler.h"
#include "bs_shopkeep_host.h"

typedef struct st_core_fb {
    const bs_forge_resource_service_v1_t *res;
    bs_tex_id                             tex;
    uint8_t                              *px;
    uint32_t                              w, h;
} st_core_fb_t;

typedef struct st_ovl_hud {
    const p_overlay_service_v1_t *ovl;
    uint32_t                      ovl_id;
} st_ovl_hud_t;

int  st_core_fb_render(void *ctx, const bs_selftest_gfx_frame_req_t *req, bs_tex_id *out_tex,
                       char *label, uint32_t lcap, char *detail, uint32_t dcap);
void st_core_fb_cleanup(void *ctx);
void st_ovl_hud_init(st_ovl_hud_t *oh, bs_host_t *host, uint32_t show_huds);
void st_ovl_hud_update(st_ovl_hud_t *oh, uint32_t idx, uint32_t total, uint32_t pass_m,
                       uint32_t fail_m, float prog, const char *l1, const char *l2);
void st_ovl_hud_destroy(st_ovl_hud_t *oh);
void st_verify_frame(const bs_forge_display_service_v1_t *disp, bs_nibbler_t *nib,
                     uint64_t base_faults, bs_tex_id tex, bs_selftest_gfx_stage_result_t *res);
void st_present_and_banner(const bs_forge_display_service_v1_t *disp, const bs_forge_frame_service_v1_t *frm,
                           const bs_forge_sync_service_v1_t *sync, st_ovl_hud_t *hud, uint32_t windowed,
                           bs_tex_id tex, uint64_t *seq, uint32_t idx, uint32_t cnt, uint32_t pm,
                           uint32_t fm, float prog, const char *gpu, const bs_selftest_gfx_stage_result_t *sr);
uint32_t st_collect_stages(bs_host_t *host, const bs_selftest_gfx_service_v1_t **svcs,
                           bs_selftest_showcase_report_t *out, const bs_selftest_gfx_service_v1_t *fb);
#endif
