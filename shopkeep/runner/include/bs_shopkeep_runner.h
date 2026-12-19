/*
 * Blacksmith/shopkeep/runner/include/bs_shopkeep_runner.h
 * Sealed Pure-C23 Shopkeep Direct Wine & Steamworks Launcher.
 *
 * Replaces shell/Python/NotProton-runner wrappers with a single Bellows-only
 * engine handling Steam compat-tool verbs (`getcompatpath`, `getnativepath`,
 * `run`, `runinprefix`, `waitforexitandrun`), atomic DLL/registry staging &
 * unwind, VC++ 140 split guard, Steamworks bridge staging, runtime Shelf
 * provisioning, macOS Game Mode `.app` wrapper, and `kqueue` signal teardown.
 *
 * ZERO Forge/Core/Metal/OS/stdio dependencies — prints nothing to stdout/stderr
 * (returns `stdout_line` and `err_buf` for CLI callers).
 */
#ifndef BS_SHOPKEEP_RUNNER_H
#define BS_SHOPKEEP_RUNNER_H

#include "bs_shopkeep_pe_probe.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_RUNNER_OK             0
#define BS_RUNNER_ERR_INVALID    (-1)
#define BS_RUNNER_ERR_NO_RUNNER  (-2)
#define BS_RUNNER_ERR_PLAN       (-3)
#define BS_RUNNER_ERR_SHA256     (-4)
#define BS_RUNNER_ERR_SPAWN       (-5)
#define BS_RUNNER_ERR_STAGE       (-6)
#define BS_RUNNER_ERR_MISSING_CAP (-7)

typedef enum bs_runner_verb {
    BS_RUNNER_VERB_NONE            = 0,
    BS_RUNNER_VERB_GETCOMPATPATH   = 1,
    BS_RUNNER_VERB_GETNATIVEPATH   = 2,
    BS_RUNNER_VERB_RUN             = 3,
    BS_RUNNER_VERB_RUNINPREFIX     = 4,
    BS_RUNNER_VERB_WAITFOREXITANDRUN = 5
} bs_runner_verb_t;

typedef struct bs_runner_req {
    bs_runner_verb_t   verb;
    const char        *tool_dir;            /* compat tool or app runtime root */
    const char        *build_dir;           /* Blacksmith PE/so build dir (arm64ec/, i386/, drv/) */
    const char        *drv_dir;             /* optional override for wineblacksmith drv dir */
    const char        *shelves_dir;         /* optional Shelves/ directory override */
    const char        *runner_id;           /* optional explicit runner shelf ID (NULL -> default) */
    const char        *compat_data_path;    /* STEAM_COMPAT_DATA_PATH override (NULL -> env) */
    const char        *install_path;        /* STEAM_COMPAT_INSTALL_PATH override (NULL -> env) */
    const char        *client_install_path; /* STEAM_COMPAT_CLIENT_INSTALL_PATH override (NULL -> env) */
    const char        *app_id;              /* STEAM_COMPAT_APP_ID override (NULL -> env) */
    const char *const *target_argv;         /* target exe/path + guest arguments */
    uint32_t           target_argc;
    const char *const *requested_shelves;   /* explicit Shelf IDs (e.g. shelf_dotnet48) */
    uint32_t           requested_count;
    const char *const *disabled_shelves;    /* suppressed Shelf IDs */
    uint32_t           disabled_count;
    int                no_app_bundle;       /* 1 = skip Game Mode .app wrapper, launch loader directly */
    int                use_steam_shim;      /* 0 = auto, 1 = require/force steam.exe, -1 = direct wine */
    const char        *patrons_dir;         /* optional Patrons/ directory override */
    const char        *app_bin;             /* optional Blacksmith.app executable override for alert UI */
    int                ignore_missing_caps; /* 1 = proceed even when required Patrons are missing */
    int                no_ui_prompt;        /* 1 = never spawn GUI NSAlert; return BS_RUNNER_ERR_MISSING_CAP */
    const char        *app_data_dir;        /* optional App Data Root override (NULL -> bs_shopkeep_app_data_dir) */
    int                strict_app_root;     /* 1 = resolve Patrons/Shelves/Casts/Runners strictly from app_data_dir */
} bs_runner_req_t;

typedef struct bs_runner_result {
    int          exit_code;
    int          signaled_sig;
    char         stdout_line[1024];
    bs_pe_arch_t probed_arch;
    int          dlss_active;
    int          dxvk_active;
    int          vkd3d_active;
    int          vc140_split_guarded;
    int          steam_shim_used;
    int          game_mode_bundle_used;
    uint32_t     missing_cap_count;
    uint32_t     disabled_cap_count;
} bs_runner_result_t;

int bs_shopkeep_runner_parse_verb(const char *verb_str, bs_runner_verb_t *out_verb);

int bs_shopkeep_runner_exec(const bs_runner_req_t *req, bs_runner_result_t *out,
                            char *err_buf, size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif /* BS_SHOPKEEP_RUNNER_H */
