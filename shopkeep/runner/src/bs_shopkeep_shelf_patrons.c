/*
 * Blacksmith/shopkeep/runner/src/bs_shopkeep_shelf_patrons.c
 * Unified dynamic `.patron` Wine DLL planner: collects enabled `.patron` Wine
 * manifests once, evaluates `wine_gate`/`wine_if_present`, arbitrates `wine_cap_dll`
 * via `patrons.conf` pins & dynamic rank across installed Patrons, enforces per-arch
 * `wine_requires_staged`, resolves `wine_dll_alias`/`wine_cert`, and runs `wine_aux_dll`
 * against the shared Patron+Shelf `won_caps` table.
 *
 * ZERO dlopen, ZERO mutable globals (Gate A6a), ZERO raw libc mem/file (Gate A21),
 * ZERO Forge/Core/OS dependencies outside Bellows (Gate A27), all fns <= 80L (Gate A23).
 */
#include "bs_shopkeep_shelf_internal.h"

#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"
#include "bs_shopkeep_patron_manifest.h"

#include <stdio.h>
#include <string.h>

#define BS_SHELF_PATRON_MAX_ITEMS  64u
#define BS_SHELF_PATRON_MAX_CLAIMS 24u

typedef struct patron_wine_item {
    char                  stem[32];
    char                  entry_path[512];
    uint32_t              claim_count;
    char                  claims[BS_SHELF_PATRON_MAX_CLAIMS][BS_PATRON_MANIFEST_CAP_MAX];
    int                   has_wine;
    bs_patron_wine_spec_t wine;
} patron_wine_item_t;

struct bs_shelf_patron_set {
    uint32_t            count;
    uint32_t            cap;
    patron_wine_item_t *items;
};

static void add_claim_unique(patron_wine_item_t *it, const char *cap) {
    if (!cap || !cap[0] || it->claim_count >= BS_SHELF_PATRON_MAX_CLAIMS) return;
    for (uint32_t i = 0u; i < it->claim_count; i++) {
        if (strcasecmp(it->claims[i], cap) == 0) return;
    }
    bs_shelf_str_copy(it->claims[it->claim_count++], BS_PATRON_MANIFEST_CAP_MAX, cap);
}

static int item_claims_cap(const patron_wine_item_t *it, const char *cap) {
    for (uint32_t i = 0u; i < it->claim_count; i++) {
        if (strcasecmp(it->claims[i], cap) == 0) return 1;
    }
    return 0;
}

static int patron_gate_ok(const char *gate, const bs_shelf_plan_t *plan) {
    if (!gate || !gate[0]) return 1;
    if (strcmp(gate, "dlss") == 0) return plan->dlss_active ? 1 : 0;
    return 0;
}

static int patron_if_present_ok(const char *install_path, const char *if_present) {
    if (!if_present || !if_present[0]) return 1;
    if (!install_path || !install_path[0]) return 0;
    const char *p = if_present;
    while (p && *p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        char tok[BS_PATRON_WINE_NAME_MAX], full[512];
        bs_shelf_trim_slice(p, len, tok, sizeof(tok));
        if (tok[0] && bs_shelf_join_path(full, sizeof(full), install_path, tok) == 0 &&
            bs_os_path_exists(full)) {
            return 1;
        }
        p = comma ? (comma + 1) : NULL;
    }
    return 0;
}

static int patron_spec_has_payload(const bs_patron_wine_spec_t *ws) {
    return (ws->dll_count > 0u || ws->cap_dll_count > 0u ||
            ws->aux_dll_count > 0u || ws->alias_count > 0u ||
            ws->cert_file[0] != '\0') ? 1 : 0;
}

static int ensure_item_cap(bs_shelf_patron_set_t *ps) {
    if (ps->count >= BS_SHELF_PATRON_MAX_ITEMS) return 0;
    if (ps->count < ps->cap) return 1;
    uint32_t next_cap = (ps->cap == 0u) ? 8u : (ps->cap * 2u);
    if (next_cap > BS_SHELF_PATRON_MAX_ITEMS) next_cap = BS_SHELF_PATRON_MAX_ITEMS;
    patron_wine_item_t *arr = (patron_wine_item_t *)bs_mem_host_realloc(
        NULL, ps->items, (size_t)next_cap * sizeof(*arr), 16u);
    if (!arr) return 0;
    (void)bs_mem_zero(NULL, arr + ps->cap, (size_t)(next_cap - ps->cap) * sizeof(*arr));
    ps->items = arr;
    ps->cap   = next_cap;
    return 1;
}

typedef struct patron_collect_ctx {
    const bs_shelf_plan_req_t *req;
    const bs_shelf_plan_t     *plan;
    bs_shelf_patron_set_t     *ps;
} patron_collect_ctx_t;

static int collect_patron_cb(const bs_patron_manifest_t *m, const char *entry_path, void *user_ctx) {
    patron_collect_ctx_t *ctx = (patron_collect_ctx_t *)user_ctx;
    if (!ctx || !m || !entry_path || !m->stem[0]) return 0;
    if (ctx->req->policy && bs_shopkeep_policy_is_disabled(ctx->req->policy, m->stem)) return 0;
    if (strcmp(m->stem, "dxvk") == 0 && ctx->req->no_dxvk) return 0;
    if (strcmp(m->stem, "vkd3d") == 0 && ctx->req->no_vkd3d) return 0;
    if (!ensure_item_cap(ctx->ps)) return 0;

    patron_wine_item_t *it = &ctx->ps->items[ctx->ps->count];
    (void)bs_mem_zero(NULL, it, sizeof(*it));
    bs_shelf_str_copy(it->stem, sizeof(it->stem), m->stem);
    bs_shelf_str_copy(it->entry_path, sizeof(it->entry_path), entry_path);
    for (uint32_t i = 0u; i < m->provides_count; i++) add_claim_unique(it, m->provides[i]);

    if (m->is_bundle &&
        bs_shopkeep_patron_inspect_wine(entry_path, &it->wine) == BS_PATRON_MANIFEST_OK) {
        for (uint32_t i = 0u; i < it->wine.cap_dll_count; i++) {
            add_claim_unique(it, it->wine.cap_dlls[i].cap_name);
        }
        if (patron_spec_has_payload(&it->wine) &&
            patron_gate_ok(it->wine.gate, ctx->plan) &&
            patron_if_present_ok(ctx->req->install_path, it->wine.if_present)) {
            it->has_wine = 1;
        }
    }
    ctx->ps->count++;
    return 0;
}

bs_shelf_patron_set_t *bs_shelf_patrons_collect(const bs_shelf_plan_req_t *req,
                                                const bs_shelf_plan_t *plan) {
    if (!req || !plan || !req->patrons_dir || !req->patrons_dir[0]) return NULL;
    bs_shelf_patron_set_t *ps =
        (bs_shelf_patron_set_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*ps));
    if (!ps) return NULL;
    patron_collect_ctx_t ctx = { req, plan, ps };
    (void)bs_shopkeep_patron_scan_dir(req->patrons_dir, collect_patron_cb, &ctx);
    return ps;
}

void bs_shelf_patrons_destroy(bs_shelf_patron_set_t *ps) {
    if (!ps) return;
    bs_mem_host_free(NULL, ps->items);
    bs_mem_host_free(NULL, ps);
}

static int item_cap_is_fallback_only(const patron_wine_item_t *it, const char *cap) {
    if (!it->has_wine) return 0;
    int saw_fb = 0;
    for (uint32_t i = 0u; i < it->wine.cap_dll_count; i++) {
        if (strcasecmp(it->wine.cap_dlls[i].cap_name, cap) != 0) continue;
        if ((it->wine.cap_fallback_mask & (1u << i)) == 0u) return 0;
        saw_fb = 1;
    }
    return saw_fb;
}

static int patron_cap_is_explicitly_pinned(const bs_shopkeep_policy_t *pol,
                                           const char *cap_name, const char *stem) {
    if (!pol || !cap_name || !cap_name[0] || !stem || !stem[0]) return 0;
    char pinned[BS_POLICY_NAME_MAX];
    return (bs_shopkeep_policy_get_pin(pol, cap_name, pinned, sizeof(pinned)) &&
            strcmp(pinned, stem) == 0) ? 1 : 0;
}

static int patron_cap_owner_matches(const bs_shelf_patron_set_t *ps, uint32_t self_idx,
                                    const char *cap_name, const bs_shopkeep_policy_t *pol,
                                    int is_fallback) {
    const patron_wine_item_t *me = &ps->items[self_idx];
    if (pol) {
        char pinned[BS_POLICY_NAME_MAX];
        if (bs_shopkeep_policy_get_pin(pol, cap_name, pinned, sizeof(pinned))) {
            return (strcmp(pinned, me->stem) == 0) ? 1 : 0;
        }
    }
    uint32_t my_rank = pol ? bs_shopkeep_policy_rank(pol, me->stem) : UINT32_MAX;
    for (uint32_t j = 0u; j < ps->count; j++) {
        if (j == self_idx) continue;
        const patron_wine_item_t *other = &ps->items[j];
        if (strcmp(other->stem, me->stem) == 0 || !item_claims_cap(other, cap_name)) continue;
        if (!is_fallback && item_cap_is_fallback_only(other, cap_name)) continue;
        uint32_t o_rank = pol ? bs_shopkeep_policy_rank(pol, other->stem) : UINT32_MAX;
        if (o_rank < my_rank) return 0;
        if (o_rank == my_rank && j < self_idx) return 0;
    }
    return 1;
}

static void patron_stage_dll_pair(const char *entry_path, const char *dst_dll, const char *src_dll,
                                  int ok64, int ok32, uint32_t copy_file, const char *ov_short,
                                  bs_shelf_plan_t *plan, int *staged_cnt) {
    char cand[640];
    bs_os_stat_t st;
    if (ok64) {
        int n = snprintf(cand, sizeof(cand), "%s/Contents/Resources/wine/arm64ec/%s",
                         entry_path, src_dll);
        if (n > 0 && (size_t)n < sizeof(cand) && bs_os_stat(cand, &st) == 0 && !st.is_dir) {
            if (bs_shelf_plan_add_stage(plan, dst_dll, cand, 0, (int)copy_file, ov_short) > 0) {
                (*staged_cnt)++;
            }
        } else {
            n = snprintf(cand, sizeof(cand), "%s/Contents/Resources/wine/x64/%s",
                         entry_path, src_dll);
            if (n > 0 && (size_t)n < sizeof(cand) && bs_os_stat(cand, &st) == 0 && !st.is_dir) {
                if (bs_shelf_plan_add_stage(plan, dst_dll, cand, 0, (int)copy_file, ov_short) > 0) {
                    (*staged_cnt)++;
                }
            }
        }
    }
    if (ok32) {
        int n = snprintf(cand, sizeof(cand), "%s/Contents/Resources/wine/i386/%s",
                         entry_path, src_dll);
        if (n > 0 && (size_t)n < sizeof(cand) && bs_os_stat(cand, &st) == 0 && !st.is_dir) {
            if (bs_shelf_plan_add_stage(plan, dst_dll, cand, 1, (int)copy_file, ov_short) > 0) {
                (*staged_cnt)++;
            }
        }
    }
}

static void note_patron_active(const char *stem, int staged_cnt, bs_shelf_plan_t *plan) {
    if (staged_cnt <= 0 || !stem || !stem[0]) return;
    if (strcmp(stem, "dxvk") == 0)  plan->dxvk_active  = 1;
    if (strcmp(stem, "vkd3d") == 0) plan->vkd3d_active = 1;
}

static void apply_one_patron(const bs_shelf_patron_set_t *ps, uint32_t idx,
                             const bs_shelf_plan_req_t *req, bs_shelf_plan_t *plan,
                             bs_shelf_won_caps_t *won_caps) {
    const patron_wine_item_t *it = &ps->items[idx];
    const bs_patron_wine_spec_t *ws = &it->wine;
    int is_dep = (ws->requires_staged[0] != '\0') ? 1 : 0;
    int ok64   = (!is_dep || bs_shelf_plan_has_staged(plan, ws->requires_staged, 0)) ? 1 : 0;
    int ok32   = (!is_dep || bs_shelf_plan_has_staged(plan, ws->requires_staged, 1)) ? 1 : 0;
    const char *ov = bs_shelf_override_short(ws->override_mode);
    int staged_cnt = 0;

    for (uint32_t d = 0u; d < ws->dll_count; d++) {
        patron_stage_dll_pair(it->entry_path, ws->dlls[d], ws->dlls[d],
                              ok64, ok32, ws->copy_file, ov, plan, &staged_cnt);
    }
    for (uint32_t a = 0u; a < ws->alias_count; a++) {
        patron_stage_dll_pair(it->entry_path, ws->aliases[a].dst_dll, ws->aliases[a].src_dll,
                              ok64, ok32, ws->copy_file, ov, plan, &staged_cnt);
    }
    for (uint32_t c = 0u; c < ws->cap_dll_count; c++) {
        int is_fb = ((ws->cap_fallback_mask & (1u << c)) != 0u) ? 1 : 0;
        if (is_fb && !patron_cap_is_explicitly_pinned(req->policy, ws->cap_dlls[c].cap_name, it->stem)) {
            continue;
        }
        if (!patron_cap_owner_matches(ps, idx, ws->cap_dlls[c].cap_name, req->policy, is_fb)) {
            continue;
        }
        int cap_staged = 0;
        for (uint32_t d = 0u; d < ws->cap_dlls[c].dll_count; d++) {
            patron_stage_dll_pair(it->entry_path, ws->cap_dlls[c].dlls[d], ws->cap_dlls[c].dlls[d],
                                  ok64, ok32, ws->copy_file, ov, plan, &cap_staged);
        }
        if (cap_staged > 0) {
            bs_shelf_won_caps_add(won_caps, ws->cap_dlls[c].cap_name);
            staged_cnt += cap_staged;
        }
    }
    if ((ok64 || ok32) && ws->cert_file[0] && !plan->ngx_cert_path[0]) {
        char cert[640];
        bs_os_stat_t st;
        int n = snprintf(cert, sizeof(cert), "%s/Contents/Resources/wine/%s",
                         it->entry_path, ws->cert_file);
        if (n > 0 && (size_t)n < sizeof(cert) && bs_os_stat(cert, &st) == 0 && !st.is_dir) {
            bs_shelf_str_copy(plan->ngx_cert_path, sizeof(plan->ngx_cert_path), cert);
        }
    }
    note_patron_active(it->stem, staged_cnt, plan);
}

void bs_shelf_patrons_apply_pass(const bs_shelf_patron_set_t *ps, const bs_shelf_plan_req_t *req,
                                 int dependent_pass, bs_shelf_plan_t *plan,
                                 bs_shelf_won_caps_t *won_caps) {
    if (!ps || !req || !plan || !won_caps) return;
    for (uint32_t i = 0u; i < ps->count; i++) {
        if (!ps->items[i].has_wine) continue;
        int is_dep = (ps->items[i].wine.requires_staged[0] != '\0') ? 1 : 0;
        if (is_dep != dependent_pass) continue;
        apply_one_patron(ps, i, req, plan, won_caps);
    }
}

void bs_shelf_patrons_apply_aux(const bs_shelf_patron_set_t *ps,
                                const bs_shelf_won_caps_t *won_caps,
                                bs_shelf_plan_t *plan) {
    if (!ps || !won_caps || !plan) return;
    for (uint32_t i = 0u; i < ps->count; i++) {
        const patron_wine_item_t *it = &ps->items[i];
        const bs_patron_wine_spec_t *ws = &it->wine;
        if (!it->has_wine || ws->aux_dll_count == 0u) continue;
        int is_dep = (ws->requires_staged[0] != '\0') ? 1 : 0;
        int ok64   = (!is_dep || bs_shelf_plan_has_staged(plan, ws->requires_staged, 0)) ? 1 : 0;
        int ok32   = (!is_dep || bs_shelf_plan_has_staged(plan, ws->requires_staged, 1)) ? 1 : 0;
        const char *ov = bs_shelf_override_short(ws->override_mode);
        int staged_cnt = 0;

        for (uint32_t a = 0u; a < ws->aux_dll_count; a++) {
            int triggered = 0;
            for (uint32_t t = 0u; t < ws->aux_dlls[a].trigger_count && !triggered; t++) {
                if (bs_shelf_won_caps_has(won_caps, ws->aux_dlls[a].triggers[t])) triggered = 1;
            }
            if (triggered) {
                patron_stage_dll_pair(it->entry_path, ws->aux_dlls[a].dll_name,
                                      ws->aux_dlls[a].dll_name, ok64, ok32,
                                      ws->copy_file, ov, plan, &staged_cnt);
            }
        }
        note_patron_active(it->stem, staged_cnt, plan);
    }
}

static void apply_one_patron_fallback(const bs_shelf_patron_set_t *ps, uint32_t idx,
                                      const bs_shelf_plan_req_t *req, bs_shelf_plan_t *plan,
                                      bs_shelf_won_caps_t *won_caps) {
    const patron_wine_item_t *it = &ps->items[idx];
    const bs_patron_wine_spec_t *ws = &it->wine;
    int is_dep = (ws->requires_staged[0] != '\0') ? 1 : 0;
    int ok64   = (!is_dep || bs_shelf_plan_has_staged(plan, ws->requires_staged, 0)) ? 1 : 0;
    int ok32   = (!is_dep || bs_shelf_plan_has_staged(plan, ws->requires_staged, 1)) ? 1 : 0;
    const char *ov = bs_shelf_override_short(ws->override_mode);
    int staged_cnt = 0;

    for (uint32_t c = 0u; c < ws->cap_dll_count; c++) {
        if ((ws->cap_fallback_mask & (1u << c)) == 0u) continue;
        if (!patron_cap_owner_matches(ps, idx, ws->cap_dlls[c].cap_name, req->policy, 1)) continue;
        int cap_staged = 0;
        for (uint32_t d = 0u; d < ws->cap_dlls[c].dll_count; d++) {
            const char *dll = ws->cap_dlls[c].dlls[d];
            int need64 = (ok64 && !bs_shelf_plan_has_staged(plan, dll, 0)) ? 1 : 0;
            int need32 = (ok32 && !bs_shelf_plan_has_staged(plan, dll, 1)) ? 1 : 0;
            if (!need64 && !need32) continue;
            patron_stage_dll_pair(it->entry_path, dll, dll, need64, need32,
                                  ws->copy_file, ov, plan, &cap_staged);
        }
        if (cap_staged > 0) {
            bs_shelf_won_caps_add(won_caps, ws->cap_dlls[c].cap_name);
            staged_cnt += cap_staged;
        }
    }
    note_patron_active(it->stem, staged_cnt, plan);
}

void bs_shelf_patrons_apply_fallback(const bs_shelf_patron_set_t *ps,
                                     const bs_shelf_plan_req_t *req,
                                     bs_shelf_plan_t *plan,
                                     bs_shelf_won_caps_t *won_caps) {
    if (!ps || !req || !plan || !won_caps) return;
    for (uint32_t i = 0u; i < ps->count; i++) {
        if (!ps->items[i].has_wine || ps->items[i].wine.cap_fallback_mask == 0u) continue;
        apply_one_patron_fallback(ps, i, req, plan, won_caps);
    }
}
