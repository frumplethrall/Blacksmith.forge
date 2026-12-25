/*
 * Blacksmith/shopkeep/runner/tests/test_bs_shopkeep_launcher.c
 * Real-boundary tests for Shopkeep's direct Wine & Steamworks launcher
 * (`bs_shopkeep_reg.h`, `bs_shopkeep_runner.h`, and `build/bs_shopkeep_runner`):
 *   T1: Atomic Wine `.reg` upsert, __ABSENT__ & value restore, NGX root cert JSON
 *   T2: `getcompatpath` & `getnativepath` CLI verb round-trips
 *   T3: `waitforexitandrun` staging, VC++ 140 split guard, Steamworks bridge,
 *       direct env (zero NOTPROTON_ENV_*), and complete exit restore
 *   T4: `SIGTERM` kqueue teardown + guaranteed symlink & registry unwind
 *   T5: macOS Game Mode `.app` wrapper (real Mach-O copy + Info.plist) &
 *       runtime Shelf SHA-256 fail-closed + unwind
 *   T6: Live `BlacksmithWINE.app` direct `runinprefix cmd /c exit` smoke launch
 *   T7: Pre-launch missing-capability gate (headless, GUI alert, override)
 *   T8: Non-shadowing empty Patrons/, BLACKSMITH_CASTS_DIR & dev_flags.conf
 *   T9: .patron Wine DLL staging, policy disable, gates, alias, cert & unwind
 *  T10: Steam Auto-Cloud `steamuser` profile normalization, $HOME sandboxing,
 *       legacy host-user no-clobber migration, user.reg fixup & live Wine test
 */
#include "bs_shopkeep_reg.h"
#include "bs_shopkeep_runner.h"

#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_fails = 0;

#define CHECK(cond, fmt, ...)                                                    \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "  [FAIL] L%d: " fmt "\n", __LINE__, ##__VA_ARGS__); \
            g_fails++;                                                           \
        }                                                                        \
    } while (0)

static void write_str(const char *path, const char *s) {
    CHECK(bs_os_write_file_atomic(path, s, strlen(s)) == 0, "write_str(%s)", path);
}

static char *read_str(const char *path) {
    size_t len = 0u;
    return (char *)bs_os_read_file_alloc(NULL, path, 4u * 1024u * 1024u, &len);
}

static void mk_file(const char *dir, const char *rel, const char *body) {
    char fp[1024];
    snprintf(fp, sizeof(fp), "%s/%s", dir, rel);
    const char *sl = strrchr(fp, '/');
    if (sl && sl > fp) {
        char par[1024];
        size_t n = (size_t)(sl - fp);
        (void)bs_mem_copy(NULL, par, sizeof(par), fp, n);
        par[n] = '\0';
        (void)bs_os_mkdir_p(par);
    }
    write_str(fp, body);
}

static void test_t1_reg_codec(const char *tmp) {
    char ureg[1024], bak[1024], sreg[1024], jpath[1024];
    snprintf(ureg, sizeof(ureg), "%s/t1_user.reg", tmp);
    snprintf(bak, sizeof(bak), "%s/t1_prev.txt", tmp);
    snprintf(sreg, sizeof(sreg), "%s/t1_sys.reg", tmp);
    snprintf(jpath, sizeof(jpath), "%s/t1_cert.json", tmp);

    const char *orig_u =
        "WINE REGISTRY Version 2\n\n"
        "[Software\\\\Wine\\\\Drivers] 1700000000\n"
        "\"Graphics\"=\"mac\"\n";
    write_str(ureg, orig_u);
    CHECK(bs_shopkeep_reg_upsert(ureg, "Software\\\\Wine\\\\Drivers", "Graphics",
                                 "\"blacksmith\"", bak) == BS_REG_OK, "T1 upsert existing");
    char *mid = read_str(ureg);
    CHECK(mid && strstr(mid, "\"Graphics\"=\"blacksmith\"\n") != NULL, "T1 mid has blacksmith");
    bs_mem_host_free(NULL, mid);

    CHECK(bs_shopkeep_reg_restore_value(ureg, "Software\\\\Wine\\\\Drivers", "Graphics", bak) ==
          BS_REG_OK, "T1 restore existing");
    char *after = read_str(ureg);
    CHECK(after && strcmp(after, orig_u) == 0, "T1 user.reg restored byte-for-byte");
    CHECK(!bs_os_path_exists(bak), "T1 backup unlinked");
    bs_mem_host_free(NULL, after);

    /* Case 2: Section absent, only subsection exists -> inserts before subsection, restores via __ABSENT__ */
    const char *sub_only =
        "WINE REGISTRY Version 2\n\n"
        "[Software\\\\Wine\\\\Drivers\\\\Vulkan] 1700000000\n"
        "\"Foo\"=\"bar\"\n";
    write_str(ureg, sub_only);
    CHECK(bs_shopkeep_reg_upsert(ureg, "Software\\\\Wine\\\\Drivers", "Graphics",
                                 "\"blacksmith\"", bak) == BS_REG_OK, "T1 insert before sub");
    mid = read_str(ureg);
    CHECK(mid && strstr(mid, "[Software\\\\Wine\\\\Drivers]") < strstr(mid, "[Software\\\\Wine\\\\Drivers\\\\Vulkan]"),
          "T1 section inserted above subsection");
    bs_mem_host_free(NULL, mid);
    CHECK(bs_shopkeep_reg_restore_value(ureg, "Software\\\\Wine\\\\Drivers", "Graphics", bak) ==
          BS_REG_OK, "T1 restore absent");
    after = read_str(ureg);
    CHECK(after && strstr(after, "\"Graphics\"=") == NULL, "T1 absent value removed on restore");
    bs_mem_host_free(NULL, after);

    /* Case 3: NGX Authenticode root cert JSON seeder */
    write_str(sreg, "WINE REGISTRY Version 2\n");
    write_str(jpath, "{\n  \"sha1\": \"AABBCCDD11223344\",\n  \"blob_hex\": \"01,02,03,ff\"\n}\n");
    CHECK(bs_shopkeep_reg_seed_ngx_root_json(sreg, jpath) == BS_REG_OK, "T1 seed ngx json");
    after = read_str(sreg);
    CHECK(after &&
          strstr(after, "SystemCertificates\\\\Root\\\\Certificates\\\\AABBCCDD11223344") != NULL &&
          strstr(after, "\"Blob\"=hex:01,02,03,ff\n") != NULL,
          "T1 ngx root cert seeded");
    bs_mem_host_free(NULL, after);
    printf("[PASS] T1: bs_shopkeep_reg atomic upsert, __ABSENT__/value restore, and NGX JSON cert\n");
}

static void run_cli_capture(const char *cli, const char *compat, const char *verb,
                            const char *arg, char *out, size_t cap) {
    (void)bs_os_setenv("STEAM_COMPAT_DATA_PATH", compat, 1);
    const char *argv[4] = { cli, verb, arg, NULL };
    size_t len = 0u;
    int rc = bs_os_run_capture(argv, 5000u, out, cap, &len);
    (void)bs_os_unsetenv("STEAM_COMPAT_DATA_PATH");
    CHECK(rc == 0, "CLI %s %s rc=%d", verb, arg ? arg : "", rc);
    while (len > 0u && (out[len - 1u] == '\n' || out[len - 1u] == '\r')) out[--len] = '\0';
}

static void test_t2_path_verbs(const char *tmp, const char *cli) {
    char compat[512], out[1024], arg[512], want[512];
    snprintf(compat, sizeof(compat), "%s/t2_compat", tmp);

    run_cli_capture(cli, compat, "getcompatpath", NULL, out, sizeof(out));
    CHECK(strcmp(out, compat) == 0, "T2 getcompatpath bare got '%s'", out);

    run_cli_capture(cli, compat, "getcompatpath", "/tmp/foo/bar.exe", out, sizeof(out));
    CHECK(strcmp(out, "Z:\\tmp\\foo\\bar.exe") == 0, "T2 getcompatpath Z: got '%s'", out);

    snprintf(arg, sizeof(arg), "%s/pfx/drive_c/game/app.exe", compat);
    run_cli_capture(cli, compat, "getcompatpath", arg, out, sizeof(out));
    CHECK(strcmp(out, "C:\\game\\app.exe") == 0, "T2 getcompatpath C: got '%s'", out);

    run_cli_capture(cli, compat, "getnativepath", "C:\\game\\app.exe", out, sizeof(out));
    snprintf(want, sizeof(want), "%s/pfx/drive_c/game/app.exe", compat);
    CHECK(strcmp(out, want) == 0, "T2 getnativepath C: got '%s'", out);

    run_cli_capture(cli, compat, "getnativepath", "Z:\\tmp\\foo\\bar.exe", out, sizeof(out));
    CHECK(strcmp(out, "/tmp/foo/bar.exe") == 0, "T2 getnativepath Z: got '%s'", out);
    printf("[PASS] T2: bs_shopkeep_runner getcompatpath & getnativepath CLI verbs\n");
}

static void populate_mock_env(const char *tmp, char *bdir, size_t bcap,
                              char *ddir, size_t dcap, char *sdir, size_t scap,
                              char *compat, size_t ccap, char *game_dir, size_t gcap) {
    snprintf(bdir, bcap, "%s/mock_build", tmp);
    snprintf(ddir, dcap, "%s/mock_drv", tmp);
    snprintf(sdir, scap, "%s/mock_steam_bridge", tmp);
    snprintf(compat, ccap, "%s/mock_compat", tmp);
    snprintf(game_dir, gcap, "%s/mock_game", tmp);

    mk_file(bdir, "bs_forge_ingress.so", "SO");
    mk_file(bdir, "arm64ec/vulkan-1.dll", "VK64");
    mk_file(bdir, "arm64ec/bs_forge_ingress.dll", "ING64");
    mk_file(bdir, "i386/vulkan-1.dll", "VK32");
    mk_file(bdir, "i386/bs_forge_ingress.dll", "ING32");
    char dlss_p[512];
    snprintf(dlss_p, sizeof(dlss_p), "%s/mock_patrons/dlss.patron", tmp);
    mk_file(dlss_p, "Contents/MacOS/dlss", "MACH_O_STUB");
    mk_file(dlss_p, "Contents/Resources/manifest.conf",
            "schema = 1\nstem = dlss\nexec = dlss\n"
            "wine_gate = dlss\n"
            "wine_dlls = _nvngx.dll, sl.interposer.dll\n"
            "wine_dll_alias = nvngx.dll : _nvngx.dll\n"
            "wine_dll_alias = nvngx_dlss.dll : _nvngx.dll\n"
            "wine_cert = bs_ngx_root.json\n");
    mk_file(dlss_p, "Contents/Resources/wine/arm64ec/_nvngx.dll", "NV64");
    mk_file(dlss_p, "Contents/Resources/wine/arm64ec/sl.interposer.dll", "SL64");
    mk_file(dlss_p, "Contents/Resources/wine/bs_ngx_root.json",
            "{\n  \"sha1\": \"11223344AABBCCDD\",\n  \"blob_hex\": \"01,02,03\"\n}\n");
    char dxvk_p[512];
    snprintf(dxvk_p, sizeof(dxvk_p), "%s/mock_patrons/dxvk.patron", tmp);
    mk_file(dxvk_p, "Contents/MacOS/dxvk", "MACH_O_STUB");
    mk_file(dxvk_p, "Contents/Resources/manifest.conf",
            "schema = 1\nstem = dxvk\nexec = dxvk\n"
            "provides = driver.d3d9, driver.d3d10, driver.d3d11\n"
            "requires = driver.vk\n"
            "wine_requires_staged = vulkan-1.dll\n"
            "wine_override = native\n"
            "wine_cap_dll = driver.d3d9 : d3d8.dll, d3d9.dll\n");
    mk_file(dxvk_p, "Contents/Resources/wine/x64/d3d9.dll", "DXVK9_64");
    mk_file(dxvk_p, "Contents/Resources/wine/i386/d3d9.dll", "DXVK9_32");
    mk_file(ddir, "aarch64-unix/wineblacksmith.so", "DRVSO");
    mk_file(ddir, "aarch64-windows/wineblacksmith.drv", "DRV64");
    mk_file(ddir, "i386-windows/wineblacksmith.drv", "DRV32");
    mk_file(sdir, "steam.exe", "STEAMEXE");
    mk_file(sdir, "lsteamclient.dll", "LSC64");
    mk_file(sdir, "steamclient64.dll", "SC64");
    mk_file(sdir, "steamclient.dll", "SC32");
    mk_file(sdir, "i386-windows/lsteamclient.dll", "LSC32");

    mk_file(compat, "pfx/drive_c/windows/system32/vulkan-1.dll", "STOCK_VK_ORIG");
    mk_file(compat, "pfx/drive_c/windows/syswow64/.keep", "1");
    /* Mixed VC++ 140 in system32: msvcp140 = Wine builtin at off 64, vcruntime140 = native */
    char bi_buf[96];
    (void)bs_mem_zero(NULL, bi_buf, sizeof(bi_buf));
    (void)bs_mem_copy(NULL, bi_buf + 64, 16u, "Wine builtin DLL", 16u);
    char vc1[1024];
    snprintf(vc1, sizeof(vc1), "%s/pfx/drive_c/windows/system32/msvcp140.dll", compat);
    CHECK(bs_os_write_file_atomic(vc1, bi_buf, sizeof(bi_buf)) == 0, "write builtin msvcp140");
    mk_file(compat, "pfx/drive_c/windows/system32/vcruntime140.dll", "NATIVE_VCRT_140_NO_SIG_AT_64");

    mk_file(compat, "pfx/user.reg",
            "WINE REGISTRY Version 2\n\n[Software\\\\Wine\\\\Drivers] 1700000000\n\"Graphics\"=\"mac\"\n");
    mk_file(compat, "pfx/system.reg",
            "WINE REGISTRY Version 2\n\n[System\\\\ControlSet001\\\\Services\\\\BITS] 1700000000\n\"Start\"=dword:00000003\n");
    mk_file(game_dir, "game.exe", "MZ");
    mk_file(game_dir, "nvngx_dlss.dll", "DLSS_MARKER");
}

static void test_t3_waitforexitandrun(const char *tmp) {
    char bdir[512], ddir[512], sdir[512], compat[512], gdir[512];
    populate_mock_env(tmp, bdir, sizeof(bdir), ddir, sizeof(ddir), sdir, sizeof(sdir),
                      compat, sizeof(compat), gdir, sizeof(gdir));

    char mock_wine[512], dump_out[512], game_exe[512];
    snprintf(mock_wine, sizeof(mock_wine), "%s/mock_wine.sh", tmp);
    snprintf(dump_out, sizeof(dump_out), "%s/t3_during.txt", tmp);
    snprintf(game_exe, sizeof(game_exe), "%s/game.exe", gdir);
    write_str(mock_wine,
              "#!/bin/sh\nset -eu\n"
              "SYS32=\"$WINEPREFIX/drive_c/windows/system32\"\n"
              "WOW64=\"$WINEPREFIX/drive_c/windows/syswow64\"\n"
              "{\n"
              "  echo \"ARG1=$1\"\n"
              "  echo \"VK64=$(readlink \"$SYS32/vulkan-1.dll\" || echo NONE)\"\n"
              "  echo \"DXVK9_32=$(readlink \"$WOW64/d3d9.dll\" || echo NONE)\"\n"
              "  echo \"NVNGX=$(readlink \"$SYS32/nvngx.dll\" || echo NONE)\"\n"
              "  echo \"DRV64=$(readlink \"$SYS32/wineblacksmith.drv\" || echo NONE)\"\n"
              "  echo \"GFX=$(grep '\"Graphics\"=' \"$WINEPREFIX/user.reg\" || echo NONE)\"\n"
              "  echo \"NGX_REG=$(grep -c 'nvlddmkm\\\\\\\\NGXCore' \"$WINEPREFIX/system.reg\" || true)\"\n"
              "  echo \"OVR=${WINEDLLOVERRIDES:-}\"\n"
              "  echo \"DLLPATH=${WINEDLLPATH:-}\"\n"
              "  echo \"LSC32_CONTENT=$(cat \"$STEAM_COMPAT_DATA_PATH/.blacksmith-app/dllpath/i386-windows/lsteamclient.dll\" 2>/dev/null || echo NONE)\"\n"
              "  echo \"LSC64_CONTENT=$(cat \"$STEAM_COMPAT_DATA_PATH/.blacksmith-app/dllpath/aarch64-windows/lsteamclient.dll\" 2>/dev/null || echo NONE)\"\n"
              "  echo \"INGSO_LINK=$(readlink \"$STEAM_COMPAT_DATA_PATH/.blacksmith-app/dllpath/aarch64-unix/bs_forge_ingress.so\" || echo NONE)\"\n"
              "  echo \"FAKE_NV=${MTLF_FAKE_NV:-}\"\n"
              "  echo \"DATA_DIR=${BS_DATA_DIR:-}\"\n"
              "  echo \"CFG_FORGE=${BLACKSMITH_FORGE_DIR:-}\"\n"
              "  echo \"CFG_LOGS=${BLACKSMITH_LOGS_DIR:-}\"\n"
              "  echo \"CFG_WINE=${BLACKSMITH_WINE_DIR:-}\"\n"
              "  echo \"USER_PASS=${BS_TEST_PASSTHROUGH:-}\"\n"
              "} > \"$T3_DUMP_OUT\"\nexit 42\n");
    CHECK(bs_os_chmod(mock_wine, 0755u) == 0, "chmod mock_wine");

    (void)bs_os_setenv("BLACKSMITH_WINE_LOADER", mock_wine, 1);
    (void)bs_os_setenv("BLACKSMITH_STEAM_BRIDGE_DIR", sdir, 1);
    (void)bs_os_setenv("STEAM_COMPAT_DATA_PATH", compat, 1);
    (void)bs_os_setenv("T3_DUMP_OUT", dump_out, 1);
    (void)bs_os_setenv("BS_TEST_PASSTHROUGH", "DIRECT_OK", 1);

    char pdir[512], app_data[512];
    snprintf(pdir, sizeof(pdir), "%s/mock_patrons", tmp);
    snprintf(app_data, sizeof(app_data), "%s/t3_appdata", tmp);

    const char *targv[2] = { game_exe, "--fullscreen" };
    bs_runner_req_t req;
    (void)bs_mem_zero(NULL, &req, sizeof(req));
    req.verb             = BS_RUNNER_VERB_WAITFOREXITANDRUN;
    req.build_dir        = bdir;
    req.drv_dir          = ddir;
    req.app_data_dir     = app_data;
    req.shelves_dir      = "shopkeep/runner/shelves";
    req.patrons_dir      = pdir;
    req.compat_data_path = compat;
    req.install_path     = gdir;
    req.app_id           = "550";
    req.target_argv      = targv;
    req.target_argc      = 2u;

    bs_runner_result_t res;
    char err[256];
    int rc = bs_shopkeep_runner_exec(&req, &res, err, sizeof(err));
    (void)bs_os_unsetenv("BLACKSMITH_WINE_LOADER");
    (void)bs_os_unsetenv("BLACKSMITH_STEAM_BRIDGE_DIR");
    (void)bs_os_unsetenv("STEAM_COMPAT_DATA_PATH");
    (void)bs_os_unsetenv("T3_DUMP_OUT");
    (void)bs_os_unsetenv("BS_TEST_PASSTHROUGH");

    CHECK(rc == BS_RUNNER_OK && res.exit_code == 42, "T3 rc=%d exit=%d err=%s", rc, res.exit_code, err);
    CHECK(res.dlss_active == 1 && res.dxvk_active == 1 && res.vc140_split_guarded == 1 &&
          res.steam_shim_used == 1,
          "T3 flags dlss=%d dxvk=%d vc140=%d shim=%d",
          res.dlss_active, res.dxvk_active, res.vc140_split_guarded, res.steam_shim_used);

    char *during = read_str(dump_out);
    CHECK(during != NULL, "T3 dump readable");
    if (during) {
        CHECK(strstr(during, "ARG1=C:\\Program Files (x86)\\Steam\\steam.exe\n") != NULL, "T3 steam.exe shim");
        CHECK(strstr(during, "arm64ec/vulkan-1.dll") != NULL, "T3 vulkan-1.dll staged");
        CHECK(strstr(during, "dxvk.patron/Contents/Resources/wine/i386/d3d9.dll") != NULL, "T3 dxvk.patron i386 d3d9 staged");
        CHECK(strstr(during, "dlss.patron/Contents/Resources/wine/arm64ec/_nvngx.dll") != NULL, "T3 nvngx auto-staged from dlss.patron");
        CHECK(strstr(during, "wineblacksmith.drv") != NULL, "T3 wineblacksmith.drv staged");
        CHECK(strstr(during, "GFX=\"Graphics\"=\"blacksmith\"\n") != NULL, "T3 Graphics=blacksmith");
        CHECK(strstr(during, "NGX_REG=1\n") != NULL, "T3 system.reg NGXCore");
        CHECK(strstr(during, "concrt140=b") != NULL, "T3 VC++ 140 split guard override");
        CHECK(strstr(during, "steamclient=n;steamclient64=n;lsteamclient=b") != NULL, "T3 steam overrides");
        CHECK(strstr(during, "DLLPATH=") != NULL && strstr(during, ".blacksmith-app/dllpath") != NULL,
              "T3 arch-structured dllpath root in WINEDLLPATH");
        CHECK(strstr(during, "Program Files (x86)/Steam") == NULL,
              "T3 flat 64-bit Steam dir excluded from WINEDLLPATH");
        CHECK(strstr(during, "LSC32_CONTENT=LSC32\n") != NULL, "T3 i386-windows lsteamclient is 32-bit");
        CHECK(strstr(during, "LSC64_CONTENT=LSC64\n") != NULL, "T3 aarch64-windows lsteamclient is 64-bit");
        CHECK(strstr(during, "mock_build/bs_forge_ingress.so") != NULL,
              "T3 dllpath aarch64-unix/bs_forge_ingress.so points to canonical build_dir");
        CHECK(strstr(during, "FAKE_NV=1\n") != NULL, "T3 direct MTLF_FAKE_NV=1");
        CHECK(strstr(during, "USER_PASS=DIRECT_OK\n") != NULL, "T3 user env direct passthrough");
        CHECK(strstr(during, "CFG_FORGE=") != NULL && strstr(during, "/t3_appdata/Runtime\n") != NULL, "T3 BLACKSMITH_FORGE_DIR propagated");
        CHECK(strstr(during, "CFG_LOGS=") != NULL && strstr(during, "/t3_appdata/Logs\n") != NULL, "T3 BLACKSMITH_LOGS_DIR propagated");
        CHECK(strstr(during, "CFG_WINE=") != NULL && strstr(during, "/t3_appdata/Runners\n") != NULL, "T3 BLACKSMITH_WINE_DIR propagated");
        bs_mem_host_free(NULL, during);
    }

    char run_log_p[512], persist_log[512], link_tgt[512];
    snprintf(run_log_p, sizeof(run_log_p), "%s/blacksmith-run.log", compat);
    snprintf(persist_log, sizeof(persist_log), "%s/Logs/runs/550_blacksmith-run.log", app_data);
    CHECK(bs_os_path_exists(persist_log) == 1, "T3 persistent run log in Logs/runs/");
    CHECK(bs_os_readlink(run_log_p, link_tgt, sizeof(link_tgt)) == 0 &&
          strcmp(link_tgt, persist_log) == 0, "T3 compat run log symlinks to persistent Logs/runs/");
    char *run_log = read_str(run_log_p);
    CHECK(run_log && strstr(run_log, "=== Blacksmith Shopkeep Runner ===") != NULL &&
          strstr(run_log, "app_id=550") != NULL,
          "T3 blacksmith-run.log header written");
    bs_mem_host_free(NULL, run_log);

    /* Verify complete unwind restore after exit */
    char vk_p[512], ureg_p[512], sreg_p[512], drv_p[512];
    snprintf(vk_p, sizeof(vk_p), "%s/pfx/drive_c/windows/system32/vulkan-1.dll", compat);
    snprintf(drv_p, sizeof(drv_p), "%s/pfx/drive_c/windows/system32/wineblacksmith.drv", compat);
    snprintf(ureg_p, sizeof(ureg_p), "%s/pfx/user.reg", compat);
    snprintf(sreg_p, sizeof(sreg_p), "%s/pfx/system.reg", compat);
    char *vk_after = read_str(vk_p);
    char *u_after  = read_str(ureg_p);
    char *s_after  = read_str(sreg_p);
    CHECK(vk_after && strcmp(vk_after, "STOCK_VK_ORIG") == 0, "T3 stock vulkan-1.dll restored");
    CHECK(!bs_os_path_exists(drv_p), "T3 wineblacksmith.drv symlink cleaned");
    CHECK(u_after && strstr(u_after, "\"Graphics\"=\"mac\"") != NULL, "T3 user.reg restored");
    CHECK(s_after && strstr(s_after, "NGXCore") == NULL, "T3 system.reg restored");
    bs_mem_host_free(NULL, vk_after);
    bs_mem_host_free(NULL, u_after);
    bs_mem_host_free(NULL, s_after);
    printf("[PASS] T3: waitforexitandrun staging, VC++ 140 guard, Steam bridge, direct env & restore\n");
}

static void test_t4_sigterm_unwind(const char *tmp, const char *cli) {
    char t4[512], bdir[512], ddir[512], sdir[512], compat[512], gdir[512];
    snprintf(t4, sizeof(t4), "%s/t4", tmp);
    populate_mock_env(t4, bdir, sizeof(bdir), ddir, sizeof(ddir), sdir, sizeof(sdir),
                      compat, sizeof(compat), gdir, sizeof(gdir));

    char sleep_wine[512], ready_file[512], game_exe[512];
    snprintf(sleep_wine, sizeof(sleep_wine), "%s/sleep_wine.sh", t4);
    snprintf(ready_file, sizeof(ready_file), "%s/ready.flag", t4);
    snprintf(game_exe, sizeof(game_exe), "%s/game.exe", gdir);
    write_str(sleep_wine,
              "#!/bin/sh\n"
              "echo READY > \"$T4_READY_FILE\"\n"
              "exec /bin/sleep 30\n");
    CHECK(bs_os_chmod(sleep_wine, 0755u) == 0, "chmod sleep_wine");

    (void)bs_os_setenv("BLACKSMITH_WINE_LOADER", sleep_wine, 1);
    (void)bs_os_setenv("STEAM_COMPAT_DATA_PATH", compat, 1);
    (void)bs_os_setenv("T4_READY_FILE", ready_file, 1);

    const char *argv[12] = {
        cli, "--direct-wine", "--no-app-bundle",
        "--build-dir", bdir, "--drv-dir", ddir, "--shelves-dir", "shopkeep/runner/shelves",
        "waitforexitandrun", game_exe, NULL
    };
    bs_os_proc_desc_t desc;
    (void)bs_mem_zero(NULL, &desc, sizeof(desc));
    desc.argv  = argv;
    desc.flags = BS_OS_PROC_QUIET;
    bs_os_proc_t *proc = bs_os_proc_spawn(&desc);
    (void)bs_os_unsetenv("BLACKSMITH_WINE_LOADER");
    (void)bs_os_unsetenv("STEAM_COMPAT_DATA_PATH");
    (void)bs_os_unsetenv("T4_READY_FILE");
    CHECK(proc != NULL, "T4 spawn bs_shopkeep_runner");

    if (proc) {
        for (int i = 0; i < 100 && !bs_os_path_exists(ready_file); i++) usleep(20000);
        CHECK(bs_os_path_exists(ready_file), "T4 mock wine reached READY");
        CHECK(bs_os_proc_terminate(proc, 0) == 0, "T4 send SIGTERM");
        int ec = -1;
        bs_os_proc_wait_rc_t wr = bs_os_proc_wait(proc, 4000u, &ec, NULL);
        CHECK(wr == BS_OS_PROC_EXITED && ec == 143, "T4 SIGTERM exit wr=%d ec=%d", wr, ec);
        bs_os_proc_destroy(proc);
    }

    char vk_p[512], ureg_p[512];
    snprintf(vk_p, sizeof(vk_p), "%s/pfx/drive_c/windows/system32/vulkan-1.dll", compat);
    snprintf(ureg_p, sizeof(ureg_p), "%s/pfx/user.reg", compat);
    char *vk_after = read_str(vk_p);
    char *u_after  = read_str(ureg_p);
    CHECK(vk_after && strcmp(vk_after, "STOCK_VK_ORIG") == 0, "T4 SIGTERM restored vulkan-1.dll");
    CHECK(u_after && strstr(u_after, "\"Graphics\"=\"mac\"") != NULL, "T4 SIGTERM restored user.reg");
    bs_mem_host_free(NULL, vk_after);
    bs_mem_host_free(NULL, u_after);
    printf("[PASS] T4: SIGTERM kqueue teardown & guaranteed staging/registry unwind\n");
}

static void test_t5_gamemode_and_sha256_fail_closed(const char *tmp, const char *cli) {
    char t5[512], bdir[512], ddir[512], sdir[512], compat[512], gdir[512];
    snprintf(t5, sizeof(t5), "%s/t5", tmp);
    populate_mock_env(t5, bdir, sizeof(bdir), ddir, sizeof(ddir), sdir, sizeof(sdir),
                      compat, sizeof(compat), gdir, sizeof(gdir));

    /* T5a: Game Mode wine.app bundle with real thin arm64 Mach-O binary (`cli`) + ad-hoc codesign */
    (void)bs_os_setenv("BLACKSMITH_WINE_LOADER", cli, 1);
    (void)bs_os_unsetenv("BLACKSMITH_HEADLESS");
    (void)bs_os_unsetenv("BLACKSMITH_NO_APP_BUNDLE");
    const char *gm_argv[1] = { "getcompatpath" };
    bs_runner_req_t req;
    (void)bs_mem_zero(NULL, &req, sizeof(req));
    req.verb             = BS_RUNNER_VERB_WAITFOREXITANDRUN;
    req.build_dir        = bdir;
    req.drv_dir          = ddir;
    req.shelves_dir      = "shopkeep/runner/shelves";
    req.compat_data_path = compat;
    req.install_path     = gdir;
    req.app_id           = "777";
    req.target_argv      = gm_argv;
    req.target_argc      = 1u;
    req.use_steam_shim   = -1;

    bs_runner_result_t res;
    char err[256];
    int rc = bs_shopkeep_runner_exec(&req, &res, err, sizeof(err));
    CHECK(rc == BS_RUNNER_OK && res.exit_code == 0 && res.game_mode_bundle_used == 1,
          "T5a rc=%d exit=%d bundle=%d err=%s", rc, res.exit_code, res.game_mode_bundle_used, err);

    char app_p[512], plist_p[512], wine_p[512];
    snprintf(app_p, sizeof(app_p), "%s/.blacksmith-app/runner/lib/wine/aarch64-unix/wine.app", compat);
    snprintf(plist_p, sizeof(plist_p), "%s/Contents/Info.plist", app_p);
    snprintf(wine_p, sizeof(wine_p), "%s/Contents/MacOS/wine", app_p);
    char *plist = read_str(plist_p);
    bs_os_stat_t wst;
    const char *verify_argv[5] = { "/usr/bin/codesign", "--verify", "--strict", app_p, NULL };
    CHECK(plist && strstr(plist, "public.app-category.games") != NULL &&
          strstr(plist, "<key>LSSupportsGameMode</key><true/>") != NULL &&
          strstr(plist, "<key>LSUIElement</key><true/>") != NULL &&
          strstr(plist, "<key>CFBundleName</key><string>mock_game</string>") != NULL,
          "T5a Game Mode Info.plist keys");
    CHECK(bs_os_lstat(wine_p, &wst) == 0 && !wst.is_symlink && bs_os_path_executable(wine_p),
          "T5a Contents/MacOS/wine is real copied Mach-O");
    CHECK(bs_os_run_quiet(verify_argv) == 0, "T5a codesign --verify --strict passed");
    bs_mem_host_free(NULL, plist);

    /* T5b: Runtime Shelf SHA-256 mismatch fails closed and unwinds */
    char bad_shelves[512];
    snprintf(bad_shelves, sizeof(bad_shelves), "%s/bad_shelves", t5);
    mk_file(bad_shelves, "shelf_bad_rt/payload.msi", "CORRUPTED_BYTES");
    mk_file(bad_shelves, "shelf_bad_rt/shelf.conf",
            "id = shelf_bad_rt\nkind = runtime\ndefault = 1\nabi = x86,x64\n"
            "detect_rel = drive_c/never_exists.dll\ninstall_msi = payload.msi\n"
            "sha256 = 0000000000000000000000000000000000000000000000000000000000000000\n");
    req.shelves_dir = bad_shelves;
    req.no_app_bundle = 1;
    rc = bs_shopkeep_runner_exec(&req, &res, err, sizeof(err));
    (void)bs_os_unsetenv("BLACKSMITH_WINE_LOADER");
    CHECK(rc == BS_RUNNER_ERR_SHA256 && strstr(err, "SHA-256") != NULL,
          "T5b sha256 fail closed rc=%d err=%s", rc, err);

    char vk_p[512];
    snprintf(vk_p, sizeof(vk_p), "%s/pfx/drive_c/windows/system32/vulkan-1.dll", compat);
    char *vk_after = read_str(vk_p);
    CHECK(vk_after && strcmp(vk_after, "STOCK_VK_ORIG") == 0, "T5b unwound vulkan-1.dll on SHA-256 fail");
    bs_mem_host_free(NULL, vk_after);
    printf("[PASS] T5: Game Mode .app wrapper & runtime Shelf SHA-256 fail-closed unwind\n");
}

static void test_t6_live_wine_smoke(const char *tmp, const char *cli) {
    if (!bs_os_path_exists("../BlacksmithWINE.app/Contents/SharedSupport/CrossOver/lib/wine/aarch64-unix/wine.app/Contents/MacOS/wine")) {
        printf("[SKIP] T6: ../BlacksmithWINE.app not present\n");
        return;
    }
    char compat[512];
    snprintf(compat, sizeof(compat), "%s/t6_live_compat", tmp);
    (void)bs_os_mkdir_p(compat);
    (void)bs_os_setenv("STEAM_COMPAT_DATA_PATH", compat, 1);
    (void)bs_os_setenv("BLACKSMITH_WINE_APP", "../BlacksmithWINE.app", 1);
    (void)bs_os_setenv("WINEDLLOVERRIDES", "mscoree=d;mshtml=d", 1);
    (void)bs_os_setenv("WINEDEBUG", "-all", 1);

    const char *argv[10] = {
        cli, "--direct-wine", "--no-app-bundle",
        "--build-dir", "build", "--shelves-dir", "shopkeep/runner/shelves",
        "runinprefix", "cmd", "/c"
    };
    /* Run `cmd /c echo BS_DIRECT_WINE_OK` via real BlacksmithWINE.app (0 NotProton!) */
    const char *cmd_argv[13] = {
        argv[0], argv[1], argv[2], argv[3], argv[4], argv[5], argv[6],
        "runinprefix", "cmd", "/c", "echo", "BS_DIRECT_WINE_OK", NULL
    };
    char out[1024];
    size_t len = 0u;
    int rc = bs_os_run_capture(cmd_argv, 30000u, out, sizeof(out), &len);
    const char *gm_argv[12] = {
        cli, "--direct-wine",
        "--build-dir", "build", "--shelves-dir", "shopkeep/runner/shelves",
        "waitforexitandrun", "cmd", "/c", "echo", "BS_GAMEMODE_WINE_OK", NULL
    };
    char gm_out[1024];
    size_t gm_len = 0u;
    int gm_rc = bs_os_run_capture(gm_argv, 45000u, gm_out, sizeof(gm_out), &gm_len);
    char gm_app[560];
    snprintf(gm_app, sizeof(gm_app), "%s/.blacksmith-app/runner/lib/wine/aarch64-unix/wine.app", compat);
    const char *v_argv[5] = { "/usr/bin/codesign", "--verify", "--strict", gm_app, NULL };
    int v_rc = bs_os_run_quiet(v_argv);

    const char *ws_kill[3] = {
        "../BlacksmithWINE.app/Contents/SharedSupport/CrossOver/bin/wineserver", "-k", NULL
    };
    char pfx[560];
    snprintf(pfx, sizeof(pfx), "%s/pfx", compat);
    (void)bs_os_setenv("WINEPREFIX", pfx, 1);
    (void)bs_os_run_quiet(ws_kill);
    (void)bs_os_unsetenv("WINEPREFIX");
    (void)bs_os_unsetenv("STEAM_COMPAT_DATA_PATH");
    (void)bs_os_unsetenv("BLACKSMITH_WINE_APP");
    (void)bs_os_unsetenv("WINEDLLOVERRIDES");
    (void)bs_os_unsetenv("WINEDEBUG");

    CHECK(rc == 0 && strstr(out, "BS_DIRECT_WINE_OK") != NULL,
          "T6a live BlacksmithWINE runinprefix smoke rc=%d out='%s'", rc, out);
    CHECK(gm_rc == 0 && strstr(gm_out, "BS_GAMEMODE_WINE_OK") != NULL && v_rc == 0,
          "T6b live BlacksmithWINE Game Mode bundle rc=%d verify=%d out='%s'", gm_rc, v_rc, gm_out);
    printf("[PASS] T6: Live BlacksmithWINE.app direct + Game Mode wine.app launch (0 NotProton) verified\n");
}

static void write_min_dx9_exe(const char *path) {
    bs_os_file_t *f = bs_os_file_open(path, BS_OS_FILE_WRITE_TRUNC);
    CHECK(f != NULL, "open dx9 exe");
    if (!f) return;
    uint8_t img[0x1000];
    (void)bs_mem_zero(NULL, img, sizeof(img));
    img[0] = 'M'; img[1] = 'Z';
    img[0x3C] = 0x80u;
    uint8_t *pe = img + 0x80u;
    pe[0] = 'P'; pe[1] = 'E';
    pe[4] = 0x4Cu; pe[5] = 0x01u; /* x86 */
    pe[6] = 1u;                   /* 1 section */
    pe[20] = 0xE0u;               /* opt_sz */
    uint8_t *opt = pe + 24u;
    opt[0] = 0x0Bu; opt[1] = 0x01u; /* PE32 */
    opt[92] = 16u;                  /* NumberOfRvaAndSizes */
    opt[96 + 8 + 1] = 0x20u;        /* Import RVA = 0x2000 */
    opt[96 + 12 + 1] = 0x02u;
    uint8_t *sec = opt + 0xE0u;
    (void)bs_mem_copy(NULL, sec, 8u, ".idata\0\0", 8u);
    sec[13] = 0x20u; /* VirtualAddress = 0x2000 */
    sec[17] = 0x08u; /* SizeOfRawData = 0x800 */
    sec[21] = 0x08u; /* PointerToRawData = 0x800 */
    uint8_t *imp = img + 0x800u;
    imp[0] = 0x00u; imp[1] = 0x21u;
    imp[12] = 0x00u; imp[13] = 0x22u; /* Name RVA = 0x2200 -> file 0xA00 */
    imp[16] = 0x10u; imp[17] = 0x21u;
    (void)bs_mem_copy(NULL, img + 0xA00u, 16u, "d3d9.dll", 9u);
    (void)bs_os_file_write(f, img, sizeof(img));
    (void)bs_os_file_close(f);
}

static void test_t7_missing_cap_prelaunch_gate(const char *tmp) {
    char t7[512], bdir[512], ddir[512], sdir[512], compat[512], gdir[512];
    char empty_patrons[512], mock_wine[512], mock_alert[512], dx9_exe[512], alert_log[512];
    snprintf(t7, sizeof(t7), "%s/t7", tmp);
    populate_mock_env(t7, bdir, sizeof(bdir), ddir, sizeof(ddir), sdir, sizeof(sdir),
                      compat, sizeof(compat), gdir, sizeof(gdir));
    snprintf(empty_patrons, sizeof(empty_patrons), "%s/empty_patrons", t7);
    (void)bs_os_mkdir_p(empty_patrons);
    snprintf(dx9_exe, sizeof(dx9_exe), "%s/dx9_game.exe", gdir);
    write_min_dx9_exe(dx9_exe);

    snprintf(mock_wine, sizeof(mock_wine), "%s/mock_wine.sh", t7);
    write_str(mock_wine, "#!/bin/sh\nexit 0\n");
    CHECK(bs_os_chmod(mock_wine, 0755u) == 0, "chmod T7 mock_wine");

    snprintf(alert_log, sizeof(alert_log), "%s/alert_args.txt", t7);
    snprintf(mock_alert, sizeof(mock_alert), "%s/mock_alert.sh", t7);
    write_str(mock_alert,
              "#!/bin/sh\n"
              "printf '%s\\n' \"$@\" > \"$T7_ALERT_LOG\"\n"
              "exit \"${T7_ALERT_RC:-12}\"\n");
    CHECK(bs_os_chmod(mock_alert, 0755u) == 0, "chmod T7 mock_alert");

    (void)bs_os_setenv("BLACKSMITH_WINE_LOADER", mock_wine, 1);
    (void)bs_os_setenv("T7_ALERT_LOG", alert_log, 1);
    (void)bs_os_unsetenv("BLACKSMITH_HEADLESS");

    const char *targv[1] = { dx9_exe };
    bs_runner_req_t req;
    (void)bs_mem_zero(NULL, &req, sizeof(req));
    req.verb             = BS_RUNNER_VERB_WAITFOREXITANDRUN;
    req.build_dir        = bdir;
    req.drv_dir          = ddir;
    req.shelves_dir      = "shopkeep/runner/shelves";
    req.patrons_dir      = empty_patrons;
    req.app_bin          = mock_alert;
    req.compat_data_path = compat;
    req.install_path     = gdir;
    req.target_argv      = targv;
    req.target_argc      = 1u;
    req.no_app_bundle    = 1;
    req.use_steam_shim   = -1;

    bs_runner_result_t res;
    char err[512];

    /* 1. Headless / no_ui_prompt blocks with BS_RUNNER_ERR_MISSING_CAP + DX9 message */
    req.no_ui_prompt = 1;
    int rc = bs_shopkeep_runner_exec(&req, &res, err, sizeof(err));
    CHECK(rc == BS_RUNNER_ERR_MISSING_CAP && res.missing_cap_count == 1u &&
          strstr(err, "DirectX 9") != NULL && strstr(err, "driver.d3d9") != NULL,
          "T7a headless rc=%d miss=%u err='%s'", rc, res.missing_cap_count, err);

    /* 2. Interactive alert returns Cancel (12) -> blocked and alert received --warn-missing-cap args */
    req.no_ui_prompt = 0;
    (void)bs_os_setenv("T7_ALERT_RC", "12", 1);
    rc = bs_shopkeep_runner_exec(&req, &res, err, sizeof(err));
    char *alog = read_str(alert_log);
    CHECK(rc == BS_RUNNER_ERR_MISSING_CAP && alog &&
          strstr(alog, "--warn-missing-cap") != NULL && strstr(alog, "DirectX 9") != NULL &&
          strstr(alog, "driver.d3d9") != NULL && strstr(alog, "dx9_game.exe") != NULL,
          "T7b alert cancel rc=%d log='%s'", rc, alog ? alog : "(null)");
    bs_mem_host_free(NULL, alog);

    /* 3. Interactive alert returns Try Anyway (11) -> launch proceeds */
    (void)bs_os_setenv("T7_ALERT_RC", "11", 1);
    rc = bs_shopkeep_runner_exec(&req, &res, err, sizeof(err));
    CHECK(rc == BS_RUNNER_OK && res.exit_code == 0, "T7c try anyway rc=%d ec=%d err='%s'",
          rc, res.exit_code, err);

    /* 4. ignore_missing_caps=1 bypasses check cleanly */
    req.no_ui_prompt = 1;
    req.ignore_missing_caps = 1;
    rc = bs_shopkeep_runner_exec(&req, &res, err, sizeof(err));
    CHECK(rc == BS_RUNNER_OK && res.exit_code == 0, "T7d ignore override rc=%d", rc);

    (void)bs_os_unsetenv("T7_ALERT_RC");
    (void)bs_os_unsetenv("T7_ALERT_LOG");
    (void)bs_os_unsetenv("BLACKSMITH_WINE_LOADER");
    printf("[PASS] T7: Pre-launch missing-capability gate (headless, GUI alert Cancel/Try-Anyway, override)\n");
}

static void test_t8_patrons_nonshadow_casts_and_dev_flags(const char *tmp) {
    char t8[512], tool_dir[512], bdir[512], ddir[512], sdir[512], compat[512], gdir[512];
    char empty_tool_patrons[512], app_sib_patrons[512], mock_wine[512], dump_out[512], dev_conf[512];
    char game_exe[512], real_sib[512], real_casts[512];
    snprintf(t8, sizeof(t8), "%s/t8", tmp);
    snprintf(tool_dir, sizeof(tool_dir), "%s/tool", t8);
    snprintf(bdir, sizeof(bdir), "%s/Blacksmith.app/Contents/Resources/runtime/bin", t8);
    snprintf(ddir, sizeof(ddir), "%s/mock_drv", t8);
    snprintf(sdir, sizeof(sdir), "%s/mock_steam_bridge", t8);
    snprintf(compat, sizeof(compat), "%s/mock_compat", t8);
    snprintf(gdir, sizeof(gdir), "%s/mock_game", t8);
    snprintf(empty_tool_patrons, sizeof(empty_tool_patrons), "%s/Patrons", tool_dir);
    snprintf(app_sib_patrons, sizeof(app_sib_patrons), "%s/Patrons", t8);

    mk_file(bdir, "bs_forge_ingress.so", "SO");
    mk_file(bdir, "arm64ec/vulkan-1.dll", "VK64");
    mk_file(ddir, "aarch64-unix/wineblacksmith.so", "DRVSO");
    mk_file(ddir, "aarch64-windows/wineblacksmith.drv", "DRV64");
    mk_file(ddir, "i386-windows/wineblacksmith.drv", "DRV32");
    mk_file(compat, "pfx/drive_c/windows/system32/.keep", "1");
    mk_file(compat, "pfx/drive_c/windows/syswow64/.keep", "1");
    mk_file(compat, "pfx/user.reg", "WINE REGISTRY Version 2\n");
    mk_file(compat, "pfx/system.reg", "WINE REGISTRY Version 2\n");
    mk_file(gdir, "game.exe", "MZ");

    /* Empty tool_dir/Patrons MUST NOT shadow populated sibling Patrons/ */
    (void)bs_os_mkdir_p(empty_tool_patrons);
    mk_file(app_sib_patrons, "vk.patron/Contents/MacOS/vk", "MH_BUNDLE_PLACEHOLDER");
    mk_file(app_sib_patrons, "vk.patron/Contents/Resources/manifest.conf",
            "schema = 1\nstem = vk\ntitle = VK\nversion = 1.0.0\nsdk_abi = 1\nexec = vk\nprovides = driver.vk\n");
    /* Populated tool_dir/Casts/vol.bsmith MUST be resolved and emitted as BLACKSMITH_CASTS_DIR */
    mk_file(tool_dir, "Casts/vol.bsmith", "VOL_BSMITH_PLACEHOLDER");

    snprintf(dev_conf, sizeof(dev_conf), "%s/dev_flags.conf", t8);
    write_str(dev_conf,
              "# Blacksmith Developer Diagnostics Flags\n"
              "BS_CORE_STRICT=1\n"
              "BS_CORE_STRICT_COMP_BARRIERS=1\n"
              "MTL_DEBUG_LAYER=1\n"
              "BLACKSMITH_CAPTURE=1\n"
              "BLACKSMITH_TEMPER=apple_m3_max\n");

    snprintf(mock_wine, sizeof(mock_wine), "%s/mock_wine_t8.sh", t8);
    snprintf(dump_out, sizeof(dump_out), "%s/t8_env.txt", t8);
    snprintf(game_exe, sizeof(game_exe), "%s/game.exe", gdir);
    write_str(mock_wine,
              "#!/bin/sh\n"
              "{\n"
              "  echo \"PATRONS_DIR=${BLACKSMITH_PATRONS_DIR:-}\"\n"
              "  echo \"CASTS_DIR=${BLACKSMITH_CASTS_DIR:-}\"\n"
              "  echo \"STRICT=${BS_CORE_STRICT:-}\"\n"
              "  echo \"STRICT_CB=${BS_CORE_STRICT_COMP_BARRIERS:-}\"\n"
              "  echo \"MTL_DBG=${MTL_DEBUG_LAYER:-}\"\n"
              "  echo \"CAP=${BLACKSMITH_CAPTURE:-}\"\n"
              "  echo \"CAP_DIR=${BS_CAPTURE_DIR:-}\"\n"
              "  echo \"TEMPER=${BLACKSMITH_TEMPER:-}\"\n"
              "} > \"$T8_DUMP_OUT\"\nexit 0\n");
    CHECK(bs_os_chmod(mock_wine, 0755u) == 0, "chmod T8 mock_wine");

    char empty_ad[512];
    snprintf(empty_ad, sizeof(empty_ad), "%s/empty_appdata", t8);
    (void)bs_os_mkdir_p(empty_ad);
    (void)bs_os_setenv("BLACKSMITH_APP_DATA_DIR", empty_ad, 1);
    (void)bs_os_setenv("BLACKSMITH_WINE_LOADER", mock_wine, 1);
    (void)bs_os_setenv("BLACKSMITH_DEV_FLAGS_CONF", dev_conf, 1);
    (void)bs_os_setenv("T8_DUMP_OUT", dump_out, 1);
    (void)bs_os_unsetenv("BLACKSMITH_PATRONS_DIR");
    (void)bs_os_unsetenv("BLACKSMITH_CASTS_DIR");
    (void)bs_os_unsetenv("BS_CORE_STRICT");
    (void)bs_os_unsetenv("BS_CORE_STRICT_COMP_BARRIERS");
    (void)bs_os_unsetenv("MTL_DEBUG_LAYER");
    (void)bs_os_unsetenv("BLACKSMITH_CAPTURE");
    (void)bs_os_unsetenv("BLACKSMITH_TEMPER");

    const char *targv[1] = { game_exe };
    bs_runner_req_t req;
    (void)bs_mem_zero(NULL, &req, sizeof(req));
    req.verb             = BS_RUNNER_VERB_WAITFOREXITANDRUN;
    req.tool_dir         = tool_dir;
    req.build_dir        = bdir;
    req.drv_dir          = ddir;
    req.shelves_dir      = "shopkeep/runner/shelves";
    req.compat_data_path = compat;
    req.install_path     = gdir;
    req.target_argv      = targv;
    req.target_argc      = 1u;
    req.no_app_bundle    = 1;
    req.use_steam_shim   = -1;

    bs_runner_result_t res;
    char err[256];
    int rc = bs_shopkeep_runner_exec(&req, &res, err, sizeof(err));
    CHECK(rc == BS_RUNNER_OK && res.exit_code == 0, "T8a rc=%d ec=%d err=%s", rc, res.exit_code, err);

    if (bs_os_realpath(app_sib_patrons, real_sib, sizeof(real_sib)) != 0) snprintf(real_sib, sizeof(real_sib), "%s", app_sib_patrons);
    char tool_casts[512];
    snprintf(tool_casts, sizeof(tool_casts), "%s/Casts", tool_dir);
    if (bs_os_realpath(tool_casts, real_casts, sizeof(real_casts)) != 0) snprintf(real_casts, sizeof(real_casts), "%s", tool_casts);

    char want_pat[600], want_cast[600];
    snprintf(want_pat, sizeof(want_pat), "PATRONS_DIR=%s\n", real_sib);
    snprintf(want_cast, sizeof(want_cast), "CASTS_DIR=%s\n", real_casts);

    char *env_txt = read_str(dump_out);
    CHECK(env_txt != NULL, "T8a env dump readable");
    if (env_txt) {
        CHECK(strstr(env_txt, want_pat) != NULL, "T8a empty tool/Patrons skipped, got:\n%s", env_txt);
        CHECK(strstr(env_txt, want_cast) != NULL, "T8a Casts dir emitted, got:\n%s", env_txt);
        CHECK(strstr(env_txt, "STRICT=1\n") != NULL &&
              strstr(env_txt, "STRICT_CB=1\n") != NULL &&
              strstr(env_txt, "MTL_DBG=1\n") != NULL &&
              strstr(env_txt, "CAP=1\n") != NULL &&
              strstr(env_txt, "/Blacksmith/Nibbler\n") != NULL &&
              strstr(env_txt, "TEMPER=apple_m3_max\n") != NULL,
              "T8a dev_flags.conf propagated, got:\n%s", env_txt);
        bs_mem_host_free(NULL, env_txt);
    }

    /* T8b: explicit live env overrides MUST beat dev_flags.conf */
    (void)bs_os_setenv("BLACKSMITH_TEMPER", "apple_m1", 1);
    (void)bs_os_setenv("BS_CORE_STRICT", "0", 1);
    (void)bs_os_setenv("BLACKSMITH_CAPTURE", "0", 1);
    rc = bs_shopkeep_runner_exec(&req, &res, err, sizeof(err));
    CHECK(rc == BS_RUNNER_OK && res.exit_code == 0, "T8b rc=%d ec=%d err=%s", rc, res.exit_code, err);
    env_txt = read_str(dump_out);
    CHECK(env_txt != NULL, "T8b env dump readable");
    if (env_txt) {
        CHECK(strstr(env_txt, "TEMPER=apple_m1\n") != NULL &&
              strstr(env_txt, "STRICT=0\n") != NULL &&
              strstr(env_txt, "CAP=0\n") != NULL &&
              strstr(env_txt, "CAP_DIR=\n") != NULL &&
              strstr(env_txt, "MTL_DBG=1\n") != NULL,
              "T8b live env overrides beat dev_flags.conf, got:\n%s", env_txt);
        bs_mem_host_free(NULL, env_txt);
    }

    (void)bs_os_unsetenv("BLACKSMITH_TEMPER");
    (void)bs_os_unsetenv("BS_CORE_STRICT");
    (void)bs_os_unsetenv("BLACKSMITH_CAPTURE");
    (void)bs_os_unsetenv("BLACKSMITH_DEV_FLAGS_CONF");
    (void)bs_os_unsetenv("BLACKSMITH_WINE_LOADER");
    (void)bs_os_unsetenv("BLACKSMITH_APP_DATA_DIR");
    (void)bs_os_unsetenv("T8_DUMP_OUT");
    printf("[PASS] T8: Non-shadowing empty Patrons/, BLACKSMITH_CASTS_DIR, and dev_flags.conf precedence\n");
}

static void mk_mock_wine_patron(const char *pdir, const char *stem, const char *dll,
                                const char *override_mode, const char *if_present) {
    char b[512], conf[512];
    snprintf(b, sizeof(b), "%s/%s.patron", pdir, stem);
    mk_file(b, "Contents/MacOS/bin_stub", "MACH_O_STUB");
    snprintf(conf, sizeof(conf),
             "schema = 1\nstem = %s\nexec = bin_stub\n"
             "wine_dlls = %s\nwine_override = %s\n%s%s\n",
             stem, dll, override_mode,
             (if_present && if_present[0]) ? "wine_if_present = " : "",
             (if_present && if_present[0]) ? if_present : "");
    mk_file(b, "Contents/Resources/manifest.conf", conf);
    char rel64[128], rel32[128], pay64[64], pay32[64];
    snprintf(rel64, sizeof(rel64), "Contents/Resources/wine/arm64ec/%s", dll);
    snprintf(rel32, sizeof(rel32), "Contents/Resources/wine/i386/%s", dll);
    snprintf(pay64, sizeof(pay64), "PATRON64_%s", stem);
    snprintf(pay32, sizeof(pay32), "PATRON32_%s", stem);
    mk_file(b, rel64, pay64);
    mk_file(b, rel32, pay32);
}

static void test_t9_patron_wine_staging_and_unwind(const char *tmp) {
    char t9[512], bdir[512], ddir[512], sdir[512], compat[512], gdir[512];
    char pdir[512], pconf[512], mock_wine[512], dump_out[512], stock_demo[512];
    snprintf(t9, sizeof(t9), "%s/t9", tmp);
    populate_mock_env(t9, bdir, sizeof(bdir), ddir, sizeof(ddir), sdir, sizeof(sdir),
                      compat, sizeof(compat), gdir, sizeof(gdir));
    snprintf(pdir, sizeof(pdir), "%s/patrons", t9);
    (void)bs_os_mkdir_p(pdir);
    mk_mock_wine_patron(pdir, "demo", "demo_api.dll", "native", NULL);
    mk_mock_wine_patron(pdir, "disabled", "disabled_api.dll", "native", NULL);
    mk_mock_wine_patron(pdir, "gated", "gated_api.dll", "native,builtin", "marker.dat");

    snprintf(pconf, sizeof(pconf), "%s/patrons.conf", t9);
    write_str(pconf, "demo\n-disabled\ngated\n");
    mk_file(compat, "pfx/drive_c/windows/system32/demo_api.dll", "STOCK_DEMO_ORIG");

    snprintf(dump_out, sizeof(dump_out), "%s/t9_dump.txt", t9);
    snprintf(mock_wine, sizeof(mock_wine), "%s/mock_wine_t9.sh", t9);
    write_str(mock_wine,
              "#!/bin/sh\n"
              "{\n"
              "  printf 'OVR=%s\\n' \"$WINEDLLOVERRIDES\"\n"
              "  printf 'S64_DEMO=%s\\n' \"$(cat \"$WINEPREFIX/drive_c/windows/system32/demo_api.dll\" 2>/dev/null)\"\n"
              "  printf 'S32_DEMO=%s\\n' \"$(cat \"$WINEPREFIX/drive_c/windows/syswow64/demo_api.dll\" 2>/dev/null)\"\n"
              "  printf 'S64_DIS=%d\\n' \"$(test -e \"$WINEPREFIX/drive_c/windows/system32/disabled_api.dll\" && echo 1 || echo 0)\"\n"
              "  printf 'S64_GATE=%d\\n' \"$(test -e \"$WINEPREFIX/drive_c/windows/system32/gated_api.dll\" && echo 1 || echo 0)\"\n"
              "} > \"$T9_DUMP_OUT\"\n"
              "exit 0\n");
    CHECK(bs_os_chmod(mock_wine, 0755u) == 0, "chmod T9 mock_wine");

    (void)bs_os_setenv("BLACKSMITH_WINE_LOADER", mock_wine, 1);
    (void)bs_os_setenv("BLACKSMITH_PATRONS_CONF", pconf, 1);
    (void)bs_os_setenv("T9_DUMP_OUT", dump_out, 1);

    const char *targv[1] = { "game.exe" };
    bs_runner_req_t req;
    (void)bs_mem_zero(NULL, &req, sizeof(req));
    req.verb                = BS_RUNNER_VERB_WAITFOREXITANDRUN;
    req.build_dir           = bdir;
    req.drv_dir             = ddir;
    req.shelves_dir         = "shopkeep/runner/shelves";
    req.patrons_dir         = pdir;
    req.compat_data_path    = compat;
    req.install_path        = gdir;
    req.target_argv         = targv;
    req.target_argc         = 1u;
    req.no_app_bundle       = 1;
    req.ignore_missing_caps = 1;
    req.use_steam_shim      = -1;

    bs_runner_result_t res;
    char err[256];
    int rc = bs_shopkeep_runner_exec(&req, &res, err, sizeof(err));
    CHECK(rc == BS_RUNNER_OK && res.exit_code == 0, "T9a rc=%d ec=%d err='%s'", rc, res.exit_code, err);

    char *txt = read_str(dump_out);
    CHECK(txt && strstr(txt, "S64_DEMO=PATRON64_demo\n") != NULL &&
          strstr(txt, "S32_DEMO=PATRON32_demo\n") != NULL &&
          strstr(txt, "S64_DIS=0\n") != NULL &&
          strstr(txt, "S64_GATE=0\n") != NULL &&
          strstr(txt, "demo_api=n") != NULL &&
          strstr(txt, "disabled_api") == NULL &&
          strstr(txt, "gated_api") == NULL,
          "T9a patron wine stage mismatch:\n%s", txt ? txt : "(null)");
    bs_mem_host_free(NULL, txt);

    /* Unwind must restore original stock demo_api.dll and remove syswow64 symlink */
    snprintf(stock_demo, sizeof(stock_demo), "%s/pfx/drive_c/windows/system32/demo_api.dll", compat);
    char *after = read_str(stock_demo);
    CHECK(after && strcmp(after, "STOCK_DEMO_ORIG") == 0, "T9a restored stock demo_api.dll");
    bs_mem_host_free(NULL, after);
    char wow_demo[512];
    snprintf(wow_demo, sizeof(wow_demo), "%s/pfx/drive_c/windows/syswow64/demo_api.dll", compat);
    CHECK(!bs_os_path_exists(wow_demo), "T9a unlinked syswow64 demo_api.dll");

    /* T9b: Create marker.dat in game install_path -> gated.patron MUST now stage + emit gated_api=n,b */
    mk_file(gdir, "marker.dat", "PRESENT");
    rc = bs_shopkeep_runner_exec(&req, &res, err, sizeof(err));
    CHECK(rc == BS_RUNNER_OK && res.exit_code == 0, "T9b rc=%d ec=%d", rc, res.exit_code);
    txt = read_str(dump_out);
    CHECK(txt && strstr(txt, "S64_GATE=1\n") != NULL &&
          strstr(txt, "gated_api=n,b") != NULL,
          "T9b gated patron mismatch:\n%s", txt ? txt : "(null)");
    bs_mem_host_free(NULL, txt);

    /* T9c: Patron-bundled wine_cert + wine_dll_alias + wine_gate = dlss seeds system.reg and unwinds cleanly */
    char dlss_b[512];
    snprintf(dlss_b, sizeof(dlss_b), "%s/dlss.patron", pdir);
    mk_file(dlss_b, "Contents/MacOS/bin_stub", "MACH_O_STUB");
    mk_file(dlss_b, "Contents/Resources/manifest.conf",
            "schema = 1\nstem = dlss\nexec = bin_stub\n"
            "wine_gate = dlss\n"
            "wine_dlls = _nvngx.dll\n"
            "wine_dll_alias = nvngx_dlss.dll : _nvngx.dll\n"
            "wine_cert = bs_ngx_root.json\n");
    mk_file(dlss_b, "Contents/Resources/wine/arm64ec/_nvngx.dll", "PATRON_NVNGX_PE");
    mk_file(dlss_b, "Contents/Resources/wine/bs_ngx_root.json",
            "{\n  \"sha1\": \"CAFEBABE11223344\",\n  \"blob_hex\": \"aa,bb,cc\"\n}\n");
    write_str(pconf, "demo\n-disabled\ngated\ndlss\n");
    write_str(mock_wine,
              "#!/bin/sh\n"
              "{\n"
              "  printf 'ALIAS=%s\\n' \"$(cat \"$WINEPREFIX/drive_c/windows/system32/nvngx_dlss.dll\" 2>/dev/null)\"\n"
              "  printf 'CERT=%d\\n' \"$(grep -q 'CAFEBABE11223344' \"$WINEPREFIX/system.reg\" && echo 1 || echo 0)\"\n"
              "} > \"$T9_DUMP_OUT\"\n"
              "exit 0\n");
    CHECK(bs_os_chmod(mock_wine, 0755u) == 0, "chmod T9c mock_wine");
    (void)bs_os_setenv("BLACKSMITH_DLSS", "1", 1);
    rc = bs_shopkeep_runner_exec(&req, &res, err, sizeof(err));
    (void)bs_os_unsetenv("BLACKSMITH_DLSS");
    CHECK(rc == BS_RUNNER_OK && res.exit_code == 0 && res.dlss_active == 1,
          "T9c rc=%d ec=%d dlss=%d", rc, res.exit_code, res.dlss_active);
    txt = read_str(dump_out);
    CHECK(txt && strstr(txt, "ALIAS=PATRON_NVNGX_PE\n") != NULL &&
          strstr(txt, "CERT=1\n") != NULL,
          "T9c patron cert+alias mismatch:\n%s", txt ? txt : "(null)");
    bs_mem_host_free(NULL, txt);
    char sreg_p[512], alias_p[512];
    snprintf(sreg_p, sizeof(sreg_p), "%s/pfx/system.reg", compat);
    snprintf(alias_p, sizeof(alias_p), "%s/pfx/drive_c/windows/system32/nvngx_dlss.dll", compat);
    char *sreg_after = read_str(sreg_p);
    CHECK(sreg_after && strstr(sreg_after, "CAFEBABE11223344") == NULL && !bs_os_path_exists(alias_p),
          "T9c unwound patron cert from system.reg and removed nvngx_dlss.dll alias");
    bs_mem_host_free(NULL, sreg_after);

    (void)bs_os_unsetenv("BLACKSMITH_WINE_LOADER");
    (void)bs_os_unsetenv("BLACKSMITH_PATRONS_CONF");
    (void)bs_os_unsetenv("T9_DUMP_OUT");
    printf("[PASS] T9: .patron Wine DLL staging, policy disable, if_present/dlss gate, alias, cert, & unwind\n");
}

static void check_symlink_target(const char *path, const char *want_target, const char *label) {
    bs_os_stat_t lst;
    char got[512];
    int ok = (bs_os_lstat(path, &lst) == 0 && lst.is_symlink &&
              bs_os_readlink(path, got, sizeof(got)) == 0 &&
              strcmp(got, want_target) == 0) ? 1 : 0;
    CHECK(ok, "%s: expected symlink '%s' -> '%s' (got '%s')", label, path, want_target, got);
}

static void test_t10_steamuser_cloud_profile(const char *tmp, const char *cli) {
    char t10[512], bdir[512], ddir[512], sdir[512], compat[512], gdir[512];
    char fake_home[512], sentinel[512], mock_wine[512], dump_out[512];
    snprintf(t10, sizeof(t10), "%s/t10", tmp);
    populate_mock_env(t10, bdir, sizeof(bdir), ddir, sizeof(ddir), sdir, sizeof(sdir),
                      compat, sizeof(compat), gdir, sizeof(gdir));

    /* T10a: $HOME symlink sandboxing + Steam Auto-Cloud XP merge & Proton junctions */
    snprintf(fake_home, sizeof(fake_home), "%s/fake_home_docs", t10);
    mk_file(fake_home, "precious_host_doc.txt", "DO_NOT_TOUCH");
    char su_docs[512];
    snprintf(su_docs, sizeof(su_docs), "%s/pfx/drive_c/users/steamuser/Documents", compat);
    mk_file(compat, "pfx/drive_c/users/steamuser/Local Settings/Application Data/ReadyOrNot/Saved/SaveGames/CommanderSlot000.sav",
            "CLOUD_RON_SAVE");
    mk_file(compat, "pfx/drive_c/users/steamuser/Application Data/Balatro/profile.jkr",
            "CLOUD_BALATRO_SAVE");
    mk_file(compat, "pfx/drive_c/users/steamuser/My Documents/My Games/Skyrim/save.ess",
            "CLOUD_DOC_SAVE");
    CHECK(bs_os_symlink(fake_home, su_docs, 1) == 0, "T10a seed $HOME Documents symlink");

    snprintf(mock_wine, sizeof(mock_wine), "%s/mock_wine_t10.sh", t10);
    snprintf(dump_out, sizeof(dump_out), "%s/t10_env.txt", t10);
    write_str(mock_wine,
              "#!/bin/sh\n"
              "printf 'USER=%s\\nWINEUSERNAME=%s\\n' \"${USER:-}\" \"${WINEUSERNAME:-}\" > \"$T10_DUMP_OUT\"\n"
              "exit 0\n");
    CHECK(bs_os_chmod(mock_wine, 0755u) == 0, "chmod T10 mock_wine");

    const char *orig_user_env = bs_os_getenv("USER");
    char saved_user[128] = "";
    int had_user = orig_user_env ? 1 : 0;
    if (had_user) snprintf(saved_user, sizeof(saved_user), "%s", orig_user_env);

    (void)bs_os_setenv("BLACKSMITH_WINE_LOADER", mock_wine, 1);
    (void)bs_os_setenv("T10_DUMP_OUT", dump_out, 1);
    const char *targv[1] = { "game.exe" };
    bs_runner_req_t req;
    (void)bs_mem_zero(NULL, &req, sizeof(req));
    req.verb                = BS_RUNNER_VERB_WAITFOREXITANDRUN;
    req.build_dir           = bdir;
    req.drv_dir             = ddir;
    req.shelves_dir         = "shopkeep/runner/shelves";
    req.compat_data_path    = compat;
    req.install_path        = gdir;
    req.target_argv         = targv;
    req.target_argc         = 1u;
    req.no_app_bundle       = 1;
    req.ignore_missing_caps = 1;
    req.use_steam_shim      = -1;

    bs_runner_result_t res;
    char err[256];
    int rc = bs_shopkeep_runner_exec(&req, &res, err, sizeof(err));
    CHECK(rc == BS_RUNNER_OK && res.exit_code == 0, "T10a rc=%d ec=%d err=%s", rc, res.exit_code, err);

    char *env_txt = read_str(dump_out);
    CHECK(env_txt && strstr(env_txt, "USER=steamuser\n") != NULL &&
          strstr(env_txt, "WINEUSERNAME=steamuser\n") != NULL,
          "T10a child received USER=steamuser & WINEUSERNAME=steamuser:\n%s", env_txt ? env_txt : "(null)");
    bs_mem_host_free(NULL, env_txt);
    if (had_user) {
        const char *after_user = bs_os_getenv("USER");
        CHECK(after_user && strcmp(after_user, saved_user) == 0, "T10a parent USER restored");
    }

    bs_os_stat_t dst;
    CHECK(bs_os_lstat(su_docs, &dst) == 0 && !dst.is_symlink && dst.is_dir,
          "T10a steamuser/Documents sandboxed to real local dir");
    snprintf(sentinel, sizeof(sentinel), "%s/precious_host_doc.txt", fake_home);
    char *sent_txt = read_str(sentinel);
    CHECK(sent_txt && strcmp(sent_txt, "DO_NOT_TOUCH") == 0, "T10a host fake_home untouched");
    bs_mem_host_free(NULL, sent_txt);
    char leaked[512];
    snprintf(leaked, sizeof(leaked), "%s/My Games", fake_home);
    CHECK(!bs_os_path_exists(leaked), "T10a cloud My Documents did NOT leak into host fake_home");

    char p1[512], p2[512], p3[512];
    snprintf(p1, sizeof(p1), "%s/pfx/drive_c/users/steamuser/AppData/Local/ReadyOrNot/Saved/SaveGames/CommanderSlot000.sav", compat);
    snprintf(p2, sizeof(p2), "%s/pfx/drive_c/users/steamuser/AppData/Roaming/Balatro/profile.jkr", compat);
    snprintf(p3, sizeof(p3), "%s/pfx/drive_c/users/steamuser/Documents/My Games/Skyrim/save.ess", compat);
    char *s1 = read_str(p1), *s2 = read_str(p2), *s3 = read_str(p3);
    CHECK(s1 && strcmp(s1, "CLOUD_RON_SAVE") == 0, "T10a merged Local Settings -> AppData/Local");
    CHECK(s2 && strcmp(s2, "CLOUD_BALATRO_SAVE") == 0, "T10a merged Application Data -> AppData/Roaming");
    CHECK(s3 && strcmp(s3, "CLOUD_DOC_SAVE") == 0, "T10a merged My Documents -> Documents");
    bs_mem_host_free(NULL, s1); bs_mem_host_free(NULL, s2); bs_mem_host_free(NULL, s3);

    snprintf(p1, sizeof(p1), "%s/pfx/drive_c/users/steamuser/Local Settings/Application Data", compat);
    snprintf(p2, sizeof(p2), "%s/pfx/drive_c/users/steamuser/Application Data", compat);
    snprintf(p3, sizeof(p3), "%s/pfx/drive_c/users/steamuser/My Documents", compat);
    check_symlink_target(p1, "../AppData/Local", "T10a Local Settings junction");
    check_symlink_target(p2, "./AppData/Roaming", "T10a Application Data junction");
    check_symlink_target(p3, "./Documents", "T10a My Documents junction");

    /* T10b: Safe legacy <host_user> no-clobber migration + user.reg fixup + clean symlink */
    char c_leg[512], c_clean[512];
    snprintf(c_leg, sizeof(c_leg), "%s/compat_leg", t10);
    snprintf(c_clean, sizeof(c_clean), "%s/compat_clean", t10);
    mk_file(c_leg, "pfx/drive_c/windows/system32/.keep", "1");
    mk_file(c_leg, "pfx/system.reg", "WINE REGISTRY Version 2\n");
    mk_file(c_leg, "pfx/user.reg",
            "WINE REGISTRY Version 2\n\n"
            "[Environment] 1700000000\n"
            "\"TEMP\"=\"C:\\\\users\\\\legacytester\\\\AppData\\\\Local\\\\Temp\"\n"
            "\"TMP\"=\"C:\\\\users\\\\legacytester\\\\AppData\\\\Local\\\\Temp\"\n\n"
            "[Software\\\\Microsoft\\\\Windows\\\\CurrentVersion\\\\Explorer\\\\Shell Folders] 1700000000\n"
            "\"Local AppData\"=\"C:\\\\users\\\\legacytester\\\\AppData\\\\Local\"\n"
            "\"Personal\"=\"C:\\\\users\\\\legacytester\\\\Documents\"\n");
    mk_file(c_leg, "pfx/drive_c/users/steamuser/Local Settings/Application Data/Game/cloud.sav",
            "STEAM_CLOUD_AUTHORITATIVE");
    mk_file(c_leg, "pfx/drive_c/users/legacytester/AppData/Local/Game/cloud.sav", "OLD_LOCAL_CONFLICT");
    mk_file(c_leg, "pfx/drive_c/users/legacytester/AppData/Local/Game/local_only.sav", "LOCAL_ONLY_PROGRESS");
    char leg_desk[512];
    snprintf(leg_desk, sizeof(leg_desk), "%s/pfx/drive_c/users/legacytester/Desktop", c_leg);
    CHECK(bs_os_symlink(fake_home, leg_desk, 1) == 0, "T10b seed legacy Desktop symlink");

    mk_file(c_clean, "pfx/drive_c/windows/system32/.keep", "1");
    mk_file(c_clean, "pfx/system.reg", "WINE REGISTRY Version 2\n");
    mk_file(c_clean, "pfx/user.reg", "WINE REGISTRY Version 2\n");
    mk_file(c_clean, "pfx/drive_c/users/legacytester/AppData/Roaming/App/cfg.ini", "MIGRATE_ME");
    char clean_docs[512];
    snprintf(clean_docs, sizeof(clean_docs), "%s/pfx/drive_c/users/legacytester/Documents", c_clean);
    CHECK(bs_os_symlink(fake_home, clean_docs, 1) == 0, "T10b seed clean legacy Documents symlink");

    (void)bs_os_setenv("USER", "legacytester", 1);
    req.compat_data_path = c_leg;
    rc = bs_shopkeep_runner_exec(&req, &res, err, sizeof(err));
    CHECK(rc == BS_RUNNER_OK && res.exit_code == 0, "T10b leg rc=%d ec=%d", rc, res.exit_code);
    req.compat_data_path = c_clean;
    rc = bs_shopkeep_runner_exec(&req, &res, err, sizeof(err));
    CHECK(rc == BS_RUNNER_OK && res.exit_code == 0, "T10b clean rc=%d ec=%d", rc, res.exit_code);
    if (had_user) (void)bs_os_setenv("USER", saved_user, 1);
    else (void)bs_os_unsetenv("USER");
    (void)bs_os_unsetenv("BLACKSMITH_WINE_LOADER");
    (void)bs_os_unsetenv("T10_DUMP_OUT");

    snprintf(p1, sizeof(p1), "%s/pfx/drive_c/users/steamuser/AppData/Local/Game/cloud.sav", c_leg);
    snprintf(p2, sizeof(p2), "%s/pfx/drive_c/users/steamuser/AppData/Local/Game/local_only.sav", c_leg);
    snprintf(p3, sizeof(p3), "%s/pfx/drive_c/users/legacytester/AppData/Local/Game/cloud.sav", c_leg);
    s1 = read_str(p1); s2 = read_str(p2); s3 = read_str(p3);
    CHECK(s1 && strcmp(s1, "STEAM_CLOUD_AUTHORITATIVE") == 0, "T10b cloud save not clobbered");
    CHECK(s2 && strcmp(s2, "LOCAL_ONLY_PROGRESS") == 0, "T10b non-colliding legacy save migrated");
    CHECK(s3 && strcmp(s3, "OLD_LOCAL_CONFLICT") == 0, "T10b conflicting legacy file preserved");
    bs_mem_host_free(NULL, s1); bs_mem_host_free(NULL, s2); bs_mem_host_free(NULL, s3);
    CHECK(bs_os_lstat(leg_desk, &dst) != 0, "T10b legacy external Desktop symlink unlinked");

    char ureg_p[512];
    snprintf(ureg_p, sizeof(ureg_p), "%s/pfx/user.reg", c_leg);
    char *ureg = read_str(ureg_p);
    CHECK(ureg &&
          strstr(ureg, "\"Personal\"=\"C:\\\\users\\\\steamuser\\\\Documents\"\n") != NULL &&
          strstr(ureg, "\"Local AppData\"=\"C:\\\\users\\\\steamuser\\\\AppData\\\\Local\"\n") != NULL &&
          strstr(ureg, "\"TEMP\"=\"C:\\\\users\\\\steamuser\\\\AppData\\\\Local\\\\Temp\"\n") != NULL &&
          strstr(ureg, "\"TMP\"=\"C:\\\\users\\\\steamuser\\\\AppData\\\\Local\\\\Temp\"\n") != NULL,
          "T10b stale legacytester user.reg entries updated:\n%s", ureg ? ureg : "(null)");
    bs_mem_host_free(NULL, ureg);

    snprintf(p1, sizeof(p1), "%s/pfx/drive_c/users/steamuser/AppData/Roaming/App/cfg.ini", c_clean);
    s1 = read_str(p1);
    CHECK(s1 && strcmp(s1, "MIGRATE_ME") == 0, "T10b clean legacy file migrated");
    bs_mem_host_free(NULL, s1);
    snprintf(p2, sizeof(p2), "%s/pfx/drive_c/users/legacytester", c_clean);
    check_symlink_target(p2, "steamuser", "T10b emptied legacytester symlinked to steamuser");

    sent_txt = read_str(sentinel);
    CHECK(sent_txt && strcmp(sent_txt, "DO_NOT_TOUCH") == 0, "T10b fake_home sentinel still untouched");
    bs_mem_host_free(NULL, sent_txt);

    /* T10c: Live BlacksmithWINE.app verification of steamuser + pre-seeded Steam Cloud save */
    if (bs_os_path_exists("../BlacksmithWINE.app/Contents/SharedSupport/CrossOver/lib/wine/aarch64-unix/wine.app/Contents/MacOS/wine")) {
        char c_live[512], live_pfx[560], live_docs[560], live_junc[560];
        snprintf(c_live, sizeof(c_live), "%s/compat_live_cloud", t10);
        mk_file(c_live, "pfx/drive_c/users/steamuser/Local Settings/Application Data/ReadyOrNot/Saved/SaveGames/CommanderSlot000.sav",
                "LIVE_CLOUD_SAVE_OK");
        (void)bs_os_setenv("STEAM_COMPAT_DATA_PATH", c_live, 1);
        (void)bs_os_setenv("BLACKSMITH_WINE_APP", "../BlacksmithWINE.app", 1);
        (void)bs_os_setenv("WINEDLLOVERRIDES", "mscoree=d;mshtml=d", 1);
        (void)bs_os_setenv("WINEDEBUG", "-all", 1);

        const char *live_argv[12] = {
            cli, "--direct-wine", "--no-app-bundle",
            "--build-dir", "build", "--shelves-dir", "shopkeep/runner/shelves",
            "waitforexitandrun", "cmd", "/c",
            "echo U=%USERNAME% L=%LOCALAPPDATA% & type %LOCALAPPDATA%\\ReadyOrNot\\Saved\\SaveGames\\CommanderSlot000.sav",
            NULL,
        };
        char out[2048];
        size_t len = 0u;
        int lrc = bs_os_run_capture(live_argv, 45000u, out, sizeof(out), &len);

        const char *ws_kill[3] = {
            "../BlacksmithWINE.app/Contents/SharedSupport/CrossOver/bin/wineserver", "-k", NULL
        };
        snprintf(live_pfx, sizeof(live_pfx), "%s/pfx", c_live);
        (void)bs_os_setenv("WINEPREFIX", live_pfx, 1);
        (void)bs_os_run_quiet(ws_kill);
        (void)bs_os_unsetenv("WINEPREFIX");
        (void)bs_os_unsetenv("STEAM_COMPAT_DATA_PATH");
        (void)bs_os_unsetenv("BLACKSMITH_WINE_APP");
        (void)bs_os_unsetenv("WINEDLLOVERRIDES");
        (void)bs_os_unsetenv("WINEDEBUG");

        CHECK(lrc == 0 && strstr(out, "U=steamuser") != NULL &&
              strstr(out, "L=C:\\users\\steamuser\\AppData\\Local") != NULL &&
              strstr(out, "LIVE_CLOUD_SAVE_OK") != NULL,
              "T10c live BlacksmithWINE steamuser cloud save lrc=%d out='%s'", lrc, out);
        snprintf(live_docs, sizeof(live_docs), "%s/drive_c/users/steamuser/Documents", live_pfx);
        CHECK(bs_os_lstat(live_docs, &dst) == 0 && !dst.is_symlink && dst.is_dir,
              "T10c live steamuser/Documents is prefix-local dir");
        char live_tmpl[560];
        snprintf(live_tmpl, sizeof(live_tmpl),
                 "%s/drive_c/users/steamuser/AppData/Roaming/Microsoft/Windows/Templates", live_pfx);
        CHECK(bs_os_lstat(live_tmpl, &dst) == 0 && !dst.is_symlink && dst.is_dir,
              "T10c live steamuser Templates is prefix-local dir");
        snprintf(live_junc, sizeof(live_junc), "%s/drive_c/users/steamuser/Local Settings/Application Data", live_pfx);
        check_symlink_target(live_junc, "../AppData/Local", "T10c live Local Settings junction");
    }
    printf("[PASS] T10: Steam Auto-Cloud steamuser profile, $HOME sandbox, legacy migration & live Wine cloud save\n");
}

static void test_t11_strict_app_root_and_long_temper(const char *tmp, const char *cli) {
    char t11[512], tool_dir[512], app_rt[512], app_data[512], compat[512], gdir[512];
    char dump_out[512], game_exe[512], long_temper[256], wine_bin[512];
    snprintf(t11, sizeof(t11), "%s/t11", tmp);
    snprintf(tool_dir, sizeof(tool_dir), "%s/compat_tool", t11);
    snprintf(app_rt, sizeof(app_rt), "%s/Blacksmith.app/Contents/Resources/runtime", t11);
    snprintf(app_data, sizeof(app_data), "%s/AppData", t11);
    snprintf(compat, sizeof(compat), "%s/compat", t11);
    snprintf(gdir, sizeof(gdir), "%s/game", t11);
    snprintf(dump_out, sizeof(dump_out), "%s/t11_env.txt", t11);
    snprintf(game_exe, sizeof(game_exe), "%s/game.exe", gdir);
    snprintf(long_temper, sizeof(long_temper),
             "%s/very_long_directory_name_for_custom_hardware_temper_profile/nested_subdir/custom_m4_max.temper",
             t11);

    /* Create decoy Patrons/Shelves/Casts/BlacksmithWINE.app inside tool_dir & app bundle */
    mk_file(tool_dir, "app-root", app_rt);
    mk_file(tool_dir, "Patrons/decoy.patron/Contents/MacOS/decoy", "DECOY");
    mk_file(tool_dir, "Patrons/decoy.patron/Contents/Resources/manifest.conf",
            "schema = 1\nstem = decoy\ntitle = Decoy\nversion = 1.0.0\nsdk_abi = 1\nexec = decoy\nprovides = driver.vk\n");
    mk_file(tool_dir, "BlacksmithWINE.app/Contents/SharedSupport/CrossOver/lib/wine/aarch64-unix/wine.app/Contents/MacOS/wine",
            "#!/bin/sh\nexit 0\n");
    char decoy_wine[640];
    snprintf(decoy_wine, sizeof(decoy_wine),
             "%s/BlacksmithWINE.app/Contents/SharedSupport/CrossOver/lib/wine/aarch64-unix/wine.app/Contents/MacOS/wine",
             tool_dir);
    (void)bs_os_chmod(decoy_wine, 0755u);
    mk_file(app_rt, "bin/bs_forge_ingress.so", "SO");
    mk_file(app_rt, "bin/drv/aarch64-unix/wineblacksmith.so", "DRVSO");
    mk_file(app_rt, "bin/drv/aarch64-windows/wineblacksmith.drv", "DRV64");
    mk_file(app_rt, "bin/drv/i386-windows/wineblacksmith.drv", "DRV32");
    mk_file(compat, "pfx/drive_c/windows/system32/.keep", "1");
    mk_file(compat, "pfx/drive_c/windows/syswow64/.keep", "1");
    mk_file(compat, "pfx/user.reg", "WINE REGISTRY Version 2\n");
    mk_file(compat, "pfx/system.reg", "WINE REGISTRY Version 2\n");
    mk_file(gdir, "game.exe", "MZ");
    (void)bs_os_mkdir_p(app_data);

    /* T11a: Empty app_data under app-root MUST fail with no Wine runner (zero decoy leak) */
    (void)bs_os_setenv("STEAM_COMPAT_DATA_PATH", compat, 1);
    (void)bs_os_setenv("STEAM_COMPAT_INSTALL_PATH", gdir, 1);
    (void)bs_os_unsetenv("BLACKSMITH_WINE_APP");
    (void)bs_os_unsetenv("BLACKSMITH_WINE_LOADER");
    (void)bs_os_unsetenv("BLACKSMITH_PATRONS_DIR");
    (void)bs_os_unsetenv("BLACKSMITH_SHELVES_DIR");
    (void)bs_os_unsetenv("BLACKSMITH_CASTS_DIR");
    (void)bs_os_unsetenv("BLACKSMITH_PATRONS_CONF");
    (void)bs_os_unsetenv("BLACKSMITH_DEV_FLAGS_CONF");
    (void)bs_os_unsetenv("BLACKSMITH_HOTKEYS_CONF");
    (void)bs_os_unsetenv("BLACKSMITH_TEMPER");

    const char *empty_argv[10] = {
        cli, "--direct-wine", "--no-app-bundle", "--no-ui-prompt",
        "--tool-dir", tool_dir, "--app-data-dir", app_data,
        "waitforexitandrun", game_exe,
    };
    const char *empty_argv_nt[11];
    for (int i = 0; i < 10; i++) empty_argv_nt[i] = empty_argv[i];
    empty_argv_nt[10] = NULL;
    char out1[1024];
    size_t len1 = 0u;
    int rc1 = bs_os_run_capture(empty_argv_nt, 15000u, out1, sizeof(out1), &len1);
    CHECK(rc1 != 0, "T11a empty app_data under app-root must reject decoy Wine");

    /* T11b: Populated app_data resolves Patrons/Casts/Config/Runners + 100+ char temper path */
    mk_file(app_data, "Patrons/vk.patron/Contents/MacOS/vk", "APP_VK");
    mk_file(app_data, "Patrons/vk.patron/Contents/Resources/manifest.conf",
            "schema = 1\nstem = vk\ntitle = VK\nversion = 1.0.0\nsdk_abi = 1\nexec = vk\nprovides = driver.vk\n");
    mk_file(app_data, "Casts/vol.bsmith", "APP_CAST");
    mk_file(app_data, "Config/patrons.conf", "vk\n");
    mk_file(app_data, "Config/hotkeys.conf", "hud_toggle = F10\n");
    char df_body[512];
    snprintf(df_body, sizeof(df_body), "BLACKSMITH_TEMPER=%s\n", long_temper);
    mk_file(app_data, "Config/dev_flags.conf", df_body);
    snprintf(wine_bin, sizeof(wine_bin),
             "%s/Runners/BlacksmithWINE.app/Contents/SharedSupport/CrossOver/lib/wine/aarch64-unix/wine.app/Contents/MacOS/wine",
             app_data);
    char mock_script[1024];
    snprintf(mock_script, sizeof(mock_script),
             "#!/bin/sh\n"
             "{\n"
             "  echo \"PAT=$BLACKSMITH_PATRONS_DIR\"\n"
             "  echo \"CAST=$BLACKSMITH_CASTS_DIR\"\n"
             "  echo \"PCONF=$BLACKSMITH_PATRONS_CONF\"\n"
             "  echo \"HK=$BLACKSMITH_HOTKEYS_CONF\"\n"
             "  echo \"TMP=$BLACKSMITH_TEMPER\"\n"
             "  echo \"LDR=$WINELOADER\"\n"
             "} > \"%s\"\n"
             "exit 0\n", dump_out);
    mk_file(app_data,
            "Runners/BlacksmithWINE.app/Contents/SharedSupport/CrossOver/lib/wine/aarch64-unix/wine.app/Contents/MacOS/wine",
            mock_script);
    (void)bs_os_chmod(wine_bin, 0755u);

    char out2[1024];
    size_t len2 = 0u;
    int rc2 = bs_os_run_capture(empty_argv_nt, 15000u, out2, sizeof(out2), &len2);
    CHECK(rc2 == 0, "T11b populated app_data under app-root launches rc=%d out='%s'", rc2, out2);

    size_t dlen = 0u;
    char *dump = (char *)bs_os_read_file_alloc(NULL, dump_out, 8192u, &dlen);
    CHECK(dump != NULL, "T11b mock wine dumped env");
    if (dump) {
        char exp_pat[600], exp_cast[600], exp_tmp[320];
        snprintf(exp_pat, sizeof(exp_pat), "PAT=%s/Patrons", app_data);
        snprintf(exp_cast, sizeof(exp_cast), "CAST=%s/Casts", app_data);
        snprintf(exp_tmp, sizeof(exp_tmp), "TMP=%s", long_temper);
        CHECK(strstr(dump, "/AppData/Patrons") != NULL, "T11b PAT inside AppData: %s", dump);
        CHECK(strstr(dump, "/AppData/Casts") != NULL, "T11b CAST inside AppData: %s", dump);
        CHECK(strstr(dump, "/AppData/Config/patrons.conf") != NULL, "T11b PCONF inside AppData");
        CHECK(strstr(dump, "/AppData/Config/hotkeys.conf") != NULL, "T11b HK inside AppData");
        CHECK(strstr(dump, exp_tmp) != NULL, "T11b full >64 char temper path preserved");
        CHECK(strstr(dump, "/AppData/Runners/BlacksmithWINE.app") != NULL, "T11b WINELOADER inside AppData");
        bs_mem_host_free(NULL, dump);
    }
    (void)bs_os_unsetenv("STEAM_COMPAT_DATA_PATH");
    (void)bs_os_unsetenv("STEAM_COMPAT_INSTALL_PATH");
    printf("[PASS] T11: Strict app-root isolation (zero decoy/build leak) & full-length temper_override\n");
}

static void test_t12_kind5c_launcher_hardening(const char *tmp) {
    char t12[512];
    snprintf(t12, sizeof(t12), "%s/t12", tmp);
    (void)bs_os_mkdir_p(t12);

    /* T12a: reg_restore_value re-inserts deleted non-absent value & preserves multiple # metadata lines */
    char ureg[560], bak[560];
    snprintf(ureg, sizeof(ureg), "%s/user.reg", t12);
    snprintf(bak, sizeof(bak), "%s/prev.bak", t12);
    write_str(ureg, "WINE REGISTRY Version 2\n\n[Software\\\\Wine\\\\Drivers] 1700000000\n#time=1da0\n#class=\"Drv\"\n\"Graphics\"=\"mac\"\n");
    CHECK(bs_shopkeep_reg_upsert(ureg, "Software\\\\Wine\\\\Drivers", "Graphics", "\"blacksmith\"", bak) == BS_REG_OK,
          "T12a upsert existing");
    write_str(ureg, "WINE REGISTRY Version 2\n\n[Software\\\\Wine\\\\Drivers] 1700000000\n#time=1da0\n#class=\"Drv\"\n");
    CHECK(bs_shopkeep_reg_restore_value(ureg, "Software\\\\Wine\\\\Drivers", "Graphics", bak) == BS_REG_OK,
          "T12a restore deleted non-absent key");
    char *ua = read_str(ureg);
    CHECK(ua && strstr(ua, "#class=\"Drv\"") != NULL && strstr(ua, "\"Graphics\"=\"mac\"") != NULL &&
          strstr(ua, "#class=\"Drv\"") < strstr(ua, "\"Graphics\"=\"mac\""),
          "T12a deleted key restored after #class metadata");
    bs_mem_host_free(NULL, ua);

    bs_reg_upsert_item_t batch[2] = {
        { "Software\\\\BatchSec", "A", "\"1\"" },
        { "Software\\\\BatchSec", "B", "\"2\"" },
    };
    CHECK(bs_shopkeep_reg_upsert_batch(ureg, batch, 2u) == BS_REG_OK, "T12a reg_upsert_batch");
    ua = read_str(ureg);
    CHECK(ua && strstr(ua, "\"A\"=\"1\"") != NULL && strstr(ua, "\"B\"=\"2\"") != NULL,
          "T12a batch items present");
    bs_mem_host_free(NULL, ua);

    /* T12b: DLSS system.reg unwind preserves Shelf reg_sys + Wine session writes, and same-size bridge updates */
    char compat[560], bdir[560], pdir[560], sdir[560], gdir[560], brdir[560], wine_sh[560], app_data[560], host_conf[560], dump[560];
    snprintf(compat, sizeof(compat), "%s/compat", t12);
    snprintf(bdir, sizeof(bdir), "%s/build", t12);
    snprintf(pdir, sizeof(pdir), "%s/patrons", t12);
    snprintf(sdir, sizeof(sdir), "%s/shelves", t12);
    snprintf(gdir, sizeof(gdir), "%s/game", t12);
    snprintf(brdir, sizeof(brdir), "%s/bridge", t12);
    snprintf(wine_sh, sizeof(wine_sh), "%s/wine.sh", t12);
    snprintf(app_data, sizeof(app_data), "%s/appdata", t12);
    snprintf(host_conf, sizeof(host_conf), "%s/host.conf", t12);
    snprintf(dump, sizeof(dump), "%s/dump.txt", t12);

    mk_file(compat, "pfx/drive_c/windows/system32/.keep", "1");
    mk_file(compat, "pfx/drive_c/windows/syswow64/.keep", "1");
    mk_file(compat, "pfx/user.reg", "WINE REGISTRY Version 2\n");
    mk_file(compat, "pfx/system.reg", "WINE REGISTRY Version 2\n");
    mk_file(gdir, "game.exe", "MZ");
    mk_file(sdir, "shelf_custom/shelf.conf",
            "id = shelf_custom\ntitle = Custom\nkind = guest_libs\ndefault = 1\nabi = x64\n"
            "reg_sys = Software\\\\CustomApp | Installed | \"1\"\n");
    mk_file(brdir, "steam.exe", "OLD_V1_BIN");
    char hc_body[640], sh_body[768];
    snprintf(hc_body, sizeof(hc_body), "logs_dir = %s/HOST_LEAKED_LOGS\n", t12);
    write_str(host_conf, hc_body);
    snprintf(sh_body, sizeof(sh_body),
             "#!/bin/sh\n"
             "echo \"LOGS=$BLACKSMITH_LOGS_DIR\" > \"%s\"\n"
             "printf '\\n[Software\\\\\\\\SessionKey] 1700000000\\n\"Ok\"=\"1\"\\n' >> \"$WINEPREFIX/system.reg\"\n"
             "exit 0\n", dump);
    write_str(wine_sh, sh_body);
    (void)bs_os_chmod(wine_sh, 0755u);
    (void)bs_os_mkdir_p(bdir);
    (void)bs_os_mkdir_p(pdir);
    (void)bs_os_mkdir_p(app_data);

    char gexe[600];
    snprintf(gexe, sizeof(gexe), "%s/game.exe", gdir);
    const char *targv[1] = { gexe };
    bs_runner_req_t req;
    (void)bs_mem_zero(NULL, &req, sizeof(req));
    req.verb                = BS_RUNNER_VERB_WAITFOREXITANDRUN;
    req.build_dir           = bdir;
    req.shelves_dir         = sdir;
    req.patrons_dir         = pdir;
    req.app_data_dir        = app_data;
    req.strict_app_root     = 1;
    req.compat_data_path    = compat;
    req.install_path        = gdir;
    req.app_id              = "550/../bad<xml>";
    req.target_argv         = targv;
    req.target_argc         = 1u;
    req.no_app_bundle       = 1;
    req.ignore_missing_caps = 1;

    (void)bs_os_setenv("BLACKSMITH_CONFIG_CONF", host_conf, 1);
    (void)bs_os_setenv("BLACKSMITH_WINE_LOADER", wine_sh, 1);
    (void)bs_os_setenv("BLACKSMITH_STEAM_BRIDGE_DIR", brdir, 1);
    (void)bs_os_setenv("BLACKSMITH_DLSS", "1", 1);
    bs_runner_result_t res;
    char err[256];
    int rc1 = bs_shopkeep_runner_exec(&req, &res, err, sizeof(err));
    /* Replace bridge with same-size new binary and re-run */
    mk_file(brdir, "steam.exe", "NEW_V2_BIN");
    int rc2 = bs_shopkeep_runner_exec(&req, &res, err, sizeof(err));
    (void)bs_os_unsetenv("BLACKSMITH_CONFIG_CONF");
    (void)bs_os_unsetenv("BLACKSMITH_WINE_LOADER");
    (void)bs_os_unsetenv("BLACKSMITH_STEAM_BRIDGE_DIR");
    (void)bs_os_unsetenv("BLACKSMITH_DLSS");

    CHECK(rc1 == BS_RUNNER_OK && rc2 == BS_RUNNER_OK, "T12b launches ok (%d/%d err=%s)", rc1, rc2, err);
    char sreg_p[600], br_dst[600];
    snprintf(sreg_p, sizeof(sreg_p), "%s/pfx/system.reg", compat);
    snprintf(br_dst, sizeof(br_dst), "%s/pfx/drive_c/Program Files (x86)/Steam/steam.exe", compat);
    char *sr = read_str(sreg_p);
    char *dm = read_str(dump);
    char *bd = read_str(br_dst);
    CHECK(sr && strstr(sr, "CustomApp") != NULL && strstr(sr, "SessionKey") != NULL &&
          strstr(sr, "NGXCore") == NULL,
          "T12b system.reg preserved Shelf reg_sys + session writes while unwinding NGXCore");
    CHECK(dm && strstr(dm, "HOST_LEAKED_LOGS") == NULL && strstr(dm, "/appdata/Logs") != NULL,
          "T12b strict_app_root ignored host BLACKSMITH_CONFIG_CONF (%s)", dm ? dm : "null");
    CHECK(bd && strcmp(bd, "NEW_V2_BIN") == 0, "T12b same-size bridge update refreshed (%s)", bd ? bd : "null");
    bs_mem_host_free(NULL, sr);
    bs_mem_host_free(NULL, dm);
    bs_mem_host_free(NULL, bd);
    printf("[PASS] T12: Kind 5C launcher hardening (reg restore/batch, DLSS system.reg preservation, strict_app_root, same-size refresh)\n");
}

static void test_t13_vineyard_app_root_drv_resolution(const char *tmp, const char *cli) {
    char t13[512], tool_dir[560], app_data[560], app_rt[560], compat[560], gdir[560];
    char wine_sh[600], dump[600], game_exe[600], dead_so[640], dead_x64[640];
    snprintf(t13, sizeof(t13), "%s/t13_vineyard", tmp);
    snprintf(tool_dir, sizeof(tool_dir), "%s/tool", t13);
    snprintf(app_data, sizeof(app_data), "%s/appdata", t13);
    snprintf(app_rt, sizeof(app_rt), "%s/Runtime", app_data);
    snprintf(compat, sizeof(compat), "%s/compat", t13);
    snprintf(gdir, sizeof(gdir), "%s/game", t13);
    snprintf(wine_sh, sizeof(wine_sh), "%s/fake_wine.sh", t13);
    snprintf(dump, sizeof(dump), "%s/probe.txt", t13);
    snprintf(game_exe, sizeof(game_exe), "%s/game.exe", gdir);

    /* Thin Forge app-root with ZERO Runtime/bin/drv; Vineyard driver lives in Runners/drv */
    mk_file(tool_dir, "app-root", app_rt);
    mk_file(app_rt, "bin/bs_forge_ingress.so", "SO");
    mk_file(app_data, "Runners/drv/aarch64-unix/wineblacksmith.so", "VIN_SO");
    mk_file(app_data, "Runners/drv/aarch64-windows/wineblacksmith.drv", "VIN_A64");
    mk_file(app_data, "Runners/drv/i386-windows/wineblacksmith.drv", "VIN_I386");
    mk_file(compat, "pfx/drive_c/windows/system32/.keep", "1");
    mk_file(compat, "pfx/drive_c/windows/syswow64/.keep", "1");
    mk_file(compat, "pfx/user.reg", "WINE REGISTRY Version 2\n");
    mk_file(compat, "pfx/system.reg", "WINE REGISTRY Version 2\n");
    mk_file(gdir, "game.exe", "MZ");
    (void)bs_os_mkdir_p(app_data);
    snprintf(dead_so, sizeof(dead_so), "%s/.blacksmith-app/dllpath/aarch64-unix", compat);
    snprintf(dead_x64, sizeof(dead_x64), "%s/.blacksmith-app/dllpath/x86_64-windows", compat);
    (void)bs_os_mkdir_p(dead_so);
    (void)bs_os_mkdir_p(dead_x64);
    snprintf(dead_so, sizeof(dead_so), "%s/.blacksmith-app/dllpath/aarch64-unix/wineblacksmith.so", compat);
    snprintf(dead_x64, sizeof(dead_x64), "%s/.blacksmith-app/dllpath/x86_64-windows/wineblacksmith.drv", compat);
    CHECK(bs_os_symlink("/nonexistent/Runtime/bin/drv/aarch64-unix/wineblacksmith.so", dead_so, 1) == 0,
          "T13 seed dead so link");
    CHECK(bs_os_symlink("/nonexistent/Runtime/bin/drv/x86_64-windows/wineblacksmith.drv", dead_x64, 1) == 0,
          "T13 seed dead x64 link");

    char sh_body[1024];
    snprintf(sh_body, sizeof(sh_body),
             "#!/bin/sh\n{\n"
             "  grep '\"Graphics\"=' \"$WINEPREFIX/user.reg\" || true\n"
             "  echo \"LINK=$(readlink '%s')\"\n"
             "  [ -e \"$WINEPREFIX/drive_c/windows/system32/wineblacksmith.drv\" ] && echo 'SYS32=1'\n"
             "} > '%s'\nexit 0\n", dead_so, dump);
    write_str(wine_sh, sh_body);
    (void)bs_os_chmod(wine_sh, 0755u);

    (void)bs_os_setenv("STEAM_COMPAT_DATA_PATH", compat, 1);
    (void)bs_os_setenv("STEAM_COMPAT_INSTALL_PATH", gdir, 1);
    (void)bs_os_setenv("STEAM_COMPAT_APP_ID", "2161700", 1);
    (void)bs_os_setenv("BLACKSMITH_WINE_LOADER", wine_sh, 1);
    (void)bs_os_unsetenv("BLACKSMITH_DRV_DIR");
    const char *argv[12] = {
        cli, "--direct-wine", "--no-app-bundle", "--ignore-missing-patrons",
        "--tool-dir", tool_dir, "--app-data-dir", app_data,
        "waitforexitandrun", game_exe, NULL, NULL
    };
    char out_buf[1024];
    size_t out_len = 0u;
    int rc = bs_os_run_capture(argv, 15000u, out_buf, sizeof(out_buf), &out_len);
    (void)bs_os_unsetenv("BLACKSMITH_WINE_LOADER");
    CHECK(rc == 0, "T13 cli launch ok (rc=%d out=%s)", rc, out_buf);

    char *probe = read_str(dump);
    CHECK(probe && strstr(probe, "\"Graphics\"=\"blacksmith\"") != NULL,
          "T13 Graphics=blacksmith (got: %s)", probe ? probe : "(null)");
    CHECK(probe && strstr(probe, "/Runners/drv/aarch64-unix/wineblacksmith.so") != NULL,
          "T13 replaced dead dllpath symlink (got: %s)", probe ? probe : "(null)");
    CHECK(probe && strstr(probe, "SYS32=1") != NULL, "T13 staged system32/wineblacksmith.drv");
    bs_os_stat_t x64_st;
    CHECK(bs_os_lstat(dead_x64, &x64_st) != 0, "T13 pruned stale dangling x86_64-windows/wineblacksmith.drv");
    char log_p[600];
    snprintf(log_p, sizeof(log_p), "%s/Logs/runs/2161700_blacksmith-run.log", app_data);
    char *rlog = read_str(log_p);
    CHECK(rlog && strstr(rlog, "gfx=blacksmith") != NULL, "T13 run log records gfx=blacksmith");
    bs_mem_host_free(NULL, probe);
    bs_mem_host_free(NULL, rlog);
    printf("[PASS] T13: Vineyard app-root driver resolution, dead symlink refresh & dangling x64 prune\n");
}

static void test_t14_native_darwin_launch_direct_and_loader(const char *tmp_dir) {
    char root[512], bdir[512], sdir[512], pdir[512], d1[512], d2[512];
    char c1[512], c2[512], icd[512], tgt[512], wrap[512], probe[512];
    snprintf(root, sizeof(root), "%s/t14_native", tmp_dir);
    snprintf(bdir, sizeof(bdir), "%s/build", root);
    snprintf(sdir, sizeof(sdir), "%s/Shelves", root);
    snprintf(pdir, sizeof(pdir), "%s/Patrons", root);
    snprintf(d1, sizeof(d1), "%s/shelf_native_darwin", sdir);
    snprintf(d2, sizeof(d2), "%s/shelf_native_wrap", sdir);
    snprintf(c1, sizeof(c1), "%s/shelf.conf", d1);
    snprintf(c2, sizeof(c2), "%s/shelf.conf", d2);
    snprintf(icd, sizeof(icd), "%s/blacksmith_icd.json", bdir);
    snprintf(tgt, sizeof(tgt), "%s/native_app.sh", root);
    snprintf(wrap, sizeof(wrap), "%s/wrap.sh", d2);
    snprintf(probe, sizeof(probe), "%s/probe.txt", root);
    (void)bs_os_mkdir_p(bdir);
    (void)bs_os_mkdir_p(pdir);
    (void)bs_os_mkdir_p(d1);
    (void)bs_os_mkdir_p(d2);
    write_str(icd, "{}\n");
    write_str(c1, "id = shelf_native_darwin\nkind = runner\nabi = darwin_arm64\nenv = BS_NATIVE_TAG=direct\n");
    write_str(c2, "id = shelf_native_wrap\nkind = runner\nabi = darwin_arm64\nloader = wrap.sh\nenv = BS_NATIVE_TAG=wrapped\n");
    char script[1024];
    snprintf(script, sizeof(script),
             "#!/bin/sh\n"
             "printf 'WINE=%%s|LDR=%%s|UX=%%s|VK=%%s|PAT=%%s|TAG=%%s|ARGS=%%s\\n' "
             "\"$WINEPREFIX\" \"$WINELOADER\" \"$BS_UNIXLIB_PATH\" \"$VK_DRIVER_FILES\" "
             "\"$BLACKSMITH_PATRONS_DIR\" \"$BS_NATIVE_TAG\" \"$*\" > \"%s\"\n",
             probe);
    write_str(tgt, script);
    CHECK(bs_os_chmod(tgt, 0755u) == 0, "T14 chmod native target");
    write_str(wrap, "#!/bin/sh\nexec \"$@\" --from-wrap\n");
    CHECK(bs_os_chmod(wrap, 0755u) == 0, "T14 chmod native wrapper");

    const char *argv1[3] = { tgt, "--hello", "world" };
    bs_runner_req_t req;
    bs_mem_zero(NULL, &req, sizeof(req));
    req.verb = BS_RUNNER_VERB_WAITFOREXITANDRUN;
    req.build_dir = bdir; req.shelves_dir = sdir; req.patrons_dir = pdir;
    req.runner_id = "shelf_native_darwin";
    req.no_app_bundle = 1; req.no_ui_prompt = 1;
    req.target_argv = argv1; req.target_argc = 3u;
    bs_runner_result_t res; char err[256];
    int rc = bs_shopkeep_runner_exec(&req, &res, err, sizeof(err));
    CHECK(rc == BS_RUNNER_OK && res.exit_code == 0, "T14a direct native launch ok (rc=%d err=%s)", rc, err);
    char *out1 = read_str(probe);
    CHECK(out1 && strstr(out1, "WINE=|LDR=|UX=|") != NULL, "T14b zero Wine/Unixlib env leak (%s)", out1 ? out1 : "");
    CHECK(out1 && strstr(out1, "blacksmith_icd.json") != NULL && strstr(out1, "TAG=direct") != NULL &&
          strstr(out1, "ARGS=--hello world") != NULL, "T14c ICD + shelf env + args exact (%s)", out1 ? out1 : "");
    bs_mem_host_free(NULL, out1);

    req.runner_id = "shelf_native_wrap";
    rc = bs_shopkeep_runner_exec(&req, &res, err, sizeof(err));
    CHECK(rc == BS_RUNNER_OK && res.exit_code == 0, "T14d wrapped native launch ok (rc=%d err=%s)", rc, err);
    char *out2 = read_str(probe);
    CHECK(out2 && strstr(out2, "TAG=wrapped") != NULL && strstr(out2, "--from-wrap") != NULL,
          "T14e wrapper loader forwarded args (%s)", out2 ? out2 : "");
    bs_mem_host_free(NULL, out2);

    const char *bad_argv[1] = { "/nonexistent/bs_native_missing_bin" };
    req.runner_id = "shelf_native_darwin";
    req.target_argv = bad_argv; req.target_argc = 1u;
    CHECK(bs_shopkeep_runner_exec(&req, &res, err, sizeof(err)) == BS_RUNNER_ERR_NO_RUNNER,
          "T14f missing native binary rejected cleanly");
    printf("[PASS] T14: Native darwin_arm64 runner direct & wrapped launches + clean env\n");
}

int main(int argc, char **argv) {
    const char *cli = (argc > 1 && argv[1][0]) ? argv[1] : "build/bs_shopkeep_runner";
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "/tmp/bs_test_shopkeep_launcher_%d", bs_os_pid());
    (void)bs_os_remove_tree(tmp);
    CHECK(bs_os_mkdir_p(tmp) == 0, "mkdir tmp");

    test_t1_reg_codec(tmp);
    test_t2_path_verbs(tmp, cli);
    test_t3_waitforexitandrun(tmp);
    test_t4_sigterm_unwind(tmp, cli);
    test_t5_gamemode_and_sha256_fail_closed(tmp, cli);
    test_t6_live_wine_smoke(tmp, cli);
    test_t7_missing_cap_prelaunch_gate(tmp);
    test_t8_patrons_nonshadow_casts_and_dev_flags(tmp);
    test_t9_patron_wine_staging_and_unwind(tmp);
    test_t10_steamuser_cloud_profile(tmp, cli);
    test_t11_strict_app_root_and_long_temper(tmp, cli);
    test_t12_kind5c_launcher_hardening(tmp);
    test_t13_vineyard_app_root_drv_resolution(tmp, cli);
    test_t14_native_darwin_launch_direct_and_loader(tmp);

    (void)bs_os_remove_tree(tmp);
    if (g_fails != 0) {
        fprintf(stderr, "[FAIL] test_bs_shopkeep_launcher: %d failure(s)\n", g_fails);
        return 1;
    }
    printf("ALL 14 SHOPKEEP LAUNCHER TESTS PASSED\n");
    return 0;
}
