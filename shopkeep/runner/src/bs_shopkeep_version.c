/*
 * Blacksmith/shopkeep/runner/src/bs_shopkeep_version.c
 * Sealed pure-C23 Bellows-only 4-part M.A.F.P version engine.
 *
 * ZERO mutable globals (Gate A6a), ZERO raw libc memory (Gate A21),
 * ZERO direct OS calls outside Bellows (Gate A27), all functions <= 80L (Gate A23).
 */
#include "bs_shopkeep_version.h"

#include "bs_bellows_mem_ops.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

static int ver_parse_u16_part(const char **cursor, uint16_t *out_part) {
    if (!cursor || !*cursor || !out_part) return 0;
    const char *p = *cursor;
    if (*p < '0' || *p > '9') return 0;
    uint32_t acc = 0u;
    while (*p >= '0' && *p <= '9') {
        acc = acc * 10u + (uint32_t)(*p - '0');
        if (acc > 65535u) return 0;
        p++;
    }
    *out_part = (uint16_t)acc;
    *cursor = p;
    return 1;
}

int bs_shopkeep_version_parse(const char *str, bs_version_t *out) {
    if (!str || !out) return BS_VER_COMPAT_ERR_INVALID;
    bs_version_t parsed;
    (void)bs_mem_zero(NULL, &parsed, sizeof(parsed));

    const char *p = str;
    while (*p == ' ' || *p == '\t') p++;

    uint16_t parts[4] = { 0u, 0u, 0u, 0u };
    for (uint32_t i = 0u; i < 4u; i++) {
        if (!ver_parse_u16_part(&p, &parts[i])) return BS_VER_COMPAT_ERR_INVALID;
        if (i < 3u) {
            if (*p != '.') return BS_VER_COMPAT_ERR_INVALID;
            p++;
        }
    }
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '\0') return BS_VER_COMPAT_ERR_INVALID;

    parsed.maturity = parts[0];
    parsed.abi      = parts[1];
    parsed.feature  = parts[2];
    parsed.fix      = parts[3];
    *out = parsed;
    return BS_VER_COMPAT_OK;
}

int bs_shopkeep_version_format(const bs_version_t *v, char *out, size_t cap) {
    if (!v || !out || cap == 0u) return BS_VER_COMPAT_ERR_INVALID;
    int n = snprintf(out, cap, "%u.%u.%u.%u",
                     (unsigned)v->maturity, (unsigned)v->abi,
                     (unsigned)v->feature, (unsigned)v->fix);
    if (n < 0 || (size_t)n >= cap) {
        out[0] = '\0';
        return BS_VER_COMPAT_ERR_INVALID;
    }
    return BS_VER_COMPAT_OK;
}

int bs_shopkeep_version_check_compat(const bs_version_t *host, const bs_version_t *req) {
    if (!host || !req) return BS_VER_COMPAT_ERR_INVALID;
    if (host->maturity != req->maturity || host->abi != req->abi) {
        return BS_VER_COMPAT_ERR_ABI_SPLIT;
    }
    if (host->feature < req->feature) {
        return BS_VER_COMPAT_ERR_FEATURE_MIN;
    }
    return BS_VER_COMPAT_OK;
}

bs_version_support_t bs_shopkeep_version_support_state(uint32_t current_abi_gen,
                                                       uint32_t target_abi_gen) {
    if (target_abi_gen == 0u || current_abi_gen == 0u) return BS_VER_SUPPORT_EOL_LEGACY;
    if (target_abi_gen > current_abi_gen) return BS_VER_SUPPORT_FUTURE;
    uint32_t age = current_abi_gen - target_abi_gen;
    if (age == 0u) return BS_VER_SUPPORT_ACTIVE;
    if (age < BS_ABI_SUPPORT_WINDOW) return BS_VER_SUPPORT_FEATURE_FROZE;
    return BS_VER_SUPPORT_EOL_LEGACY;
}
