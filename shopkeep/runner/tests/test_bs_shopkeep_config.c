/* Blacksmith/shopkeep/runner/tests/test_bs_shopkeep_config.c — Universal Config tests. */
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"
#include "bs_shopkeep_config.h"
#include <stdio.h>
#include <string.h>

static int g_fail = 0;
#define CHECK(c, m) do { if (!(c)) { fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, (m)); g_fail++; } } while (0)

static void clear_cfg_env(void) {
    static const char *const kV[] = {
        "BLACKSMITH_DIR", "BLACKSMITH_APP_DATA_DIR", "BLACKSMITH_PATRONS_DIR", "BLACKSMITH_FORGE_DIR",
        "BLACKSMITH_RUNTIME_DIR", "BLACKSMITH_LOGS_DIR", "BLACKSMITH_WINE_DIR", "BLACKSMITH_CONFIG_DIR",
        "BLACKSMITH_SHELVES_DIR", "BLACKSMITH_CASTS_DIR", "BLACKSMITH_SDK_DIR", "BLACKSMITH_CACHE_DIR",
        "BLACKSMITH_CONFIG_CONF", "BLACKSMITH_WIN_GPU_TEMPER"
    };
    for (size_t i = 0u; i < sizeof(kV) / sizeof(kV[0]); i++) (void)bs_os_unsetenv(kV[i]);
}

static void test_defaults_and_save_reload(const char *tmp, const char *home) {
    bs_config_paths_t p, r, ov;
    char exp[BS_CONFIG_PATH_MAX], reloc[BS_CONFIG_PATH_MAX], cust_p[BS_CONFIG_PATH_MAX], mir[BS_CONFIG_PATH_MAX];
    clear_cfg_env();
    CHECK(strcmp(bs_shopkeep_config_dir_key(BS_CONFIG_DIR_FORGE), "forge_dir") == 0, "forge key");
    CHECK(strcmp(bs_shopkeep_config_dir_label(BS_CONFIG_DIR_WINE), "Blacksmith WINE Folder") == 0, "wine label");
    CHECK(bs_shopkeep_config_resolve(NULL, &p) == BS_CONFIG_OK && p.abi_version == BS_CONFIG_ABI_V1 && p.custom_mask == 0u, "defaults");
    snprintf(exp, sizeof(exp), "%s/Library/Application Support/Blacksmith/Runtime", home);
    CHECK(strcmp(bs_shopkeep_config_get_dir(&p, BS_CONFIG_DIR_FORGE), exp) == 0, "default forge dir");

    snprintf(reloc, sizeof(reloc), "%s/RelocRoot", tmp);
    snprintf(cust_p, sizeof(cust_p), "%s/CustomPatrons", tmp);
    (void)bs_mem_zero(NULL, &ov, sizeof(ov));
    snprintf(ov.dirs[BS_CONFIG_DIR_BLACKSMITH], sizeof(ov.dirs[0]), "%s", reloc);
    snprintf(ov.dirs[BS_CONFIG_DIR_PATRONS], sizeof(ov.dirs[0]), "%s", cust_p);
    snprintf(ov.win_gpu_temper, sizeof(ov.win_gpu_temper), "%s", "RTX_5080");
    CHECK(bs_shopkeep_config_save_file(NULL, &ov) == BS_CONFIG_OK, "save anchor + mirror");
    snprintf(mir, sizeof(mir), "%s/Config/blacksmith.conf", reloc);
    CHECK(bs_os_path_exists(mir) == 1, "relocated mirror exists");

    CHECK(bs_shopkeep_config_resolve(NULL, &r) == BS_CONFIG_OK, "resolve saved conf");
    CHECK(strcmp(r.dirs[BS_CONFIG_DIR_BLACKSMITH], reloc) == 0 && strcmp(r.dirs[BS_CONFIG_DIR_PATRONS], cust_p) == 0 &&
          strcmp(r.win_gpu_temper, "rtx_5080") == 0, "reloaded paths + win_gpu_temper");
    (void)bs_os_setenv("BLACKSMITH_WIN_GPU_TEMPER", "rtx_5060", 1);
    CHECK(bs_shopkeep_config_resolve(NULL, &r) == BS_CONFIG_OK && strcmp(r.win_gpu_temper, "rtx_5060") == 0, "env win_gpu_temper");
    (void)bs_os_setenv("BLACKSMITH_WIN_GPU_TEMPER", "auto", 1);
    CHECK(bs_shopkeep_config_resolve(NULL, &r) == BS_CONFIG_OK && r.win_gpu_temper[0] == '\0', "auto clears win_gpu_temper");
    (void)bs_os_unsetenv("BLACKSMITH_WIN_GPU_TEMPER");
    CHECK((r.custom_mask & BS_CONFIG_CUSTOM_BIT(BS_CONFIG_DIR_PATRONS)) != 0u &&
          (r.custom_mask & BS_CONFIG_CUSTOM_BIT(BS_CONFIG_DIR_LOGS)) == 0u, "custom mask bits");
    CHECK(bs_shopkeep_config_ensure_dirs(&r) == BS_CONFIG_OK && bs_os_path_exists(r.dirs[BS_CONFIG_DIR_LOGS]) == 1, "ensure_dirs");

    char env_l[BS_CONFIG_PATH_MAX], ov_l[BS_CONFIG_PATH_MAX];
    snprintf(env_l, sizeof(env_l), "%s/EnvLogs", tmp);
    snprintf(ov_l, sizeof(ov_l), "%s/OvLogs", tmp);
    (void)bs_os_setenv("BLACKSMITH_LOGS_DIR", env_l, 1);
    CHECK(bs_shopkeep_config_resolve(NULL, &r) == BS_CONFIG_OK && strcmp(r.dirs[BS_CONFIG_DIR_LOGS], env_l) == 0, "env overrides conf");
    (void)bs_mem_zero(NULL, &ov, sizeof(ov));
    snprintf(ov.dirs[BS_CONFIG_DIR_LOGS], sizeof(ov.dirs[0]), "%s", ov_l);
    CHECK(bs_shopkeep_config_resolve(&ov, &r) == BS_CONFIG_OK && strcmp(r.dirs[BS_CONFIG_DIR_LOGS], ov_l) == 0, "caller overrides env");
    char sbox[BS_CONFIG_PATH_MAX], exp_sp[BS_CONFIG_PATH_MAX];
    snprintf(sbox, sizeof(sbox), "%s/IsolatedBox", tmp);
    snprintf(exp_sp, sizeof(exp_sp), "%s/Patrons", sbox);
    (void)bs_mem_zero(NULL, &ov, sizeof(ov));
    snprintf(ov.config_file, sizeof(ov.config_file), "%s/Config/blacksmith.conf", sbox);
    snprintf(ov.dirs[BS_CONFIG_DIR_BLACKSMITH], sizeof(ov.dirs[0]), "%s", sbox);
    CHECK(bs_shopkeep_config_resolve(&ov, &r) == BS_CONFIG_OK &&
          strcmp(r.dirs[BS_CONFIG_DIR_PATRONS], exp_sp) == 0 &&
          strcmp(r.dirs[BS_CONFIG_DIR_LOGS], env_l) != 0, "isolated config_file ignores host conf & env");

    char hash_conf[BS_CONFIG_PATH_MAX], hash_dir[BS_CONFIG_PATH_MAX], hash_body[1024];
    snprintf(hash_conf, sizeof(hash_conf), "%s/hash_path.conf", tmp);
    snprintf(hash_dir, sizeof(hash_dir), "%s/Games#1/Blacksmith", tmp);
    snprintf(hash_body, sizeof(hash_body), "# comment\nblacksmith_dir = %s # trailing comment\n", hash_dir);
    CHECK(bs_os_write_file_atomic(hash_conf, hash_body, strlen(hash_body)) == 0, "write hash_path.conf");
    CHECK(bs_shopkeep_config_load_file(hash_conf, &r) == BS_CONFIG_OK &&
          strcmp(r.dirs[BS_CONFIG_DIR_BLACKSMITH], hash_dir) == 0, "preserve '#' inside config path");
    clear_cfg_env();
}

static void test_display_and_redaction(const char *tmp, const char *home) {
    bs_config_paths_t p;
    char out[512], path[BS_CONFIG_PATH_MAX], raw[1024];
    clear_cfg_env();
    CHECK(bs_shopkeep_config_resolve(NULL, &p) == BS_CONFIG_OK, "resolve custom");
    CHECK(bs_shopkeep_config_format_display(&p, p.dirs[BS_CONFIG_DIR_PATRONS], out, sizeof(out)) == BS_CONFIG_OK &&
          strcmp(out, "\xe2\x80\xa6/CustomPatrons") == 0, "custom patrons shows leaf only");
    (void)bs_os_unlink(p.config_file);
    CHECK(bs_shopkeep_config_resolve(NULL, &p) == BS_CONFIG_OK, "resolve default");
    CHECK(bs_shopkeep_config_format_display(&p, p.dirs[BS_CONFIG_DIR_BLACKSMITH], out, sizeof(out)) == BS_CONFIG_OK &&
          strcmp(out, "Blacksmith") == 0, "default root tag");
    snprintf(path, sizeof(path), "%s/vk.patron", p.dirs[BS_CONFIG_DIR_PATRONS]);
    CHECK(bs_shopkeep_config_format_display(&p, path, out, sizeof(out)) == BS_CONFIG_OK &&
          strcmp(out, "Patrons/vk.patron") == 0, "managed child");
    CHECK(bs_shopkeep_config_format_display(&p, home, out, sizeof(out)) == BS_CONFIG_OK && strcmp(out, "~") == 0, "HOME hides user");
    snprintf(path, sizeof(path), "%s/Outside/secret.log", tmp);
    CHECK(bs_shopkeep_config_format_display(&p, path, out, sizeof(out)) == BS_CONFIG_OK &&
          strcmp(out, "\xe2\x80\xa6/secret.log") == 0 && strstr(out, tmp) == NULL, "outside leaf only");
    snprintf(raw, sizeof(raw), "loaded %s/vk.patron from %s/notes.txt", p.dirs[BS_CONFIG_DIR_PATRONS], home);
    CHECK(bs_shopkeep_config_redact_text(&p, raw, out, sizeof(out)) == BS_CONFIG_OK &&
          strcmp(out, "loaded Patrons/vk.patron from ~/notes.txt") == 0, "redact managed + HOME");
}

int main(void) {
    char tmp[256], home[256];
    snprintf(tmp, sizeof(tmp), "/tmp/bs_cfg_test_%u", bs_os_pid());
    snprintf(home, sizeof(home), "%s/fake_home", tmp);
    (void)bs_os_remove_tree(tmp);
    (void)bs_os_mkdir_p(home);
    (void)bs_os_setenv("HOME", home, 1);
    test_defaults_and_save_reload(tmp, home);
    test_display_and_redaction(tmp, home);
    (void)bs_os_remove_tree(tmp);
    if (g_fail == 0) printf("[PASS] test_bs_shopkeep_config (all Universal Config checks green)\n");
    return g_fail ? 1 : 0;
}
