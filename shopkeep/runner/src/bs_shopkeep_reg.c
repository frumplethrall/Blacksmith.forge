/*
 * Blacksmith/shopkeep/runner/src/bs_shopkeep_reg.c
 * Pure-C23 byte-exact atomic Wine `.reg` editor and NGX root-certificate seeder.
 *
 * ZERO mutable globals (Gate A6a), ZERO raw libc mem/file primitives (Gate A21),
 * ZERO Forge/Core/OS dependencies outside Bellows (Gate A27).
 */
#include "bs_shopkeep_reg.h"

#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define BS_REG_MAX_FILE_BYTES (32u * 1024u * 1024u)
#define BS_REG_MAX_JSON_BYTES (256u * 1024u)

typedef struct reg_sec_span {
    int    found;
    size_t hdr_start;
    size_t hdr_end;
    size_t sec_end;
    int    has_sub;
    size_t first_sub;
} reg_sec_span_t;

static int reg_line_has_ci_prefix(const char *line, size_t len, const char *lit, size_t lit_len) {
    if (len < lit_len) return 0;
    return (strncasecmp(line, lit, lit_len) == 0) ? 1 : 0;
}

static size_t reg_next_line_end(const char *buf, size_t len, size_t pos) {
    size_t p = pos;
    while (p < len && buf[p] != '\n') p++;
    if (p < len && buf[p] == '\n') p++;
    return p;
}

static int reg_is_section_hdr(const char *line, size_t len, const char *sec, size_t sec_len) {
    if (len < sec_len + 2u || line[0] != '[') return 0;
    if (!reg_line_has_ci_prefix(line + 1u, len - 1u, sec, sec_len)) return 0;
    if (line[1u + sec_len] != ']') return 0;
    size_t after = 2u + sec_len;
    if (after == len) return 1;
    char ch = line[after];
    return (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') ? 1 : 0;
}

static int reg_is_subsection_hdr(const char *line, size_t len, const char *sec, size_t sec_len) {
    if (len < sec_len + 3u || line[0] != '[') return 0;
    if (!reg_line_has_ci_prefix(line + 1u, len - 1u, sec, sec_len)) return 0;
    return (line[1u + sec_len] == '\\' && line[2u + sec_len] == '\\') ? 1 : 0;
}

static int reg_is_value_line(const char *line, size_t len, const char *name, size_t name_len) {
    if (len < name_len + 3u || line[0] != '"') return 0;
    if (!reg_line_has_ci_prefix(line + 1u, len - 1u, name, name_len)) return 0;
    return (line[1u + name_len] == '"' && line[2u + name_len] == '=') ? 1 : 0;
}

static void reg_find_section(const char *buf, size_t len, const char *sec, reg_sec_span_t *out) {
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    size_t sec_len = strlen(sec);
    size_t pos = 0u;
    while (pos < len) {
        size_t end = reg_next_line_end(buf, len, pos);
        size_t llen = end - pos;
        if (!out->found) {
            if (reg_is_section_hdr(buf + pos, llen, sec, sec_len)) {
                out->found     = 1;
                out->hdr_start = pos;
                out->hdr_end   = end;
                out->sec_end   = len;
            } else if (!out->has_sub && reg_is_subsection_hdr(buf + pos, llen, sec, sec_len)) {
                out->has_sub   = 1;
                out->first_sub = pos;
            }
        } else if (llen > 0u && buf[pos] == '[') {
            out->sec_end = pos;
            break;
        }
        pos = end;
    }
}

static int reg_find_value_in_span(const char *buf, const reg_sec_span_t *sp, const char *name,
                                  size_t *out_s, size_t *out_e) {
    size_t nlen = strlen(name);
    size_t pos = sp->hdr_end;
    while (pos < sp->sec_end) {
        size_t end = reg_next_line_end(buf, sp->sec_end, pos);
        if (reg_is_value_line(buf + pos, end - pos, name, nlen)) {
            *out_s = pos;
            *out_e = end;
            return 1;
        }
        pos = end;
    }
    return 0;
}

static int reg_splice_buf(const char *buf, size_t len,
                          size_t cut_s, size_t cut_e, const char *mid, size_t mid_len,
                          char **out_buf, size_t *out_len) {
    size_t tail_len = (cut_e <= len) ? (len - cut_e) : 0u;
    size_t total = cut_s + mid_len + tail_len;
    char *out = (char *)bs_mem_host_alloc(NULL, (total > 0u) ? (total + 1u) : 1u, 16u);
    if (!out) return BS_REG_ERR_NOMEM;
    size_t cur = 0u;
    if (cut_s > 0u) {
        (void)bs_mem_copy(NULL, out + cur, total - cur + 1u, buf, cut_s);
        cur += cut_s;
    }
    if (mid_len > 0u) {
        (void)bs_mem_copy(NULL, out + cur, total - cur + 1u, mid, mid_len);
        cur += mid_len;
    }
    if (tail_len > 0u) {
        (void)bs_mem_copy(NULL, out + cur, total - cur + 1u, buf + cut_e, tail_len);
        cur += tail_len;
    }
    out[cur] = '\0';
    *out_buf = out;
    *out_len = cur;
    return BS_REG_OK;
}

static int reg_splice_atomic(const char *reg_path, const char *buf, size_t len,
                             size_t cut_s, size_t cut_e, const char *mid, size_t mid_len) {
    char *out = NULL;
    size_t out_len = 0u;
    int rc = reg_splice_buf(buf, len, cut_s, cut_e, mid, mid_len, &out, &out_len);
    if (rc != BS_REG_OK) return rc;
    int wrc = bs_os_write_file_atomic(reg_path, out, out_len);
    bs_mem_host_free(NULL, out);
    return (wrc == 0) ? BS_REG_OK : BS_REG_ERR_IO;
}

static size_t reg_skip_section_meta(const char *buf, const reg_sec_span_t *sp) {
    size_t ins = sp->hdr_end;
    while (ins < sp->sec_end && buf[ins] == '#') {
        ins = reg_next_line_end(buf, sp->sec_end, ins);
    }
    return ins;
}

static int reg_section_has_other_values(const char *buf, const reg_sec_span_t *sp,
                                        size_t skip_s, size_t skip_e) {
    size_t pos = sp->hdr_end;
    while (pos < sp->sec_end) {
        size_t end = reg_next_line_end(buf, sp->sec_end, pos);
        if (pos != skip_s || end != skip_e) {
            size_t llen = end - pos;
            if (llen > 0u && buf[pos] != '\n' && buf[pos] != '\r' && buf[pos] != '#') {
                return 1;
            }
        }
        pos = end;
    }
    return 0;
}

static int reg_insert_raw_line_buf(char **pbuf, size_t *plen, const char *section,
                                   const reg_sec_span_t *sp, const char *vline, size_t vline_len) {
    char *next = NULL;
    size_t next_len = 0u;
    int rc = BS_REG_ERR_NOMEM;
    if (sp->found) {
        size_t ins = reg_skip_section_meta(*pbuf, sp);
        rc = reg_splice_buf(*pbuf, *plen, ins, ins, vline, vline_len, &next, &next_len);
    } else {
        int need_lead_nl = (!sp->has_sub && *plen > 0u && (*pbuf)[*plen - 1u] != '\n') ? 1 : 0;
        int lead_blank   = (!sp->has_sub) ? 1 : 0;
        size_t blk_cap   = strlen(section) + vline_len + 48u;
        char *blk = (char *)bs_mem_host_alloc(NULL, blk_cap, 16u);
        if (blk) {
            int wr = snprintf(blk, blk_cap, "%s%s[%s] 1700000000\n%.*s\n",
                              need_lead_nl ? "\n" : "",
                              lead_blank ? "\n" : "",
                              section, (int)vline_len, vline);
            if (wr > 0 && (size_t)wr < blk_cap) {
                size_t ins = sp->has_sub ? sp->first_sub : *plen;
                rc = reg_splice_buf(*pbuf, *plen, ins, ins, blk, (size_t)wr, &next, &next_len);
            }
            bs_mem_host_free(NULL, blk);
        }
    }
    if (rc == BS_REG_OK) {
        bs_mem_host_free(NULL, *pbuf);
        *pbuf = next;
        *plen = next_len;
    }
    return rc;
}

static char *reg_format_value_line(const char *name, const char *rhs, size_t *out_len) {
    size_t nlen = strlen(name);
    size_t rlen = strlen(rhs);
    size_t cap = nlen + rlen + 8u;
    char *line = (char *)bs_mem_host_alloc(NULL, cap, 16u);
    if (!line) return NULL;
    int wr = snprintf(line, cap, "\"%s\"=%s\n", name, rhs);
    if (wr <= 0 || (size_t)wr >= cap) {
        bs_mem_host_free(NULL, line);
        return NULL;
    }
    *out_len = (size_t)wr;
    return line;
}

static int reg_apply_upsert_mem(char **pbuf, size_t *plen, const char *section,
                                const char *value_name, const char *value_rhs,
                                const char *prev_backup_path_or_null) {
    reg_sec_span_t sp;
    reg_find_section(*pbuf, *plen, section, &sp);

    size_t val_s = 0u, val_e = 0u;
    int has_val = sp.found ? reg_find_value_in_span(*pbuf, &sp, value_name, &val_s, &val_e) : 0;

    if (prev_backup_path_or_null && prev_backup_path_or_null[0] &&
        !bs_os_path_exists(prev_backup_path_or_null)) {
        int brc = -1;
        if (has_val) {
            brc = bs_os_write_file_atomic(prev_backup_path_or_null, (*pbuf) + val_s, val_e - val_s);
        } else if (sp.found) {
            static const char kAbsent[12] = "__ABSENT__\n";
            brc = bs_os_write_file_atomic(prev_backup_path_or_null, kAbsent, 11u);
        } else {
            static const char kAbsentSec[16] = "__ABSENT_SEC__\n";
            brc = bs_os_write_file_atomic(prev_backup_path_or_null, kAbsentSec, 15u);
        }
        if (brc != 0) return BS_REG_ERR_IO;
    }

    size_t vline_len = 0u;
    char *vline = reg_format_value_line(value_name, value_rhs, &vline_len);
    if (!vline) return BS_REG_ERR_NOMEM;

    int rc = BS_REG_ERR_NOMEM;
    if (sp.found && has_val) {
        char *next = NULL;
        size_t next_len = 0u;
        rc = reg_splice_buf(*pbuf, *plen, val_s, val_e, vline, vline_len, &next, &next_len);
        if (rc == BS_REG_OK) {
            bs_mem_host_free(NULL, *pbuf);
            *pbuf = next;
            *plen = next_len;
        }
    } else {
        rc = reg_insert_raw_line_buf(pbuf, plen, section, &sp, vline, vline_len);
    }
    bs_mem_host_free(NULL, vline);
    return rc;
}

int bs_shopkeep_reg_upsert(const char *reg_path, const char *section,
                           const char *value_name, const char *value_rhs,
                           const char *prev_backup_path_or_null) {
    if (!reg_path || !reg_path[0] || !section || !section[0] ||
        !value_name || !value_name[0] || !value_rhs) {
        return BS_REG_ERR_INVALID;
    }
    size_t len = 0u;
    char *buf = (char *)bs_os_read_file_alloc(NULL, reg_path, BS_REG_MAX_FILE_BYTES, &len);
    if (!buf) return BS_REG_ERR_NOENT;

    int rc = reg_apply_upsert_mem(&buf, &len, section, value_name, value_rhs, prev_backup_path_or_null);
    if (rc == BS_REG_OK && bs_os_write_file_atomic(reg_path, buf, len) != 0) {
        rc = BS_REG_ERR_IO;
    }
    bs_mem_host_free(NULL, buf);
    return rc;
}

int bs_shopkeep_reg_upsert_batch(const char *reg_path,
                                 const bs_reg_upsert_item_t *items,
                                 uint32_t count) {
    if (!reg_path || !reg_path[0] || (count > 0u && !items)) return BS_REG_ERR_INVALID;
    if (count == 0u) return BS_REG_OK;
    for (uint32_t i = 0u; i < count; i++) {
        if (!items[i].section || !items[i].section[0] ||
            !items[i].value_name || !items[i].value_name[0] || !items[i].value_rhs) {
            return BS_REG_ERR_INVALID;
        }
    }
    size_t len = 0u;
    char *buf = (char *)bs_os_read_file_alloc(NULL, reg_path, BS_REG_MAX_FILE_BYTES, &len);
    if (!buf) return BS_REG_ERR_NOENT;

    int rc = BS_REG_OK;
    for (uint32_t i = 0u; i < count && rc == BS_REG_OK; i++) {
        rc = reg_apply_upsert_mem(&buf, &len, items[i].section, items[i].value_name,
                                  items[i].value_rhs, NULL);
    }
    if (rc == BS_REG_OK && bs_os_write_file_atomic(reg_path, buf, len) != 0) {
        rc = BS_REG_ERR_IO;
    }
    bs_mem_host_free(NULL, buf);
    return rc;
}

static char *reg_dup_line_nl(const char *prev, size_t plen, size_t *out_len) {
    int need_nl = (plen == 0u || prev[plen - 1u] != '\n') ? 1 : 0;
    size_t rlen = plen + (size_t)need_nl;
    char *rep = (char *)bs_mem_host_alloc(NULL, rlen + 1u, 16u);
    if (!rep) return NULL;
    if (plen > 0u) (void)bs_mem_copy(NULL, rep, rlen + 1u, prev, plen);
    if (need_nl) rep[plen] = '\n';
    rep[rlen] = '\0';
    *out_len = rlen;
    return rep;
}

int bs_shopkeep_reg_restore_value(const char *reg_path, const char *section,
                                  const char *value_name, const char *prev_backup_path) {
    if (!reg_path || !reg_path[0] || !section || !section[0] ||
        !value_name || !value_name[0] || !prev_backup_path || !prev_backup_path[0]) {
        return BS_REG_ERR_INVALID;
    }
    size_t plen = 0u;
    char *prev = (char *)bs_os_read_file_alloc(NULL, prev_backup_path, 65536u, &plen);
    if (!prev) return BS_REG_ERR_NOENT;

    size_t len = 0u;
    char *buf = (char *)bs_os_read_file_alloc(NULL, reg_path, BS_REG_MAX_FILE_BYTES, &len);
    if (!buf) {
        bs_mem_host_free(NULL, prev);
        return BS_REG_ERR_NOENT;
    }

    int is_absent_sec = (plen >= 14u && strncmp(prev, "__ABSENT_SEC__", 14u) == 0) ? 1 : 0;
    int is_absent     = (is_absent_sec || (plen >= 10u && strncmp(prev, "__ABSENT__", 10u) == 0)) ? 1 : 0;

    reg_sec_span_t sp;
    reg_find_section(buf, len, section, &sp);
    size_t val_s = 0u, val_e = 0u;
    int has_val = (sp.found && reg_find_value_in_span(buf, &sp, value_name, &val_s, &val_e)) ? 1 : 0;
    int rc = BS_REG_OK;

    if (is_absent) {
        if (has_val) {
            size_t cut_s = val_s, cut_e = val_e;
            if (is_absent_sec && !reg_section_has_other_values(buf, &sp, val_s, val_e)) {
                cut_s = sp.hdr_start;
                cut_e = sp.sec_end;
                if (cut_s >= 2u && buf[cut_s - 1u] == '\n' && buf[cut_s - 2u] == '\n') cut_s--;
            }
            rc = reg_splice_atomic(reg_path, buf, len, cut_s, cut_e, "", 0u);
        }
    } else {
        size_t rlen = 0u;
        char *rep = reg_dup_line_nl(prev, plen, &rlen);
        if (!rep) {
            rc = BS_REG_ERR_NOMEM;
        } else if (has_val) {
            rc = reg_splice_atomic(reg_path, buf, len, val_s, val_e, rep, rlen);
        } else {
            rc = reg_insert_raw_line_buf(&buf, &len, section, &sp, rep, rlen);
            if (rc == BS_REG_OK && bs_os_write_file_atomic(reg_path, buf, len) != 0) {
                rc = BS_REG_ERR_IO;
            }
        }
        bs_mem_host_free(NULL, rep);
    }

    bs_mem_host_free(NULL, buf);
    bs_mem_host_free(NULL, prev);
    if (rc == BS_REG_OK) (void)bs_os_unlink(prev_backup_path);
    return rc;
}

static const char *reg_json_skip_string(const char *p, const char *end) {
    if (p >= end || *p != '"') return p;
    p++;
    while (p < end) {
        if (*p == '\\' && p + 1 < end) { p += 2; continue; }
        if (*p == '"') return p + 1;
        p++;
    }
    return end;
}

static char *reg_extract_json_str(const char *json, size_t len, const char *key, size_t *out_len) {
    size_t klen = strlen(key);
    const char *p = json;
    const char *end = json + len;
    while (p < end) {
        if (*p != '"') { p++; continue; }
        const char *ks = p + 1;
        const char *ke = reg_json_skip_string(p, end);
        if (ke <= ks || ke[-1] != '"') return NULL;
        size_t tok_len = (size_t)((ke - 1) - ks);
        p = ke;
        if (tok_len != klen || strncmp(ks, key, klen) != 0) continue;
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
        if (p >= end || *p != ':') continue;
        p++;
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
        if (p >= end || *p != '"') return NULL;
        const char *vs = p + 1;
        const char *ve = reg_json_skip_string(p, end);
        if (ve <= vs + 1 || ve[-1] != '"') return NULL;
        size_t max_len = (size_t)((ve - 1) - vs);
        char *out = (char *)bs_mem_host_alloc(NULL, max_len + 1u, 16u);
        if (!out) return NULL;
        size_t wi = 0u;
        for (const char *q = vs; q < ve - 1; q++) {
            if (*q == '\\' && q + 1 < ve - 1) q++;
            out[wi++] = *q;
        }
        out[wi] = '\0';
        if (wi == 0u) { bs_mem_host_free(NULL, out); return NULL; }
        *out_len = wi;
        return out;
    }
    return NULL;
}

int bs_shopkeep_reg_seed_ngx_root_json_ex(const char *sys_reg_path,
                                          const char *root_json_path,
                                          const char *prev_backup_path_or_null,
                                          char *out_section, size_t out_section_cap) {
    if (out_section && out_section_cap > 0u) out_section[0] = '\0';
    if (!sys_reg_path || !sys_reg_path[0] || !root_json_path || !root_json_path[0]) {
        return BS_REG_ERR_INVALID;
    }
    size_t jlen = 0u;
    char *json = (char *)bs_os_read_file_alloc(NULL, root_json_path, BS_REG_MAX_JSON_BYTES, &jlen);
    if (!json) return BS_REG_ERR_NOENT;

    size_t sha1_len = 0u, blob_len = 0u;
    char *sha1 = reg_extract_json_str(json, jlen, "sha1", &sha1_len);
    char *blob = reg_extract_json_str(json, jlen, "blob_hex", &blob_len);
    bs_mem_host_free(NULL, json);
    if (!sha1 || !blob) {
        bs_mem_host_free(NULL, sha1);
        bs_mem_host_free(NULL, blob);
        return BS_REG_ERR_INVALID;
    }

    char sec[256];
    int swr = snprintf(sec, sizeof(sec),
                       "Software\\\\Microsoft\\\\SystemCertificates\\\\Root\\\\Certificates\\\\%s",
                       sha1);
    size_t rhs_cap = blob_len + 8u;
    char *rhs = (char *)bs_mem_host_alloc(NULL, rhs_cap, 16u);
    int rc = BS_REG_ERR_INVALID;
    if (swr > 0 && (size_t)swr < sizeof(sec) && rhs) {
        int rwr = snprintf(rhs, rhs_cap, "hex:%s", blob);
        if (rwr > 0 && (size_t)rwr < rhs_cap) {
            rc = bs_shopkeep_reg_upsert(sys_reg_path, sec, "Blob", rhs, prev_backup_path_or_null);
            if (rc == BS_REG_OK && out_section && out_section_cap > 0u) {
                size_t sl = (size_t)swr;
                if (sl >= out_section_cap) sl = out_section_cap - 1u;
                (void)bs_mem_copy(NULL, out_section, out_section_cap, sec, sl);
                out_section[sl] = '\0';
            }
        }
    }
    bs_mem_host_free(NULL, rhs);
    bs_mem_host_free(NULL, sha1);
    bs_mem_host_free(NULL, blob);
    return rc;
}

int bs_shopkeep_reg_seed_ngx_root_json(const char *sys_reg_path, const char *root_json_path) {
    return bs_shopkeep_reg_seed_ngx_root_json_ex(sys_reg_path, root_json_path, NULL, NULL, 0u);
}
