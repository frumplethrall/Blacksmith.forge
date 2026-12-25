/*
 * Blacksmith/forge/src/bs_forge_caps.c
 * Sealed opaque pure-C23 unified capability & provider registry for Blacksmith Forge.
 *
 * ZERO mutable globals, ZERO raw libc heap/mem primitives, ZERO direct OS calls
 * (uses Bellows bs_lock_t + bs_bellows_mem_ops.h). Maintains entries sorted by:
 *   1. explicit per-capability pin (cap:<name> = <patron>)
 *   2. user Patron Load Authority order (0 = top of patrons.conf; UINT32_MAX = unranked)
 *   3. priority DESC (BS_CAP_PRIO_*)
 *   4. impl_version DESC
 *   5. seq ASC
 */
#include "bs_forge_caps.h"
#include "bs_bellows_lock.h"

#include <string.h>

#define BS_FORGE_MAX_CAPS        128u
#define BS_FORGE_MAX_OWNERS       64u
#define BS_FORGE_MAX_AUTH         64u
#define BS_FORGE_MAX_PINS         32u
#define BS_FORGE_PATRON_NAME_MAX  32u

typedef struct forge_cap_entry {
    bs_cap_info_v1_t info;
    uint64_t         seq;
    char             owner_patron[BS_FORGE_PATRON_NAME_MAX];
} forge_cap_entry_t;

typedef struct forge_owner_map {
    uint32_t owner_id;
    char     patron[BS_FORGE_PATRON_NAME_MAX];
} forge_owner_map_t;

typedef struct forge_cap_pin {
    char cap_name[BS_CAP_NAME_MAX];
    char patron[BS_FORGE_PATRON_NAME_MAX];
} forge_cap_pin_t;

struct bs_forge_caps {
    bs_mem_t          *mem;
    bs_lock_t          lock;
    uint32_t           count;
    uint32_t           owner_count;
    uint32_t           auth_count;
    uint32_t           pin_count;
    uint64_t           next_seq;
    forge_cap_entry_t  entries[BS_FORGE_MAX_CAPS];
    forge_owner_map_t  owners[BS_FORGE_MAX_OWNERS];
    char               auth_patrons[BS_FORGE_MAX_AUTH][BS_FORGE_PATRON_NAME_MAX];
    forge_cap_pin_t    pins[BS_FORGE_MAX_PINS];
};

static int cap_domain_valid(uint32_t domain) {
    return (domain >= BS_CAP_DOMAIN_CAST && domain <= BS_CAP_DOMAIN_FEATURE) ? 1 : 0;
}

static void cap_copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t len = strlen(src);
    if (len >= cap) len = cap - 1u;
    if (len > 0u) (void)bs_mem_copy(NULL, dst, cap, src, len);
    dst[len] = '\0';
}

static int cap_normalize_patron(const char *raw, char *out, size_t cap) {
    if (!out || cap == 0u) return 0;
    out[0] = '\0';
    if (!raw || !raw[0]) return 0;

    const char *base = raw;
    for (const char *p = raw; *p; p++) {
        if (*p == '/' || *p == '\\') base = p + 1;
    }
    char tmp[64];
    size_t n = 0u;
    while (base[n] && n + 1u < sizeof(tmp)) {
        char ch = base[n];
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + ('a' - 'A'));
        tmp[n++] = ch;
    }
    tmp[n] = '\0';

    if (n > 6u && strcmp(tmp + n - 6u, ".dylib") == 0) {
        n -= 6u;
        tmp[n] = '\0';
    } else if (n > 3u && strcmp(tmp + n - 3u, ".so") == 0) {
        n -= 3u;
        tmp[n] = '\0';
    }
    /* Strip trailing ".v<digits>" version tag (e.g. "dxvk.v1" -> "dxvk"). */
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
    cap_copy_str(out, cap, start);
    return 1;
}

static int cap_entry_pin_match_locked(const bs_forge_caps_t *c, const forge_cap_entry_t *e) {
    char norm_prov[BS_FORGE_PATRON_NAME_MAX];
    int has_norm = 0;
    if (!e->owner_patron[0]) {
        has_norm = cap_normalize_patron(e->info.provider_name, norm_prov, sizeof(norm_prov));
    }
    for (uint32_t i = 0u; i < c->pin_count; i++) {
        if (strcmp(c->pins[i].cap_name, e->info.cap_name) != 0) continue;
        if (e->owner_patron[0] && strcmp(c->pins[i].patron, e->owner_patron) == 0) return 1;
        if (!e->owner_patron[0]) {
            if (has_norm && strcmp(c->pins[i].patron, norm_prov) == 0) return 1;
            if (strcmp(c->pins[i].patron, e->info.provider_name) == 0) return 1;
        }
    }
    return 0;
}

static uint32_t cap_entry_auth_rank_locked(const bs_forge_caps_t *c, const forge_cap_entry_t *e) {
    if (!e->owner_patron[0]) return UINT32_MAX;
    for (uint32_t i = 0u; i < c->auth_count; i++) {
        if (strcmp(c->auth_patrons[i], e->owner_patron) == 0) return i;
    }
    return UINT32_MAX;
}

static int cap_entry_ranks_higher_locked(const bs_forge_caps_t *c,
                                         const forge_cap_entry_t *a,
                                         const forge_cap_entry_t *b) {
    int pa = cap_entry_pin_match_locked(c, a);
    int pb = cap_entry_pin_match_locked(c, b);
    if (pa != pb) return (pa > pb) ? 1 : 0;

    uint32_t ra = cap_entry_auth_rank_locked(c, a);
    uint32_t rb = cap_entry_auth_rank_locked(c, b);
    if (ra != rb) return (ra < rb) ? 1 : 0;

    if (a->info.priority != b->info.priority) {
        return (a->info.priority > b->info.priority) ? 1 : 0;
    }
    if (a->info.impl_version != b->info.impl_version) {
        return (a->info.impl_version > b->info.impl_version) ? 1 : 0;
    }
    return (a->seq < b->seq) ? 1 : 0;
}

static void cap_resort_locked(bs_forge_caps_t *c) {
    for (uint32_t i = 1u; i < c->count; i++) {
        forge_cap_entry_t key = c->entries[i];
        uint32_t j = i;
        while (j > 0u && cap_entry_ranks_higher_locked(c, &key, &c->entries[j - 1u])) {
            c->entries[j] = c->entries[j - 1u];
            j--;
        }
        c->entries[j] = key;
    }
}

static void cap_lookup_owner_patron_locked(const bs_forge_caps_t *c, uint32_t owner_id,
                                           char *out, size_t cap) {
    if (!out || cap == 0u) return;
    out[0] = '\0';
    if (owner_id == 0u) return;
    for (uint32_t i = 0u; i < c->owner_count; i++) {
        if (c->owners[i].owner_id == owner_id) {
            cap_copy_str(out, cap, c->owners[i].patron);
            return;
        }
    }
}

bs_forge_caps_t *bs_forge_caps_create(bs_mem_t *mem) {
    bs_forge_caps_t *c = (bs_forge_caps_t *)bs_mem_host_calloc(mem, 1u, sizeof(*c));
    if (!c) return NULL;
    c->mem  = mem;
    c->lock = (bs_lock_t)BS_LOCK_INIT;
    return c;
}

void bs_forge_caps_destroy(bs_forge_caps_t *c) {
    if (!c) return;
    bs_mem_t *mem = c->mem;
    bs_mem_host_free(mem, c);
}

void bs_forge_caps_bind_owner(bs_forge_caps_t *c, uint32_t owner_service_id,
                              const char *owner_name_or_null) {
    if (!c || owner_service_id == 0u || !owner_name_or_null || !owner_name_or_null[0]) return;
    char norm[BS_FORGE_PATRON_NAME_MAX];
    if (!cap_normalize_patron(owner_name_or_null, norm, sizeof(norm))) return;

    bs_lock_lock(&c->lock);
    int found = 0;
    for (uint32_t i = 0u; i < c->owner_count; i++) {
        if (c->owners[i].owner_id == owner_service_id) {
            cap_copy_str(c->owners[i].patron, sizeof(c->owners[i].patron), norm);
            found = 1;
            break;
        }
    }
    if (!found && c->owner_count < BS_FORGE_MAX_OWNERS) {
        c->owners[c->owner_count].owner_id = owner_service_id;
        cap_copy_str(c->owners[c->owner_count].patron,
                     sizeof(c->owners[c->owner_count].patron), norm);
        c->owner_count++;
    }
    int refreshed = 0;
    for (uint32_t i = 0u; i < c->count; i++) {
        if (c->entries[i].info.owner_service_id == owner_service_id) {
            cap_copy_str(c->entries[i].owner_patron, sizeof(c->entries[i].owner_patron), norm);
            refreshed = 1;
        }
    }
    if (refreshed) cap_resort_locked(c);
    bs_lock_unlock(&c->lock);
}

int bs_forge_caps_register(bs_forge_caps_t *c, uint32_t owner_service_id,
                           const bs_cap_desc_v1_t *desc) {
    if (!c || !desc || desc->size < (uint32_t)sizeof(bs_cap_desc_v1_t) ||
        !cap_domain_valid(desc->domain) || !desc->cap_name || !desc->cap_name[0] ||
        !desc->provider_name || !desc->provider_name[0] || !desc->service_ptr ||
        strlen(desc->cap_name) >= BS_CAP_NAME_MAX ||
        strlen(desc->provider_name) >= BS_CAP_NAME_MAX) {
        return BS_FORGE_ERR_INVALID;
    }

    forge_cap_entry_t ent;
    (void)bs_mem_zero(c->mem, &ent, sizeof(ent));
    ent.info.domain           = desc->domain;
    ent.info.impl_version     = desc->impl_version;
    ent.info.priority         = desc->priority;
    ent.info.abi_version      = desc->abi_version;
    ent.info.flags            = desc->flags;
    ent.info.owner_service_id = owner_service_id;
    ent.info.service_ptr      = desc->service_ptr;
    cap_copy_str(ent.info.cap_name, sizeof(ent.info.cap_name), desc->cap_name);
    cap_copy_str(ent.info.provider_name, sizeof(ent.info.provider_name), desc->provider_name);

    bs_lock_lock(&c->lock);
    if (c->count >= BS_FORGE_MAX_CAPS) {
        bs_lock_unlock(&c->lock);
        return BS_FORGE_ERR_FULL;
    }
    for (uint32_t i = 0u; i < c->count; i++) {
        const bs_cap_info_v1_t *cur = &c->entries[i].info;
        if (cur->owner_service_id == owner_service_id &&
            cur->domain == ent.info.domain &&
            strcmp(cur->cap_name, ent.info.cap_name) == 0 &&
            strcmp(cur->provider_name, ent.info.provider_name) == 0) {
            bs_lock_unlock(&c->lock);
            return BS_FORGE_ERR_DUP_ID;
        }
    }
    cap_lookup_owner_patron_locked(c, owner_service_id, ent.owner_patron, sizeof(ent.owner_patron));
    ent.seq = ++c->next_seq;
    uint32_t pos = c->count;
    while (pos > 0u && cap_entry_ranks_higher_locked(c, &ent, &c->entries[pos - 1u])) {
        c->entries[pos] = c->entries[pos - 1u];
        pos--;
    }
    c->entries[pos] = ent;
    c->count++;
    bs_lock_unlock(&c->lock);
    return BS_FORGE_OK;
}

int bs_forge_caps_resolve(bs_forge_caps_t *c, uint32_t domain, const char *cap_name,
                          bs_cap_info_v1_t *out_info) {
    if (!c || (domain != BS_CAP_DOMAIN_ANY && !cap_domain_valid(domain)) ||
        !cap_name || !cap_name[0] || !out_info) {
        return BS_FORGE_ERR_INVALID;
    }
    int rc = BS_FORGE_ERR_NOENT;
    bs_lock_lock(&c->lock);
    for (uint32_t i = 0u; i < c->count; i++) {
        const bs_cap_info_v1_t *cur = &c->entries[i].info;
        if ((domain == BS_CAP_DOMAIN_ANY || cur->domain == domain) &&
            strcmp(cur->cap_name, cap_name) == 0) {
            *out_info = *cur;
            rc = BS_FORGE_OK;
            break;
        }
    }
    bs_lock_unlock(&c->lock);
    return rc;
}

uint32_t bs_forge_caps_list(bs_forge_caps_t *c, uint32_t domain,
                            const char *cap_name_or_null,
                            bs_cap_info_v1_t *out_items, uint32_t max_items) {
    if (!c) return 0u;
    if (domain != BS_CAP_DOMAIN_ANY && !cap_domain_valid(domain)) return 0u;
    uint32_t matched = 0u;
    bs_lock_lock(&c->lock);
    for (uint32_t i = 0u; i < c->count; i++) {
        const bs_cap_info_v1_t *cur = &c->entries[i].info;
        if (domain != BS_CAP_DOMAIN_ANY && cur->domain != domain) continue;
        if (cap_name_or_null && cap_name_or_null[0] &&
            strcmp(cur->cap_name, cap_name_or_null) != 0) {
            continue;
        }
        if (out_items && matched < max_items) {
            out_items[matched] = *cur;
        }
        matched++;
    }
    bs_lock_unlock(&c->lock);
    return matched;
}

int bs_forge_caps_set_authority(bs_forge_caps_t *c,
                                const char *const *ordered_patrons, uint32_t count) {
    if (!c || (count > 0u && !ordered_patrons)) return BS_FORGE_ERR_INVALID;
    bs_lock_lock(&c->lock);
    c->auth_count = 0u;
    for (uint32_t i = 0u; i < count && c->auth_count < BS_FORGE_MAX_AUTH; i++) {
        char norm[BS_FORGE_PATRON_NAME_MAX];
        if (!cap_normalize_patron(ordered_patrons[i], norm, sizeof(norm))) continue;
        int dup = 0;
        for (uint32_t j = 0u; j < c->auth_count; j++) {
            if (strcmp(c->auth_patrons[j], norm) == 0) { dup = 1; break; }
        }
        if (!dup) {
            cap_copy_str(c->auth_patrons[c->auth_count], BS_FORGE_PATRON_NAME_MAX, norm);
            c->auth_count++;
        }
    }
    cap_resort_locked(c);
    bs_lock_unlock(&c->lock);
    return BS_FORGE_OK;
}

int bs_forge_caps_set_cap_pin(bs_forge_caps_t *c, const char *cap_name,
                              const char *patron_name_or_null) {
    if (!c || !cap_name || !cap_name[0] || strlen(cap_name) >= BS_CAP_NAME_MAX) {
        return BS_FORGE_ERR_INVALID;
    }
    bs_lock_lock(&c->lock);
    uint32_t idx = c->pin_count;
    for (uint32_t i = 0u; i < c->pin_count; i++) {
        if (strcmp(c->pins[i].cap_name, cap_name) == 0) { idx = i; break; }
    }
    if (!patron_name_or_null || !patron_name_or_null[0]) {
        if (idx < c->pin_count) {
            for (uint32_t j = idx + 1u; j < c->pin_count; j++) c->pins[j - 1u] = c->pins[j];
            c->pin_count--;
            cap_resort_locked(c);
        }
        bs_lock_unlock(&c->lock);
        return BS_FORGE_OK;
    }
    char norm[BS_FORGE_PATRON_NAME_MAX];
    if (!cap_normalize_patron(patron_name_or_null, norm, sizeof(norm))) {
        bs_lock_unlock(&c->lock);
        return BS_FORGE_ERR_INVALID;
    }
    if (idx >= BS_FORGE_MAX_PINS) {
        bs_lock_unlock(&c->lock);
        return BS_FORGE_ERR_FULL;
    }
    if (idx == c->pin_count) c->pin_count++;
    cap_copy_str(c->pins[idx].cap_name, sizeof(c->pins[idx].cap_name), cap_name);
    cap_copy_str(c->pins[idx].patron, sizeof(c->pins[idx].patron), norm);
    cap_resort_locked(c);
    bs_lock_unlock(&c->lock);
    return BS_FORGE_OK;
}

void bs_forge_caps_clear_authority(bs_forge_caps_t *c) {
    if (!c) return;
    bs_lock_lock(&c->lock);
    c->auth_count = 0u;
    c->pin_count  = 0u;
    cap_resort_locked(c);
    bs_lock_unlock(&c->lock);
}

void bs_forge_caps_release_owner(bs_forge_caps_t *c, uint32_t owner_service_id) {
    if (!c || owner_service_id == 0u) return;
    bs_lock_lock(&c->lock);
    uint32_t dst = 0u;
    for (uint32_t src = 0u; src < c->count; src++) {
        if (c->entries[src].info.owner_service_id == owner_service_id) continue;
        if (dst != src) c->entries[dst] = c->entries[src];
        dst++;
    }
    c->count = dst;
    uint32_t odst = 0u;
    for (uint32_t osrc = 0u; osrc < c->owner_count; osrc++) {
        if (c->owners[osrc].owner_id == owner_service_id) continue;
        if (odst != osrc) c->owners[odst] = c->owners[osrc];
        odst++;
    }
    c->owner_count = odst;
    bs_lock_unlock(&c->lock);
}
