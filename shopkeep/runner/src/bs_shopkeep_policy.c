/*
 * Blacksmith/shopkeep/runner/src/bs_shopkeep_policy.c
 * Sealed opaque pure-C23 Patron Load Authority (`patrons.conf`) parser & store.
 *
 * ZERO mutable globals (Gate A6a), ZERO raw libc file/mem primitives (Gate A21),
 * ZERO Forge/Core/OS dependencies outside Bellows (Gate A27).
 */
#include "bs_shopkeep_policy.h"

#include "bs_bellows_lock.h"
#include "bs_bellows_os.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define BS_POLICY_MAX_ENTRIES   64u
#define BS_POLICY_MAX_PINS      32u
#define BS_POLICY_FILE_MAX_SIZE 65536u

typedef struct bs_policy_pin {
    char cap_name[BS_POLICY_CAP_MAX];
    char patron[BS_POLICY_NAME_MAX];
} bs_policy_pin_t;

struct bs_shopkeep_policy {
    bs_mem_t       *host_mem;
    bs_lock_t       lock;
    uint32_t        ordered_count;
    uint32_t        disabled_count;
    uint32_t        pin_count;
    char            ordered[BS_POLICY_MAX_ENTRIES][BS_POLICY_NAME_MAX];
    char            disabled[BS_POLICY_MAX_ENTRIES][BS_POLICY_NAME_MAX];
    bs_policy_pin_t pins[BS_POLICY_MAX_PINS];
};

static int pol_is_space(char ch) {
    return (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') ? 1 : 0;
}

static void pol_copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    if (n > 0u) (void)bs_mem_copy(NULL, dst, cap, src, n);
    dst[n] = '\0';
}

static void pol_lower_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = 0u;
    while (src[n] && n + 1u < cap) {
        char ch = src[n];
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + ('a' - 'A'));
        dst[n++] = ch;
    }
    dst[n] = '\0';
}

int bs_shopkeep_policy_normalize(const char *raw, char *out, size_t cap) {
    if (!out || cap == 0u) return 0;
    out[0] = '\0';
    if (!raw || !raw[0]) return 0;

    size_t rlen = strlen(raw);
    while (rlen > 0u && (raw[rlen - 1u] == '/' || raw[rlen - 1u] == '\\')) rlen--;
    if (rlen == 0u) return 0;

    size_t bstart = 0u;
    for (size_t i = 0u; i < rlen; i++) {
        if (raw[i] == '/' || raw[i] == '\\') bstart = i + 1u;
    }
    char tmp[64];
    size_t n = 0u;
    for (size_t i = bstart; i < rlen && n + 1u < sizeof(tmp); i++) {
        char ch = raw[i];
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + ('a' - 'A'));
        tmp[n++] = ch;
    }
    tmp[n] = '\0';

    if (n > 7u && strcmp(tmp + n - 7u, ".patron") == 0) {
        n -= 7u;
        tmp[n] = '\0';
    } else if (n > 7u && strcmp(tmp + n - 7u, ".bsmith") == 0) {
        n -= 7u;
        tmp[n] = '\0';
    } else if (n > 6u && strcmp(tmp + n - 6u, ".dylib") == 0) {
        n -= 6u;
        tmp[n] = '\0';
    } else if (n > 3u && strcmp(tmp + n - 3u, ".so") == 0) {
        n -= 3u;
        tmp[n] = '\0';
    }
    if (n > 2u) {
        size_t i = n;
        while (i > 0u && tmp[i - 1u] >= '0' && tmp[i - 1u] <= '9') i--;
        if (i < n && i >= 2u && tmp[i - 1u] == 'v' && tmp[i - 2u] == '.') {
            n = i - 2u;
            tmp[n] = '\0';
        }
    }
    const char *start = tmp;
    if (n > 7u && strncmp(start, "patron_", 7u) == 0) start += 7u;
    else if (n > 2u && strncmp(start, "p_", 2u) == 0) start += 2u;

    if (!start[0]) return 0;
    pol_copy_str(out, cap, start);
    return 1;
}

static void pol_add_list_locked(char arr[][BS_POLICY_NAME_MAX], uint32_t *cnt, const char *norm) {
    if (!norm || !norm[0] || *cnt >= BS_POLICY_MAX_ENTRIES) return;
    for (uint32_t i = 0u; i < *cnt; i++) {
        if (strcmp(arr[i], norm) == 0) return;
    }
    pol_copy_str(arr[*cnt], BS_POLICY_NAME_MAX, norm);
    (*cnt)++;
}

static void pol_remove_list_locked(char arr[][BS_POLICY_NAME_MAX], uint32_t *cnt, const char *norm) {
    for (uint32_t i = 0u; i < *cnt; i++) {
        if (strcmp(arr[i], norm) == 0) {
            for (uint32_t j = i + 1u; j < *cnt; j++) {
                (void)bs_mem_copy(NULL, arr[j - 1u], BS_POLICY_NAME_MAX, arr[j], BS_POLICY_NAME_MAX);
            }
            (*cnt)--;
            return;
        }
    }
}

static void pol_add_pin_locked(bs_shopkeep_policy_t *pol, const char *cap_str, const char *val_str) {
    char cap_low[BS_POLICY_CAP_MAX];
    char norm[BS_POLICY_NAME_MAX];
    pol_lower_copy(cap_low, sizeof(cap_low), cap_str);
    if (!cap_low[0] || !bs_shopkeep_policy_normalize(val_str, norm, sizeof(norm))) return;
    for (uint32_t i = 0u; i < pol->pin_count; i++) {
        if (strcmp(pol->pins[i].cap_name, cap_low) == 0) {
            pol_copy_str(pol->pins[i].patron, sizeof(pol->pins[i].patron), norm);
            return;
        }
    }
    if (pol->pin_count >= BS_POLICY_MAX_PINS) return;
    pol_copy_str(pol->pins[pol->pin_count].cap_name, sizeof(pol->pins[0].cap_name), cap_low);
    pol_copy_str(pol->pins[pol->pin_count].patron, sizeof(pol->pins[0].patron), norm);
    pol->pin_count++;
}

static void pol_trim_slice(const char *src, size_t len, char *out, size_t cap) {
    size_t a = 0u, b = len;
    while (a < b && pol_is_space(src[a])) a++;
    while (b > a && pol_is_space(src[b - 1u])) b--;
    size_t n = b - a;
    if (n >= cap) n = cap - 1u;
    if (n > 0u) (void)bs_mem_copy(NULL, out, cap, src + a, n);
    out[n] = '\0';
}

static void pol_parse_line_locked(bs_shopkeep_policy_t *pol, const char *line, size_t len) {
    for (size_t i = 0u; i < len; i++) {
        if (line[i] == '#' || (line[i] == '/' && i + 1u < len && line[i + 1u] == '/')) {
            len = i;
            break;
        }
    }
    char trimmed[160];
    pol_trim_slice(line, len, trimmed, sizeof(trimmed));
    if (!trimmed[0]) return;

    char *eq = strchr(trimmed, '=');
    if (eq) {
        char lhs[BS_POLICY_CAP_MAX], rhs[64];
        pol_trim_slice(trimmed, (size_t)(eq - trimmed), lhs, sizeof(lhs));
        pol_trim_slice(eq + 1, strlen(eq + 1), rhs, sizeof(rhs));
        const char *cap_key = (strncmp(lhs, "cap:", 4u) == 0) ? (lhs + 4) : lhs;
        while (*cap_key && pol_is_space(*cap_key)) cap_key++;
        pol_add_pin_locked(pol, cap_key, rhs);
        return;
    }

    int is_disable = (trimmed[0] == '-' || trimmed[0] == '!') ? 1 : 0;
    const char *raw = is_disable ? (trimmed + 1) : trimmed;
    while (*raw && pol_is_space(*raw)) raw++;
    char norm[BS_POLICY_NAME_MAX];
    if (!bs_shopkeep_policy_normalize(raw, norm, sizeof(norm))) return;

    if (is_disable) {
        pol_remove_list_locked(pol->ordered, &pol->ordered_count, norm);
        pol_add_list_locked(pol->disabled, &pol->disabled_count, norm);
    } else {
        pol_remove_list_locked(pol->disabled, &pol->disabled_count, norm);
        pol_add_list_locked(pol->ordered, &pol->ordered_count, norm);
    }
}

bs_shopkeep_policy_t *bs_shopkeep_policy_create(bs_mem_t *host_mem) {
    bs_shopkeep_policy_t *pol = (bs_shopkeep_policy_t *)bs_mem_host_calloc(host_mem, 1u, sizeof(*pol));
    if (!pol) return NULL;
    pol->host_mem = host_mem;
    pol->lock     = (bs_lock_t)BS_LOCK_INIT;
    return pol;
}

void bs_shopkeep_policy_destroy(bs_shopkeep_policy_t *pol) {
    if (!pol) return;
    bs_mem_t *hm = pol->host_mem;
    bs_mem_host_free(hm, pol);
}

int bs_shopkeep_policy_load_file(bs_shopkeep_policy_t *pol, const char *conf_path) {
    if (!pol || !conf_path || !conf_path[0]) return BS_POLICY_ERR_INVALID;
    size_t len = 0u;
    char *buf = (char *)bs_os_read_file_alloc(NULL, conf_path, BS_POLICY_FILE_MAX_SIZE, &len);
    if (!buf) return BS_POLICY_ERR_NOENT;

    bs_lock_lock(&pol->lock);
    pol->ordered_count  = 0u;
    pol->disabled_count = 0u;
    pol->pin_count      = 0u;
    size_t pos = 0u;
    while (pos < len) {
        size_t start = pos;
        while (pos < len && buf[pos] != '\n') pos++;
        pol_parse_line_locked(pol, buf + start, pos - start);
        if (pos < len && buf[pos] == '\n') pos++;
    }
    bs_lock_unlock(&pol->lock);
    bs_mem_host_free(NULL, buf);
    return BS_POLICY_OK;
}

int bs_shopkeep_policy_set_ordered(bs_shopkeep_policy_t *pol,
                                   const char *const *ordered_patrons, uint32_t count) {
    if (!pol || (count > 0u && !ordered_patrons)) return BS_POLICY_ERR_INVALID;
    bs_lock_lock(&pol->lock);
    pol->ordered_count = 0u;
    for (uint32_t i = 0u; i < count; i++) {
        char norm[BS_POLICY_NAME_MAX];
        if (bs_shopkeep_policy_normalize(ordered_patrons[i], norm, sizeof(norm))) {
            pol_remove_list_locked(pol->disabled, &pol->disabled_count, norm);
            pol_add_list_locked(pol->ordered, &pol->ordered_count, norm);
        }
    }
    bs_lock_unlock(&pol->lock);
    return BS_POLICY_OK;
}

int bs_shopkeep_policy_is_disabled(const bs_shopkeep_policy_t *pol, const char *raw_name) {
    if (!pol || !raw_name || !raw_name[0]) return 0;
    char norm[BS_POLICY_NAME_MAX];
    if (!bs_shopkeep_policy_normalize(raw_name, norm, sizeof(norm))) return 0;
    bs_shopkeep_policy_t *mp = (bs_shopkeep_policy_t *)pol;
    int dis = 0;
    bs_lock_lock(&mp->lock);
    for (uint32_t i = 0u; i < mp->disabled_count; i++) {
        if (strcmp(mp->disabled[i], norm) == 0) { dis = 1; break; }
    }
    bs_lock_unlock(&mp->lock);
    return dis;
}

uint32_t bs_shopkeep_policy_rank(const bs_shopkeep_policy_t *pol, const char *raw_name) {
    if (!pol || !raw_name || !raw_name[0]) return UINT32_MAX;
    char norm[BS_POLICY_NAME_MAX];
    if (!bs_shopkeep_policy_normalize(raw_name, norm, sizeof(norm))) return UINT32_MAX;
    bs_shopkeep_policy_t *mp = (bs_shopkeep_policy_t *)pol;
    uint32_t rank = UINT32_MAX;
    bs_lock_lock(&mp->lock);
    for (uint32_t i = 0u; i < mp->ordered_count; i++) {
        if (strcmp(mp->ordered[i], norm) == 0) { rank = i; break; }
    }
    bs_lock_unlock(&mp->lock);
    return rank;
}

int bs_shopkeep_policy_get_pin(const bs_shopkeep_policy_t *pol, const char *cap_name,
                               char *out_patron, size_t cap) {
    if (out_patron && cap > 0u) out_patron[0] = '\0';
    if (!pol || !cap_name || !cap_name[0]) return 0;
    char cap_low[BS_POLICY_CAP_MAX];
    pol_lower_copy(cap_low, sizeof(cap_low), cap_name);
    bs_shopkeep_policy_t *mp = (bs_shopkeep_policy_t *)pol;
    int found = 0;
    bs_lock_lock(&mp->lock);
    for (uint32_t i = 0u; i < mp->pin_count; i++) {
        if (strcmp(mp->pins[i].cap_name, cap_low) == 0) {
            if (out_patron && cap > 0u) pol_copy_str(out_patron, cap, mp->pins[i].patron);
            found = 1;
            break;
        }
    }
    bs_lock_unlock(&mp->lock);
    return found;
}

uint32_t bs_shopkeep_policy_ordered_count(const bs_shopkeep_policy_t *pol) {
    if (!pol) return 0u;
    bs_shopkeep_policy_t *mp = (bs_shopkeep_policy_t *)pol;
    bs_lock_lock(&mp->lock);
    uint32_t n = mp->ordered_count;
    bs_lock_unlock(&mp->lock);
    return n;
}

int bs_shopkeep_policy_ordered_at(const bs_shopkeep_policy_t *pol, uint32_t idx,
                                  char *out_patron, size_t cap) {
    if (out_patron && cap > 0u) out_patron[0] = '\0';
    if (!pol || !out_patron || cap == 0u) return BS_POLICY_ERR_INVALID;
    bs_shopkeep_policy_t *mp = (bs_shopkeep_policy_t *)pol;
    int rc = BS_POLICY_ERR_NOENT;
    bs_lock_lock(&mp->lock);
    if (idx < mp->ordered_count) {
        pol_copy_str(out_patron, cap, mp->ordered[idx]);
        rc = BS_POLICY_OK;
    }
    bs_lock_unlock(&mp->lock);
    return rc;
}

uint32_t bs_shopkeep_policy_pin_count(const bs_shopkeep_policy_t *pol) {
    if (!pol) return 0u;
    bs_shopkeep_policy_t *mp = (bs_shopkeep_policy_t *)pol;
    bs_lock_lock(&mp->lock);
    uint32_t n = mp->pin_count;
    bs_lock_unlock(&mp->lock);
    return n;
}

int bs_shopkeep_policy_pin_at(const bs_shopkeep_policy_t *pol, uint32_t idx,
                              char *out_cap, size_t cap_sz,
                              char *out_patron, size_t pat_sz) {
    if (out_cap && cap_sz > 0u) out_cap[0] = '\0';
    if (out_patron && pat_sz > 0u) out_patron[0] = '\0';
    if (!pol) return BS_POLICY_ERR_INVALID;
    bs_shopkeep_policy_t *mp = (bs_shopkeep_policy_t *)pol;
    int rc = BS_POLICY_ERR_NOENT;
    bs_lock_lock(&mp->lock);
    if (idx < mp->pin_count) {
        if (out_cap && cap_sz > 0u) pol_copy_str(out_cap, cap_sz, mp->pins[idx].cap_name);
        if (out_patron && pat_sz > 0u) pol_copy_str(out_patron, pat_sz, mp->pins[idx].patron);
        rc = BS_POLICY_OK;
    }
    bs_lock_unlock(&mp->lock);
    return rc;
}

int bs_shopkeep_app_data_dir(char *out_dir, size_t cap) {
    if (!out_dir || cap == 0u) return BS_POLICY_ERR_INVALID;
    out_dir[0] = '\0';
    const char *env_dir = bs_os_getenv("BLACKSMITH_APP_DATA_DIR");
    if (env_dir && env_dir[0] != '\0') {
        pol_copy_str(out_dir, cap, env_dir);
        size_t n = strlen(out_dir);
        while (n > 1u && out_dir[n - 1u] == '/') out_dir[--n] = '\0';
        return BS_POLICY_OK;
    }
    const char *home = bs_os_getenv("HOME");
    if (!home || home[0] == '\0') return BS_POLICY_ERR_NOENT;
    size_t hlen = strlen(home);
    while (hlen > 1u && home[hlen - 1u] == '/') hlen--;
    int n = snprintf(out_dir, cap, "%.*s/Library/Application Support/Blacksmith",
                     (int)hlen, home);
    if (n <= 0 || (size_t)n >= cap) {
        out_dir[0] = '\0';
        return BS_POLICY_ERR_INVALID;
    }
    return BS_POLICY_OK;
}

int bs_shopkeep_policy_resolve_path(const char *build_dir, char *out_path, size_t cap) {
    if (!out_path || cap == 0u) return BS_POLICY_ERR_INVALID;
    out_path[0] = '\0';
    const char *env_conf = bs_os_getenv("BLACKSMITH_PATRONS_CONF");
    if (env_conf && env_conf[0] != '\0') {
        pol_copy_str(out_path, cap, env_conf);
        return BS_POLICY_OK;
    }

    char app_data[512];
    if (bs_shopkeep_app_data_dir(app_data, sizeof(app_data)) == BS_POLICY_OK) {
        char cand[640];
        int n = snprintf(cand, sizeof(cand), "%s/Config/patrons.conf", app_data);
        bs_os_stat_t st;
        if (n > 0 && (size_t)n < sizeof(cand) && bs_os_stat(cand, &st) == 0 && !st.is_dir) {
            if (bs_os_realpath(cand, out_path, cap) != 0) pol_copy_str(out_path, cap, cand);
            return BS_POLICY_OK;
        }
    }

    int allow_build = (build_dir && build_dir[0] != '\0' &&
                       strstr(build_dir, ".app/Contents/Resources") == NULL) ? 1 : 0;
    static const char *const kRelCands[3] = {
        "%s/../patrons.conf",
        "%s/../../patrons.conf",
        "%s/../shopkeep/runner/patrons.conf",
    };
    for (size_t i = 0u; i < 3u; i++) {
        char cand[1024];
        int n = allow_build ? snprintf(cand, sizeof(cand), kRelCands[i], build_dir) : 0;
        if (n <= 0 || (size_t)n >= sizeof(cand)) continue;
        bs_os_stat_t st;
        if (bs_os_stat(cand, &st) == 0 && !st.is_dir) {
            if (bs_os_realpath(cand, out_path, cap) != 0) pol_copy_str(out_path, cap, cand);
            return BS_POLICY_OK;
        }
    }
    return BS_POLICY_ERR_NOENT;
}
