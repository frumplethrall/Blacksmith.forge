/*
 * Blacksmith/shopkeep/ingress/tests/test_bs_ingress_postfx_gpu.c
 * Real-GPU & Ingress Integration Tests for Core Lane 5 Post-FX ("forge.polish.v1" +
 * "forge.frame.v1" Anvil op-packets + Option A "forge.resource.v1"/"forge.display.v1"/
 * "forge.sync.v1" + Shopkeep env/F9 hotkey + Ingress ops 80..88).
 */
#include "bs_forge.h"
#include "bs_shopkeep_ingress.h"
#include "bs_shopkeep_host.h"
#include "bs_bellows_mem_ops.h"
#include "bs_abi_polish_types.h"
#include "bs_window.h"
#include "bs_forge_display_contract.h"
#include "bs_forge_frame_contract.h"
#include "bs_forge_polish_contract.h"
#include "bs_forge_resource_contract.h"
#include "bs_forge_sync_contract.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t f32_to_fp16(float f) {
    uint32_t bits = 0u;
    (void)bs_mem_copy(NULL, &bits, sizeof(bits), &f, sizeof(bits));
    uint32_t s = (bits >> 16u) & 0x8000u;
    int32_t  e = (int32_t)((bits >> 23u) & 0xFFu) - 127 + 15;
    uint32_t m = bits & 0x7FFFFFu;
    if (e <= 0) return (uint16_t)s;
    if (e >= 31) return (uint16_t)(s | 0x7C00u);
    return (uint16_t)(s | ((uint32_t)e << 10u) | (m >> 13u));
}

static float fp16_to_f32(uint16_t h) {
    uint32_t s = ((uint32_t)(h >> 15u)) << 31u;
    uint32_t e = (h >> 10u) & 0x1Fu;
    uint32_t m = h & 0x3FFu;
    uint32_t bits;
    if (e == 0u) {
        if (m == 0u) {
            bits = s;
        } else {
            e = 127u - 14u;
            while ((m & 0x400u) == 0u) { m <<= 1u; e--; }
            m &= 0x3FFu;
            bits = s | (e << 23u) | (m << 13u);
        }
    } else if (e == 31u) {
        bits = s | 0x7F800000u | (m << 13u);
    } else {
        bits = s | ((e + (127u - 15u)) << 23u) | (m << 13u);
    }
    float f = 0.0f;
    (void)bs_mem_copy(NULL, &f, sizeof(f), &bits, sizeof(f));
    return f;
}

static bs_host_t *make_headless_host(void) {
    bs_host_create_info_t hci;
    (void)bs_mem_zero(NULL, &hci, sizeof(hci));
    hci.size        = (uint32_t)sizeof(hci);
    hci.abi_version = BS_HOST_ABI_VERSION;
    hci.width       = 64u;
    hci.height      = 64u;
    hci.window_mode = BS_HOST_WINDOW_HEADLESS;
    return bs_host_create(&hci);
}

int main(void) {
    int fails = 0;

    bs_host_t *host = make_headless_host();
    if (!host) {
        fprintf(stderr, "[FAIL] bs_host_create failed\n");
        return 1;
    }
    const bs_forge_resource_service_v1_t *rs =
        (const bs_forge_resource_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_RESOURCE_V1);
    const bs_forge_polish_service_v1_t *ps =
        (const bs_forge_polish_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_POLISH_V1);
    const bs_forge_frame_service_v1_t *fs =
        (const bs_forge_frame_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_FRAME_V1);
    const bs_forge_display_service_v1_t *ds =
        (const bs_forge_display_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_DISPLAY_V1);
    const bs_forge_sync_service_v1_t *ss =
        (const bs_forge_sync_service_v1_t *)bs_host_lookup_service(host, BS_FORGE_SERVICE_SYNC_V1);

    /* T1: Discover "forge.polish.v1" & "forge.frame.v1" directly via host service registry */
    int ok1 = (ps != NULL) && (ps->polish != NULL) && (ps->vt != NULL) &&
              (ps->abi_version == BS_FORGE_POLISH_CONTRACT_ABI_V1) &&
              (ps->vt->pfx_register_stage != NULL) && (ps->vt->pfx_configure_stage != NULL) &&
              (fs != NULL) && (fs->anvil != NULL) && (fs->cmd != NULL) && (fs->vt != NULL) &&
              (fs->vt->emit_polish_postfx != NULL) && (rs != NULL) && (ds != NULL) && (ss != NULL);
    if (!ok1) {
        fprintf(stderr, "[FAIL] T1_FORGE_POLISH_DISCOVERY: ps=%p fs=%p\n", (const void *)ps, (const void *)fs);
        fails++;
    } else {
        printf("[PASS] T1_FORGE_POLISH_DISCOVERY: discovered \"%s\" + \"%s\"\n",
               BS_FORGE_SERVICE_POLISH_V1, BS_FORGE_SERVICE_FRAME_V1);
    }

    /* T2: Stage lifecycle & zero-cost bypass via "forge.polish.v1" + Anvil */
    {
        int ok2 = 0;
        if (ps && fs && fs->cmd) {
            uint32_t st_id = 0u;
            bs_polish_pfx_stage_desc_t sd;
            (void)bs_mem_zero(NULL, &sd, sizeof(sd));
            sd.kind = BS_POLISH_PFX_STAGE_CAS; sd.enabled = 1u; sd.owner_subsys = 82u;
            sd.params.cas.sharpness = 0.5f;
            int r1 = ps->vt->pfx_register_stage(ps->polish, &sd, &st_id);
            int r2 = ps->vt->pfx_set_stage_enabled(ps->polish, st_id, 0u);

            bs_anvil_polish_pfx_ids_t pids;
            (void)bs_mem_zero(NULL, &pids, sizeof(pids));
            bs_polish_pfx_frame_desc_t fd;
            (void)bs_mem_zero(NULL, &fd, sizeof(fd));
            fd.width = 64u; fd.height = 64u;
            fd.input_color_space  = BS_POLISH_PFX_SPACE_SRGB_PERCEPTUAL;
            fd.output_color_space = BS_POLISH_PFX_SPACE_SRGB_PERCEPTUAL;
            struct bs_core_cmd_enc *ce = fs->vt->enc_primary(fs->cmd);
            int r3 = fs->vt->emit_polish_postfx(fs->anvil, ce, BS_POLISH_PFX_PHASE_COMBINED, &pids, &fd);

            bs_polish_pfx_stats_t st;
            (void)bs_mem_zero(NULL, &st, sizeof(st));
            ps->vt->pfx_get_stats(ps->polish, &st);
            int r4 = ps->vt->pfx_unregister_stage(ps->polish, st_id);

            ok2 = (r1 == BS_CORE_OK) && (r2 == BS_CORE_OK) && (r3 == BS_ANVIL_OK) &&
                  (r4 == BS_CORE_OK) && (st_id > 0u) &&
                  (st.frames_bypassed == 1ull) && (st.lane1_compute_dispatches == 0ull);
        }
        if (!ok2) {
            fprintf(stderr, "[FAIL] T2_FORGE_POLISH_LIFECYCLE_BYPASS\n");
            fails++;
        } else {
            printf("[PASS] T2_FORGE_POLISH_LIFECYCLE_BYPASS: stage reg/disable/bypass/unreg exact\n");
        }
    }

    /* T3: Full GPU execution via "forge.polish.v1" + Anvil (3D LUT + SDR->EDR in 1 compute dispatch) */
    {
        int ok3 = 0;
        float out_r = 0.0f, out_g = 0.0f, out_b = 0.0f;
        if (rs && ps && fs && fs->cmd && ds && ss) {
            bs_core_texture_desc_t td;
            (void)bs_mem_zero(NULL, &td, sizeof(td));
            td.width = 64u; td.height = 64u; td.pixel_format = 115u; /* RGBA16F */
            td.mip_levels = 1u; td.sample_count = 1u; td.usage_flags = 1u | 2u | 4u;
            bs_tex_id src_tid = rs->vt->create_tex(rs->res, &td);
            bs_tex_id dst_tid = rs->vt->create_tex(rs->res, &td);

            const uint32_t dim = 9u;
            float *lut_rgb = (float *)bs_mem_host_alloc(NULL, (size_t)(dim * dim * dim * 3u) * sizeof(float), 16u);
            for (uint32_t b = 0u; b < dim; b++)
                for (uint32_t g = 0u; g < dim; g++)
                    for (uint32_t r = 0u; r < dim; r++) {
                        uint32_t i = ((b * dim + g) * dim + r) * 3u;
                        lut_rgb[i + 0u] = (float)b / (float)(dim - 1u);
                        lut_rgb[i + 1u] = (float)g / (float)(dim - 1u);
                        lut_rgb[i + 2u] = (float)r / (float)(dim - 1u);
                    }
            uint32_t lut_id = 0u, st_lut = 0u, st_edr = 0u;
            int rl = ps->vt->pfx_upload_lut3d(ps->polish, dim, lut_rgb, 0u, &lut_id);
            bs_mem_host_free(NULL, lut_rgb);

            bs_polish_pfx_stage_desc_t sd;
            (void)bs_mem_zero(NULL, &sd, sizeof(sd));
            sd.kind = BS_POLISH_PFX_STAGE_LUT3D; sd.enabled = 1u; sd.owner_subsys = 81u;
            sd.params.lut3d.lut_id = lut_id; sd.params.lut3d.strength = 1.0f;
            (void)ps->vt->pfx_register_stage(ps->polish, &sd, &st_lut);

            (void)bs_mem_zero(NULL, &sd, sizeof(sd));
            sd.kind = BS_POLISH_PFX_STAGE_SDR_EDR; sd.enabled = 1u; sd.owner_subsys = 81u;
            sd.params.edr.edr_headroom = 2.5f; sd.params.edr.boost_knee = 0.70f;
            sd.params.edr.saturation = 1.0f; sd.params.edr.gamut_mode = BS_POLISH_PFX_GAMUT_EXT_SRGB;
            (void)ps->vt->pfx_register_stage(ps->polish, &sd, &st_edr);

            bs_polish_pfx_stats_t sb = { 0 }, sa = { 0 };
            ps->vt->pfx_get_stats(ps->polish, &sb);

            struct bs_core_cmd_enc *ce = fs->vt->enc_primary(fs->cmd);
            fs->vt->enc_begin(ce);
            bs_core_pass_desc_t p;
            (void)bs_mem_zero(NULL, &p, sizeof(p));
            p.load_action = BS_CORE_LOAD_CLEAR; p.store_action = BS_CORE_STORE_STORE;
            p.clear_rgba[0] = 0.95f; p.clear_rgba[1] = 0.50f; p.clear_rgba[2] = 0.25f; p.clear_rgba[3] = 1.0f;
            bs_anvil_pass_ids_t cpids;
            (void)bs_mem_zero(NULL, &cpids, sizeof(cpids));
            cpids.color_requested = 1u;
            cpids.color_id        = src_tid;
            (void)fs->vt->emit_begin_pass(fs->anvil, ce, &p, NULL, &cpids);
            (void)fs->vt->emit_end_pass(fs->anvil, ce);

            bs_anvil_polish_pfx_ids_t pids;
            (void)bs_mem_zero(NULL, &pids, sizeof(pids));
            pids.src_color_id = src_tid;
            pids.dst_color_id = dst_tid;
            bs_polish_pfx_frame_desc_t fd;
            (void)bs_mem_zero(NULL, &fd, sizeof(fd));
            fd.width = 64u; fd.height = 64u;
            fd.src_mtl_fmt = 115u; fd.dst_mtl_fmt = 115u;
            fd.input_color_space  = BS_POLISH_PFX_SPACE_SRGB_PERCEPTUAL;
            fd.output_color_space = BS_POLISH_PFX_SPACE_LINEAR_DISPLAY;
            int rx = fs->vt->emit_polish_postfx(fs->anvil, ce, BS_POLISH_PFX_PHASE_COMBINED, &pids, &fd);
            fs->vt->enc_end(ce);
            struct bs_core_cmd_enc *encs[1] = { ce };
            ds->vt->commit_encoders(ds->display, encs, 1u, 1ull);
            (void)ss->vt->wait_idle(ss->sync, 5000u);
            ps->vt->pfx_get_stats(ps->polish, &sa);

            uint16_t *rb = (uint16_t *)bs_mem_host_calloc(NULL, 64u * 64u * 4u, sizeof(uint16_t));
            if (rb && fs->vt->readback_texture(fs->cmd, dst_tid, 0u, 0u, 0u, 64u, 64u,
                                               64u * 8u, rb, 64u * 64u * 8u) == BS_CORE_OK) {
                uint32_t mid = (32u * 64u + 32u) * 4u;
                out_r = fp16_to_f32(rb[mid + 0u]);
                out_g = fp16_to_f32(rb[mid + 1u]);
                out_b = fp16_to_f32(rb[mid + 2u]);
            }
            bs_mem_host_free(NULL, rb);

            rs->vt->destroy_tex(rs->res, src_tid, 1ull);
            rs->vt->destroy_tex(rs->res, dst_tid, 1ull);
            (void)ps->vt->pfx_unregister_stage(ps->polish, st_lut);
            (void)ps->vt->pfx_unregister_stage(ps->polish, st_edr);
            (void)ps->vt->pfx_destroy_lut3d(ps->polish, lut_id, 1ull);

            ok3 = (rl == BS_CORE_OK) && (rx == BS_ANVIL_OK) &&
                  (sa.lane1_compute_dispatches == sb.lane1_compute_dispatches + 1ull) &&
                  (out_r > 0.02f && out_r < 0.12f) &&
                  (out_g > 0.15f && out_g < 0.30f) &&
                  (out_b > 1.20f && out_b <= 2.60f);
        }
        if (!ok3) {
            fprintf(stderr, "[FAIL] T3_FORGE_POLISH_GPU_EXEC: rgb=(%.3f,%.3f,%.3f)\n", out_r, out_g, out_b);
            fails++;
        } else {
            printf("[PASS] T3_FORGE_POLISH_GPU_EXEC: 3D-LUT+EDR 1 dispatch rgb=(%.3f,%.3f,%.3f)\n",
                   out_r, out_g, out_b);
        }
    }
    bs_host_destroy(host);

    /* T4: Ingress Runtime wires "forge.polish.v1" + "forge.frame.v1" and dispatches ops 80..88 */
    {
        int ok4 = 0;
        bs_ingress_create_info_t ici;
        (void)bs_mem_zero(NULL, &ici, sizeof(ici));
        ici.abi_version = BS_INGRESS_ABI_VERSION;
        ici.windowed    = BS_INGRESS_WINDOW_HEADLESS;
        ici.width       = 64u;
        ici.height      = 64u;
        bs_ingress_rt_t *rt = bs_ingress_rt_create(&ici);
        if (rt) {
            bs_polish_pfx_stage_desc_t sd;
            (void)bs_mem_zero(NULL, &sd, sizeof(sd));
            sd.kind = BS_POLISH_PFX_STAGE_CAS; sd.enabled = 1u; sd.owner_subsys = 82u;
            sd.params.cas.sharpness = 0.6f;

            bs_ingress_postfx_reg_stage_t reg_arg = { (uint64_t)(uintptr_t)&sd, 0u, 0u };
            int r1 = bs_ingress_dispatch(rt, BS_INGRESS_OP_POSTFX_REG_STAGE, &reg_arg);

            bs_polish_pfx_stats_t st;
            (void)bs_mem_zero(NULL, &st, sizeof(st));
            bs_ingress_postfx_stats_t st_arg = { (uint64_t)(uintptr_t)&st };
            int r2 = bs_ingress_dispatch(rt, BS_INGRESS_OP_POSTFX_GET_STATS, &st_arg);

            bs_ingress_postfx_set_en_t en_arg = { reg_arg.out_stage_id, 0u };
            int r3 = bs_ingress_dispatch(rt, BS_INGRESS_OP_POSTFX_SET_EN, &en_arg);

            bs_anvil_polish_pfx_ids_t xids;
            (void)bs_mem_zero(NULL, &xids, sizeof(xids));
            bs_polish_pfx_frame_desc_t xfd;
            (void)bs_mem_zero(NULL, &xfd, sizeof(xfd));
            xfd.width = 64u; xfd.height = 64u;
            xfd.input_color_space  = BS_POLISH_PFX_SPACE_SRGB_PERCEPTUAL;
            xfd.output_color_space = BS_POLISH_PFX_SPACE_SRGB_PERCEPTUAL;
            bs_ingress_postfx_execute_t ex_arg = {
                BS_POLISH_PFX_PHASE_COMBINED, 0u,
                (uint64_t)(uintptr_t)&xids, (uint64_t)(uintptr_t)&xfd
            };
            int rx = bs_ingress_dispatch(rt, BS_INGRESS_OP_POSTFX_EXECUTE, &ex_arg);

            bs_ingress_handle_arg_t unreg_arg = { reg_arg.out_stage_id };
            int r4 = bs_ingress_dispatch(rt, BS_INGRESS_OP_POSTFX_UNREG, &unreg_arg);

            ok4 = (r1 == BS_INGRESS_OK) && (r2 == BS_INGRESS_OK) &&
                  (r3 == BS_INGRESS_OK) && (rx == BS_INGRESS_OK) && (r4 == BS_INGRESS_OK) &&
                  (reg_arg.out_stage_id > 0u) && (st.active_stages == 1u);
            bs_ingress_rt_destroy(rt);
        }
        if (!ok4) {
            fprintf(stderr, "[FAIL] T4_INGRESS_POSTFX_DISPATCH\n");
            fails++;
        } else {
            printf("[PASS] T4_INGRESS_POSTFX_DISPATCH: Ingress ops 80..88 round-trip exact\n");
        }
    }

    /* T5: Built-in configure_stage / .cube LUT / CAS state / host BLACKSMITH_PFX_* env config */
    {
        int ok5 = 0;
        setenv("BLACKSMITH_PFX_CAS", "0.75", 1);
        setenv("BLACKSMITH_PFX_BLOOM", "0.25:0.90:0.75", 1);

        bs_host_t *h5 = make_headless_host();
        const bs_forge_polish_service_v1_t *p5 = h5
            ? (const bs_forge_polish_service_v1_t *)bs_host_lookup_service(h5, BS_FORGE_SERVICE_POLISH_V1)
            : NULL;

        unsetenv("BLACKSMITH_PFX_CAS");
        unsetenv("BLACKSMITH_PFX_BLOOM");

        if (p5 && p5->vt->pfx_configure_stage && p5->vt->pfx_load_cube_lut_text &&
            p5->vt->pfx_set_lut_enabled && p5->vt->pfx_get_cas_state) {
            bs_polish_pfx_stats_t st_env = { 0 };
            p5->vt->pfx_get_stats(p5->polish, &st_env);
            uint32_t cas_en0 = 0u, cas_en1 = 1u;
            float cas_sh0 = 0.0f, cas_sh1 = 0.0f;
            int rg0 = p5->vt->pfx_get_cas_state(p5->polish, &cas_en0, &cas_sh0);

            int rc_dis = p5->vt->pfx_configure_stage(p5->polish, BS_POLISH_PFX_STAGE_CAS, 0u, NULL);
            int rg1 = p5->vt->pfx_get_cas_state(p5->polish, &cas_en1, &cas_sh1);

            static const char kCube2[] =
                "LUT_3D_SIZE 2\n"
                "0 0 0\n1 0 0\n0 1 0\n1 1 0\n"
                "0 0 1\n1 0 1\n0 1 1\n1 1 1\n";
            int r_lut = p5->vt->pfx_load_cube_lut_text(p5->polish, kCube2, (uint32_t)strlen(kCube2), 0.8f);
            bs_polish_pfx_stats_t st_lut = { 0 };
            p5->vt->pfx_get_stats(p5->polish, &st_lut);
            int r_luto = p5->vt->pfx_set_lut_enabled(p5->polish, 0u, 0.8f);
            bs_polish_pfx_stats_t st_end = { 0 };
            p5->vt->pfx_get_stats(p5->polish, &st_end);

            ok5 = (st_env.active_stages == 2u) &&
                  (rg0 == BS_CORE_OK) && (cas_en0 == 1u) && (fabsf(cas_sh0 - 0.75f) < 0.01f) &&
                  (rc_dis == BS_CORE_OK) && (rg1 == BS_CORE_OK) &&
                  (cas_en1 == 0u) && (fabsf(cas_sh1 - 0.75f) < 0.01f) &&
                  (r_lut == BS_CORE_OK) && (st_lut.active_stages == 2u) &&
                  (r_luto == BS_CORE_OK) && (st_end.active_stages == 1u);
        }
        bs_host_destroy(h5);

        if (!ok5) {
            fprintf(stderr, "[FAIL] T5_POSTFX_BUILTIN_STAGE_CONFIG_AND_ENV\n");
            fails++;
        } else {
            printf("[PASS] T5_POSTFX_BUILTIN_STAGE_CONFIG_AND_ENV: configure_stage + .cube LUT + CAS state + host env config exact\n");
        }
    }

    /* T6: FrameGen PRE_FRAMEGEN -> POST_FRAMEGEN phase split (Scene FX vs Display FX) */
    {
        bs_host_t *h6 = make_headless_host();
        const bs_forge_resource_service_v1_t *r6 =
            (const bs_forge_resource_service_v1_t *)bs_host_lookup_service(h6, BS_FORGE_SERVICE_RESOURCE_V1);
        const bs_forge_polish_service_v1_t *p6 =
            (const bs_forge_polish_service_v1_t *)bs_host_lookup_service(h6, BS_FORGE_SERVICE_POLISH_V1);
        const bs_forge_frame_service_v1_t *f6 =
            (const bs_forge_frame_service_v1_t *)bs_host_lookup_service(h6, BS_FORGE_SERVICE_FRAME_V1);
        const bs_forge_display_service_v1_t *d6 =
            (const bs_forge_display_service_v1_t *)bs_host_lookup_service(h6, BS_FORGE_SERVICE_DISPLAY_V1);
        const bs_forge_sync_service_v1_t *s6 =
            (const bs_forge_sync_service_v1_t *)bs_host_lookup_service(h6, BS_FORGE_SERVICE_SYNC_V1);

        const uint32_t W = 64u, H = 64u;
        bs_core_texture_desc_t td;
        (void)bs_mem_zero(NULL, &td, sizeof(td));
        td.width = W; td.height = H; td.pixel_format = 115u;
        td.mip_levels = 1u; td.sample_count = 1u; td.usage_flags = 1u | 2u | 4u | 8u;
        bs_tex_id t_in  = r6->vt->create_tex(r6->res, &td);
        td.usage_flags  = 1u | 2u | 4u;
        bs_tex_id t_mid = r6->vt->create_tex(r6->res, &td);
        bs_tex_id t_out = r6->vt->create_tex(r6->res, &td);

        uint16_t *src = (uint16_t *)bs_mem_host_calloc(NULL, (size_t)W * H * 4u, sizeof(uint16_t));
        uint16_t h3 = f32_to_fp16(3.0f), h02 = f32_to_fp16(0.2f), h005 = f32_to_fp16(0.05f), h1 = f32_to_fp16(1.0f);
        for (uint32_t i = 0u; i < W * H; i++) {
            src[i * 4u + 0u] = h3; src[i * 4u + 1u] = h02; src[i * 4u + 2u] = h005; src[i * 4u + 3u] = h1;
        }
        bs_core_upload_tex_desc_t ud = { 0u, 0u, W, H, W * 8u, 0u };
        (void)r6->vt->update_tex(r6->res, t_in, &ud, src, W * H * 8u);
        bs_mem_host_free(NULL, src);

        static const char kCubeSwapRB[] =
            "LUT_3D_SIZE 2\n0 0 0\n0 0 1\n0 1 0\n0 1 1\n1 0 0\n1 0 1\n1 1 0\n1 1 1\n";
        bs_polish_pfx_stage_params_t p;
        (void)bs_mem_zero(NULL, &p, sizeof(p));
        p.bloom.threshold = 1.0f; p.bloom.soft_knee = 0.5f; p.bloom.intensity = 0.2f; p.bloom.scatter = 0.7f; p.bloom.mip_count = 4u;
        (void)p6->vt->pfx_configure_stage(p6->polish, BS_POLISH_PFX_STAGE_BLOOM, 1u, &p);
        (void)bs_mem_zero(NULL, &p, sizeof(p));
        p.tonemap.op = BS_POLISH_PFX_TONEMAP_ACES; p.tonemap.exposure = 1.0f; p.tonemap.white_point = 4.0f;
        (void)p6->vt->pfx_configure_stage(p6->polish, BS_POLISH_PFX_STAGE_TONEMAP, 1u, &p);
        (void)bs_mem_zero(NULL, &p, sizeof(p)); p.cas.sharpness = 0.5f;
        (void)p6->vt->pfx_configure_stage(p6->polish, BS_POLISH_PFX_STAGE_CAS, 1u, &p);
        (void)p6->vt->pfx_load_cube_lut_text(p6->polish, kCubeSwapRB, (uint32_t)strlen(kCubeSwapRB), 1.0f);
        (void)bs_mem_zero(NULL, &p, sizeof(p));
        p.edr.edr_headroom = 2.2f; p.edr.paper_white_nits = 200.0f; p.edr.boost_knee = 0.70f;
        p.edr.saturation = 1.0f; p.edr.gamut_mode = BS_POLISH_PFX_GAMUT_EXT_SRGB;
        (void)p6->vt->pfx_configure_stage(p6->polish, BS_POLISH_PFX_STAGE_SDR_EDR, 1u, &p);
        (void)bs_mem_zero(NULL, &p, sizeof(p));
        p.finish.vignette_radius = 1.0f; p.finish.dither_bits = 10.0f;
        (void)p6->vt->pfx_configure_stage(p6->polish, BS_POLISH_PFX_STAGE_FINISH, 1u, &p);

        bs_polish_pfx_stats_t s0 = { 0 }, s1 = { 0 }, s2 = { 0 };
        p6->vt->pfx_get_stats(p6->polish, &s0);

        struct bs_core_cmd_enc *ce = f6->vt->enc_primary(f6->cmd);
        struct bs_core_cmd_enc *encs[1] = { ce };
        f6->vt->enc_begin(ce);
        bs_anvil_polish_pfx_ids_t ids_pre;
        (void)bs_mem_zero(NULL, &ids_pre, sizeof(ids_pre));
        ids_pre.src_color_id = t_in;
        ids_pre.dst_color_id = t_mid;
        bs_polish_pfx_frame_desc_t f_pre;
        (void)bs_mem_zero(NULL, &f_pre, sizeof(f_pre));
        f_pre.width = W; f_pre.height = H; f_pre.src_mtl_fmt = 115u; f_pre.dst_mtl_fmt = 115u;
        f_pre.input_color_space = BS_POLISH_PFX_SPACE_LINEAR_HDR;
        f_pre.output_color_space = BS_POLISH_PFX_SPACE_SRGB_PERCEPTUAL;
        int r_pre = f6->vt->emit_polish_postfx(f6->anvil, ce, BS_POLISH_PFX_PHASE_PRE_FRAMEGEN, &ids_pre, &f_pre);
        f6->vt->enc_end(ce);
        d6->vt->commit_encoders(d6->display, encs, 1u, 1ull);
        (void)s6->vt->wait_idle(s6->sync, 5000u);
        p6->vt->pfx_get_stats(p6->polish, &s1);

        uint32_t fx_caps = (p6 && p6->vt && p6->vt->fx_get_caps) ? p6->vt->fx_get_caps(p6->polish) : 0u;
        uint32_t fg_cap  = (fx_caps & BS_CORE_CAP_METALFX_FRAME_INTERP) ? 1u : 0u;

        f6->vt->enc_begin(ce);
        bs_anvil_polish_pfx_ids_t ids_post;
        (void)bs_mem_zero(NULL, &ids_post, sizeof(ids_post));
        ids_post.src_color_id = t_mid;
        ids_post.dst_color_id = t_out;
        bs_polish_pfx_frame_desc_t f_post;
        (void)bs_mem_zero(NULL, &f_post, sizeof(f_post));
        f_post.width = W; f_post.height = H; f_post.src_mtl_fmt = 115u; f_post.dst_mtl_fmt = 115u;
        f_post.input_color_space = BS_POLISH_PFX_SPACE_SRGB_PERCEPTUAL;
        f_post.output_color_space = BS_POLISH_PFX_SPACE_LINEAR_DISPLAY;
        int r_post = f6->vt->emit_polish_postfx(f6->anvil, ce, BS_POLISH_PFX_PHASE_POST_FRAMEGEN, &ids_post, &f_post);
        f6->vt->enc_end(ce);
        d6->vt->commit_encoders(d6->display, encs, 1u, 2ull);
        (void)s6->vt->wait_idle(s6->sync, 5000u);
        p6->vt->pfx_get_stats(p6->polish, &s2);

        float pre_r = 0.0f, pre_b = 0.0f, post_r = 0.0f, post_b = 0.0f;
        uint16_t *rb = (uint16_t *)bs_mem_host_calloc(NULL, (size_t)W * H * 4u, sizeof(uint16_t));
        if (rb && f6->vt->readback_texture(f6->cmd, t_mid, 0u, 0u, 0u, W, H, W * 8u, rb, W * H * 8u) == BS_CORE_OK) {
            pre_r = fp16_to_f32(rb[(32u * W + 32u) * 4u + 0u]);
            pre_b = fp16_to_f32(rb[(32u * W + 32u) * 4u + 2u]);
        }
        if (rb && f6->vt->readback_texture(f6->cmd, t_out, 0u, 0u, 0u, W, H, W * 8u, rb, W * H * 8u) == BS_CORE_OK) {
            post_r = fp16_to_f32(rb[(32u * W + 32u) * 4u + 0u]);
            post_b = fp16_to_f32(rb[(32u * W + 32u) * 4u + 2u]);
        }
        bs_mem_host_free(NULL, rb);
        r6->vt->destroy_tex(r6->res, t_in, 2ull);
        r6->vt->destroy_tex(r6->res, t_mid, 2ull);
        r6->vt->destroy_tex(r6->res, t_out, 2ull);

        uint64_t pre_l2  = s1.lane2_dispatches - s0.lane2_dispatches;
        uint64_t post_l2 = s2.lane2_dispatches - s1.lane2_dispatches;
        uint64_t post_l1 = s2.lane1_compute_dispatches - s1.lane1_compute_dispatches;
        int ok6 = (r_pre == BS_ANVIL_OK) && (r_post == BS_ANVIL_OK) &&
                  (pre_l2 > 0ull) && (post_l2 == 0ull) && (post_l1 == 1ull) &&
                  (pre_r > 0.85f && pre_r <= 1.05f && pre_b < 0.45f) &&
                  (post_b > 1.30f && post_r < 0.25f);
        if (!ok6) {
            fprintf(stderr, "[FAIL] T6_FRAMEGEN_PHASE_SPLIT_END_TO_END_GPU: pre=(%.3f,%.3f l2=%llu) post=(%.3f,%.3f l2=%llu l1=%llu) fg_cap=%u\n",
                    pre_r, pre_b, (unsigned long long)pre_l2, post_r, post_b,
                    (unsigned long long)post_l2, (unsigned long long)post_l1, fg_cap);
            fails++;
        } else {
            printf("[PASS] T6_FRAMEGEN_PHASE_SPLIT_END_TO_END_GPU: PRE(R=%.3f,B=%.3f L2=%llu) -> POST(R=%.3f,B=%.3f L2=0 L1=1) metalfx_fg_cap=%u\n",
                   pre_r, pre_b, (unsigned long long)pre_l2, post_r, post_b, fg_cap);
        }
        bs_host_destroy(h6);
    }

    /* T7: Full Ingress Runtime default boot has 0 active stages (0 overhead on VK present) */
    {
        int ok7 = 0;
        bs_ingress_create_info_t ici;
        (void)bs_mem_zero(NULL, &ici, sizeof(ici));
        ici.abi_version = BS_INGRESS_ABI_VERSION;
        ici.windowed    = BS_INGRESS_WINDOW_HEADLESS;
        ici.width = 64u; ici.height = 64u;
        bs_ingress_rt_t *rt = bs_ingress_rt_create(&ici);
        if (rt) {
            bs_polish_pfx_stats_t st;
            (void)bs_mem_zero(NULL, &st, sizeof(st));
            bs_ingress_postfx_stats_t sarg = { (uint64_t)(uintptr_t)&st };
            int rc = bs_ingress_dispatch(rt, BS_INGRESS_OP_POSTFX_GET_STATS, &sarg);
            ok7 = (rc == BS_INGRESS_OK) && (st.active_stages == 0u) && (st.frames_executed == 0ull);
            bs_ingress_rt_destroy(rt);
        }
        if (!ok7) {
            fprintf(stderr, "[FAIL] T7_INGRESS_ZERO_OVERHEAD_DEFAULT\n");
            fails++;
        } else {
            printf("[PASS] T7_INGRESS_ZERO_OVERHEAD_DEFAULT: Ingress booted with 0 active Post-FX stages\n");
        }
    }

    /* T8: Live env-var auto-configuration (BLACKSMITH_PFX_*) + F9 in-game A/B bypass toggle via host */
    {
        setenv("BLACKSMITH_PFX_CAS",   "0.75", 1);
        setenv("BLACKSMITH_PFX_BLOOM", "0.25:0.90:0.75", 1);
        setenv("BLACKSMITH_PFX_SMAA",  "0.08", 1);
        setenv("BLACKSMITH_PFX_EDR",   "2.2:0.70", 1);

        bs_host_t *h8 = make_headless_host();
        const bs_forge_polish_service_v1_t *p8 = h8
            ? (const bs_forge_polish_service_v1_t *)bs_host_lookup_service(h8, BS_FORGE_SERVICE_POLISH_V1)
            : NULL;
        const bs_forge_frame_service_v1_t *f8 = h8
            ? (const bs_forge_frame_service_v1_t *)bs_host_lookup_service(h8, BS_FORGE_SERVICE_FRAME_V1)
            : NULL;

        bs_polish_pfx_stats_t s_init = { 0 }, s_off = { 0 }, s_on = { 0 };
        if (p8) p8->vt->pfx_get_stats(p8->polish, &s_init);

        bs_input_event_t ev = { BS_INPUT_EVENT_KEYDOWN, 101u, 0, 0 }; /* F9 */
        (void)bs_host_inject_input(h8, &ev);
        if (p8 && f8 && f8->cmd) {
            bs_anvil_polish_pfx_ids_t pids;
            (void)bs_mem_zero(NULL, &pids, sizeof(pids));
            bs_polish_pfx_frame_desc_t fd;
            (void)bs_mem_zero(NULL, &fd, sizeof(fd));
            fd.width = 64u; fd.height = 64u;
            struct bs_core_cmd_enc *ce = f8->vt->enc_primary(f8->cmd);
            (void)f8->vt->emit_polish_postfx(f8->anvil, ce, BS_POLISH_PFX_PHASE_COMBINED, &pids, &fd);
            p8->vt->pfx_get_stats(p8->polish, &s_off);
        }
        (void)bs_host_inject_input(h8, &ev);
        if (p8) p8->vt->pfx_get_stats(p8->polish, &s_on);

        unsetenv("BLACKSMITH_PFX_CAS");
        unsetenv("BLACKSMITH_PFX_BLOOM");
        unsetenv("BLACKSMITH_PFX_SMAA");
        unsetenv("BLACKSMITH_PFX_EDR");

        int ok8 = (s_init.active_stages == 4u) && (s_init.wants_edr == 1u) && (s_init.user_bypassed == 0u) &&
                  (s_off.user_bypassed == 1u) && (s_off.frames_bypassed == 1ull) &&
                  (s_on.user_bypassed == 0u) && (s_on.active_stages == 4u);
        if (!ok8) {
            fprintf(stderr, "[FAIL] T8_LIVE_ENV_CONFIG_AND_F9_TOGGLE: init(st=%u edr=%u byp=%u) off(byp=%u fr=%llu) on(byp=%u st=%u)\n",
                    s_init.active_stages, s_init.wants_edr, s_init.user_bypassed,
                    s_off.user_bypassed, (unsigned long long)s_off.frames_bypassed,
                    s_on.user_bypassed, s_on.active_stages);
            fails++;
        } else {
            printf("[PASS] T8_LIVE_ENV_CONFIG_AND_F9_TOGGLE: env auto-armed 4 stages (EDR=1), F9 toggled OFF->ON exact\n");
        }
        bs_host_destroy(h8);
    }

    printf("INGRESS_POSTFX_GPU_SUMMARY: fails=%d\n", fails);
    return (fails == 0) ? 0 : 1;
}
