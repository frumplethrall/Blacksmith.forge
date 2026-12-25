/*
 * Blacksmith/wine/vk_icd/tests/vk_icd_nibbler_gate.c
 * Shared pure-C23 black-box BS_NIBBLER zero-unexpected-fault gate for Vulkan ICD GPU suites.
 * 100% bs_bellows_mem_ops.h compliant; zero internal headers; zero mutable globals.
 */
#include "vk_icd_nibbler_gate.h"
#include "bs_bellows_mem_ops.h"
#include "bs_nibbler.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int vk_icd_nibbler_gate_begin(char out_dir[128], const char *tag) {
    if (!out_dir || !tag || !tag[0]) return 0;
    bs_mem_zero(NULL, out_dir, 128u);
    int n = snprintf(out_dir, 128u, "/tmp/bs_nib_gate_%s_%d", tag, (int)getpid());
    if (n <= 0 || n >= 128) return 0;
    (void)mkdir(out_dir, 0700);
    if (setenv("BS_NIBBLER_DIR", out_dir, 1) != 0) return 0;
    return 1;
}

char *vk_icd_nibbler_gate_read_log(const char *dir) {
    if (!dir || !dir[0]) return NULL;
    char nib_path[192];
    (void)snprintf(nib_path, sizeof(nib_path), "%s/nibbler.nibble", dir);
    bs_nibbler_archive_t *ar = bs_nibbler_archive_read_open(NULL, nib_path);
    if (!ar) return NULL;
    void *raw = NULL;
    size_t log_len = 0u;
    int erc = bs_nibbler_archive_extract(ar, "nibble128.log", NULL, &raw, &log_len);
    bs_nibbler_archive_read_close(ar);
    if (erc != 0 || !raw) {
        if (raw) bs_mem_host_free(NULL, raw);
        return NULL;
    }
    return (char *)raw;
}

int vk_icd_nibbler_gate_verify_and_clean(const char *dir, const char *suite_name) {
    static const char *const kForbidden[] = {
        "argbuf_stale_slot", "argbuf_oob", "stale_buf_slot", "stale_tex_slot",
        "stale_smp_slot", "stale_res_slot", "oob_binding", "wrong_tex_kind",
        "wrong_tex_dtype", "pass_pso_mismatch", "malformed_state", "storage_misuse",
        "drop_no_pass", "drop_no_pso", "drop_bad_ib", "drop_bad_indirect",
        "empty_pass", "teardown_leak", "shader_compile_fail", "noop_air_fallback",
        "gpu_fault", "output_nan", "output_inf", "tex_view_missing_pfv",
        "occ_hw_fallback", "occ_vis_wrap", "ind_scratch_overflow",
        "ind_scratch_wrap", "ind_off_cap", "silent_cmd_drop"
    };
    if (!dir || !dir[0]) return 1;
    char nib_path[192];
    (void)snprintf(nib_path, sizeof(nib_path), "%s/nibbler.nibble", dir);
    char *log_buf = vk_icd_nibbler_gate_read_log(dir);
    (void)unlink(nib_path);
    (void)rmdir(dir);
    (void)unsetenv("BS_NIBBLER_DIR");
    if (!log_buf) {
        fprintf(stderr, "[FAIL] %s: BS_NIBBLER gate missing archive or 'nibble128.log' in '%s'\n",
                suite_name ? suite_name : "ICD", nib_path);
        return 1;
    }
    int violations = 0;
    char *p = log_buf;
    while (p && *p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        if (strstr(p, "[BLACKSMITH ") != NULL || strstr(p, "nibbler:") != NULL) {
            for (size_t i = 0u; i < sizeof(kForbidden) / sizeof(kForbidden[0]); i++) {
                if (strstr(p, kForbidden[i]) != NULL) {
                    fprintf(stderr, "[FAIL] %s BS_NIBBLER violation (%s): %s\n",
                            suite_name ? suite_name : "ICD", kForbidden[i], p);
                    violations++;
                    break;
                }
            }
        }
        p = nl ? (nl + 1) : NULL;
    }
    bs_mem_host_free(NULL, log_buf);
    if (violations == 0) {
        printf("[PASS] %s BS_NIBBLER gate: 0 unexpected contract faults, 0 empty_pass, 0 teardown_leak\n",
               suite_name ? suite_name : "ICD");
    }
    return (violations == 0) ? 0 : 1;
}
