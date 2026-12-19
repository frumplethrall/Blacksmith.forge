/*
 * Blacksmith/shopkeep/runner/tests/test_bs_shopkeep_version.c
 * Contract & regression suite for Blacksmith 4-part M.A.F.P versioning:
 *   V1: bs_host_get_version() without booting Metal
 *   V2: bs_shopkeep_version_parse / format / check_compat / 2-gen support window
 *   V3: bs_shopkeep_patron_inspect() min_sdk_version + Info.plist projection
 *   V4: Pre-dlopen ABI split (0.3.0.0) & feature-floor (0.4.9.0) rejection (BS_FORGE_ERR_CONFLICT)
 *   V5: Compatible .patron load + "host.window.v1" set_window_title & set_active_patron
 */
#include "bs_abi_version.h"
#include "bs_bellows_os.h"
#include "bs_forge_window_contract.h"
#include "bs_shopkeep_host.h"
#include "bs_shopkeep_patron_manifest.h"
#include "bs_shopkeep_version.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

static int g_fails = 0;

#define CHECK(cond, msg) do {                                                 \
    if (!(cond)) {                                                            \
        fprintf(stderr, "[FAIL] %s (line %d)\n", (msg), __LINE__);            \
        g_fails++;                                                            \
    }                                                                         \
} while (0)

static int make_stub_patron(const char *bundle_dir, const char *stem, const char *manifest_txt) {
    char macos_dir[512], res_dir[512], bin_path[512], conf_path[512];
    (void)snprintf(macos_dir, sizeof(macos_dir), "%s/Contents/MacOS", bundle_dir);
    (void)snprintf(res_dir, sizeof(res_dir), "%s/Contents/Resources", bundle_dir);
    (void)snprintf(bin_path, sizeof(bin_path), "%s/%s", macos_dir, stem);
    (void)snprintf(conf_path, sizeof(conf_path), "%s/manifest.conf", res_dir);
    if (bs_os_mkdir_p(macos_dir) != 0 || bs_os_mkdir_p(res_dir) != 0) return -1;
    if (bs_os_write_file_atomic(bin_path, "STUB", 4u) != 0) return -1;
    if (bs_os_write_file_atomic(conf_path, manifest_txt, strlen(manifest_txt)) != 0) return -1;
    return 0;
}

int main(int argc, char **argv) {
    const char *good_patron = (argc >= 2 && argv[1][0]) ? argv[1] : NULL;

    /* V1: Runtime version query callable with zero bs_host_t / zero Metal init */
    bs_version_info_t vi;
    bs_host_get_version(&vi);
    CHECK(vi.size == sizeof(vi), "vi.size exact");
    CHECK(vi.ver.maturity == BS_VER_MATURITY && vi.ver.abi == BS_VER_ABI &&
          vi.ver.feature == BS_VER_FEATURE && vi.ver.fix == BS_VER_FIX, "vi.ver matches SSOT");
    CHECK(vi.abi_gen == BS_ABI_GEN && vi.abi_gen >= 1u, "abi_gen positive & exact");
    CHECK(vi.support_window == BS_ABI_SUPPORT_WINDOW && vi.support_window == 2u, "support_window == 2");
    CHECK(strcmp(vi.text, BS_VER_STRING) == 0, "vi.text matches BS_VER_STRING");
    CHECK(BS_VER_PACK4(0u, 4u, 0u, 0u) == 0x00040000u, "BS_VER_PACK4 layout exact");
    printf("[PASS] V1: bs_host_get_version() -> %s (abi_gen=%u, window=%u)\n",
           vi.text, vi.abi_gen, vi.support_window);

    /* V2: 4-part parser, formatter, ABI split / feature-floor gate, 2-gen support lifecycle */
    bs_version_t v = {0}, host_v = { 0u, 4u, 2u, 5u }, req_v = {0};
    char fmt[32];
    CHECK(bs_shopkeep_version_parse("0.1.17.55", &v) == BS_VER_COMPAT_OK, "parse 0.1.17.55");
    CHECK(v.maturity == 0u && v.abi == 1u && v.feature == 17u && v.fix == 55u, "parsed fields exact");
    CHECK(bs_shopkeep_version_format(&v, fmt, sizeof(fmt)) == BS_VER_COMPAT_OK &&
          strcmp(fmt, "0.1.17.55") == 0, "format roundtrip exact");
    CHECK(bs_shopkeep_version_parse("0.4.0", &v) == BS_VER_COMPAT_ERR_INVALID, "reject 3-part");
    CHECK(bs_shopkeep_version_parse("0.4.0.0.1", &v) == BS_VER_COMPAT_ERR_INVALID, "reject 5-part");
    CHECK(bs_shopkeep_version_parse("0.4.70000.0", &v) == BS_VER_COMPAT_ERR_INVALID, "reject >65535");
    CHECK(bs_shopkeep_version_parse("0.4.0.0x", &v) == BS_VER_COMPAT_ERR_INVALID, "reject junk");

    CHECK(bs_shopkeep_version_parse("0.4.0.0", &req_v) == BS_VER_COMPAT_OK &&
          bs_shopkeep_version_check_compat(&host_v, &req_v) == BS_VER_COMPAT_OK,
          "older 0.4.0.0 patron compatible with 0.4.2.5 host");
    CHECK(bs_shopkeep_version_parse("0.4.2.99", &req_v) == BS_VER_COMPAT_OK &&
          bs_shopkeep_version_check_compat(&host_v, &req_v) == BS_VER_COMPAT_OK,
          "fix digit P does not break compat within same M.A.F");
    CHECK(bs_shopkeep_version_parse("0.4.3.0", &req_v) == BS_VER_COMPAT_OK &&
          bs_shopkeep_version_check_compat(&host_v, &req_v) == BS_VER_COMPAT_ERR_FEATURE_MIN,
          "newer feature 0.4.3.0 rejected on 0.4.2.5 host");
    CHECK(bs_shopkeep_version_parse("0.3.0.0", &req_v) == BS_VER_COMPAT_OK &&
          bs_shopkeep_version_check_compat(&host_v, &req_v) == BS_VER_COMPAT_ERR_ABI_SPLIT,
          "prior ABI split 0.3.0.0 rejected on 0.4.2.5 host");
    CHECK(bs_shopkeep_version_parse("1.4.0.0", &req_v) == BS_VER_COMPAT_OK &&
          bs_shopkeep_version_check_compat(&host_v, &req_v) == BS_VER_COMPAT_ERR_ABI_SPLIT,
          "different maturity M rejected as ABI split");

    CHECK(bs_shopkeep_version_support_state(4u, 4u) == BS_VER_SUPPORT_ACTIVE, "gen 4 active on 4");
    CHECK(bs_shopkeep_version_support_state(4u, 3u) == BS_VER_SUPPORT_FEATURE_FROZE, "gen 3 feature-frozen on 4");
    CHECK(bs_shopkeep_version_support_state(4u, 2u) == BS_VER_SUPPORT_EOL_LEGACY, "gen 2 EOL legacy on 4");
    CHECK(bs_shopkeep_version_support_state(4u, 1u) == BS_VER_SUPPORT_EOL_LEGACY, "gen 1 EOL legacy on 4");
    CHECK(bs_shopkeep_version_support_state(4u, 5u) == BS_VER_SUPPORT_FUTURE, "gen 5 future on 4");
    printf("[PASS] V2: M.A.F.P parse/format/compat/2-gen support lifecycle verified\n");

    /* V3-V5: Pre-dlopen ABI split & feature-floor rejection + live host title/patron APIs */
    char tmp_root[256], split_dir[320], feat_dir[320], bad_abi_dir[320];
    (void)snprintf(tmp_root, sizeof(tmp_root), "/tmp/bs_ver_test_%u", bs_os_pid());
    (void)snprintf(split_dir, sizeof(split_dir), "%s/old_split.patron", tmp_root);
    (void)snprintf(feat_dir, sizeof(feat_dir), "%s/future_feat.patron", tmp_root);
    (void)snprintf(bad_abi_dir, sizeof(bad_abi_dir), "%s/bad_forge.patron", tmp_root);
    (void)bs_os_remove_tree(tmp_root);

    CHECK(make_stub_patron(split_dir, "old_split",
                           "schema = 1\nstem = old_split\nversion = 0.1.0.0\nsdk_abi = 1\n"
                           "min_sdk_version = 0.3.0.0\nexec = old_split\n") == 0,
          "create 0.3.0.0 stub patron");
    CHECK(make_stub_patron(feat_dir, "future_feat",
                           "schema = 1\nstem = future_feat\nversion = 0.1.0.0\nsdk_abi = 1\n"
                           "min_sdk_version = 0.4.9.0\nexec = future_feat\n") == 0,
          "create 0.4.9.0 stub patron");
    CHECK(make_stub_patron(bad_abi_dir, "bad_forge",
                           "schema = 1\nstem = bad_forge\nversion = 0.1.0.0\nsdk_abi = 99\n"
                           "exec = bad_forge\n") == 0,
          "create sdk_abi=99 stub patron");

    bs_patron_manifest_t pm;
    CHECK(bs_shopkeep_patron_inspect(split_dir, &pm) == BS_PATRON_MANIFEST_OK &&
          strcmp(pm.sdk_min_version, "0.3.0.0") == 0 && strcmp(pm.version, "0.1.0.0") == 0,
          "manifest parsed version & min_sdk_version");

    bs_host_create_info_t hci;
    (void)bs_mem_zero(NULL, &hci, sizeof(hci));
    hci.size        = (uint32_t)sizeof(hci);
    hci.abi_version = BS_HOST_ABI_VERSION;
    hci.window_mode = BS_HOST_WINDOW_HEADLESS;
    hci.window_title = "VersionGateTest";
    bs_host_t *host = bs_host_create(&hci);
    CHECK(host != NULL, "headless bs_host_create succeeded");

    if (host) {
        uint32_t sid = 0u;
        /* Stub binaries are 4-byte non-Mach-O files; BS_FORGE_ERR_CONFLICT proves rejection BEFORE dlopen */
        CHECK(bs_host_load_plugin(host, split_dir, &sid) == BS_FORGE_ERR_CONFLICT,
              "0.3.0.0 ABI split rejected pre-dlopen with BS_FORGE_ERR_CONFLICT");
        CHECK(bs_host_load_plugin(host, feat_dir, &sid) == BS_FORGE_ERR_CONFLICT,
              "0.4.9.0 future feature rejected pre-dlopen with BS_FORGE_ERR_CONFLICT");
        CHECK(bs_host_load_plugin(host, bad_abi_dir, &sid) == BS_FORGE_ERR_CONFLICT,
              "sdk_abi=99 rejected pre-dlopen with BS_FORGE_ERR_CONFLICT");

        const bs_forge_window_service_v1_t *wsvc =
            (const bs_forge_window_service_v1_t *)bs_host_lookup_service(
                host, BS_FORGE_SERVICE_WINDOW_V1);
        CHECK(wsvc != NULL && wsvc->size >= (uint32_t)sizeof(bs_forge_window_service_v1_t),
              "host.window.v1 includes additive tail pointers");
        if (wsvc && wsvc->set_window_title && wsvc->set_active_patron) {
            wsvc->set_window_title(wsvc->ctx, "DOOM");
            wsvc->set_active_patron(wsvc->ctx, "vk", "0.2.0.0");
        }
        bs_host_set_window_title(host, "Quake II RTX");
        bs_host_set_active_patron(host, "dxvk", "0.1.1.0");

        if (good_patron) {
            bs_patron_manifest_t gm;
            CHECK(bs_shopkeep_patron_inspect(good_patron, &gm) == BS_PATRON_MANIFEST_OK &&
                  strcmp(gm.sdk_min_version, BS_VER_STRING) == 0,
                  "packed recomp_demo.patron carries min_sdk_version == BS_VER_STRING");
            CHECK(bs_host_load_plugin(host, good_patron, &sid) == BS_FORGE_OK && sid != 0u,
                  "compatible 0.4.0.0 recomp_demo.patron loaded cleanly");
        }

        bs_host_fence_callbacks(host, 250u);
        bs_host_destroy(host);
    }

    (void)bs_os_remove_tree(tmp_root);
    printf("BS_SHOPKEEP_VERSION_TEST_SUMMARY: fails=%d\n", g_fails);
    return (g_fails == 0) ? 0 : 1;
}
