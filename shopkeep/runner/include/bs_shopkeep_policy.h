/*
 * Blacksmith/shopkeep/runner/include/bs_shopkeep_policy.h
 * Sealed Pure-C23 Patron Load Authority (`patrons.conf`) parser & query store.
 *
 * Single source of truth shared by Shopkeep's in-process host (`bs_host_t`)
 * and pre-launch runner/Shelf planner (`shopkeep/runner/`).
 *
 * Pure C23 contract: depends strictly on Bellows (`bs_bellows_mem_ops.h`) and
 * `<stddef.h>`/`<stdint.h>` — ZERO Forge, Core, Metal, or OS headers.
 */
#ifndef BS_SHOPKEEP_POLICY_H
#define BS_SHOPKEEP_POLICY_H

#include "bs_bellows_mem_ops.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_POLICY_OK          0
#define BS_POLICY_ERR_INVALID (-1)
#define BS_POLICY_ERR_NOENT   (-2)
#define BS_POLICY_NAME_MAX    32u
#define BS_POLICY_CAP_MAX     64u

typedef struct bs_shopkeep_policy bs_shopkeep_policy_t;

bs_shopkeep_policy_t *bs_shopkeep_policy_create(bs_mem_t *host_mem);
void                  bs_shopkeep_policy_destroy(bs_shopkeep_policy_t *pol);

int      bs_shopkeep_policy_normalize(const char *raw, char *out, size_t cap);
int      bs_shopkeep_policy_load_file(bs_shopkeep_policy_t *pol, const char *conf_path);
int      bs_shopkeep_policy_set_ordered(bs_shopkeep_policy_t *pol,
                                        const char *const *ordered_patrons, uint32_t count);
int      bs_shopkeep_policy_is_disabled(const bs_shopkeep_policy_t *pol, const char *raw_name);
uint32_t bs_shopkeep_policy_rank(const bs_shopkeep_policy_t *pol, const char *raw_name);
int      bs_shopkeep_policy_get_pin(const bs_shopkeep_policy_t *pol, const char *cap_name,
                                    char *out_patron, size_t cap);

uint32_t bs_shopkeep_policy_ordered_count(const bs_shopkeep_policy_t *pol);
int      bs_shopkeep_policy_ordered_at(const bs_shopkeep_policy_t *pol, uint32_t idx,
                                       char *out_patron, size_t cap);
uint32_t bs_shopkeep_policy_pin_count(const bs_shopkeep_policy_t *pol);
int      bs_shopkeep_policy_pin_at(const bs_shopkeep_policy_t *pol, uint32_t idx,
                                   char *out_cap, size_t cap_sz,
                                   char *out_patron, size_t pat_sz);

int      bs_shopkeep_app_data_dir(char *out_dir, size_t cap);
int      bs_shopkeep_policy_resolve_path(const char *build_dir, char *out_path, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* BS_SHOPKEEP_POLICY_H */
