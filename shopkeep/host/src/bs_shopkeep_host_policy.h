/*
 * Blacksmith/shopkeep/host/src/bs_shopkeep_host_policy.h
 * Private opaque pure-C23 Patron Load Authority policy (`patrons.conf`) owned by bs_host_t.
 *
 * Parses line-ordered Patron authority, disable directives (`-name` / `!name`),
 * and optional per-capability pins (`cap:<name> = <patron>`) strictly via Bellows
 * file I/O and memory primitives.
 */
#ifndef BS_SHOPKEEP_HOST_POLICY_H
#define BS_SHOPKEEP_HOST_POLICY_H

#include "bs_forge.h"
#include "bs_bellows_mem_ops.h"

#include <stdint.h>

typedef struct bs_host_policy bs_host_policy_t;

bs_host_policy_t *bs_host_policy_create(bs_mem_t *host_mem);
void              bs_host_policy_destroy(bs_host_policy_t *pol);

int      bs_host_policy_load_file(bs_host_policy_t *pol, const char *conf_path);
int      bs_host_policy_set_ordered(bs_host_policy_t *pol,
                                    const char *const *ordered_patrons, uint32_t count);
void     bs_host_policy_apply_to_forge(const bs_host_policy_t *pol, bs_forge_t *forge);
int      bs_host_policy_is_disabled(const bs_host_policy_t *pol, const char *raw_name);
uint32_t bs_host_policy_rank(const bs_host_policy_t *pol, const char *raw_name);

#endif /* BS_SHOPKEEP_HOST_POLICY_H */
