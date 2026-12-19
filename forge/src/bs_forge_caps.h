/*
 * Blacksmith/forge/src/bs_forge_caps.h
 * Private opaque pure-C23 unified capability & provider registry owned by bs_forge_t.
 *
 * Single source of truth for Casts, Polishes, Drivers, and Features:
 * resolves winning providers deterministically by
 *   (cap pin DESC, patron authority rank ASC, priority DESC, impl_version DESC, seq ASC)
 * and reclaims all entries owned by a Patron/Cast on shutdown or failed init.
 */
#ifndef BS_FORGE_CAPS_H
#define BS_FORGE_CAPS_H

#include "bs_forge_services_contract.h"
#include "bs_bellows_mem_ops.h"

#include <stddef.h>
#include <stdint.h>

typedef struct bs_forge_caps bs_forge_caps_t;

bs_forge_caps_t *bs_forge_caps_create(bs_mem_t *mem);
void             bs_forge_caps_destroy(bs_forge_caps_t *caps);

void     bs_forge_caps_bind_owner(bs_forge_caps_t *caps, uint32_t owner_service_id,
                                  const char *owner_name_or_null);
int      bs_forge_caps_register(bs_forge_caps_t *caps, uint32_t owner_service_id,
                                const bs_cap_desc_v1_t *desc);
int      bs_forge_caps_resolve(bs_forge_caps_t *caps, uint32_t domain, const char *cap_name,
                               bs_cap_info_v1_t *out_info);
uint32_t bs_forge_caps_list(bs_forge_caps_t *caps, uint32_t domain,
                            const char *cap_name_or_null,
                            bs_cap_info_v1_t *out_items, uint32_t max_items);
int      bs_forge_caps_set_authority(bs_forge_caps_t *caps,
                                     const char *const *ordered_patrons, uint32_t count);
int      bs_forge_caps_set_cap_pin(bs_forge_caps_t *caps, const char *cap_name,
                                   const char *patron_name_or_null);
void     bs_forge_caps_clear_authority(bs_forge_caps_t *caps);
void     bs_forge_caps_release_owner(bs_forge_caps_t *caps, uint32_t owner_service_id);

#endif /* BS_FORGE_CAPS_H */
