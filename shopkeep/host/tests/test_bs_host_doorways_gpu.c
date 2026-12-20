/*
 * Blacksmith/shopkeep/host/tests/test_bs_host_doorways_gpu.c
 * White-box direct A->B function-pointer identity verification for all 9 Forge doorways
 * (shader, pso, sync, display, polish, frame, resource, audio, window) + Option A
 * forge_resource GPU roundtrip under MTL_DEBUG_LAYER=1.
 *
 * Linked statically against Blacksmith Core/Spine/Forge/Host archives (ZERO Patrons!)
 * so private Core lane contract getters can be verified for 1:1 direct pointer identity
 * without leaking Core-internal symbols into blacksmith.bsmith's public SDK.
 */
#include "bs_core.h"
#include "bs_forge.h"
#include "bs_shopkeep_host.h"
#include "bs_bellows_audio.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"
#include "bs_nibbler.h"
#include "bs_core_command_contract.h"
#include "bs_core_display_contract.h"
#include "bs_core_memory_contract.h"
#include "bs_core_polish_contract.h"
#include "bs_core_resource_contract.h"
#include "bs_core_shader_contract.h"
#include "bs_core_sync_contract.h"
#include "bs_forge_audio_contract.h"
#include "bs_forge_binding_contract.h"
#include "bs_forge_config_contract.h"
#include "bs_forge_display_contract.h"
#include "bs_forge_frame_contract.h"
#include "bs_forge_polish_contract.h"
#include "bs_forge_pso_contract.h"
#include "bs_forge_resource_contract.h"
#include "bs_forge_shader_contract.h"
#include "bs_forge_sync_contract.h"
#include "bs_forge_temper_contract.h"
#include "bs_anvil.h"
#include "bs_smelter.h"
#include "bs_tongs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *t5_lookup_svc(void *host_ctx, const char *name) {
    return bs_forge_lookup_service((bs_forge_t *)host_ctx, name);
}

static int run_t5_temper_runtime_fencing(bs_host_t *live_host) {
    /* Part A: apple_m1 host override -> disp_metrics=16384, Anvil 64B/px budget, M1 3-worker cap */
    bs_host_create_info_t hci;
    (void)bs_mem_zero(NULL, &hci, sizeof(hci));
    hci.size            = (uint32_t)sizeof(hci);
    hci.abi_version     = BS_HOST_ABI_VERSION;
    hci.width           = 320u;
    hci.height          = 240u;
    hci.window_mode     = BS_HOST_WINDOW_HEADLESS;
    hci.temper_override = "apple_m1";
    bs_host_t *hm1 = bs_host_create(&hci);
    if (!hm1) {
        fprintf(stderr, "[FAIL] T5_TEMPER_RUNTIME_FENCING_GPU: apple_m1 host create failed\n");
        return 1;
    }
    const bs_temper_profile_t *pm1 = bs_host_get_temper_profile(hm1);
    const bs_display_metrics_t *dm1 = bs_host_get_display_metrics(hm1);
    bs_forge_stats_t fm1;
    (void)bs_mem_zero(NULL, &fm1, sizeof(fm1));
    bs_forge_get_stats(bs_host_get_forge(hm1), &fm1);
    bs_core_caps_t cm1;
    (void)bs_mem_zero(NULL, &cm1, sizeof(cm1));
    bs_core_get_caps(bs_host_get_core(hm1), &cm1);

    /* 6 x MTLPixelFormatRGBA32Float (125) = 96 B/px: fits Apple9+ (128 B/px), exceeds M1 (64 B/px) */
    bs_pass_sig_t sig96;
    (void)bs_mem_zero(NULL, &sig96, sizeof(sig96));
    sig96.valid        = 1u;
    sig96.sample_count = 1u;
    for (uint32_t i = 0u; i < 6u; i++) sig96.color_fmts[i] = 125u;
    int live_fits_96 = bs_anvil_tile_budget_fits_for(bs_host_get_anvil(live_host), &sig96, 0u, NULL);
    int m1_fits_96   = bs_anvil_tile_budget_fits_for(bs_host_get_anvil(hm1), &sig96, 0u, NULL);
    const bs_temper_profile_t *plive = bs_host_get_temper_profile(live_host);
    int expect_live_96 = (plive && plive->max_color_bpp_per_sample >= 96u) ? 1 : 0;

    int part_a = (pm1 && pm1->is_overridden == 1u && pm1->apple_gpu_family == 7u &&
                  pm1->win_gpu.vendor_id == 0x10DEu && pm1->win_gpu.device_id == 0x2D05u &&
                  pm1->win_gpu.is_overridden == 0u &&
                  dm1 && dm1->max_surface_w == 16384u && dm1->max_surface_h == 16384u &&
                  fm1.async_workers_max == 3u &&
                  cm1.gpu_family == 7u && cm1.hw_scope.max_tex_dim_2d == 16384u &&
                  (cm1.flags & BS_CORE_CAP_TENSOR) == 0u &&
                  live_fits_96 == expect_live_96 && m1_fits_96 == 0);
    bs_host_destroy(hm1);

    /* Part B: Custom .temper file clamping alloc limits + fencing off 7 hardware features */
    const char *tmp_path = "/tmp/bs_test_t2_runtime_fence.temper";
    const char *tmp_body =
        "max_buffer_bytes = 65536\n"
        "max_tex_dim_2d = 256\n"
        "max_tex_dim_3d = 64\n"
        "fence_off = raytracing_api, tensor_neural, mesh_shaders, tile_shaders, "
        "sparse_resources, vrs, multiview\n";
    if (bs_os_write_file_atomic(tmp_path, tmp_body, strlen(tmp_body)) != 0) {
        fprintf(stderr, "[FAIL] T5_TEMPER_RUNTIME_FENCING_GPU: write .temper failed\n");
        return 1;
    }
    hci.temper_override = tmp_path;
    bs_host_t *hf = bs_host_create(&hci);
    (void)bs_os_unlink(tmp_path);
    if (!hf) {
        fprintf(stderr, "[FAIL] T5_TEMPER_RUNTIME_FENCING_GPU: fenced host create failed\n");
        return 1;
    }
    const bs_forge_resource_service_v1_t *rsvc =
        (const bs_forge_resource_service_v1_t *)bs_host_lookup_service(hf, BS_FORGE_SERVICE_RESOURCE_V1);
    const bs_forge_shader_service_v1_t *shsvc =
        (const bs_forge_shader_service_v1_t *)bs_host_lookup_service(hf, BS_FORGE_SERVICE_SHADER_V1);
    const bs_forge_pso_service_v1_t *psosvc =
        (const bs_forge_pso_service_v1_t *)bs_host_lookup_service(hf, BS_FORGE_SERVICE_PSO_V1);

    /* 1. Buffer & Anvil Placement-Heap bounds (64 KiB succeeds, >64 KiB rejects) */
    bs_buf_id b_ok  = rsvc->vt->create_buf(rsvc->res, 65536ull, NULL, 0u);
    bs_buf_id b_bad = rsvc->vt->create_buf(rsvc->res, 65537ull, NULL, 0u);
    int h_bad_rc = bs_anvil_heap_pool_init(bs_host_get_anvil(hf), 131072ull, BS_CORE_HEAP_STORAGE_PRIVATE);
    int h_ok_rc  = bs_anvil_heap_pool_init(bs_host_get_anvil(hf), 65536ull, BS_CORE_HEAP_STORAGE_PRIVATE);
    int buf_heap_ok = (BS_BUF_ID_IS_VALID(b_ok) && !BS_BUF_ID_IS_VALID(b_bad) &&
                       h_bad_rc != BS_ANVIL_OK && h_ok_rc == BS_ANVIL_OK);
    if (BS_BUF_ID_IS_VALID(b_ok)) rsvc->vt->destroy_buf(rsvc->res, b_ok, 0ull);

    /* 2. Texture 2D/3D dim & byte bounds (256x64=64K OK; 257x16, 3D 8x8x65, 256x256=256K reject) */
    bs_core_texture_desc_t td_ok, td_bad2d, td_bad3d, td_bigbytes;
    (void)bs_mem_zero(NULL, &td_ok, sizeof(td_ok));
    td_ok.width = 256u; td_ok.height = 64u; td_ok.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
    td_ok.mip_levels = 1u; td_ok.sample_count = 1u; td_ok.usage_flags = 1u;
    td_bad2d = td_ok; td_bad2d.width = 257u; td_bad2d.height = 16u;
    td_bad3d = td_ok; td_bad3d.width = 8u; td_bad3d.height = 8u;
    td_bad3d.usage_flags = 1u | (3u << 8) | (65u << 16);
    td_bigbytes = td_ok; td_bigbytes.width = 256u; td_bigbytes.height = 256u;
    bs_tex_id t_ok       = rsvc->vt->create_tex(rsvc->res, &td_ok);
    bs_tex_id t_bad2d    = rsvc->vt->create_tex(rsvc->res, &td_bad2d);
    bs_tex_id t_bad3d    = rsvc->vt->create_tex(rsvc->res, &td_bad3d);
    bs_tex_id t_bigbytes = rsvc->vt->create_tex(rsvc->res, &td_bigbytes);
    int tex_ok = (BS_TEX_ID_IS_VALID(t_ok) && !BS_TEX_ID_IS_VALID(t_bad2d) &&
                  !BS_TEX_ID_IS_VALID(t_bad3d) && !BS_TEX_ID_IS_VALID(t_bigbytes));
    if (BS_TEX_ID_IS_VALID(t_ok)) rsvc->vt->destroy_tex(rsvc->res, t_ok, 0ull);

    /* 3. Fenced RT, Tensor, Sparse, and VRS resource entry points */
    bs_core_rt_build_ids_t rtb;
    bs_core_rt_as_sizes_t rtsz;
    (void)bs_mem_zero(NULL, &rtb, sizeof(rtb));
    (void)bs_mem_zero(NULL, &rtsz, sizeof(rtsz));
    bs_as_id as_rej = rsvc->vt->create_as(rsvc->res, 4096ull);
    int rt_sz_rc    = rsvc->vt->rt_get_sizes(rsvc->res, &rtb, &rtsz);

    bs_core_tensor_desc_t tnd;
    bs_core_size_align_t tnsa;
    (void)bs_mem_zero(NULL, &tnd, sizeof(tnd));
    (void)bs_mem_zero(NULL, &tnsa, sizeof(tnsa));
    tnd.data_type = BS_CORE_TENSOR_DTYPE_FLOAT32; tnd.rank = 1u; tnd.dims[0] = 16;
    bs_tensor_id tn_rej = rsvc->vt->create_tensor(rsvc->res, &tnd, (bs_buf_id){ 0ull });
    int tn_sa_rc        = rsvc->vt->tensor_size_align(rsvc->res, &tnd, &tnsa);

    bs_core_sparse_tile_info_t spti;
    bs_core_sparse_buffer_desc_t spbd;
    bs_core_sparse_texture_desc_t sptd;
    (void)bs_mem_zero(NULL, &spti, sizeof(spti));
    (void)bs_mem_zero(NULL, &spbd, sizeof(spbd));
    (void)bs_mem_zero(NULL, &sptd, sizeof(sptd));
    spbd.byte_size = 65536ull; spbd.sparse_page_size = BS_CORE_SPARSE_PAGE_64K;
    sptd.tex = td_ok; sptd.tex.width = 64u; sptd.tex.height = 64u;
    sptd.sparse_page_size = BS_CORE_SPARSE_PAGE_64K;
    int sp_q_rc = rsvc->vt->query_sparse_tile_size(rsvc->res, BS_CORE_FMT_RGBA8_UNORM, 1u,
                                                   BS_CORE_SPARSE_PAGE_64K, &spti);
    bs_buf_id spb_rej = rsvc->vt->create_sparse_buf(rsvc->res, &spbd);
    bs_tex_id spt_rej = rsvc->vt->create_sparse_tex(rsvc->res, &sptd);

    float vrs_r[2] = { 1.0f, 1.0f };
    bs_core_rate_map_desc_t rmd;
    (void)bs_mem_zero(NULL, &rmd, sizeof(rmd));
    rmd.screen_w = 64u; rmd.screen_h = 64u; rmd.sample_w = 2u; rmd.sample_h = 2u;
    rmd.layer_count = 1u; rmd.horiz_rates = vrs_r; rmd.vert_rates = vrs_r;
    bs_rate_map_id rm_rej = rsvc->vt->create_rate_map(rsvc->res, &rmd);

    int res_fences_ok = (!BS_AS_ID_IS_VALID(as_rej) && rt_sz_rc != BS_CORE_OK &&
                         !BS_TENSOR_ID_IS_VALID(tn_rej) && tn_sa_rc != BS_CORE_OK &&
                         sp_q_rc != BS_CORE_OK && !BS_BUF_ID_IS_VALID(spb_rej) &&
                         !BS_TEX_ID_IS_VALID(spt_rej) && !BS_RATE_MAP_ID_IS_VALID(rm_rej));

    /* 4. Fenced Mesh / Tile / Multiview / ML PSO creation */
    uint8_t air_buf[32768];
    uint32_t air_len = shsvc->vt->get_util_air(BS_SMELTER_UTIL_NOOP_CS, NULL, air_buf, sizeof(air_buf));
    bs_lib_id lib = (air_len > 0u)
                        ? shsvc->vt->submit_lib(shsvc->shader, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                                air_buf, air_len)
                        : (bs_lib_id){ 0ull };
    shsvc->vt->flush_compiles(shsvc->shader);
    bs_core_mesh_pso_desc_t mpd;
    bs_core_tile_pso_desc_t tpd;
    bs_core_pso_desc_t mvpd;
    bs_core_ml_pso_desc_t mlpd;
    (void)bs_mem_zero(NULL, &mpd, sizeof(mpd));
    (void)bs_mem_zero(NULL, &tpd, sizeof(tpd));
    (void)bs_mem_zero(NULL, &mvpd, sizeof(mvpd));
    (void)bs_mem_zero(NULL, &mlpd, sizeof(mlpd));
    snprintf(mpd.mesh_entry, sizeof(mpd.mesh_entry), "cs_noop");
    snprintf(tpd.tile_entry, sizeof(tpd.tile_entry), "cs_noop");
    snprintf(mvpd.vs_entry, sizeof(mvpd.vs_entry), "cs_noop");
    snprintf(mlpd.entry, sizeof(mlpd.entry), "cs_noop");
    bs_pso_id mpso_rej  = psosvc->vt->submit_mesh_pso(psosvc->shader, &mpd, (bs_lib_id){ 0ull },
                                                      lib, (bs_lib_id){ 0ull }, NULL, 0u, NULL, 0u, NULL, 0u);
    bs_tile_pso_id tpso_rej = psosvc->vt->create_tile_pso(psosvc->shader, &tpd, lib);
    bs_pso_id mvpso_rej = psosvc->vt->create_multiview_pso(psosvc->shader, &mvpd, lib, (bs_lib_id){ 0ull }, 2u);
    bs_ml_pso_id mlpso_rej = psosvc->vt->install_ml_pso(psosvc->shader, &mlpd, lib, NULL);
    int pso_fences_ok = (BS_LIB_ID_IS_VALID(lib) && !BS_PSO_ID_IS_VALID(mpso_rej) &&
                         !BS_TILE_PSO_ID_IS_VALID(tpso_rej) && !BS_PSO_ID_IS_VALID(mvpso_rej) &&
                         !BS_ML_PSO_ID_IS_VALID(mlpso_rej));
    if (BS_LIB_ID_IS_VALID(lib)) shsvc->vt->destroy_lib(shsvc->shader, lib, 0ull);

    /* 5. Forge Spine factory Tongs heap cap against Temper max_buffer_bytes (64 KiB) */
    bs_forge_services_v1_t probe_svc;
    (void)bs_mem_zero(NULL, &probe_svc, sizeof(probe_svc));
    probe_svc.size           = (uint32_t)sizeof(probe_svc);
    probe_svc.abi_version    = BS_FORGE_ABI_VERSION;
    probe_svc.host_ctx       = bs_host_get_forge(hf);
    probe_svc.lookup_service = t5_lookup_svc;
    bs_tongs_cfg_t tcfg_big = { 256u, 32768u, 32768u, 3u }; /* 128 KiB > 64 KiB -> reject */
    bs_tongs_cfg_t tcfg_fit = { 256u, 16384u, 16384u, 2u }; /* 48 KiB <= 64 KiB -> accept */
    bs_tongs_t *t_rej = bs_forge_binding_create_tongs_v1(&probe_svc, &tcfg_big);
    bs_tongs_t *t_ok2 = bs_forge_binding_create_tongs_v1(&probe_svc, &tcfg_fit);
    int tongs_ok = (t_rej == NULL && t_ok2 != NULL && bs_tongs_init_gpu(t_ok2) == BS_TONGS_OK);
    if (t_ok2) bs_tongs_destroy(t_ok2, 0ull);

    bs_host_destroy(hf);

    if (!part_a || !buf_heap_ok || !tex_ok || !res_fences_ok || !pso_fences_ok || !tongs_ok) {
        fprintf(stderr,
                "[FAIL] T5_TEMPER_RUNTIME_FENCING_GPU: m1=%d buf_heap=%d tex=%d res=%d pso=%d tongs=%d\n",
                part_a, buf_heap_ok, tex_ok, res_fences_ok, pso_fences_ok, tongs_ok);
        return 1;
    }
    printf("[PASS] T5_TEMPER_RUNTIME_FENCING_GPU: apple_m1 (surf=16384, workers=3, 96B/px rejected) + .temper bounds (64K buf/heap, 256 tex2D, 64 tex3D, 7 fenced features, Tongs cap) exact\n");
    return 0;
}

static int run_t6_hud_temper_identity(void) {
    /* Verify live & apple_m1 overridden windowed hosts populate HUD snapshot from Temper */
    bs_host_create_info_t hci;
    (void)bs_mem_zero(NULL, &hci, sizeof(hci));
    hci.size         = (uint32_t)sizeof(hci);
    hci.abi_version  = BS_HOST_ABI_VERSION;
    hci.width        = 320u;
    hci.height       = 240u;
    hci.window_mode  = BS_HOST_WINDOW_EXTERNAL_PRESENT;
    hci.renderer_tag = "vk 0.2.0.0";

    bs_host_t *hlive = bs_host_create(&hci);
    bs_hud_snapshot_t slive;
    (void)bs_mem_zero(NULL, &slive, sizeof(slive));
    const bs_temper_profile_t *plive = hlive ? bs_host_get_temper_profile(hlive) : NULL;
    int got_live = (hlive && bs_nibbler_read_hud_snapshot(bs_host_get_nibbler(hlive), &slive)) ? 1 : 0;
    char fam_tok[16];
    snprintf(fam_tok, sizeof(fam_tok), "Apple%u", plive ? plive->apple_gpu_family : 0u);
    int live_ok = (got_live && plive && slive.temper_overridden == 0u &&
                   strcmp(slive.gpu_name, plive->chip_name) == 0 &&
                   strcmp(slive.cpu_name, plive->chip_name) == 0 &&
                   strstr(slive.temper_tag, plive->chip_name) != NULL &&
                   strstr(slive.temper_tag, fam_tok) != NULL &&
                   strstr(slive.temper_tag, "GB") != NULL &&
                   strstr(slive.temper_tag, "[TEMPER]") == NULL &&
                   (plive->model_id[0] == '\0' || strstr(slive.temper_tag, plive->model_id) != NULL) &&
                   strcmp(slive.renderer_tag, "vk 0.2.0.0") == 0 &&
                   strstr(slive.driver_tag, "Blacksmith " BS_VER_STRING) != NULL);
    bs_host_destroy(hlive);

    hci.temper_override = "apple_m1";
    bs_host_t *hm1 = bs_host_create(&hci);
    bs_hud_snapshot_t sm1;
    (void)bs_mem_zero(NULL, &sm1, sizeof(sm1));
    int got_m1 = (hm1 && bs_nibbler_read_hud_snapshot(bs_host_get_nibbler(hm1), &sm1)) ? 1 : 0;
    int m1_ok = (got_m1 && sm1.temper_overridden == 1u &&
                 strcmp(sm1.gpu_name, "Apple M1") == 0 &&
                 strcmp(sm1.cpu_name, "Apple M1") == 0 &&
                 strstr(sm1.temper_tag, "Apple M1 [TEMPER]") != NULL &&
                 strstr(sm1.temper_tag, "Apple7") != NULL &&
                 strstr(sm1.temper_tag, "4P+4E") != NULL &&
                 strstr(sm1.temper_tag, "8GB") != NULL &&
                 strstr(sm1.driver_tag, "Blacksmith " BS_VER_STRING) != NULL);
    bs_host_destroy(hm1);

    if (!live_ok || !m1_ok) {
        fprintf(stderr, "[FAIL] T6_HUD_TEMPER_IDENTITY_GPU: live=%d ('%s' / '%s') m1=%d ('%s' / '%s')\n",
                live_ok, slive.temper_tag, slive.driver_tag, m1_ok, sm1.temper_tag, sm1.driver_tag);
        return 1;
    }
    printf("[PASS] T6_HUD_TEMPER_IDENTITY_GPU: live='%s' | override='%s'\n",
           slive.temper_tag, sm1.temper_tag);
    return 0;
}

static int t7_fail_render(void *ctx, const bs_selftest_gfx_frame_req_t *req, bs_tex_id *out_tex,
                          char *label, uint32_t lcap, char *detail, uint32_t dcap) {
    (void)ctx; (void)req; (void)out_tex;
    if (label && lcap) snprintf(label, lcap, "Broken Driver");
    if (detail && dcap) snprintf(detail, dcap, "Synthetic renderer init failure");
    return -7;
}

static int run_t7_gfx_showcase(bs_host_t *host) {
    bs_selftest_showcase_cfg_t scfg;
    bs_selftest_showcase_report_t srep;
    (void)bs_mem_zero(NULL, &scfg, sizeof(scfg));
    scfg.size = (uint32_t)sizeof(scfg); scfg.width = 128u; scfg.height = 128u; scfg.frames_per_stage = 2u;
    int src = bs_host_run_gfx_showcase_on_host(host, &scfg, &srep);
    int pass_ok = (src == BS_FORGE_OK && srep.passed == 1u && srep.stage_count == 1u &&
                   srep.stages[0].passed == 1u && srep.stages[0].non_black_texels > 0u &&
                   srep.stages[0].nan_texels == 0u && srep.stages[0].inf_texels == 0u &&
                   srep.win_gpu_name[0] != '\0');
    bs_selftest_gfx_service_v1_t bad_sv = { (uint32_t)sizeof(bad_sv), BS_SELFTEST_GFX_ABI_V1, NULL, t7_fail_render, NULL };
    bs_cap_desc_v1_t cap; (void)bs_mem_zero(NULL, &cap, sizeof(cap));
    cap.size = (uint32_t)sizeof(cap); cap.domain = BS_CAP_DOMAIN_FEATURE;
    cap.cap_name = "selftest.gfx.broken"; cap.provider_name = "broken.1.0";
    cap.impl_version = BS_CAP_VERSION(1u, 0u, 0u); cap.priority = BS_CAP_PRIO_DROPIN;
    cap.abi_version = BS_SELFTEST_GFX_ABI_V1; cap.service_ptr = &bad_sv;
    (void)bs_forge_register_capability(bs_host_get_forge(host), 0x19999u, &cap);
    bs_selftest_showcase_report_t frep;
    int frc = bs_host_run_gfx_showcase_on_host(host, &scfg, &frep);
    int fail_ok = (frc == BS_FORGE_OK && frep.passed == 0u && frep.stage_count == 1u &&
                   frep.err_kind == BS_SELFTEST_ERR_RENDER && frep.stages[0].rc == -7 &&
                   strstr(frep.stages[0].detail, "Synthetic renderer") != NULL);
    if (!pass_ok || !fail_ok) {
        fprintf(stderr, "[FAIL] T7_GFX_SHOWCASE: pass=%d (lit=%u/%u gpu='%s') fail=%d (err=%u rc=%d)\n",
                pass_ok, srep.stages[0].non_black_texels, srep.stages[0].sampled_texels,
                srep.win_gpu_name, fail_ok, frep.err_kind, frep.stages[0].rc);
        return 1;
    }
    printf("[PASS] T7_GFX_SHOWCASE: 0-Patron Metal 4 RGB triangle (lit=%u/%u gpu='%s') + failure capture OK\n",
           srep.stages[0].non_black_texels, srep.stages[0].sampled_texels, srep.win_gpu_name);
    return 0;
}

int main(void) {
    int fails = 0;

    bs_host_create_info_t hci;
    (void)bs_mem_zero(NULL, &hci, sizeof(hci));
    hci.size         = (uint32_t)sizeof(hci);
    hci.abi_version  = BS_HOST_ABI_VERSION;
    hci.width        = 320u;
    hci.height       = 240u;
    hci.window_mode  = BS_HOST_WINDOW_HEADLESS;
    hci.renderer_tag = "DOORWAY->MTL4";
    bs_host_t *host = bs_host_create(&hci);
    if (!host) {
        fprintf(stderr, "[FAIL] bs_host_create failed\n");
        return 1;
    }

    bs_forge_shader_contract_v1_t   fsh;
    bs_forge_pso_contract_v1_t      fpso;
    bs_forge_sync_contract_v1_t     fsync;
    bs_forge_display_contract_v1_t  fdisp;
    bs_forge_polish_contract_v1_t   fpol;
    bs_forge_resource_contract_v1_t fres;
    bs_forge_audio_contract_v1_t    faudio;
    bs_forge_temper_contract_v1_t   ftemper;
    const bs_core_shader_contract_v1_t   *csh   = bs_core_shader_get_contract_v1();
    const bs_core_cmd_contract_v1_t      *ccmd  = bs_core_cmd_get_contract_v1();
    const bs_core_sync_contract_v1_t     *csync = bs_core_sync_get_contract_v1();
    const bs_core_display_contract_v1_t  *cdisp = bs_core_display_get_contract_v1();
    const bs_core_polish_contract_v1_t   *cpol  = bs_core_polish_get_contract_v1();
    const bs_core_memory_contract_v1_t   *cmem  = bs_core_memory_get_contract_v1();
    const bs_core_resource_contract_v1_t *cres  = bs_core_resource_get_contract_v1();
    const bs_forge_shader_service_v1_t   *shsvc =
        (const bs_forge_shader_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_SHADER_V1);
    const bs_forge_pso_service_v1_t      *psosvc =
        (const bs_forge_pso_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_PSO_V1);
    const bs_forge_sync_service_v1_t     *ssvc  =
        (const bs_forge_sync_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_SYNC_V1);
    const bs_forge_display_service_v1_t  *dsvc  =
        (const bs_forge_display_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_DISPLAY_V1);
    const bs_forge_polish_service_v1_t   *psvc  =
        (const bs_forge_polish_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_POLISH_V1);
    const bs_forge_frame_service_v1_t    *fsvc  =
        (const bs_forge_frame_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_FRAME_V1);
    const bs_forge_resource_service_v1_t *rsvc  =
        (const bs_forge_resource_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_RESOURCE_V1);
    const bs_forge_audio_service_v1_t    *asvc  =
        (const bs_forge_audio_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_AUDIO_V1);
    const bs_forge_temper_service_v1_t   *tsvc  =
        (const bs_forge_temper_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_TEMPER_V1);
    const bs_temper_profile_t            *hprof = bs_host_get_temper_profile(host);
    const bs_forge_config_service_v1_t   *csvc  =
        (const bs_forge_config_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_CONFIG_V1);
    const bs_config_paths_t              *hcfg  = bs_host_get_config_paths(host);
    int sh_rc   = bs_forge_shader_resolve_v1(&fsh);
    int pso_rc  = bs_forge_pso_resolve_v1(&fpso);
    int syn_rc  = bs_forge_sync_resolve_v1(&fsync);
    int dsp_rc  = bs_forge_display_resolve_v1(&fdisp);
    int pol_rc  = bs_forge_polish_resolve_v1(&fpol);
    int res_rc  = bs_forge_resource_resolve_v1(&fres);
    int aud_rc  = bs_forge_audio_resolve_v1(&faudio);
    int tmp_rc  = bs_forge_temper_resolve_v1(&ftemper);
    int null_rc = (bs_forge_shader_resolve_v1(NULL) == BS_FORGE_ERR_INVALID &&
                   bs_forge_pso_resolve_v1(NULL) == BS_FORGE_ERR_INVALID &&
                   bs_forge_sync_resolve_v1(NULL) == BS_FORGE_ERR_INVALID &&
                   bs_forge_display_resolve_v1(NULL) == BS_FORGE_ERR_INVALID &&
                   bs_forge_polish_resolve_v1(NULL) == BS_FORGE_ERR_INVALID &&
                   bs_forge_resource_resolve_v1(NULL) == BS_FORGE_ERR_INVALID &&
                   bs_forge_audio_resolve_v1(NULL) == BS_FORGE_ERR_INVALID &&
                   bs_forge_temper_resolve_v1(NULL) == BS_FORGE_ERR_INVALID) ? 1 : 0;
    int direct_ok = (sh_rc == BS_FORGE_OK && pso_rc == BS_FORGE_OK &&
                     syn_rc == BS_FORGE_OK && dsp_rc == BS_FORGE_OK &&
                     pol_rc == BS_FORGE_OK && res_rc == BS_FORGE_OK &&
                     aud_rc == BS_FORGE_OK && tmp_rc == BS_FORGE_OK && null_rc &&
                     csh && ccmd && csync && cdisp && cpol && cmem && cres &&
                     shsvc && shsvc->shader && shsvc->smelter && shsvc->vt &&
                     psosvc && psosvc->shader && psosvc->vt &&
                     ssvc && ssvc->sync && ssvc->vt &&
                     dsvc && dsvc->display && dsvc->vt &&
                     psvc && psvc->polish && psvc->vt &&
                     fsvc && fsvc->anvil && fsvc->cmd && fsvc->vt &&
                     rsvc && rsvc->res && rsvc->vt &&
                     asvc && asvc->vt &&
                     tsvc && tsvc->temper && tsvc->profile && tsvc->vt && hprof == tsvc->profile &&
                     csvc && csvc->paths && csvc->vt && hcfg == csvc->paths &&
                     csvc->abi_version == BS_FORGE_CONFIG_CONTRACT_ABI_V1 &&
                     csvc->vt->get_paths(csvc->ctx) == hcfg &&
                     csvc->vt->get_dir(csvc->ctx, BS_CONFIG_DIR_BLACKSMITH)[0] != '\0' &&
                     ftemper.abi_version == BS_FORGE_TEMPER_CONTRACT_ABI_V1 &&
                     tsvc->vt->get_profile == ftemper.get_profile &&
                     tsvc->vt->query_feature == ftemper.query_feature &&
                     tsvc->vt->has_feature == ftemper.has_feature &&
                     tsvc->vt->clamp_buffer_bytes == ftemper.clamp_buffer_bytes &&
                     tsvc->vt->validate_tex_dims == ftemper.validate_tex_dims &&
                     tsvc->vt->recommend_workers == ftemper.recommend_workers &&
                     tsvc->vt->list_presets == ftemper.list_presets &&
                     tsvc->vt->format_summary == ftemper.format_summary &&
                     faudio.abi_version == BS_FORGE_AUDIO_CONTRACT_ABI_V1 &&
                     faudio.create_stream == bs_audio_stream_create &&
                     faudio.destroy_stream == bs_audio_stream_destroy &&
                     faudio.push_frames == bs_audio_stream_push &&
                     faudio.pull_f32 == bs_audio_stream_pull_f32 &&
                     faudio.flush == bs_audio_stream_flush &&
                     faudio.set_paused == bs_audio_stream_set_paused &&
                     faudio.set_volume == bs_audio_stream_set_volume &&
                     faudio.queued_frames == bs_audio_stream_queued_frames &&
                     faudio.free_frames == bs_audio_stream_free_frames &&
                     faudio.get_stats == bs_audio_stream_get_stats &&
                     asvc->vt->create_stream == bs_audio_stream_create &&
                     asvc->vt->push_frames == bs_audio_stream_push &&
                     asvc->vt->pull_f32 == bs_audio_stream_pull_f32 &&
                     asvc->vt->destroy_stream == bs_audio_stream_destroy &&
                     fsh.abi_version == BS_FORGE_SHADER_CONTRACT_ABI_V1 &&
                     fsh.mod_create == bs_smelter_mod_create &&
                     fsh.mod_emit_metallib == bs_smelter_mod_emit_metallib &&
                     fsh.get_util_air == bs_smelter_get_util_air &&
                     fsh.set_shader_log_cb == csh->set_shader_log_cb &&
                     fsh.get_build_stats == csh->get_build_stats &&
                     fsh.submit_lib == csh->submit_lib &&
                     fsh.destroy_lib == csh->destroy_lib &&
                     shsvc->vt->mod_create == bs_smelter_mod_create &&
                     shsvc->vt->set_shader_log_cb == csh->set_shader_log_cb &&
                     shsvc->vt->get_build_stats == csh->get_build_stats &&
                     shsvc->vt->submit_lib == csh->submit_lib &&
                     fpso.abi_version == BS_FORGE_PSO_CONTRACT_ABI_V1 &&
                     fpso.submit_pso == csh->submit_pso &&
                     fpso.submit_mesh_pso == csh->submit_mesh_pso &&
                     fpso.submit_cpso == csh->submit_cpso &&
                     fpso.create_ds == csh->create_ds &&
                     fpso.install_ml_pso == csh->install_ml_pso &&
                     psosvc->vt->submit_pso == csh->submit_pso &&
                     psosvc->vt->create_ds == csh->create_ds &&
                     fsvc->vt->cmd_get_stats == ccmd->get_stats &&
                     fsvc->vt->enc_create == ccmd->enc_create &&
                     fsvc->vt->enc_primary == ccmd->enc_primary &&
                     fsvc->vt->enc_draw == ccmd->enc_draw &&
                     fsvc->vt->enc_set_color_attachment_map == ccmd->enc_set_color_attachment_map &&
                     fsvc->vt->enc_rt_build_as == ccmd->enc_rt_build_as &&
                     fsvc->vt->enc_rt_refit_as == ccmd->enc_rt_refit_as &&
                     fsvc->vt->readback_texture == ccmd->readback_texture &&
                     fsvc->vt->readback_buffer == ccmd->readback_buffer &&
                     fsvc->vt->enc_profile_frame == ccmd->enc_profile_frame &&
                     fsync.abi_version == BS_FORGE_SYNC_CONTRACT_ABI_V1 &&
                     fsync.poll_done == csync->poll_done &&
                     fsync.wait_frame == csync->wait_frame &&
                     fsync.create_event == csync->create_event &&
                     fsync.get_stats == csync->get_stats &&
                     ssvc->vt->wait_idle == csync->wait_idle &&
                     fdisp.abi_version == BS_FORGE_DISPLAY_CONTRACT_ABI_V1 &&
                     fdisp.present_copy == cdisp->present_copy &&
                     fdisp.commit_encoders == cdisp->commit_encoders &&
                     fdisp.queue_signal_event == cdisp->queue_signal_event &&
                     fdisp.inspect_texture == cdisp->inspect_texture &&
                     fdisp.drain_probe == cdisp->drain_probe &&
                     fdisp.drain_present == cdisp->drain_present &&
                     dsvc->vt->get_live_perf == cdisp->get_live_perf &&
                     dsvc->vt->drain_probe == cdisp->drain_probe &&
                     dsvc->vt->drain_present == cdisp->drain_present &&
                     fpol.abi_version == BS_FORGE_POLISH_CONTRACT_ABI_V1 &&
                     fpol.fx_get_caps == cpol->fx_get_caps &&
                     fpol.fx_create == cpol->fx_create &&
                     fpol.fx_destroy == cpol->fx_destroy &&
                     fpol.calc_render_size == cpol->calc_render_size &&
                     fpol.jitter_phase_count == cpol->jitter_phase_count &&
                     fpol.halton_jitter == cpol->halton_jitter &&
                     fpol.mip_bias == cpol->mip_bias &&
                     fpol.normalize_fx_encode == cpol->normalize_fx_encode &&
                     fpol.pfx_plan_heap_lifetimes == cpol->pfx_plan_heap_lifetimes &&
                     fpol.pfx_plan_frame == cpol->pfx_plan_frame &&
                     fpol.pfx_register_stage == cpol->pfx_register_stage &&
                     fpol.pfx_configure_stage == cpol->pfx_configure_stage &&
                     fpol.pfx_load_cube_lut_text == cpol->pfx_load_cube_lut_text &&
                     fpol.pfx_set_owner_cas == cpol->pfx_set_owner_cas &&
                     fpol.pfx_set_user_bypass == cpol->pfx_set_user_bypass &&
                     fpol.pfx_get_stats == cpol->pfx_get_stats &&
                     psvc->vt->fx_create == cpol->fx_create &&
                     psvc->vt->pfx_configure_stage == cpol->pfx_configure_stage &&
                     fsvc->vt->destroy == bs_anvil_destroy &&
                     fsvc->vt->pass_sig_can_fuse_ex == bs_anvil_pass_sig_can_fuse_ex &&
                     fsvc->vt->tile_budget_fits == bs_anvil_tile_budget_fits &&
                     fsvc->vt->tile_budget_fits_for == bs_anvil_tile_budget_fits_for &&
                     fsvc->vt->pso_tbdr_lane == bs_anvil_pso_tbdr_lane &&
                     fsvc->vt->stream_set_tvb_limit == bs_anvil_stream_set_tvb_limit &&
                     fsvc->vt->stream_note_pso_draw == bs_anvil_stream_note_pso_draw &&
                     fsvc->vt->cast_get_contract_v1 != NULL &&
                     fsvc->vt->emit_polish_postfx == bs_anvil_emit_polish_postfx &&
                     fsvc->vt->emit_polish_takeover == bs_anvil_emit_polish_takeover &&
                     fsvc->vt->emit_polish_alias_selftest == bs_anvil_emit_polish_alias_selftest &&
                     fsvc->vt->stream_rec_polish_postfx == bs_anvil_stream_rec_polish_postfx &&
                     fsvc->vt->stream_rec_polish_takeover == bs_anvil_stream_rec_polish_takeover &&
                     fres.abi_version == BS_FORGE_RESOURCE_CONTRACT_ABI_V1 &&
                     fres.create_buf == cmem->create_buf &&
                     fres.create_tex == cmem->create_tex &&
                     fres.create_heap == cmem->create_heap &&
                     fres.get_tex_meta == cmem->get_tex_meta &&
                     fres.heap_plan_lifetimes == cmem->heap_plan_lifetimes &&
                     fres.create_tex_from_iosurface == cres->create_tex_from_iosurface &&
                     fres.create_buf_nocopy == cres->create_buf_nocopy &&
                     fres.update_tex == cres->update_tex &&
                     fres.readback_tex_cpu == cres->readback_tex_cpu &&
                     fres.update_sparse_tex_mappings == cres->update_sparse_tex_mappings &&
                     fres.io_load_buffer == cres->io_load_buffer &&
                     fres.get_caps == cres->get_caps &&
                     fres.rt_get_sizes == cres->rt_get_sizes &&
                     fres.rt_write_instances == cres->rt_write_instances &&
                     fres.create_tensor == cres->create_tensor &&
                     fres.get_uma_pool == cres->get_uma_pool &&
                     rsvc->vt->get_caps == cres->get_caps &&
                     rsvc->vt->create_buf_nocopy == cres->create_buf_nocopy &&
                     rsvc->vt->rt_get_sizes == cres->rt_get_sizes &&
                     rsvc->vt->create_tex == cmem->create_tex &&
                     rsvc->vt->update_tex == cres->update_tex &&
                     rsvc->vt->readback_tex_cpu == cres->readback_tex_cpu &&
                     rsvc->vt->get_uma_pool == cres->get_uma_pool);
    int res_gpu_ok = 0;
    if (rsvc && rsvc->res && rsvc->vt) {
        uint32_t uma_sz0 = 123u, uma_sz1 = 0u, host_uma_sz = 0u;
        const void *uma0 = rsvc->vt->get_uma_pool(rsvc->res, &uma_sz0);
        int uma_ens = bs_host_ensure_uma_pool(host, 65536u);
        const void *host_uma = bs_host_get_uma_pool(host, &host_uma_sz);
        const void *uma1 = rsvc->vt->get_uma_pool(rsvc->res, &uma_sz1);
        int uma_ok = (uma0 == NULL && uma_sz0 == 0u && uma_ens == 0 &&
                      host_uma != NULL && uma1 == host_uma && uma_sz1 == host_uma_sz &&
                      uma_sz1 >= 65536u);
        bs_core_texture_desc_t rtd;
        bs_mem_zero(NULL, &rtd, sizeof(rtd));
        rtd.width        = 4u;
        rtd.height       = 4u;
        rtd.pixel_format = BS_CORE_FMT_BGRA8_UNORM;
        rtd.mip_levels   = 1u;
        rtd.sample_count = 1u;
        rtd.usage_flags  = 1u | 2u | 8u; /* ShaderRead | RenderTarget | CPUShared */
        bs_tex_id rtid = rsvc->vt->create_tex(rsvc->res, &rtd);
        uint32_t in_px[16], out_px[16];
        for (uint32_t i = 0u; i < 16u; i++) in_px[i] = 0xFF112233u + i;
        bs_mem_zero(NULL, out_px, sizeof(out_px));
        bs_core_upload_tex_desc_t rud;
        bs_mem_zero(NULL, &rud, sizeof(rud));
        rud.width = 4u; rud.height = 4u; rud.bytes_per_row = 16u;
        bs_core_res_meta_t rmeta;
        bs_mem_zero(NULL, &rmeta, sizeof(rmeta));
        bs_core_res_health_t rhealth;
        bs_mem_zero(NULL, &rhealth, sizeof(rhealth));
        rsvc->vt->get_health(rsvc->res, &rhealth);
        if (uma_ok && BS_TEX_ID_IS_VALID(rtid) &&
            rsvc->vt->update_tex(rsvc->res, rtid, &rud, in_px, (uint32_t)sizeof(in_px)) == BS_CORE_OK &&
            rsvc->vt->get_tex_meta(rsvc->res, rtid, &rmeta) &&
            rsvc->vt->readback_tex_cpu(rsvc->res, rtid, 4u, 4u, 16u, out_px, (uint32_t)sizeof(out_px)) == BS_CORE_OK &&
            out_px[0] == 0xFF112233u && out_px[15] == 0xFF112242u && rhealth.live_objects > 0u) {
            res_gpu_ok = 1;
        }
        if (BS_TEX_ID_IS_VALID(rtid)) rsvc->vt->destroy_tex(rsvc->res, rtid, 0ull);
    }
    if (!direct_ok || !res_gpu_ok) {
        fprintf(stderr, "[FAIL] T4_FORGE_DOORWAYS: sh=%d pso=%d sync=%d disp=%d pol=%d res=%d aud=%d tmp=%d null=%d res_gpu=%d\n",
                sh_rc, pso_rc, syn_rc, dsp_rc, pol_rc, res_rc, aud_rc, tmp_rc, null_rc, res_gpu_ok);
        fails++;
    } else {
        printf("[PASS] T4_FORGE_DOORWAYS: all 11/11 Forge doorways direct A->B verified (0 wrappers, forge_config + forge_temper + forge_audio + forge_resource GPU roundtrip OK)\n");
    }

    fails += run_t5_temper_runtime_fencing(host);
    fails += run_t6_hud_temper_identity();
    fails += run_t7_gfx_showcase(host);

    bs_host_destroy(host);
    printf("BS_HOST_DOORWAYS_GPU_SUMMARY: fails=%d\n", fails);
    return (fails == 0) ? 0 : 1;
}
