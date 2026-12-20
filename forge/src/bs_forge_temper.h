/*
 * Blacksmith/forge/src/bs_forge_temper.h
 * Private Forge-internal lifecycle for the Hardware-Family Temper resolver.
 * Strictly internal to forge/src/ — never exposed in public headers or SDK.
 */
#ifndef BS_FORGE_TEMPER_H
#define BS_FORGE_TEMPER_H

#include "bs_forge_temper_contract.h"
#include "bs_bellows_mem_ops.h"

struct bs_core;

bs_forge_temper_t *bs_forge_temper_create(bs_mem_t *mem,
                                          const struct bs_core *core,
                                          const char *override_or_null,
                                          const char *win_gpu_override_or_null);
void               bs_forge_temper_destroy(bs_forge_temper_t *temper);

#endif /* BS_FORGE_TEMPER_H */
