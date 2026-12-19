/*
 * Blacksmith/shopkeep/host/tests/test_bs_recomp_plugin.c
 * Real dynamically-loaded (.dylib) Native Recomp Forge Tier-1 Subsystem Plugin.
 *
 * ZERO Vulkan, Wine, GDI, Win32, Objective-C, Metal, or legacy HAL/slot-broker headers.
 * Demonstrates the complete Option A Recomp-to-Blacksmith flow through Forge doorways:
 *   1. Export strictly ONE ABI symbol: bs_forge_plugin_get_abi_v1()
 *   2. Parameterize Profiler HUD via "host.window.v1" ("RECOMP->MTL4")
 *   3. Emit neutral VS+FS ("vs_recomp"/"fs_recomp") & submit libs via "forge.shader.v1"
 *   4. Assemble render PSO via "forge.pso.v1" and allocate textures via "forge.resource.v1"
 *   5. Encode fullscreen draw + Post-FX Tonemap via "forge.frame.v1", commit via
 *      "forge.display.v1", and wait via "forge.sync.v1"
 */
#include "bs_forge.h"
#include "bs_shopkeep_host.h"
#include "bs_bellows_mem_ops.h"
#include "bs_abi_guest_rpc.h"
#include "bs_abi_polish_types.h"
#include "bs_forge_audio_contract.h"
#include "bs_forge_config_contract.h"
#include "bs_forge_display_contract.h"
#include "bs_forge_frame_contract.h"
#include "bs_forge_pso_contract.h"
#include "bs_forge_resource_contract.h"
#include "bs_forge_shader_contract.h"
#include "bs_forge_sync_contract.h"
#include "bs_forge_temper_contract.h"

#include <stdio.h>
#include <string.h>

#define RECOMP_SUBSYS_ID    0x6101u
#define RECOMP_SERVICE_NAME "recomp.demo.v1"
#define RECOMP_TEX_W        64u
#define RECOMP_TEX_H        64u

typedef struct recomp_demo_service_v1 {
    uint32_t size;
    uint32_t abi_version;
    void    *ctx;
    int    (*render_frame)(void *ctx, uint64_t frame_n,
                           bs_tex_id *out_src_id, bs_tex_id *out_dst_id);
} recomp_demo_service_v1_t;

static const float kRecompOrangeRgba[4] = { 1.0f, 0.5f, 0.25f, 1.0f };

typedef struct recomp_ctx {
    const bs_forge_resource_service_v1_t *res;
    const bs_forge_shader_service_v1_t   *shader;
    const bs_forge_pso_service_v1_t      *pso;
    const bs_forge_frame_service_v1_t    *frame;
    const bs_forge_display_service_v1_t  *disp;
    const bs_forge_sync_service_v1_t     *sync;
    const bs_forge_audio_service_v1_t    *audio;
    const bs_forge_temper_service_v1_t   *temper;
    const bs_forge_config_service_v1_t   *config;
    bs_audio_stream_t                    *audio_stream;
    struct bs_core_cmd_enc               *enc;
    bs_tex_id                             src_tex;
    bs_tex_id                             dst_tex;
    bs_lib_id                             vs_lib;
    bs_lib_id                             fs_lib;
    bs_pso_id                             rpso;
    recomp_demo_service_v1_t              pub;
    bs_guest_rpc_service_v1_t             rpc_pub;
    int64_t                               rpc_accum;
    uint32_t                              rpc_batch_calls;
} recomp_ctx_t;

typedef struct recomp_rpc_xor_in {
    uint64_t src_ptr;
    uint64_t dst_ptr;
    uint32_t len;
    uint32_t key;
} recomp_rpc_xor_in_t;

static int recomp_rpc_call(void *ctx, uint32_t sub_op,
                           const void *in_buf, uint32_t in_len,
                           void *out_buf, uint32_t out_cap, uint32_t *out_len) {
    recomp_ctx_t *r = (recomp_ctx_t *)ctx;
    if (!r) return BS_FORGE_ERR_INVALID;
    if (out_len) *out_len = 0u;
    if (sub_op == 1u) {
        if (!in_buf || in_len < sizeof(int32_t)) return BS_FORGE_ERR_INVALID;
        int32_t delta = 0;
        (void)bs_mem_copy(NULL, &delta, sizeof(delta), in_buf, sizeof(delta));
        r->rpc_accum += (int64_t)delta;
        if (out_buf && out_cap >= sizeof(int64_t)) {
            (void)bs_mem_copy(NULL, out_buf, out_cap, &r->rpc_accum, sizeof(r->rpc_accum));
            if (out_len) *out_len = (uint32_t)sizeof(r->rpc_accum);
        }
        return BS_FORGE_OK;
    }
    if (sub_op == 2u) {
        if (!in_buf || in_len < sizeof(recomp_rpc_xor_in_t)) return BS_FORGE_ERR_INVALID;
        recomp_rpc_xor_in_t x;
        (void)bs_mem_copy(NULL, &x, sizeof(x), in_buf, sizeof(x));
        const uint8_t *src = (const uint8_t *)(uintptr_t)x.src_ptr;
        uint8_t       *dst = (uint8_t *)(uintptr_t)x.dst_ptr;
        if (!src || !dst || x.len > 4096u) return BS_FORGE_ERR_INVALID;
        for (uint32_t i = 0u; i < x.len; i++) dst[i] = (uint8_t)(src[i] ^ (uint8_t)x.key);
        if (out_buf && out_cap >= sizeof(uint32_t)) {
            (void)bs_mem_copy(NULL, out_buf, out_cap, &x.len, sizeof(x.len));
            if (out_len) *out_len = (uint32_t)sizeof(x.len);
        }
        return BS_FORGE_OK;
    }
    if (sub_op == 3u) {
        if (!out_buf || out_cap < sizeof(int64_t)) return BS_FORGE_ERR_INVALID;
        (void)bs_mem_copy(NULL, out_buf, out_cap, &r->rpc_accum, sizeof(r->rpc_accum));
        if (out_len) *out_len = (uint32_t)sizeof(r->rpc_accum);
        return BS_FORGE_OK;
    }
    return BS_FORGE_ERR_INVALID;
}

static int recomp_rpc_exec_batch(void *ctx, const uint8_t *stream, uint32_t byte_len) {
    recomp_ctx_t *r = (recomp_ctx_t *)ctx;
    if (!r || !stream || byte_len < sizeof(bs_guest_rpc_batch_hdr_t)) return BS_FORGE_ERR_INVALID;
    const uint8_t *p = stream;
    uint32_t off = 0u;
    r->rpc_batch_calls++;
    while (off + sizeof(bs_guest_rpc_batch_hdr_t) <= byte_len) {
        bs_guest_rpc_batch_hdr_t hdr;
        (void)bs_mem_copy(NULL, &hdr, sizeof(hdr), p + off, sizeof(hdr));
        off += (uint32_t)sizeof(hdr);
        if (hdr.payload_bytes > byte_len - off) return BS_FORGE_ERR_INVALID;
        int rc = recomp_rpc_call(r, hdr.sub_op, p + off, hdr.payload_bytes, NULL, 0u, NULL);
        if (rc != BS_FORGE_OK) return rc;
        uint32_t step = (hdr.payload_bytes + (BS_GUEST_RPC_BATCH_HDR_ALIGN - 1u)) &
                        ~(BS_GUEST_RPC_BATCH_HDR_ALIGN - 1u);
        if (step > byte_len - off) off = byte_len;
        else off += step;
    }
    return BS_FORGE_OK;
}

static int recomp_render_frame(void *ctx, uint64_t frame_n,
                               bs_tex_id *out_src_id, bs_tex_id *out_dst_id) {
    recomp_ctx_t *r = (recomp_ctx_t *)ctx;
    if (!r || !r->enc || !r->frame || !r->frame->anvil || !r->frame->vt || !r->disp || !r->sync) {
        return BS_FORGE_ERR_INVALID;
    }

    r->frame->vt->enc_begin(r->enc);
    bs_core_pass_desc_t pd;
    (void)bs_mem_zero(NULL, &pd, sizeof(pd));
    pd.load_action   = BS_CORE_LOAD_CLEAR;
    pd.store_action  = BS_CORE_STORE_STORE;
    pd.clear_rgba[3] = 1.0f;
    bs_anvil_pass_ids_t pids;
    (void)bs_mem_zero(NULL, &pids, sizeof(pids));
    pids.color_requested = 1u;
    pids.color_id        = r->src_tex;
    (void)r->frame->vt->emit_begin_pass(r->frame->anvil, r->enc, &pd, NULL, &pids);

    bs_core_viewport_scissor_t vs;
    (void)bs_mem_zero(NULL, &vs, sizeof(vs));
    vs.vp_w    = (float)RECOMP_TEX_W;
    vs.vp_h    = (float)RECOMP_TEX_H;
    vs.vp_zfar = 1.0f;
    vs.sc_w    = RECOMP_TEX_W;
    vs.sc_h    = RECOMP_TEX_H;
    r->frame->vt->enc_set_viewport_scissor(r->enc, &vs);

    bs_core_cmd_set_pso_ids_t sp;
    (void)bs_mem_zero(NULL, &sp, sizeof(sp));
    sp.pso_id = r->rpso;
    r->frame->vt->enc_set_pso(r->enc, &sp);

    bs_core_draw_t dr;
    (void)bs_mem_zero(NULL, &dr, sizeof(dr));
    dr.prim_type      = 3u; /* Triangle */
    dr.vertex_count   = 3u;
    dr.instance_count = 1u;
    r->frame->vt->enc_draw(r->enc, &dr);
    (void)r->frame->vt->emit_end_pass(r->frame->anvil, r->enc);

    if (r->frame->vt->emit_polish_postfx) {
        bs_anvil_polish_pfx_ids_t pfx_ids;
        (void)bs_mem_zero(NULL, &pfx_ids, sizeof(pfx_ids));
        pfx_ids.src_color_id = r->src_tex;
        pfx_ids.dst_color_id = r->dst_tex;
        bs_polish_pfx_frame_desc_t fdesc;
        (void)bs_mem_zero(NULL, &fdesc, sizeof(fdesc));
        fdesc.width              = RECOMP_TEX_W;
        fdesc.height             = RECOMP_TEX_H;
        fdesc.src_mtl_fmt        = BS_CORE_FMT_RGBA8_UNORM;
        fdesc.dst_mtl_fmt        = BS_CORE_FMT_RGBA8_UNORM;
        fdesc.input_color_space  = BS_POLISH_PFX_SPACE_LINEAR_HDR;
        fdesc.output_color_space = BS_POLISH_PFX_SPACE_SRGB_PERCEPTUAL;
        fdesc.frame_index        = (uint32_t)frame_n;
        (void)r->frame->vt->emit_polish_postfx(
            r->frame->anvil, r->enc, BS_POLISH_PFX_PHASE_COMBINED, &pfx_ids, &fdesc);
    }

    r->frame->vt->enc_end(r->enc);
    struct bs_core_cmd_enc *encs[1] = { r->enc };
    r->disp->vt->commit_encoders(r->disp->display, encs, 1u, frame_n);
    (void)bs_forge_sync_wait_frame_done(r->sync->sync, r->sync->vt, frame_n, 5000u);

    if (r->audio && r->audio->vt && r->audio_stream) {
        int16_t pcm16[32 * 2];
        float   out_f32[32 * 2];
        for (uint32_t i = 0u; i < 32u; i++) {
            pcm16[i * 2u + 0u] = 16384;
            pcm16[i * 2u + 1u] = -16384;
        }
        uint32_t wr = r->audio->vt->push_frames(r->audio_stream, pcm16, 32u);
        uint32_t rd = r->audio->vt->pull_f32(r->audio_stream, out_f32, 32u);
        if (wr != 32u || rd != 32u || out_f32[0] < 0.49f || out_f32[0] > 0.51f ||
            out_f32[1] > -0.49f || out_f32[1] < -0.51f) {
            return BS_FORGE_ERR_INVALID;
        }
    }

    if (out_src_id) *out_src_id = r->src_tex;
    if (out_dst_id) *out_dst_id = r->dst_tex;
    return BS_FORGE_OK;
}

static void recomp_shutdown(void *ctx);

static int recomp_build_shaders_and_tex(recomp_ctx_t *r) {
    uint8_t *vs_air = (uint8_t *)bs_mem_host_alloc(NULL, 65536u, 16u);
    uint8_t *fs_air = (uint8_t *)bs_mem_host_alloc(NULL, 65536u, 16u);
    if (!vs_air || !fs_air) {
        bs_mem_host_free(NULL, vs_air);
        bs_mem_host_free(NULL, fs_air);
        return BS_FORGE_ERR_NOMEM;
    }

    bs_smelter_mod_t *vmod = r->shader->vt->mod_create(r->shader->smelter);
    bs_smelter_mod_t *fmod = r->shader->vt->mod_create(r->shader->smelter);
    bs_smelter_artifact_t vart, fart;
    int vrc = (vmod && r->shader->vt->mod_add_fullscreen_vs(vmod, "vs_recomp", 0.25f) == BS_SMELTER_OK)
        ? r->shader->vt->mod_emit_metallib(r->shader->smelter, vmod, vs_air, 65536u, &vart)
        : BS_SMELTER_ERR_INVALID;
    int frc = (fmod && r->shader->vt->mod_add_const_color_fs(fmod, "fs_recomp", kRecompOrangeRgba) == BS_SMELTER_OK)
        ? r->shader->vt->mod_emit_metallib(r->shader->smelter, fmod, fs_air, 65536u, &fart)
        : BS_SMELTER_ERR_INVALID;
    r->shader->vt->mod_destroy(vmod);
    r->shader->vt->mod_destroy(fmod);
    if (vrc != BS_SMELTER_OK || frc != BS_SMELTER_OK || vart.byte_len == 0u || fart.byte_len == 0u) {
        bs_mem_host_free(NULL, vs_air);
        bs_mem_host_free(NULL, fs_air);
        return BS_FORGE_ERR_INVALID;
    }

    r->vs_lib = r->shader->vt->submit_lib(r->shader->shader, 1u, 0u, vs_air, vart.byte_len);
    r->fs_lib = r->shader->vt->submit_lib(r->shader->shader, 1u, 0u, fs_air, fart.byte_len);
    bs_mem_host_free(NULL, vs_air);
    bs_mem_host_free(NULL, fs_air);
    if (!BS_LIB_ID_IS_VALID(r->vs_lib) || !BS_LIB_ID_IS_VALID(r->fs_lib)) {
        return BS_FORGE_ERR_INVALID;
    }

    bs_core_pso_desc_t pso;
    (void)bs_mem_zero(NULL, &pso, sizeof(pso));
    pso.color_format     = BS_CORE_FMT_RGBA8_UNORM;
    pso.sample_count     = 1u;
    pso.color_write_mask = 0xFu;
    snprintf(pso.vs_entry, sizeof(pso.vs_entry), "vs_recomp");
    snprintf(pso.fs_entry, sizeof(pso.fs_entry), "fs_recomp");
    r->rpso = r->pso->vt->submit_pso(r->pso->shader, &pso, r->vs_lib, r->fs_lib, NULL, 0u, NULL, 0u);
    if (!BS_PSO_ID_IS_VALID(r->rpso)) return BS_FORGE_ERR_INVALID;
    r->pso->vt->flush_compiles(r->pso->shader);

    bs_core_texture_desc_t td;
    (void)bs_mem_zero(NULL, &td, sizeof(td));
    td.width        = RECOMP_TEX_W;
    td.height       = RECOMP_TEX_H;
    td.pixel_format = BS_CORE_FMT_RGBA8_UNORM;
    td.mip_levels   = 1u;
    td.sample_count = 1u;
    td.usage_flags  = 1u | 2u | 4u | 8u; /* Read | RenderTarget | Write | CPUShared */
    r->src_tex = r->res->vt->create_tex(r->res->res, &td);
    r->dst_tex = r->res->vt->create_tex(r->res->res, &td);
    if (!BS_TEX_ID_IS_VALID(r->src_tex) || !BS_TEX_ID_IS_VALID(r->dst_tex)) {
        return BS_FORGE_ERR_NOMEM;
    }
    return BS_FORGE_OK;
}

static int recomp_init(const bs_forge_services_v1_t *svc, void **out_ctx) {
    if (!svc || !out_ctx) return BS_FORGE_ERR_INVALID;

    recomp_ctx_t *r = (recomp_ctx_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*r));
    if (!r) return BS_FORGE_ERR_NOMEM;

    r->res    = bs_forge_lookup_resource_v1(svc);
    r->shader = bs_forge_lookup_shader_v1(svc);
    r->pso    = bs_forge_lookup_pso_v1(svc);
    r->frame  = bs_forge_lookup_frame_v1(svc);
    r->disp   = bs_forge_lookup_display_v1(svc);
    r->sync   = bs_forge_lookup_sync_v1(svc);
    r->audio  = bs_forge_lookup_audio_v1(svc);
    r->temper = bs_forge_lookup_temper_v1(svc);
    r->config = bs_forge_lookup_config_v1(svc);
    char cfg_disp[64];
    cfg_disp[0] = '\0';
    int cfg_ok = (r->config && r->config->paths && r->config->vt &&
                  r->config->vt->get_dir(r->config->ctx, BS_CONFIG_DIR_PATRONS)[0] != '\0' &&
                  r->config->vt->format_display(
                      r->config->ctx,
                      r->config->vt->get_dir(r->config->ctx, BS_CONFIG_DIR_LOGS),
                      cfg_disp, sizeof(cfg_disp)) == 0 &&
                  cfg_disp[0] != '\0');
    if (!r->res || !r->shader || !r->shader->smelter || !r->pso ||
        !r->frame || !r->frame->anvil || !r->frame->cmd || !r->frame->vt ||
        !r->disp || !r->sync || !r->audio || !r->audio->vt || !cfg_ok ||
        !r->temper || !r->temper->profile || !r->temper->vt ||
        !r->temper->vt->validate_tex_dims(r->temper->temper, BS_TEMPER_TEX_DIM_2D,
                                          RECOMP_TEX_W, RECOMP_TEX_H, 1u) ||
        r->temper->vt->clamp_buffer_bytes(r->temper->temper, 4096ull) != 4096ull) {
        recomp_shutdown(r);
        return BS_FORGE_ERR_NOENT;
    }

    bs_audio_stream_desc_t ad;
    (void)bs_mem_zero(NULL, &ad, sizeof(ad));
    ad.sample_rate = 48000u;
    ad.channels    = 2u;
    ad.fmt         = BS_AUDIO_FMT_S16;
    ad.ring_frames = 512u;
    ad.flags       = BS_AUDIO_FLAG_NULL_SINK;
    r->audio_stream = r->audio->vt->create_stream(&ad);
    if (!r->audio_stream) {
        recomp_shutdown(r);
        return BS_FORGE_ERR_NOMEM;
    }

    const bs_host_window_service_v1_t *ws = bs_host_lookup_window_v1(svc);
    if (ws && ws->set_hud_tags) ws->set_hud_tags(ws->ctx, "RECOMP->MTL4", "Native");

    r->enc = r->frame->vt->enc_create(r->frame->cmd, 0u);
    if (!r->enc) { recomp_shutdown(r); return BS_FORGE_ERR_NOMEM; }

    int brc = recomp_build_shaders_and_tex(r);
    if (brc != BS_FORGE_OK) { recomp_shutdown(r); return brc; }

    r->pub.size         = (uint32_t)sizeof(r->pub);
    r->pub.abi_version  = BS_FORGE_ABI_VERSION;
    r->pub.ctx          = r;
    r->pub.render_frame = recomp_render_frame;
    r->rpc_pub.size        = (uint32_t)sizeof(r->rpc_pub);
    r->rpc_pub.abi_version = BS_GUEST_RPC_ABI_V1;
    r->rpc_pub.ctx         = r;
    r->rpc_pub.call        = recomp_rpc_call;
    r->rpc_pub.exec_batch  = recomp_rpc_exec_batch;
    if (svc->register_capability) {
        bs_cap_desc_v1_t cap = {
            (uint32_t)sizeof(bs_cap_desc_v1_t), BS_CAP_DOMAIN_FEATURE,
            "feature.recomp_demo", "recomp.demo", BS_CAP_VERSION(1u, 0u, 0u),
            BS_CAP_PRIO_BUILTIN, BS_FORGE_ABI_VERSION, 0u, &r->pub
        };
        int crc = svc->register_capability(svc->host_ctx, svc->self_service_id, &cap);
        if (crc != BS_FORGE_OK) { recomp_shutdown(r); return crc; }
        bs_cap_desc_v1_t rpc_cap = {
            (uint32_t)sizeof(bs_cap_desc_v1_t), BS_CAP_DOMAIN_FEATURE,
            "guest.rpc.recomp_demo", "recomp.demo.rpc", BS_CAP_VERSION(1u, 0u, 0u),
            BS_CAP_PRIO_BUILTIN, BS_GUEST_RPC_ABI_V1, 0u, &r->rpc_pub
        };
        crc = svc->register_capability(svc->host_ctx, svc->self_service_id, &rpc_cap);
        if (crc != BS_FORGE_OK) { recomp_shutdown(r); return crc; }
    }
    *out_ctx = r;
    return BS_FORGE_OK;
}

static void recomp_shutdown(void *ctx) {
    recomp_ctx_t *r = (recomp_ctx_t *)ctx;
    if (!r) return;
    if (r->sync && r->sync->sync && r->sync->vt && r->sync->vt->wait_idle) {
        (void)r->sync->vt->wait_idle(r->sync->sync, 5000u);
    }
    if (r->enc && r->frame && r->frame->vt && r->frame->vt->enc_destroy) {
        r->frame->vt->enc_destroy(r->enc);
    }
    if (r->res && r->res->res && r->res->vt && r->res->vt->destroy_tex) {
        if (BS_TEX_ID_IS_VALID(r->src_tex)) r->res->vt->destroy_tex(r->res->res, r->src_tex, 0ull);
        if (BS_TEX_ID_IS_VALID(r->dst_tex)) r->res->vt->destroy_tex(r->res->res, r->dst_tex, 0ull);
    }
    if (r->pso && r->pso->shader && r->pso->vt && r->pso->vt->destroy_pso &&
        BS_PSO_ID_IS_VALID(r->rpso)) {
        r->pso->vt->destroy_pso(r->pso->shader, r->rpso, 0ull);
    }
    if (r->shader && r->shader->shader && r->shader->vt && r->shader->vt->destroy_lib) {
        if (BS_LIB_ID_IS_VALID(r->vs_lib)) r->shader->vt->destroy_lib(r->shader->shader, r->vs_lib, 0ull);
        if (BS_LIB_ID_IS_VALID(r->fs_lib)) r->shader->vt->destroy_lib(r->shader->shader, r->fs_lib, 0ull);
    }
    if (r->audio_stream && r->audio && r->audio->vt && r->audio->vt->destroy_stream) {
        r->audio->vt->destroy_stream(r->audio_stream);
        r->audio_stream = NULL;
    }
    bs_mem_host_free(NULL, r);
}

static void *recomp_query_service(void *ctx, const char *service_name) {
    recomp_ctx_t *r = (recomp_ctx_t *)ctx;
    if (!r || !service_name) return NULL;
    return (strcmp(service_name, RECOMP_SERVICE_NAME) == 0) ? &r->pub : NULL;
}

__attribute__((visibility("default")))
const bs_forge_services_contract_v1_t *bs_forge_plugin_get_abi_v1(void) {
    static const bs_forge_services_contract_v1_t kAbi = {
        (uint32_t)sizeof(bs_forge_services_contract_v1_t),
        BS_FORGE_ABI_VERSION,
        RECOMP_SUBSYS_ID,
        RECOMP_SERVICE_NAME,
        recomp_init,
        recomp_shutdown,
        NULL,
        NULL,
        recomp_query_service,
        BS_FORGE_PRIO_NORMAL,
        0u,
        "Test Recomp Plugin",
    };
    return &kAbi;
}
