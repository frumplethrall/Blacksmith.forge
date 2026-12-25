/*
 * Blacksmith/shopkeep/runner/tests/test_bs_shopkeep_hotkeys.c
 * Unit & contract tests for bs_shopkeep_hotkeys (`hotkeys.conf`) and dynamic
 * Nibbler/HUD hotkey defaults, parsing, formatting, conflict checks, atomic
 * persistence, and host-level dynamic binding APIs.
 */
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"
#include "bs_shopkeep_host.h"
#include "bs_shopkeep_hotkeys.h"
#include "bs_shopkeep_patron_manifest.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, (msg)); \
        g_fail++; \
    } \
} while (0)

static void test_defaults_and_metadata(void) {
    bs_window_hotkey_table_t tbl;
    bs_shopkeep_hotkeys_defaults(&tbl);
    CHECK(tbl.size == (uint32_t)sizeof(tbl), "default table size");
    CHECK(tbl.bindings[0].keycode == 0x04u, "HUD toggle default H (0x04)");
    CHECK(tbl.bindings[0].modifiers == (BS_WINDOW_MOD_CTRL | BS_WINDOW_MOD_CMD), "HUD toggle mods");
    CHECK(tbl.bindings[1].keycode == 0x04u, "HUD reset default H (0x04)");
    CHECK(tbl.bindings[1].modifiers ==
              (BS_WINDOW_MOD_CTRL | BS_WINDOW_MOD_CMD | BS_WINDOW_MOD_SHIFT), "HUD reset mods");
    CHECK(tbl.bindings[2].keycode == 0x23u, "HUD cycle default P (0x23)");
    CHECK(tbl.bindings[3].keycode == 0x25u, "Nibbler capture default L (0x25)");
    CHECK(tbl.bindings[4].keycode == 0x28u, "Frame capture default K (0x28)");

    CHECK(strcmp(bs_shopkeep_hotkeys_action_key(BS_WINDOW_HOTKEY_HUD_TOGGLE), "hud_toggle") == 0,
          "action key hud_toggle");
    CHECK(strcmp(bs_shopkeep_hotkeys_action_key(BS_WINDOW_HOTKEY_NIBBLER_CAPTURE), "nibbler_capture") == 0,
          "action key nibbler_capture");
    CHECK(bs_shopkeep_hotkeys_action_key(0u) == NULL, "action key OOB 0");
    CHECK(bs_shopkeep_hotkeys_action_key(99u) == NULL, "action key OOB 99");
    CHECK(bs_shopkeep_hotkeys_action_label(BS_WINDOW_HOTKEY_FRAME_CAPTURE) != NULL, "action label valid");
}

static void test_parse_and_format_roundtrip(void) {
    bs_window_hotkey_bind_t b;
    char spec[64], disp[64];

    CHECK(bs_shopkeep_hotkeys_parse_spec("cmd + ctrl + shift + h", &b) == BS_HOTKEYS_OK, "parse mixed order");
    CHECK(b.keycode == 0x04u, "parsed H keycode");
    CHECK(b.modifiers == (BS_WINDOW_MOD_CTRL | BS_WINDOW_MOD_CMD | BS_WINDOW_MOD_SHIFT), "parsed mods");
    CHECK(bs_shopkeep_hotkeys_format_spec(&b, spec, sizeof(spec)) == BS_HOTKEYS_OK, "format spec");
    CHECK(strcmp(spec, "Ctrl+Shift+Cmd+H") == 0, "canonical spec format");
    CHECK(bs_shopkeep_hotkeys_format_display(&b, disp, sizeof(disp)) == BS_HOTKEYS_OK, "format display");
    CHECK(strstr(disp, "H") != NULL, "display contains H");

    CHECK(bs_shopkeep_hotkeys_parse_spec("F10", &b) == BS_HOTKEYS_OK, "parse bare F10");
    CHECK(b.keycode == 0x6Du && b.modifiers == BS_WINDOW_MOD_NONE, "F10 keycode & no mods");
    CHECK(bs_shopkeep_hotkeys_format_spec(&b, spec, sizeof(spec)) == BS_HOTKEYS_OK, "format F10");
    CHECK(strcmp(spec, "F10") == 0, "F10 roundtrip");

    CHECK(bs_shopkeep_hotkeys_parse_spec("Alt+F12", &b) == BS_HOTKEYS_OK, "parse Alt+F12");
    CHECK(b.keycode == 0x6Fu && b.modifiers == BS_WINDOW_MOD_OPT, "Opt+F12");
    CHECK(bs_shopkeep_hotkeys_format_spec(&b, spec, sizeof(spec)) == BS_HOTKEYS_OK, "format Opt+F12");
    CHECK(strcmp(spec, "Opt+F12") == 0, "Opt+F12 canonical");

    CHECK(bs_shopkeep_hotkeys_parse_spec("None", &b) == BS_HOTKEYS_OK, "parse None");
    CHECK(b.keycode == BS_WINDOW_KEYCODE_UNBOUND && b.modifiers == BS_WINDOW_MOD_NONE, "unbound sentinel");
    CHECK(bs_shopkeep_hotkeys_format_spec(&b, spec, sizeof(spec)) == BS_HOTKEYS_OK, "format unbound");
    CHECK(strcmp(spec, "None") == 0, "unbound spec None");
    CHECK(bs_shopkeep_hotkeys_format_display(&b, disp, sizeof(disp)) == BS_HOTKEYS_OK, "display unbound");
    CHECK(strcmp(disp, "Unbound") == 0, "unbound display");

    CHECK(bs_shopkeep_hotkeys_parse_spec("Cmd+Key0x5E", &b) == BS_HOTKEYS_OK, "parse hex fallback");
    CHECK(b.keycode == 0x5Eu && b.modifiers == BS_WINDOW_MOD_CMD, "hex fallback code");
    CHECK(bs_shopkeep_hotkeys_format_spec(&b, spec, sizeof(spec)) == BS_HOTKEYS_OK, "format hex fallback");
    CHECK(strcmp(spec, "Cmd+Key0x5E") == 0, "hex fallback roundtrip");

    CHECK(bs_shopkeep_hotkeys_parse_spec("Ctrl+Cmd", &b) == BS_HOTKEYS_ERR_INVALID, "reject mod-only");
    CHECK(bs_shopkeep_hotkeys_parse_spec("Cmd+F10+", &b) == BS_HOTKEYS_ERR_INVALID, "reject trailing plus");
    CHECK(bs_shopkeep_hotkeys_parse_spec("NotAKey", &b) == BS_HOTKEYS_ERR_INVALID, "reject unknown key");
    CHECK(bs_shopkeep_hotkeys_parse_spec("", &b) == BS_HOTKEYS_ERR_INVALID, "reject empty");
}

static void test_save_load_conflict_and_resolve(void) {
    char tmp_dir[256], conf_path[512];
    (void)snprintf(tmp_dir, sizeof(tmp_dir), "/tmp/bs_hk_test_%u", bs_os_pid());
    (void)bs_os_remove_tree(tmp_dir);
    (void)snprintf(conf_path, sizeof(conf_path), "%s/Config/hotkeys.conf", tmp_dir);

    bs_window_hotkey_table_t tbl;
    bs_shopkeep_hotkeys_defaults(&tbl);
    tbl.bindings[0].keycode   = 0x6Du; /* F10 */
    tbl.bindings[0].modifiers = BS_WINDOW_MOD_NONE;
    tbl.bindings[3].keycode   = 0x65u; /* F9 */
    tbl.bindings[3].modifiers = BS_WINDOW_MOD_OPT;
    tbl.bindings[4].keycode   = BS_WINDOW_KEYCODE_UNBOUND;
    tbl.bindings[4].modifiers = BS_WINDOW_MOD_NONE;

    CHECK(bs_shopkeep_hotkeys_save_file(conf_path, &tbl) == BS_HOTKEYS_OK, "atomic save hotkeys.conf");

    /* Verify conflict check refuses duplicate non-unbound bindings */
    bs_window_hotkey_table_t dup = tbl;
    dup.bindings[2] = dup.bindings[0];
    CHECK(bs_shopkeep_hotkeys_save_file(conf_path, &dup) == BS_HOTKEYS_ERR_CONFLICT,
          "reject duplicate binding");

    /* Verify two unbound actions do NOT trigger conflict */
    bs_window_hotkey_table_t two_unb = tbl;
    two_unb.bindings[2].keycode   = BS_WINDOW_KEYCODE_UNBOUND;
    two_unb.bindings[2].modifiers = BS_WINDOW_MOD_NONE;
    CHECK(bs_shopkeep_hotkeys_save_file(conf_path, &two_unb) == BS_HOTKEYS_OK,
          "allow multiple unbound actions");

    /* Reload and verify every field */
    bs_window_hotkey_table_t loaded;
    CHECK(bs_shopkeep_hotkeys_load_file(conf_path, &loaded) == BS_HOTKEYS_OK, "load saved hotkeys.conf");
    CHECK(loaded.bindings[0].keycode == 0x6Du && loaded.bindings[0].modifiers == BS_WINDOW_MOD_NONE,
          "loaded HUD toggle F10");
    CHECK(loaded.bindings[2].keycode == BS_WINDOW_KEYCODE_UNBOUND, "loaded cycle pos unbound");
    CHECK(loaded.bindings[3].keycode == 0x65u && loaded.bindings[3].modifiers == BS_WINDOW_MOD_OPT,
          "loaded nibbler capture Opt+F9");
    CHECK(loaded.bindings[4].keycode == BS_WINDOW_KEYCODE_UNBOUND, "loaded frame capture unbound");

    /* Verify resolve_path picks <app_data_dir>/Config/hotkeys.conf */
    (void)bs_os_unsetenv("BLACKSMITH_HOTKEYS_CONF");
    char resolved[512];
    CHECK(bs_shopkeep_hotkeys_resolve_path(tmp_dir, resolved, sizeof(resolved)) == BS_HOTKEYS_OK,
          "resolve_path app_data_dir");
    CHECK(strcmp(resolved, conf_path) == 0, "resolved matches saved conf_path");
    char tiny[4];
    CHECK(bs_shopkeep_hotkeys_resolve_path(tmp_dir, tiny, sizeof(tiny)) == BS_HOTKEYS_ERR_INVALID,
          "resolve_path rejects undersized buffer");
    CHECK(bs_shopkeep_hotkeys_default_save_path(tmp_dir, tiny, sizeof(tiny)) == BS_HOTKEYS_ERR_INVALID,
          "default_save_path rejects undersized buffer");

    /* Verify headless bs_host hotkey APIs accept table & file without crashing */
    bs_host_create_info_t hci;
    (void)bs_mem_zero(NULL, &hci, sizeof(hci));
    hci.size        = (uint32_t)sizeof(hci);
    hci.abi_version = BS_HOST_ABI_VERSION;
    hci.window_mode = BS_HOST_WINDOW_HEADLESS;
    bs_host_t *host = bs_host_create(&hci);
    CHECK(host != NULL, "create headless host");
    if (host) {
        CHECK(bs_host_load_hotkeys_file(host, conf_path) == BS_FORGE_OK, "host load hotkeys file");
        CHECK(bs_host_set_hotkeys(host, &tbl) == BS_FORGE_OK, "host set hotkeys table");
        CHECK(bs_host_set_hotkeys(host, NULL) == BS_FORGE_OK, "host reset hotkeys defaults");
        bs_host_shutdown_non_appkit(host);
        bs_host_destroy(host);
    }

    (void)bs_os_remove_tree(tmp_dir);
}

static void test_patron_manifest_and_combined_hotkeys(void) {
    char tmp_dir[256], res_dir[320], man_path[384], conf_path[320];
    (void)snprintf(tmp_dir, sizeof(tmp_dir), "/tmp/bs_patron_hk_test_%u", (unsigned)bs_os_pid());
    (void)snprintf(res_dir, sizeof(res_dir), "%s/demo.patron/Contents/Resources", tmp_dir);
    (void)snprintf(man_path, sizeof(man_path), "%s/manifest.conf", res_dir);
    (void)snprintf(conf_path, sizeof(conf_path), "%s/hotkeys.conf", tmp_dir);
    (void)bs_os_remove_tree(tmp_dir);
    CHECK(bs_os_mkdir_p(res_dir) == 0, "mkdir synthetic patron bundle");

    static const char kManifest[] =
        "schema = 1\nstem = demo\ntitle = Demo Patron\n"
        "hotkey = toggle_panel | Toggle Panel | Ctrl+Opt+M\n"
        "hotkey = play_pause | Play / Pause | Ctrl+Opt+Space\n"
        "hotkey = mute_alt | Mute | None\n"
        "hotkey = ../bad | Bad Action | Ctrl+Opt+A\n"
        "hotkey = bad_spec | Bad Spec | BogusKey\n"
        "hotkey = toggle_panel | Toggle Demo Panel | Ctrl+Opt+N\n";
    CHECK(bs_os_write_file_atomic(man_path, kManifest, sizeof(kManifest) - 1u) == 0, "write manifest");

    char bundle_dir[320];
    (void)snprintf(bundle_dir, sizeof(bundle_dir), "%s/demo.patron", tmp_dir);
    bs_patron_hotkey_spec_t spec;
    CHECK(bs_shopkeep_patron_inspect_hotkeys(bundle_dir, &spec) == BS_PATRON_MANIFEST_OK,
          "inspect patron hotkeys");
    CHECK(spec.count == 3u, "valid+dedup patron hotkey count == 3");
    CHECK(strcmp(spec.items[0].action_id, "toggle_panel") == 0 &&
          strcmp(spec.items[0].label, "Toggle Demo Panel") == 0 &&
          spec.items[0].default_bind.keycode == 0x2Du, "dedup updated toggle_panel to Ctrl+Opt+N");
    CHECK(strcmp(spec.items[1].action_id, "play_pause") == 0 &&
          spec.items[1].default_bind.keycode == 0x31u, "play_pause Ctrl+Opt+Space");
    CHECK(spec.items[2].default_bind.keycode == BS_WINDOW_KEYCODE_UNBOUND, "mute_alt None");

    bs_window_hotkey_table_t core;
    bs_shopkeep_hotkeys_defaults(&core);
    bs_window_patron_hotkey_table_t pat;
    bs_shopkeep_hotkeys_patron_table_init(&pat);
    pat.count = 2u;
    (void)snprintf(pat.entries[0].patron_stem, sizeof(pat.entries[0].patron_stem), "demo");
    (void)snprintf(pat.entries[0].action_id, sizeof(pat.entries[0].action_id), "toggle_panel");
    pat.entries[0].bind = spec.items[0].default_bind;
    (void)snprintf(pat.entries[1].patron_stem, sizeof(pat.entries[1].patron_stem), "demo");
    (void)snprintf(pat.entries[1].action_id, sizeof(pat.entries[1].action_id), "play_pause");
    pat.entries[1].bind = spec.items[1].default_bind;
    CHECK(bs_shopkeep_hotkeys_check_conflicts(&core, &pat) == BS_HOTKEYS_OK, "no conflict");

    /* Core-vs-Patron conflict must fail */
    bs_window_patron_hotkey_table_t bad = pat;
    bad.entries[0].bind = core.bindings[0];
    CHECK(bs_shopkeep_hotkeys_save_all_file(conf_path, &core, &bad) == BS_HOTKEYS_ERR_CONFLICT,
          "reject core-vs-patron conflict");

    /* Patron-vs-Patron conflict must fail */
    bad = pat;
    bad.entries[1].bind = bad.entries[0].bind;
    CHECK(bs_shopkeep_hotkeys_check_conflicts(&core, &bad) == BS_HOTKEYS_ERR_CONFLICT,
          "reject patron-vs-patron conflict");

    /* Save combined, then update core via legacy save_file and verify Patron lines survive */
    CHECK(bs_shopkeep_hotkeys_save_all_file(conf_path, &core, &pat) == BS_HOTKEYS_OK,
          "save combined hotkeys");
    core.bindings[0].keycode = 0x6Du; /* F10 */
    core.bindings[0].modifiers = BS_WINDOW_MOD_NONE;
    CHECK(bs_shopkeep_hotkeys_save_file(conf_path, &core) == BS_HOTKEYS_OK,
          "legacy save_file succeeds");

    bs_window_patron_hotkey_table_t loaded_pat;
    CHECK(bs_shopkeep_hotkeys_load_patron_file(conf_path, &loaded_pat) == BS_HOTKEYS_OK,
          "load preserved patron overrides");
    CHECK(loaded_pat.count == 2u && loaded_pat.entries[0].bind.keycode == 0x2Du &&
          loaded_pat.entries[1].bind.keycode == 0x31u, "legacy save_file preserved patron lines");

    /* Merge overrides onto defaults */
    bs_window_patron_hotkey_table_t base = pat;
    base.entries[0].bind.keycode = BS_WINDOW_KEYCODE_UNBOUND;
    bs_shopkeep_hotkeys_merge_patron_overrides(&base, &loaded_pat);
    CHECK(base.entries[0].bind.keycode == 0x2Du, "merge restored override binding");
    (void)bs_os_remove_tree(tmp_dir);
}

int main(void) {
    test_defaults_and_metadata();
    test_parse_and_format_roundtrip();
    test_save_load_conflict_and_resolve();
    test_patron_manifest_and_combined_hotkeys();
    if (g_fail != 0) {
        fprintf(stderr, "test_bs_shopkeep_hotkeys: %d failures\n", g_fail);
        return 1;
    }
    printf("test_bs_shopkeep_hotkeys: ALL PASS\n");
    return 0;
}
