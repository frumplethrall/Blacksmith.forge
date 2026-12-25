/*
 * Blacksmith/shopkeep/runner/src/bs_shopkeep_runner_stage.c
 * Atomic DLL/driver staging & unwind, Steamworks bridge staging, pure-C23
 * VC++ 140 split guard, runtime Shelf provisioning, registry staging,
 * macOS Game Mode `.app` wrapper, and kqueue wineserver teardown.
 *
 * ZERO mutable globals (Gate A6a), ZERO raw libc mem/file primitives (Gate A21),
 * ZERO Forge/Core/OS dependencies outside Bellows (Gate A27).
 */
#include "bs_shopkeep_runner_internal.h"

#include "bs_bellows_hash.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include <stdio.h>
#include <string.h>

static const char *const kVc140Dlls[11] = {
    "concrt140.dll", "msvcp140.dll", "msvcp140_1.dll", "msvcp140_2.dll",
    "msvcp140_atomic_wait.dll", "msvcp140_codecvt_ids.dll", "vcamp140.dll",
    "vccorlib140.dll", "vcomp140.dll", "vcruntime140.dll", "vcruntime140_1.dll",
};

static const char *const kSteamBridgeDlls[6] = {
    "steam.exe", "lsteamclient.dll", "steamclient64.dll",
    "steamclient.dll", "tier0_s64.dll", "vstdlib_s64.dll",
};

typedef struct ngx_reg_entry {
    const char *sec;
    const char *key;
    const char *rhs;
} ngx_reg_entry_t;

static const ngx_reg_entry_t kNgxRegEntries[3] = {
    { "System\\\\ControlSet001\\\\Services\\\\nvlddmkm\\\\NGXCore",
      "NGXPath", "\"C:\\\\windows\\\\system32\"" },
    { "System\\\\ControlSet001\\\\Services\\\\nvlddmkm\\\\Parameters\\\\NGXCore",
      "NGXPath", "\"C:\\\\windows\\\\system32\"" },
    { "Software\\\\NVIDIA Corporation\\\\Global\\\\NGXCore",
      "FullPath", "\"C:\\\\windows\\\\system32\"" },
};

static int run_helper_in_pfx(const char *pfx_dir, const char *wineserver,
                             const char *ovr_or_null, const char *const *argv,
                             uint32_t timeout_ms) {
    bs_runner_env_list_t el;
    bs_runner_env_init(&el);
    if (pfx_dir && pfx_dir[0])       bs_runner_env_add(&el, "WINEPREFIX", pfx_dir);
    if (wineserver && wineserver[0]) bs_runner_env_add(&el, "WINESERVER", wineserver);
    if (ovr_or_null)                 bs_runner_env_add(&el, "WINEDLLOVERRIDES", ovr_or_null);
    bs_runner_env_add(&el, "WINEDEBUG", "-all");
    bs_runner_env_add(&el, "USER", "steamuser");
    bs_runner_env_add(&el, "WINEUSERNAME", "steamuser");

    char **envp = bs_os_env_build_merged((const char *const *)el.items, el.count);
    bs_runner_env_destroy(&el);
    if (!envp) return -1;

    bs_os_proc_desc_t desc;
    (void)bs_mem_zero(NULL, &desc, sizeof(desc));
    desc.argv  = argv;
    desc.envp  = (const char *const *)envp;
    desc.flags = BS_OS_PROC_QUIET | BS_OS_PROC_NEW_PGROUP;
    bs_os_proc_t *proc = bs_os_proc_spawn(&desc);
    bs_os_env_free(envp);

    if (!proc) return -1;
    int rc = -1;
    bs_os_proc_wait_rc_t wr = bs_os_proc_wait(proc, timeout_ms, &rc, NULL);
    if (wr == BS_OS_PROC_TIMEOUT) {
        (void)bs_os_proc_terminate(proc, 1);
        (void)bs_os_proc_wait(proc, 1000u, NULL, NULL);
        rc = -2;
    }
    bs_os_proc_destroy(proc);
    return rc;
}

void bs_runner_stop_wineserver_graceful(const bs_runner_paths_t *p) {
    if (!p || !p->wineserver_path[0] || !p->pfx_dir[0]) return;
    if (!bs_os_path_executable(p->wineserver_path)) return;
    const char *w_argv[3] = { p->wineserver_path, "-w", NULL };
    int rc = run_helper_in_pfx(p->pfx_dir, p->wineserver_path, NULL, w_argv, 2000u);
    if (rc == -2) {
        const char *k_argv[3] = { p->wineserver_path, "-k", NULL };
        (void)run_helper_in_pfx(p->pfx_dir, p->wineserver_path, NULL, k_argv, 1500u);
        (void)run_helper_in_pfx(p->pfx_dir, p->wineserver_path, NULL, w_argv, 1500u);
    }
}

void bs_runner_kill_wineserver_fast(const bs_runner_paths_t *p) {
    if (!p || !p->wineserver_path[0] || !p->pfx_dir[0]) return;
    if (!bs_os_path_executable(p->wineserver_path)) return;
    const char *k_argv[3] = { p->wineserver_path, "-k", NULL };
    const char *w_argv[3] = { p->wineserver_path, "-w", NULL };
    (void)run_helper_in_pfx(p->pfx_dir, p->wineserver_path, NULL, k_argv, 1500u);
    (void)run_helper_in_pfx(p->pfx_dir, p->wineserver_path, NULL, w_argv, 1500u);
}

int bs_runner_ensure_prefix_ready(const bs_runner_paths_t *p, char *err_buf, size_t err_cap) {
    if (!p->pfx_dir[0]) return BS_RUNNER_OK;
    char sys32[512], sysreg[512];
    bs_os_stat_t st32, streg;
    int has_sys32 = (bs_runner_join(sys32, sizeof(sys32), p->pfx_dir, "drive_c/windows/system32") == 0 &&
                     bs_os_stat(sys32, &st32) == 0 && st32.is_dir);
    int has_reg   = (bs_runner_join(sysreg, sizeof(sysreg), p->pfx_dir, "system.reg") == 0 &&
                     bs_os_stat(sysreg, &streg) == 0 && !streg.is_dir);
    if (has_sys32 && has_reg) return BS_RUNNER_OK;

    if (bs_os_mkdir_p(p->pfx_dir) != 0) {
        if (err_buf && err_cap > 0u) (void)snprintf(err_buf, err_cap, "failed to create prefix %s", p->pfx_dir);
        return BS_RUNNER_ERR_STAGE;
    }
    const char *boot_argv[4] = { p->loader_path, "wineboot", "-u", NULL };
    int boot_rc = run_helper_in_pfx(p->pfx_dir, p->wineserver_path, "mscoree=d;mshtml=d", boot_argv, 30000u);
    bs_runner_stop_wineserver_graceful(p);
    has_sys32 = (bs_os_stat(sys32, &st32) == 0 && st32.is_dir);
    has_reg   = (bs_os_stat(sysreg, &streg) == 0 && !streg.is_dir);
    if (boot_rc < 0 || (!has_sys32 && !has_reg)) {
        if (err_buf && err_cap > 0u) {
            (void)snprintf(err_buf, err_cap, "wineboot -u failed to initialize prefix %s (rc=%d)",
                           p->pfx_dir, boot_rc);
        }
        return BS_RUNNER_ERR_STAGE;
    }
    return BS_RUNNER_OK;
}

static int stage_one_file(bs_runner_stage_state_t *st, const char *src, const char *dst, int copy_file) {
    if (st->staged_count >= BS_RUNNER_MAX_STAGED_LINKS) return -1;
    char bak[560];
    if (snprintf(bak, sizeof(bak), "%s.blacksmith-c2-orig", dst) >= (int)sizeof(bak)) return -1;
    bs_os_stat_t lst;
    if (bs_os_lstat(dst, &lst) == 0 && !lst.is_symlink && !bs_os_path_exists(bak)) {
        if (bs_os_rename(dst, bak) != 0) return -1;
    }
    int ok = copy_file ? (bs_os_copy_file(src, dst) == 0) : (bs_os_symlink(src, dst, 1) == 0);
    if (!ok) {
        if (bs_os_path_exists(bak)) (void)bs_os_rename(bak, dst);
        return -1;
    }
    bs_runner_str_copy(st->staged_paths[st->staged_count++], 512u, dst);
    return 0;
}

int bs_runner_stage_dlls_and_drv(const bs_runner_paths_t *p, const bs_shelf_plan_t *plan,
                                 bs_runner_stage_state_t *st) {
    if (!p->pfx_dir[0]) return BS_RUNNER_OK;
    char sys32[512], wow64[512];
    bs_os_stat_t st32, stw;
    int ok32 = (bs_runner_join(sys32, sizeof(sys32), p->pfx_dir, "drive_c/windows/system32") == 0 &&
                bs_os_stat(sys32, &st32) == 0 && st32.is_dir);
    int okw  = (bs_runner_join(wow64, sizeof(wow64), p->pfx_dir, "drive_c/windows/syswow64") == 0 &&
                bs_os_stat(wow64, &stw) == 0 && stw.is_dir);

    for (uint32_t i = 0u; i < plan->stage_count; i++) {
        const bs_shelf_stage_op_t *op = &plan->stage_ops[i];
        const char *dir = op->is_wow64 ? (okw ? wow64 : NULL) : (ok32 ? sys32 : NULL);
        if (!dir) continue;
        char dst[512];
        if (bs_runner_join(dst, sizeof(dst), dir, op->dll_name) == 0) {
            if (stage_one_file(st, op->src_path, dst, op->copy_file) != 0) return BS_RUNNER_ERR_STAGE;
        }
    }
    if (strcmp(p->gfx_drv, "blacksmith") == 0 && p->drv_dir[0]) {
        char src[512], dst[512];
        if (ok32 && bs_runner_join(src, sizeof(src), p->drv_dir, "aarch64-windows/wineblacksmith.drv") == 0 &&
            bs_runner_join(dst, sizeof(dst), sys32, "wineblacksmith.drv") == 0 && bs_os_path_exists(src)) {
            if (stage_one_file(st, src, dst, 0) != 0) return BS_RUNNER_ERR_STAGE;
        }
        if (okw && bs_runner_join(src, sizeof(src), p->drv_dir, "i386-windows/wineblacksmith.drv") == 0 &&
            bs_runner_join(dst, sizeof(dst), wow64, "wineblacksmith.drv") == 0 && bs_os_path_exists(src)) {
            if (stage_one_file(st, src, dst, 0) != 0) return BS_RUNNER_ERR_STAGE;
        }
    }
    return BS_RUNNER_OK;
}

static int file_content_hash64(const char *path, uint64_t *out_hash) {
    bs_os_file_t *f = bs_os_file_open(path, BS_OS_FILE_READ);
    if (!f) return -1;
    uint8_t chunk[16384];
    uint64_t h = BS_HASH_FNV64_SEED;
    for (;;) {
        size_t n = bs_os_file_read(f, chunk, sizeof(chunk));
        if (n == 0u) break;
        h = bs_hash_fnv64_bytes(h, chunk, n);
    }
    (void)bs_os_file_close(f);
    *out_hash = h;
    return 0;
}

static int copy_if_size_differs(const char *src, const char *dst) {
    bs_os_stat_t ss, ds;
    if (bs_os_stat(src, &ss) != 0 || ss.is_dir) return 0;
    if (bs_os_stat(dst, &ds) == 0 && !ds.is_dir && ds.byte_size == ss.byte_size) {
        uint64_t hs = 0ull, hd = 0ull;
        if (file_content_hash64(src, &hs) == 0 && file_content_hash64(dst, &hd) == 0 && hs == hd) {
            return 0;
        }
    }
    return (bs_os_copy_file(src, dst) == 0) ? 1 : -1;
}

static int write_if_differs(const char *path, const char *data, size_t len) {
    size_t cur_len = 0u;
    char *cur = (char *)bs_os_read_file_alloc(NULL, path, 65536u, &cur_len);
    if (cur) {
        int same = (cur_len == len && (len == 0u || bs_mem_cmp(cur, data, len) == 0)) ? 1 : 0;
        bs_mem_host_free(NULL, cur);
        if (same) return 0;
    }
    return (bs_os_write_file_atomic(path, data, len) == 0) ? 1 : -1;
}

static void resolve_steam_bridge_dir(const bs_runner_paths_t *p, char *out, size_t cap) {
    out[0] = '\0';
    bs_os_stat_t st;
    const char *ev = bs_os_getenv("BLACKSMITH_STEAM_BRIDGE_DIR");
    if (ev && ev[0] && bs_os_stat(ev, &st) == 0 && st.is_dir) {
        bs_runner_str_copy(out, cap, ev);
        return;
    }
    char cand[512];
    if (p->shelves_dir[0] && bs_runner_join(cand, sizeof(cand), p->shelves_dir, "shelf_steam") == 0) {
        char probe[512];
        if (bs_runner_join(probe, sizeof(probe), cand, "steam.exe") == 0 && bs_os_path_exists(probe)) {
            bs_runner_str_copy(out, cap, cand);
            return;
        }
    }
    if (p->build_dir[0] && bs_runner_join(cand, sizeof(cand), p->build_dir, "steam_bridge") == 0 &&
        bs_os_stat(cand, &st) == 0 && st.is_dir) {
        bs_runner_str_copy(out, cap, cand);
        return;
    }
    const char *home = bs_os_getenv("HOME");
    if (home && home[0] &&
        bs_runner_join(cand, sizeof(cand), home, "Library/Application Support/notproton/bridge") == 0 &&
        bs_os_stat(cand, &st) == 0 && st.is_dir) {
        bs_runner_str_copy(out, cap, cand);
    }
}

static void stage_legacy_steam_and_sdrive(const bs_runner_paths_t *p) {
    char trig_src[512], trig_dst[512];
    if (p->client_install[0] &&
        bs_runner_join(trig_src, sizeof(trig_src), p->client_install, "legacycompat/Steam.dll") == 0 &&
        bs_os_path_exists(trig_src)) {
        if (bs_runner_join(trig_dst, sizeof(trig_dst), p->pfx_dir, "drive_c/windows/syswow64/Steam.dll") == 0) {
            copy_if_size_differs(trig_src, trig_dst);
        }
        if (p->install_path[0]) {
            const char *sl = strrchr(p->install_path, '/');
            if (sl && sl > p->install_path) {
                char par[512];
                size_t plen = (size_t)(sl - p->install_path);
                if (plen < sizeof(par)) {
                    (void)bs_mem_copy(NULL, par, sizeof(par), p->install_path, plen);
                    par[plen] = '\0';
                    if (bs_runner_join(trig_dst, sizeof(trig_dst), par, "Steam.dll") == 0) {
                        bs_os_stat_t lst;
                        if (bs_os_lstat(trig_dst, &lst) != 0 || lst.is_symlink) {
                            (void)bs_os_symlink(trig_src, trig_dst, 1);
                        }
                    }
                }
            }
        }
    }

    if (p->compat_data[0]) {
        const char *marker = strstr(p->compat_data, "/steamapps/compatdata/");
        if (marker && marker > p->compat_data) {
            char steam_root[512], dos_s[512];
            size_t rlen = (size_t)(marker - p->compat_data);
            if (rlen < sizeof(steam_root) &&
                bs_runner_join(dos_s, sizeof(dos_s), p->pfx_dir, "dosdevices/s:") == 0) {
                (void)bs_mem_copy(NULL, steam_root, sizeof(steam_root), p->compat_data, rlen);
                steam_root[rlen] = '\0';
                bs_os_stat_t lst;
                if (bs_os_lstat(dos_s, &lst) != 0) {
                    (void)bs_os_symlink(steam_root, dos_s, 0);
                }
            }
        }
    }
}

void bs_runner_stage_steam_bridge(const bs_runner_paths_t *p, bs_runner_stage_state_t *st) {
    if (!p->pfx_dir[0] || !p->steam_pfx_dir[0]) return;
    stage_legacy_steam_and_sdrive(p);
    char bdir[512];
    resolve_steam_bridge_dir(p, bdir, sizeof(bdir));
    if (!bdir[0]) return;

    (void)bs_os_mkdir_p(p->steam_pfx_dir);
    char ceg_cfg[512];
    if (bs_runner_join(ceg_cfg, sizeof(ceg_cfg), p->pfx_dir, "drive_c/windows/system32/config") == 0) {
        (void)bs_os_mkdir_p(ceg_cfg);
    }

    for (size_t i = 0u; i < 6u; i++) {
        char src[512], dst[512];
        if (bs_runner_join(dst, sizeof(dst), p->steam_pfx_dir, kSteamBridgeDlls[i]) != 0) continue;
        if (bs_runner_join(src, sizeof(src), bdir, kSteamBridgeDlls[i]) == 0 && bs_os_path_exists(src)) {
            copy_if_size_differs(src, dst);
        } else if (p->client_install[0]) {
            char leg[512];
            if (bs_runner_join(leg, sizeof(leg), p->client_install, "legacycompat") == 0 &&
                bs_runner_join(src, sizeof(src), leg, kSteamBridgeDlls[i]) == 0 && bs_os_path_exists(src)) {
                copy_if_size_differs(src, dst);
            }
        }
    }

    /* Always prefer BlacksmithWINE's guest_window-patched aarch64-unix/lsteamclient.so. */
    char so_src[512], so_dst[512];
    if (bs_runner_join(so_dst, sizeof(so_dst), p->steam_pfx_dir, "lsteamclient.so") == 0) {
        if (p->runner_root[0] &&
            bs_runner_join(so_src, sizeof(so_src), p->runner_root, "lib/wine/aarch64-unix/lsteamclient.so") == 0 &&
            bs_os_path_exists(so_src)) {
            copy_if_size_differs(so_src, so_dst);
        } else if (bs_runner_join(so_src, sizeof(so_src), bdir, "aarch64-unix/lsteamclient.so") == 0 &&
                   bs_os_path_exists(so_src)) {
            copy_if_size_differs(so_src, so_dst);
        }
    }

    /* 64-bit lsteamclient in system32 & WoW64 32-bit lsteamclient in syswow64. */
    char trig_src[512], trig_dst[512];
    if (bs_runner_join(trig_dst, sizeof(trig_dst), p->pfx_dir, "drive_c/windows/system32/lsteamclient.dll") == 0) {
        if (bs_runner_join(trig_src, sizeof(trig_src), bdir, "x86_64-windows/lsteamclient.dll") == 0 &&
            bs_os_path_exists(trig_src)) {
            copy_if_size_differs(trig_src, trig_dst);
        } else if (bs_runner_join(trig_src, sizeof(trig_src), bdir, "lsteamclient.dll") == 0 &&
                   bs_os_path_exists(trig_src)) {
            copy_if_size_differs(trig_src, trig_dst);
        }
    }
    if (bs_runner_join(trig_src, sizeof(trig_src), bdir, "i386-windows/lsteamclient.dll") == 0 &&
        bs_runner_join(trig_dst, sizeof(trig_dst), p->pfx_dir, "drive_c/windows/syswow64/lsteamclient.dll") == 0 &&
        bs_os_path_exists(trig_src)) {
        copy_if_size_differs(trig_src, trig_dst);
    }

    char shim_exe[512];
    if (bs_runner_join(shim_exe, sizeof(shim_exe), p->steam_pfx_dir, "steam.exe") == 0 &&
        bs_os_path_exists(shim_exe)) {
        st->steam_shim_ready = 1;
    }
}

static void prune_dangling_symlink(const char *dir, const char *name) {
    char dst[512];
    bs_os_stat_t lst;
    if (bs_runner_join(dst, sizeof(dst), dir, name) == 0 &&
        bs_os_lstat(dst, &lst) == 0 && lst.is_symlink && !bs_os_path_exists(dst)) {
        (void)bs_os_unlink(dst);
    }
}

static void symlink_if_exists(const char *src, const char *dir, const char *name) {
    if (!src || !src[0] || !bs_os_path_exists(src)) {
        prune_dangling_symlink(dir, name);
        return;
    }
    char dst[512];
    if (bs_runner_join(dst, sizeof(dst), dir, name) == 0) {
        (void)bs_os_symlink(src, dst, 1);
    }
}

void bs_runner_prepare_dllpath_overlay(bs_runner_paths_t *p, const bs_runner_stage_state_t *st) {
    if (!p || !p->compat_data[0]) return;
    char root[512], d_a64[512], d_x64[512], d_x86[512], d_unx[512];
    if (bs_runner_join(root, sizeof(root), p->compat_data, ".blacksmith-app/dllpath") != 0 ||
        bs_runner_join(d_a64, sizeof(d_a64), root, "aarch64-windows") != 0 ||
        bs_runner_join(d_x64, sizeof(d_x64), root, "x86_64-windows") != 0 ||
        bs_runner_join(d_x86, sizeof(d_x86), root, "i386-windows") != 0 ||
        bs_runner_join(d_unx, sizeof(d_unx), root, "aarch64-unix") != 0) {
        return;
    }
    if (bs_os_mkdir_p(d_a64) != 0 || bs_os_mkdir_p(d_x64) != 0 ||
        bs_os_mkdir_p(d_x86) != 0 || bs_os_mkdir_p(d_unx) != 0) {
        return;
    }

    char src[512];
    if (st && st->steam_shim_ready) {
        if (p->steam_pfx_dir[0] &&
            bs_runner_join(src, sizeof(src), p->steam_pfx_dir, "lsteamclient.dll") == 0) {
            symlink_if_exists(src, d_a64, "lsteamclient.dll");
            symlink_if_exists(src, d_x64, "lsteamclient.dll");
        }
        if (p->pfx_dir[0] &&
            bs_runner_join(src, sizeof(src), p->pfx_dir, "drive_c/windows/syswow64/lsteamclient.dll") == 0) {
            symlink_if_exists(src, d_x86, "lsteamclient.dll");
        }
        if (p->steam_pfx_dir[0] &&
            bs_runner_join(src, sizeof(src), p->steam_pfx_dir, "lsteamclient.so") == 0) {
            symlink_if_exists(src, d_unx, "lsteamclient.so");
        }
    }
    if (st && st->gfx_staged && p->drv_dir[0]) {
        if (bs_runner_join(src, sizeof(src), p->drv_dir, "aarch64-windows/wineblacksmith.drv") == 0) {
            symlink_if_exists(src, d_a64, "wineblacksmith.drv");
        }
        if (bs_runner_join(src, sizeof(src), p->drv_dir, "x86_64-windows/wineblacksmith.drv") == 0) {
            symlink_if_exists(src, d_x64, "wineblacksmith.drv");
        }
        if (bs_runner_join(src, sizeof(src), p->drv_dir, "i386-windows/wineblacksmith.drv") == 0) {
            symlink_if_exists(src, d_x86, "wineblacksmith.drv");
        }
        if (bs_runner_join(src, sizeof(src), p->drv_dir, "aarch64-unix/wineblacksmith.so") == 0) {
            symlink_if_exists(src, d_unx, "wineblacksmith.so");
        }
    } else {
        prune_dangling_symlink(d_a64, "wineblacksmith.drv");
        prune_dangling_symlink(d_x64, "wineblacksmith.drv");
        prune_dangling_symlink(d_x86, "wineblacksmith.drv");
        prune_dangling_symlink(d_unx, "wineblacksmith.so");
    }
    if (p->build_dir[0] &&
        bs_runner_join(src, sizeof(src), p->build_dir, "bs_forge_ingress.so") == 0) {
        symlink_if_exists(src, d_unx, "bs_forge_ingress.so");
    }
    if (p->build_dir[0] &&
        bs_runner_join(src, sizeof(src), p->build_dir, "blacksmith.bsmith") == 0) {
        symlink_if_exists(src, d_unx, "blacksmith.bsmith");
    }

    bs_runner_str_copy(p->dllpath_root, sizeof(p->dllpath_root), root);
    bs_runner_canonicalize(p->dllpath_root, sizeof(p->dllpath_root));
}

int bs_runner_provision_runtimes(const bs_runner_paths_t *p, const bs_shelf_plan_t *plan,
                                 char *err_buf, size_t err_cap) {
    if (!p->pfx_dir[0] || !p->loader_path[0]) return BS_RUNNER_OK;
    for (uint32_t i = 0u; i < plan->runtime_count; i++) {
        const bs_shelf_runtime_op_t *rt = &plan->runtime_ops[i];
        char det[512];
        if (rt->detect_rel[0] && bs_runner_join(det, sizeof(det), p->pfx_dir, rt->detect_rel) == 0 &&
            bs_os_path_exists(det)) {
            continue;
        }
        if (!rt->install_path[0] || !bs_os_path_exists(rt->install_path)) continue;
        if (rt->sha256[0]) {
            int hrc = bs_shopkeep_shelf_verify_sha256(rt->install_path, rt->sha256);
            if (hrc != BS_SHELF_OK) {
                if (err_buf && err_cap > 0u) {
                    (void)snprintf(err_buf, err_cap, "runtime shelf '%s' SHA-256 mismatch on %s",
                                   rt->shelf_id, rt->install_path);
                }
                return BS_RUNNER_ERR_SHA256;
            }
        }
        int inst_rc = 0;
        if (rt->is_msi) {
            const char *argv[6] = { p->loader_path, "msiexec", "/i", rt->install_path, "/qn", NULL };
            inst_rc = run_helper_in_pfx(p->pfx_dir, p->wineserver_path, NULL, argv, 120000u);
        } else {
            char args_buf[128];
            bs_runner_str_copy(args_buf, sizeof(args_buf), rt->install_args);
            const char *argv[12];
            uint32_t ac = 0u;
            argv[ac++] = p->loader_path;
            argv[ac++] = rt->install_path;
            char *q = args_buf;
            while (*q && ac < 11u) {
                while (*q == ' ' || *q == '\t') q++;
                if (!*q) break;
                argv[ac++] = q;
                while (*q && *q != ' ' && *q != '\t') q++;
                if (*q) *q++ = '\0';
            }
            argv[ac] = NULL;
            inst_rc = run_helper_in_pfx(p->pfx_dir, p->wineserver_path, NULL, argv, 120000u);
        }
        if (inst_rc != 0) {
            if (err_buf && err_cap > 0u) {
                (void)snprintf(err_buf, err_cap, "runtime shelf '%s' installer failed (rc=%d)",
                               rt->shelf_id, inst_rc);
            }
            return BS_RUNNER_ERR_STAGE;
        }
    }
    return BS_RUNNER_OK;
}

void bs_runner_stage_registries(const bs_runner_paths_t *p, const bs_shelf_plan_t *plan,
                                int is_install_verb, bs_runner_stage_state_t *st) {
    if (!p->pfx_dir[0] || !p->compat_data[0]) return;
    (void)bs_runner_join(st->user_reg, sizeof(st->user_reg), p->pfx_dir, "user.reg");
    (void)bs_runner_join(st->sys_reg, sizeof(st->sys_reg), p->pfx_dir, "system.reg");
    (void)bs_runner_join(st->gfx_prev_file, sizeof(st->gfx_prev_file), p->compat_data, ".blacksmith-c2-prev-graphics");
    for (uint32_t i = 0u; i < BS_RUNNER_NGX_REG_COUNT; i++) {
        char rel[64];
        (void)snprintf(rel, sizeof(rel), ".blacksmith-c2-ngx-prev-%u", i);
        (void)bs_runner_join(st->ngx_prev_files[i], sizeof(st->ngx_prev_files[0]), p->compat_data, rel);
    }
    (void)bs_runner_join(st->ngx_cert_prev_file, sizeof(st->ngx_cert_prev_file),
                         p->compat_data, ".blacksmith-c2-ngx-cert-prev");

    const char *allow_mac = bs_os_getenv("BLACKSMITH_ALLOW_WINEMAC");
    int want_gfx = (!is_install_verb && (!allow_mac || strcmp(allow_mac, "1") != 0) &&
                    bs_os_path_exists(st->user_reg)) ? 1 : 0;
    int want_ngx = (!is_install_verb && plan->dlss_active && bs_os_path_exists(st->sys_reg)) ? 1 : 0;
    if (want_gfx || want_ngx || plan->reg_count > 0u) {
        bs_runner_kill_wineserver_fast(p);
    }

    if (want_gfx) {
        char rhs[48];
        if (snprintf(rhs, sizeof(rhs), "\"%s\"", p->gfx_drv) < (int)sizeof(rhs) &&
            bs_shopkeep_reg_upsert(st->user_reg, "Software\\\\Wine\\\\Drivers", "Graphics", rhs,
                                   st->gfx_prev_file) == BS_REG_OK) {
            st->gfx_staged = 1;
        }
    }

    if (want_ngx) {
        for (uint32_t i = 0u; i < BS_RUNNER_NGX_REG_COUNT; i++) {
            if (bs_shopkeep_reg_upsert(st->sys_reg, kNgxRegEntries[i].sec, kNgxRegEntries[i].key,
                                       kNgxRegEntries[i].rhs, st->ngx_prev_files[i]) == BS_REG_OK) {
                st->ngx_staged_mask |= (1u << i);
            }
        }
        if (plan->ngx_cert_path[0] && bs_os_path_exists(plan->ngx_cert_path)) {
            if (bs_shopkeep_reg_seed_ngx_root_json_ex(st->sys_reg, plan->ngx_cert_path,
                                                      st->ngx_cert_prev_file,
                                                      st->ngx_cert_sec,
                                                      sizeof(st->ngx_cert_sec)) == BS_REG_OK) {
                st->ngx_cert_staged = 1;
            }
        }
    }

    for (uint32_t i = 0u; i < plan->reg_count; i++) {
        const char *rp = plan->reg_ops[i].is_system_reg ? st->sys_reg : st->user_reg;
        if (bs_os_path_exists(rp)) {
            (void)bs_shopkeep_reg_upsert(rp, plan->reg_ops[i].section,
                                         plan->reg_ops[i].value_name, plan->reg_ops[i].value_rhs, NULL);
        }
    }
}

static int vc140_dir_is_split(const char *dir) {
    bs_os_stat_t st;
    if (bs_os_stat(dir, &st) != 0 || !st.is_dir) return 0;
    int has_native = 0, has_builtin = 0;
    for (size_t i = 0u; i < 11u; i++) {
        char fp[512];
        if (bs_runner_join(fp, sizeof(fp), dir, kVc140Dlls[i]) != 0) continue;
        bs_os_file_t *f = bs_os_file_open(fp, BS_OS_FILE_READ);
        if (!f) continue;
        char sig[16];
        int is_bi = 0;
        if (bs_os_file_seek(f, 64, BS_OS_SEEK_SET) == 0 &&
            bs_os_file_read(f, sig, 16u) == 16u &&
            bs_mem_cmp(sig, "Wine builtin DLL", 16u) == 0) {
            is_bi = 1;
        }
        (void)bs_os_file_close(f);
        if (is_bi) has_builtin = 1;
        else has_native = 1;
        if (has_native && has_builtin) return 1;
    }
    return 0;
}

int bs_runner_detect_vc140_split(const char *pfx_dir) {
    if (!pfx_dir || !pfx_dir[0]) return 0;
    char d[512];
    if (bs_runner_join(d, sizeof(d), pfx_dir, "drive_c/windows/system32") == 0 && vc140_dir_is_split(d)) {
        return 1;
    }
    if (bs_runner_join(d, sizeof(d), pfx_dir, "drive_c/windows/syswow64") == 0 && vc140_dir_is_split(d)) {
        return 1;
    }
    return 0;
}

static int file_is_macho(const char *path) {
    uint8_t m[4];
    if (bs_os_read_prefix(path, m, 4u) != 4u) return 0;
    uint32_t v = (uint32_t)m[0] | ((uint32_t)m[1] << 8u) | ((uint32_t)m[2] << 16u) | ((uint32_t)m[3] << 24u);
    return (v == 0xFEEDFACFu || v == 0xCFFAEDFEu || v == 0xCAFEBABEu || v == 0xBEBAFECAu) ? 1 : 0;
}

static int link_unix_so_cb(const char *entry_name, const char *full_path, void *user_ctx) {
    const char *macos_dir = (const char *)user_ctx;
    if (strcmp(entry_name, "wine") == 0 || strcmp(entry_name, "wine.app") == 0) return 0;
    char dst[512];
    if (bs_runner_join(dst, sizeof(dst), macos_dir, entry_name) == 0) {
        (void)bs_os_symlink(full_path, dst, 1);
    }
    return 0;
}

static void symlink_runner_tree(const bs_runner_paths_t *p, const char *wrap_root,
                                const char *unix_dst) {
    static const char *const kRelDirs[6] = {
        "bin", "share", "lib/aarch64",
        "lib/wine/aarch64-windows", "lib/wine/i386-windows", "lib/wine/x86_64-windows",
    };
    for (size_t i = 0u; i < 6u; i++) {
        char src[512], dst[512];
        if (bs_runner_join(src, sizeof(src), p->runner_root, kRelDirs[i]) == 0 &&
            bs_runner_join(dst, sizeof(dst), wrap_root, kRelDirs[i]) == 0 &&
            bs_os_path_exists(src)) {
            (void)bs_os_symlink(src, dst, 1);
        }
    }
    char unix_src[512];
    if (bs_runner_join(unix_src, sizeof(unix_src), p->runner_root, "lib/wine/aarch64-unix") == 0) {
        (void)bs_os_dir_scan(unix_src, ".so", link_unix_so_cb, (void *)unix_dst);
    }
    /* Always redirect Blacksmith UnixLibs in the wrapper to our canonical build/drv paths. */
    char ovr_src[512];
    if (p->drv_dir[0] &&
        bs_runner_join(ovr_src, sizeof(ovr_src), p->drv_dir, "aarch64-unix/wineblacksmith.so") == 0) {
        symlink_if_exists(ovr_src, unix_dst, "wineblacksmith.so");
    }
    if (p->build_dir[0] &&
        bs_runner_join(ovr_src, sizeof(ovr_src), p->build_dir, "bs_forge_ingress.so") == 0) {
        symlink_if_exists(ovr_src, unix_dst, "bs_forge_ingress.so");
    }
    if (p->build_dir[0] &&
        bs_runner_join(ovr_src, sizeof(ovr_src), p->build_dir, "blacksmith.bsmith") == 0) {
        symlink_if_exists(ovr_src, unix_dst, "blacksmith.bsmith");
    }
}

static int prepare_bundle_game_icon(bs_runner_paths_t *p, const char *target_exe,
                                    const char *wine_app, int *out_has_icns) {
    *out_has_icns = 0;
    if (!target_exe || !target_exe[0]) return 0;
    char res_dir[512], ico_path[512], icns_path[512];
    if (bs_runner_join(res_dir, sizeof(res_dir), wine_app, "Contents/Resources") != 0 ||
        bs_runner_join(ico_path, sizeof(ico_path), res_dir, "AppIcon.ico") != 0 ||
        bs_runner_join(icns_path, sizeof(icns_path), res_dir, "AppIcon.icns") != 0 ||
        bs_os_mkdir_p(res_dir) != 0) {
        return 0;
    }
    int ico_rc = bs_shopkeep_pe_extract_icon_ico(target_exe, ico_path);
    if (ico_rc < 0) return 0;
    int icns_chg = 0;
    if (ico_rc > 0 || !bs_os_path_exists(icns_path)) {
        const char *sips_argv[8] = {
            "/usr/bin/sips", "-s", "format", "icns", ico_path, "--out", icns_path, NULL
        };
        if (bs_os_run_quiet(sips_argv) == 0 && bs_os_path_exists(icns_path)) icns_chg = 1;
    }
    if (bs_os_path_exists(icns_path)) {
        *out_has_icns = 1;
        bs_runner_str_copy(p->game_icon_path, sizeof(p->game_icon_path), icns_path);
    } else {
        bs_runner_str_copy(p->game_icon_path, sizeof(p->game_icon_path), ico_path);
    }
    return icns_chg;
}

void bs_runner_prepare_game_icon_fallback(bs_runner_paths_t *p, const char *target_exe) {
    if (!p || p->game_icon_path[0] || !target_exe || !target_exe[0] || !p->compat_data[0]) return;
    char app_dir[512], ico_path[512];
    if (bs_runner_join(app_dir, sizeof(app_dir), p->compat_data, ".blacksmith-app") != 0 ||
        bs_runner_join(ico_path, sizeof(ico_path), app_dir, "game_icon.ico") != 0 ||
        bs_os_mkdir_p(app_dir) != 0) {
        return;
    }
    if (bs_shopkeep_pe_extract_icon_ico(target_exe, ico_path) >= 0) {
        bs_runner_str_copy(p->game_icon_path, sizeof(p->game_icon_path), ico_path);
    }
}

int bs_runner_prepare_gamemode_bundle(bs_runner_paths_t *p, const char *target_exe) {
    if (!p->compat_data[0] || !p->loader_path[0] || !file_is_macho(p->loader_path)) return 0;
    const char *gname = "Blacksmith Game";
    if (p->install_path[0]) {
        const char *bn = strrchr(p->install_path, '/');
        if (bn && bn[1]) gname = bn + 1;
    } else if (target_exe && target_exe[0]) {
        const char *bn = strrchr(target_exe, '/');
        if (bn && bn[1]) gname = bn + 1;
    }
    char safe[64];
    size_t si = 0u;
    for (size_t i = 0u; gname[i] && si + 1u < sizeof(safe); i++) {
        char c = gname[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == ' ' || c == '-' || c == '_') {
            safe[si++] = c;
        }
    }
    safe[si] = '\0';
    if (!safe[0]) bs_runner_str_copy(safe, sizeof(safe), "BlacksmithGame");

    char wrap_root[512], unix_dir[512], wine_app[512], macos_dir[512];
    char plist_path[512], wine_dst[512], sig_path[512];
    if (bs_runner_join(wrap_root, sizeof(wrap_root), p->compat_data, ".blacksmith-app/runner") != 0 ||
        bs_runner_join(unix_dir, sizeof(unix_dir), wrap_root, "lib/wine/aarch64-unix") != 0 ||
        bs_runner_join(wine_app, sizeof(wine_app), unix_dir, "wine.app") != 0 ||
        bs_runner_join(macos_dir, sizeof(macos_dir), wine_app, "Contents/MacOS") != 0 ||
        bs_runner_join(plist_path, sizeof(plist_path), wine_app, "Contents/Info.plist") != 0 ||
        bs_runner_join(wine_dst, sizeof(wine_dst), macos_dir, "wine") != 0 ||
        bs_runner_join(sig_path, sizeof(sig_path), wine_app, "Contents/_CodeSignature/CodeResources") != 0) {
        return 0;
    }
    if (bs_os_mkdir_p(macos_dir) != 0) return 0;
    if (p->runner_root[0]) symlink_runner_tree(p, wrap_root, unix_dir);

    int has_icns = 0;
    int icon_chg = prepare_bundle_game_icon(p, target_exe, wine_app, &has_icns);

    char safe_id[64];
    bs_runner_sanitize_id(p->app_id, safe_id, sizeof(safe_id));

    char plist[1024];
    int pn = snprintf(plist, sizeof(plist),
                      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                      "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
                      "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
                      "<plist version=\"1.0\"><dict>\n"
                      "  <key>CFBundleName</key><string>%s</string>\n"
                      "  <key>CFBundleIdentifier</key><string>com.blacksmith.game.%s</string>\n"
                      "  <key>CFBundleExecutable</key><string>wine</string>\n"
                      "%s"
                      "  <key>CFBundlePackageType</key><string>APPL</string>\n"
                      "  <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>\n"
                      "  <key>LSApplicationCategoryType</key><string>public.app-category.games</string>\n"
                      "  <key>LSSupportsGameMode</key><true/>\n"
                      "  <key>LSUIElement</key><true/>\n"
                      "  <key>NSHighResolutionCapable</key><true/>\n"
                      "</dict></plist>\n",
                      safe, safe_id,
                      has_icns ? "  <key>CFBundleIconFile</key><string>AppIcon</string>\n" : "");
    if (pn <= 0 || (size_t)pn >= sizeof(plist)) return 0;
    int plist_chg = write_if_differs(plist_path, plist, (size_t)pn);
    if (plist_chg < 0) return 0;

    int bin_chg = copy_if_size_differs(p->loader_path, wine_dst);
    if (bin_chg < 0) return 0;
    (void)bs_os_chmod(wine_dst, 0755u);
    if (!bs_os_path_executable(wine_dst)) return 0;

    if (plist_chg > 0 || bin_chg > 0 || icon_chg > 0 || !bs_os_path_exists(sig_path)) {
        const char *cs_argv[6] = { "/usr/bin/codesign", "--force", "--sign", "-", wine_app, NULL };
        if (bs_os_run_quiet(cs_argv) != 0) return 0;
    }

    bs_runner_str_copy(p->exec_loader, sizeof(p->exec_loader), wine_dst);
    return 1;
}

void bs_runner_unwind_staging(const bs_runner_paths_t *p, bs_runner_stage_state_t *st) {
    if (st->staged_count > 0u || st->gfx_staged || st->ngx_staged_mask != 0u ||
        st->ngx_cert_staged || st->steam_shim_ready) {
        bs_runner_kill_wineserver_fast(p);
    }
    for (uint32_t i = st->staged_count; i > 0u; i--) {
        const char *dst = st->staged_paths[i - 1u];
        char bak[560];
        if (snprintf(bak, sizeof(bak), "%s.blacksmith-c2-orig", dst) < (int)sizeof(bak) &&
            bs_os_path_exists(bak)) {
            (void)bs_os_rename(bak, dst);
        } else {
            bs_os_stat_t lst;
            if (bs_os_lstat(dst, &lst) == 0) (void)bs_os_unlink(dst);
        }
    }
    st->staged_count = 0u;

    if (st->gfx_staged && st->user_reg[0] && st->gfx_prev_file[0]) {
        (void)bs_shopkeep_reg_restore_value(st->user_reg, "Software\\\\Wine\\\\Drivers",
                                            "Graphics", st->gfx_prev_file);
        st->gfx_staged = 0;
    }
    if (st->ngx_cert_staged && st->sys_reg[0] && st->ngx_cert_sec[0] && st->ngx_cert_prev_file[0]) {
        (void)bs_shopkeep_reg_restore_value(st->sys_reg, st->ngx_cert_sec, "Blob",
                                            st->ngx_cert_prev_file);
        st->ngx_cert_staged = 0;
    }
    if (st->ngx_staged_mask != 0u && st->sys_reg[0]) {
        for (uint32_t i = BS_RUNNER_NGX_REG_COUNT; i > 0u; i--) {
            uint32_t idx = i - 1u;
            if ((st->ngx_staged_mask & (1u << idx)) != 0u && st->ngx_prev_files[idx][0]) {
                (void)bs_shopkeep_reg_restore_value(st->sys_reg, kNgxRegEntries[idx].sec,
                                                    kNgxRegEntries[idx].key,
                                                    st->ngx_prev_files[idx]);
            }
        }
        st->ngx_staged_mask = 0u;
    }
    if (p->reg_base[0]) {
        char rf[320];
        if (snprintf(rf, sizeof(rf), "%s.display", p->reg_base) < (int)sizeof(rf)) (void)bs_os_unlink(rf);
        if (snprintf(rf, sizeof(rf), "%s.cursor", p->reg_base) < (int)sizeof(rf))  (void)bs_os_unlink(rf);
    }
}
