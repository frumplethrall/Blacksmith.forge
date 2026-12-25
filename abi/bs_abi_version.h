/*
 * Blacksmith/abi/bs_abi_version.h
 * Header-only pure-C23 single source of truth for Blacksmith's 4-part version
 * (M.A.F.P) and ABI generation lifecycle metadata.
 *
 * Versioning Control (docs/VERSIONING.md):
 *   - M (BS_VER_MATURITY): Owner-declared iteration feature-complete / major rewrite.
 *   - A (BS_VER_ABI):      Breaking ABI removal (feature-freezes prior line; clean split).
 *   - F (BS_VER_FEATURE):  Backwards-compatible ABI addition (minimum floor for new callers).
 *   - P (BS_VER_FIX):      Drop-in bug fix or internal change (zero ABI change).
 *   - BS_ABI_SUPPORT_WINDOW = 2u: Active generation + 1 prior feature-frozen line
 *     (major bug fixes only); older generations (current - old >= 2) are Legacy / EOL.
 *
 * Rev 25 abi/ invariants:
 *   - Pure C23 header-only: ZERO functions, ZERO state, ZERO Metal, ZERO OS calls.
 *   - Includes ONLY C standard headers (<stdint.h>).
 */
#ifndef BS_ABI_VERSION_H
#define BS_ABI_VERSION_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_VER_MATURITY        0u
#define BS_VER_ABI             4u
#define BS_VER_FEATURE         5u
#define BS_VER_FIX             0u
#define BS_VER_STRING          "0.4.5.0"

/* Monotonic positive Mach-O / runtime ABI generation (>= 1; bumps on M or A split). */
#define BS_ABI_GEN             4u

/* Supported ABI generation window: current active + 1 prior feature-frozen line. */
#define BS_ABI_SUPPORT_WINDOW  2u

/* Compact 8/8/8/8 bit-packed representation of M.A.F.P for 32-bit version comparisons. */
#define BS_VER_PACK4(m, a, f, p)                                               \
    ((((uint32_t)(m) & 0xFFu) << 24) | (((uint32_t)(a) & 0xFFu) << 16) |       \
     (((uint32_t)(f) & 0xFFu) << 8)  | ((uint32_t)(p) & 0xFFu))

/* Full-width 4-part M.A.F.P version tuple (zero 8-bit overflow on large F or P). */
typedef struct bs_version {
    uint16_t maturity;
    uint16_t abi;
    uint16_t feature;
    uint16_t fix;
} bs_version_t;

/* Runtime version & ABI lifecycle snapshot returned by bs_host_get_version(). */
typedef struct bs_version_info {
    uint32_t     size;
    bs_version_t ver;
    uint32_t     abi_gen;
    uint32_t     support_window;
    char         text[32];
} bs_version_info_t;

/* Result codes returned by bs_shopkeep_version_check_compat(). */
typedef enum bs_version_compat {
    BS_VER_COMPAT_OK              =  0, /* Same M.A ABI generation and host.F >= req.F */
    BS_VER_COMPAT_ERR_INVALID     = -1, /* NULL argument or malformed version */
    BS_VER_COMPAT_ERR_ABI_SPLIT   = -2, /* Different M or A (clean ABI split) */
    BS_VER_COMPAT_ERR_FEATURE_MIN = -3, /* Same M.A, but host.F < req.F (needs newer SDK) */
} bs_version_compat_t;

/* Maintenance lifecycle classification returned by bs_shopkeep_version_support_state(). */
typedef enum bs_version_support {
    BS_VER_SUPPORT_ACTIVE        = 0, /* Current active ABI generation (features + fixes) */
    BS_VER_SUPPORT_FEATURE_FROZE = 1, /* Prior ABI generation (feature-frozen; major bug fixes) */
    BS_VER_SUPPORT_EOL_LEGACY    = 2, /* current_gen - target_gen >= BS_ABI_SUPPORT_WINDOW */
    BS_VER_SUPPORT_FUTURE        = 3, /* target_gen > current_gen (newer than running host) */
} bs_version_support_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_ABI_VERSION_H */
