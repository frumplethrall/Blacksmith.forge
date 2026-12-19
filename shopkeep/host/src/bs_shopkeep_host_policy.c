/*
 * Blacksmith/shopkeep/host/src/bs_shopkeep_host_policy.c
 * Thin Forge-binding adapter over shared `bs_shopkeep_policy_t` (`patrons.conf`).
 *
 * Single source of truth for `patrons.conf` parsing lives in
 * `shopkeep/runner/src/bs_shopkeep_policy.c` (shared by host + pre-launch runner).
 */
#include "bs_shopkeep_host_policy.h"
#include "bs_shopkeep_policy.h"

#include <stdint.h>

#define BS_HOST_POLICY_MAX_SNAP 64u

struct bs_host_policy {
    bs_mem_t             *host_mem;
    bs_shopkeep_policy_t *inner;
};

bs_host_policy_t *bs_host_policy_create(bs_mem_t *host_mem) {
    bs_shopkeep_policy_t *inner = bs_shopkeep_policy_create(host_mem);
    if (!inner) return NULL;
    bs_host_policy_t *pol = (bs_host_policy_t *)bs_mem_host_calloc(host_mem, 1u, sizeof(*pol));
    if (!pol) {
        bs_shopkeep_policy_destroy(inner);
        return NULL;
    }
    pol->host_mem = host_mem;
    pol->inner    = inner;
    return pol;
}

void bs_host_policy_destroy(bs_host_policy_t *pol) {
    if (!pol) return;
    bs_mem_t *hm = pol->host_mem;
    bs_shopkeep_policy_destroy(pol->inner);
    bs_mem_host_free(hm, pol);
}

int bs_host_policy_load_file(bs_host_policy_t *pol, const char *conf_path) {
    if (!pol || !conf_path || !conf_path[0]) return BS_FORGE_ERR_INVALID;
    int rc = bs_shopkeep_policy_load_file(pol->inner, conf_path);
    if (rc == BS_POLICY_OK) return BS_FORGE_OK;
    return (rc == BS_POLICY_ERR_NOENT) ? BS_FORGE_ERR_NOENT : BS_FORGE_ERR_INVALID;
}

int bs_host_policy_set_ordered(bs_host_policy_t *pol,
                               const char *const *ordered_patrons, uint32_t count) {
    if (!pol) return BS_FORGE_ERR_INVALID;
    return (bs_shopkeep_policy_set_ordered(pol->inner, ordered_patrons, count) == BS_POLICY_OK)
               ? BS_FORGE_OK
               : BS_FORGE_ERR_INVALID;
}

void bs_host_policy_apply_to_forge(const bs_host_policy_t *pol, bs_forge_t *forge) {
    if (!pol || !forge) return;
    char ordered_copy[BS_HOST_POLICY_MAX_SNAP][BS_POLICY_NAME_MAX];
    const char *ptrs[BS_HOST_POLICY_MAX_SNAP];
    uint32_t oc = bs_shopkeep_policy_ordered_count(pol->inner);
    if (oc > BS_HOST_POLICY_MAX_SNAP) oc = BS_HOST_POLICY_MAX_SNAP;
    uint32_t actual_oc = 0u;
    for (uint32_t i = 0u; i < oc; i++) {
        if (bs_shopkeep_policy_ordered_at(pol->inner, i, ordered_copy[actual_oc],
                                          BS_POLICY_NAME_MAX) == BS_POLICY_OK) {
            ptrs[actual_oc] = ordered_copy[actual_oc];
            actual_oc++;
        }
    }

    bs_forge_clear_authority(forge);
    if (actual_oc > 0u) (void)bs_forge_set_patron_authority(forge, ptrs, actual_oc);

    uint32_t pc = bs_shopkeep_policy_pin_count(pol->inner);
    for (uint32_t i = 0u; i < pc; i++) {
        char cap_name[BS_POLICY_CAP_MAX];
        char pat_name[BS_POLICY_NAME_MAX];
        if (bs_shopkeep_policy_pin_at(pol->inner, i, cap_name, sizeof(cap_name),
                                      pat_name, sizeof(pat_name)) == BS_POLICY_OK) {
            (void)bs_forge_set_cap_authority(forge, cap_name, pat_name);
        }
    }
}

int bs_host_policy_is_disabled(const bs_host_policy_t *pol, const char *raw_name) {
    return pol ? bs_shopkeep_policy_is_disabled(pol->inner, raw_name) : 0;
}

uint32_t bs_host_policy_rank(const bs_host_policy_t *pol, const char *raw_name) {
    return pol ? bs_shopkeep_policy_rank(pol->inner, raw_name) : UINT32_MAX;
}
