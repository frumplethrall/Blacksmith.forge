/*
 * Blacksmith/shopkeep/runner/src/bs_shopkeep_runner_env.c
 * Data/cache layout resolution, legacy cache migration, display-seed execution,
 * and clean save/apply/restore direct environment construction (zero NOTPROTON_ENV_*).
 *
 * ZERO mutable globals (Gate A6a), ZERO raw libc mem/file primitives (Gate A21),
 * ZERO Forge/Core/OS dependencies outside Bellows (Gate A27).
 */
#include "bs_shopkeep_runner_internal.h"
#include "bs_shopkeep_hotkeys.h"

#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef struct dev_flag_bool_spec {
    const char *key;
    size_t      key_len;
    size_t      field_off;
} dev_flag_bool_spec_t;

static const dev_flag_bool_spec_t kDevFlagBools[4] = {
    { "BS_CORE_STRICT",               14u, offsetof(bs_runner_dev_flags_t, core_strict)          },
    { "BS_CORE_STRICT_COMP_BARRIERS", 28u, offsetof(bs_runner_dev_flags_t, strict_comp_barriers) },
    { "MTL_DEBUG_LAYER",              15u, offsetof(bs_runner_dev_flags_t, metal_validation)     },
    { "BLACKSMITH_CAPTURE",           18u, offsetof(bs_runner_dev_flags_t, nibbler_capture)      },
};

static int resolve_dev_flags_path(const char *app_data_dir, int strict_app_root,
                                  char *out, size_t cap) {
    out[0] = '\0';
    const char *env_conf = bs_os_getenv("BLACKSMITH_DEV_FLAGS_CONF");
    if (env_conf && env_conf[0]) {
        if (!bs_os_path_exists(env_conf)) return -1;
        bs_runner_str_copy(out, cap, env_conf);
        return 0;
    }
    bs_config_paths_t ov, cfg;
    (void)bs_mem_zero(NULL, &ov, sizeof(ov));
    if (app_data_dir && app_data_dir[0]) {
        bs_runner_str_copy(ov.dirs[BS_CONFIG_DIR_BLACKSMITH], sizeof(ov.dirs[0]), app_data_dir);
        if (strict_app_root) {
            (void)bs_runner_join(ov.config_file, sizeof(ov.config_file),
                                 app_data_dir, "Config/blacksmith.conf");
        }
    }
    char c1[560], c2[560];
    c1[0] = '\0';
    c2[0] = '\0';
    if (bs_shopkeep_config_resolve(&ov, &cfg) == BS_CONFIG_OK) {
        const char *cdir = bs_shopkeep_config_get_dir(&cfg, BS_CONFIG_DIR_CONFIG);
        const char *bdir = bs_shopkeep_config_get_dir(&cfg, BS_CONFIG_DIR_BLACKSMITH);
        if (cdir[0]) (void)bs_runner_join(c1, sizeof(c1), cdir, "dev_flags.conf");
        if (bdir[0]) (void)bs_runner_join(c2, sizeof(c2), bdir, "dev_flags.conf");
    }
    const char *cands[2] = { c1, c2 };
    for (size_t i = 0u; i < 2u; i++) {
        bs_os_stat_t st;
        if (cands[i][0] && bs_os_stat(cands[i], &st) == 0 && !st.is_dir) {
            bs_runner_str_copy(out, cap, cands[i]);
            return 0;
        }
    }
    return -1;
}

static void parse_dev_flag_line(const char *line, size_t llen, bs_runner_dev_flags_t *out) {
    if (llen == 0u || line[0] == '#') return;
    static const char kEq = '=';
    const char *eq = (const char *)bs_mem_find(line, (uint64_t)llen, &kEq, 1u);
    if (!eq) return;
    size_t klen = (size_t)(eq - line);
    const char *vs = eq + 1;
    const char *ve = line + llen;
    while (vs < ve && (*vs == ' ' || *vs == '\t')) vs++;
    while (ve > vs && (ve[-1] == ' ' || ve[-1] == '\t' || ve[-1] == '\r')) ve--;
    size_t vlen = (size_t)(ve - vs);

    for (size_t i = 0u; i < 4u; i++) {
        if (klen == kDevFlagBools[i].key_len && strncmp(line, kDevFlagBools[i].key, klen) == 0) {
            uint32_t *dst = (uint32_t *)((uint8_t *)out + kDevFlagBools[i].field_off);
            *dst = (vlen > 0u && vs[0] == '1') ? 1u : 0u;
            return;
        }
    }
    if (klen == 17u && strncmp(line, "BLACKSMITH_TEMPER", 17u) == 0) {
        if (vlen >= sizeof(out->temper_override)) vlen = sizeof(out->temper_override) - 1u;
        if (vlen > 0u) (void)bs_mem_copy(NULL, out->temper_override, sizeof(out->temper_override), vs, vlen);
        out->temper_override[vlen] = '\0';
    }
}

void bs_runner_load_dev_flags(const char *app_data_dir, int strict_app_root,
                              bs_runner_dev_flags_t *out) {
    if (!out) return;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    char conf_path[512];
    if (resolve_dev_flags_path(app_data_dir, strict_app_root, conf_path, sizeof(conf_path)) != 0) return;

    size_t len = 0u;
    char *buf = (char *)bs_os_read_file_alloc(NULL, conf_path, 16384u, &len);
    if (!buf) return;
    size_t pos = 0u;
    while (pos < len) {
        size_t start = pos;
        while (pos < len && buf[pos] != '\n') pos++;
        parse_dev_flag_line(buf + start, pos - start, out);
        if (pos < len && buf[pos] == '\n') pos++;
    }
    bs_mem_host_free(NULL, buf);
}

static const char *const kVc140ForceBuiltin =
    "concrt140=b;msvcp140=b;msvcp140_1=b;msvcp140_2=b;msvcp140_atomic_wait=b;"
    "msvcp140_codecvt_ids=b;vcamp140=b;vccorlib140=b;vcomp140=b;vcruntime140=b;vcruntime140_1=b";

void bs_runner_str_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    if (n > 0u) (void)bs_mem_copy(NULL, dst, cap, src, n);
    dst[n] = '\0';
}

void bs_runner_sanitize_id(const char *src, char *dst, size_t cap) {
    if (!dst || cap == 0u) return;
    size_t wi = 0u;
    if (src) {
        for (size_t i = 0u; src[i] && wi + 1u < cap; i++) {
            char c = src[i];
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                (c >= '0' && c <= '9') || c == '-' || c == '_') {
                dst[wi++] = c;
            }
        }
    }
    dst[wi] = '\0';
    if (wi == 0u) bs_runner_str_copy(dst, cap, "0");
}

void bs_runner_strip_slashes(char *path) {
    if (!path) return;
    size_t n = strlen(path);
    while (n > 1u && path[n - 1u] == '/') path[--n] = '\0';
}

void bs_runner_canonicalize(char *path, size_t cap) {
    if (!path || !path[0] || cap == 0u) return;
    char rp[512];
    if (bs_os_realpath(path, rp, sizeof(rp)) == 0 && rp[0]) {
        bs_runner_str_copy(path, cap, rp);
        bs_runner_strip_slashes(path);
    }
}

int bs_runner_join(char *out, size_t cap, const char *base, const char *rel) {
    if (!out || cap == 0u || !rel || !rel[0]) return -1;
    if (rel[0] == '/') {
        bs_runner_str_copy(out, cap, rel);
        return 0;
    }
    if (!base || !base[0]) return -1;
    size_t blen = strlen(base);
    while (blen > 1u && base[blen - 1u] == '/') blen--;
    int n = snprintf(out, cap, "%.*s/%s", (int)blen, base, rel);
    if (n <= 0 || (size_t)n >= cap) {
        out[0] = '\0';
        return -1;
    }
    return 0;
}

static void runner_mkdir_parent(const char *file_path) {
    if (!file_path || !file_path[0]) return;
    const char *slash = strrchr(file_path, '/');
    if (!slash || slash == file_path) return;
    char dir[512];
    size_t n = (size_t)(slash - file_path);
    if (n >= sizeof(dir)) return;
    (void)bs_mem_copy(NULL, dir, sizeof(dir), file_path, n);
    dir[n] = '\0';
    (void)bs_os_mkdir_p(dir);
}

typedef struct legacy_pso_move_ctx {
    const char *cache_dir;
    int         had_error;
} legacy_pso_move_ctx_t;

static int migrate_pso_shard_cb(const char *entry_name, const char *full_path, void *user_ctx) {
    legacy_pso_move_ctx_t *ctx = (legacy_pso_move_ctx_t *)user_ctx;
    if (strncmp(entry_name, "blacksmith-pso", 14u) != 0) return 0;
    bs_os_stat_t st;
    if (bs_os_stat(full_path, &st) != 0 || st.is_dir) return 0;
    char dst[512];
    if (bs_runner_join(dst, sizeof(dst), ctx->cache_dir, entry_name) != 0) {
        ctx->had_error = 1;
        return 0;
    }
    if (!bs_os_path_exists(dst) && bs_os_rename(full_path, dst) != 0) {
        ctx->had_error = 1;
    }
    return 0;
}

static void migrate_legacy_caches(const bs_runner_paths_t *p) {
    if (!p->compat_data[0] || !p->data_dir[0]) return;
    char cache_dir[512];
    if (bs_runner_join(cache_dir, sizeof(cache_dir), p->data_dir, "Cache") != 0) return;

    const char *ev_pso = bs_os_getenv("BS_CORE_PSO_CACHE_PATH");
    const char *ev_leg = bs_os_getenv("MTLF_CORE_PSO_CACHE_PATH");
    if ((!ev_pso || !ev_pso[0]) && (!ev_leg || !ev_leg[0])) {
        char old_pso_dir[512], new_pso[512];
        bs_os_stat_t st;
        if (bs_runner_join(old_pso_dir, sizeof(old_pso_dir), p->compat_data, "blacksmith_shader_cache") == 0 &&
            bs_runner_join(new_pso, sizeof(new_pso), cache_dir, "blacksmith-pso.metallib") == 0 &&
            bs_os_stat(old_pso_dir, &st) == 0 && st.is_dir && !bs_os_path_exists(new_pso)) {
            (void)bs_os_mkdir_p(cache_dir);
            legacy_pso_move_ctx_t ctx = { cache_dir, 0 };
            if (bs_os_dir_scan(old_pso_dir, ".metallib", migrate_pso_shard_cb, &ctx) >= 0 &&
                !ctx.had_error) {
                (void)bs_os_remove_tree(old_pso_dir);
            }
        }
    }

    const char *ev_pfx = bs_os_getenv("MTLF_VK_PFX_CACHE_PATH");
    if (!ev_pfx || !ev_pfx[0]) {
        char old_pfx[512], new_pfx[512];
        bs_os_stat_t st;
        if (bs_runner_join(old_pfx, sizeof(old_pfx), p->compat_data, "blacksmith-pfx-patterns.bin") == 0 &&
            bs_runner_join(new_pfx, sizeof(new_pfx), cache_dir, "blacksmith-pfx-patterns.bin") == 0 &&
            bs_os_stat(old_pfx, &st) == 0 && !st.is_dir && !bs_os_path_exists(new_pfx)) {
            (void)bs_os_mkdir_p(cache_dir);
            (void)bs_os_rename(old_pfx, new_pfx);
        }
    }
}

void bs_runner_resolve_data_and_caches(bs_runner_paths_t *p) {
    const char *exp_data = bs_os_getenv("BLACKSMITH_DATA_DIR");
    if (!exp_data || !exp_data[0]) exp_data = bs_os_getenv("BS_DATA_DIR");
    if (exp_data && exp_data[0]) {
        bs_runner_str_copy(p->data_dir, sizeof(p->data_dir), exp_data);
        bs_runner_strip_slashes(p->data_dir);
    } else if (p->install_path[0]) {
        bs_os_stat_t st;
        if (bs_os_stat(p->install_path, &st) == 0 && st.is_dir &&
            bs_os_path_writable(p->install_path)) {
            (void)bs_runner_join(p->data_dir, sizeof(p->data_dir), p->install_path, "Blacksmith");
        }
    }
    if (!p->data_dir[0] && p->compat_data[0]) {
        (void)bs_runner_join(p->data_dir, sizeof(p->data_dir), p->compat_data, "Blacksmith");
    }

    const char *ev_pso = bs_os_getenv("BS_CORE_PSO_CACHE_PATH");
    const char *ev_lps = bs_os_getenv("MTLF_CORE_PSO_CACHE_PATH");
    if (ev_pso && ev_pso[0]) bs_runner_str_copy(p->pso_cache, sizeof(p->pso_cache), ev_pso);
    else if (ev_lps && ev_lps[0]) bs_runner_str_copy(p->pso_cache, sizeof(p->pso_cache), ev_lps);
    else if (p->data_dir[0]) (void)bs_runner_join(p->pso_cache, sizeof(p->pso_cache), p->data_dir, "Cache/blacksmith-pso.metallib");

    const char *ev_irc = bs_os_getenv("MTLF_VK_IR_CACHE_PATH");
    if (ev_irc && ev_irc[0]) bs_runner_str_copy(p->ir_cache, sizeof(p->ir_cache), ev_irc);
    else if (p->data_dir[0]) (void)bs_runner_join(p->ir_cache, sizeof(p->ir_cache), p->data_dir, "Cache/blacksmith-ir.bin");

    const char *ev_pfx = bs_os_getenv("MTLF_VK_PFX_CACHE_PATH");
    if (ev_pfx && ev_pfx[0]) bs_runner_str_copy(p->pfx_cache, sizeof(p->pfx_cache), ev_pfx);
    else if (p->data_dir[0]) (void)bs_runner_join(p->pfx_cache, sizeof(p->pfx_cache), p->data_dir, "Cache/blacksmith-pfx-patterns.bin");

    runner_mkdir_parent(p->pso_cache);
    runner_mkdir_parent(p->ir_cache);
    runner_mkdir_parent(p->pfx_cache);
    migrate_legacy_caches(p);

    const char *cap1 = bs_os_getenv("BLACKSMITH_CAPTURE");
    const char *cap2 = bs_os_getenv("Blacksmith_Capture");
    int env_cap_set = ((cap1 && cap1[0]) || (cap2 && cap2[0])) ? 1 : 0;
    int want_cap = ((cap1 && strcmp(cap1, "1") == 0) || (cap2 && strcmp(cap2, "1") == 0) ||
                    (!env_cap_set && p->dev_flags.nibbler_capture != 0u)) ? 1 : 0;
    if (want_cap) {
        const char *cdir = bs_os_getenv("BS_CAPTURE_DIR");
        if (!cdir || !cdir[0]) cdir = bs_os_getenv("MTLF_VK_CAPTURE_DIR");
        if (cdir && cdir[0]) {
            bs_runner_str_copy(p->capture_dir, sizeof(p->capture_dir), cdir);
            bs_runner_strip_slashes(p->capture_dir);
        } else if (p->data_dir[0]) {
            (void)bs_runner_join(p->capture_dir, sizeof(p->capture_dir), p->data_dir, "Nibbler");
        } else {
            bs_runner_str_copy(p->capture_dir, sizeof(p->capture_dir), "/tmp/blacksmith-capture");
        }
        (void)bs_os_mkdir_p(p->capture_dir);
    }
}

void bs_runner_seed_display(const bs_runner_paths_t *p) {
    if (!p->build_dir[0] || !p->reg_base[0]) return;
    char seed_bin[512];
    if (bs_runner_join(seed_bin, sizeof(seed_bin), p->build_dir, "bs_display_seed") != 0) return;
    if (!bs_os_path_executable(seed_bin)) return;
    const char *argv[3] = { seed_bin, p->reg_base, NULL };
    (void)bs_os_run_quiet(argv);
}

void bs_runner_env_init(bs_runner_env_list_t *el) {
    if (!el) return;
    (void)bs_mem_zero(NULL, el, sizeof(*el));
}

void bs_runner_env_destroy(bs_runner_env_list_t *el) {
    if (!el) return;
    for (uint32_t i = 0u; i < el->count; i++) {
        bs_mem_host_free(NULL, el->items[i]);
        el->items[i] = NULL;
    }
    el->count = 0u;
}

void bs_runner_env_add(bs_runner_env_list_t *el, const char *key, const char *val) {
    if (!el || !key || !key[0]) return;
    size_t klen = strlen(key);
    /* Special convention: val == NULL encodes "!KEY" meaning unset KEY before spawn. */
    size_t vlen = val ? strlen(val) : 0u;
    size_t cap = klen + vlen + 4u;
    char *entry = (char *)bs_mem_host_alloc(NULL, cap, 16u);
    if (!entry) return;
    int wr = val ? snprintf(entry, cap, "%s=%s", key, val)
                 : snprintf(entry, cap, "!%s", key);
    if (wr <= 0 || (size_t)wr >= cap) {
        bs_mem_host_free(NULL, entry);
        return;
    }
    for (uint32_t i = 0u; i < el->count; i++) {
        const char *it = el->items[i];
        const char *ek = (it[0] == '!') ? (it + 1) : it;
        size_t elen = (it[0] == '!') ? strlen(ek) : (size_t)(strchr(ek, '=') - ek);
        if (elen == klen && strncmp(ek, key, klen) == 0) {
            bs_mem_host_free(NULL, el->items[i]);
            el->items[i] = entry;
            return;
        }
    }
    if (el->count >= BS_RUNNER_MAX_ENV_KV) {
        bs_mem_host_free(NULL, entry);
        return;
    }
    el->items[el->count++] = entry;
    el->items[el->count]   = NULL;
}

void bs_runner_env_add_default(bs_runner_env_list_t *el, const char *key, const char *val) {
    const char *cur = bs_os_getenv(key);
    if (cur && cur[0]) return;
    bs_runner_env_add(el, key, val);
}

static void append_path_seg(char *dst, size_t cap, const char *seg) {
    if (!seg || !seg[0]) return;
    size_t cur = strlen(dst);
    size_t slen = strlen(seg);
    size_t need = (cur > 0u ? 1u : 0u) + slen + 1u;
    if (cur + need > cap) return;
    if (cur > 0u) dst[cur++] = ':';
    (void)bs_mem_copy(NULL, dst + cur, cap - cur, seg, slen + 1u);
}

static void append_ovr_seg(char *dst, size_t cap, const char *seg) {
    if (!seg || !seg[0]) return;
    size_t cur = strlen(dst);
    size_t slen = strlen(seg);
    size_t need = (cur > 0u ? 1u : 0u) + slen + 1u;
    if (cur + need > cap) return;
    if (cur > 0u) dst[cur++] = ';';
    (void)bs_mem_copy(NULL, dst + cur, cap - cur, seg, slen + 1u);
}

static void build_winedll_env(const bs_runner_paths_t *p, const bs_shelf_plan_t *plan,
                              const bs_runner_stage_state_t *st, int is_runinprefix,
                              bs_runner_env_list_t *el) {
    /*
     * Wine's WoW64 loader appends /i386-windows, /x86_64-windows, /aarch64-windows,
     * and /aarch64-unix automatically to each WINEDLLPATH root. Placing flat
     * 64-bit directories (e.g. Program Files (x86)/Steam or arm64ec/) in
     * WINEDLLPATH causes 32-bit processes to hit STATUS_INVALID_IMAGE_FORMAT
     * (0xc000007b) when loading builtin lsteamclient.dll. Only emit
     * architecture-compartmentalized roots here.
     */
    char dllpath[2048];
    dllpath[0] = '\0';
    if (!is_runinprefix) {
        if (p->dllpath_root[0]) {
            append_path_seg(dllpath, sizeof(dllpath), p->dllpath_root);
        } else if (st->gfx_staged && p->drv_dir[0]) {
            append_path_seg(dllpath, sizeof(dllpath), p->drv_dir);
        }
    }
    if (p->runner_root[0]) {
        char sub[512];
        if (bs_runner_join(sub, sizeof(sub), p->runner_root, "lib/wine") == 0) {
            append_path_seg(dllpath, sizeof(dllpath), sub);
        }
    }
    const char *user_dp = bs_os_getenv("WINEDLLPATH");
    if (user_dp && user_dp[0]) append_path_seg(dllpath, sizeof(dllpath), user_dp);
    if (dllpath[0]) bs_runner_env_add(el, "WINEDLLPATH", dllpath);

    if (is_runinprefix) return;

    char ovr[2048];
    ovr[0] = '\0';
    append_ovr_seg(ovr, sizeof(ovr), plan->overrides);
    if (st->gfx_staged) append_ovr_seg(ovr, sizeof(ovr), "winemac.drv=d");
    if (st->steam_shim_ready) append_ovr_seg(ovr, sizeof(ovr), "steamclient=n;steamclient64=n;lsteamclient=b");
    if (st->vc140_split_guarded) append_ovr_seg(ovr, sizeof(ovr), kVc140ForceBuiltin);
    const char *user_ovr = bs_os_getenv("WINEDLLOVERRIDES");
    if (user_ovr && user_ovr[0]) append_ovr_seg(ovr, sizeof(ovr), user_ovr);
    if (ovr[0]) bs_runner_env_add(el, "WINEDLLOVERRIDES", ovr);
}

static void derive_game_name(const bs_runner_paths_t *p, const char *target_exe,
                             char *out, size_t cap) {
    if (!out || cap == 0u) return;
    out[0] = '\0';
    if (p && p->install_path[0]) {
        char gpath[512];
        bs_runner_str_copy(gpath, sizeof(gpath), p->install_path);
        bs_runner_strip_slashes(gpath);
        const char *slash = strrchr(gpath, '/');
        const char *gname = (slash && slash[1]) ? (slash + 1) : gpath;
        if (gname[0]) {
            bs_runner_str_copy(out, cap, gname);
            return;
        }
    }
    if (!target_exe || !target_exe[0]) return;
    const char *sl  = strrchr(target_exe, '/');
    const char *bs  = strrchr(target_exe, '\\');
    const char *sep = (bs && (!sl || bs > sl)) ? bs : sl;
    const char *base = (sep && sep[1]) ? (sep + 1) : target_exe;
    bs_runner_str_copy(out, cap, base);
    size_t len = strlen(out);
    if (len > 4u && out[len - 4u] == '.' &&
        (out[len - 3u] == 'e' || out[len - 3u] == 'E') &&
        (out[len - 2u] == 'x' || out[len - 2u] == 'X') &&
        (out[len - 1u] == 'e' || out[len - 1u] == 'E')) {
        out[len - 4u] = '\0';
    }
}

static void build_blacksmith_runtime_env(const bs_runner_paths_t *p, const bs_shelf_plan_t *plan,
                                         const bs_pe_probe_info_t *pe, const char *target_exe,
                                         bs_runner_env_list_t *el) {
    char ux_so[512];
    if (bs_runner_join(ux_so, sizeof(ux_so), p->build_dir, "bs_forge_ingress.so") == 0 &&
        bs_os_path_exists(ux_so)) {
        bs_runner_env_add(el, "BS_UNIXLIB_PATH", ux_so);
    }
    bs_runner_env_add(el, "MTLF_REGION", p->reg_base);
    bs_runner_env_add(el, "MTLF_KEEP_HOST", "1");

    const char *uma = bs_os_getenv("BLACKSMITH_UMA_MB");
    if (uma && uma[0]) bs_runner_env_add(el, "MTLF_INPROC_UMA_MB", uma);
    else bs_runner_env_add(el, "MTLF_INPROC_UMA_MB", (pe && pe->arch == BS_PE_ARCH_X86) ? "64" : "256");

    if (p->data_dir[0])  bs_runner_env_add(el, "BS_DATA_DIR", p->data_dir);
    char gname[256];
    derive_game_name(p, target_exe, gname, sizeof(gname));
    if (gname[0]) bs_runner_env_add_default(el, "BLACKSMITH_GAME_NAME", gname);
    if (p->game_icon_path[0]) bs_runner_env_add_default(el, "BLACKSMITH_GAME_ICON_PATH", p->game_icon_path);
    if (p->pso_cache[0]) {
        bs_runner_env_add(el, "BS_CORE_PSO_CACHE_PATH", p->pso_cache);
        bs_runner_env_add(el, "MTLF_CORE_PSO_CACHE_PATH", p->pso_cache);
    }
    if (p->ir_cache[0])  bs_runner_env_add(el, "MTLF_VK_IR_CACHE_PATH", p->ir_cache);
    if (p->pfx_cache[0]) bs_runner_env_add(el, "MTLF_VK_PFX_CACHE_PATH", p->pfx_cache);

    bs_runner_env_add_default(el, "MTLF_VK_IN_FLIGHT", "2");
    bs_runner_env_add_default(el, "SDL_JOYSTICK_HIDAPI", "0");

    const char *vsync = bs_os_getenv("BLACKSMITH_VSYNC");
    int want_vsync = (vsync && strcmp(vsync, "1") == 0) ? 1 : 0;
    bs_runner_env_add(el, "MTLF_INPROC_VSYNC", want_vsync ? "1" : "0");
    bs_runner_env_add(el, "MTLF_DISABLE_VSYNC", want_vsync ? "0" : "1");

    const char *hl = bs_os_getenv("BLACKSMITH_HEADLESS");
    const char *wn = bs_os_getenv("BLACKSMITH_WINDOWED");
    const char *fs = bs_os_getenv("BLACKSMITH_FULLSCREEN");
    if (hl && strcmp(hl, "1") == 0) bs_runner_env_add(el, "MTLF_VK_HEADLESS", "1");
    else if ((!wn || strcmp(wn, "1") != 0) && (!fs || strcmp(fs, "0") != 0)) {
        bs_runner_env_add(el, "BLACKSMITH_FULLSCREEN", "1");
    }

    const char *w = bs_os_getenv("BLACKSMITH_WIDTH");
    const char *h = bs_os_getenv("BLACKSMITH_HEIGHT");
    if (w && w[0] && strcmp(w, "0") != 0) bs_runner_env_add(el, "MTLF_INPROC_WIDTH", w);
    if (h && h[0] && strcmp(h, "0") != 0) bs_runner_env_add(el, "MTLF_INPROC_HEIGHT", h);
    if (plan->dlss_active) bs_runner_env_add(el, "MTLF_FAKE_NV", "1");

    if (p->capture_dir[0]) {
        char stats_z[560];
        bs_runner_env_add(el, "BS_CAPTURE_DIR", p->capture_dir);
        bs_runner_env_add(el, "MTLF_VK_CAPTURE_DIR", p->capture_dir);
        bs_runner_env_add(el, "MTLF_VK_STATS", "1");
        if (snprintf(stats_z, sizeof(stats_z), "Z:%s/vk_stats.txt", p->capture_dir) < (int)sizeof(stats_z)) {
            bs_runner_env_add(el, "MTLF_VK_STATS_PATH", stats_z);
        }
    }

    bs_runner_env_add_default(el, "BLACKSMITH_ISOLATE_OVERLAY", "1");
    if (p->app_data_dir[0]) {
        bs_runner_env_add_default(el, "BLACKSMITH_DIR", p->app_data_dir);
        if (p->strict_app_root) bs_runner_env_add_default(el, "BLACKSMITH_APP_DATA_DIR", p->app_data_dir);
    }
    const char *fdir = bs_shopkeep_config_get_dir(&p->cfg, BS_CONFIG_DIR_FORGE);
    const char *ldir = bs_shopkeep_config_get_dir(&p->cfg, BS_CONFIG_DIR_LOGS);
    const char *wdir = bs_shopkeep_config_get_dir(&p->cfg, BS_CONFIG_DIR_WINE);
    if (fdir[0]) bs_runner_env_add(el, "BLACKSMITH_FORGE_DIR", fdir);
    if (ldir[0]) bs_runner_env_add(el, "BLACKSMITH_LOGS_DIR", ldir);
    if (wdir[0]) bs_runner_env_add(el, "BLACKSMITH_WINE_DIR", wdir);
    if (p->cfg.win_gpu_temper[0]) bs_runner_env_add_default(el, "BLACKSMITH_WIN_GPU_TEMPER", p->cfg.win_gpu_temper);
    if (p->patrons_conf[0]) bs_runner_env_add(el, "BLACKSMITH_PATRONS_CONF", p->patrons_conf);
    if (p->patrons_dir[0])  bs_runner_env_add(el, "BLACKSMITH_PATRONS_DIR", p->patrons_dir);
    if (p->casts_dir[0])    bs_runner_env_add(el, "BLACKSMITH_CASTS_DIR", p->casts_dir);
    const char *ad = p->app_data_dir[0] ? p->app_data_dir : NULL;
    char hk_conf[512];
    if (bs_shopkeep_hotkeys_resolve_path(ad, hk_conf, sizeof(hk_conf)) == BS_HOTKEYS_OK ||
        bs_shopkeep_hotkeys_default_save_path(ad, hk_conf, sizeof(hk_conf)) == BS_HOTKEYS_OK) {
        if (hk_conf[0]) bs_runner_env_add_default(el, "BLACKSMITH_HOTKEYS_CONF", hk_conf);
    }

    for (size_t i = 0u; i < 4u; i++) {
        uint32_t on = *(const uint32_t *)((const uint8_t *)&p->dev_flags + kDevFlagBools[i].field_off);
        if (on) bs_runner_env_add_default(el, kDevFlagBools[i].key, "1");
    }
    if (p->dev_flags.temper_override[0]) {
        bs_runner_env_add_default(el, "BLACKSMITH_TEMPER", p->dev_flags.temper_override);
    }

    const char *no_ovl = bs_os_getenv("BLACKSMITH_NO_OVERLAY");
    if (no_ovl && strcmp(no_ovl, "1") == 0) {
        bs_runner_env_add(el, "STEAM_DYLD_INSERT_LIBRARIES", NULL);
    }
}

void bs_runner_build_launch_env(const bs_runner_paths_t *p, const bs_shelf_plan_t *plan,
                                const bs_runner_stage_state_t *st, const bs_pe_probe_info_t *pe,
                                const char *target_exe, int is_runinprefix,
                                bs_runner_env_list_t *el) {
    if (p->pfx_dir[0])         bs_runner_env_add(el, "WINEPREFIX", p->pfx_dir);
    if (p->wineserver_path[0]) bs_runner_env_add(el, "WINESERVER", p->wineserver_path);
    if (p->exec_loader[0])     bs_runner_env_add(el, "WINELOADER", p->exec_loader);
    if (p->client_install[0])  bs_runner_env_add(el, "STEAM_COMPAT_CLIENT_INSTALL_PATH", p->client_install);
    bs_runner_env_add(el, "USER", "steamuser");
    bs_runner_env_add(el, "WINEUSERNAME", "steamuser");

    bs_runner_env_add_default(el, "WINEMSYNC", "1");
    bs_runner_env_add_default(el, "WINEDEBUG", "err+all,fixme-all");
    bs_runner_env_add_default(el, "FEX_X87REDUCEDPRECISION", "1");
    bs_runner_env_add_default(el, "FEX_HALFBARRIERTSOENABLED", "1");
    bs_runner_env_add_default(el, "FEX_VECTORTSOENABLED", "0");
    bs_runner_env_add_default(el, "FEX_MEMCPYSETTSOENABLED", "0");

    build_winedll_env(p, plan, st, is_runinprefix, el);
    if (!is_runinprefix) {
        build_blacksmith_runtime_env(p, plan, pe, target_exe, el);
        for (uint32_t i = 0u; i < plan->env_count; i++) {
            bs_runner_env_add(el, plan->env_ops[i].key, plan->env_ops[i].value);
        }
    }
}

void bs_runner_build_native_env(const bs_runner_paths_t *p, const bs_shelf_plan_t *plan,
                                const char *target_exe, bs_runner_env_list_t *el) {
    if (!p || !plan || !el) return;
    build_blacksmith_runtime_env(p, plan, NULL, target_exe, el);
    bs_runner_env_add(el, "BS_UNIXLIB_PATH", NULL);
    if (p->capture_dir[0]) {
        char stats_p[560];
        if (snprintf(stats_p, sizeof(stats_p), "%s/vk_stats.txt", p->capture_dir) < (int)sizeof(stats_p)) {
            bs_runner_env_add(el, "MTLF_VK_STATS_PATH", stats_p);
        }
    }
    char icd_json[560];
    if (p->build_dir[0] &&
        bs_runner_join(icd_json, sizeof(icd_json), p->build_dir, "blacksmith_icd.json") == 0 &&
        bs_os_path_exists(icd_json)) {
        bs_runner_env_add(el, "VK_DRIVER_FILES", icd_json);
        bs_runner_env_add(el, "VK_ICD_FILENAMES", NULL);
    } else if (p->tool_dir[0] &&
               bs_runner_join(icd_json, sizeof(icd_json), p->tool_dir, "blacksmith_icd.json") == 0 &&
               bs_os_path_exists(icd_json)) {
        bs_runner_env_add(el, "VK_DRIVER_FILES", icd_json);
        bs_runner_env_add(el, "VK_ICD_FILENAMES", NULL);
    }
    for (uint32_t i = 0u; i < plan->env_count; i++) {
        bs_runner_env_add(el, plan->env_ops[i].key, plan->env_ops[i].value);
    }
}
