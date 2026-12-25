/*
 * Blacksmith/shopkeep/runner/src/bs_shopkeep_shelf.c
 * Shopkeep Shelf planner: runner resolution, ABI enforcement, multi-framework
 * conflict arbitration, Patron Load Authority resolution, and atomic launch plan.
 *
 * ZERO mutable globals (Gate A6a), ZERO raw libc mem/file primitives (Gate A21),
 * ZERO Forge/Core/OS dependencies outside Bellows (Gate A27).
 */
#include "bs_shopkeep_shelf_internal.h"

#include "bs_bellows_os.h"

#include <stdio.h>
#include <string.h>

static const char *const kBuiltinApiDlls[9] = {
    "vulkan-1.dll", "d3d8.dll", "d3d9.dll", "d3d10.dll", "d3d10_1.dll",
    "d3d10core.dll", "d3d11.dll", "dxgi.dll", "opengl32.dll",
};

static int str_list_contains(const char *const *list, uint32_t count, const char *needle) {
    if (!list || !needle || !needle[0]) return 0;
    for (uint32_t i = 0u; i < count; i++) {
        if (list[i] && strcmp(list[i], needle) == 0) return 1;
    }
    return 0;
}

static void plan_note_reject(bs_shelf_plan_t *plan, const char *shelf_id, const char *reason) {
    if (plan->rejected_count >= BS_SHELF_MAX_REJECTED) return;
    bs_shelf_reject_info_t *r = &plan->rejected[plan->rejected_count++];
    bs_shelf_str_copy(r->shelf_id, sizeof(r->shelf_id), shelf_id);
    bs_shelf_str_copy(r->reason, sizeof(r->reason), reason);
}

static int resolve_dlss_enabled(const bs_shelf_plan_req_t *req) {
    if (req->force_dlss < 0) return 0;
    if (req->force_dlss > 0) return 1;
    const char *no_dlss = bs_os_getenv("BLACKSMITH_NO_DLSS");
    const char *fake_nv = bs_os_getenv("BLACKSMITH_FAKE_NV");
    const char *mtlf_nv = bs_os_getenv("MTLF_FAKE_NV");
    if ((no_dlss && strcmp(no_dlss, "1") == 0) ||
        (fake_nv && strcmp(fake_nv, "0") == 0) ||
        (mtlf_nv && strcmp(mtlf_nv, "0") == 0)) {
        return 0;
    }
    const char *en_dlss = bs_os_getenv("BLACKSMITH_DLSS");
    const char *mtlf_dl = bs_os_getenv("MTLF_ENABLE_DLSS");
    if ((en_dlss && strcmp(en_dlss, "1") == 0) || (mtlf_dl && strcmp(mtlf_dl, "1") == 0) ||
        (fake_nv && strcmp(fake_nv, "1") == 0) || (mtlf_nv && strcmp(mtlf_nv, "1") == 0)) {
        return 1;
    }
    return (req->pe_info && req->pe_info->has_dlss_marker) ? 1 : 0;
}

static void resolve_builtin_pe_dirs(const bs_shelf_plan_req_t *req, bs_shelf_plan_t *plan) {
    if (!req->build_dir || !req->build_dir[0]) return;
    char cand[512];
    bs_os_stat_t st;
    if (bs_shelf_join_path(cand, sizeof(cand), req->build_dir, "arm64ec") == 0 &&
        bs_os_stat(cand, &st) == 0 && st.is_dir) {
        bs_shelf_str_copy(plan->pe_dir_64, sizeof(plan->pe_dir_64), cand);
    } else {
        bs_shelf_str_copy(plan->pe_dir_64, sizeof(plan->pe_dir_64), req->build_dir);
    }
    if (bs_shelf_join_path(cand, sizeof(cand), req->build_dir, "i386") == 0 &&
        bs_os_stat(cand, &st) == 0 && st.is_dir) {
        bs_shelf_str_copy(plan->pe_dir_32, sizeof(plan->pe_dir_32), cand);
    }
}

static void stage_platform_ingress_dll(bs_shelf_plan_t *plan) {
    char cand[512];
    bs_os_stat_t st;
    if (plan->pe_dir_64[0] &&
        bs_shelf_join_path(cand, sizeof(cand), plan->pe_dir_64, "bs_forge_ingress.dll") == 0 &&
        bs_os_stat(cand, &st) == 0 && !st.is_dir) {
        bs_shelf_plan_add_stage(plan, "bs_forge_ingress.dll", cand, 0, 0, "n");
    }
    if (plan->pe_dir_32[0] &&
        bs_shelf_join_path(cand, sizeof(cand), plan->pe_dir_32, "bs_forge_ingress.dll") == 0 &&
        bs_os_stat(cand, &st) == 0 && !st.is_dir) {
        bs_shelf_plan_add_stage(plan, "bs_forge_ingress.dll", cand, 1, 0, "n");
    }
}

static void stage_builtin_pes(bs_shelf_plan_t *plan) {
    if (!plan->pe_dir_64[0]) return;
    char cand[512];
    bs_os_stat_t st;
    for (size_t i = 0u; i < 9u; i++) {
        if (bs_shelf_join_path(cand, sizeof(cand), plan->pe_dir_64, kBuiltinApiDlls[i]) == 0 &&
            bs_os_stat(cand, &st) == 0 && !st.is_dir) {
            bs_shelf_plan_add_stage(plan, kBuiltinApiDlls[i], cand, 0, 0, "n");
        }
    }
    if (plan->pe_dir_32[0]) {
        for (size_t i = 0u; i < 9u; i++) {
            if (bs_shelf_join_path(cand, sizeof(cand), plan->pe_dir_32, kBuiltinApiDlls[i]) == 0 &&
                bs_os_stat(cand, &st) == 0 && !st.is_dir) {
                bs_shelf_plan_add_stage(plan, kBuiltinApiDlls[i], cand, 1, 0, "n");
            }
        }
    }
}

static const bs_shelf_entry_t *select_runner_shelf(const bs_shelf_catalog_t *cat,
                                                   const bs_shelf_plan_req_t *req) {
    const bs_shelf_entry_t *fallback = NULL;
    for (uint32_t i = 0u; i < cat->count; i++) {
        const bs_shelf_entry_t *e = &cat->entries[i];
        if (e->meta.kind != BS_SHELF_KIND_RUNNER) continue;
        if (req->runner_id && req->runner_id[0]) {
            if (strcmp(e->meta.id, req->runner_id) == 0) return e;
        } else {
            if (e->meta.is_default) return e;
            if (!fallback) fallback = e;
        }
    }
    return fallback;
}

static int shelves_conflict_one_way(const bs_shelf_entry_t *a, const bs_shelf_entry_t *b) {
    if (a->conflicts_family[0] && b->meta.family[0] &&
        strcasecmp(a->conflicts_family, b->meta.family) == 0) {
        return 1;
    }
    for (uint32_t k = 0u; k < a->conflict_count; k++) {
        if (strcmp(a->conflicts[k], b->meta.id) == 0) return 1;
    }
    return 0;
}

static int shelf_is_displaced_by_requested(const bs_shelf_catalog_t *cat,
                                           const bs_shelf_plan_req_t *req,
                                           const bs_shelf_entry_t *cand) {
    for (uint32_t i = 0u; i < cat->count; i++) {
        const bs_shelf_entry_t *other = &cat->entries[i];
        if (other == cand) continue;
        if (!str_list_contains(req->requested_shelves, req->requested_count, other->meta.id)) continue;
        if (shelves_conflict_one_way(other, cand) || shelves_conflict_one_way(cand, other)) {
            return 1;
        }
    }
    return 0;
}

static int validate_requested_shelves(const bs_shelf_catalog_t *cat,
                                      const bs_shelf_plan_req_t *req,
                                      char *err_buf, size_t err_cap) {
    for (uint32_t r = 0u; r < req->requested_count; r++) {
        const char *want = req->requested_shelves[r];
        if (!want || !want[0]) continue;
        const bs_shelf_entry_t *found = NULL;
        for (uint32_t i = 0u; i < cat->count; i++) {
            if (strcmp(cat->entries[i].meta.id, want) == 0) {
                found = &cat->entries[i];
                break;
            }
        }
        if (!found) {
            if (err_buf && err_cap > 0u) {
                (void)snprintf(err_buf, err_cap, "requested shelf '%s' not found", want);
            }
            return BS_SHELF_ERR_NOENT;
        }
        if (shelf_is_displaced_by_requested(cat, req, found)) {
            if (err_buf && err_cap > 0u) {
                (void)snprintf(err_buf, err_cap, "requested shelf '%s' conflicts with another requested shelf", want);
            }
            return BS_SHELF_ERR_INVALID;
        }
    }
    return BS_SHELF_OK;
}

static int shelf_check_abi(const bs_shelf_entry_t *e, const bs_shelf_plan_t *plan,
                           char *reason, size_t rcap) {
    if ((e->meta.abi_bits & plan->runner_forbids_abi) != 0u) {
        (void)snprintf(reason, rcap, "abi 0x%x forbidden by runner %s (forbids 0x%x)",
                       e->meta.abi_bits, plan->runner_id, plan->runner_forbids_abi);
        return BS_SHELF_ERR_ABI;
    }
    if ((e->meta.requires_abi & plan->runner_abi) != e->meta.requires_abi) {
        (void)snprintf(reason, rcap, "requires abi 0x%x not provided by runner %s (0x%x)",
                       e->meta.requires_abi, plan->runner_id, plan->runner_abi);
        return BS_SHELF_ERR_ABI;
    }
    return BS_SHELF_OK;
}

static int resolve_shelf_payload_dir(const bs_shelf_entry_t *e, const bs_shelf_plan_req_t *req,
                                     char *out_dir, size_t cap) {
    bs_os_stat_t st;
    if (e->payload_dir_env[0]) {
        const char *ev = bs_os_getenv(e->payload_dir_env);
        if (ev && ev[0] && bs_os_stat(ev, &st) == 0 && st.is_dir) {
            bs_shelf_str_copy(out_dir, cap, ev);
            return 0;
        }
    }
    if (e->payload_dir_fallback[0] && req->build_dir && req->build_dir[0]) {
        char fb[512];
        if (bs_shelf_join_path(fb, sizeof(fb), req->build_dir, e->payload_dir_fallback) == 0 &&
            bs_os_stat(fb, &st) == 0 && st.is_dir) {
            bs_shelf_str_copy(out_dir, cap, fb);
            return 0;
        }
    }
    bs_shelf_str_copy(out_dir, cap, e->shelf_dir);
    return 0;
}

static int shelf_cap_owner_matches(const bs_shelf_cap_rule_t *rule, const char *patron_stem,
                                   const bs_shopkeep_policy_t *pol) {
    if (!pol || !patron_stem || !patron_stem[0]) return 1;
    char pinned[BS_POLICY_NAME_MAX];
    if (bs_shopkeep_policy_get_pin(pol, rule->cap_name, pinned, sizeof(pinned))) {
        return (strcmp(pinned, patron_stem) == 0) ? 1 : 0;
    }
    uint32_t my_rank = bs_shopkeep_policy_rank(pol, patron_stem);
    for (uint32_t i = 0u; i < rule->comp_count; i++) {
        if (bs_shopkeep_policy_is_disabled(pol, rule->comps[i])) continue;
        uint32_t comp_rank = bs_shopkeep_policy_rank(pol, rule->comps[i]);
        if (comp_rank < my_rank) return 0;
    }
    return 1;
}

static void stage_shelf_dll_for_arches(const bs_shelf_entry_t *e, const char *payload_dir,
                                       const char *dll_name, int ok64, int ok32,
                                       const char *ov_short, bs_shelf_plan_t *plan, int *staged_cnt) {
    char sub[512], cand[512];
    bs_os_stat_t st;
    if (ok64 && e->sys32_dir[0] &&
        bs_shelf_join_path(sub, sizeof(sub), payload_dir, e->sys32_dir) == 0 &&
        bs_shelf_join_path(cand, sizeof(cand), sub, dll_name) == 0 &&
        bs_os_stat(cand, &st) == 0 && !st.is_dir) {
        if (bs_shelf_plan_add_stage(plan, dll_name, cand, 0, e->copy_mode, ov_short) > 0) {
            (*staged_cnt)++;
        }
    }
    if (ok32 && e->syswow64_dir[0] &&
        bs_shelf_join_path(sub, sizeof(sub), payload_dir, e->syswow64_dir) == 0 &&
        bs_shelf_join_path(cand, sizeof(cand), sub, dll_name) == 0 &&
        bs_os_stat(cand, &st) == 0 && !st.is_dir) {
        if (bs_shelf_plan_add_stage(plan, dll_name, cand, 1, e->copy_mode, ov_short) > 0) {
            (*staged_cnt)++;
        }
    }
}

static void note_patron_shelf_active(const bs_shelf_entry_t *e, int staged_cnt,
                                     bs_shelf_plan_t *plan) {
    if (staged_cnt <= 0 || !e->patron_stem[0]) return;
    if (strcmp(e->patron_stem, "dxvk") == 0)  plan->dxvk_active  = 1;
    if (strcmp(e->patron_stem, "vkd3d") == 0) plan->vkd3d_active = 1;
}

static void apply_shelf_guest_caps(const bs_shelf_entry_t *e, const bs_shelf_plan_req_t *req,
                                   bs_shelf_plan_t *plan, bs_shelf_won_caps_t *won_caps) {
    char payload_dir[512];
    (void)resolve_shelf_payload_dir(e, req, payload_dir, sizeof(payload_dir));
    int ok64 = (!e->requires_staged[0] || bs_shelf_plan_has_staged(plan, e->requires_staged, 0)) ? 1 : 0;
    int ok32 = (!e->requires_staged[0] || bs_shelf_plan_has_staged(plan, e->requires_staged, 1)) ? 1 : 0;
    const char *ov = bs_shelf_override_short(e->override_mode);
    int staged_cnt = 0;

    for (uint32_t c = 0u; c < e->cap_count; c++) {
        if (!shelf_cap_owner_matches(&e->caps[c], e->patron_stem, req->policy)) continue;
        int cap_staged = 0;
        for (uint32_t d = 0u; d < e->caps[c].dll_count; d++) {
            stage_shelf_dll_for_arches(e, payload_dir, e->caps[c].dlls[d], ok64, ok32, ov,
                                       plan, &cap_staged);
        }
        if (cap_staged > 0) {
            bs_shelf_won_caps_add(won_caps, e->caps[c].cap_name);
            staged_cnt += cap_staged;
        }
    }
    for (uint32_t i = 0u; i < e->sys32_dll_count; i++) {
        char cand[512];
        bs_os_stat_t st;
        if (ok64 && bs_shelf_join_path(cand, sizeof(cand), payload_dir, e->sys32_dlls[i]) == 0 &&
            bs_os_stat(cand, &st) == 0 && !st.is_dir) {
            const char *bn = strrchr(e->sys32_dlls[i], '/');
            if (bs_shelf_plan_add_stage(plan, bn ? (bn + 1) : e->sys32_dlls[i], cand, 0, e->copy_mode, ov) > 0) {
                staged_cnt++;
            }
        }
    }
    for (uint32_t i = 0u; i < e->syswow64_dll_count; i++) {
        char cand[512];
        bs_os_stat_t st;
        if (ok32 && bs_shelf_join_path(cand, sizeof(cand), payload_dir, e->syswow64_dlls[i]) == 0 &&
            bs_os_stat(cand, &st) == 0 && !st.is_dir) {
            const char *bn = strrchr(e->syswow64_dlls[i], '/');
            if (bs_shelf_plan_add_stage(plan, bn ? (bn + 1) : e->syswow64_dlls[i], cand, 1, e->copy_mode, ov) > 0) {
                staged_cnt++;
            }
        }
    }
    note_patron_shelf_active(e, staged_cnt, plan);
}

static void apply_shelf_guest_aux(const bs_shelf_entry_t *e, const bs_shelf_plan_req_t *req,
                                  const bs_shelf_won_caps_t *won_caps, bs_shelf_plan_t *plan) {
    if (e->aux_count == 0u) return;
    char payload_dir[512];
    (void)resolve_shelf_payload_dir(e, req, payload_dir, sizeof(payload_dir));
    int ok64 = (!e->requires_staged[0] || bs_shelf_plan_has_staged(plan, e->requires_staged, 0)) ? 1 : 0;
    int ok32 = (!e->requires_staged[0] || bs_shelf_plan_has_staged(plan, e->requires_staged, 1)) ? 1 : 0;
    const char *ov = bs_shelf_override_short(e->override_mode);
    int staged_cnt = 0;

    for (uint32_t a = 0u; a < e->aux_count; a++) {
        int triggered = 0;
        for (uint32_t t = 0u; t < e->aux[a].trigger_count && !triggered; t++) {
            if (bs_shelf_won_caps_has(won_caps, e->aux[a].triggers[t])) triggered = 1;
        }
        if (triggered) {
            stage_shelf_dll_for_arches(e, payload_dir, e->aux[a].dll_name, ok64, ok32, ov,
                                       plan, &staged_cnt);
        }
    }
    note_patron_shelf_active(e, staged_cnt, plan);
}

static void apply_shelf_runtime_and_meta(const bs_shelf_entry_t *e, const bs_shelf_plan_req_t *req,
                                         bs_shelf_plan_t *plan) {
    char payload_dir[512];
    (void)resolve_shelf_payload_dir(e, req, payload_dir, sizeof(payload_dir));

    if (e->meta.kind == BS_SHELF_KIND_RUNTIME && e->install_rel[0] &&
        plan->runtime_count < BS_SHELF_MAX_RUNTIMES) {
        bs_shelf_runtime_op_t *rt = &plan->runtime_ops[plan->runtime_count++];
        bs_shelf_str_copy(rt->shelf_id, sizeof(rt->shelf_id), e->meta.id);
        bs_shelf_str_copy(rt->family, sizeof(rt->family), e->meta.family);
        bs_shelf_str_copy(rt->version, sizeof(rt->version), e->meta.version);
        bs_shelf_str_copy(rt->detect_rel, sizeof(rt->detect_rel), e->detect_rel);
        (void)bs_shelf_join_path(rt->install_path, sizeof(rt->install_path), payload_dir, e->install_rel);
        bs_shelf_str_copy(rt->install_args, sizeof(rt->install_args), e->install_args);
        bs_shelf_str_copy(rt->sha256, sizeof(rt->sha256), e->sha256);
        rt->is_msi = e->install_is_msi;
    }
    for (uint32_t i = 0u; i < e->reg_count && plan->reg_count < BS_SHELF_MAX_REG_OPS; i++) {
        (void)bs_mem_copy(NULL, &plan->reg_ops[plan->reg_count], sizeof(plan->reg_ops[0]),
                          &e->regs[i], sizeof(e->regs[0]));
        plan->reg_count++;
    }
    for (uint32_t i = 0u; i < e->env_count && plan->env_count < BS_SHELF_MAX_ENV_OPS; i++) {
        (void)bs_mem_copy(NULL, &plan->env_ops[plan->env_count], sizeof(plan->env_ops[0]),
                          &e->envs[i], sizeof(e->envs[0]));
        plan->env_count++;
    }
}

static int shelf_entry_selected(const bs_shelf_catalog_t *cat, const bs_shelf_plan_req_t *req,
                                const bs_shelf_entry_t *e, int *out_is_req) {
    *out_is_req = 0;
    if (e->meta.kind == BS_SHELF_KIND_RUNNER) return 0;
    int is_req = str_list_contains(req->requested_shelves, req->requested_count, e->meta.id);
    if (!is_req && !e->meta.is_default) return 0;
    if (str_list_contains(req->disabled_shelves, req->disabled_count, e->meta.id)) return 0;
    if (!is_req && shelf_is_displaced_by_requested(cat, req, e)) return 0;
    if (e->patron_stem[0]) {
        if (strcmp(e->patron_stem, "dxvk") == 0 && req->no_dxvk) return 0;
        if (strcmp(e->patron_stem, "vkd3d") == 0 && req->no_vkd3d) return 0;
        if (req->policy && bs_shopkeep_policy_is_disabled(req->policy, e->patron_stem)) return 0;
    }
    *out_is_req = is_req;
    return 1;
}

static int apply_selected_shelves(const bs_shelf_catalog_t *cat, const bs_shelf_plan_req_t *req,
                                  const bs_shelf_patron_set_t *patrons,
                                  bs_shelf_won_caps_t *won_caps, bs_shelf_plan_t *out_plan,
                                  char *err_buf, size_t err_cap) {
    uint8_t *active = NULL;
    if (cat->count > 0u) {
        active = (uint8_t *)bs_mem_host_calloc(NULL, cat->count, 1u);
        if (!active) return BS_SHELF_ERR_FULL;
        for (uint32_t i = 0u; i < cat->count; i++) {
            const bs_shelf_entry_t *e = &cat->entries[i];
            int is_req = 0;
            if (!shelf_entry_selected(cat, req, e, &is_req)) continue;
            if ((out_plan->runner_abi & BS_SHELF_ABI_DARWIN_ARM64) != 0u && !is_req &&
                (e->meta.requires_abi & BS_SHELF_ABI_DARWIN_ARM64) == 0u) {
                continue;
            }
            char reason[160];
            if (shelf_check_abi(e, out_plan, reason, sizeof(reason)) != BS_SHELF_OK) {
                plan_note_reject(out_plan, e->meta.id, reason);
                if (is_req) {
                    if (err_buf && err_cap > 0u) bs_shelf_str_copy(err_buf, err_cap, reason);
                    bs_mem_host_free(NULL, active);
                    return BS_SHELF_ERR_ABI;
                }
                continue;
            }
            active[i] = 1u;
            apply_shelf_guest_caps(e, req, out_plan, won_caps);
            apply_shelf_runtime_and_meta(e, req, out_plan);
        }
    }
    if (patrons) bs_shelf_patrons_apply_aux(patrons, won_caps, out_plan);
    if (active) {
        for (uint32_t i = 0u; i < cat->count; i++) {
            if (active[i]) apply_shelf_guest_aux(&cat->entries[i], req, won_caps, out_plan);
        }
        bs_mem_host_free(NULL, active);
    }
    if (patrons) bs_shelf_patrons_apply_fallback(patrons, req, out_plan, won_caps);
    return BS_SHELF_OK;
}

static void apply_runner_envs(const bs_shelf_entry_t *runner, bs_shelf_plan_t *plan) {
    if (!runner || !plan) return;
    for (uint32_t i = 0u; i < runner->env_count && plan->env_count < BS_SHELF_MAX_ENV_OPS; i++) {
        (void)bs_mem_copy(NULL, &plan->env_ops[plan->env_count], sizeof(plan->env_ops[0]),
                          &runner->envs[i], sizeof(runner->envs[0]));
        plan->env_count++;
    }
}

int bs_shopkeep_shelf_plan_launch(const bs_shelf_catalog_t *cat,
                                  const bs_shelf_plan_req_t *req,
                                  bs_shelf_plan_t *out_plan,
                                  char *err_buf, size_t err_cap) {
    if (err_buf && err_cap > 0u) err_buf[0] = '\0';
    if (!cat || !req || !out_plan) return BS_SHELF_ERR_INVALID;
    (void)bs_mem_zero(NULL, out_plan, sizeof(*out_plan));

    int req_rc = validate_requested_shelves(cat, req, err_buf, err_cap);
    if (req_rc != BS_SHELF_OK) return req_rc;

    const bs_shelf_entry_t *runner = select_runner_shelf(cat, req);
    if (runner) {
        bs_shelf_str_copy(out_plan->runner_id, sizeof(out_plan->runner_id), runner->meta.id);
        out_plan->runner_abi         = runner->meta.abi_bits;
        out_plan->runner_forbids_abi = runner->meta.forbids_abi;
        const char *rbase = runner->root_rel[0] ? runner->root_rel : runner->shelf_dir;
        if (runner->root_rel[0] && runner->root_rel[0] != '/') {
            (void)bs_shelf_join_path(out_plan->runner_root, sizeof(out_plan->runner_root),
                                     runner->shelf_dir, runner->root_rel);
        } else {
            bs_shelf_str_copy(out_plan->runner_root, sizeof(out_plan->runner_root), rbase);
        }
        if (runner->loader_rel[0]) {
            (void)bs_shelf_join_path(out_plan->loader_path, sizeof(out_plan->loader_path),
                                     out_plan->runner_root, runner->loader_rel);
        }
        if (runner->wineserver_rel[0]) {
            (void)bs_shelf_join_path(out_plan->wineserver_path, sizeof(out_plan->wineserver_path),
                                     out_plan->runner_root, runner->wineserver_rel);
        }
        apply_runner_envs(runner, out_plan);
    } else if (req->runner_id && req->runner_id[0]) {
        if (err_buf && err_cap > 0u) {
            (void)snprintf(err_buf, err_cap, "requested runner shelf '%s' not found", req->runner_id);
        }
        return BS_SHELF_ERR_NOENT;
    } else {
        out_plan->runner_forbids_abi = BS_SHELF_ABI_ARM64_X18 | BS_SHELF_ABI_ARM64EC_X18;
    }

    if ((out_plan->runner_abi & BS_SHELF_ABI_DARWIN_ARM64) != 0u) {
        bs_shelf_won_caps_t empty_caps;
        (void)bs_mem_zero(NULL, &empty_caps, sizeof(empty_caps));
        return apply_selected_shelves(cat, req, NULL, &empty_caps, out_plan, err_buf, err_cap);
    }

    out_plan->dlss_active = resolve_dlss_enabled(req);
    resolve_builtin_pe_dirs(req, out_plan);
    stage_platform_ingress_dll(out_plan);

    bs_shelf_won_caps_t won_caps;
    (void)bs_mem_zero(NULL, &won_caps, sizeof(won_caps));
    bs_shelf_patron_set_t *patrons = bs_shelf_patrons_collect(req, out_plan);
    if (patrons) bs_shelf_patrons_apply_pass(patrons, req, 0, out_plan, &won_caps);
    stage_builtin_pes(out_plan);
    if (patrons) bs_shelf_patrons_apply_pass(patrons, req, 1, out_plan, &won_caps);

    int rc = apply_selected_shelves(cat, req, patrons, &won_caps, out_plan, err_buf, err_cap);
    bs_shelf_patrons_destroy(patrons);
    return rc;
}
