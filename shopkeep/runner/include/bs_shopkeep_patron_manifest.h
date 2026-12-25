/*
 * Blacksmith/shopkeep/runner/include/bs_shopkeep_patron_manifest.h
 * Sealed pure-C23 static `.patron` bundle, `.bsmith`, & `.dylib` metadata inspector.
 *
 * Single source of truth shared by Shopkeep host (`bs_host_t`), pre-launch
 * runner (`shopkeep/runner/`), and `BlacksmithApp` (via `blacksmith.bsmith`).
 *
 * Inspects `<name>.patron/Contents/Resources/manifest.conf` (with static
 * 64-bit Mach-O `__TEXT,__bs_patron` `"BSPATRN1"` fallback for minimal bundles,
 * `.bsmith` Casts, and legacy `.dylib` plugins) using strictly Bellows file I/O
 * — ZERO `dlopen`, ZERO code execution, ZERO Forge/Core/Window/Metal headers,
 * ZERO static inline.
 */
#ifndef BS_SHOPKEEP_PATRON_MANIFEST_H
#define BS_SHOPKEEP_PATRON_MANIFEST_H

#include "bs_abi_window_types.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_PATRON_MANIFEST_OK          0
#define BS_PATRON_MANIFEST_ERR_INVALID (-1)
#define BS_PATRON_MANIFEST_ERR_NOENT   (-2)
#define BS_PATRON_MANIFEST_MAX_CAPS    16u
#define BS_PATRON_MANIFEST_CAP_MAX     64u
#define BS_PATRON_WINE_MAX_DLLS        8u
#define BS_PATRON_WINE_NAME_MAX        64u
#define BS_PATRON_WINE_MAX_CAP_RULES   8u
#define BS_PATRON_WINE_MAX_CAP_DLLS    6u
#define BS_PATRON_WINE_MAX_AUX_RULES   4u
#define BS_PATRON_WINE_MAX_AUX_TRIGS   6u
#define BS_PATRON_WINE_MAX_ALIASES     8u

typedef struct bs_patron_manifest {
    char     stem[32];         /* Canonical Patron stem (e.g. "vk", "dxvk") */
    char     filename[64];     /* Directory/file entry name (e.g. "vk.patron") */
    char     exec_name[64];    /* Executable basename under Contents/MacOS/ or flat lib name */
    char     display_name[96]; /* Human-readable Patron title */
    char     version[32];      /* Semantic version string (e.g. "1.4.0") */
    uint32_t sdk_abi;          /* Target Blacksmith SDK ABI version (1 = v1) */
    uint32_t is_bundle;        /* 1 = .patron MH_BUNDLE package, 0 = flat .bsmith/.dylib */
    uint32_t provides_count;
    uint32_t requires_count;
    char     provides[BS_PATRON_MANIFEST_MAX_CAPS][BS_PATRON_MANIFEST_CAP_MAX];
    char     requires[BS_PATRON_MANIFEST_MAX_CAPS][BS_PATRON_MANIFEST_CAP_MAX];
    char     sdk_min_version[32]; /* Optional min Blacksmith M.A.F.P (e.g. "0.4.0.0") */
} bs_patron_manifest_t;

typedef struct bs_patron_wine_cap_rule {
    char     cap_name[BS_PATRON_MANIFEST_CAP_MAX]; /* lowercase capability (e.g. "driver.d3d11") */
    uint32_t dll_count;
    char     dlls[BS_PATRON_WINE_MAX_CAP_DLLS][BS_PATRON_WINE_NAME_MAX]; /* lowercase .dll basenames */
} bs_patron_wine_cap_rule_t;

typedef struct bs_patron_wine_aux_rule {
    char     dll_name[BS_PATRON_WINE_NAME_MAX]; /* lowercase .dll basename (e.g. "dxgi.dll") */
    uint32_t trigger_count;
    char     triggers[BS_PATRON_WINE_MAX_AUX_TRIGS][BS_PATRON_MANIFEST_CAP_MAX];
} bs_patron_wine_aux_rule_t;

typedef struct bs_patron_wine_alias {
    char dst_dll[BS_PATRON_WINE_NAME_MAX]; /* staged prefix filename (e.g. "nvngx_dlss.dll") */
    char src_dll[BS_PATRON_WINE_NAME_MAX]; /* bundled source filename (e.g. "_nvngx.dll") */
} bs_patron_wine_alias_t;

typedef struct bs_patron_wine_spec {
    uint32_t                  dll_count;
    char                      dlls[BS_PATRON_WINE_MAX_DLLS][BS_PATRON_WINE_NAME_MAX];
    char                      override_mode[32]; /* "native", "builtin", "disabled", "native,builtin", "builtin,native" */
    char                      if_present[BS_PATRON_WINE_NAME_MAX]; /* optional marker in game install_path */
    uint32_t                  has_arm64ec; /* 1 if Contents/Resources/wine/arm64ec/ exists */
    uint32_t                  has_x64;     /* 1 if Contents/Resources/wine/x64/ exists */
    uint32_t                  has_i386;    /* 1 if Contents/Resources/wine/i386/ exists */
    uint32_t                  copy_file;   /* 1 = copy into prefix instead of symlink */
    uint32_t                  cap_dll_count;
    bs_patron_wine_cap_rule_t cap_dlls[BS_PATRON_WINE_MAX_CAP_RULES];
    uint32_t                  aux_dll_count;
    bs_patron_wine_aux_rule_t aux_dlls[BS_PATRON_WINE_MAX_AUX_RULES];
    uint32_t                  alias_count;
    bs_patron_wine_alias_t    aliases[BS_PATRON_WINE_MAX_ALIASES];
    char                      requires_staged[BS_PATRON_WINE_NAME_MAX]; /* e.g. "vulkan-1.dll" */
    char                      cert_file[BS_PATRON_WINE_NAME_MAX];       /* e.g. "bs_ngx_root.json" */
    char                      gate[32];                                 /* optional feature gate (e.g. "dlss") */
    uint32_t                  cap_fallback_mask;                        /* bit i: cap_dlls[i] is wine_fallback_cap_dll */
} bs_patron_wine_spec_t;

typedef struct bs_patron_test_spec {
    uint32_t has_test;         /* 1 if Contents/Resources/<stem>.test exists & parsed */
    uint32_t schema;           /* 1 */
    uint32_t stage_ms;         /* Suggested showcase duration in ms (0 -> host default) */
    uint32_t show_huds;        /* 1 = display Profiler & Overlay HUDs during test */
    uint32_t requires_count;
    char     name[64];         /* Human-readable Patron test title */
    char     kind[24];         /* "graphics", "overlay", "upscaler", "bridge" */
    char     capability[64];   /* Runtime capability to run (e.g. "selftest.gfx.vk") */
    char     description[160]; /* Plain-English test description */
    char     requires[BS_PATRON_MANIFEST_MAX_CAPS][BS_PATRON_MANIFEST_CAP_MAX];
} bs_patron_test_spec_t;

typedef struct bs_patron_hotkey_decl {
    char                    action_id[BS_PATRON_HOTKEY_ACTION_MAX]; /* lowercase [a-z0-9_] */
    char                    label[BS_PATRON_HOTKEY_LABEL_MAX];      /* human-readable title */
    bs_window_hotkey_bind_t default_bind;                           /* parsed default binding */
} bs_patron_hotkey_decl_t;

typedef struct bs_patron_hotkey_spec {
    uint32_t                count; /* 0..BS_PATRON_HOTKEY_MAX_PER */
    bs_patron_hotkey_decl_t items[BS_PATRON_HOTKEY_MAX_PER];
} bs_patron_hotkey_spec_t;

typedef int (*bs_patron_scan_cb_t)(const bs_patron_manifest_t *manifest,
                                   const char *entry_path,
                                   void *user_ctx);

/* Resolves `<dir>/<name>.patron` -> `<dir>/<name>.patron/Contents/MacOS/<exec>`
 * or returns `path` unchanged for regular `.bsmith`/`.dylib` files. Returns BS_PATRON_MANIFEST_OK
 * only when the resolved executable exists as a regular file. */
int bs_shopkeep_patron_resolve_exec(const char *path, char *out_exec_path, size_t cap);

/* Statically inspects a `.patron` bundle directory or `.bsmith`/`.dylib` file (zero dlopen). */
int bs_shopkeep_patron_inspect(const char *entry_path, bs_patron_manifest_t *out);

/* Statically inspects optional Wine PE DLL staging metadata (`wine_dlls`, `wine_override`,
 * `wine_if_present`, `wine_copy`) and `Contents/Resources/wine/{arm64ec,x64,i386}` directories
 * inside a `.patron` bundle (zero dlopen). Sets `out->dll_count = 0` when none are declared. */
int bs_shopkeep_patron_inspect_wine(const char *entry_path, bs_patron_wine_spec_t *out);

/* Statically inspects optional `<stem>.test` (or `*.test`) self-test profile inside
 * `<bundle>/Contents/Resources/` (zero dlopen). Sets `out->has_test = 0` when none exists. */
int bs_shopkeep_patron_inspect_test(const char *entry_path, bs_patron_test_spec_t *out);

/* Statically inspects optional `hotkey = <action_id> | <Human Label> | <Default Spec>` lines
 * inside `<bundle>/Contents/Resources/manifest.conf` (zero dlopen). Sets `out->count = 0` if none. */
int bs_shopkeep_patron_inspect_hotkeys(const char *entry_path, bs_patron_hotkey_spec_t *out);

/* Scans `dir_path` in sorted order for `.patron` bundles and `.bsmith`/`.dylib` plugins (skipping
 * dotfiles) and invokes `cb` for each valid entry. Returns count visited, or <0 on error. */
int bs_shopkeep_patron_scan_dir(const char *dir_path, bs_patron_scan_cb_t cb, void *user_ctx);

#ifdef __cplusplus
}
#endif

#endif /* BS_SHOPKEEP_PATRON_MANIFEST_H */
