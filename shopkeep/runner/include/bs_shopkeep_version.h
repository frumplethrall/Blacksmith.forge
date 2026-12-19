/*
 * Blacksmith/shopkeep/runner/include/bs_shopkeep_version.h
 * Sealed pure-C23 Bellows-only 4-part M.A.F.P version parser, formatter,
 * ABI compatibility gate, and 2-generation maintenance lifecycle classifier.
 *
 * Single source of truth exported on blacksmith.bsmith and shared by Shopkeep
 * Host, Pre-Launch Runner, SDK hosts, and BlacksmithApp.
 *
 * ZERO Core, Metal, Objective-C, Forge, Window, or guest-API headers.
 * ZERO static inline functions; ZERO mutable globals.
 */
#ifndef BS_SHOPKEEP_VERSION_H
#define BS_SHOPKEEP_VERSION_H

#include "bs_abi_version.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Parses strict 4-part "M.A.F.P" (each 0..65535) into `out`.
 * Returns BS_VER_COMPAT_OK (0) on success, BS_VER_COMPAT_ERR_INVALID on failure. */
int bs_shopkeep_version_parse(const char *str, bs_version_t *out);

/* Formats `v` as canonical "M.A.F.P" into `out` (returns 0 on success, -1 on error/overflow). */
int bs_shopkeep_version_format(const bs_version_t *v, char *out, size_t cap);

/* Evaluates whether `host` satisfies a consumer's minimum required `req` version under
 * Blacksmith Versioning Control (docs/VERSIONING.md):
 *   - BS_VER_COMPAT_OK (0):           host.M == req.M && host.A == req.A && host.F >= req.F
 *   - BS_VER_COMPAT_ERR_ABI_SPLIT:    host.M != req.M || host.A != req.A
 *   - BS_VER_COMPAT_ERR_FEATURE_MIN:  same M.A, but host.F < req.F
 *   - BS_VER_COMPAT_ERR_INVALID:      NULL argument */
int bs_shopkeep_version_check_compat(const bs_version_t *host, const bs_version_t *req);

/* Classifies `target_abi_gen` relative to `current_abi_gen` under BS_ABI_SUPPORT_WINDOW (2):
 *   - target == current                        -> BS_VER_SUPPORT_ACTIVE
 *   - target >  current                        -> BS_VER_SUPPORT_FUTURE
 *   - 0 < current - target < BS_ABI_SUPPORT_WINDOW -> BS_VER_SUPPORT_FEATURE_FROZE
 *   - current - target >= BS_ABI_SUPPORT_WINDOW    -> BS_VER_SUPPORT_EOL_LEGACY */
bs_version_support_t bs_shopkeep_version_support_state(uint32_t current_abi_gen,
                                                       uint32_t target_abi_gen);

#ifdef __cplusplus
}
#endif

#endif /* BS_SHOPKEEP_VERSION_H */
