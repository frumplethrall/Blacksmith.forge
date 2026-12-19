/*
 * Blacksmith/shopkeep/runner/include/bs_shopkeep_cap_check.h
 * Sealed pure-C23 pre-launch Patron capability checker owned by Shopkeep.
 *
 * Maps statically probed PE graphics API bits (`bs_pe_api_bits_t`) to required
 * Patron capabilities (`driver.d3d9`, `driver.d3d10`, `driver.d3d11`,
 * `driver.d3d12`, `driver.vk`), scans installed `.patron`/`.dylib` manifests
 * without `dlopen`, evaluates transitive `requires` chains and `patrons.conf`
 * disable policy, and reports missing vs disabled capabilities.
 *
 * ZERO Forge/Core/Window/Metal/AppKit headers, ZERO static inline, ZERO globals.
 */
#ifndef BS_SHOPKEEP_CAP_CHECK_H
#define BS_SHOPKEEP_CAP_CHECK_H

#include "bs_shopkeep_policy.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_CAP_CHECK_OK          0
#define BS_CAP_CHECK_MISSING     1
#define BS_CAP_CHECK_ERR_INVALID (-1)
#define BS_CAP_CHECK_MAX_GAPS    16u

typedef struct bs_cap_gap {
    char api_label[32];     /* Human-readable API name (e.g. "DirectX 9", "DirectX 12", "Vulkan") */
    char capability[64];    /* Missing or disabled capability (e.g. "driver.d3d9", "driver.vk") */
    char via_patron[32];    /* Non-empty if required transitively by an enabled Patron (e.g. "dxvk") */
    char disabled_stem[32]; /* Non-empty if installed Patron provides it but is disabled in patrons.conf */
} bs_cap_gap_t;

typedef struct bs_cap_check_result {
    uint32_t     required_count;    /* Number of required graphics API capabilities probed from PE */
    uint32_t     missing_count;     /* Gaps with no installed provider */
    uint32_t     disabled_count;    /* Gaps whose installed provider is disabled in patrons.conf */
    int          overlay_installed; /* 1 if an enabled Patron provides "feature.overlay" (advisory only) */
    uint32_t     gap_count;
    bs_cap_gap_t gaps[BS_CAP_CHECK_MAX_GAPS];
} bs_cap_check_result_t;

/* Evaluates PE API bits against installed Patrons in `patrons_dir` and `pol` (optional).
 * Returns BS_CAP_CHECK_OK when satisfied, BS_CAP_CHECK_MISSING when one or more required
 * capabilities are missing or disabled, or BS_CAP_CHECK_ERR_INVALID on bad output ptr. */
int bs_shopkeep_cap_check(uint32_t pe_api_mask, const char *patrons_dir,
                          const bs_shopkeep_policy_t *pol, bs_cap_check_result_t *out);

/* Formats a concise, human-readable warning message describing all missing/disabled gaps. */
void bs_shopkeep_cap_format_summary(const bs_cap_check_result_t *res,
                                    char *out_buf, size_t cap);

/* Formats comma-separated API labels, missing capabilities, and disabled capabilities
 * suitable for passing to Blacksmith.app `--warn-missing-cap`. */
void bs_shopkeep_cap_format_csv(const bs_cap_check_result_t *res,
                                char *apis_buf, size_t apis_cap,
                                char *missing_buf, size_t missing_cap,
                                char *disabled_buf, size_t disabled_cap);

#ifdef __cplusplus
}
#endif

#endif /* BS_SHOPKEEP_CAP_CHECK_H */
