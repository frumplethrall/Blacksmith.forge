/*
 * Blacksmith/shopkeep/runner/src/bs_shopkeep_runner.c
 * Shopkeep Direct Wine & Steamworks Launcher: verb dispatch, path resolution,
 * Shelf planning, direct Bellows process execution, and kqueue signal unwind.
 *
 * ZERO mutable globals (Gate A6a), ZERO raw libc mem/file primitives (Gate A21),
 * ZERO stdout/stderr calls (Gate A27 [F-LOG]), ZERO Apple frameworks (Gate A27 [F-FW]).
 */
#include "bs_shopkeep_runner_internal.h"
#include "bs_shopkeep_cap_check.h"
#include "bs_shopkeep_patron_manifest.h"

#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include <stdio.h>
#include <string.h>

typedef struct runner_verb_entry {
    const char      *name;
    bs_runner_verb_t verb;
} runner_verb_entry_t;

static const runner_verb_entry_t kRunnerVerbTable[5] = {
    { "getcompatpath",     BS_RUNNER_VERB_GETCOMPATPATH     },
    { "getnativepath",     BS_RUNNER_VERB_GETNATIVEPATH     },
    { "run",               BS_RUNNER_VERB_RUN               },
    { "runinprefix",       BS_RUNNER_VERB_RUNINPREFIX       },
    { "waitforexitandrun", BS_RUNNER_VERB_WAITFOREXITANDRUN },
};

int bs_shopkeep_runner_parse_verb(const char *verb_str, bs_runner_verb_t *out_verb) {
    if (out_verb) *out_verb = BS_RUNNER_VERB_NONE;
    if (!verb_str || !verb_str[0] || !out_verb) return BS_RUNNER_ERR_INVALID;
    for (size_t i = 0u; i < 5u; i++) {
        if (strcmp(verb_str, kRunnerVerbTable[i].name) == 0) {
            *out_verb = kRunnerVerbTable[i].verb;
            return BS_RUNNER_OK;
        }
    }
    return BS_RUNNER_ERR_INVALID;
}

static void convert_slashes(char *s, char from, char to) {
    for (size_t i = 0u; s[i]; i++) {
        if (s[i] == from) s[i] = to;
    }
}

static int handle_path_verb(const bs_runner_req_t *req, const bs_runner_paths_t *p,
                            bs_runner_result_t *out) {
    const char *arg = (req->target_argc > 0u && req->target_argv && req->target_argv[0])
                          ? req->target_argv[0]
                          : "";
    if (req->verb == BS_RUNNER_VERB_GETCOMPATPATH) {
        if (!arg[0]) {
            bs_runner_str_copy(out->stdout_line, sizeof(out->stdout_line), p->compat_data);
            return BS_RUNNER_OK;
        }
        char drive_c[544];
        if (p->pfx_dir[0] && bs_runner_join(drive_c, sizeof(drive_c), p->pfx_dir, "drive_c") == 0) {
            size_t dlen = strlen(drive_c);
            if (strncmp(arg, drive_c, dlen) == 0 && (arg[dlen] == '/' || arg[dlen] == '\0')) {
                (void)snprintf(out->stdout_line, sizeof(out->stdout_line), "C:%s",
                               arg[dlen] ? (arg + dlen) : "\\");
                convert_slashes(out->stdout_line, '/', '\\');
                return BS_RUNNER_OK;
            }
        }
        if (arg[0] == '/') {
            (void)snprintf(out->stdout_line, sizeof(out->stdout_line), "Z:%s", arg);
            convert_slashes(out->stdout_line, '/', '\\');
        } else {
            bs_runner_str_copy(out->stdout_line, sizeof(out->stdout_line), arg);
        }
        return BS_RUNNER_OK;
    }

    if (!arg[0]) {
        bs_runner_str_copy(out->stdout_line, sizeof(out->stdout_line), p->pfx_dir);
        return BS_RUNNER_OK;
    }
    if ((arg[0] == 'Z' || arg[0] == 'z') && arg[1] == ':' && (arg[2] == '\\' || arg[2] == '/')) {
        bs_runner_str_copy(out->stdout_line, sizeof(out->stdout_line), arg + 2);
        convert_slashes(out->stdout_line, '\\', '/');
        return BS_RUNNER_OK;
    }
    if ((arg[0] == 'C' || arg[0] == 'c') && arg[1] == ':' && (arg[2] == '\\' || arg[2] == '/') &&
        p->pfx_dir[0]) {
        char rest[768];
        bs_runner_str_copy(rest, sizeof(rest), arg + 3);
        convert_slashes(rest, '\\', '/');
        (void)snprintf(out->stdout_line, sizeof(out->stdout_line), "%s/drive_c/%s", p->pfx_dir, rest);
        return BS_RUNNER_OK;
    }
    bs_runner_str_copy(out->stdout_line, sizeof(out->stdout_line), arg);
    convert_slashes(out->stdout_line, '\\', '/');
    return BS_RUNNER_OK;
}

static void pick_first_dir(char *out, size_t cap, const char *const *cands, uint32_t n) {
    bs_os_stat_t st;
    for (uint32_t i = 0u; i < n; i++) {
        if (cands[i] && cands[i][0] && bs_os_stat(cands[i], &st) == 0 && st.is_dir) {
            bs_runner_str_copy(out, cap, cands[i]);
            return;
        }
    }
}

static int drv_dir_has_blacksmith(const char *dir) {
    if (!dir || !dir[0]) return 0;
    char s1[512], s2[512], s3[512];
    return (bs_runner_join(s1, sizeof(s1), dir, "aarch64-unix/wineblacksmith.so") == 0 &&
            bs_runner_join(s2, sizeof(s2), dir, "aarch64-windows/wineblacksmith.drv") == 0 &&
            bs_runner_join(s3, sizeof(s3), dir, "i386-windows/wineblacksmith.drv") == 0 &&
            bs_os_path_exists(s1) && bs_os_path_exists(s2) && bs_os_path_exists(s3)) ? 1 : 0;
}

static void pick_first_drv_dir(char *out, size_t cap, const char *const *cands, uint32_t n) {
    for (uint32_t i = 0u; i < n; i++) {
        if (drv_dir_has_blacksmith(cands[i])) {
            bs_runner_str_copy(out, cap, cands[i]);
            return;
        }
    }
}

static int runner_has_patron_cb(const bs_patron_manifest_t *m, const char *ep, void *ctx) {
    (void)m;
    (void)ep;
    (void)ctx;
    return 1;
}

static int dir_has_bundles(const char *dir) {
    if (!dir || !dir[0]) return 0;
    bs_os_stat_t st;
    if (bs_os_stat(dir, &st) != 0 || !st.is_dir) return 0;
    return (bs_shopkeep_patron_scan_dir(dir, runner_has_patron_cb, NULL) > 0) ? 1 : 0;
}

static void pick_populated_or_existing_dir(char *out, size_t cap,
                                           const char *const *populated_order, uint32_t pop_n,
                                           const char *const *fallback_order, uint32_t fb_n) {
    for (uint32_t i = 0u; i < pop_n; i++) {
        if (dir_has_bundles(populated_order[i])) {
            bs_runner_str_copy(out, cap, populated_order[i]);
            return;
        }
    }
    pick_first_dir(out, cap, fallback_order, fb_n);
}

static void resolve_app_sibling_patrons(const char *tool_dir, char *out, size_t cap) {
    if (!out || cap == 0u) return;
    out[0] = '\0';
    if (!tool_dir || !tool_dir[0]) return;
    const char *marker = strstr(tool_dir, ".app/Contents/Resources");
    if (!marker) return;
    const char *slash = marker;
    while (slash > tool_dir && *slash != '/') slash--;
    if (slash <= tool_dir || *slash != '/') return;
    size_t plen = (size_t)(slash - tool_dir);
    if (plen == 0u || plen + sizeof("/Patrons") > cap) return;
    (void)bs_mem_copy(NULL, out, cap, tool_dir, plen);
    (void)bs_mem_copy(NULL, out + plen, cap - plen, "/Patrons", sizeof("/Patrons"));
}

static void resolve_patrons_dir(const bs_runner_req_t *req, bs_runner_paths_t *p) {
    const char *exp[2] = { req->patrons_dir, bs_os_getenv("BLACKSMITH_PATRONS_DIR") };
    pick_first_dir(p->patrons_dir, sizeof(p->patrons_dir), exp, 2u);
    if (p->patrons_dir[0]) {
        bs_runner_canonicalize(p->patrons_dir, sizeof(p->patrons_dir));
        return;
    }

    const char *pd_app = bs_shopkeep_config_get_dir(&p->cfg, BS_CONFIG_DIR_PATRONS);
    if (p->strict_app_root || (p->cfg.custom_mask & BS_CONFIG_CUSTOM_BIT(BS_CONFIG_DIR_PATRONS)) != 0u) {
        const char *sc[1] = { pd_app };
        pick_first_dir(p->patrons_dir, sizeof(p->patrons_dir), sc, 1u);
        bs_runner_canonicalize(p->patrons_dir, sizeof(p->patrons_dir));
        if (p->strict_app_root || p->patrons_dir[0]) return;
    }

    char pd1[512] = "", pd_sib[512] = "", pd2[512] = "", pd3[512] = "";
    if (p->tool_dir[0]) {
        (void)bs_runner_join(pd1, sizeof(pd1), p->tool_dir, "Patrons");
        resolve_app_sibling_patrons(p->tool_dir, pd_sib, sizeof(pd_sib));
    }
    if (p->build_dir[0]) {
        (void)bs_runner_join(pd2, sizeof(pd2), p->build_dir, "patrons");
        (void)bs_runner_join(pd3, sizeof(pd3), p->build_dir, "../../Patrons");
        if (!pd_sib[0]) resolve_app_sibling_patrons(p->build_dir, pd_sib, sizeof(pd_sib));
    }
    const char *pop_cands[5] = {
        pd1, pd_app, pd_sib, pd2, pd3
    };
    const char *fb_cands[5] = {
        pd_app, pd1, pd_sib, pd2, pd3
    };
    pick_populated_or_existing_dir(p->patrons_dir, sizeof(p->patrons_dir),
                                   pop_cands, 5u, fb_cands, 5u);
    bs_runner_canonicalize(p->patrons_dir, sizeof(p->patrons_dir));
}

static void resolve_casts_dir(bs_runner_paths_t *p) {
    const char *exp[1] = { bs_os_getenv("BLACKSMITH_CASTS_DIR") };
    pick_first_dir(p->casts_dir, sizeof(p->casts_dir), exp, 1u);
    if (p->casts_dir[0]) {
        bs_runner_canonicalize(p->casts_dir, sizeof(p->casts_dir));
        return;
    }

    const char *c_app = bs_shopkeep_config_get_dir(&p->cfg, BS_CONFIG_DIR_CASTS);
    if (p->strict_app_root) {
        const char *sc[1] = { c_app };
        pick_first_dir(p->casts_dir, sizeof(p->casts_dir), sc, 1u);
        bs_runner_canonicalize(p->casts_dir, sizeof(p->casts_dir));
        return;
    }

    char c1[512] = "", c2[512] = "", c3[512] = "", c4[512] = "";
    if (p->tool_dir[0])  (void)bs_runner_join(c1, sizeof(c1), p->tool_dir, "Casts");
    if (p->build_dir[0]) {
        (void)bs_runner_join(c2, sizeof(c2), p->build_dir, "../Casts");
        (void)bs_runner_join(c3, sizeof(c3), p->build_dir, "../../Casts");
        (void)bs_runner_join(c4, sizeof(c4), p->build_dir, "casts");
    }
    const char *cands[6] = {
        c1, c_app, c2, c3, c4,
        "/Applications/Blacksmith.app/Contents/Resources/Casts",
    };
    pick_populated_or_existing_dir(p->casts_dir, sizeof(p->casts_dir), cands, 6u, cands, 6u);
    bs_runner_canonicalize(p->casts_dir, sizeof(p->casts_dir));
}

static void resolve_shelves_dir(const bs_runner_req_t *req, bs_runner_paths_t *p) {
    const char *exp[2] = { req->shelves_dir, bs_os_getenv("BLACKSMITH_SHELVES_DIR") };
    pick_first_dir(p->shelves_dir, sizeof(p->shelves_dir), exp, 2u);
    if (p->shelves_dir[0]) {
        bs_runner_canonicalize(p->shelves_dir, sizeof(p->shelves_dir));
        return;
    }
    const char *s_app = bs_shopkeep_config_get_dir(&p->cfg, BS_CONFIG_DIR_SHELVES);
    if (p->strict_app_root) {
        const char *sc[1] = { s_app };
        pick_first_dir(p->shelves_dir, sizeof(p->shelves_dir), sc, 1u);
        bs_runner_canonicalize(p->shelves_dir, sizeof(p->shelves_dir));
        return;
    }
    char s1[512] = "", s2[512] = "", s3[512] = "";
    if (p->tool_dir[0])  (void)bs_runner_join(s1, sizeof(s1), p->tool_dir, "Shelves");
    if (p->build_dir[0]) {
        (void)bs_runner_join(s2, sizeof(s2), p->build_dir, "../shopkeep/runner/shelves");
        (void)bs_runner_join(s3, sizeof(s3), p->build_dir, "../Shelves");
    }
    const char *sc[4] = { s1, s2, s3, s_app };
    pick_first_dir(p->shelves_dir, sizeof(p->shelves_dir), sc, 4u);
    bs_runner_canonicalize(p->shelves_dir, sizeof(p->shelves_dir));
}

static void resolve_config_root(const bs_runner_req_t *req, bs_runner_paths_t *p) {
    bs_config_paths_t ov;
    (void)bs_mem_zero(NULL, &ov, sizeof(ov));
    p->strict_app_root = req->strict_app_root ? 1 : 0;
    if (req->app_data_dir && req->app_data_dir[0]) {
        bs_runner_str_copy(ov.dirs[BS_CONFIG_DIR_BLACKSMITH], sizeof(ov.dirs[0]), req->app_data_dir);
        if (p->strict_app_root) {
            (void)bs_runner_join(ov.config_file, sizeof(ov.config_file),
                                 req->app_data_dir, "Config/blacksmith.conf");
        }
    }
    if (req->patrons_dir && req->patrons_dir[0]) {
        bs_runner_str_copy(ov.dirs[BS_CONFIG_DIR_PATRONS], sizeof(ov.dirs[0]), req->patrons_dir);
    }
    if (req->shelves_dir && req->shelves_dir[0]) {
        bs_runner_str_copy(ov.dirs[BS_CONFIG_DIR_SHELVES], sizeof(ov.dirs[0]), req->shelves_dir);
    }
    (void)bs_shopkeep_config_resolve(&ov, &p->cfg);
    bs_runner_str_copy(p->app_data_dir, sizeof(p->app_data_dir),
                       bs_shopkeep_config_get_dir(&p->cfg, BS_CONFIG_DIR_BLACKSMITH));
    bs_runner_strip_slashes(p->app_data_dir);
}

static void resolve_initial_paths(const bs_runner_req_t *req, bs_runner_paths_t *p) {
    resolve_config_root(req, p);

    if (req->tool_dir && req->tool_dir[0]) {
        bs_runner_str_copy(p->tool_dir, sizeof(p->tool_dir), req->tool_dir);
        bs_runner_canonicalize(p->tool_dir, sizeof(p->tool_dir));
    }
    if (req->build_dir && req->build_dir[0]) bs_runner_str_copy(p->build_dir, sizeof(p->build_dir), req->build_dir);
    else {
        char b1[512], b2[512], b3[512], b4[512];
        b1[0] = b2[0] = b3[0] = b4[0] = '\0';
        if (p->tool_dir[0]) {
            (void)bs_runner_join(b1, sizeof(b1), p->tool_dir, "bin");
            (void)bs_runner_join(b2, sizeof(b2), p->tool_dir, "build");
            (void)bs_runner_join(b3, sizeof(b3), p->tool_dir, "../build");
        }
        const char *fdir = bs_shopkeep_config_get_dir(&p->cfg, BS_CONFIG_DIR_FORGE);
        if (fdir[0]) (void)bs_runner_join(b4, sizeof(b4), fdir, "bin");
        const char *bc[4] = { b1, b2, b3, b4 };
        pick_first_dir(p->build_dir, sizeof(p->build_dir), bc, 4u);
    }
    bs_runner_canonicalize(p->build_dir, sizeof(p->build_dir));

    const char *env_drv = bs_os_getenv("BLACKSMITH_DRV_DIR");
    const char *wine_dir = bs_shopkeep_config_get_dir(&p->cfg, BS_CONFIG_DIR_WINE);
    char d1[512] = "", d2[512] = "", d3[512] = "", d4[512] = "";
    if (wine_dir && wine_dir[0]) {
        (void)bs_runner_join(d1, sizeof(d1), wine_dir, "drv");
        (void)bs_runner_join(d2, sizeof(d2), wine_dir,
                             "BlacksmithWINE.app/Contents/SharedSupport/CrossOver/lib/wine");
    }
    if (p->build_dir[0]) {
        (void)bs_runner_join(d3, sizeof(d3), p->build_dir, "drv");
        (void)bs_runner_join(d4, sizeof(d4), p->build_dir, "../../vineyard/drv");
    }
    const char *dc[6] = { req->drv_dir, env_drv, d1, d2, d3, d4 };
    pick_first_drv_dir(p->drv_dir, sizeof(p->drv_dir), dc, 6u);
    if (!p->drv_dir[0] && req->drv_dir && req->drv_dir[0]) {
        bs_runner_str_copy(p->drv_dir, sizeof(p->drv_dir), req->drv_dir);
    }
    bs_runner_canonicalize(p->drv_dir, sizeof(p->drv_dir));

    resolve_shelves_dir(req, p);
    resolve_patrons_dir(req, p);
    resolve_casts_dir(p);
    bs_runner_load_dev_flags(p->app_data_dir, p->strict_app_root, &p->dev_flags);

    const char *cd = (req->compat_data_path && req->compat_data_path[0])
                         ? req->compat_data_path
                         : bs_os_getenv("STEAM_COMPAT_DATA_PATH");
    if (cd && cd[0]) {
        bs_runner_str_copy(p->compat_data, sizeof(p->compat_data), cd);
        bs_runner_strip_slashes(p->compat_data);
        (void)bs_runner_join(p->pfx_dir, sizeof(p->pfx_dir), p->compat_data, "pfx");
    } else {
        const char *wp = bs_os_getenv("WINEPREFIX");
        if (wp && wp[0]) {
            bs_runner_str_copy(p->pfx_dir, sizeof(p->pfx_dir), wp);
            bs_runner_strip_slashes(p->pfx_dir);
        }
    }
    if (p->pfx_dir[0]) {
        (void)bs_runner_join(p->steam_pfx_dir, sizeof(p->steam_pfx_dir),
                             p->pfx_dir, "drive_c/Program Files (x86)/Steam");
    }

    const char *ip = (req->install_path && req->install_path[0])
                         ? req->install_path
                         : bs_os_getenv("STEAM_COMPAT_INSTALL_PATH");
    if (ip && ip[0]) {
        bs_runner_str_copy(p->install_path, sizeof(p->install_path), ip);
        bs_runner_strip_slashes(p->install_path);
    }
    const char *cp = (req->client_install_path && req->client_install_path[0])
                         ? req->client_install_path
                         : bs_os_getenv("STEAM_COMPAT_CLIENT_INSTALL_PATH");
    if (cp && cp[0]) {
        bs_runner_str_copy(p->client_install, sizeof(p->client_install), cp);
    } else {
        const char *home = bs_os_getenv("HOME");
        if (home && home[0]) {
            (void)bs_runner_join(p->client_install, sizeof(p->client_install), home,
                                 "Library/Application Support/Steam/Steam.AppBundle/Steam/Contents/MacOS");
        }
    }
    const char *aid = (req->app_id && req->app_id[0]) ? req->app_id : bs_os_getenv("STEAM_COMPAT_APP_ID");
    bs_runner_sanitize_id(aid, p->app_id, sizeof(p->app_id));
    (void)snprintf(p->reg_base, sizeof(p->reg_base), "/tmp/blacksmith_c2_%s_%d", p->app_id, bs_os_pid());
}

static void detect_gfx_driver(bs_runner_paths_t *p) {
    bs_runner_str_copy(p->gfx_drv, sizeof(p->gfx_drv), "null");
    if (!drv_dir_has_blacksmith(p->drv_dir) && p->runner_root[0]) {
        char rdrv[512];
        if (bs_runner_join(rdrv, sizeof(rdrv), p->runner_root, "lib/wine") == 0 &&
            drv_dir_has_blacksmith(rdrv)) {
            bs_runner_str_copy(p->drv_dir, sizeof(p->drv_dir), rdrv);
            bs_runner_canonicalize(p->drv_dir, sizeof(p->drv_dir));
        }
    }
    if (drv_dir_has_blacksmith(p->drv_dir)) {
        bs_runner_str_copy(p->gfx_drv, sizeof(p->gfx_drv), "blacksmith");
    }
}

static int try_wine_app_root(bs_runner_paths_t *p, const char *app_bundle) {
    if (!app_bundle || !app_bundle[0]) return 0;
    char cx[512], ldr[512], ws[512];
    if (bs_runner_join(cx, sizeof(cx), app_bundle, "Contents/SharedSupport/CrossOver") != 0) return 0;
    if (bs_runner_join(ldr, sizeof(ldr), cx, "lib/wine/aarch64-unix/wine.app/Contents/MacOS/wine") != 0) return 0;
    if (!bs_os_path_executable(ldr)) return 0;
    bs_runner_str_copy(p->runner_root, sizeof(p->runner_root), cx);
    bs_runner_canonicalize(p->runner_root, sizeof(p->runner_root));
    bs_runner_str_copy(p->loader_path, sizeof(p->loader_path), ldr);
    bs_runner_canonicalize(p->loader_path, sizeof(p->loader_path));
    if (bs_runner_join(ws, sizeof(ws), cx, "bin/wineserver") == 0 && bs_os_path_executable(ws)) {
        bs_runner_str_copy(p->wineserver_path, sizeof(p->wineserver_path), ws);
        bs_runner_canonicalize(p->wineserver_path, sizeof(p->wineserver_path));
    }
    return 1;
}

static int resolve_runner_binaries(bs_runner_paths_t *p, const bs_shelf_plan_t *plan,
                                   char *err_buf, size_t err_cap) {
    const char *ev_ldr = bs_os_getenv("BLACKSMITH_WINE_LOADER");
    const char *ev_ws  = bs_os_getenv("BLACKSMITH_WINESERVER");
    if (ev_ldr && ev_ldr[0] && bs_os_path_executable(ev_ldr)) {
        bs_runner_str_copy(p->loader_path, sizeof(p->loader_path), ev_ldr);
        bs_runner_canonicalize(p->loader_path, sizeof(p->loader_path));
        if (ev_ws && ev_ws[0]) {
            bs_runner_str_copy(p->wineserver_path, sizeof(p->wineserver_path), ev_ws);
            bs_runner_canonicalize(p->wineserver_path, sizeof(p->wineserver_path));
        }
        bs_runner_str_copy(p->exec_loader, sizeof(p->exec_loader), p->loader_path);
        return BS_RUNNER_OK;
    }
    if (plan->loader_path[0] && bs_os_path_executable(plan->loader_path)) {
        bs_runner_str_copy(p->runner_root, sizeof(p->runner_root), plan->runner_root);
        bs_runner_canonicalize(p->runner_root, sizeof(p->runner_root));
        bs_runner_str_copy(p->loader_path, sizeof(p->loader_path), plan->loader_path);
        bs_runner_canonicalize(p->loader_path, sizeof(p->loader_path));
        bs_runner_str_copy(p->wineserver_path, sizeof(p->wineserver_path), plan->wineserver_path);
        bs_runner_canonicalize(p->wineserver_path, sizeof(p->wineserver_path));
        bs_runner_str_copy(p->exec_loader, sizeof(p->exec_loader), p->loader_path);
        return BS_RUNNER_OK;
    }

    char w_app1[512] = "", w_app2[512] = "";
    const char *wine_dir = bs_shopkeep_config_get_dir(&p->cfg, BS_CONFIG_DIR_WINE);
    if (wine_dir && wine_dir[0]) (void)bs_runner_join(w_app1, sizeof(w_app1), wine_dir, "BlacksmithWINE.app");
    if (p->app_data_dir[0]) (void)bs_runner_join(w_app2, sizeof(w_app2), p->app_data_dir, "BlacksmithWINE.app");
    if (p->strict_app_root) {
        const char *wc[3] = { bs_os_getenv("BLACKSMITH_WINE_APP"), w_app1, w_app2 };
        for (uint32_t i = 0u; i < 3u; i++) {
            if (try_wine_app_root(p, wc[i])) {
                bs_runner_str_copy(p->exec_loader, sizeof(p->exec_loader), p->loader_path);
                return BS_RUNNER_OK;
            }
        }
        if (err_buf && err_cap > 0u) {
            (void)snprintf(err_buf, err_cap,
                           "no Wine runner installed in Blacksmith (open Blacksmith -> Runtimes to install Wine 11.23 + FEX)");
        }
        return BS_RUNNER_ERR_NO_RUNNER;
    }

    char w1[512] = "", w2[512] = "", w3[512] = "";
    if (p->tool_dir[0])  (void)bs_runner_join(w1, sizeof(w1), p->tool_dir, "BlacksmithWINE.app");
    if (p->tool_dir[0])  (void)bs_runner_join(w2, sizeof(w2), p->tool_dir, "../BlacksmithWINE.app");
    if (p->build_dir[0]) (void)bs_runner_join(w3, sizeof(w3), p->build_dir, "../../BlacksmithWINE.app");
    const char *wc[6] = {
        bs_os_getenv("BLACKSMITH_WINE_APP"), w_app1, w1, w2, w3,
        "/Applications/Blacksmith.app/Contents/Resources/BlacksmithWINE.app",
    };
    for (uint32_t i = 0u; i < 6u; i++) {
        if (try_wine_app_root(p, wc[i])) {
            bs_runner_str_copy(p->exec_loader, sizeof(p->exec_loader), p->loader_path);
            return BS_RUNNER_OK;
        }
    }
    if (err_buf && err_cap > 0u) {
        (void)snprintf(err_buf, err_cap, "no executable Wine loader found (set BLACKSMITH_WINE_APP or install shelf_wine1123)");
    }
    return BS_RUNNER_ERR_NO_RUNNER;
}

static const char *env_list_find(const bs_runner_env_list_t *el, const char *key) {
    if (!el || !key) return "";
    size_t klen = strlen(key);
    for (uint32_t i = 0u; i < el->count; i++) {
        const char *it = el->items[i];
        if (it && it[0] != '!' && strncmp(it, key, klen) == 0 && it[klen] == '=') {
            return it + klen + 1u;
        }
    }
    return "";
}

static void prepare_run_log(const bs_runner_req_t *req, bs_runner_paths_t *p,
                            const bs_pe_probe_info_t *pe, const bs_runner_env_list_t *el,
                            int use_shim) {
    p->run_log_path[0] = '\0';
    if (req->verb == BS_RUNNER_VERB_RUNINPREFIX || !p->compat_data[0]) return;
    const char *no_log = bs_os_getenv("BLACKSMITH_NO_LOG");
    if (no_log && strcmp(no_log, "1") == 0) return;
    const char *force_log = bs_os_getenv("BLACKSMITH_RUN_LOG");
    int has_app = (p->app_id[0] && strcmp(p->app_id, "0") != 0) ? 1 : 0;
    if (!has_app && (!force_log || strcmp(force_log, "1") != 0)) return;
    const char *logs_dir = bs_shopkeep_config_get_dir(&p->cfg, BS_CONFIG_DIR_LOGS);
    char compat_link[512] = "";
    (void)bs_runner_join(compat_link, sizeof(compat_link), p->compat_data, "blacksmith-run.log");
    if (logs_dir && logs_dir[0]) {
        char runs_dir[512], fname[128];
        if (bs_runner_join(runs_dir, sizeof(runs_dir), logs_dir, "runs") == 0 &&
            snprintf(fname, sizeof(fname), "%s_blacksmith-run.log", p->app_id) < (int)sizeof(fname) &&
            bs_runner_join(p->run_log_path, sizeof(p->run_log_path), runs_dir, fname) == 0) {
            (void)bs_os_mkdir_p(runs_dir);
        }
    }
    if (!p->run_log_path[0]) bs_runner_str_copy(p->run_log_path, sizeof(p->run_log_path), compat_link);
    if (!p->run_log_path[0]) return;

    const char *tgt = (req->target_argc > 0u && req->target_argv && req->target_argv[0])
                          ? req->target_argv[0]
                          : "(none)";
    const char *vname = (req->verb == BS_RUNNER_VERB_WAITFOREXITANDRUN) ? "waitforexitandrun" : "run";
    char hdr[4096];
    int n = snprintf(hdr, sizeof(hdr),
                     "=== Blacksmith Shopkeep Runner ===\n"
                     "verb=%s app_id=%s arch=%s gfx=%s shim=%d\n"
                     "target=%s\n"
                     "loader=%s\n"
                     "dllpath_root=%s\n"
                     "WINEDLLPATH=%s\n"
                     "WINEDLLOVERRIDES=%s\n"
                     "BS_UNIXLIB_PATH=%s\n"
                     "BLACKSMITH_PATRONS_DIR=%s\n"
                     "BLACKSMITH_CASTS_DIR=%s\n"
                     "BLACKSMITH_TEMPER=%s\n"
                     "---\n",
                     vname, p->app_id, bs_shopkeep_pe_arch_str(pe ? pe->arch : BS_PE_ARCH_UNKNOWN),
                     p->gfx_drv, use_shim, tgt, p->exec_loader, p->dllpath_root,
                     env_list_find(el, "WINEDLLPATH"),
                     env_list_find(el, "WINEDLLOVERRIDES"),
                     env_list_find(el, "BS_UNIXLIB_PATH"),
                     env_list_find(el, "BLACKSMITH_PATRONS_DIR"),
                     env_list_find(el, "BLACKSMITH_CASTS_DIR"),
                     env_list_find(el, "BLACKSMITH_TEMPER"));
    if (n <= 0) return;
    char redacted[4096];
    const char *write_buf = hdr;
    size_t wlen = ((size_t)n < sizeof(hdr)) ? (size_t)n : (sizeof(hdr) - 1u);
    if (bs_shopkeep_config_redact_text(&p->cfg, hdr, redacted, sizeof(redacted)) == BS_CONFIG_OK) {
        write_buf = redacted;
        wlen = strlen(redacted);
    }
    if (req->verb == BS_RUNNER_VERB_WAITFOREXITANDRUN) {
        (void)bs_os_write_file_atomic(p->run_log_path, write_buf, wlen);
    } else {
        bs_os_file_t *f = bs_os_file_open(p->run_log_path, BS_OS_FILE_APPEND);
        if (f) {
            (void)bs_os_file_write(f, write_buf, wlen);
            (void)bs_os_file_close(f);
        }
    }
    if (compat_link[0] && strcmp(compat_link, p->run_log_path) != 0) {
        (void)bs_os_symlink(p->run_log_path, compat_link, 1);
    }
}

static int spawn_and_wait_with_env(const bs_runner_env_list_t *el, const char *const *argv,
                                   const char *log_path_or_null, int *out_exit, int *out_sig) {
    char **envp = bs_os_env_build_merged((const char *const *)el->items, el->count);
    if (!envp) return BS_RUNNER_ERR_SPAWN;

    bs_os_proc_desc_t desc;
    (void)bs_mem_zero(NULL, &desc, sizeof(desc));
    desc.argv     = argv;
    desc.envp     = (const char *const *)envp;
    desc.log_path = (log_path_or_null && log_path_or_null[0]) ? log_path_or_null : NULL;
    desc.flags    = BS_OS_PROC_NEW_PGROUP | BS_OS_PROC_WATCH_TERMSIG;
    bs_os_proc_t *proc = bs_os_proc_spawn(&desc);
    bs_os_env_free(envp);
    if (!proc) return BS_RUNNER_ERR_SPAWN;

    int ec = 0, sig = 0;
    bs_os_proc_wait_rc_t wr = bs_os_proc_wait(proc, 0u, &ec, &sig);
    if (wr == BS_OS_PROC_SIGNALED) {
        (void)bs_os_proc_terminate(proc, 0);
        if (bs_os_proc_wait(proc, 2000u, NULL, NULL) == BS_OS_PROC_TIMEOUT) {
            (void)bs_os_proc_terminate(proc, 1);
            (void)bs_os_proc_wait(proc, 1000u, NULL, NULL);
        }
        ec = 128 + sig;
    } else if (wr != BS_OS_PROC_EXITED) {
        bs_os_proc_destroy(proc);
        return BS_RUNNER_ERR_SPAWN;
    }
    bs_os_proc_destroy(proc);
    *out_exit = ec;
    *out_sig  = sig;
    return BS_RUNNER_OK;
}

static int resolve_alert_app_bin(const bs_runner_req_t *req, const bs_runner_paths_t *p,
                                 char *out, size_t cap) {
    char c1[512] = "", c2[512] = "";
    if (p->tool_dir[0])  (void)bs_runner_join(c1, sizeof(c1), p->tool_dir, "../../MacOS/Blacksmith");
    if (p->build_dir[0]) (void)bs_runner_join(c2, sizeof(c2), p->build_dir, "../../../MacOS/Blacksmith");
    const char *cands[4] = {
        req->app_bin,
        c1,
        c2,
        "/Applications/Blacksmith.app/Contents/MacOS/Blacksmith",
    };
    for (uint32_t i = 0u; i < 4u; i++) {
        if (cands[i] && cands[i][0] && bs_os_path_executable(cands[i])) {
            bs_runner_str_copy(out, cap, cands[i]);
            return 1;
        }
    }
    return 0;
}

static const char *runner_target_basename(const bs_runner_req_t *req) {
    if (!req || req->target_argc == 0u || !req->target_argv || !req->target_argv[0]) return "This game";
    const char *t = req->target_argv[0];
    const char *sl = strrchr(t, '/');
    const char *bs = strrchr(t, '\\');
    const char *sep = (bs && (!sl || bs > sl)) ? bs : sl;
    return (sep && sep[1]) ? (sep + 1) : t;
}

static int prompt_missing_caps_gui(const bs_runner_req_t *req, const bs_runner_paths_t *p,
                                   const bs_cap_check_result_t *cap_res) {
    const char *hl = bs_os_getenv("BLACKSMITH_HEADLESS");
    if (req->no_ui_prompt || (hl && strcmp(hl, "1") == 0)) return BS_RUNNER_ERR_MISSING_CAP;

    char app_bin[512];
    if (!resolve_alert_app_bin(req, p, app_bin, sizeof(app_bin))) return BS_RUNNER_ERR_MISSING_CAP;

    char apis[160], missing[320], disabled[320];
    bs_shopkeep_cap_format_csv(cap_res, apis, sizeof(apis),
                               missing, sizeof(missing), disabled, sizeof(disabled));
    const char *pdir = p->patrons_dir[0] ? p->patrons_dir
                                         : bs_shopkeep_config_get_dir(&p->cfg, BS_CONFIG_DIR_PATRONS);
    const char *argv[14] = {
        app_bin, "--warn-missing-cap",
        "--game", runner_target_basename(req),
        "--api", apis,
        "--missing", missing,
        "--disabled", disabled,
        "--patrons-dir", pdir,
        NULL,
    };
    bs_os_proc_desc_t desc;
    (void)bs_mem_zero(NULL, &desc, sizeof(desc));
    desc.argv = argv;
    bs_os_proc_t *proc = bs_os_proc_spawn(&desc);
    if (!proc) return BS_RUNNER_ERR_MISSING_CAP;
    int ec = 12;
    bs_os_proc_wait_rc_t wr = bs_os_proc_wait(proc, 0u, &ec, NULL);
    bs_os_proc_destroy(proc);
    return (wr == BS_OS_PROC_EXITED && ec == 11) ? BS_RUNNER_OK : BS_RUNNER_ERR_MISSING_CAP;
}

static int verify_launch_patron_caps(const bs_runner_req_t *req, const bs_runner_paths_t *p,
                                     const bs_pe_probe_info_t *pe, const bs_shopkeep_policy_t *pol,
                                     bs_runner_result_t *out, char *err_buf, size_t err_cap) {
    if (req->verb != BS_RUNNER_VERB_RUN && req->verb != BS_RUNNER_VERB_WAITFOREXITANDRUN) {
        return BS_RUNNER_OK;
    }
    if (!pe || pe->api_mask == 0u || req->ignore_missing_caps) return BS_RUNNER_OK;
    const char *ign = bs_os_getenv("BLACKSMITH_IGNORE_MISSING_PATRONS");
    if (ign && strcmp(ign, "1") == 0) return BS_RUNNER_OK;

    bs_cap_check_result_t cap_res;
    if (bs_shopkeep_cap_check(pe->api_mask, p->patrons_dir, pol, &cap_res) != BS_CAP_CHECK_MISSING) {
        return BS_RUNNER_OK;
    }
    if (out) {
        out->missing_cap_count  = cap_res.missing_count;
        out->disabled_cap_count = cap_res.disabled_count;
    }
    bs_shopkeep_cap_format_summary(&cap_res, err_buf, err_cap);
    return prompt_missing_caps_gui(req, p, &cap_res);
}

static int plan_launch_state(const bs_runner_req_t *req, bs_runner_paths_t *p,
                             bs_pe_probe_info_t *pe, const bs_shopkeep_policy_t *pol,
                             bs_shelf_plan_t *plan, bs_runner_result_t *out,
                             char *err_buf, size_t err_cap) {
    if (req->target_argc > 0u && req->target_argv && req->target_argv[0] &&
        bs_os_path_exists(req->target_argv[0])) {
        (void)bs_shopkeep_pe_probe(req->target_argv[0], pe);
    }

    int cap_rc = verify_launch_patron_caps(req, p, pe, pol, out, err_buf, err_cap);
    if (cap_rc != BS_RUNNER_OK) return cap_rc;

    bs_shelf_catalog_t *cat = bs_shopkeep_shelf_catalog_create(NULL);
    if (!cat) return BS_RUNNER_ERR_PLAN;
    if (p->shelves_dir[0]) (void)bs_shopkeep_shelf_catalog_load_dir(cat, p->shelves_dir);

    bs_shelf_plan_req_t preq;
    (void)bs_mem_zero(NULL, &preq, sizeof(preq));
    preq.build_dir         = p->build_dir;
    preq.runner_id         = req->runner_id;
    preq.pe_info           = pe;
    preq.policy            = pol;
    preq.requested_shelves = req->requested_shelves;
    preq.requested_count   = req->requested_count;
    preq.disabled_shelves  = req->disabled_shelves;
    preq.disabled_count    = req->disabled_count;
    preq.patrons_dir       = p->patrons_dir;
    preq.install_path      = p->install_path;
    const char *no_dxvk = bs_os_getenv("BLACKSMITH_NO_DXVK");
    if (no_dxvk && strcmp(no_dxvk, "1") == 0) preq.no_dxvk = 1;
    const char *no_vkd3d = bs_os_getenv("BLACKSMITH_NO_VKD3D");
    if (no_vkd3d && strcmp(no_vkd3d, "1") == 0) preq.no_vkd3d = 1;

    int rc = bs_shopkeep_shelf_plan_launch(cat, &preq, plan, err_buf, err_cap);
    bs_shopkeep_shelf_catalog_destroy(cat);
    return (rc == BS_SHELF_OK) ? BS_RUNNER_OK : BS_RUNNER_ERR_PLAN;
}

static int exec_wine_launch(const bs_runner_req_t *req, bs_runner_paths_t *p,
                            const bs_pe_probe_info_t *pe,
                            const bs_shelf_plan_t *plan, bs_runner_stage_state_t *st,
                            bs_runner_result_t *out, char *err_buf, size_t err_cap) {
    int is_rip     = (req->verb == BS_RUNNER_VERB_RUNINPREFIX) ? 1 : 0;
    int is_install = (req->verb == BS_RUNNER_VERB_RUN) ? 1 : 0;
    int rc = BS_RUNNER_OK;

    if (!is_rip) {
        rc = bs_runner_ensure_prefix_ready(p, err_buf, err_cap);
        if (rc != BS_RUNNER_OK) return rc;
    }
    bs_runner_prepare_steamuser_profile(p);
    if (!is_rip) {
        if (!is_install) {
            rc = bs_runner_stage_dlls_and_drv(p, plan, st);
            if (rc != BS_RUNNER_OK) {
                if (err_buf && err_cap > 0u) (void)snprintf(err_buf, err_cap, "failed to stage Wine DLLs/driver");
                return rc;
            }
        }
        if (req->use_steam_shim >= 0) bs_runner_stage_steam_bridge(p, st);
        rc = bs_runner_provision_runtimes(p, plan, err_buf, err_cap);
        if (rc != BS_RUNNER_OK) return rc;
        bs_runner_stage_registries(p, plan, is_install, st);
        st->vc140_split_guarded = bs_runner_detect_vc140_split(p->pfx_dir);
        bs_runner_resolve_data_and_caches(p);
        if (!is_install) bs_runner_seed_display(p);
        bs_runner_prepare_dllpath_overlay(p, st);

        const char *no_bun = bs_os_getenv("BLACKSMITH_NO_APP_BUNDLE");
        const char *hl     = bs_os_getenv("BLACKSMITH_HEADLESS");
        const char *tgt    = (req->target_argc > 0u && req->target_argv) ? req->target_argv[0] : NULL;
        if (req->verb == BS_RUNNER_VERB_WAITFOREXITANDRUN && !req->no_app_bundle &&
            (!no_bun || strcmp(no_bun, "1") != 0) && (!hl || strcmp(hl, "1") != 0)) {
            out->game_mode_bundle_used = bs_runner_prepare_gamemode_bundle(p, tgt);
        }
        if (!is_install && (!hl || strcmp(hl, "1") != 0) && !p->game_icon_path[0]) {
            bs_runner_prepare_game_icon_fallback(p, tgt);
        }
    }

    bs_runner_env_list_t *el = (bs_runner_env_list_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*el));
    if (!el) return BS_RUNNER_ERR_SPAWN;
    bs_runner_env_init(el);
    const char *tgt_exe = (req->target_argc > 0u && req->target_argv) ? req->target_argv[0] : NULL;
    bs_runner_build_launch_env(p, plan, st, pe, tgt_exe, is_rip, el);

    int use_shim = (!is_rip && req->use_steam_shim >= 0 && st->steam_shim_ready) ? 1 : 0;
    prepare_run_log(req, p, pe, el, use_shim);
    size_t max_argc = (size_t)req->target_argc + 4u;
    const char **argv = (const char **)bs_mem_host_calloc(NULL, max_argc, sizeof(*argv));
    if (!argv) {
        bs_runner_env_destroy(el);
        bs_mem_host_free(NULL, el);
        return BS_RUNNER_ERR_SPAWN;
    }
    uint32_t ac = 0u;
    argv[ac++] = p->exec_loader;
    if (use_shim) argv[ac++] = "C:\\Program Files (x86)\\Steam\\steam.exe";
    for (uint32_t i = 0u; i < req->target_argc; i++) {
        if (req->target_argv && req->target_argv[i]) argv[ac++] = req->target_argv[i];
    }
    argv[ac] = NULL;

    out->steam_shim_used     = use_shim;
    out->vc140_split_guarded = st->vc140_split_guarded;
    rc = spawn_and_wait_with_env(el, argv, p->run_log_path, &out->exit_code, &out->signaled_sig);
    if (rc != BS_RUNNER_OK && err_buf && err_cap > 0u) {
        (void)snprintf(err_buf, err_cap, "failed to spawn %s", p->exec_loader);
    }

    bs_mem_host_free(NULL, argv);
    bs_runner_env_destroy(el);
    bs_mem_host_free(NULL, el);
    return rc;
}

static int resolve_native_binaries(const bs_runner_req_t *req, bs_runner_paths_t *p,
                                   const bs_shelf_plan_t *plan, char *err_buf, size_t err_cap) {
    if (plan->runner_root[0]) {
        bs_runner_str_copy(p->runner_root, sizeof(p->runner_root), plan->runner_root);
        bs_runner_canonicalize(p->runner_root, sizeof(p->runner_root));
    }
    if (plan->loader_path[0]) {
        if (!bs_os_path_executable(plan->loader_path)) {
            if (err_buf && err_cap > 0u) {
                (void)snprintf(err_buf, err_cap, "native runner loader '%s' is not executable",
                               plan->loader_path);
            }
            return BS_RUNNER_ERR_NO_RUNNER;
        }
        bs_runner_str_copy(p->loader_path, sizeof(p->loader_path), plan->loader_path);
        bs_runner_canonicalize(p->loader_path, sizeof(p->loader_path));
        bs_runner_str_copy(p->exec_loader, sizeof(p->exec_loader), p->loader_path);
        return BS_RUNNER_OK;
    }
    if (req->target_argc == 0u || !req->target_argv || !req->target_argv[0] ||
        !bs_os_path_executable(req->target_argv[0])) {
        if (err_buf && err_cap > 0u) {
            (void)snprintf(err_buf, err_cap, "native target executable is missing or not executable");
        }
        return BS_RUNNER_ERR_NO_RUNNER;
    }
    p->exec_loader[0] = '\0';
    return BS_RUNNER_OK;
}

static int exec_native_launch(const bs_runner_req_t *req, bs_runner_paths_t *p,
                              const bs_pe_probe_info_t *pe, const bs_shelf_plan_t *plan,
                              bs_runner_result_t *out, char *err_buf, size_t err_cap) {
    bs_runner_resolve_data_and_caches(p);
    bs_runner_env_list_t *el = (bs_runner_env_list_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*el));
    if (!el) return BS_RUNNER_ERR_SPAWN;
    bs_runner_env_init(el);
    const char *tgt = (req->target_argc > 0u && req->target_argv) ? req->target_argv[0] : NULL;
    bs_runner_build_native_env(p, plan, tgt, el);
    prepare_run_log(req, p, pe, el, 0);

    size_t max_argc = (size_t)req->target_argc + 2u;
    const char **argv = (const char **)bs_mem_host_calloc(NULL, max_argc, sizeof(*argv));
    if (!argv) {
        bs_runner_env_destroy(el);
        bs_mem_host_free(NULL, el);
        return BS_RUNNER_ERR_SPAWN;
    }
    uint32_t ac = 0u;
    if (p->exec_loader[0]) argv[ac++] = p->exec_loader;
    for (uint32_t i = 0u; i < req->target_argc; i++) {
        if (req->target_argv && req->target_argv[i]) argv[ac++] = req->target_argv[i];
    }
    argv[ac] = NULL;

    int rc = BS_RUNNER_ERR_INVALID;
    if (ac > 0u) {
        rc = spawn_and_wait_with_env(el, argv, p->run_log_path, &out->exit_code, &out->signaled_sig);
        if (rc != BS_RUNNER_OK && err_buf && err_cap > 0u) {
            (void)snprintf(err_buf, err_cap, "failed to spawn %s", argv[0]);
        }
    }
    bs_mem_host_free(NULL, argv);
    bs_runner_env_destroy(el);
    bs_mem_host_free(NULL, el);
    return rc;
}

static void load_launch_policy(const bs_runner_paths_t *paths, bs_shopkeep_policy_t *pol,
                               char *out_conf, size_t cap) {
    if (!pol || !paths || !out_conf || cap == 0u) return;
    out_conf[0] = '\0';
    if (paths->strict_app_root) {
        const char *env_c = bs_os_getenv("BLACKSMITH_PATRONS_CONF");
        bs_os_stat_t st;
        if (env_c && env_c[0] && bs_os_stat(env_c, &st) == 0 && !st.is_dir) {
            bs_runner_str_copy(out_conf, cap, env_c);
        } else if (paths->app_data_dir[0]) {
            char cand[560];
            if (bs_runner_join(cand, sizeof(cand), paths->app_data_dir, "Config/patrons.conf") == 0 &&
                bs_os_stat(cand, &st) == 0 && !st.is_dir) {
                bs_runner_str_copy(out_conf, cap, cand);
            }
        }
    } else {
        (void)bs_shopkeep_policy_resolve_path(paths->build_dir, out_conf, cap);
    }
    if (out_conf[0]) (void)bs_shopkeep_policy_load_file(pol, out_conf);
}

int bs_shopkeep_runner_exec(const bs_runner_req_t *req, bs_runner_result_t *out,
                            char *err_buf, size_t err_cap) {
    if (err_buf && err_cap > 0u) err_buf[0] = '\0';
    if (!req || !out || req->verb == BS_RUNNER_VERB_NONE) return BS_RUNNER_ERR_INVALID;
    (void)bs_mem_zero(NULL, out, sizeof(*out));

    bs_runner_paths_t *paths = (bs_runner_paths_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*paths));
    if (!paths) return BS_RUNNER_ERR_SPAWN;
    resolve_initial_paths(req, paths);

    if (req->verb == BS_RUNNER_VERB_GETCOMPATPATH || req->verb == BS_RUNNER_VERB_GETNATIVEPATH) {
        int prc = handle_path_verb(req, paths, out);
        bs_mem_host_free(NULL, paths);
        return prc;
    }

    bs_pe_probe_info_t pe;
    (void)bs_mem_zero(NULL, &pe, sizeof(pe));
    bs_shelf_plan_t *plan = (bs_shelf_plan_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*plan));
    bs_runner_stage_state_t *st = (bs_runner_stage_state_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*st));
    if (!plan || !st) {
        bs_mem_host_free(NULL, st);
        bs_mem_host_free(NULL, plan);
        bs_mem_host_free(NULL, paths);
        return BS_RUNNER_ERR_SPAWN;
    }

    bs_shopkeep_policy_t *pol = bs_shopkeep_policy_create(NULL);
    if (!pol) {
        bs_mem_host_free(NULL, st);
        bs_mem_host_free(NULL, plan);
        bs_mem_host_free(NULL, paths);
        return BS_RUNNER_ERR_SPAWN;
    }
    load_launch_policy(paths, pol, paths->patrons_conf, sizeof(paths->patrons_conf));

    int rc = plan_launch_state(req, paths, &pe, pol, plan, out, err_buf, err_cap);
    int is_native = ((plan->runner_abi & BS_SHELF_ABI_DARWIN_ARM64) != 0u) ? 1 : 0;
    if (rc == BS_RUNNER_OK) {
        rc = is_native ? resolve_native_binaries(req, paths, plan, err_buf, err_cap)
                       : resolve_runner_binaries(paths, plan, err_buf, err_cap);
    }
    if (rc == BS_RUNNER_OK) {
        out->probed_arch  = pe.arch;
        out->dlss_active  = plan->dlss_active;
        out->dxvk_active  = plan->dxvk_active;
        out->vkd3d_active = plan->vkd3d_active;
        if (is_native) {
            rc = exec_native_launch(req, paths, &pe, plan, out, err_buf, err_cap);
        } else {
            detect_gfx_driver(paths);
            rc = exec_wine_launch(req, paths, &pe, plan, st, out, err_buf, err_cap);
            bs_runner_unwind_staging(paths, st);
        }
    }

    bs_shopkeep_policy_destroy(pol);
    bs_mem_host_free(NULL, st);
    bs_mem_host_free(NULL, plan);
    bs_mem_host_free(NULL, paths);
    return rc;
}
