/*
 * Blacksmith/shopkeep/runner/src/bs_shopkeep_hotkeys.c
 * Pure-C23 single-owner `hotkeys.conf` parser, serializer, and key formatter.
 *
 * ZERO mutable globals (Gate A6a), ZERO raw libc file/mem primitives (Gate A21),
 * ZERO Forge/Core/AppKit/OS dependencies outside Bellows (Gate A27).
 * Virtual keycodes verified directly against macOS SDK HIToolbox/Events.h.
 */
#include "bs_shopkeep_hotkeys.h"
#include "bs_shopkeep_config.h"

#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define BS_HOTKEYS_FILE_MAX 16384u
#define BS_HOTKEYS_MOD_MASK \
    ((uint16_t)(BS_WINDOW_MOD_CMD | BS_WINDOW_MOD_CTRL | BS_WINDOW_MOD_OPT | BS_WINDOW_MOD_SHIFT))

typedef struct hk_action_spec {
    uint32_t    id;
    const char *key;
    const char *label;
    uint16_t    def_keycode;
    uint16_t    def_mods;
} hk_action_spec_t;

typedef struct hk_mod_spec {
    const char *name;
    const char *glyph;
    uint16_t    bit;
} hk_mod_spec_t;

typedef struct hk_key_spec {
    uint16_t    keycode;
    const char *name;
    const char *display;
} hk_key_spec_t;

static const hk_action_spec_t kActionSpecs[BS_WINDOW_HOTKEY_COUNT] = {
    { BS_WINDOW_HOTKEY_HUD_TOGGLE,      "hud_toggle",      "Toggle Profiler HUD",
      0x04u, (uint16_t)(BS_WINDOW_MOD_CTRL | BS_WINDOW_MOD_CMD) },
    { BS_WINDOW_HOTKEY_HUD_RESET,       "hud_reset",       "Reset Profiler HUD Stats",
      0x04u, (uint16_t)(BS_WINDOW_MOD_CTRL | BS_WINDOW_MOD_CMD | BS_WINDOW_MOD_SHIFT) },
    { BS_WINDOW_HOTKEY_HUD_CYCLE_POS,   "hud_cycle_pos",   "Cycle Profiler HUD Corner",
      0x23u, (uint16_t)(BS_WINDOW_MOD_CTRL | BS_WINDOW_MOD_CMD) },
    { BS_WINDOW_HOTKEY_NIBBLER_CAPTURE, "nibbler_capture", "Toggle Nibbler Capture",
      0x25u, (uint16_t)(BS_WINDOW_MOD_CTRL | BS_WINDOW_MOD_CMD) },
    { BS_WINDOW_HOTKEY_FRAME_CAPTURE,   "frame_capture",   "Capture Live Frame",
      0x28u, (uint16_t)(BS_WINDOW_MOD_CTRL | BS_WINDOW_MOD_CMD) },
};

static const hk_mod_spec_t kModCanonical[4] = {
    { "Ctrl",  "\xE2\x8C\x83", BS_WINDOW_MOD_CTRL  },
    { "Opt",   "\xE2\x8C\xA5", BS_WINDOW_MOD_OPT   },
    { "Shift", "\xE2\x87\xA7", BS_WINDOW_MOD_SHIFT },
    { "Cmd",   "\xE2\x8C\x98", BS_WINDOW_MOD_CMD   },
};

static const hk_mod_spec_t kModAliases[] = {
    { "ctrl",    "", BS_WINDOW_MOD_CTRL  },
    { "control", "", BS_WINDOW_MOD_CTRL  },
    { "cmd",     "", BS_WINDOW_MOD_CMD   },
    { "command", "", BS_WINDOW_MOD_CMD   },
    { "super",   "", BS_WINDOW_MOD_CMD   },
    { "opt",     "", BS_WINDOW_MOD_OPT   },
    { "option",  "", BS_WINDOW_MOD_OPT   },
    { "alt",     "", BS_WINDOW_MOD_OPT   },
    { "shift",   "", BS_WINDOW_MOD_SHIFT },
};

static const hk_key_spec_t kKeyTable[] = {
    { 0x00u, "A", "A" }, { 0x0Bu, "B", "B" }, { 0x08u, "C", "C" }, { 0x02u, "D", "D" },
    { 0x0Eu, "E", "E" }, { 0x03u, "F", "F" }, { 0x05u, "G", "G" }, { 0x04u, "H", "H" },
    { 0x22u, "I", "I" }, { 0x26u, "J", "J" }, { 0x28u, "K", "K" }, { 0x25u, "L", "L" },
    { 0x2Eu, "M", "M" }, { 0x2Du, "N", "N" }, { 0x1Fu, "O", "O" }, { 0x23u, "P", "P" },
    { 0x0Cu, "Q", "Q" }, { 0x0Fu, "R", "R" }, { 0x01u, "S", "S" }, { 0x11u, "T", "T" },
    { 0x20u, "U", "U" }, { 0x09u, "V", "V" }, { 0x0Du, "W", "W" }, { 0x07u, "X", "X" },
    { 0x10u, "Y", "Y" }, { 0x06u, "Z", "Z" },
    { 0x1Du, "0", "0" }, { 0x12u, "1", "1" }, { 0x13u, "2", "2" }, { 0x14u, "3", "3" },
    { 0x15u, "4", "4" }, { 0x17u, "5", "5" }, { 0x16u, "6", "6" }, { 0x1Au, "7", "7" },
    { 0x1Cu, "8", "8" }, { 0x19u, "9", "9" },
    { 0x7Au, "F1",  "F1"  }, { 0x78u, "F2",  "F2"  }, { 0x63u, "F3",  "F3"  },
    { 0x76u, "F4",  "F4"  }, { 0x60u, "F5",  "F5"  }, { 0x61u, "F6",  "F6"  },
    { 0x62u, "F7",  "F7"  }, { 0x64u, "F8",  "F8"  }, { 0x65u, "F9",  "F9"  },
    { 0x6Du, "F10", "F10" }, { 0x67u, "F11", "F11" }, { 0x6Fu, "F12", "F12" },
    { 0x69u, "F13", "F13" }, { 0x6Bu, "F14", "F14" }, { 0x71u, "F15", "F15" },
    { 0x6Au, "F16", "F16" }, { 0x40u, "F17", "F17" }, { 0x4Fu, "F18", "F18" },
    { 0x50u, "F19", "F19" }, { 0x5Au, "F20", "F20" },
    { 0x31u, "Space",     "Space" }, { 0x30u, "Tab",       "Tab" },
    { 0x24u, "Return",    "Return" }, { 0x35u, "Escape",   "Esc" },
    { 0x33u, "Delete",    "Del" }, { 0x75u, "FwdDelete",   "FwdDel" },
    { 0x1Bu, "Minus",     "-" }, { 0x18u, "Equal",         "=" },
    { 0x21u, "LBracket",  "[" }, { 0x1Eu, "RBracket",      "]" },
    { 0x2Au, "Backslash", "\\" }, { 0x29u, "Semicolon",    ";" },
    { 0x27u, "Quote",     "'" }, { 0x2Bu, "Comma",         "," },
    { 0x2Fu, "Period",    "." }, { 0x2Cu, "Slash",         "/" },
    { 0x32u, "Grave",     "`" },
    { 0x73u, "Home",      "Home" }, { 0x77u, "End",        "End" },
    { 0x74u, "PageUp",    "PgUp" }, { 0x79u, "PageDown",   "PgDn" },
    { 0x7Bu, "Left",      "Left" }, { 0x7Cu, "Right",      "Right" },
    { 0x7Eu, "Up",        "Up" }, { 0x7Du, "Down",         "Down" },
    { 0x52u, "KP0", "KP0" }, { 0x53u, "KP1", "KP1" }, { 0x54u, "KP2", "KP2" },
    { 0x55u, "KP3", "KP3" }, { 0x56u, "KP4", "KP4" }, { 0x57u, "KP5", "KP5" },
    { 0x58u, "KP6", "KP6" }, { 0x59u, "KP7", "KP7" }, { 0x5Bu, "KP8", "KP8" },
    { 0x5Cu, "KP9", "KP9" }, { 0x41u, "KPDecimal", "KP." },
    { 0x43u, "KPMultiply", "KP*" }, { 0x45u, "KPPlus", "KP+" },
    { 0x4Eu, "KPMinus", "KP-" }, { 0x4Bu, "KPDivide", "KP/" },
    { 0x4Cu, "KPEnter", "KPEnter" }, { 0x51u, "KPEquals", "KP=" },
};

static char hk_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int hk_is_space(char c) {
    return (c == ' ' || c == '\t' || c == '\r' || c == '\n') ? 1 : 0;
}

static int hk_ieq_n(const char *a, size_t alen, const char *b) {
    size_t blen = strlen(b);
    if (alen != blen) return 0;
    for (size_t i = 0u; i < alen; i++) {
        if (hk_lower(a[i]) != hk_lower(b[i])) return 0;
    }
    return 1;
}

static void hk_copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    if (n > 0u) (void)bs_mem_copy(NULL, dst, cap, src, n);
    dst[n] = '\0';
}

static int hk_append_str(char *dst, size_t cap, size_t *pos, const char *src) {
    size_t slen = strlen(src);
    if (*pos + slen >= cap) return -1;
    if (slen > 0u) (void)bs_mem_copy(NULL, dst + *pos, cap - *pos, src, slen);
    *pos += slen;
    dst[*pos] = '\0';
    return 0;
}

static int hk_parse_hex_keycode(const char *tok, size_t len, uint16_t *out_kc) {
    if (len < 6u || !hk_ieq_n(tok, 5u, "key0x")) return 0;
    uint32_t val = 0u;
    for (size_t i = 5u; i < len; i++) {
        char c = hk_lower(tok[i]);
        uint32_t d = 0u;
        if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') d = 10u + (uint32_t)(c - 'a');
        else return 0;
        val = (val << 4) | d;
        if (val > 0x00FFu) return 0;
    }
    *out_kc = (uint16_t)val;
    return 1;
}

static const hk_key_spec_t *hk_find_key_by_code(uint16_t kc) {
    size_t n = sizeof(kKeyTable) / sizeof(kKeyTable[0]);
    for (size_t i = 0u; i < n; i++) {
        if (kKeyTable[i].keycode == kc) return &kKeyTable[i];
    }
    return NULL;
}

static int hk_find_key_by_name(const char *tok, size_t len, uint16_t *out_kc) {
    size_t n = sizeof(kKeyTable) / sizeof(kKeyTable[0]);
    for (size_t i = 0u; i < n; i++) {
        if (hk_ieq_n(tok, len, kKeyTable[i].name)) {
            *out_kc = kKeyTable[i].keycode;
            return 1;
        }
    }
    return hk_parse_hex_keycode(tok, len, out_kc);
}

static uint16_t hk_find_mod(const char *tok, size_t len) {
    size_t n = sizeof(kModAliases) / sizeof(kModAliases[0]);
    for (size_t i = 0u; i < n; i++) {
        if (hk_ieq_n(tok, len, kModAliases[i].name)) return kModAliases[i].bit;
    }
    return 0u;
}

void bs_shopkeep_hotkeys_defaults(bs_window_hotkey_table_t *out) {
    if (!out) return;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    out->size = (uint32_t)sizeof(*out);
    for (uint32_t i = 0u; i < BS_WINDOW_HOTKEY_COUNT; i++) {
        out->bindings[i].keycode   = kActionSpecs[i].def_keycode;
        out->bindings[i].modifiers = kActionSpecs[i].def_mods;
    }
}

const char *bs_shopkeep_hotkeys_action_key(uint32_t hotkey_id) {
    if (hotkey_id < 1u || hotkey_id > BS_WINDOW_HOTKEY_COUNT) return NULL;
    return kActionSpecs[hotkey_id - 1u].key;
}

const char *bs_shopkeep_hotkeys_action_label(uint32_t hotkey_id) {
    if (hotkey_id < 1u || hotkey_id > BS_WINDOW_HOTKEY_COUNT) return NULL;
    return kActionSpecs[hotkey_id - 1u].label;
}

int bs_shopkeep_hotkeys_default_save_path(const char *app_data_dir,
                                          char *out_path, size_t cap) {
    if (!out_path || cap == 0u) return BS_HOTKEYS_ERR_INVALID;
    out_path[0] = '\0';
    const char *env_p = bs_os_getenv("BLACKSMITH_HOTKEYS_CONF");
    if (env_p && env_p[0]) {
        if (strlen(env_p) >= cap) return BS_HOTKEYS_ERR_INVALID;
        hk_copy_str(out_path, cap, env_p);
        return BS_HOTKEYS_OK;
    }
    if (app_data_dir && app_data_dir[0]) {
        int n = snprintf(out_path, cap, "%s/Config/hotkeys.conf", app_data_dir);
        return (n > 0 && (size_t)n < cap) ? BS_HOTKEYS_OK : BS_HOTKEYS_ERR_INVALID;
    }
    bs_config_paths_t cfg;
    if (bs_shopkeep_config_resolve(NULL, &cfg) == BS_CONFIG_OK) {
        int n = snprintf(out_path, cap, "%s/hotkeys.conf",
                         bs_shopkeep_config_get_dir(&cfg, BS_CONFIG_DIR_CONFIG));
        return (n > 0 && (size_t)n < cap) ? BS_HOTKEYS_OK : BS_HOTKEYS_ERR_INVALID;
    }
    return BS_HOTKEYS_ERR_NOENT;
}

int bs_shopkeep_hotkeys_resolve_path(const char *app_data_dir,
                                     char *out_path, size_t cap) {
    if (!out_path || cap == 0u) return BS_HOTKEYS_ERR_INVALID;
    out_path[0] = '\0';

    char cands[3][512];
    (void)bs_mem_zero(NULL, cands, sizeof(cands));
    const char *env_p = bs_os_getenv("BLACKSMITH_HOTKEYS_CONF");
    if (env_p && env_p[0]) hk_copy_str(cands[0], sizeof(cands[0]), env_p);
    if (app_data_dir && app_data_dir[0]) {
        (void)snprintf(cands[1], sizeof(cands[1]), "%s/Config/hotkeys.conf", app_data_dir);
    }
    bs_config_paths_t cfg;
    if (bs_shopkeep_config_resolve(NULL, &cfg) == BS_CONFIG_OK) {
        (void)snprintf(cands[2], sizeof(cands[2]), "%s/hotkeys.conf",
                       bs_shopkeep_config_get_dir(&cfg, BS_CONFIG_DIR_CONFIG));
    }

    for (size_t i = 0u; i < 3u; i++) {
        bs_os_stat_t st;
        if (cands[i][0] && bs_os_stat(cands[i], &st) == 0 && !st.is_dir) {
            if (strlen(cands[i]) >= cap) return BS_HOTKEYS_ERR_INVALID;
            hk_copy_str(out_path, cap, cands[i]);
            return BS_HOTKEYS_OK;
        }
    }
    return BS_HOTKEYS_ERR_NOENT;
}

int bs_shopkeep_hotkeys_parse_spec(const char *spec, bs_window_hotkey_bind_t *out) {
    if (!spec || !out) return BS_HOTKEYS_ERR_INVALID;
    const char *s = spec;
    size_t len = strlen(s);
    while (len > 0u && hk_is_space(*s)) { s++; len--; }
    while (len > 0u && hk_is_space(s[len - 1u])) len--;
    if (len == 0u) return BS_HOTKEYS_ERR_INVALID;

    if (hk_ieq_n(s, len, "none") || hk_ieq_n(s, len, "unbound") || hk_ieq_n(s, len, "off")) {
        out->keycode   = BS_WINDOW_KEYCODE_UNBOUND;
        out->modifiers = BS_WINDOW_MOD_NONE;
        return BS_HOTKEYS_OK;
    }
    if (s[len - 1u] == '+') return BS_HOTKEYS_ERR_INVALID;

    uint16_t mods = 0u;
    uint16_t kc   = BS_WINDOW_KEYCODE_UNBOUND;
    int have_key  = 0;
    size_t pos    = 0u;
    while (pos < len) {
        size_t start = pos;
        while (pos < len && s[pos] != '+') pos++;
        size_t a = start, b = pos;
        while (a < b && hk_is_space(s[a])) a++;
        while (b > a && hk_is_space(s[b - 1u])) b--;
        size_t tlen = b - a;
        if (tlen == 0u) return BS_HOTKEYS_ERR_INVALID;

        uint16_t mbit = hk_find_mod(s + a, tlen);
        if (mbit != 0u) {
            mods |= mbit;
        } else {
            if (have_key || !hk_find_key_by_name(s + a, tlen, &kc)) return BS_HOTKEYS_ERR_INVALID;
            have_key = 1;
        }
        if (pos < len && s[pos] == '+') pos++;
    }
    if (!have_key) return BS_HOTKEYS_ERR_INVALID;
    out->keycode   = kc;
    out->modifiers = (uint16_t)(mods & BS_HOTKEYS_MOD_MASK);
    return BS_HOTKEYS_OK;
}

static int hk_format_impl(const bs_window_hotkey_bind_t *bind, int use_glyphs,
                          char *out, size_t cap) {
    if (!bind || !out || cap == 0u) return BS_HOTKEYS_ERR_INVALID;
    out[0] = '\0';
    if (bind->keycode == BS_WINDOW_KEYCODE_UNBOUND) {
        hk_copy_str(out, cap, use_glyphs ? "Unbound" : "None");
        return BS_HOTKEYS_OK;
    }
    size_t pos = 0u;
    uint16_t mods = (uint16_t)(bind->modifiers & BS_HOTKEYS_MOD_MASK);
    for (size_t i = 0u; i < 4u; i++) {
        if ((mods & kModCanonical[i].bit) == 0u) continue;
        if (!use_glyphs && pos > 0u && hk_append_str(out, cap, &pos, "+") != 0) {
            return BS_HOTKEYS_ERR_INVALID;
        }
        const char *part = use_glyphs ? kModCanonical[i].glyph : kModCanonical[i].name;
        if (hk_append_str(out, cap, &pos, part) != 0) return BS_HOTKEYS_ERR_INVALID;
    }
    if (!use_glyphs && pos > 0u && hk_append_str(out, cap, &pos, "+") != 0) {
        return BS_HOTKEYS_ERR_INVALID;
    }
    const hk_key_spec_t *ks = hk_find_key_by_code(bind->keycode);
    char fallback[16];
    const char *kname = NULL;
    if (ks) {
        kname = use_glyphs ? ks->display : ks->name;
    } else {
        (void)snprintf(fallback, sizeof(fallback), "Key0x%02X", (unsigned)bind->keycode);
        kname = fallback;
    }
    return (hk_append_str(out, cap, &pos, kname) == 0) ? BS_HOTKEYS_OK : BS_HOTKEYS_ERR_INVALID;
}

int bs_shopkeep_hotkeys_format_spec(const bs_window_hotkey_bind_t *bind,
                                    char *out, size_t cap) {
    return hk_format_impl(bind, 0, out, cap);
}

int bs_shopkeep_hotkeys_format_display(const bs_window_hotkey_bind_t *bind,
                                       char *out, size_t cap) {
    return hk_format_impl(bind, 1, out, cap);
}

static void hk_parse_line(const char *line, size_t llen, bs_window_hotkey_table_t *out) {
    for (size_t i = 0u; i < llen; i++) {
        if (line[i] == '#') { llen = i; break; }
    }
    while (llen > 0u && hk_is_space(*line)) { line++; llen--; }
    while (llen > 0u && hk_is_space(line[llen - 1u])) llen--;
    if (llen == 0u) return;

    static const char kEq = '=';
    const char *eq = (const char *)bs_mem_find(line, (uint64_t)llen, &kEq, 1u);
    if (!eq) return;

    size_t klen = (size_t)(eq - line);
    while (klen > 0u && hk_is_space(line[klen - 1u])) klen--;
    const char *val = eq + 1;
    size_t vlen = (size_t)((line + llen) - val);
    char vbuf[128];
    if (vlen >= sizeof(vbuf)) vlen = sizeof(vbuf) - 1u;
    if (vlen > 0u) (void)bs_mem_copy(NULL, vbuf, sizeof(vbuf), val, vlen);
    vbuf[vlen] = '\0';

    for (uint32_t i = 0u; i < BS_WINDOW_HOTKEY_COUNT; i++) {
        if (hk_ieq_n(line, klen, kActionSpecs[i].key)) {
            bs_window_hotkey_bind_t parsed;
            if (bs_shopkeep_hotkeys_parse_spec(vbuf, &parsed) == BS_HOTKEYS_OK) {
                out->bindings[i] = parsed;
            }
            return;
        }
    }
}

int bs_shopkeep_hotkeys_load_file(const char *conf_path, bs_window_hotkey_table_t *out) {
    if (!out) return BS_HOTKEYS_ERR_INVALID;
    bs_shopkeep_hotkeys_defaults(out);
    if (!conf_path || !conf_path[0]) return BS_HOTKEYS_ERR_NOENT;

    size_t len = 0u;
    char *buf = (char *)bs_os_read_file_alloc(NULL, conf_path, BS_HOTKEYS_FILE_MAX, &len);
    if (!buf) return BS_HOTKEYS_ERR_NOENT;

    size_t pos = 0u;
    while (pos < len) {
        size_t start = pos;
        while (pos < len && buf[pos] != '\n') pos++;
        hk_parse_line(buf + start, pos - start, out);
        if (pos < len && buf[pos] == '\n') pos++;
    }
    bs_mem_host_free(NULL, buf);
    return BS_HOTKEYS_OK;
}

void bs_shopkeep_hotkeys_patron_table_init(bs_window_patron_hotkey_table_t *out) {
    if (!out) return;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    out->size = (uint32_t)sizeof(*out);
}

static int hk_copy_lower_ident(const char *src, size_t len, int allow_dash,
                               char *dst, size_t cap) {
    if (!src || len == 0u || len >= cap) return 0;
    for (size_t i = 0u; i < len; i++) {
        char c = hk_lower(src[i]);
        int ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
                 (allow_dash && c == '-');
        if (!ok) return 0;
        dst[i] = c;
    }
    dst[len] = '\0';
    return 1;
}

static void hk_upsert_patron_entry(bs_window_patron_hotkey_table_t *out,
                                   const char *stem, const char *action_id,
                                   const bs_window_hotkey_bind_t *bind) {
    for (uint32_t i = 0u; i < out->count; i++) {
        if (strcmp(out->entries[i].patron_stem, stem) == 0 &&
            strcmp(out->entries[i].action_id, action_id) == 0) {
            out->entries[i].bind = *bind;
            return;
        }
    }
    if (out->count >= BS_PATRON_HOTKEY_TABLE_MAX) return;
    bs_patron_hotkey_entry_t *e = &out->entries[out->count++];
    hk_copy_str(e->patron_stem, sizeof(e->patron_stem), stem);
    hk_copy_str(e->action_id, sizeof(e->action_id), action_id);
    e->bind = *bind;
}

static void hk_parse_patron_line(const char *line, size_t llen,
                                 bs_window_patron_hotkey_table_t *out) {
    for (size_t i = 0u; i < llen; i++) {
        if (line[i] == '#') { llen = i; break; }
    }
    while (llen > 0u && hk_is_space(*line)) { line++; llen--; }
    while (llen > 0u && hk_is_space(line[llen - 1u])) llen--;
    if (llen == 0u) return;

    static const char kEq = '=';
    const char *eq = (const char *)bs_mem_find(line, (uint64_t)llen, &kEq, 1u);
    if (!eq) return;

    size_t klen = (size_t)(eq - line);
    while (klen > 0u && hk_is_space(line[klen - 1u])) klen--;
    static const char kDot = '.';
    const char *dot = (const char *)bs_mem_find(line, (uint64_t)klen, &kDot, 1u);
    if (!dot) return;

    char stem[BS_PATRON_HOTKEY_STEM_MAX];
    char action_id[BS_PATRON_HOTKEY_ACTION_MAX];
    size_t slen = (size_t)(dot - line);
    size_t alen = klen - slen - 1u;
    if (!hk_copy_lower_ident(line, slen, 1, stem, sizeof(stem))) return;
    if (!hk_copy_lower_ident(dot + 1, alen, 0, action_id, sizeof(action_id))) return;

    const char *val = eq + 1;
    size_t vlen = (size_t)((line + llen) - val);
    char vbuf[128];
    if (vlen >= sizeof(vbuf)) vlen = sizeof(vbuf) - 1u;
    if (vlen > 0u) (void)bs_mem_copy(NULL, vbuf, sizeof(vbuf), val, vlen);
    vbuf[vlen] = '\0';

    bs_window_hotkey_bind_t parsed;
    if (bs_shopkeep_hotkeys_parse_spec(vbuf, &parsed) == BS_HOTKEYS_OK) {
        hk_upsert_patron_entry(out, stem, action_id, &parsed);
    }
}

int bs_shopkeep_hotkeys_load_patron_file(const char *conf_path,
                                         bs_window_patron_hotkey_table_t *out) {
    if (!out) return BS_HOTKEYS_ERR_INVALID;
    bs_shopkeep_hotkeys_patron_table_init(out);
    if (!conf_path || !conf_path[0]) return BS_HOTKEYS_ERR_NOENT;

    size_t len = 0u;
    char *buf = (char *)bs_os_read_file_alloc(NULL, conf_path, BS_HOTKEYS_FILE_MAX, &len);
    if (!buf) return BS_HOTKEYS_ERR_NOENT;

    for (size_t pos = 0u; pos < len;) {
        size_t start = pos;
        while (pos < len && buf[pos] != '\n') pos++;
        hk_parse_patron_line(buf + start, pos - start, out);
        if (pos < len && buf[pos] == '\n') pos++;
    }
    bs_mem_host_free(NULL, buf);
    return BS_HOTKEYS_OK;
}

static int hk_binds_match(const bs_window_hotkey_bind_t *a, const bs_window_hotkey_bind_t *b) {
    if (!a || !b || a->keycode == BS_WINDOW_KEYCODE_UNBOUND || b->keycode == BS_WINDOW_KEYCODE_UNBOUND) return 0;
    return (a->keycode == b->keycode &&
            (uint16_t)(a->modifiers & BS_HOTKEYS_MOD_MASK) ==
                (uint16_t)(b->modifiers & BS_HOTKEYS_MOD_MASK)) ? 1 : 0;
}

void bs_shopkeep_hotkeys_merge_patron_overrides(bs_window_patron_hotkey_table_t *base,
                                                const bs_window_patron_hotkey_table_t *overrides) {
    if (!base || !overrides || overrides->size != (uint32_t)sizeof(*overrides)) return;
    uint32_t nb = (base->count <= BS_PATRON_HOTKEY_TABLE_MAX) ? base->count : BS_PATRON_HOTKEY_TABLE_MAX;
    uint32_t no = (overrides->count <= BS_PATRON_HOTKEY_TABLE_MAX) ? overrides->count : BS_PATRON_HOTKEY_TABLE_MAX;
    for (uint32_t i = 0u; i < nb; i++) {
        for (uint32_t j = 0u; j < no; j++) {
            if (strcmp(base->entries[i].patron_stem, overrides->entries[j].patron_stem) == 0 &&
                strcmp(base->entries[i].action_id, overrides->entries[j].action_id) == 0) {
                base->entries[i].bind = overrides->entries[j].bind;
                break;
            }
        }
    }
}

int bs_shopkeep_hotkeys_check_conflicts(const bs_window_hotkey_table_t *core,
                                        const bs_window_patron_hotkey_table_t *patrons) {
    if (core && core->size != (uint32_t)sizeof(*core)) return BS_HOTKEYS_ERR_INVALID;
    if (patrons && (patrons->size != (uint32_t)sizeof(*patrons) ||
                    patrons->count > BS_PATRON_HOTKEY_TABLE_MAX)) {
        return BS_HOTKEYS_ERR_INVALID;
    }
    if (core) {
        for (uint32_t i = 0u; i < BS_WINDOW_HOTKEY_COUNT; i++) {
            for (uint32_t j = i + 1u; j < BS_WINDOW_HOTKEY_COUNT; j++) {
                if (hk_binds_match(&core->bindings[i], &core->bindings[j])) return BS_HOTKEYS_ERR_CONFLICT;
            }
        }
    }
    if (patrons) {
        for (uint32_t i = 0u; i < patrons->count; i++) {
            if (core) {
                for (uint32_t c = 0u; c < BS_WINDOW_HOTKEY_COUNT; c++) {
                    if (hk_binds_match(&patrons->entries[i].bind, &core->bindings[c])) return BS_HOTKEYS_ERR_CONFLICT;
                }
            }
            for (uint32_t j = i + 1u; j < patrons->count; j++) {
                if (hk_binds_match(&patrons->entries[i].bind, &patrons->entries[j].bind)) return BS_HOTKEYS_ERR_CONFLICT;
            }
        }
    }
    return BS_HOTKEYS_OK;
}

static void hk_ensure_parent_dir(const char *file_path) {
    const char *slash = strrchr(file_path, '/');
    if (!slash || slash == file_path) return;
    char dir[512];
    size_t n = (size_t)(slash - file_path);
    if (n >= sizeof(dir)) return;
    (void)bs_mem_copy(NULL, dir, sizeof(dir), file_path, n);
    dir[n] = '\0';
    (void)bs_os_mkdir_p(dir);
}

static int hk_write_combined_conf(const char *conf_path,
                                  const bs_window_hotkey_table_t *core,
                                  const bs_window_patron_hotkey_table_t *patrons) {
    enum { kOutCap = 8192u };
    char *out = (char *)bs_mem_host_calloc(NULL, 1u, kOutCap);
    if (!out) return BS_HOTKEYS_ERR_IO;

    size_t pos = 0u;
    int hdr = snprintf(out, kOutCap,
                       "# Blacksmith Hotkeys (HUD, Nibbler & Installed Patrons)\n"
                       "# Format: <action> = <Modifiers+Key> | None\n");
    if (hdr <= 0 || (size_t)hdr >= kOutCap) { bs_mem_host_free(NULL, out); return BS_HOTKEYS_ERR_IO; }
    pos = (size_t)hdr;

    for (uint32_t i = 0u; i < BS_WINDOW_HOTKEY_COUNT; i++) {
        char spec[64];
        if (bs_shopkeep_hotkeys_format_spec(&core->bindings[i], spec, sizeof(spec)) != BS_HOTKEYS_OK) {
            bs_mem_host_free(NULL, out);
            return BS_HOTKEYS_ERR_INVALID;
        }
        int n = snprintf(out + pos, kOutCap - pos, "%s = %s\n", kActionSpecs[i].key, spec);
        if (n <= 0 || (size_t)n >= kOutCap - pos) { bs_mem_host_free(NULL, out); return BS_HOTKEYS_ERR_IO; }
        pos += (size_t)n;
    }
    if (patrons && patrons->count > 0u) {
        int sec = snprintf(out + pos, kOutCap - pos, "\n# Patron Hotkeys\n");
        if (sec <= 0 || (size_t)sec >= kOutCap - pos) { bs_mem_host_free(NULL, out); return BS_HOTKEYS_ERR_IO; }
        pos += (size_t)sec;
        uint32_t cnt = (patrons->count <= BS_PATRON_HOTKEY_TABLE_MAX) ? patrons->count : BS_PATRON_HOTKEY_TABLE_MAX;
        for (uint32_t i = 0u; i < cnt; i++) {
            const bs_patron_hotkey_entry_t *e = &patrons->entries[i];
            if (!e->patron_stem[0] || !e->action_id[0]) continue;
            char spec[64];
            if (bs_shopkeep_hotkeys_format_spec(&e->bind, spec, sizeof(spec)) != BS_HOTKEYS_OK) {
                bs_mem_host_free(NULL, out);
                return BS_HOTKEYS_ERR_INVALID;
            }
            int n = snprintf(out + pos, kOutCap - pos, "%s.%s = %s\n", e->patron_stem, e->action_id, spec);
            if (n <= 0 || (size_t)n >= kOutCap - pos) { bs_mem_host_free(NULL, out); return BS_HOTKEYS_ERR_IO; }
            pos += (size_t)n;
        }
    }
    hk_ensure_parent_dir(conf_path);
    int wrc = bs_os_write_file_atomic(conf_path, out, pos);
    bs_mem_host_free(NULL, out);
    return (wrc == 0) ? BS_HOTKEYS_OK : BS_HOTKEYS_ERR_IO;
}

int bs_shopkeep_hotkeys_save_file(const char *conf_path,
                                  const bs_window_hotkey_table_t *table) {
    if (!conf_path || !conf_path[0] || !table || table->size != (uint32_t)sizeof(*table)) {
        return BS_HOTKEYS_ERR_INVALID;
    }
    if (bs_shopkeep_hotkeys_check_conflicts(table, NULL) != BS_HOTKEYS_OK) {
        return BS_HOTKEYS_ERR_CONFLICT;
    }
    bs_window_patron_hotkey_table_t *existing =
        (bs_window_patron_hotkey_table_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*existing));
    if (existing && bs_shopkeep_hotkeys_load_patron_file(conf_path, existing) != BS_HOTKEYS_OK) {
        bs_shopkeep_hotkeys_patron_table_init(existing);
    }
    int rc = hk_write_combined_conf(conf_path, table, existing);
    if (existing) bs_mem_host_free(NULL, existing);
    return rc;
}

int bs_shopkeep_hotkeys_save_all_file(const char *conf_path,
                                      const bs_window_hotkey_table_t *core,
                                      const bs_window_patron_hotkey_table_t *patrons) {
    if (!conf_path || !conf_path[0] || !core || core->size != (uint32_t)sizeof(*core)) {
        return BS_HOTKEYS_ERR_INVALID;
    }
    int crc = bs_shopkeep_hotkeys_check_conflicts(core, patrons);
    if (crc != BS_HOTKEYS_OK) return crc;
    return hk_write_combined_conf(conf_path, core, patrons);
}
