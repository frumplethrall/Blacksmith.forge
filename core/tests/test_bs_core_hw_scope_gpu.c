/*
 * Blacksmith/core/tests/test_bs_core_hw_scope_gpu.c
 * Pure-C23 Metal 4 GPU TDD suite covering Dynamic Apple1..Apple11+ Hardware Scope:
 *   - T1: Dynamic Apple family profile + live MTLDevice limits & feature flags
 *   - T2: 128-slot texture binding & 4-chunk reflection manifest ([[texture(127)]] GPU readback)
 *   - T3: Dynamic OOB binding boundary fence at max_arg_{buf,tex,smp}_binds + 31-attr vtx + bindless
 *   - T4: Dynamic geometric-slab Core handle pool growth past legacy fixed caps (Lanes 1, 2, 3, 5)
 * Runs under MTL_DEBUG_LAYER=1 on Apple Silicon.
 */
#include "core_test_harness.h"
#include "bs_bellows_mem_ops.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

extern const uint8_t *test_core_m4ext_air_bytes(void);
extern uint32_t       test_core_m4ext_air_len(void);

#define CHECK(cond, fmt, ...) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FAIL] %s:%d: " fmt "\n", __FILE__, __LINE__, ##__VA_ARGS__); \
        return 1; \
    } \
} while (0)

static int test_t1_dynamic_apple_hw_scope(core_test_ctx_t *tc) {
    bs_core_caps_t caps;
    (void)bs_mem_zero(NULL, &caps, sizeof(caps));
    tc->rv->get_caps(tc->res, &caps);
    const bs_core_hw_scope_t *hs = &caps.hw_scope;

    CHECK(caps.gpu_family >= 7u && caps.gpu_family <= 11u,
          "unexpected Apple GPU family=%u", caps.gpu_family);
    CHECK(hs->max_arg_buf_binds == 31u && hs->max_arg_tex_binds == 128u &&
          hs->max_arg_smp_binds == 16u && hs->max_vtx_attrs == 31u &&
          hs->max_vtx_buf_layouts == 31u && hs->max_color_atts == 8u,
          "hw_scope arg/vtx/att mismatch (buf=%u tex=%u smp=%u vtx=%u/%u att=%u)",
          hs->max_arg_buf_binds, hs->max_arg_tex_binds, hs->max_arg_smp_binds,
          hs->max_vtx_attrs, hs->max_vtx_buf_layouts, hs->max_color_atts);

    uint32_t exp_bpp = (caps.gpu_family >= 9u) ? 128u : 64u;
    uint32_t exp_d2  = (caps.gpu_family >= 10u) ? 32768u : 16384u;
    CHECK(hs->max_color_bpp_per_sample == exp_bpp && hs->max_tile_mem_bytes >= 32768u &&
          hs->max_viewports == 16u && hs->max_tex_dim_2d >= exp_d2 &&
          hs->max_tex_dim_3d >= 2048u && hs->max_tex_array_layers >= 2048u,
          "hw_scope tbdr/dim mismatch (bpp=%u tile=%u vp=%u d2=%u exp_d2=%u)",
          hs->max_color_bpp_per_sample, hs->max_tile_mem_bytes,
          hs->max_viewports, hs->max_tex_dim_2d, exp_d2);
    char gpu_name[64], gpu_arch[32];
    CHECK(tc->rv->get_device_id &&
          tc->rv->get_device_id(tc->res, gpu_name, sizeof(gpu_name), gpu_arch, sizeof(gpu_arch)) == BS_CORE_OK &&
          gpu_name[0] != '\0' && gpu_arch[0] != '\0',
          "get_device_id failed (name='%s' arch='%s')", gpu_name, gpu_arch);
    CHECK(hs->max_buffer_bytes >= (256ull << 20) && hs->max_tg_mem_bytes >= 32768u &&
          hs->max_threads_per_tg[0] >= 512u && hs->max_argbuf_samplers >= 16u &&
          hs->recommended_working_set > 0ull && hs->arg_buf_tier >= 2u,
          "live MTLDevice limits invalid (maxBuf=%llu tg=%u tpg0=%u smp=%u ws=%llu tier=%u)",
          (unsigned long long)hs->max_buffer_bytes, hs->max_tg_mem_bytes,
          hs->max_threads_per_tg[0], hs->max_argbuf_samplers,
          (unsigned long long)hs->recommended_working_set, hs->arg_buf_tier);

    uint32_t exp_trank = (caps.flags & BS_CORE_CAP_TENSOR) ? 16u : 0u;
    CHECK(hs->max_tensor_rank == exp_trank && (caps.hw_features & BS_CORE_HW_FEAT_IMAGEBLOCKS) != 0u,
          "tensor_rank=%u (exp=%u) hw_features=0x%x",
          hs->max_tensor_rank, exp_trank, caps.hw_features);
    const uint32_t dyn_cap = (1u << 28);
    CHECK(caps.max_buffer_slots == dyn_cap && caps.max_texture_slots == dyn_cap &&
          caps.max_pso_slots == dyn_cap && caps.max_compute_pso_slots == dyn_cap &&
          caps.max_sampler_slots == dyn_cap && caps.max_ds_slots == dyn_cap,
          "caps max_*_slots not dynamic 2^28 (%u/%u/%u/%u/%u/%u)",
          caps.max_buffer_slots, caps.max_texture_slots, caps.max_pso_slots,
          caps.max_compute_pso_slots, caps.max_sampler_slots, caps.max_ds_slots);

    printf("  [PASS] T1_DYNAMIC_APPLE_HW_SCOPE (Apple%u: arg=%u/%u/%u bpp=%u tile=%u maxBuf=%lluMB feat=0x%x)\n",
           caps.gpu_family, hs->max_arg_buf_binds, hs->max_arg_tex_binds, hs->max_arg_smp_binds,
           hs->max_color_bpp_per_sample, hs->max_tile_mem_bytes,
           (unsigned long long)(hs->max_buffer_bytes >> 20), caps.hw_features);
    return 0;
}

static int test_t2_128_slot_texture_manifest_and_oob_gpu(core_test_ctx_t *tc) {
    bs_core_caps_t caps;
    (void)bs_mem_zero(NULL, &caps, sizeof(caps));
    tc->rv->get_caps(tc->res, &caps);
    const bs_core_hw_scope_t *hs = &caps.hw_scope;

    bs_core_set_nibbler_mode(tc->core, BS_NIBBLER_CAPTURE);
    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_m4ext_air_bytes(), test_core_m4ext_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "lib submit failed");
    tc->sv->flush_compiles(tc->sh);
    bs_core_compute_pso_desc_t cpd;
    (void)bs_mem_zero(NULL, &cpd, sizeof(cpd));
    snprintf(cpd.cs_entry, sizeof(cpd.cs_entry), "cs_read_tex_slot127");
    bs_cpso_id cpso = tc->sv->submit_cpso(tc->sh, &cpd, lib, NULL, 0u);
    CHECK(BS_CPSO_ID_IS_VALID(cpso), "cpso submit failed");
    tc->sv->flush_compiles(tc->sh);

    bs_core_texture_desc_t td;
    (void)bs_mem_zero(NULL, &td, sizeof(td));
    td.width = 4u; td.height = 4u; td.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
    td.mip_levels = 1u; td.sample_count = 1u; td.usage_flags = 1u;
    bs_tex_id tex = tc->mv->create_tex(tc->res, &td);
    CHECK(BS_TEX_ID_IS_VALID(tex), "create tex failed");

    uint32_t px_in[16];
    for (uint32_t i = 0u; i < 16u; i++) px_in[i] = 0xFF336699u;
    bs_core_upload_tex_desc_t ud;
    (void)bs_mem_zero(NULL, &ud, sizeof(ud));
    ud.width = 4u; ud.height = 4u; ud.bytes_per_row = 16u;
    CHECK(tc->cv->upload_texture(tc->cmd, NULL, tex, &ud, px_in, sizeof(px_in)) == BS_CORE_OK,
          "upload tex failed");

    core_test_buf_t out_buf;
    CHECK(core_test_buf_create(tc, 64u, NULL, 0u, &out_buf) == 1, "out buf failed");
    *(uint32_t *)out_buf.cpu = 0u;

    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    bs_core_enc_receipts_t r0, r_miss, r1, r2;
    tc->cv->enc_begin(enc);
    tc->cv->enc_get_receipts(enc, &r0);

    core_test_enc_bind_buf(tc, enc, 0u, out_buf.buf_id, 0u);

    /* Unbound [[texture(127)]] must trip chunk-3 manifest check before slot 127 is bound */
    core_test_enc_dispatch(tc, enc, cpso, 1u, 1u, 1u, 1u, 1u, 1u);
    tc->cv->enc_get_receipts(enc, &r_miss);
    CHECK(r_miss.contract_violations == r0.contract_violations + 1ull,
          "unbound [[texture(127)]] expected +1 manifest violation, got +%llu",
          (unsigned long long)(r_miss.contract_violations - r0.contract_violations));

    /* Explicit Metal 4 Dispatch->Dispatch barrier: Dispatch #1 & #2 both write out_buf[0]
     * inside one concurrent MTL4ComputeCommandEncoder (WAW hazard without barrier). */
    bs_core_stage_barrier_t disp_bar = { BS_CORE_STAGE_DISPATCH_BIT, BS_CORE_STAGE_DISPATCH_BIT };
    tc->cv->enc_stage_barrier(enc, &disp_bar);

    /* Bind texture at slot 64 and slot 127 (both > legacy 32 cap, inside dynamic Apple5+ 128 scope) */
    core_test_enc_bind_tex(tc, enc, 64u, tex);
    core_test_enc_bind_tex(tc, enc, hs->max_arg_tex_binds - 1u, tex);

    core_test_enc_dispatch(tc, enc, cpso, 1u, 1u, 1u, 1u, 1u, 1u);
    tc->cv->enc_get_receipts(enc, &r1);
    CHECK(r1.contract_violations == r_miss.contract_violations,
          "bound slot 64/127 dispatch triggered violations (%llu -> %llu)",
          (unsigned long long)r_miss.contract_violations, (unsigned long long)r1.contract_violations);

    /* Probe exact dynamic OOB fence at max_arg_{tex,buf,smp}_binds */
    bs_smp_id nil_smp = { 0ull };
    core_test_enc_bind_tex(tc, enc, hs->max_arg_tex_binds, tex);
    core_test_enc_bind_buf(tc, enc, hs->max_arg_buf_binds, out_buf.buf_id, 0u);
    core_test_enc_bind_smp(tc, enc, hs->max_arg_smp_binds, nil_smp);
    tc->cv->enc_get_receipts(enc, &r2);
    CHECK(r2.contract_violations == r1.contract_violations + 3ull,
          "OOB binds at (%u,%u,%u) expected +3 violations, got +%llu",
          hs->max_arg_tex_binds, hs->max_arg_buf_binds, hs->max_arg_smp_binds,
          (unsigned long long)(r2.contract_violations - r1.contract_violations));

    tc->cv->enc_end(enc);
    core_test_end_primary(tc, 10ull);
    CHECK(tc->yv->wait_frame(tc->sync, 10ull, 5000u) == BS_CORE_OK, "GPU wait failed");

    uint32_t got_px = *(const uint32_t *)out_buf.cpu;
    CHECK(got_px == 0xFF336699u, "[[texture(127)]] GPU readback mismatch got=0x%08x exp=0xFF336699", got_px);

    bs_core_set_nibbler_mode(tc->core, BS_NIBBLER_OFF);
    tc->sv->destroy_cpso(tc->sh, cpso, 10ull);
    tc->sv->destroy_lib(tc->sh, lib, 10ull);
    tc->mv->destroy_tex(tc->res, tex, 10ull);
    core_test_buf_destroy(tc, &out_buf, 10ull);
    tc->yv->poll_done(tc->sync);
    printf("  [PASS] T2_128_SLOT_TEXTURE_MANIFEST_AND_OOB_GPU (unbound=+1, [[texture(127)]]=0x%08x, OOB=+3)\n",
           got_px);
    return 0;
}

static int test_t3_dynamic_vtx_31_and_bindless_scope_gpu(core_test_ctx_t *tc) {
    /* Verify dynamic activate_bindless(res, slot_count) bounds against live hw_scope */
    CHECK(tc->rv->activate_bindless(tc->res, 1u) == BS_CORE_ERR_INVALID,
          "activate_bindless(1) must reject");
    CHECK(tc->rv->activate_bindless(tc->res, UINT32_MAX) == BS_CORE_ERR_INVALID,
          "activate_bindless(UINT32_MAX) must reject");
    CHECK(tc->rv->activate_bindless(tc->res, 256u) == BS_CORE_OK,
          "activate_bindless(256) failed");
    CHECK(tc->rv->activate_bindless(tc->res, 128u) == BS_CORE_OK,
          "activate_bindless(128 <= 256) must succeed");
    CHECK(tc->rv->activate_bindless(tc->res, 512u) == BS_CORE_ERR_INVALID,
          "activate_bindless(512 > 256) must reject");

    /* Verify [[attribute(20..21)]], Patron layout buffer_index 24 & 27, and step_rate=2 on GPU */
    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_m4ext_air_bytes(), test_core_m4ext_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "T3 lib submit failed");
    tc->sv->flush_compiles(tc->sh);

    bs_core_pso_desc_t pd;
    (void)bs_mem_zero(NULL, &pd, sizeof(pd));
    snprintf(pd.vs_entry, sizeof(pd.vs_entry), "vs_high_vtx_attr20");
    snprintf(pd.fs_entry, sizeof(pd.fs_entry), "fs_high_vtx_color");
    pd.color_format     = BS_CORE_FMT_RGBA8_UNORM;
    pd.color_write_mask = 0xFu;
    pd.sample_count     = 1u;
    pd.vtx_desc.attr_count = 2u;
    pd.vtx_desc.bind_count = 2u;
    pd.vtx_desc.attrs[0] = (bs_core_vtx_attr_t){ 20u, 24u, 31u, 0u }; /* Float4 @ loc 20, buf 24 */
    pd.vtx_desc.attrs[1] = (bs_core_vtx_attr_t){ 21u, 27u, 31u, 0u }; /* Float4 @ loc 21, buf 27 */
    pd.vtx_desc.binds[0] = (bs_core_vtx_bind_t){ 16u, 1u, 24u, 1u };  /* PerVertex, buf 24, rate 1 */
    pd.vtx_desc.binds[1] = (bs_core_vtx_bind_t){ 16u, 2u, 27u, 2u };  /* PerInstance, buf 27, rate 2 */
    bs_pso_id pso = tc->sv->submit_pso(tc->sh, &pd, lib, lib, NULL, 0u, NULL, 0u);
    CHECK(BS_PSO_ID_IS_VALID(pso), "T3 high-vtx PSO failed");
    tc->sv->flush_compiles(tc->sh);

    static const float kTriPos[3][4] = {
        { -1.0f, -1.0f, 0.0f, 1.0f },
        {  3.0f, -1.0f, 0.0f, 1.0f },
        { -1.0f,  3.0f, 0.0f, 1.0f },
    };
    /* 3 instances with step_rate=2: inst 0->[0](R), inst 1->[0](R), inst 2->[1](G) (not [2](B)!) */
    static const float kInstCol[3][4] = {
        { 1.0f, 0.0f, 0.0f, 1.0f },
        { 0.0f, 1.0f, 0.0f, 1.0f },
        { 0.0f, 0.0f, 1.0f, 1.0f },
    };
    core_test_buf_t vb_pos, vb_col;
    CHECK(core_test_buf_create(tc, sizeof(kTriPos), kTriPos, sizeof(kTriPos), &vb_pos) == 1 &&
          core_test_buf_create(tc, sizeof(kInstCol), kInstCol, sizeof(kInstCol), &vb_col) == 1,
          "T3 vertex buffers failed");

    bs_core_texture_desc_t rtd;
    (void)bs_mem_zero(NULL, &rtd, sizeof(rtd));
    rtd.width = 4u; rtd.height = 4u; rtd.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
    rtd.mip_levels = 1u; rtd.sample_count = 1u; rtd.usage_flags = 1u | 2u;
    bs_tex_id rt = tc->mv->create_tex(tc->res, &rtd);
    CHECK(BS_TEX_ID_IS_VALID(rt), "T3 RT failed");

    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    bs_core_pass_desc_t pass;
    (void)bs_mem_zero(NULL, &pass, sizeof(pass));
    pass.load_action  = BS_CORE_LOAD_CLEAR;
    pass.store_action = BS_CORE_STORE_STORE;
    bs_tex_id nil_tex = { 0ull };

    tc->cv->enc_begin(enc);
    core_test_enc_begin_pass_tex(tc, enc, &pass, rt, nil_tex);
    core_test_enc_set_pso(tc, enc, pso);
    core_test_enc_bind_buf(tc, enc, 24u, vb_pos.buf_id, 0u);
    core_test_enc_bind_buf(tc, enc, 27u, vb_col.buf_id, 0u);
    bs_core_draw_t dr = { BS_CORE_PRIM_TRIANGLE, 0u, 3u, 3u, 0u, 0u };
    tc->cv->enc_draw(enc, &dr);
    tc->cv->enc_end_pass(enc);
    tc->cv->enc_end(enc);
    core_test_end_primary(tc, 20ull);
    CHECK(tc->yv->wait_frame(tc->sync, 20ull, 5000u) == BS_CORE_OK, "T3 GPU wait failed");

    uint8_t px[4u * 4u * 4u];
    CHECK(tc->cv->readback_texture(tc->cmd, rt, 0u, 0u, 0u, 4u, 4u, 16u, px, sizeof(px)) == BS_CORE_OK,
          "T3 readback failed");
    CHECK(px[0] == 0u && px[1] == 255u && px[2] == 0u && px[3] == 255u,
          "T3 high-vtx+step_rate=2 mismatch got=(%u,%u,%u,%u) exp=(0,255,0,255)",
          px[0], px[1], px[2], px[3]);

    tc->sv->destroy_pso(tc->sh, pso, 20ull);
    tc->sv->destroy_lib(tc->sh, lib, 20ull);
    tc->mv->destroy_tex(tc->res, rt, 20ull);
    core_test_buf_destroy(tc, &vb_pos, 20ull);
    core_test_buf_destroy(tc, &vb_col, 20ull);
    tc->yv->poll_done(tc->sync);
    printf("  [PASS] T3_DYNAMIC_VTX_31_AND_BINDLESS_SCOPE_GPU (attr=20/21, layout=24/27, step_rate=2->green, bindless=256/OOB exact)\n");
    return 0;
}

static int t4_grow_events_and_bufs(core_test_ctx_t *tc) {
    /* Lane 1: events > 4096 (legacy CORE_SYNC_MAX_EVENTS=4096) */
    const uint32_t n_ev = 4200u;
    bs_event_id *evs = (bs_event_id *)bs_mem_host_calloc(NULL, n_ev, sizeof(*evs));
    CHECK(evs != NULL, "T4 evs alloc failed");
    uint32_t max_ev_slot = 0u;
    for (uint32_t i = 0u; i < n_ev; i++) {
        evs[i] = tc->yv->create_event(tc->sync, 0u, 0ull);
        CHECK(BS_EVENT_ID_IS_VALID(evs[i]), "T4 event %u create failed", i);
        uint32_t s = (uint32_t)(evs[i].raw & 0xFFFFFFFFull);
        if (s > max_ev_slot) max_ev_slot = s;
    }
    CHECK(max_ev_slot >= n_ev, "T4 event pool did not grow past 4096 (max=%u)", max_ev_slot);
    bs_event_id old_ev = evs[n_ev - 1u];
    tc->yv->destroy_event(tc->sync, old_ev, 0ull);
    evs[n_ev - 1u] = tc->yv->create_event(tc->sync, 0u, 0ull);
    CHECK(BS_EVENT_ID_IS_VALID(evs[n_ev - 1u]) &&
          (evs[n_ev - 1u].raw & 0xFFFFFFFFull) == (old_ev.raw & 0xFFFFFFFFull) &&
          (evs[n_ev - 1u].raw >> 32) != (old_ev.raw >> 32),
          "T4 event LIFO reuse + gen bump failed");
    for (uint32_t i = 0u; i < n_ev; i++) tc->yv->destroy_event(tc->sync, evs[i], 0ull);
    bs_mem_host_free(NULL, evs);

    /* Lane 2: buffers > 4096 (legacy CORE_RES_MAX_BUFFERS=4096) */
    const uint32_t n_buf = 4200u;
    bs_buf_id *bufs = (bs_buf_id *)bs_mem_host_calloc(NULL, n_buf, sizeof(*bufs));
    CHECK(bufs != NULL, "T4 bufs alloc failed");
    uint32_t max_buf_slot = 0u;
    for (uint32_t i = 0u; i < n_buf; i++) {
        bufs[i] = tc->mv->create_buf(tc->res, 64ull, NULL, 0u);
        CHECK(BS_BUF_ID_IS_VALID(bufs[i]), "T4 buf %u create failed", i);
        uint32_t s = (uint32_t)(bufs[i].raw & 0xFFFFFFFFull);
        if (s > max_buf_slot) max_buf_slot = s;
    }
    CHECK(max_buf_slot >= n_buf, "T4 buffer pool did not grow past 4096 (max=%u)", max_buf_slot);
    bs_buf_id old_b = bufs[n_buf - 1u];
    bs_core_res_meta_t meta;
    CHECK(tc->mv->get_buf_meta(tc->res, old_b, &meta) == 1 && meta.byte_len == 64ull,
          "T4 high-slot buf meta failed");
    tc->mv->destroy_buf(tc->res, old_b, 0ull);
    CHECK(tc->mv->get_buf_meta(tc->res, old_b, &meta) == 0, "T4 stale buf handle not rejected");
    bufs[n_buf - 1u] = tc->mv->create_buf(tc->res, 64ull, NULL, 0u);
    CHECK(BS_BUF_ID_IS_VALID(bufs[n_buf - 1u]) &&
          (bufs[n_buf - 1u].raw & 0xFFFFFFFFull) == (old_b.raw & 0xFFFFFFFFull) &&
          (bufs[n_buf - 1u].raw >> 32) != (old_b.raw >> 32),
          "T4 buf LIFO reuse + gen bump failed");
    for (uint32_t i = 0u; i < n_buf; i++) tc->mv->destroy_buf(tc->res, bufs[i], 0ull);
    bs_mem_host_free(NULL, bufs);
    return 0;
}

static int t4_grow_samplers_and_view_pools(core_test_ctx_t *tc) {
    /* Lane 2: samplers > 512 (legacy CORE_RES_MAX_SAMPLERS=512) */
    const uint32_t n_smp = 600u;
    bs_smp_id *smps = (bs_smp_id *)bs_mem_host_calloc(NULL, n_smp, sizeof(*smps));
    CHECK(smps != NULL, "T4 smps alloc failed");
    bs_core_sampler_desc_t sd;
    (void)bs_mem_zero(NULL, &sd, sizeof(sd));
    sd.min_mag_linear = 1u;
    uint32_t max_smp_slot = 0u;
    for (uint32_t i = 0u; i < n_smp; i++) {
        smps[i] = tc->rv->create_smp(tc->res, &sd);
        CHECK(BS_SMP_ID_IS_VALID(smps[i]), "T4 smp %u create failed", i);
        uint32_t s = (uint32_t)(smps[i].raw & 0xFFFFFFFFull);
        if (s > max_smp_slot) max_smp_slot = s;
    }
    CHECK(max_smp_slot >= n_smp, "T4 sampler pool did not grow past 512 (max=%u)", max_smp_slot);
    bs_smp_id old_s = smps[n_smp - 1u];
    bs_core_res_meta_t meta;
    CHECK(tc->rv->get_smp_meta(tc->res, old_s, &meta) == 1, "T4 high-slot smp meta failed");
    tc->rv->destroy_smp(tc->res, old_s, 0ull);
    CHECK(tc->rv->get_smp_meta(tc->res, old_s, &meta) == 0, "T4 stale smp handle not rejected");
    smps[n_smp - 1u] = tc->rv->create_smp(tc->res, &sd);
    CHECK(BS_SMP_ID_IS_VALID(smps[n_smp - 1u]) &&
          (smps[n_smp - 1u].raw & 0xFFFFFFFFull) == (old_s.raw & 0xFFFFFFFFull) &&
          (smps[n_smp - 1u].raw >> 32) != (old_s.raw >> 32),
          "T4 smp LIFO reuse + gen bump failed");
    for (uint32_t i = 0u; i < n_smp; i++) tc->rv->destroy_smp(tc->res, smps[i], 0ull);
    bs_mem_host_free(NULL, smps);

    /* Lane 2: view_pools > 64 (legacy CORE_ASSETS_MAX_VIEW_POOLS=64) */
    const uint32_t n_vp = 80u;
    bs_view_pool_id *vps = (bs_view_pool_id *)bs_mem_host_calloc(NULL, n_vp, sizeof(*vps));
    CHECK(vps != NULL, "T4 vps alloc failed");
    uint32_t max_vp_slot = 0u;
    for (uint32_t i = 0u; i < n_vp; i++) {
        vps[i] = tc->rv->create_view_pool(tc->res, 4u);
        CHECK(BS_VIEW_POOL_ID_IS_VALID(vps[i]), "T4 view_pool %u create failed", i);
        uint32_t s = (uint32_t)(vps[i].raw & 0xFFFFFFFFull);
        if (s > max_vp_slot) max_vp_slot = s;
    }
    CHECK(max_vp_slot >= n_vp, "T4 view_pool did not grow past 64 (max=%u)", max_vp_slot);
    uint64_t base_id = 0ull;
    bs_view_pool_id old_vp = vps[n_vp - 1u];
    CHECK(tc->rv->view_pool_base_id(tc->res, old_vp, &base_id) == BS_CORE_OK,
          "T4 high-slot view_pool base_id failed");
    tc->rv->destroy_view_pool(tc->res, old_vp, 0ull);
    CHECK(tc->rv->view_pool_base_id(tc->res, old_vp, &base_id) != BS_CORE_OK,
          "T4 stale view_pool handle not rejected");
    vps[n_vp - 1u] = tc->rv->create_view_pool(tc->res, 4u);
    CHECK(BS_VIEW_POOL_ID_IS_VALID(vps[n_vp - 1u]) &&
          (vps[n_vp - 1u].raw & 0xFFFFFFFFull) == (old_vp.raw & 0xFFFFFFFFull) &&
          (vps[n_vp - 1u].raw >> 32) != (old_vp.raw >> 32),
          "T4 view_pool LIFO reuse + gen bump failed");
    for (uint32_t i = 0u; i < n_vp; i++) tc->rv->destroy_view_pool(tc->res, vps[i], 0ull);
    bs_mem_host_free(NULL, vps);
    return 0;
}

static int t4_grow_ds_and_fx(core_test_ctx_t *tc) {
    /* Lane 3: ds_states (with folded depth_only + stencil_only) > 256 (legacy CORE_SH_MAX_DS=256) */
    const uint32_t n_ds = 300u;
    bs_ds_id *dss = (bs_ds_id *)bs_mem_host_calloc(NULL, n_ds, sizeof(*dss));
    CHECK(dss != NULL, "T4 dss alloc failed");
    bs_core_ds_stencil_desc_t dsd;
    (void)bs_mem_zero(NULL, &dsd, sizeof(dsd));
    dsd.depth_compare_func = 1u; /* Less */
    dsd.depth_write_enable = 1u;
    dsd.stencil_enable     = 1u;
    dsd.front.compare_func = 7u; /* Always */
    dsd.front.read_mask    = 0xFFu;
    dsd.front.write_mask   = 0xFFu;
    dsd.back               = dsd.front;
    uint32_t max_ds_slot = 0u;
    for (uint32_t i = 0u; i < n_ds; i++) {
        dss[i] = tc->sv->create_ds(tc->sh, &dsd);
        CHECK(BS_DS_ID_IS_VALID(dss[i]), "T4 ds %u create failed", i);
        uint32_t s = (uint32_t)(dss[i].raw & 0xFFFFFFFFull);
        if (s > max_ds_slot) max_ds_slot = s;
    }
    CHECK(max_ds_slot >= n_ds, "T4 ds pool did not grow past 256 (max=%u)", max_ds_slot);
    bs_ds_id old_ds = dss[n_ds - 1u];
    tc->sv->destroy_ds(tc->sh, old_ds, 0ull);
    dss[n_ds - 1u] = tc->sv->create_ds(tc->sh, &dsd);
    CHECK(BS_DS_ID_IS_VALID(dss[n_ds - 1u]) &&
          (dss[n_ds - 1u].raw & 0xFFFFFFFFull) == (old_ds.raw & 0xFFFFFFFFull) &&
          (dss[n_ds - 1u].raw >> 32) != (old_ds.raw >> 32),
          "T4 ds LIFO reuse + gen bump failed");
    for (uint32_t i = 0u; i < n_ds; i++) tc->sv->destroy_ds(tc->sh, dss[i], 0ull);
    bs_mem_host_free(NULL, dss);

    /* Lane 5: MetalFX scalers > 64 (legacy CORE_POLISH_MAX_FX=64) */
    uint32_t fx_caps = tc->pv->fx_get_caps(tc->pol);
    if ((fx_caps & BS_CORE_CAP_METALFX_SPATIAL) != 0u) {
        const uint32_t n_fx = 70u;
        bs_fx_id *fxs = (bs_fx_id *)bs_mem_host_calloc(NULL, n_fx, sizeof(*fxs));
        CHECK(fxs != NULL, "T4 fxs alloc failed");
        bs_core_fx_desc_t fd;
        (void)bs_mem_zero(NULL, &fd, sizeof(fd));
        fd.kind          = BS_CORE_FX_SPATIAL;
        fd.input_w       = 128u; fd.input_h  = 128u;
        fd.output_w      = 256u; fd.output_h = 256u;
        fd.color_format  = BS_CORE_FMT_RGBA8_UNORM;
        fd.output_format = BS_CORE_FMT_RGBA8_UNORM;
        fd.sync_init     = 1u;
        uint32_t max_fx_slot = 0u;
        for (uint32_t i = 0u; i < n_fx; i++) {
            fxs[i] = tc->pv->fx_create(tc->pol, &fd);
            CHECK(BS_FX_ID_IS_VALID(fxs[i]), "T4 fx %u create failed", i);
            uint32_t s = (uint32_t)(fxs[i].raw & 0xFFFFFFFFull);
            if (s > max_fx_slot) max_fx_slot = s;
        }
        CHECK(max_fx_slot >= n_fx, "T4 fx pool did not grow past 64 (max=%u)", max_fx_slot);
        bs_fx_id old_fx = fxs[n_fx - 1u];
        tc->pv->fx_destroy(tc->pol, old_fx, 0ull);
        fxs[n_fx - 1u] = tc->pv->fx_create(tc->pol, &fd);
        CHECK(BS_FX_ID_IS_VALID(fxs[n_fx - 1u]) &&
              (fxs[n_fx - 1u].raw & 0xFFFFFFFFull) == (old_fx.raw & 0xFFFFFFFFull) &&
              (fxs[n_fx - 1u].raw >> 32) != (old_fx.raw >> 32),
              "T4 fx LIFO reuse + gen bump failed");
        for (uint32_t i = 0u; i < n_fx; i++) tc->pv->fx_destroy(tc->pol, fxs[i], 0ull);
        bs_mem_host_free(NULL, fxs);
    }
    return 0;
}

static int test_t4_dynamic_handle_pool_growth_gpu(core_test_ctx_t *tc) {
    core_test_reap(tc, UINT64_MAX);
    bs_core_res_health_t h_before, h_after;
    tc->rv->get_health(tc->res, &h_before);

    if (t4_grow_events_and_bufs(tc) != 0) return 1;
    if (t4_grow_samplers_and_view_pools(tc) != 0) return 1;
    if (t4_grow_ds_and_fx(tc) != 0) return 1;

    core_test_reap(tc, UINT64_MAX);
    tc->rv->get_health(tc->res, &h_after);
    CHECK(h_after.live_objects == h_before.live_objects,
          "T4 teardown leak: live_objects before=%u after=%u",
          h_before.live_objects, h_after.live_objects);

    printf("  [PASS] T4_DYNAMIC_HANDLE_POOL_GROWTH_GPU (ev=4200, buf=4200, smp=600, vp=80, ds=300, fx=70; live_objects=%u clean)\n",
           h_after.live_objects);
    return 0;
}

static int test_t5_core_temper_fence_gpu(core_test_ctx_t *tc) {
    /* Downward-only Core Temper fence: clamp max_buffer_bytes=64 KiB, max_tex_dim_2d=256, fence sparse */
    bs_temper_profile_t tp;
    (void)bs_mem_zero(NULL, &tp, sizeof(tp));
    tp.size             = (uint32_t)sizeof(tp);
    tp.abi_version      = BS_TEMPER_ABI_VERSION;
    tp.apple_gpu_family = 7u;
    tp.max_buffer_bytes = 65536ull;
    tp.max_tex_dim_2d   = 256u;
    tp.max_tex_dim_3d   = 64u;
    tp.max_tex_array_layers = 16u;
    tp.hw_features      = 0ull; /* fence all optional features off */
    CHECK(bs_core_apply_temper_fence(tc->core, &tp) == BS_CORE_OK, "apply_temper_fence failed");

    bs_core_caps_t c;
    bs_core_get_caps(tc->core, &c);
    CHECK(c.gpu_family == 7u && c.hw_scope.max_buffer_bytes == 65536ull &&
          c.hw_scope.max_tex_dim_2d == 256u &&
          (c.flags & (BS_CORE_CAP_RT | BS_CORE_CAP_MESH | BS_CORE_CAP_TENSOR |
                      BS_CORE_CAP_SPARSE_RESOURCES | BS_CORE_CAP_TILE_SHADERS |
                      BS_CORE_CAP_VRS)) == 0u,
          "Core caps not clamped downward (fam=%u buf=%llu tex2d=%u flags=0x%x)",
          c.gpu_family, (unsigned long long)c.hw_scope.max_buffer_bytes,
          c.hw_scope.max_tex_dim_2d, c.flags);

    bs_core_heap_desc_t hd_ok, hd_big, hd_sp;
    (void)bs_mem_zero(NULL, &hd_ok, sizeof(hd_ok));
    hd_ok.byte_size = 65536ull; hd_ok.heap_type = BS_CORE_HEAP_TYPE_PLACEMENT;
    hd_ok.storage_mode = BS_CORE_HEAP_STORAGE_PRIVATE;
    hd_big = hd_ok; hd_big.byte_size = 131072ull;
    hd_sp  = hd_ok; hd_sp.sparse_page_size = BS_CORE_SPARSE_PAGE_64K;

    bs_heap_id h_ok  = tc->mv->create_heap(tc->res, &hd_ok);
    bs_heap_id h_big = tc->mv->create_heap(tc->res, &hd_big);
    bs_heap_id h_sp  = tc->mv->create_heap(tc->res, &hd_sp);
    CHECK(BS_HEAP_ID_IS_VALID(h_ok) && !BS_HEAP_ID_IS_VALID(h_big) && !BS_HEAP_ID_IS_VALID(h_sp),
          "Core Temper heap fence mismatch (ok=%d big=%d sp=%d)",
          BS_HEAP_ID_IS_VALID(h_ok), BS_HEAP_ID_IS_VALID(h_big), BS_HEAP_ID_IS_VALID(h_sp));
    tc->mv->destroy_heap(tc->res, h_ok, 0ull);
    bs_core_cmd_enc_t *t_enc = tc->cv->enc_create(tc->cmd, 0u);
    CHECK(t_enc != NULL, "T5 post-Temper enc_create failed");
    tc->cv->enc_destroy(t_enc);
    core_test_reap(tc, UINT64_MAX);

    printf("  [PASS] T5_CORE_TEMPER_FENCE_GPU (downward clamp 64K/256 + heap/sparse/cmd fence exact)\n");
    return 0;
}

static int test_t6_dual_src_mrt_blend_legality_gpu(core_test_ctx_t *tc) {
    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_m4ext_air_bytes(), test_core_m4ext_air_len());
    CHECK(BS_LIB_ID_IS_VALID(lib), "T6 lib submit failed");
    tc->sv->flush_compiles(tc->sh);

    /* Packed MTLBlendFactor: 15=Source1Color, 16=OneMinusSource1Color, 17=Source1Alpha, 18=OneMinusSource1Alpha */
    const uint32_t bf_dual = (1u << 20) | 15u | (16u << 5) | (17u << 10) | (18u << 15);
    const uint32_t bf_oob  = (1u << 20) | 31u | (31u << 5) | (31u << 10) | (31u << 15);

    /* (A) Legal single-RT dual-source blend */
    bs_core_pso_desc_t p_ok = { 0 };
    snprintf(p_ok.vs_entry, sizeof(p_ok.vs_entry), "vs_dual_src_tri");
    snprintf(p_ok.fs_entry, sizeof(p_ok.fs_entry), "fs_dual_src_ok");
    p_ok.color_format = BS_CORE_FMT_BGRA8_UNORM; p_ok.color_write_mask = 0x1Fu;
    p_ok.sample_count = 1u; p_ok.blend_enable = 1u; p_ok.blend_factors = bf_dual;
    bs_pso_id id_ok = tc->sv->submit_pso(tc->sh, &p_ok, lib, lib, NULL, 0u, NULL, 0u);

    /* (B) Illegal MRT + Source1* on colorAttachments[0] (reproduces Metal validateWithDevice:5101) */
    bs_core_pso_desc_t p_mrt0 = p_ok;
    snprintf(p_mrt0.fs_entry, sizeof(p_mrt0.fs_entry), "fs_mrt_2");
    p_mrt0.extra_color_count = 1u; p_mrt0.extra_color_formats[0] = BS_CORE_FMT_BGRA8_UNORM;
    p_mrt0.extra_write_mask[0] = 0x1Fu;
    bs_pso_id id_mrt0 = tc->sv->submit_pso(tc->sh, &p_mrt0, lib, lib, NULL, 0u, NULL, 0u);

    /* (C) Illegal Source1* on colorAttachments[1] */
    bs_core_pso_desc_t p_mrt1 = p_mrt0;
    p_mrt1.blend_enable = 0u; p_mrt1.blend_factors = 0u;
    p_mrt1.extra_blend_enable[0] = 1u; p_mrt1.extra_blend_factors[0] = bf_dual;
    bs_pso_id id_mrt1 = tc->sv->submit_pso(tc->sh, &p_mrt1, lib, lib, NULL, 0u, NULL, 0u);

    /* (D) Out-of-range blend factor 31 (e.g. 0xFFFFFFFFu & 31u) */
    bs_core_pso_desc_t p_oob = p_ok;
    snprintf(p_oob.fs_entry, sizeof(p_oob.fs_entry), "fs_mrt_2");
    p_oob.blend_factors = bf_oob;
    bs_pso_id id_oob = tc->sv->submit_pso(tc->sh, &p_oob, lib, lib, NULL, 0u, NULL, 0u);

    tc->sv->flush_compiles(tc->sh);
    CHECK(tc->sv->is_pso_ready(tc->sh, id_ok) && tc->sv->is_pso_ready(tc->sh, id_mrt0) &&
          tc->sv->is_pso_ready(tc->sh, id_mrt1) && tc->sv->is_pso_ready(tc->sh, id_oob),
          "T6 dual-src/MRT blend PSOs failed (ok=%d mrt0=%d mrt1=%d oob=%d)",
          tc->sv->is_pso_ready(tc->sh, id_ok), tc->sv->is_pso_ready(tc->sh, id_mrt0),
          tc->sv->is_pso_ready(tc->sh, id_mrt1), tc->sv->is_pso_ready(tc->sh, id_oob));

    tc->sv->destroy_pso(tc->sh, id_ok, 0ull); tc->sv->destroy_pso(tc->sh, id_mrt0, 0ull);
    tc->sv->destroy_pso(tc->sh, id_mrt1, 0ull); tc->sv->destroy_pso(tc->sh, id_oob, 0ull);
    tc->sv->destroy_lib(tc->sh, lib, 0ull);
    core_test_reap(tc, UINT64_MAX);
    printf("  [PASS] T6_DUAL_SRC_MRT_BLEND_LEGALITY_GPU (single-RT dual-src + MRT0/MRT1/OOB legalized cleanly)\n");
    return 0;
}

static int test_t7_kind3a_rt_oob_draw_and_extra_clear_gpu(core_test_ctx_t *tc) {
    /* (A) Stale dst_as in enc_rt_refit_as must return BS_CORE_ERR_INVALID (no silent in-place refit) */
    bs_core_caps_t caps;
    (void)bs_mem_zero(NULL, &caps, sizeof(caps));
    tc->rv->get_caps(tc->res, &caps);
    if ((caps.flags & BS_CORE_CAP_RT) != 0u) {
        static const float verts[9] = { 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f };
        bs_buf_id vb = tc->mv->create_buf(tc->res, 4096u, verts, (uint32_t)sizeof(verts));
        bs_core_rt_build_ids_t bd;
        (void)bs_mem_zero(NULL, &bd, sizeof(bd));
        bd.geom_count = 1u; bd.usage_flags = 1u;
        bd.geoms[0].vb_id = vb; bd.geoms[0].vb_stride = 12u;
        bd.geoms[0].triangle_count = 1u; bd.geoms[0].opaque = 1u;
        bs_core_rt_as_sizes_t sz;
        (void)bs_mem_zero(NULL, &sz, sizeof(sz));
        CHECK(tc->rv->rt_get_sizes(tc->res, &bd, &sz) == BS_CORE_OK && sz.as_bytes > 0ull,
              "T7 rt_get_sizes failed");
        bs_as_id src_as = tc->rv->create_as(tc->res, sz.as_bytes);
        bs_as_id dst_as = tc->rv->create_as(tc->res, sz.as_bytes);
        tc->rv->destroy_as(tc->res, dst_as, 0ull);
        uint64_t ssz = (sz.build_scratch_bytes > sz.refit_scratch_bytes
                            ? sz.build_scratch_bytes : sz.refit_scratch_bytes) + 4096ull;
        bs_buf_id sb = tc->mv->create_buf(tc->res, ssz, NULL, 0u);
        bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
        tc->cv->enc_begin(enc);
        CHECK(tc->cv->enc_rt_build_as(enc, src_as, &bd, sb, 0ull) == BS_CORE_OK, "T7 build_as failed");
        CHECK(tc->cv->enc_rt_refit_as(enc, src_as, dst_as, &bd, sb, 0ull) == BS_CORE_ERR_INVALID,
              "T7 stale dst_as refit must reject");
        tc->cv->enc_end(enc);
        core_test_end_primary(tc, 30ull);
        CHECK(tc->yv->wait_frame(tc->sync, 30ull, 5000u) == BS_CORE_OK, "T7 RT wait failed");
        tc->mv->destroy_buf(tc->res, sb, 30ull);
        tc->rv->destroy_as(tc->res, src_as, 30ull);
        tc->mv->destroy_buf(tc->res, vb, 30ull);
    }

    /* (B) OOB indexed draw (ib_byte_offset >= byte_len -> rem == 0) must drop, not encode,
     * and (C) extra_colors[0].load_action with flag bits (BS_CORE_LOAD_CLEAR | NO_AUTO_BARRIER)
     * must break pass coalescing and execute the clear. */
    bs_core_set_nibbler_mode(tc->core, BS_NIBBLER_CAPTURE);
    bs_core_texture_desc_t rtd;
    (void)bs_mem_zero(NULL, &rtd, sizeof(rtd));
    rtd.width = 4u; rtd.height = 4u; rtd.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
    rtd.mip_levels = 1u; rtd.sample_count = 1u; rtd.usage_flags = 1u | 2u;
    bs_tex_id rt0 = tc->mv->create_tex(tc->res, &rtd);
    bs_tex_id rt1 = tc->mv->create_tex(tc->res, &rtd);
    bs_buf_id ib  = tc->mv->create_buf(tc->res, 16u, NULL, 0u);
    bs_lib_id lib = tc->sv->submit_lib(tc->sh, BS_CORE_LIB_FLAG_AIR_BINARY, 0u,
                                       test_core_m4ext_air_bytes(), test_core_m4ext_air_len());
    tc->sv->flush_compiles(tc->sh);
    bs_core_pso_desc_t pd;
    (void)bs_mem_zero(NULL, &pd, sizeof(pd));
    snprintf(pd.vs_entry, sizeof(pd.vs_entry), "vs_dual_src_tri");
    snprintf(pd.fs_entry, sizeof(pd.fs_entry), "fs_mrt_2");
    pd.color_format = BS_CORE_FMT_RGBA8_UNORM; pd.color_write_mask = 0xFu; pd.sample_count = 1u;
    pd.extra_color_count = 1u; pd.extra_color_formats[0] = BS_CORE_FMT_RGBA8_UNORM;
    pd.extra_write_mask[0] = 0xFu;
    bs_pso_id pso = tc->sv->submit_pso(tc->sh, &pd, lib, lib, NULL, 0u, NULL, 0u);
    tc->sv->flush_compiles(tc->sh);
    CHECK(BS_TEX_ID_IS_VALID(rt0) && BS_TEX_ID_IS_VALID(rt1) &&
          BS_BUF_ID_IS_VALID(ib) && BS_PSO_ID_IS_VALID(pso), "T7 setup failed");

    bs_core_pass_desc_t p1;
    (void)bs_mem_zero(NULL, &p1, sizeof(p1));
    p1.load_action = BS_CORE_LOAD_CLEAR; p1.store_action = BS_CORE_STORE_STORE;
    p1.clear_rgba[0] = 1.0f; p1.clear_rgba[3] = 1.0f;
    p1.extra_color_count = 1u;
    p1.extra_colors[0].load_action = BS_CORE_LOAD_CLEAR;
    p1.extra_colors[0].store_action = BS_CORE_STORE_STORE;
    p1.extra_colors[0].clear_rgba[0] = 1.0f; p1.extra_colors[0].clear_rgba[3] = 1.0f;

    bs_core_cmd_pass_ids_t pids;
    (void)bs_mem_zero(NULL, &pids, sizeof(pids));
    pids.color_id = rt0; pids.extra_ids[0] = rt1;

    bs_core_cmd_enc_t *enc = tc->cv->enc_primary(tc->cmd);
    bs_core_enc_receipts_t r0, r1;
    tc->cv->enc_begin(enc);
    tc->cv->enc_begin_pass(enc, &p1, NULL, &pids);
    core_test_enc_set_pso(tc, enc, pso);
    tc->cv->enc_get_receipts(enc, &r0);
    bs_core_draw_indexed_t di;
    (void)bs_mem_zero(NULL, &di, sizeof(di));
    di.prim_type = BS_CORE_PRIM_TRIANGLE; di.index_count = 3u;
    di.index_type = BS_CORE_INDEX_U16; di.ib_byte_offset = 16u; /* OOB -> rem == 0 */
    tc->cv->enc_draw_indexed(enc, ib, &di);
    tc->cv->enc_get_receipts(enc, &r1);
    CHECK(r1.draws_indexed == r0.draws_indexed && r1.contract_violations == r0.contract_violations + 1ull,
          "T7 OOB draw_indexed expected drop+1 viol (draws=%llu->%llu viol=%llu->%llu)",
          (unsigned long long)r0.draws_indexed, (unsigned long long)r1.draws_indexed,
          (unsigned long long)r0.contract_violations, (unsigned long long)r1.contract_violations);

    /* Second pass on identical attachments with flag bit on extra_colors[0].load_action must NOT coalesce */
    bs_core_pass_desc_t p2 = p1;
    p2.load_action = BS_CORE_LOAD_LOAD;
    p2.extra_colors[0].load_action = BS_CORE_LOAD_CLEAR | BS_CORE_LOAD_NO_AUTO_BARRIER;
    p2.extra_colors[0].clear_rgba[0] = 0.0f; p2.extra_colors[0].clear_rgba[1] = 1.0f;
    tc->cv->enc_begin_pass(enc, &p2, NULL, &pids);
    tc->cv->enc_end_pass(enc);
    tc->cv->enc_end(enc);
    core_test_end_primary(tc, 31ull);
    CHECK(tc->yv->wait_frame(tc->sync, 31ull, 5000u) == BS_CORE_OK, "T7 pass wait failed");

    uint8_t px[4u * 4u * 4u];
    CHECK(tc->cv->readback_texture(tc->cmd, rt1, 0u, 0u, 0u, 4u, 4u, 16u, px, sizeof(px)) == BS_CORE_OK,
          "T7 rt1 readback failed");
    CHECK(px[0] == 0u && px[1] == 255u && px[2] == 0u && px[3] == 255u,
          "T7 extra_color flagged CLEAR dropped by coalescer got=(%u,%u,%u,%u)",
          px[0], px[1], px[2], px[3]);

    bs_core_set_nibbler_mode(tc->core, BS_NIBBLER_OFF);
    tc->sv->destroy_pso(tc->sh, pso, 31ull);
    tc->sv->destroy_lib(tc->sh, lib, 31ull);
    tc->mv->destroy_buf(tc->res, ib, 31ull);
    tc->mv->destroy_tex(tc->res, rt1, 31ull);
    tc->mv->destroy_tex(tc->res, rt0, 31ull);
    tc->yv->poll_done(tc->sync);
    printf("  [PASS] T7_KIND3A_RT_OOB_DRAW_AND_EXTRA_CLEAR_GPU (stale refit rejected, OOB IB dropped, flagged extra clear honored)\n");
    return 0;
}

int main(void) {
    core_test_ctx_t tc;
    CHECK(core_test_init(&tc, NULL) == 1, "core_test_init failed");
    int rc = 0;
    rc |= test_t1_dynamic_apple_hw_scope(&tc);
    if (rc == 0) rc |= test_t2_128_slot_texture_manifest_and_oob_gpu(&tc);
    if (rc == 0) rc |= test_t3_dynamic_vtx_31_and_bindless_scope_gpu(&tc);
    if (rc == 0) rc |= test_t4_dynamic_handle_pool_growth_gpu(&tc);
    if (rc == 0) rc |= test_t6_dual_src_mrt_blend_legality_gpu(&tc);
    if (rc == 0) rc |= test_t7_kind3a_rt_oob_draw_and_extra_clear_gpu(&tc);
    if (rc == 0) rc |= test_t5_core_temper_fence_gpu(&tc);
    core_test_destroy(&tc);
    if (rc == 0) printf("=== test_bs_core_hw_scope_gpu: ALL TESTS PASSED ===\n");
    return rc;
}
