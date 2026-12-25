/*
 * Blacksmith/window/tests/test_bs_gamepad.mm
 * Public-API tests for hardware GCController gamepad capture (bs_window) and
 * Forge BS_FORGE_EVENT_GAMEPAD + BS_FORGE_CONSUMED arbitration (bs_host).
 */
#import <AppKit/AppKit.h>

#include "bs_shopkeep_host.h"
#include "bs_window.h"
#include "bs_bellows_mem_ops.h"

#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct gp_test_subsys {
    int      swallow;
    uint32_t seen_count;
    uint32_t last_buttons;
    int16_t  last_lx;
} gp_test_subsys_t;

static int gp_modal_init(const bs_forge_services_v1_t *svc, void **out_ctx) {
    (void)svc;
    gp_test_subsys_t *s = (gp_test_subsys_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*s));
    if (!s) return BS_FORGE_ERR_NOMEM;
    s->swallow = 1;
    *out_ctx = s;
    return BS_FORGE_OK;
}
static void gp_modal_shutdown(void *ctx) { bs_mem_host_free(NULL, ctx); }
static int gp_modal_on_event(void *ctx, uint32_t kind, const void *body, uint32_t len) {
    gp_test_subsys_t *s = (gp_test_subsys_t *)ctx;
    if (kind != BS_FORGE_EVENT_GAMEPAD || !body || len < (uint32_t)sizeof(bs_gamepad_event_t)) {
        return BS_FORGE_OK;
    }
    const bs_gamepad_event_t *ev = (const bs_gamepad_event_t *)body;
    s->seen_count++;
    s->last_buttons = ev->state.buttons;
    s->last_lx      = ev->state.lx;
    return s->swallow ? BS_FORGE_CONSUMED : BS_FORGE_OK;
}
static void *gp_modal_query(void *ctx, const char *name) {
    return (name && __builtin_strcmp(name, "gp.modal.v1") == 0) ? ctx : NULL;
}

static int gp_game_init(const bs_forge_services_v1_t *svc, void **out_ctx) {
    (void)svc;
    gp_test_subsys_t *s = (gp_test_subsys_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*s));
    if (!s) return BS_FORGE_ERR_NOMEM;
    *out_ctx = s;
    return BS_FORGE_OK;
}
static void *gp_game_query(void *ctx, const char *name) {
    return (name && __builtin_strcmp(name, "gp.game.v1") == 0) ? ctx : NULL;
}

static const bs_forge_services_contract_v1_t kModalAbi = {
    (uint32_t)sizeof(bs_forge_services_contract_v1_t), BS_FORGE_ABI_VERSION, 0x6201u, "gp.modal.v1",
    gp_modal_init, gp_modal_shutdown, gp_modal_on_event, NULL, gp_modal_query, BS_FORGE_PRIO_OVERLAY,
    0u, "Gamepad Modal Test"
};
static const bs_forge_services_contract_v1_t kGameAbi = {
    (uint32_t)sizeof(bs_forge_services_contract_v1_t), BS_FORGE_ABI_VERSION, 0x6202u, "gp.game.v1",
    gp_game_init, gp_modal_shutdown, gp_modal_on_event, NULL, gp_game_query, BS_FORGE_PRIO_NORMAL,
    0u, "Gamepad Game Test"
};

int main(void) {
    int fails = 0;

    /* T1: Defensive bounds validation on NULL / invalid player index / NaN rumble */
    {
        bs_gamepad_state_t st;
        int r1 = bs_window_get_gamepad_state(NULL, 0u, &st);
        int r2 = bs_window_get_gamepad_state(NULL, BS_GAMEPAD_MAX_PLAYERS, &st);
        int r3 = bs_window_set_gamepad_rumble(NULL, 0u, 0.5f, 0.5f, 100u);
        bs_window_create_info_t wci;
        (void)bs_mem_zero(NULL, &wci, sizeof(wci));
        wci.width = 320u; wci.height = 240u; wci.title = "GamepadBoundsWin"; wci.disable_raw_mouse = 1u;
        bs_window_t *gw = bs_window_create(&wci);
        int r4 = gw ? bs_window_get_gamepad_state(gw, BS_GAMEPAD_MAX_PLAYERS, &st) : 0;
        int r5 = gw ? bs_window_set_gamepad_rumble(gw, 0u, __builtin_nanf(""), __builtin_nanf(""), 50u) : 0;
        int r6 = gw ? bs_window_get_gamepad_state(gw, 0u, &st) : -1;
        if (gw) bs_window_destroy(gw);
        if (!gw || r1 != BS_WINDOW_ERR_INVALID || r2 != BS_WINDOW_ERR_INVALID || r3 != BS_WINDOW_ERR_INVALID ||
            r4 != BS_WINDOW_ERR_INVALID || r5 != BS_WINDOW_ERR_INVALID || r6 != BS_WINDOW_OK) {
            fprintf(stderr, "[FAIL] T1_GAMEPAD_BOUNDS: r=(%d,%d,%d,%d,%d,%d)\n", r1, r2, r3, r4, r5, r6);
            fails++;
        } else {
            printf("[PASS] T1_GAMEPAD_BOUNDS: NULL, OOB, live window & NaN rumble rejected cleanly\n");
        }
    }

    /* T2: bs_host headless + "host.window.v1" gamepad methods + BS_FORGE_EVENT_GAMEPAD arbitration */
    {
        bs_host_create_info_t hci;
        (void)bs_mem_zero(NULL, &hci, sizeof(hci));
        hci.size        = (uint32_t)sizeof(hci);
        hci.abi_version = BS_HOST_ABI_VERSION;
        hci.window_mode = BS_HOST_WINDOW_HEADLESS;
        bs_host_t *host = bs_host_create(&hci);
        int ok = (host != NULL);
        ok = ok && (bs_host_register_contract(host, &kModalAbi) == BS_FORGE_OK);
        ok = ok && (bs_host_register_contract(host, &kGameAbi) == BS_FORGE_OK);

        gp_test_subsys_t *modal = (gp_test_subsys_t *)bs_host_lookup_service(host, "gp.modal.v1");
        gp_test_subsys_t *game  = (gp_test_subsys_t *)bs_host_lookup_service(host, "gp.game.v1");
        const bs_host_window_service_v1_t *ws =
            (const bs_host_window_service_v1_t *)bs_host_lookup_service(host, BS_HOST_SERVICE_WINDOW_V1);

        bs_gamepad_state_t hst;
        int ws_rc = (ws && ws->get_gamepad_state) ? ws->get_gamepad_state(ws->ctx, 0u, &hst) : 0;
        ok = ok && (modal && game && ws && ws->get_gamepad_state && ws->set_gamepad_rumble &&
                    ws_rc == BS_WINDOW_ERR_INVALID);

        bs_gamepad_event_t ev;
        (void)bs_mem_zero(NULL, &ev, sizeof(ev));
        ev.event_type         = BS_GAMEPAD_EVENT_STATE;
        ev.player_index       = 0u;
        ev.state.player_index = 0u;
        ev.state.connected    = 1u;
        ev.state.buttons      = BS_GAMEPAD_BTN_A | BS_GAMEPAD_BTN_START;
        ev.state.lx           = 16384;
        ev.state.seq          = 1u;

        /* Modal active -> swallows event; game receives 0 */
        int rc1 = bs_host_inject_gamepad(host, &ev);
        ok = ok && (rc1 == BS_FORGE_CONSUMED && modal->seen_count == 1u && game->seen_count == 0u &&
                    modal->last_buttons == (BS_GAMEPAD_BTN_A | BS_GAMEPAD_BTN_START) &&
                    modal->last_lx == 16384);

        /* Modal inactive -> passes through to game */
        modal->swallow = 0;
        ev.state.buttons = BS_GAMEPAD_BTN_B;
        ev.state.lx      = -12000;
        int rc2 = bs_host_inject_gamepad(host, &ev);
        ok = ok && (rc2 == BS_FORGE_OK && modal->seen_count == 2u && game->seen_count == 1u &&
                    game->last_buttons == BS_GAMEPAD_BTN_B && game->last_lx == -12000);

        if (!ok) {
            fprintf(stderr, "[FAIL] T2_GAMEPAD_FORGE_ARBITRATION: modal=%u game=%u\n",
                    modal ? modal->seen_count : 0u, game ? game->seen_count : 0u);
            fails++;
        } else {
            printf("[PASS] T2_GAMEPAD_FORGE_ARBITRATION: BS_FORGE_EVENT_GAMEPAD + BS_FORGE_CONSUMED verified\n");
        }
        bs_host_destroy(host);
    }

    /* T3: Real AppKit bs_host 3-mode BS_NIBBLER hotkey state machine (Ctrl+Cmd+H/L/P) */
    {
        @autoreleasepool {
            char tmp_dir[PATH_MAX];
            snprintf(tmp_dir, sizeof(tmp_dir), "/tmp/bs_nibbler_hk_%d", (int)getpid());
            (void)mkdir(tmp_dir, 0755);
            char saved_cwd[PATH_MAX] = {0};
            (void)getcwd(saved_cwd, sizeof(saved_cwd));
            (void)chdir(tmp_dir);
            const char *prev_logs_env = getenv("BLACKSMITH_LOGS_DIR");
            char saved_logs_env[PATH_MAX] = {0};
            if (prev_logs_env && prev_logs_env[0]) {
                snprintf(saved_logs_env, sizeof(saved_logs_env), "%s", prev_logs_env);
            }
            setenv("BLACKSMITH_LOGS_DIR", tmp_dir, 1);
            unsetenv("BS_NIBBLER_DIR");
            unsetenv("BS_CAPTURE_DIR");
            unsetenv("BLACKSMITH_HUD");
            unsetenv("BS_CORE_STRICT");

            uint32_t hk_seen_mask = 0u;
            auto on_hk = [](void *ctx, uint32_t hkid) {
                uint32_t *m = (uint32_t *)ctx;
                if (m && hkid < 32u) *m |= (1u << hkid);
            };
            bs_host_create_info_t hci;
            (void)bs_mem_zero(NULL, &hci, sizeof(hci));
            hci.size           = (uint32_t)sizeof(hci);
            hci.abi_version    = BS_HOST_ABI_VERSION;
            hci.width          = 320u;
            hci.height         = 200u;
            hci.window_mode    = BS_HOST_WINDOW_FULL;
            hci.window_title   = "BS_NIBBLER Hotkey State Machine Test";
            hci.on_hotkey      = on_hk;
            hci.event_user_ctx = &hk_seen_mask;

            bs_host_t *host = bs_host_create(&hci);
            bs_core_t *core = host ? bs_host_get_core(host) : NULL;
            NSWindow *nsw   = host ? [[NSApp windows] lastObject] : nil;
            NSView *view    = nsw ? [nsw contentView] : nil;

            auto send_hk = [&](unsigned short kc, NSString *ch) {
                NSEventModifierFlags fl = NSEventModifierFlagControl | NSEventModifierFlagCommand;
                NSEvent *kev = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                                location:NSMakePoint(10, 10)
                                           modifierFlags:fl
                                               timestamp:1.0
                                            windowNumber:nsw.windowNumber
                                                 context:nil
                                              characters:ch
                             charactersIgnoringModifiers:ch
                                               isARepeat:NO
                                                 keyCode:kc];
                [view keyDown:kev];
            };

            int ok = (host != NULL && core != NULL && nsw != nil && view != nil);
            uint32_t m0 = ok ? bs_core_get_nibbler_mode(core) : 99u;
            if (ok) send_hk(35u, @"p"); /* OFF + P -> no-op, stays OFF */
            uint32_t m_p0 = ok ? bs_core_get_nibbler_mode(core) : 99u;
            if (ok) send_hk(4u, @"h");  /* OFF + H -> PROFILE */
            uint32_t m_h1 = ok ? bs_core_get_nibbler_mode(core) : 99u;
            if (ok) send_hk(35u, @"p"); /* PROFILE + P -> moves HUD, stays PROFILE */
            uint32_t m_p1 = ok ? bs_core_get_nibbler_mode(core) : 99u;
            if (ok) send_hk(37u, @"l"); /* PROFILE + L -> OFF (either H or L turns off!) */
            uint32_t m_l1 = ok ? bs_core_get_nibbler_mode(core) : 99u;
            if (ok) send_hk(37u, @"l"); /* OFF + L -> CAPTURE (creates Blacksmith/Nibbler/Nibbler_*.nibble) */
            uint32_t m_l2 = ok ? bs_core_get_nibbler_mode(core) : 99u;
            if (ok) send_hk(4u, @"h");  /* CAPTURE + H -> OFF (either H or L turns off!) */
            uint32_t m_h2 = ok ? bs_core_get_nibbler_mode(core) : 99u;

            char logs_dir[PATH_MAX];
            snprintf(logs_dir, sizeof(logs_dir), "%s/Nibbler", tmp_dir);
            int found_log = 0;
            DIR *dp = opendir(logs_dir);
            if (dp) {
                for (struct dirent *de = readdir(dp); de; de = readdir(dp)) {
                    if (strncmp(de->d_name, "Nibbler_", 8) == 0 && strstr(de->d_name, ".nibble") != NULL) {
                        char fpath[PATH_MAX];
                        snprintf(fpath, sizeof(fpath), "%s/%s", logs_dir, de->d_name);
                        unsigned char sig[4] = { 0, 0, 0, 0 };
                        FILE *fp = fopen(fpath, "rb");
                        if (fp) {
                            if (fread(sig, 1u, 4u, fp) == 4u && sig[0] == 'P' && sig[1] == 'K' && sig[2] == 3u && sig[3] == 4u) {
                                found_log = 1;
                            }
                            fclose(fp);
                        }
                        unlink(fpath);
                    }
                }
                closedir(dp);
            }
            view = nil;
            nsw  = nil;
            if (host) bs_host_destroy(host);
            rmdir(logs_dir);
            rmdir(tmp_dir);
            if (saved_logs_env[0]) setenv("BLACKSMITH_LOGS_DIR", saved_logs_env, 1);
            else                   unsetenv("BLACKSMITH_LOGS_DIR");
            if (saved_cwd[0]) (void)chdir(saved_cwd);

            uint32_t want_hk = (1u << BS_WINDOW_HOTKEY_HUD_TOGGLE) |
                               (1u << BS_WINDOW_HOTKEY_HUD_CYCLE_POS) |
                               (1u << BS_WINDOW_HOTKEY_NIBBLER_CAPTURE);
            ok = ok && (m0 == BS_NIBBLER_OFF && m_p0 == BS_NIBBLER_OFF &&
                        m_h1 == BS_NIBBLER_PROFILE && m_p1 == BS_NIBBLER_PROFILE &&
                        m_l1 == BS_NIBBLER_OFF && m_l2 == BS_NIBBLER_CAPTURE &&
                        m_h2 == BS_NIBBLER_OFF && found_log == 1 &&
                        (hk_seen_mask & want_hk) == want_hk);
            if (!ok) {
                fprintf(stderr,
                        "[FAIL] T3_NIBBLER_HOST_HOTKEY_STATE_MACHINE: modes=(%u,%u,%u,%u,%u,%u,%u) log=%d hk=0x%x\n",
                        m0, m_p0, m_h1, m_p1, m_l1, m_l2, m_h2, found_log, hk_seen_mask);
                fails++;
            } else {
                printf("[PASS] T3_NIBBLER_HOST_HOTKEY_STATE_MACHINE: OFF->PROFILE->OFF->CAPTURE(log)->OFF + P guard verified\n");
            }
        }
    }

    printf("BS_GAMEPAD_SUMMARY: fails=%d\n", fails);
    return (fails == 0) ? 0 : 1;
}
