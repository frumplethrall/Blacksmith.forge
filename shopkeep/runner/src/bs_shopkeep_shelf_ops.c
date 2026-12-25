/*
 * Blacksmith/shopkeep/runner/src/bs_shopkeep_shelf_ops.c
 * Leaf pure-C23 launch-plan mutation & capability-winner helpers shared across
 * Shelf and dynamic `.patron` Wine planners (`bs_shopkeep_shelf.c` and
 * `bs_shopkeep_shelf_patrons.c`) with a strictly acyclic `.o` DAG (Gate A10f).
 *
 * ZERO mutable globals (Gate A6a), ZERO raw libc mem/file (Gate A21),
 * ZERO Forge/Core/OS dependencies outside Bellows (Gate A27).
 */
#include "bs_shopkeep_shelf_internal.h"

#include "bs_bellows_mem_ops.h"

#include <stdio.h>
#include <string.h>

int bs_shelf_plan_has_staged(const bs_shelf_plan_t *plan, const char *dll_name, int is_wow64) {
    for (uint32_t i = 0u; i < plan->stage_count; i++) {
        if (plan->stage_ops[i].is_wow64 == is_wow64 &&
            strcasecmp(plan->stage_ops[i].dll_name, dll_name) == 0) {
            return 1;
        }
    }
    return 0;
}

static void plan_ops_add_override(bs_shelf_plan_t *plan, const char *token) {
    if (!token || !token[0]) return;
    size_t tlen = strlen(token);
    const char *p = plan->overrides;
    while (*p) {
        const char *semi = strchr(p, ';');
        size_t len = semi ? (size_t)(semi - p) : strlen(p);
        if (len == tlen && strncmp(p, token, len) == 0) return;
        if (!semi) break;
        p = semi + 1;
    }
    size_t cur = strlen(plan->overrides);
    size_t need = (cur > 0u ? 1u : 0u) + tlen + 1u;
    if (cur + need > sizeof(plan->overrides)) return;
    if (cur > 0u) plan->overrides[cur++] = ';';
    (void)bs_mem_copy(NULL, plan->overrides + cur, sizeof(plan->overrides) - cur, token, tlen + 1u);
}

static void plan_ops_add_dll_override(bs_shelf_plan_t *plan, const char *dll_name,
                                      const char *ov_short) {
    if (!ov_short || !ov_short[0]) return;
    char stem[64];
    bs_shelf_str_copy(stem, sizeof(stem), dll_name);
    size_t n = strlen(stem);
    if (n > 4u && strcasecmp(stem + n - 4u, ".dll") == 0) stem[n - 4u] = '\0';
    char tok[80];
    int wr = snprintf(tok, sizeof(tok), "%s=%s", stem, ov_short);
    if (wr > 0 && (size_t)wr < sizeof(tok)) plan_ops_add_override(plan, tok);
}

int bs_shelf_plan_add_stage(bs_shelf_plan_t *plan, const char *dll_name, const char *src_path,
                            int is_wow64, int copy_file, const char *ov_short) {
    if (bs_shelf_plan_has_staged(plan, dll_name, is_wow64)) return 0;
    if (plan->stage_count >= BS_SHELF_MAX_STAGE_OPS) return -1;
    bs_shelf_stage_op_t *op = &plan->stage_ops[plan->stage_count++];
    bs_shelf_str_copy(op->dll_name, sizeof(op->dll_name), dll_name);
    bs_shelf_str_copy(op->src_path, sizeof(op->src_path), src_path);
    op->is_wow64  = is_wow64;
    op->copy_file = copy_file;
    if (ov_short && ov_short[0]) plan_ops_add_dll_override(plan, dll_name, ov_short);
    if (strcasecmp(dll_name, "vulkan-1.dll") == 0) plan_ops_add_override(plan, "winevulkan=d");
    return 1;
}

const char *bs_shelf_override_short(const char *mode) {
    static const struct { const char *full; const char *abbr; } kOvrMap[5] = {
        { "native",         "n"   },
        { "builtin",        "b"   },
        { "disabled",       "d"   },
        { "native,builtin", "n,b" },
        { "builtin,native", "b,n" },
    };
    if (!mode || !mode[0]) return NULL;
    for (size_t i = 0u; i < 5u; i++) {
        if (strcasecmp(mode, kOvrMap[i].full) == 0) return kOvrMap[i].abbr;
    }
    return NULL;
}

int bs_shelf_won_caps_has(const bs_shelf_won_caps_t *wc, const char *cap_name) {
    if (!wc || !cap_name || !cap_name[0]) return 0;
    for (uint32_t i = 0u; i < wc->count; i++) {
        if (strcasecmp(wc->names[i], cap_name) == 0) return 1;
    }
    return 0;
}

void bs_shelf_won_caps_add(bs_shelf_won_caps_t *wc, const char *cap_name) {
    if (!wc || !cap_name || !cap_name[0] || bs_shelf_won_caps_has(wc, cap_name)) return;
    if (wc->count >= 32u) return;
    bs_shelf_str_copy(wc->names[wc->count++], sizeof(wc->names[0]), cap_name);
}
