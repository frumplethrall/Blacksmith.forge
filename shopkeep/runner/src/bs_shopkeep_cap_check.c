/*
 * Blacksmith/shopkeep/runner/src/bs_shopkeep_cap_check.c
 * Pure-C23 pre-launch Patron capability & transitive-dependency checker.
 *
 * Reuses `bs_shopkeep_patron_manifest` (zero dlopen), `bs_shopkeep_policy`,
 * and `bs_shopkeep_pe_probe` bitmasks.
 * ZERO mutable globals (Gate A6a), ZERO raw libc mem/file primitives (Gate A21),
 * ZERO Apple frameworks / stdout / stderr (Gate A27).
 */
#include "bs_shopkeep_cap_check.h"

#include "bs_bellows_mem_ops.h"
#include "bs_shopkeep_patron_manifest.h"
#include "bs_shopkeep_pe_probe.h"

#include <stdio.h>
#include <string.h>

#define BS_CAP_SCAN_MAX_PATRONS 64u

typedef struct cap_api_entry {
    uint32_t    pe_bit;
    const char *api_label;
    const char *cap_name;
} cap_api_entry_t;

static const cap_api_entry_t kCapApiMap[7] = {
    { BS_PE_API_D3D8,   "DirectX 8",  "driver.d3d8"  },
    { BS_PE_API_D3D9,   "DirectX 9",  "driver.d3d9"  },
    { BS_PE_API_D3D10,  "DirectX 10", "driver.d3d10" },
    { BS_PE_API_D3D11,  "DirectX 11", "driver.d3d11" },
    { BS_PE_API_D3D12,  "DirectX 12", "driver.d3d12" },
    { BS_PE_API_DXGI,   "DXGI",       "driver.dxgi"  },
    { BS_PE_API_VULKAN, "Vulkan",     "driver.vk"    },
};

typedef struct cap_patron_rec {
    bs_patron_manifest_t mf;
    int                  disabled;
    uint32_t             rank;
} cap_patron_rec_t;

typedef struct cap_scan_ctx {
    cap_patron_rec_t           *recs;
    uint32_t                    count;
    const bs_shopkeep_policy_t *pol;
} cap_scan_ctx_t;

static void cap_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    if (n > 0u) (void)bs_mem_copy(NULL, dst, cap, src, n);
    dst[n] = '\0';
}

static void cap_append(char *dst, size_t cap, const char *s) {
    if (!dst || cap == 0u || !s || !s[0]) return;
    size_t cur = strlen(dst);
    if (cur + 1u >= cap) return;
    size_t add = strlen(s);
    if (cur + add >= cap) add = cap - 1u - cur;
    if (add > 0u) (void)bs_mem_copy(NULL, dst + cur, cap - cur, s, add);
    dst[cur + add] = '\0';
}

static void cap_append_csv_unique(char *dst, size_t cap, const char *item) {
    if (!dst || cap == 0u || !item || !item[0]) return;
    size_t ilen = strlen(item);
    const char *p = dst;
    while (*p) {
        const char *c = strchr(p, ',');
        size_t slen = c ? (size_t)(c - p) : strlen(p);
        if (slen == ilen && strncmp(p, item, ilen) == 0) return;
        if (!c) break;
        p = c + 1;
        while (*p == ' ') p++;
    }
    if (dst[0]) cap_append(dst, cap, ", ");
    cap_append(dst, cap, item);
}

static int cap_manifest_provides(const bs_patron_manifest_t *mf, const char *cap_name) {
    for (uint32_t i = 0u; i < mf->provides_count; i++) {
        if (strcasecmp(mf->provides[i], cap_name) == 0) return 1;
    }
    return 0;
}

static int cap_scan_cb(const bs_patron_manifest_t *mf, const char *entry_path, void *user_ctx) {
    (void)entry_path;
    cap_scan_ctx_t *ctx = (cap_scan_ctx_t *)user_ctx;
    if (!ctx || !mf || ctx->count >= BS_CAP_SCAN_MAX_PATRONS) return 1;
    cap_patron_rec_t *r = &ctx->recs[ctx->count++];
    (void)bs_mem_copy(NULL, &r->mf, sizeof(r->mf), mf, sizeof(*mf));
    r->disabled = ctx->pol ? bs_shopkeep_policy_is_disabled(ctx->pol, mf->stem) : 0;
    r->rank     = ctx->pol ? bs_shopkeep_policy_rank(ctx->pol, mf->stem) : UINT32_MAX;
    return 0;
}

static const cap_patron_rec_t *cap_find_provider(const cap_patron_rec_t *recs, uint32_t count,
                                                 const bs_shopkeep_policy_t *pol,
                                                 const char *cap_name, int want_disabled) {
    char pinned[BS_POLICY_NAME_MAX];
    if (pol && bs_shopkeep_policy_get_pin(pol, cap_name, pinned, sizeof(pinned))) {
        for (uint32_t i = 0u; i < count; i++) {
            if ((recs[i].disabled != 0) != (want_disabled != 0)) continue;
            if (strcmp(recs[i].mf.stem, pinned) == 0 && cap_manifest_provides(&recs[i].mf, cap_name)) {
                return &recs[i];
            }
        }
        return NULL;
    }
    const cap_patron_rec_t *best = NULL;
    for (uint32_t i = 0u; i < count; i++) {
        if ((recs[i].disabled != 0) != (want_disabled != 0)) continue;
        if (!cap_manifest_provides(&recs[i].mf, cap_name)) continue;
        if (!best || recs[i].rank < best->rank) best = &recs[i];
    }
    return best;
}

static void cap_record_gap(bs_cap_check_result_t *out, const char *api_label,
                           const char *capability, const char *via_patron,
                           const char *disabled_stem) {
    for (uint32_t i = 0u; i < out->gap_count; i++) {
        if (strcasecmp(out->gaps[i].capability, capability) == 0) {
            cap_append_csv_unique(out->gaps[i].api_label, sizeof(out->gaps[i].api_label), api_label);
            return;
        }
    }
    if (out->gap_count >= BS_CAP_CHECK_MAX_GAPS) return;
    bs_cap_gap_t *g = &out->gaps[out->gap_count++];
    cap_copy(g->api_label, sizeof(g->api_label), api_label);
    cap_copy(g->capability, sizeof(g->capability), capability);
    cap_copy(g->via_patron, sizeof(g->via_patron), via_patron);
    cap_copy(g->disabled_stem, sizeof(g->disabled_stem), disabled_stem);
    if (disabled_stem && disabled_stem[0]) out->disabled_count++;
    else                                   out->missing_count++;
}

static void cap_check_transitive_reqs(const cap_patron_rec_t *recs, uint32_t count,
                                      const bs_shopkeep_policy_t *pol,
                                      const cap_patron_rec_t *prov, const char *api_label,
                                      uint32_t depth, bs_cap_check_result_t *out) {
    if (!prov || depth >= 4u) return;
    for (uint32_t i = 0u; i < prov->mf.requires_count; i++) {
        const char *req_cap = prov->mf.requires[i];
        if (!req_cap[0]) continue;
        const cap_patron_rec_t *sub = cap_find_provider(recs, count, pol, req_cap, 0);
        if (sub) {
            cap_check_transitive_reqs(recs, count, pol, sub, api_label, depth + 1u, out);
        } else {
            const cap_patron_rec_t *dis = cap_find_provider(recs, count, pol, req_cap, 1);
            cap_record_gap(out, api_label, req_cap, prov->mf.stem, dis ? dis->mf.stem : "");
        }
    }
}

int bs_shopkeep_cap_check(uint32_t pe_api_mask, const char *patrons_dir,
                          const bs_shopkeep_policy_t *pol, bs_cap_check_result_t *out) {
    if (!out) return BS_CAP_CHECK_ERR_INVALID;
    (void)bs_mem_zero(NULL, out, sizeof(*out));

    cap_patron_rec_t *recs =
        (cap_patron_rec_t *)bs_mem_host_calloc(NULL, BS_CAP_SCAN_MAX_PATRONS, sizeof(*recs));
    if (!recs) return BS_CAP_CHECK_ERR_INVALID;

    cap_scan_ctx_t sctx = { recs, 0u, pol };
    if (patrons_dir && patrons_dir[0]) {
        (void)bs_shopkeep_patron_scan_dir(patrons_dir, cap_scan_cb, &sctx);
    }

    for (uint32_t i = 0u; i < sctx.count; i++) {
        if (recs[i].disabled) continue;
        if (strcmp(recs[i].mf.stem, "overlay") == 0 ||
            cap_manifest_provides(&recs[i].mf, "feature.overlay")) {
            out->overlay_installed = 1;
            break;
        }
    }

    for (size_t i = 0u; i < sizeof(kCapApiMap) / sizeof(kCapApiMap[0]); i++) {
        if ((pe_api_mask & kCapApiMap[i].pe_bit) == 0u) continue;
        out->required_count++;
        const cap_patron_rec_t *prov = cap_find_provider(recs, sctx.count, pol, kCapApiMap[i].cap_name, 0);
        if (prov) {
            cap_check_transitive_reqs(recs, sctx.count, pol, prov, kCapApiMap[i].api_label, 0u, out);
        } else {
            const cap_patron_rec_t *dis = cap_find_provider(recs, sctx.count, pol, kCapApiMap[i].cap_name, 1);
            cap_record_gap(out, kCapApiMap[i].api_label, kCapApiMap[i].cap_name,
                           "", dis ? dis->mf.stem : "");
        }
    }

    bs_mem_host_free(NULL, recs);
    return (out->missing_count > 0u || out->disabled_count > 0u)
               ? BS_CAP_CHECK_MISSING
               : BS_CAP_CHECK_OK;
}

void bs_shopkeep_cap_format_summary(const bs_cap_check_result_t *res,
                                    char *out_buf, size_t cap) {
    if (!out_buf || cap == 0u) return;
    out_buf[0] = '\0';
    if (!res || res->gap_count == 0u) return;

    char apis[128] = "";
    for (uint32_t i = 0u; i < res->gap_count; i++) {
        cap_append_csv_unique(apis, sizeof(apis), res->gaps[i].api_label);
    }
    char hdr[192];
    (void)snprintf(hdr, sizeof(hdr), "This is a %s game. ", apis[0] ? apis : "graphics");
    cap_append(out_buf, cap, hdr);

    for (uint32_t i = 0u; i < res->gap_count; i++) {
        const bs_cap_gap_t *g = &res->gaps[i];
        char seg[224];
        if (i > 0u) cap_append(out_buf, cap, "; ");
        if (g->disabled_stem[0] && g->via_patron[0]) {
            (void)snprintf(seg, sizeof(seg),
                           "Required capability '%s' (needed by %s) is disabled in patrons.conf (%s)",
                           g->capability, g->via_patron, g->disabled_stem);
        } else if (g->disabled_stem[0]) {
            (void)snprintf(seg, sizeof(seg),
                           "Required capability '%s' is disabled in patrons.conf (%s)",
                           g->capability, g->disabled_stem);
        } else if (g->via_patron[0]) {
            (void)snprintf(seg, sizeof(seg),
                           "Required capability '%s' (needed by %s) is missing",
                           g->capability, g->via_patron);
        } else {
            (void)snprintf(seg, sizeof(seg),
                           "Required capability '%s' is missing (no %s Patron installed)",
                           g->capability, g->api_label);
        }
        cap_append(out_buf, cap, seg);
    }
    cap_append(out_buf, cap, ".");
}

void bs_shopkeep_cap_format_csv(const bs_cap_check_result_t *res,
                                char *apis_buf, size_t apis_cap,
                                char *missing_buf, size_t missing_cap,
                                char *disabled_buf, size_t disabled_cap) {
    if (apis_buf && apis_cap > 0u) apis_buf[0] = '\0';
    if (missing_buf && missing_cap > 0u) missing_buf[0] = '\0';
    if (disabled_buf && disabled_cap > 0u) disabled_buf[0] = '\0';
    if (!res) return;

    for (uint32_t i = 0u; i < res->gap_count; i++) {
        const bs_cap_gap_t *g = &res->gaps[i];
        cap_append_csv_unique(apis_buf, apis_cap, g->api_label);
        char item[160];
        if (g->disabled_stem[0]) {
            if (g->via_patron[0]) {
                (void)snprintf(item, sizeof(item), "%s (%s; needed by %s)",
                               g->capability, g->disabled_stem, g->via_patron);
            } else {
                (void)snprintf(item, sizeof(item), "%s (%s)", g->capability, g->disabled_stem);
            }
            cap_append_csv_unique(disabled_buf, disabled_cap, item);
        } else {
            if (g->via_patron[0]) {
                (void)snprintf(item, sizeof(item), "%s (needed by %s)", g->capability, g->via_patron);
            } else {
                (void)snprintf(item, sizeof(item), "%s", g->capability);
            }
            cap_append_csv_unique(missing_buf, missing_cap, item);
        }
    }
}
