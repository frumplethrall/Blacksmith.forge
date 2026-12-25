/*
 * Blacksmith/shopkeep/runner/src/bs_shopkeep_shelf_internal.h
 * Private shared representation between bs_shopkeep_shelf_parse.c and
 * bs_shopkeep_shelf.c (strictly internal to shopkeep/runner/src/).
 */
#ifndef BS_SHOPKEEP_SHELF_INTERNAL_H
#define BS_SHOPKEEP_SHELF_INTERNAL_H

#include "bs_shopkeep_shelf.h"

#define BS_SHELF_MAX_ENTRIES     64u
#define BS_SHELF_MAX_CAPS        8u
#define BS_SHELF_MAX_AUX         4u
#define BS_SHELF_MAX_DLLS_PER    8u
#define BS_SHELF_MAX_COMP_PER    8u
#define BS_SHELF_MAX_STATIC_DLLS 16u
#define BS_SHELF_MAX_CONFLICTS   8u
#define BS_SHELF_MAX_REGS_PER    8u
#define BS_SHELF_MAX_ENVS_PER    8u

typedef struct bs_shelf_cap_rule {
    char     cap_name[BS_POLICY_CAP_MAX];
    uint32_t dll_count;
    char     dlls[BS_SHELF_MAX_DLLS_PER][48];
    uint32_t comp_count;
    char     comps[BS_SHELF_MAX_COMP_PER][BS_POLICY_NAME_MAX];
} bs_shelf_cap_rule_t;

typedef struct bs_shelf_aux_rule {
    char     dll_name[48];
    uint32_t trigger_count;
    char     triggers[BS_SHELF_MAX_CAPS][BS_POLICY_CAP_MAX];
} bs_shelf_aux_rule_t;

typedef struct bs_shelf_entry {
    bs_shelf_summary_t  meta;
    char                shelf_dir[512];
    char                root_rel[256];
    char                loader_rel[256];
    char                wineserver_rel[256];
    char                patron_stem[BS_POLICY_NAME_MAX];
    char                requires_staged[48];
    char                payload_dir_env[64];
    char                payload_dir_fallback[256];
    char                sys32_dir[64];
    char                syswow64_dir[64];
    char                override_mode[16]; /* "native", "builtin", "disabled", or "" */
    char                conflicts_family[32];
    uint32_t            conflict_count;
    char                conflicts[BS_SHELF_MAX_CONFLICTS][48];
    char                detect_rel[256];
    char                install_rel[256];
    char                install_args[128];
    char                sha256[65];
    int                 install_is_msi;
    int                 copy_mode;
    uint32_t            cap_count;
    bs_shelf_cap_rule_t caps[BS_SHELF_MAX_CAPS];
    uint32_t            aux_count;
    bs_shelf_aux_rule_t aux[BS_SHELF_MAX_AUX];
    uint32_t            sys32_dll_count;
    char                sys32_dlls[BS_SHELF_MAX_STATIC_DLLS][64];
    uint32_t            syswow64_dll_count;
    char                syswow64_dlls[BS_SHELF_MAX_STATIC_DLLS][64];
    uint32_t            reg_count;
    bs_shelf_reg_op_t   regs[BS_SHELF_MAX_REGS_PER];
    uint32_t            env_count;
    bs_shelf_env_op_t   envs[BS_SHELF_MAX_ENVS_PER];
} bs_shelf_entry_t;

struct bs_shelf_catalog {
    bs_mem_t         *host_mem;
    uint32_t          count;
    bs_shelf_entry_t *entries;
    uint32_t          cap;
};

typedef struct bs_shelf_won_caps {
    char     names[32][BS_POLICY_CAP_MAX];
    uint32_t count;
} bs_shelf_won_caps_t;

typedef struct bs_shelf_patron_set bs_shelf_patron_set_t;

void        bs_shelf_str_copy(char *dst, size_t cap, const char *src);
void        bs_shelf_trim_slice(const char *src, size_t len, char *out, size_t cap);
int         bs_shelf_join_path(char *out, size_t cap, const char *base, const char *rel);

int         bs_shelf_plan_has_staged(const bs_shelf_plan_t *plan, const char *dll_name, int is_wow64);
int         bs_shelf_plan_add_stage(bs_shelf_plan_t *plan, const char *dll_name, const char *src_path,
                                    int is_wow64, int copy_file, const char *ov_short);
const char *bs_shelf_override_short(const char *mode);
int         bs_shelf_won_caps_has(const bs_shelf_won_caps_t *wc, const char *cap_name);
void        bs_shelf_won_caps_add(bs_shelf_won_caps_t *wc, const char *cap_name);

bs_shelf_patron_set_t *bs_shelf_patrons_collect(const bs_shelf_plan_req_t *req,
                                                const bs_shelf_plan_t *plan);
void                   bs_shelf_patrons_destroy(bs_shelf_patron_set_t *ps);
void                   bs_shelf_patrons_apply_pass(const bs_shelf_patron_set_t *ps,
                                                   const bs_shelf_plan_req_t *req,
                                                   int dependent_pass,
                                                   bs_shelf_plan_t *plan,
                                                   bs_shelf_won_caps_t *won_caps);
void                   bs_shelf_patrons_apply_aux(const bs_shelf_patron_set_t *ps,
                                                  const bs_shelf_won_caps_t *won_caps,
                                                  bs_shelf_plan_t *plan);
void                   bs_shelf_patrons_apply_fallback(const bs_shelf_patron_set_t *ps,
                                                       const bs_shelf_plan_req_t *req,
                                                       bs_shelf_plan_t *plan,
                                                       bs_shelf_won_caps_t *won_caps);

#endif /* BS_SHOPKEEP_SHELF_INTERNAL_H */
