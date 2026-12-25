/*
 * Blacksmith/shopkeep/runner/src/bs_shopkeep_runner_internal.h
 * Private shared declarations for Shopkeep direct launcher modules
 * (strictly internal to shopkeep/runner/src/).
 */
#ifndef BS_SHOPKEEP_RUNNER_INTERNAL_H
#define BS_SHOPKEEP_RUNNER_INTERNAL_H

#include "bs_shopkeep_config.h"
#include "bs_shopkeep_pe_probe.h"
#include "bs_shopkeep_policy.h"
#include "bs_shopkeep_reg.h"
#include "bs_shopkeep_runner.h"
#include "bs_shopkeep_shelf.h"

#define BS_RUNNER_MAX_STAGED_LINKS 128u
#define BS_RUNNER_MAX_ENV_KV       96u
#define BS_RUNNER_NGX_REG_COUNT    3u

typedef struct bs_runner_dev_flags {
    uint32_t core_strict;
    uint32_t strict_comp_barriers;
    uint32_t metal_validation;
    uint32_t nibbler_capture;
    char     temper_override[512];
} bs_runner_dev_flags_t;

typedef struct bs_runner_paths {
    char tool_dir[512];
    char build_dir[512];
    char drv_dir[512];
    bs_config_paths_t cfg;
    char app_data_dir[512];
    int  strict_app_root;
    char shelves_dir[512];
    char patrons_dir[512];
    char patrons_conf[512];
    char casts_dir[512];
    char compat_data[512];
    char pfx_dir[512];
    char install_path[512];
    char client_install[512];
    char app_id[64];
    char data_dir[512];
    char pso_cache[512];
    char ir_cache[512];
    char pfx_cache[512];
    char capture_dir[512];
    char reg_base[256];
    char runner_root[512];
    char loader_path[512];
    char wineserver_path[512];
    char exec_loader[512];
    char game_icon_path[512];
    char steam_pfx_dir[512];
    char dllpath_root[512];
    char run_log_path[512];
    char gfx_drv[32];
    bs_runner_dev_flags_t dev_flags;
} bs_runner_paths_t;

typedef struct bs_runner_stage_state {
    uint32_t staged_count;
    char     staged_paths[BS_RUNNER_MAX_STAGED_LINKS][512];
    char     user_reg[512];
    char     sys_reg[512];
    char     gfx_prev_file[512];
    char     ngx_prev_files[BS_RUNNER_NGX_REG_COUNT][512];
    char     ngx_cert_prev_file[512];
    char     ngx_cert_sec[256];
    uint32_t ngx_staged_mask;
    int      ngx_cert_staged;
    int      gfx_staged;
    int      steam_shim_ready;
    int      vc140_split_guarded;
} bs_runner_stage_state_t;

typedef struct bs_runner_env_list {
    uint32_t count;
    char    *items[BS_RUNNER_MAX_ENV_KV + 1u];
} bs_runner_env_list_t;

/* Shared string/path helpers (defined in bs_shopkeep_runner_env.c) */
void bs_runner_str_copy(char *dst, size_t cap, const char *src);
void bs_runner_sanitize_id(const char *src, char *dst, size_t cap);
void bs_runner_strip_slashes(char *path);
void bs_runner_canonicalize(char *path, size_t cap);
int  bs_runner_join(char *out, size_t cap, const char *base, const char *rel);

/* Environment, dev_flags, cache & display-seed helpers (bs_shopkeep_runner_env.c) */
void bs_runner_load_dev_flags(const char *app_data_dir, int strict_app_root,
                              bs_runner_dev_flags_t *out);
void bs_runner_resolve_data_and_caches(bs_runner_paths_t *p);
void bs_runner_seed_display(const bs_runner_paths_t *p);
void bs_runner_env_init(bs_runner_env_list_t *el);
void bs_runner_env_destroy(bs_runner_env_list_t *el);
void bs_runner_env_add(bs_runner_env_list_t *el, const char *key, const char *val);
void bs_runner_env_add_default(bs_runner_env_list_t *el, const char *key, const char *val);
void bs_runner_build_launch_env(const bs_runner_paths_t *p, const bs_shelf_plan_t *plan,
                                const bs_runner_stage_state_t *st, const bs_pe_probe_info_t *pe,
                                const char *target_exe, int is_runinprefix,
                                bs_runner_env_list_t *el);
void bs_runner_build_native_env(const bs_runner_paths_t *p, const bs_shelf_plan_t *plan,
                                const char *target_exe, bs_runner_env_list_t *el);

/* Steam Auto-Cloud `steamuser` profile normalization & legacy migration (bs_shopkeep_runner_profile.c) */
void bs_runner_prepare_steamuser_profile(const bs_runner_paths_t *p);

/* Staging, Steamworks bridge, VC++ guard, Game Mode bundle & unwind (bs_shopkeep_runner_stage.c) */
void bs_runner_stop_wineserver_graceful(const bs_runner_paths_t *p);
void bs_runner_kill_wineserver_fast(const bs_runner_paths_t *p);
int  bs_runner_ensure_prefix_ready(const bs_runner_paths_t *p, char *err_buf, size_t err_cap);
int  bs_runner_stage_dlls_and_drv(const bs_runner_paths_t *p, const bs_shelf_plan_t *plan,
                                  bs_runner_stage_state_t *st);
void bs_runner_stage_steam_bridge(const bs_runner_paths_t *p, bs_runner_stage_state_t *st);
void bs_runner_prepare_dllpath_overlay(bs_runner_paths_t *p, const bs_runner_stage_state_t *st);
int  bs_runner_provision_runtimes(const bs_runner_paths_t *p, const bs_shelf_plan_t *plan,
                                  char *err_buf, size_t err_cap);
void bs_runner_stage_registries(const bs_runner_paths_t *p, const bs_shelf_plan_t *plan,
                                int is_install_verb, bs_runner_stage_state_t *st);
int  bs_runner_detect_vc140_split(const char *pfx_dir);
int  bs_runner_prepare_gamemode_bundle(bs_runner_paths_t *p, const char *target_exe);
void bs_runner_prepare_game_icon_fallback(bs_runner_paths_t *p, const char *target_exe);
void bs_runner_unwind_staging(const bs_runner_paths_t *p, bs_runner_stage_state_t *st);

#endif /* BS_SHOPKEEP_RUNNER_INTERNAL_H */
