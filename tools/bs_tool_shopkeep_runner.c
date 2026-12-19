/*
 * Blacksmith/tools/bs_tool_shopkeep_runner.c
 * Thin Pure-C23 CLI entry point (`build/bs_shopkeep_runner`) over
 * `libbs_shopkeep_runner.a` + `libbs_bellows.a` (strictly `/usr/lib/libSystem.B.dylib`,
 * zero Apple frameworks, zero Python, zero NotProton runner).
 */
#include "bs_shopkeep_runner.h"

#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define BS_CLI_MAX_SHELVES 16u

static void cli_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    if (n > 0u) (void)bs_mem_copy(NULL, dst, cap, src, n);
    dst[n] = '\0';
}

static void cli_parse_csv_env(const char *env_name, char storage[][48],
                              const char *ptrs[], uint32_t *cnt) {
    const char *raw = bs_os_getenv(env_name);
    if (!raw || !raw[0]) return;
    const char *p = raw;
    while (*p && *cnt < BS_CLI_MAX_SHELVES) {
        const char *c = strchr(p, ',');
        size_t len = c ? (size_t)(c - p) : strlen(p);
        while (len > 0u && (*p == ' ' || *p == '\t')) { p++; len--; }
        while (len > 0u && (p[len - 1u] == ' ' || p[len - 1u] == '\t')) len--;
        if (len > 0u) {
            if (len >= 48u) len = 47u;
            (void)bs_mem_copy(NULL, storage[*cnt], 48u, p, len);
            storage[*cnt][len] = '\0';
            ptrs[*cnt] = storage[*cnt];
            (*cnt)++;
        }
        if (!c) break;
        p = c + 1;
    }
}

static void cli_derive_tool_dir(const char *argv0, char *out_dir, size_t cap) {
    out_dir[0] = '\0';
    char rp[512];
    if (argv0 && argv0[0] && bs_os_realpath(argv0, rp, sizeof(rp)) == 0) {
        char *sl = strrchr(rp, '/');
        if (sl && sl > rp) {
            *sl = '\0';
            cli_copy(out_dir, cap, rp);
            return;
        }
    }
    (void)bs_os_getcwd(out_dir, cap);
}

static int cli_resolve_app_root(const char *tool_dir, char *build_out, size_t bcap,
                                char *drv_out, size_t dcap) {
    if (!tool_dir || !tool_dir[0]) return 0;
    char ar_file[560];
    size_t tlen = strlen(tool_dir);
    if (tlen + 12u >= sizeof(ar_file)) return 0;
    (void)bs_mem_copy(NULL, ar_file, sizeof(ar_file), tool_dir, tlen);
    (void)bs_mem_copy(NULL, ar_file + tlen, sizeof(ar_file) - tlen, "/app-root", 10u);

    size_t len = 0u;
    char *buf = (char *)bs_os_read_file_alloc(NULL, ar_file, 1024u, &len);
    if (!buf) return 0;
    while (len > 0u && (buf[len - 1u] == '\n' || buf[len - 1u] == '\r' || buf[len - 1u] == ' ')) {
        len--;
    }
    buf[len] = '\0';
    int found = 0;
    if (len > 0u) {
        found = 1;
        size_t bl = len + 5u;
        if (bl < bcap) {
            (void)bs_mem_copy(NULL, build_out, bcap, buf, len);
            (void)bs_mem_copy(NULL, build_out + len, bcap - len, "/bin", 5u);
        }
        size_t dl = len + 9u;
        if (dl < dcap) {
            (void)bs_mem_copy(NULL, drv_out, dcap, buf, len);
            (void)bs_mem_copy(NULL, drv_out + len, dcap - len, "/bin/drv", 9u);
        }
    }
    bs_mem_host_free(NULL, buf);
    return found;
}

int main(int argc, char **argv) {
    bs_runner_req_t req;
    (void)bs_mem_zero(NULL, &req, sizeof(req));

    char req_store[BS_CLI_MAX_SHELVES][48];
    const char *req_ptrs[BS_CLI_MAX_SHELVES];
    uint32_t req_cnt = 0u;
    char dis_store[BS_CLI_MAX_SHELVES][48];
    const char *dis_ptrs[BS_CLI_MAX_SHELVES];
    uint32_t dis_cnt = 0u;

    cli_parse_csv_env("BLACKSMITH_SHELF", req_store, req_ptrs, &req_cnt);
    cli_parse_csv_env("BLACKSMITH_DISABLE_SHELF", dis_store, dis_ptrs, &dis_cnt);
    req.runner_id = bs_os_getenv("BLACKSMITH_RUNNER");

    int idx = 1;
    while (idx < argc && argv[idx][0] == '-') {
        const char *opt = argv[idx];
        if (strcmp(opt, "--") == 0) { idx++; break; }
        if (strcmp(opt, "--no-app-bundle") == 0)          { req.no_app_bundle = 1;       idx++; continue; }
        if (strcmp(opt, "--direct-wine") == 0)            { req.use_steam_shim = -1;     idx++; continue; }
        if (strcmp(opt, "--steam-shim") == 0)             { req.use_steam_shim = 1;      idx++; continue; }
        if (strcmp(opt, "--ignore-missing-patrons") == 0) { req.ignore_missing_caps = 1; idx++; continue; }
        if (strcmp(opt, "--no-ui-prompt") == 0)           { req.no_ui_prompt = 1;        idx++; continue; }
        if (strcmp(opt, "--strict-app-root") == 0)        { req.strict_app_root = 1;     idx++; continue; }
        if (idx + 1 >= argc) break;
        const char *val = argv[idx + 1];
        if (strcmp(opt, "--tool-dir") == 0)               { req.tool_dir     = val; idx += 2; continue; }
        if (strcmp(opt, "--build-dir") == 0)              { req.build_dir    = val; idx += 2; continue; }
        if (strcmp(opt, "--drv-dir") == 0)                { req.drv_dir      = val; idx += 2; continue; }
        if (strcmp(opt, "--shelves-dir") == 0)            { req.shelves_dir  = val; idx += 2; continue; }
        if (strcmp(opt, "--patrons-dir") == 0)            { req.patrons_dir  = val; idx += 2; continue; }
        if (strcmp(opt, "--app-data-dir") == 0)           { req.app_data_dir = val; idx += 2; continue; }
        if (strcmp(opt, "--app-bin") == 0)                { req.app_bin      = val; idx += 2; continue; }
        if (strcmp(opt, "--runner") == 0)                 { req.runner_id   = val; idx += 2; continue; }
        if (strcmp(opt, "--shelf") == 0 && req_cnt < BS_CLI_MAX_SHELVES) {
            req_ptrs[req_cnt++] = val;
            idx += 2;
            continue;
        }
        if (strcmp(opt, "--disable-shelf") == 0 && dis_cnt < BS_CLI_MAX_SHELVES) {
            dis_ptrs[dis_cnt++] = val;
            idx += 2;
            continue;
        }
        break;
    }

    if (idx >= argc || bs_shopkeep_runner_parse_verb(argv[idx], &req.verb) != BS_RUNNER_OK) {
        (void)bs_os_file_printf(NULL,
            "Usage: bs_shopkeep_runner [options] <getcompatpath|getnativepath|run|runinprefix|waitforexitandrun> [args...]\n");
        return 2;
    }
    idx++;

    char def_tool[512], ar_build[512], ar_drv[512];
    ar_build[0] = '\0';
    ar_drv[0]   = '\0';
    if (!req.tool_dir || !req.tool_dir[0]) {
        cli_derive_tool_dir((argc > 0) ? argv[0] : "", def_tool, sizeof(def_tool));
        req.tool_dir = def_tool;
    }
    if (!req.build_dir || !req.build_dir[0]) {
        if (cli_resolve_app_root(req.tool_dir, ar_build, sizeof(ar_build), ar_drv, sizeof(ar_drv))) {
            req.strict_app_root = 1;
            if (ar_build[0]) req.build_dir = ar_build;
            if ((!req.drv_dir || !req.drv_dir[0]) && ar_drv[0]) req.drv_dir = ar_drv;
        }
    }

    req.requested_shelves = req_ptrs;
    req.requested_count   = req_cnt;
    req.disabled_shelves  = dis_ptrs;
    req.disabled_count    = dis_cnt;
    req.target_argv       = (idx < argc) ? (const char *const *)(argv + idx) : NULL;
    req.target_argc       = (idx < argc) ? (uint32_t)(argc - idx) : 0u;

    bs_runner_result_t res;
    char err[256];
    int rc = bs_shopkeep_runner_exec(&req, &res, err, sizeof(err));
    if (rc != BS_RUNNER_OK) {
        (void)bs_os_file_printf(NULL, "bs_shopkeep_runner: %s (rc=%d)\n",
                                err[0] ? err : "launch failed", rc);
        return 1;
    }
    if (req.verb == BS_RUNNER_VERB_GETCOMPATPATH || req.verb == BS_RUNNER_VERB_GETNATIVEPATH) {
        (void)bs_os_stdout_printf("%s\n", res.stdout_line);
        return 0;
    }
    return res.exit_code;
}
