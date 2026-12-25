/*
 * Blacksmith/shopkeep/host/src/bs_shopkeep_host_postfx.c
 * Shopkeep/Host-side BLACKSMITH_PFX_* environment configuration and F9 live
 * bypass toggle driving Core Lane 5 strictly via "forge.polish.v1".
 *
 * Pure C23 — ZERO raw getenv(), ZERO fopen()/fprintf(), ZERO mutable globals.
 */
#include "bs_shopkeep_host_postfx.h"

#include "bs_forge.h"
#include "bs_nibbler.h"
#include "bs_bellows_os.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static void host_pfx_env_tonemap(bs_mem_t *mem, bs_nibbler_t *nibbler,
                                 const bs_forge_polish_service_v1_t *ps, const char *raw) {
    uint32_t op = BS_POLISH_PFX_TONEMAP_ACES;
    if (raw && (strncmp(raw, "agx", 3u) == 0 || strncmp(raw, "AGX", 3u) == 0)) {
        op = BS_POLISH_PFX_TONEMAP_AGX;
    } else if (raw && strncmp(raw, "neutral", 7u) == 0) {
        op = BS_POLISH_PFX_TONEMAP_NEUTRAL;
    }
    float exp_v = 1.0f;
    const char *col = raw ? strchr(raw, ':') : NULL;
    if (col && col[1]) {
        float parsed = 0.0f;
        if (bs_forge_env_parse_f32_tuple(col + 1, &parsed, 1u) == 1u && parsed > 0.0f) {
            exp_v = parsed;
        }
    }
    bs_polish_pfx_stage_params_t p;
    (void)bs_mem_zero(mem, &p, sizeof(p));
    p.tonemap.op          = op;
    p.tonemap.exposure    = exp_v;
    p.tonemap.white_point = 4.0f;
    int rc = ps->vt->pfx_configure_stage(ps->polish, BS_POLISH_PFX_STAGE_TONEMAP, 1u, &p);
    if (rc != BS_CORE_OK) {
        bs_nibbler_fault(nibbler, "shopkeep.postfx", BS_NIB_LEVEL_WARN, "pfx_stage_cfg_fail",
                         __func__, BS_POLISH_PFX_STAGE_TONEMAP, 0u, BS_NIB_FMT_I32, "rc", rc);
        return;
    }
    bs_nibbler_fault(nibbler, "shopkeep.postfx", BS_NIB_LEVEL_INFO, "pfx_tonemap_on", __func__,
                     op, 0u, BS_NIB_FMT_U32, "exp_x100", (uint32_t)(exp_v * 100.0f));
}

static void host_pfx_env_lut(bs_mem_t *mem, bs_nibbler_t *nibbler,
                             const bs_forge_polish_service_v1_t *ps, const char *raw) {
    char path[512];
    float str_v = 1.0f;
    const char *col = raw ? strrchr(raw, ':') : NULL;
    if (col && col > raw + 2 && isdigit((unsigned char)col[1])) {
        size_t plen = (size_t)(col - raw);
        if (plen >= sizeof(path)) plen = sizeof(path) - 1u;
        (void)bs_mem_copy(mem, path, sizeof(path), raw, plen);
        path[plen] = '\0';
        (void)bs_forge_env_parse_f32_tuple(col + 1, &str_v, 1u);
    } else {
        snprintf(path, sizeof(path), "%s", raw ? raw : "");
    }
    bs_os_stat_t st;
    (void)bs_mem_zero(mem, &st, sizeof(st));
    if (bs_os_stat(path, &st) != 0 || st.is_dir || st.byte_size == 0ull ||
        st.byte_size > (16ull * 1024ull * 1024ull)) {
        bs_nibbler_fault(nibbler, "shopkeep.postfx", BS_NIB_LEVEL_WARN, "pfx_lut_open_fail",
                         __func__, 0u, 0u, BS_NIB_FMT_U32, "bytes", (uint32_t)st.byte_size);
        return;
    }
    if (!ps->vt->pfx_load_cube_lut_text) return;
    char *buf = (char *)bs_mem_host_alloc(mem, st.byte_size + 1ull, 16u);
    if (!buf) return;
    size_t got = bs_os_read_prefix(path, buf, (size_t)st.byte_size);
    if (got == (size_t)st.byte_size) {
        buf[got] = '\0';
        if (ps->vt->pfx_load_cube_lut_text(ps->polish, buf, (uint32_t)got, str_v) == BS_CORE_OK) {
            bs_nibbler_fault(nibbler, "shopkeep.postfx", BS_NIB_LEVEL_INFO, "pfx_lut_loaded",
                             __func__, (uint32_t)got, 0u, BS_NIB_FMT_U32, "str_x100",
                             (uint32_t)(str_v * 100.0f));
        }
    }
    bs_mem_host_free(mem, buf);
}

static void host_pfx_env_edr(bs_mem_t *mem, bs_nibbler_t *nibbler,
                             const bs_forge_polish_service_v1_t *ps, const char *raw) {
    float vals[2] = { 2.0f, 0.72f };
    (void)bs_forge_env_parse_f32_tuple(raw, vals, 2u);
    float h    = (vals[0] >= 1.05f) ? vals[0] : 2.0f;
    float knee = (vals[1] >= 0.2f && vals[1] <= 0.95f) ? vals[1] : 0.72f;
    uint32_t gamut = BS_POLISH_PFX_GAMUT_EXT_SRGB;
    const char *c1 = raw ? strchr(raw, ':') : NULL;
    const char *c2 = (c1 && c1[1]) ? strchr(c1 + 1, ':') : NULL;
    if (c2 && (c2[1] == 'p' || c2[1] == 'P')) gamut = BS_POLISH_PFX_GAMUT_DISPLAY_P3;
    bs_polish_pfx_stage_params_t p;
    (void)bs_mem_zero(mem, &p, sizeof(p));
    p.edr.edr_headroom     = h;
    p.edr.paper_white_nits = 200.0f;
    p.edr.boost_knee       = knee;
    p.edr.saturation       = 1.05f;
    p.edr.gamut_mode       = gamut;
    int rc = ps->vt->pfx_configure_stage(ps->polish, BS_POLISH_PFX_STAGE_SDR_EDR, 1u, &p);
    if (rc != BS_CORE_OK) {
        bs_nibbler_fault(nibbler, "shopkeep.postfx", BS_NIB_LEVEL_WARN, "pfx_stage_cfg_fail",
                         __func__, BS_POLISH_PFX_STAGE_SDR_EDR, 0u, BS_NIB_FMT_I32, "rc", rc);
        return;
    }
    bs_nibbler_fault(nibbler, "shopkeep.postfx", BS_NIB_LEVEL_INFO, "pfx_edr_on", __func__,
                     (uint32_t)(h * 100.0f), (uint32_t)(knee * 100.0f), BS_NIB_FMT_U32,
                     "gamut", gamut);
}

static void host_pfx_env_finish(bs_mem_t *mem, bs_nibbler_t *nibbler,
                                const bs_forge_polish_service_v1_t *ps, const char *raw) {
    float vals[3] = { 0.0f, 0.0f, 10.0f };
    (void)bs_forge_env_parse_f32_tuple(raw, vals, 3u);
    bs_polish_pfx_stage_params_t p;
    (void)bs_mem_zero(mem, &p, sizeof(p));
    p.finish.vignette_strength = vals[0];
    p.finish.vignette_radius   = 1.0f;
    p.finish.grain_strength    = vals[1];
    p.finish.dither_bits       = vals[2];
    int rc = ps->vt->pfx_configure_stage(ps->polish, BS_POLISH_PFX_STAGE_FINISH, 1u, &p);
    if (rc != BS_CORE_OK) {
        bs_nibbler_fault(nibbler, "shopkeep.postfx", BS_NIB_LEVEL_WARN, "pfx_stage_cfg_fail",
                         __func__, BS_POLISH_PFX_STAGE_FINISH, 0u, BS_NIB_FMT_I32, "rc", rc);
        return;
    }
    bs_nibbler_fault(nibbler, "shopkeep.postfx", BS_NIB_LEVEL_INFO, "pfx_finish_on", __func__,
                     (uint32_t)(vals[0] * 100.0f), (uint32_t)(vals[1] * 1000.0f), BS_NIB_FMT_U32,
                     "dither_bits", (uint32_t)vals[2]);
}

static void host_pfx_env_cas(bs_mem_t *mem, bs_nibbler_t *nibbler,
                             const bs_forge_polish_service_v1_t *ps, const char *raw) {
    float sh = 0.6f;
    (void)bs_forge_env_parse_f32_tuple(raw, &sh, 1u);
    if (sh <= 0.0f) sh = 0.6f;
    bs_polish_pfx_stage_params_t p;
    (void)bs_mem_zero(mem, &p, sizeof(p));
    p.cas.sharpness = sh;
    int rc = ps->vt->pfx_configure_stage(ps->polish, BS_POLISH_PFX_STAGE_CAS, 1u, &p);
    if (rc != BS_CORE_OK) {
        bs_nibbler_fault(nibbler, "shopkeep.postfx", BS_NIB_LEVEL_WARN, "pfx_stage_cfg_fail",
                         __func__, BS_POLISH_PFX_STAGE_CAS, 0u, BS_NIB_FMT_I32, "rc", rc);
        return;
    }
    uint32_t en = 1u;
    float eff_sh = sh;
    if (ps->vt->pfx_get_cas_state) {
        (void)ps->vt->pfx_get_cas_state(ps->polish, &en, &eff_sh);
    }
    bs_nibbler_fault(nibbler, "shopkeep.postfx", BS_NIB_LEVEL_INFO, "pfx_cas_on", __func__,
                     en, 0u, BS_NIB_FMT_U32, "sharp_x100", (uint32_t)(eff_sh * 100.0f));
}

static void host_pfx_env_bloom(bs_mem_t *mem, bs_nibbler_t *nibbler,
                               const bs_forge_polish_service_v1_t *ps, const char *raw) {
    float vals[3] = { 0.20f, 0.85f, 0.72f };
    (void)bs_forge_env_parse_f32_tuple(raw, vals, 3u);
    if (vals[0] <= 0.0f) vals[0] = 0.20f;
    bs_polish_pfx_stage_params_t p;
    (void)bs_mem_zero(mem, &p, sizeof(p));
    p.bloom.threshold = vals[1];
    p.bloom.soft_knee = 0.5f;
    p.bloom.intensity = vals[0];
    p.bloom.scatter   = vals[2];
    p.bloom.mip_count = 5u;
    int rc = ps->vt->pfx_configure_stage(ps->polish, BS_POLISH_PFX_STAGE_BLOOM, 1u, &p);
    if (rc != BS_CORE_OK) {
        bs_nibbler_fault(nibbler, "shopkeep.postfx", BS_NIB_LEVEL_WARN, "pfx_stage_cfg_fail",
                         __func__, BS_POLISH_PFX_STAGE_BLOOM, 0u, BS_NIB_FMT_I32, "rc", rc);
        return;
    }
    bs_nibbler_fault(nibbler, "shopkeep.postfx", BS_NIB_LEVEL_INFO, "pfx_bloom_on", __func__,
                     (uint32_t)(vals[0] * 100.0f), (uint32_t)(vals[1] * 100.0f), BS_NIB_FMT_U32,
                     "scatter_x100", (uint32_t)(vals[2] * 100.0f));
}

static void host_pfx_env_smaa(bs_mem_t *mem, bs_nibbler_t *nibbler,
                              const bs_forge_polish_service_v1_t *ps, const char *raw) {
    float thr = 0.10f;
    (void)bs_forge_env_parse_f32_tuple(raw, &thr, 1u);
    if (thr <= 0.0f || thr >= 0.99f) thr = 0.10f;
    bs_polish_pfx_stage_params_t p;
    (void)bs_mem_zero(mem, &p, sizeof(p));
    p.smaa.edge_threshold   = thr;
    p.smaa.max_search_steps = 16u;
    p.smaa.quality_preset   = 2u;
    int rc = ps->vt->pfx_configure_stage(ps->polish, BS_POLISH_PFX_STAGE_SMAA, 1u, &p);
    if (rc != BS_CORE_OK) {
        bs_nibbler_fault(nibbler, "shopkeep.postfx", BS_NIB_LEVEL_WARN, "pfx_stage_cfg_fail",
                         __func__, BS_POLISH_PFX_STAGE_SMAA, 0u, BS_NIB_FMT_I32, "rc", rc);
        return;
    }
    bs_nibbler_fault(nibbler, "shopkeep.postfx", BS_NIB_LEVEL_INFO, "pfx_smaa_on", __func__,
                     p.smaa.quality_preset, 0u, BS_NIB_FMT_U32, "thr_x100",
                     (uint32_t)(thr * 100.0f));
}

static void host_pfx_env_mblur(bs_mem_t *mem, bs_nibbler_t *nibbler,
                               const bs_forge_polish_service_v1_t *ps, const char *raw) {
    float vals[2] = { 0.5f, 24.0f };
    (void)bs_forge_env_parse_f32_tuple(raw, vals, 2u);
    if (vals[0] <= 0.0f) vals[0] = 0.5f;
    if (vals[1] < 4.0f)  vals[1] = 24.0f;
    bs_polish_pfx_stage_params_t p;
    (void)bs_mem_zero(mem, &p, sizeof(p));
    p.mblur.shutter_scale  = vals[0];
    p.mblur.max_radius_px  = vals[1];
    p.mblur.depth_soft_z   = 0.01f;
    p.mblur.sample_count   = 9u;
    p.mblur.depth_reversed = 0u;
    int rc = ps->vt->pfx_configure_stage(ps->polish, BS_POLISH_PFX_STAGE_MBLUR, 1u, &p);
    if (rc != BS_CORE_OK) {
        bs_nibbler_fault(nibbler, "shopkeep.postfx", BS_NIB_LEVEL_WARN, "pfx_stage_cfg_fail",
                         __func__, BS_POLISH_PFX_STAGE_MBLUR, 0u, BS_NIB_FMT_I32, "rc", rc);
        return;
    }
    bs_nibbler_fault(nibbler, "shopkeep.postfx", BS_NIB_LEVEL_INFO, "pfx_mblur_on", __func__,
                     (uint32_t)(vals[0] * 100.0f), 0u, BS_NIB_FMT_U32, "max_r_px",
                     (uint32_t)vals[1]);
}

typedef struct host_pfx_env_spec {
    const char *env_name;
    void (*apply)(bs_mem_t *mem, bs_nibbler_t *nibbler,
                  const bs_forge_polish_service_v1_t *ps, const char *raw);
} host_pfx_env_spec_t;

static const host_pfx_env_spec_t kHostPfxEnvSpecs[] = {
    { "BLACKSMITH_PFX_TONEMAP", host_pfx_env_tonemap },
    { "BLACKSMITH_PFX_LUT",     host_pfx_env_lut     },
    { "BLACKSMITH_PFX_EDR",     host_pfx_env_edr     },
    { "BLACKSMITH_PFX_FINISH",  host_pfx_env_finish  },
    { "BLACKSMITH_PFX_CAS",     host_pfx_env_cas     },
    { "BLACKSMITH_PFX_BLOOM",   host_pfx_env_bloom   },
    { "BLACKSMITH_PFX_SMAA",    host_pfx_env_smaa    },
    { "BLACKSMITH_PFX_MBLUR",   host_pfx_env_mblur   },
};

void bs_host_postfx_apply_env(bs_mem_t *mem, struct bs_nibbler *nibbler,
                              const bs_forge_polish_service_v1_t *ps) {
    if (!ps || !ps->polish || !ps->vt || !ps->vt->pfx_configure_stage) return;
    for (uint32_t i = 0u; i < (uint32_t)(sizeof(kHostPfxEnvSpecs) / sizeof(kHostPfxEnvSpecs[0])); i++) {
        if (bs_forge_env_bool(kHostPfxEnvSpecs[i].env_name, 0)) {
            kHostPfxEnvSpecs[i].apply(mem, nibbler, ps,
                                      bs_forge_env_path(kHostPfxEnvSpecs[i].env_name));
        }
    }
}

void bs_host_postfx_on_input(struct bs_nibbler *nibbler,
                             const bs_forge_polish_service_v1_t *ps,
                             const bs_input_event_t *ev) {
    if (!ps || !ps->polish || !ps->vt || !ps->vt->pfx_set_user_bypass ||
        !ps->vt->pfx_get_user_bypass || !ev) {
        return;
    }
    /* F9 (macOS virtual keycode 101 = 0x65), non-repeat keydown toggles live Post-FX A/B bypass */
    if (ev->event_type != BS_INPUT_EVENT_KEYDOWN || ev->code != 101u || ev->x != 0) return;
    uint32_t byp = ps->vt->pfx_get_user_bypass(ps->polish) ^ 1u;
    ps->vt->pfx_set_user_bypass(ps->polish, byp);
    if (!ps->vt->pfx_get_stats) return;
    bs_polish_pfx_stats_t st;
    (void)bs_mem_zero(NULL, &st, sizeof(st));
    ps->vt->pfx_get_stats(ps->polish, &st);
    if (st.active_stages > 0u || st.auto_bloom_pyramids > 0ull ||
        st.auto_reduce_pyramids > 0ull || st.auto_mblur_runs > 0ull) {
        bs_nibbler_fault(nibbler, "shopkeep.postfx", BS_NIB_LEVEL_INFO, "pfx_f9_toggle", __func__,
                         st.active_stages, st.wants_edr, BS_NIB_FMT_U32, "bypass", byp);
    }
}
