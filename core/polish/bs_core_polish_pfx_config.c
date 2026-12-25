/*
 * Blacksmith/core/polish/bs_core_polish_pfx_config.c
 * Layer 2c (Core Lane 5): Pure-C23 table-driven built-in Post-FX stage config,
 * Adobe .cube 3D LUT text parser, multi-owner CAS arbitration, and user bypass.
 *
 * ZERO ObjC, ZERO Metal headers, ZERO env/stdio/file I/O (F-OS clean),
 * ZERO raw libc mem, ZERO switches > 6 cases (table-driven defaults).
 */
#include "bs_core_polish_pfx_internal.h"

#include <stdlib.h>
#include <string.h>

typedef struct pfx_builtin_meta {
    uint32_t                     kind;
    uint32_t                     priority;
    uint32_t                     idx;
    bs_polish_pfx_stage_params_t def_params;
} pfx_builtin_meta_t;

static constexpr pfx_builtin_meta_t kPfxBuiltins[PFX_BUILTIN_COUNT] = {
    { BS_POLISH_PFX_STAGE_TONEMAP, 10u, 0u,
      { .tonemap = { BS_POLISH_PFX_TONEMAP_ACES, 1.0f, 4.0f } } },
    { BS_POLISH_PFX_STAGE_LUT3D,   20u, 1u,
      { .lut3d   = { 0u, 1.0f } } },
    { BS_POLISH_PFX_STAGE_SDR_EDR, 30u, 2u,
      { .edr     = { 1.0f, 200.0f, 0.75f, 1.0f, BS_POLISH_PFX_GAMUT_EXT_SRGB } } },
    { BS_POLISH_PFX_STAGE_FINISH,  40u, 3u,
      { .finish  = { 0.0f, 1.0f, 0.0f, 0.0f } } },
    { BS_POLISH_PFX_STAGE_CAS,     10u, 4u,
      { .cas     = { 0.5f } } },
    { BS_POLISH_PFX_STAGE_BLOOM,   10u, 5u,
      { .bloom   = { 1.0f, 0.5f, 0.15f, 0.7f, 5u } } },
    { BS_POLISH_PFX_STAGE_SMAA,    10u, 6u,
      { .smaa    = { 0.10f, 16u, 2u } } },
    { BS_POLISH_PFX_STAGE_MBLUR,   10u, 7u,
      { .mblur   = { 0.5f, 24.0f, 0.01f, 9u, 0u } } },
};

static const pfx_builtin_meta_t *pfx_find_builtin(uint32_t kind) {
    for (uint32_t i = 0u; i < PFX_BUILTIN_COUNT; i++) {
        if (kPfxBuiltins[i].kind == kind) return &kPfxBuiltins[i];
    }
    return NULL;
}

static float pfx_clamp_unit_f(float v) {
    if (!(v >= 0.0f)) return 0.0f;
    return (v > 1.0f) ? 1.0f : v;
}

static void pfx_clamp_params(uint32_t kind, bs_polish_pfx_stage_params_t *p) {
    switch (kind) {
        case BS_POLISH_PFX_STAGE_CAS:
            p->cas.sharpness = pfx_clamp_unit_f(p->cas.sharpness);
            break;
        case BS_POLISH_PFX_STAGE_BLOOM:
            if (p->bloom.mip_count < 2u) p->bloom.mip_count = 2u;
            if (p->bloom.mip_count > 5u) p->bloom.mip_count = 5u;
            break;
        case BS_POLISH_PFX_STAGE_SMAA:
            if (p->smaa.max_search_steps < 4u)  p->smaa.max_search_steps = 4u;
            if (p->smaa.max_search_steps > 32u) p->smaa.max_search_steps = 32u;
            break;
        case BS_POLISH_PFX_STAGE_MBLUR:
            if (p->mblur.sample_count < 5u)  p->mblur.sample_count = 5u;
            if (p->mblur.sample_count > 15u) p->mblur.sample_count = 15u;
            if ((p->mblur.sample_count & 1u) == 0u) p->mblur.sample_count++;
            p->mblur.depth_reversed = p->mblur.depth_reversed ? 1u : 0u;
            break;
        default:
            break;
    }
}

static int pfx_ensure_builtin_locked(core_polish_pfx_t *pfx, uint32_t kind,
                                     uint32_t **out_stage_id_ptr) {
    const pfx_builtin_meta_t *meta = pfx_find_builtin(kind);
    if (!meta) return BS_CORE_ERR_INVALID;
    uint32_t *slot = &pfx->builtin_stages[meta->idx];
    if (*slot == 0u) {
        bs_polish_pfx_stage_desc_t fd;
        (void)bs_mem_zero(NULL, &fd, sizeof(fd));
        fd.kind         = kind;
        fd.priority     = meta->priority;
        fd.enabled      = 0u;
        fd.owner_subsys = 0u;
        fd.params       = meta->def_params;
        int rc = core_polish_pfx_register_stage_locked(pfx, &fd, slot);
        if (rc != BS_CORE_OK) return rc;
    }
    *out_stage_id_ptr = slot;
    return BS_CORE_OK;
}

static int pfx_resolve_cas_locked(core_polish_pfx_t *pfx) {
    uint32_t eff_en = 0u;
    float    eff_sh = 0.0f;
    if (pfx->cas_user_enabled) {
        eff_en = 1u;
        eff_sh = pfx->cas_user_sharpness;
    } else {
        uint32_t best_seq = 0u;
        for (uint32_t i = 0u; i < PFX_MAX_CAS_OWNERS; i++) {
            const pfx_cas_owner_slot_t *o = &pfx->cas_owners[i];
            if (o->owner_subsys != 0u && o->enabled && o->sharpness > 0.0f &&
                (eff_en == 0u || o->seq >= best_seq)) {
                eff_en   = 1u;
                eff_sh   = o->sharpness;
                best_seq = o->seq;
            }
        }
    }
    uint32_t cas_slot = pfx->builtin_stages[4];
    if (eff_en == 0u && cas_slot == 0u) {
        pfx->cas_enabled = 0u;
        return BS_CORE_OK;
    }
    if (cas_slot != 0u && pfx->cas_enabled == eff_en &&
        (!eff_en || pfx->cas_sharpness == eff_sh)) {
        return BS_CORE_OK;
    }
    uint32_t *slot = NULL;
    int rc = pfx_ensure_builtin_locked(pfx, BS_POLISH_PFX_STAGE_CAS, &slot);
    if (rc != BS_CORE_OK) return rc;
    int r1 = BS_CORE_OK;
    if (eff_en) {
        bs_polish_pfx_stage_params_t fp;
        (void)bs_mem_zero(NULL, &fp, sizeof(fp));
        fp.cas.sharpness = eff_sh;
        r1 = core_polish_pfx_update_stage_params_locked(pfx, *slot, &fp);
    }
    int r2 = core_polish_pfx_set_stage_enabled_locked(pfx, *slot, eff_en);
    if (r1 == BS_CORE_OK && r2 == BS_CORE_OK) {
        pfx->cas_enabled = eff_en;
        if (eff_en) pfx->cas_sharpness = eff_sh;
        return BS_CORE_OK;
    }
    return (r1 != BS_CORE_OK) ? r1 : r2;
}

int core_polish_pfx_configure_stage(core_polish_pfx_t *pfx, uint32_t kind, uint32_t enabled,
                                    const bs_polish_pfx_stage_params_t *params) {
    if (!pfx) return BS_CORE_ERR_INVALID;
    bs_lock_lock(&pfx->lock);
    if (kind == BS_POLISH_PFX_STAGE_CAS) {
        if (params) {
            bs_polish_pfx_stage_params_t clamped = *params;
            pfx_clamp_params(kind, &clamped);
            pfx->cas_user_sharpness = clamped.cas.sharpness;
        }
        pfx->cas_user_enabled = enabled ? 1u : 0u;
        int rc = pfx_resolve_cas_locked(pfx);
        bs_lock_unlock(&pfx->lock);
        return rc;
    }
    uint32_t *slot = NULL;
    int rc = pfx_ensure_builtin_locked(pfx, kind, &slot);
    if (rc != BS_CORE_OK) {
        bs_lock_unlock(&pfx->lock);
        return rc;
    }
    int r1 = BS_CORE_OK;
    if (params) {
        bs_polish_pfx_stage_params_t clamped = *params;
        pfx_clamp_params(kind, &clamped);
        if (kind == BS_POLISH_PFX_STAGE_LUT3D) pfx->cfg_lut_strength = clamped.lut3d.strength;
        r1 = core_polish_pfx_update_stage_params_locked(pfx, *slot, &clamped);
    }
    int r2 = core_polish_pfx_set_stage_enabled_locked(pfx, *slot, enabled ? 1u : 0u);
    bs_lock_unlock(&pfx->lock);
    return (r1 != BS_CORE_OK) ? r1 : r2;
}

static int pfx_cube_kw_match(const char *p, size_t len, const char *kw, size_t klen) {
    return (len >= klen && strncmp(p, kw, klen) == 0 &&
            (len == klen || p[klen] == ' ' || p[klen] == '\t'));
}

static int pfx_is_cube_meta_line(const char *p, size_t len) {
    return pfx_cube_kw_match(p, len, "TITLE", 5u) ||
           pfx_cube_kw_match(p, len, "DOMAIN_MIN", 10u) ||
           pfx_cube_kw_match(p, len, "DOMAIN_MAX", 10u);
}

static int pfx_parse_ascii_u32(const char *p, const char *end, uint32_t *out_v) {
    while (p < end && (*p == ' ' || *p == '\t')) p++;
    if (p >= end || *p < '0' || *p > '9') return 0;
    uint64_t val = 0ull;
    while (p < end && *p >= '0' && *p <= '9') {
        val = val * 10ull + (uint64_t)(*p - '0');
        if (val > 0xFFFFFFFFull) return 0;
        p++;
    }
    while (p < end && (*p == ' ' || *p == '\t')) p++;
    if (p < end && *p != '#') return 0;
    *out_v = (uint32_t)val;
    return 1;
}

static int pfx_parse_ascii_f32(const char *p, const char *end, const char **out_next, float *out_v) {
    while (p < end && (*p == ' ' || *p == '\t')) p++;
    if (p >= end) return 0;
    double sign = 1.0;
    if (*p == '-') { sign = -1.0; p++; }
    else if (*p == '+') { p++; }
    double acc = 0.0;
    int digits = 0;
    while (p < end && *p >= '0' && *p <= '9') {
        acc = acc * 10.0 + (double)(*p - '0');
        digits = 1;
        p++;
    }
    if (p < end && *p == '.') {
        p++;
        double frac = 0.1;
        while (p < end && *p >= '0' && *p <= '9') {
            acc += (double)(*p - '0') * frac;
            frac *= 0.1;
            digits = 1;
            p++;
        }
    }
    if (!digits) return 0;
    if (p < end && (*p == 'e' || *p == 'E')) {
        p++;
        int esign = 1, edigits = 0, exp_v = 0;
        if (p < end && *p == '-') { esign = -1; p++; }
        else if (p < end && *p == '+') { p++; }
        while (p < end && *p >= '0' && *p <= '9') {
            if (exp_v < 1000) exp_v = exp_v * 10 + (*p - '0');
            edigits = 1;
            p++;
        }
        if (!edigits) return 0;
        double p10 = 1.0;
        for (int i = 0; i < exp_v && i < 64; i++) p10 *= 10.0;
        if (exp_v >= 64) acc = (esign > 0) ? 1e30 : 0.0;
        else             acc = (esign > 0) ? (acc * p10) : (acc / p10);
    }
    if (p < end && *p != ' ' && *p != '\t' && *p != '#') return 0;
    float fv = (float)(sign * acc);
    if (!(fv == fv)) return 0;
    *out_next = p;
    *out_v    = fv;
    return 1;
}

static int pfx_parse_cube_rgb_line(const char *p, size_t len, float out_rgb[3]) {
    const char *end = p + len;
    const char *cur = p;
    for (uint32_t i = 0u; i < 3u; i++) {
        if (!pfx_parse_ascii_f32(cur, end, &cur, &out_rgb[i])) return 0;
    }
    while (cur < end && (*cur == ' ' || *cur == '\t')) cur++;
    return (cur == end || *cur == '#') ? 1 : 0;
}

static int pfx_parse_cube_lut(const char *text, uint32_t byte_len,
                              uint32_t *out_dim, float **out_rgb) {
    if (!text || byte_len == 0u || !out_dim || !out_rgb) return BS_CORE_ERR_INVALID;
    *out_dim = 0u;
    *out_rgb = NULL;
    uint32_t dim = 0u;
    float *rgb = NULL;
    uint64_t expected = 0ull, count = 0ull;

    const char *cur = text;
    const char *end = text + byte_len;
    while (cur < end) {
        const char *nl = cur;
        while (nl < end && *nl != '\n' && *nl != '\r') nl++;
        const char *p = cur;
        while (p < nl && (*p == ' ' || *p == '\t')) p++;
        if (p < nl && *p != '#') {
            size_t len = (size_t)(nl - p);
            if (pfx_cube_kw_match(p, len, "LUT_3D_SIZE", 11u)) {
                uint32_t d = 0u;
                if (len <= 11u || !pfx_parse_ascii_u32(p + 11u, nl, &d) || d < 2u || d > 65u) {
                    bs_mem_host_free(NULL, rgb);
                    return BS_CORE_ERR_INVALID;
                }
                dim = d;
                expected = (uint64_t)dim * (uint64_t)dim * (uint64_t)dim;
                bs_mem_host_free(NULL, rgb);
                rgb = (float *)bs_mem_host_alloc(NULL, expected * 3ull * sizeof(float), 16u);
                if (!rgb) return BS_CORE_ERR_DEVICE;
                count = 0ull;
            } else if (pfx_cube_kw_match(p, len, "LUT_1D_SIZE", 11u)) {
                bs_mem_host_free(NULL, rgb);
                return BS_CORE_ERR_INVALID;
            } else if (!pfx_is_cube_meta_line(p, len)) {
                if (!rgb || count >= expected || !pfx_parse_cube_rgb_line(p, len, &rgb[count * 3ull])) {
                    bs_mem_host_free(NULL, rgb);
                    return BS_CORE_ERR_INVALID;
                }
                count++;
            }
        }
        cur = nl;
        while (cur < end && (*cur == '\n' || *cur == '\r')) cur++;
    }
    if (dim < 2u || !rgb || count != expected) {
        bs_mem_host_free(NULL, rgb);
        return BS_CORE_ERR_INVALID;
    }
    *out_dim = dim;
    *out_rgb = rgb;
    return BS_CORE_OK;
}

int core_polish_pfx_load_cube_lut_text(core_polish_pfx_t *pfx, const char *cube_text,
                                       uint32_t byte_len, float strength) {
    if (!pfx) return BS_CORE_ERR_INVALID;
    uint32_t dim = 0u;
    float *rgb = NULL;
    int prc = pfx_parse_cube_lut(cube_text, byte_len, &dim, &rgb);
    if (prc != BS_CORE_OK) return prc;

    bs_lock_lock(&pfx->lock);
    uint32_t *slot = NULL;
    int erc = pfx_ensure_builtin_locked(pfx, BS_POLISH_PFX_STAGE_LUT3D, &slot);
    if (erc != BS_CORE_OK) {
        bs_mem_host_free(NULL, rgb);
        bs_lock_unlock(&pfx->lock);
        return erc;
    }
    uint32_t new_lut = 0u;
    int urc = core_polish_pfx_upload_lut3d_locked(pfx, dim, rgb, 0u, &new_lut);
    bs_mem_host_free(NULL, rgb);
    if (urc != BS_CORE_OK) {
        bs_lock_unlock(&pfx->lock);
        return urc;
    }
    if (pfx->cfg_lut_id != 0u) {
        (void)core_polish_pfx_destroy_lut3d_locked(pfx, pfx->cfg_lut_id,
                                                   core_polish_pfx_next_retire_serial(pfx));
    }
    pfx->cfg_lut_id       = new_lut;
    pfx->cfg_lut_strength = strength;

    bs_polish_pfx_stage_params_t fp;
    (void)bs_mem_zero(NULL, &fp, sizeof(fp));
    fp.lut3d.lut_id   = new_lut;
    fp.lut3d.strength = strength;
    int r1 = core_polish_pfx_update_stage_params_locked(pfx, *slot, &fp);
    int r2 = core_polish_pfx_set_stage_enabled_locked(pfx, *slot, 1u);
    bs_lock_unlock(&pfx->lock);
    return (r1 == BS_CORE_OK && r2 == BS_CORE_OK) ? BS_CORE_OK : BS_CORE_ERR_INVALID;
}

int core_polish_pfx_set_lut_enabled(core_polish_pfx_t *pfx, uint32_t enabled, float strength) {
    if (!pfx) return BS_CORE_ERR_INVALID;
    bs_lock_lock(&pfx->lock);
    uint32_t *slot = NULL;
    int erc = pfx_ensure_builtin_locked(pfx, BS_POLISH_PFX_STAGE_LUT3D, &slot);
    if (erc != BS_CORE_OK) {
        bs_lock_unlock(&pfx->lock);
        return erc;
    }
    pfx->cfg_lut_strength = strength;
    bs_polish_pfx_stage_params_t fp;
    (void)bs_mem_zero(NULL, &fp, sizeof(fp));
    fp.lut3d.lut_id   = pfx->cfg_lut_id;
    fp.lut3d.strength = strength;
    int r1 = core_polish_pfx_update_stage_params_locked(pfx, *slot, &fp);
    int r2 = core_polish_pfx_set_stage_enabled_locked(pfx, *slot,
                                                      (enabled && pfx->cfg_lut_id != 0u) ? 1u : 0u);
    bs_lock_unlock(&pfx->lock);
    return (r1 == BS_CORE_OK && r2 == BS_CORE_OK) ? BS_CORE_OK : BS_CORE_ERR_INVALID;
}

int core_polish_pfx_get_cas_state(core_polish_pfx_t *pfx, uint32_t *out_enabled,
                                  float *out_sharpness) {
    if (!pfx) return BS_CORE_ERR_INVALID;
    bs_lock_lock(&pfx->lock);
    if (out_enabled)   *out_enabled   = pfx->cas_enabled;
    if (out_sharpness) *out_sharpness = pfx->cas_sharpness;
    bs_lock_unlock(&pfx->lock);
    return BS_CORE_OK;
}

int core_polish_pfx_set_owner_cas(core_polish_pfx_t *pfx, uint32_t owner_subsys_id,
                                  uint32_t enabled, float sharpness) {
    if (!pfx || owner_subsys_id == 0u) return BS_CORE_ERR_INVALID;
    sharpness = pfx_clamp_unit_f(sharpness);
    uint32_t want_en = (enabled && sharpness > 0.0f) ? 1u : 0u;

    bs_lock_lock(&pfx->lock);
    int idx = -1, free_idx = -1;
    for (uint32_t i = 0u; i < PFX_MAX_CAS_OWNERS; i++) {
        if (pfx->cas_owners[i].owner_subsys == owner_subsys_id) { idx = (int)i; break; }
        if (free_idx < 0 && pfx->cas_owners[i].owner_subsys == 0u) free_idx = (int)i;
    }
    if (idx < 0) {
        if (!want_en) { bs_lock_unlock(&pfx->lock); return BS_CORE_OK; }
        if (free_idx < 0) { bs_lock_unlock(&pfx->lock); return BS_CORE_ERR_INVALID; }
        idx = free_idx;
    }
    pfx_cas_owner_slot_t *o = &pfx->cas_owners[idx];
    if (want_en) {
        o->owner_subsys = owner_subsys_id;
        o->enabled      = 1u;
        o->sharpness    = sharpness;
        o->seq          = ++pfx->cas_owner_seq;
    } else {
        (void)bs_mem_zero(NULL, o, sizeof(*o));
    }
    int rc = pfx_resolve_cas_locked(pfx);
    bs_lock_unlock(&pfx->lock);
    return rc;
}

void core_polish_pfx_set_user_bypass(core_polish_pfx_t *pfx, uint32_t bypassed) {
    if (!pfx) return;
    bs_lock_lock(&pfx->lock);
    pfx->user_bypassed = bypassed ? 1u : 0u;
    bs_lock_unlock(&pfx->lock);
}

uint32_t core_polish_pfx_get_user_bypass(core_polish_pfx_t *pfx) {
    if (!pfx) return 0u;
    bs_lock_lock(&pfx->lock);
    uint32_t v = pfx->user_bypassed;
    bs_lock_unlock(&pfx->lock);
    return v;
}
