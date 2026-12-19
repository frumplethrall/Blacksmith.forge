/*
 * Blacksmith/shopkeep/host/src/bs_shopkeep_host_postfx.h
 * Private host-internal Post-FX environment auto-arming (BLACKSMITH_PFX_*)
 * and F9 live A/B bypass toggle routed strictly through "forge.polish.v1".
 * NEVER included outside shopkeep/host/src/.
 */
#ifndef BS_SHOPKEEP_HOST_POSTFX_H
#define BS_SHOPKEEP_HOST_POSTFX_H

#include "bs_bellows_mem_ops.h"
#include "bs_window.h"
#include "bs_forge_polish_contract.h"

#ifdef __cplusplus
extern "C" {
#endif

struct bs_nibbler;

void bs_host_postfx_apply_env(bs_mem_t *mem, struct bs_nibbler *nibbler,
                              const bs_forge_polish_service_v1_t *ps);
void bs_host_postfx_on_input(struct bs_nibbler *nibbler,
                             const bs_forge_polish_service_v1_t *ps,
                             const bs_input_event_t *ev);

#ifdef __cplusplus
}
#endif

#endif /* BS_SHOPKEEP_HOST_POSTFX_H */
