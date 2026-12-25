/*
 * Blacksmith/shopkeep/runner/src/bs_shopkeep_runner_profile.c
 * Proton-compatible `steamuser` profile normalization for Steam Auto-Cloud:
 *   1. Sandboxes Wine's 7 `$HOME` symlinks inside `drive_c/users/steamuser/`
 *      into prefix-local directories (never following or deleting host targets).
 *   2. Merges pre-populated Steam Auto-Cloud XP directories into Vista+
 *      canonical paths and installs exact Proton relative junctions.
 *   3. Safely migrates legacy `<host_user>` prefixes into `steamuser` with
 *      no-clobber semantics and updates stale `user.reg` Shell Folders / TEMP.
 *
 * ZERO mutable globals (Gate A6a), ZERO raw libc mem/file primitives (Gate A21),
 * ZERO stdout/stderr calls (Gate A27 [F-LOG]), ZERO Forge/Core/OS deps outside Bellows.
 */
#include "bs_shopkeep_runner_internal.h"

#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include <stdio.h>
#include <string.h>

#define BS_PROFILE_MAX_DEPTH     24u
#define BS_PROFILE_REG_MAX_BYTES (32u * 1024u * 1024u)

typedef enum profile_merge_mode {
    PROFILE_MERGE_PREFER_NEWER = 0,
    PROFILE_MERGE_NO_CLOBBER   = 1,
} profile_merge_mode_t;

typedef struct steam_junction_spec {
    const char *xp_rel;
    const char *vista_rel;
    const char *link_target;
} steam_junction_spec_t;

typedef struct profile_reg_entry {
    const char *sec;
    const char *key;
    const char *rhs;
} profile_reg_entry_t;

typedef struct profile_merge_ctx {
    const char          *dst_dir;
    profile_merge_mode_t mode;
    uint32_t             depth;
} profile_merge_ctx_t;

static const char *const kSandboxDirs[7] = {
    "Desktop", "Documents", "Downloads", "Music", "Pictures", "Videos",
    "AppData/Roaming/Microsoft/Windows/Templates",
};

static const char *const kSteamBaseDirs[5] = {
    "AppData/Local", "AppData/LocalLow", "AppData/Roaming",
    "AppData/Local/Temp", "Documents",
};

static const steam_junction_spec_t kSteamJunctions[3] = {
    { "Local Settings/Application Data", "AppData/Local",   "../AppData/Local"  },
    { "Application Data",                "AppData/Roaming", "./AppData/Roaming" },
    { "My Documents",                    "Documents",       "./Documents"       },
};

static const profile_reg_entry_t kSteamUserRegEntries[10] = {
    { "Software\\\\Microsoft\\\\Windows\\\\CurrentVersion\\\\Explorer\\\\Shell Folders",
      "Personal",      "\"C:\\\\users\\\\steamuser\\\\Documents\"" },
    { "Software\\\\Microsoft\\\\Windows\\\\CurrentVersion\\\\Explorer\\\\Shell Folders",
      "Favorites",     "\"C:\\\\users\\\\steamuser\\\\Favorites\"" },
    { "Software\\\\Microsoft\\\\Windows\\\\CurrentVersion\\\\Explorer\\\\Shell Folders",
      "AppData",       "\"C:\\\\users\\\\steamuser\\\\AppData\\\\Roaming\"" },
    { "Software\\\\Microsoft\\\\Windows\\\\CurrentVersion\\\\Explorer\\\\Shell Folders",
      "Local AppData", "\"C:\\\\users\\\\steamuser\\\\AppData\\\\Local\"" },
    { "Software\\\\Microsoft\\\\Windows\\\\CurrentVersion\\\\Explorer\\\\Shell Folders",
      "Desktop",       "\"C:\\\\users\\\\steamuser\\\\Desktop\"" },
    { "Software\\\\Microsoft\\\\Windows\\\\CurrentVersion\\\\Explorer\\\\Shell Folders",
      "My Music",      "\"C:\\\\users\\\\steamuser\\\\Music\"" },
    { "Software\\\\Microsoft\\\\Windows\\\\CurrentVersion\\\\Explorer\\\\Shell Folders",
      "My Pictures",   "\"C:\\\\users\\\\steamuser\\\\Pictures\"" },
    { "Software\\\\Microsoft\\\\Windows\\\\CurrentVersion\\\\Explorer\\\\Shell Folders",
      "My Videos",     "\"C:\\\\users\\\\steamuser\\\\Videos\"" },
    { "Environment", "TEMP", "\"C:\\\\users\\\\steamuser\\\\AppData\\\\Local\\\\Temp\"" },
    { "Environment", "TMP",  "\"C:\\\\users\\\\steamuser\\\\AppData\\\\Local\\\\Temp\"" },
};

static int dir_has_any_cb(const char *entry_name, const char *full_path, void *user_ctx) {
    (void)entry_name;
    (void)full_path;
    (void)user_ctx;
    return 1;
}

static int profile_dir_is_empty(const char *dir_path) {
    return (bs_os_dir_scan_all(dir_path, dir_has_any_cb, NULL) == 0) ? 1 : 0;
}

static void profile_mkdir_parent(const char *path) {
    const char *sl = strrchr(path, '/');
    if (!sl || sl == path) return;
    char par[1024];
    size_t n = (size_t)(sl - path);
    if (n >= sizeof(par)) return;
    (void)bs_mem_copy(NULL, par, sizeof(par), path, n);
    par[n] = '\0';
    (void)bs_os_mkdir_p(par);
}

static void profile_merge_symlink(const char *src_path, const char *dst_path,
                                  profile_merge_mode_t mode) {
    char target[1024];
    if (bs_os_readlink(src_path, target, sizeof(target)) != 0) return;
    /* Never follow or copy external absolute symlinks (e.g. Wine $HOME links). */
    if (target[0] == '/') {
        if (mode == PROFILE_MERGE_NO_CLOBBER) (void)bs_os_unlink(src_path);
        return;
    }
    bs_os_stat_t dst_lst;
    if (bs_os_lstat(dst_path, &dst_lst) != 0) {
        (void)bs_os_rename(src_path, dst_path);
        return;
    }
    if (dst_lst.is_symlink) {
        char dst_tgt[1024];
        if (bs_os_readlink(dst_path, dst_tgt, sizeof(dst_tgt)) == 0 &&
            strcmp(dst_tgt, target) == 0) {
            (void)bs_os_unlink(src_path);
        }
    }
}

static void profile_merge_file(const char *src_path, const bs_os_stat_t *src_st,
                               const char *dst_path, profile_merge_mode_t mode) {
    bs_os_stat_t dst_st;
    if (bs_os_lstat(dst_path, &dst_st) != 0) {
        (void)bs_os_rename(src_path, dst_path);
        return;
    }
    if (mode == PROFILE_MERGE_NO_CLOBBER || dst_st.is_dir || dst_st.is_symlink) return;
    if (src_st->mtime_sec > dst_st.mtime_sec) {
        (void)bs_os_rename(src_path, dst_path);
    } else {
        (void)bs_os_unlink(src_path);
    }
}

static void profile_merge_dir(const char *src_dir, const char *dst_dir,
                              profile_merge_mode_t mode, uint32_t depth);

static int profile_merge_entry_cb(const char *entry_name, const char *src_path, void *user_ctx) {
    const profile_merge_ctx_t *ctx = (const profile_merge_ctx_t *)user_ctx;
    char dst_path[1024];
    if (bs_runner_join(dst_path, sizeof(dst_path), ctx->dst_dir, entry_name) != 0) return 0;

    bs_os_stat_t src_lst;
    if (bs_os_lstat(src_path, &src_lst) != 0) return 0;
    if (src_lst.is_symlink) {
        profile_merge_symlink(src_path, dst_path, ctx->mode);
        return 0;
    }
    if (src_lst.is_dir) {
        bs_os_stat_t dst_lst;
        int dst_exists = (bs_os_lstat(dst_path, &dst_lst) == 0) ? 1 : 0;
        if (!dst_exists) {
            if (bs_os_mkdir_p(dst_path) != 0) return 0;
        } else if (dst_lst.is_symlink) {
            char dst_tgt[1024];
            bs_os_stat_t dst_st;
            if (bs_os_readlink(dst_path, dst_tgt, sizeof(dst_tgt)) != 0 ||
                dst_tgt[0] == '/' || strstr(dst_tgt, "..") != NULL ||
                bs_os_stat(dst_path, &dst_st) != 0 || !dst_st.is_dir) {
                return 0;
            }
        } else if (!dst_lst.is_dir) {
            return 0;
        }
        profile_merge_dir(src_path, dst_path, ctx->mode, ctx->depth + 1u);
        if (profile_dir_is_empty(src_path)) (void)bs_os_remove_tree(src_path);
        return 0;
    }
    profile_merge_file(src_path, &src_lst, dst_path, ctx->mode);
    return 0;
}

static void profile_merge_dir(const char *src_dir, const char *dst_dir,
                              profile_merge_mode_t mode, uint32_t depth) {
    if (depth >= BS_PROFILE_MAX_DEPTH) return;
    profile_merge_ctx_t ctx = { dst_dir, mode, depth };
    (void)bs_os_dir_scan_all(src_dir, profile_merge_entry_cb, &ctx);
}

static void sandbox_steamuser_home_links(const char *su_dir) {
    for (size_t i = 0u; i < 7u; i++) {
        char path[1024];
        if (bs_runner_join(path, sizeof(path), su_dir, kSandboxDirs[i]) != 0) continue;
        bs_os_stat_t lst;
        if (bs_os_lstat(path, &lst) != 0) {
            (void)bs_os_mkdir_p(path);
            continue;
        }
        if (lst.is_symlink) {
            char target[1024];
            if (bs_os_readlink(path, target, sizeof(target)) == 0 && target[0] == '/') {
                if (bs_os_unlink(path) == 0) (void)bs_os_mkdir_p(path);
            }
        }
    }
}

static void ensure_steamuser_junctions(const char *su_dir) {
    for (size_t i = 0u; i < 5u; i++) {
        char dir[1024];
        if (bs_runner_join(dir, sizeof(dir), su_dir, kSteamBaseDirs[i]) == 0) {
            (void)bs_os_mkdir_p(dir);
        }
    }
    for (size_t i = 0u; i < 3u; i++) {
        const steam_junction_spec_t *sp = &kSteamJunctions[i];
        char src[1024], dst[1024];
        if (bs_runner_join(src, sizeof(src), su_dir, sp->xp_rel) != 0 ||
            bs_runner_join(dst, sizeof(dst), su_dir, sp->vista_rel) != 0) {
            continue;
        }
        profile_mkdir_parent(src);
        (void)bs_os_mkdir_p(dst);

        bs_os_stat_t lst;
        if (bs_os_lstat(src, &lst) != 0) {
            (void)bs_os_symlink(sp->link_target, src, 0);
            continue;
        }
        if (lst.is_symlink) {
            char cur[1024];
            if (bs_os_readlink(src, cur, sizeof(cur)) == 0 && strcmp(cur, sp->link_target) == 0) {
                continue;
            }
            if (bs_os_unlink(src) == 0) (void)bs_os_symlink(sp->link_target, src, 0);
            continue;
        }
        if (!lst.is_dir) continue;

        profile_merge_dir(src, dst, PROFILE_MERGE_PREFER_NEWER, 0u);
        if (profile_dir_is_empty(src) && bs_os_remove_tree(src) == 0) {
            (void)bs_os_symlink(sp->link_target, src, 0);
        }
    }
}

static int buf_contains_ci(const char *buf, size_t len, const char *needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0u || len < nlen) return 0;
    char c0 = needle[0];
    char c0_lo = (c0 >= 'A' && c0 <= 'Z') ? (char)(c0 + ('a' - 'A')) : c0;
    char c0_hi = (c0 >= 'a' && c0 <= 'z') ? (char)(c0 - ('a' - 'A')) : c0;
    size_t limit = len - nlen;
    for (size_t i = 0u; i <= limit; i++) {
        if ((buf[i] == c0_lo || buf[i] == c0_hi) && strncasecmp(buf + i, needle, nlen) == 0) {
            return 1;
        }
    }
    return 0;
}

static void fixup_legacy_user_reg(const bs_runner_paths_t *p, const char *host_user) {
    char user_reg[1024], needle[160];
    if (bs_runner_join(user_reg, sizeof(user_reg), p->pfx_dir, "user.reg") != 0) return;
    if (snprintf(needle, sizeof(needle), "\\\\users\\\\%s\\\\", host_user) >= (int)sizeof(needle)) {
        return;
    }
    size_t len = 0u;
    char *buf = (char *)bs_os_read_file_alloc(NULL, user_reg, BS_PROFILE_REG_MAX_BYTES, &len);
    if (!buf) return;
    int has_legacy = buf_contains_ci(buf, len, needle);
    bs_mem_host_free(NULL, buf);
    if (!has_legacy) return;

    bs_runner_kill_wineserver_fast(p);
    bs_reg_upsert_item_t items[10];
    for (size_t i = 0u; i < 10u; i++) {
        items[i].section    = kSteamUserRegEntries[i].sec;
        items[i].value_name = kSteamUserRegEntries[i].key;
        items[i].value_rhs  = kSteamUserRegEntries[i].rhs;
    }
    (void)bs_shopkeep_reg_upsert_batch(user_reg, items, 10u);
}

static int host_user_is_safe(const char *name) {
    if (!name || !name[0] || strcasecmp(name, "steamuser") == 0) return 0;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return 0;
    if (strchr(name, '/') != NULL || strchr(name, '\\') != NULL) return 0;
    return 1;
}

static void migrate_legacy_host_user(const bs_runner_paths_t *p, const char *users_dir,
                                     const char *su_dir) {
    const char *host_user = bs_os_getenv("USER");
    if (!host_user_is_safe(host_user)) return;

    char leg_dir[1024];
    if (bs_runner_join(leg_dir, sizeof(leg_dir), users_dir, host_user) == 0) {
        bs_os_stat_t lst;
        if (bs_os_lstat(leg_dir, &lst) == 0 && !lst.is_symlink && lst.is_dir) {
            char rp_leg[1024], rp_su[1024];
            int same = (bs_os_realpath(leg_dir, rp_leg, sizeof(rp_leg)) == 0 &&
                        bs_os_realpath(su_dir, rp_su, sizeof(rp_su)) == 0 &&
                        strcmp(rp_leg, rp_su) == 0) ? 1 : 0;
            if (!same) {
                profile_merge_dir(leg_dir, su_dir, PROFILE_MERGE_NO_CLOBBER, 0u);
                if (profile_dir_is_empty(leg_dir) && bs_os_remove_tree(leg_dir) == 0) {
                    (void)bs_os_symlink("steamuser", leg_dir, 0);
                }
            }
        }
    }
    fixup_legacy_user_reg(p, host_user);
}

void bs_runner_prepare_steamuser_profile(const bs_runner_paths_t *p) {
    if (!p || !p->pfx_dir[0]) return;
    char users_dir[1024], su_dir[1024];
    if (bs_runner_join(users_dir, sizeof(users_dir), p->pfx_dir, "drive_c/users") != 0 ||
        bs_runner_join(su_dir, sizeof(su_dir), users_dir, "steamuser") != 0) {
        return;
    }
    if (bs_os_mkdir_p(su_dir) != 0) return;

    sandbox_steamuser_home_links(su_dir);
    ensure_steamuser_junctions(su_dir);
    migrate_legacy_host_user(p, users_dir, su_dir);
}
