/*
 * Blacksmith/forge/src/bs_forge_env.c
 * Single source of truth for Blacksmith Forge environment variable parsing.
 * Pure C23, ZERO mutable globals (Rule 6), ZERO engine/Metal/Vulkan dependencies.
 */
#include "bs_forge.h"
#include "bs_bellows_os.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int forge_strcasecmp_ascii(const char *a, const char *b) {
    while (*a && *b) {
        int ca = tolower((unsigned char)*a++);
        int cb = tolower((unsigned char)*b++);
        if (ca != cb) return ca - cb;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

int bs_forge_env_bool(const char *name, int default_val) {
    if (!name || !name[0]) return default_val ? 1 : 0;
    const char *v = bs_os_getenv(name);
    if (!v || !v[0]) return default_val ? 1 : 0;
    if (forge_strcasecmp_ascii(v, "0") == 0 ||
        forge_strcasecmp_ascii(v, "false") == 0 ||
        forge_strcasecmp_ascii(v, "no") == 0 ||
        forge_strcasecmp_ascii(v, "off") == 0) {
        return 0;
    }
    return 1;
}

uint32_t bs_forge_env_u32(const char *name, uint32_t default_val) {
    if (!name || !name[0]) return default_val;
    const char *v = bs_os_getenv(name);
    if (!v || !v[0]) return default_val;
    while (*v && isspace((unsigned char)*v)) v++;
    if (!*v || *v == '-') return default_val;
    errno = 0;
    char *end = NULL;
    unsigned long parsed = strtoul(v, &end, 10);
    if (end == v) return default_val;
    while (*end && isspace((unsigned char)*end)) end++;
    if (*end != '\0') return default_val;
    if (errno == ERANGE || parsed > (unsigned long)UINT32_MAX) return UINT32_MAX;
    return (uint32_t)parsed;
}

const char *bs_forge_env_path(const char *name) {
    if (!name || !name[0]) return NULL;
    const char *v = bs_os_getenv(name);
    return (v && v[0]) ? v : NULL;
}

uint32_t bs_forge_env_parse_f32_tuple(const char *val, float *out_vals, uint32_t max_vals) {
    if (!val || !val[0] || !out_vals || max_vals == 0u) return 0u;
    uint32_t parsed = 0u;
    const char *tok = val;
    for (uint32_t i = 0u; i < max_vals && tok; i++) {
        const char *col = strchr(tok, ':');
        if (*tok && *tok != ':') {
            char *end = NULL;
            float f = strtof(tok, &end);
            const char *chk = end;
            while (chk && (!col || chk < col) && (*chk == ' ' || *chk == '\t')) chk++;
            if (end != tok && isfinite(f) && (col ? (chk == col) : (*chk == '\0'))) {
                out_vals[i] = f;
                parsed++;
            }
        }
        tok = col ? (col + 1) : NULL;
    }
    return parsed;
}

typedef void (*forge_env_load_fn_t)(uint8_t *base, size_t dst_size, const bs_forge_env_spec_t *sp);

static void forge_env_load_bool_impl(uint8_t *base, size_t dst_size, const bs_forge_env_spec_t *sp, int invert) {
    if (sp->field_size != sizeof(int) || sizeof(int) > dst_size ||
        sp->offset > dst_size - sizeof(int) || (sp->offset % alignof(int)) != 0u) {
        return;
    }
    int v = bs_forge_env_bool(sp->name, sp->default_u32 != 0u ? 1 : 0);
    if (invert) v = !v;
    *(int *)(void *)(base + sp->offset) = v;
}

static void forge_env_load_bool(uint8_t *base, size_t dst_size, const bs_forge_env_spec_t *sp) {
    forge_env_load_bool_impl(base, dst_size, sp, 0);
}

static void forge_env_load_bool_inv(uint8_t *base, size_t dst_size, const bs_forge_env_spec_t *sp) {
    forge_env_load_bool_impl(base, dst_size, sp, 1);
}

static void forge_env_load_u32(uint8_t *base, size_t dst_size, const bs_forge_env_spec_t *sp) {
    if (sp->field_size != sizeof(uint32_t) || sizeof(uint32_t) > dst_size ||
        sp->offset > dst_size - sizeof(uint32_t) || (sp->offset % alignof(uint32_t)) != 0u) {
        return;
    }
    uint32_t v = bs_forge_env_u32(sp->name, sp->default_u32);
    if (sp->max_u32 > 0u && v > sp->max_u32) v = sp->max_u32;
    *(uint32_t *)(void *)(base + sp->offset) = v;
}

static void forge_env_load_path_buf(uint8_t *base, size_t dst_size, const bs_forge_env_spec_t *sp) {
    if (sp->field_size == 0u || sp->field_size > dst_size ||
        sp->offset > dst_size - sp->field_size) {
        return;
    }
    const char *src = bs_forge_env_path(sp->name);
    if (!src) src = sp->default_str;
    if (src && src[0]) {
        snprintf((char *)(base + sp->offset), sp->field_size, "%s", src);
    }
}

static const forge_env_load_fn_t kForgeEnvLoadOps[4] = {
    [BS_FORGE_ENV_BOOL]     = forge_env_load_bool,
    [BS_FORGE_ENV_BOOL_INV] = forge_env_load_bool_inv,
    [BS_FORGE_ENV_U32]      = forge_env_load_u32,
    [BS_FORGE_ENV_PATH_BUF] = forge_env_load_path_buf,
};

void bs_forge_env_load_table(void *dst_struct, size_t dst_size,
                             const bs_forge_env_spec_t *specs, uint32_t count) {
    if (!dst_struct || dst_size == 0u || !specs || count == 0u) return;
    uint8_t *base = (uint8_t *)dst_struct;
    for (uint32_t i = 0u; i < count; i++) {
        const bs_forge_env_spec_t *sp = &specs[i];
        if (sp->kind < (uint32_t)(sizeof(kForgeEnvLoadOps) / sizeof(kForgeEnvLoadOps[0])) &&
            kForgeEnvLoadOps[sp->kind]) {
            kForgeEnvLoadOps[sp->kind](base, dst_size, sp);
        }
    }
}
