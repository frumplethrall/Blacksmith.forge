/*
 * Blacksmith/abi/bs_abi_selftest.h — Pure-C23 Patron Graphics Output Self-Test
 * ("selftest.gfx.<stem>") PODs and vtable (zero functions, zero state).
 */
#ifndef BS_ABI_SELFTEST_H
#define BS_ABI_SELFTEST_H

#include "bs_abi_handles.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_SELFTEST_GFX_ABI_V1     1u
#define BS_SELFTEST_GFX_CAP_PREFIX "selftest.gfx."
#define BS_SELFTEST_MAX_STAGES     16u

typedef enum bs_selftest_err_kind {
    BS_SELFTEST_ERR_NONE        = 0u,
    BS_SELFTEST_ERR_BOOT        = 1u,
    BS_SELFTEST_ERR_MISSING_DEP = 2u,
    BS_SELFTEST_ERR_ORDER       = 3u,
    BS_SELFTEST_ERR_RENDER      = 4u,
    BS_SELFTEST_ERR_BLACK_FRAME = 5u,
    BS_SELFTEST_ERR_NAN_INF     = 6u,
    BS_SELFTEST_ERR_FAULTS      = 7u,
    BS_SELFTEST_ERR_CRASH       = 8u
} bs_selftest_err_kind_t;

typedef struct bs_selftest_gfx_frame_req {
    uint32_t size, width, height, frame_index;
    float    phase_rad;
} bs_selftest_gfx_frame_req_t;

typedef struct bs_selftest_gfx_stage_result {
    uint32_t passed, err_kind; /* bs_selftest_err_kind_t */
    int32_t  rc;
    uint32_t frames_rendered, sampled_texels, non_black_texels;
    uint32_t nan_texels, inf_texels, nibbler_faults;
    float    avg_fps;
    char     cap_name[64], patron_label[64], dep_name[64], detail[160];
} bs_selftest_gfx_stage_result_t;

typedef struct bs_selftest_gfx_service_v1 {
    uint32_t size, abi_version; /* BS_SELFTEST_GFX_ABI_V1 */
    void    *ctx;
    int  (*render_frame)(void *ctx, const bs_selftest_gfx_frame_req_t *req,
                         bs_tex_id *out_tex_id, char *patron_label, uint32_t label_cap,
                         char *detail, uint32_t detail_cap);
    void (*cleanup)(void *ctx);
} bs_selftest_gfx_service_v1_t;

typedef struct bs_selftest_showcase_cfg {
    uint32_t    size, width, height, windowed, frames_per_stage, stage_ms, show_huds;
    const char *patrons_dir, *casts_dir, *patrons_conf_path;
} bs_selftest_showcase_cfg_t;

typedef struct bs_selftest_showcase_report {
    uint32_t                       passed, err_kind, stage_count;
    uint32_t                       overlay_hud_active, profiler_hud_active;
    char                           win_gpu_name[64], summary[192];
    bs_selftest_gfx_stage_result_t stages[BS_SELFTEST_MAX_STAGES];
} bs_selftest_showcase_report_t;

#ifdef __cplusplus
}
#endif
#endif /* BS_ABI_SELFTEST_H */
