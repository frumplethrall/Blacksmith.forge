/*
 * Blacksmith/forge/src/bs_forge_temper.c
 * Sealed Pure-C23 Apple Silicon Hardware-Family Temper Catalog, Live Probe,
 * Downward-Clamped Dev Override Engine, and Direct "forge.temper.v1" Doorway.
 *
 * ZERO Metal/ObjC headers, ZERO raw getenv/fopen/malloc, ZERO mutable globals.
 */
#include "bs_forge_temper.h"
#include "bs_forge_runtime_contract.h"
#include "bs_forge_services_contract.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"
#include "bs_core.h"
#include "bs_core_resource_contract.h"

#include <ctype.h>
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct bs_forge_temper {
    bs_mem_t           *mem;
    bs_temper_profile_t profile;
};

typedef struct temper_preset {
    const char *temper_id;
    const char *display_name;
    uint32_t    apple_gpu_family;
    uint32_t    min_ram_gb;
    uint32_t    super_cores;
    uint32_t    perf_cores;
    uint32_t    eff_cores;
    uint64_t    max_buf_mb;
    uint64_t    working_set_mb;
    uint32_t    max_tex_dim_2d;
    uint32_t    max_color_bpp;
    uint32_t    max_vis_bytes;
    uint64_t    hw_mask;
    uint64_t    sw_emul_mask;
} temper_preset_t;

#define T_BIT(f) BS_TEMPER_FEAT_BIT(f)

#define T_APPLE7_BASE ( \
    T_BIT(BS_TEMPER_FEAT_RAYTRACING_API)   | T_BIT(BS_TEMPER_FEAT_RT_FROM_RENDER) | \
    T_BIT(BS_TEMPER_FEAT_MESH_SHADERS)     | T_BIT(BS_TEMPER_FEAT_SPARSE_RESOURCES) | \
    T_BIT(BS_TEMPER_FEAT_TILE_SHADERS)     | T_BIT(BS_TEMPER_FEAT_IMAGEBLOCKS) | \
    T_BIT(BS_TEMPER_FEAT_VRS)              | T_BIT(BS_TEMPER_FEAT_MULTIVIEW) | \
    T_BIT(BS_TEMPER_FEAT_BC_COMPRESSION)   | T_BIT(BS_TEMPER_FEAT_FLOAT32_FILTER) | \
    T_BIT(BS_TEMPER_FEAT_FLOAT32_MSAA)     | T_BIT(BS_TEMPER_FEAT_BARYCENTRICS) | \
    T_BIT(BS_TEMPER_FEAT_PULL_MODEL_INTERP)| T_BIT(BS_TEMPER_FEAT_FUNC_PTRS) | \
    T_BIT(BS_TEMPER_FEAT_DYN_LIBS)         | T_BIT(BS_TEMPER_FEAT_ATOMIC_FLOAT) | \
    T_BIT(BS_TEMPER_FEAT_METAL4_1)         | T_BIT(BS_TEMPER_FEAT_ALPHA0_BORDER_ERRATA))

#define T_APPLE8_BASE (T_APPLE7_BASE | T_BIT(BS_TEMPER_FEAT_ATOMIC_U64_MINMAX) | \
                       T_BIT(BS_TEMPER_FEAT_LOSSY_COMPRESSION))
#define T_APPLE9_BASE (T_APPLE8_BASE | T_BIT(BS_TEMPER_FEAT_RAYTRACING_HW) | \
                       T_BIT(BS_TEMPER_FEAT_DYNAMIC_CACHING) | T_BIT(BS_TEMPER_FEAT_PLACEMENT_SPARSE))
#define T_APPLE10_BASE (T_APPLE9_BASE | T_BIT(BS_TEMPER_FEAT_TENSOR_NEURAL))
#define T_SW_RT_MASK   (T_BIT(BS_TEMPER_FEAT_RAYTRACING_HW))

/* Ordered longest-name first within each family so substring matching picks "M5 Pro" before "M5". */
static const temper_preset_t kTemperCatalog[] = {
    { "apple_m5_max",   "Apple M5 Max",   10u, 36u,  6u, 12u, 0u, 20480u, 27648u, 32768u, 128u, 262144u, T_APPLE10_BASE, 0ull },
    { "apple_m5_pro",   "Apple M5 Pro",   10u, 24u,  5u, 10u, 0u, 13639u, 18186u, 32768u, 128u, 262144u, T_APPLE10_BASE, 0ull },
    { "apple_m5",       "Apple M5",       10u, 16u,  4u,  6u, 0u,  8192u, 10922u, 32768u, 128u, 262144u, T_APPLE10_BASE, 0ull },
    { "apple_m4_max",   "Apple M4 Max",    9u, 36u,  0u, 12u, 4u, 20480u, 27648u, 16384u, 128u, 262144u, T_APPLE9_BASE,  0ull },
    { "apple_m4_pro",   "Apple M4 Pro",    9u, 24u,  0u, 10u, 4u, 13639u, 18186u, 16384u, 128u, 262144u, T_APPLE9_BASE,  0ull },
    { "apple_m4",       "Apple M4",        9u, 16u,  0u,  4u, 6u,  8192u, 10922u, 16384u, 128u, 262144u, T_APPLE9_BASE,  0ull },
    { "apple_m3_max",   "Apple M3 Max",    9u, 36u,  0u, 12u, 4u, 20480u, 27648u, 16384u, 128u, 262144u, T_APPLE9_BASE,  0ull },
    { "apple_m3_pro",   "Apple M3 Pro",    9u, 18u,  0u,  6u, 6u, 10240u, 13653u, 16384u, 128u, 262144u, T_APPLE9_BASE,  0ull },
    { "apple_m3",       "Apple M3",        9u,  8u,  0u,  4u, 4u,  4096u,  5461u, 16384u, 128u, 262144u, T_APPLE9_BASE,  0ull },
    { "apple_m2_ultra", "Apple M2 Ultra",  8u, 64u,  0u, 16u, 8u, 36864u, 49152u, 16384u,  64u,  65536u, T_APPLE8_BASE,  T_SW_RT_MASK },
    { "apple_m2_max",   "Apple M2 Max",    8u, 32u,  0u,  8u, 4u, 18432u, 24576u, 16384u,  64u,  65536u, T_APPLE8_BASE,  T_SW_RT_MASK },
    { "apple_m2_pro",   "Apple M2 Pro",    8u, 16u,  0u,  8u, 4u,  8192u, 10922u, 16384u,  64u,  65536u, T_APPLE8_BASE,  T_SW_RT_MASK },
    { "apple_m2",       "Apple M2",        8u,  8u,  0u,  4u, 4u,  4096u,  5461u, 16384u,  64u,  65536u, T_APPLE8_BASE,  T_SW_RT_MASK },
    { "apple_m1_ultra", "Apple M1 Ultra",  7u, 64u,  0u, 16u, 4u, 36864u, 49152u, 16384u,  64u,  65536u, T_APPLE7_BASE,  T_SW_RT_MASK },
    { "apple_m1_max",   "Apple M1 Max",    7u, 32u,  0u,  8u, 2u, 18432u, 24576u, 16384u,  64u,  65536u, T_APPLE7_BASE,  T_SW_RT_MASK },
    { "apple_m1_pro",   "Apple M1 Pro",    7u, 16u,  0u,  8u, 2u,  8192u, 10922u, 16384u,  64u,  65536u, T_APPLE7_BASE,  T_SW_RT_MASK },
    { "apple_m1",       "Apple M1",        7u,  8u,  0u,  4u, 4u,  4096u,  5461u, 16384u,  64u,  65536u, T_APPLE7_BASE,  T_SW_RT_MASK },
};

static constexpr uint32_t kTemperCatalogCount =
    (uint32_t)(sizeof(kTemperCatalog) / sizeof(kTemperCatalog[0]));

typedef struct temper_win_gpu_spec {
    const char *id, *name, *alias;
    uint32_t    device_id, vram_gb;
} temper_win_gpu_spec_t;

/* Desktop NVIDIA Blackwell (RTX 50-series) PCI IDs (Vendor 0x10DE). */
static const temper_win_gpu_spec_t kWinGpuCatalog[3] = {
    { "rtx_5060", "NVIDIA GeForce RTX 5060", "5060", 0x2D05u,  8u },
    { "rtx_5070", "NVIDIA GeForce RTX 5070", "5070", 0x2F04u, 12u },
    { "rtx_5080", "NVIDIA GeForce RTX 5080", "5080", 0x2C02u, 16u },
};
static constexpr uint32_t kWinGpuCatalogCount = 3u;

typedef struct temper_feat_name {
    const char         *name;
    bs_temper_feature_t feat;
} temper_feat_name_t;

static const temper_feat_name_t kTemperFeatNames[] = {
    { "raytracing_api",      BS_TEMPER_FEAT_RAYTRACING_API      },
    { "raytracing_hw",       BS_TEMPER_FEAT_RAYTRACING_HW       },
    { "rt_from_render",      BS_TEMPER_FEAT_RT_FROM_RENDER      },
    { "mesh_shaders",        BS_TEMPER_FEAT_MESH_SHADERS        },
    { "dynamic_caching",     BS_TEMPER_FEAT_DYNAMIC_CACHING     },
    { "tensor_neural",       BS_TEMPER_FEAT_TENSOR_NEURAL       },
    { "placement_sparse",    BS_TEMPER_FEAT_PLACEMENT_SPARSE    },
    { "sparse_resources",    BS_TEMPER_FEAT_SPARSE_RESOURCES    },
    { "tile_shaders",        BS_TEMPER_FEAT_TILE_SHADERS        },
    { "imageblocks",         BS_TEMPER_FEAT_IMAGEBLOCKS         },
    { "vrs",                 BS_TEMPER_FEAT_VRS                 },
    { "multiview",           BS_TEMPER_FEAT_MULTIVIEW           },
    { "bc_compression",      BS_TEMPER_FEAT_BC_COMPRESSION      },
    { "float32_filter",      BS_TEMPER_FEAT_FLOAT32_FILTER      },
    { "float32_msaa",        BS_TEMPER_FEAT_FLOAT32_MSAA        },
    { "barycentrics",        BS_TEMPER_FEAT_BARYCENTRICS        },
    { "pull_model_interp",   BS_TEMPER_FEAT_PULL_MODEL_INTERP   },
    { "func_ptrs",           BS_TEMPER_FEAT_FUNC_PTRS           },
    { "dyn_libs",            BS_TEMPER_FEAT_DYN_LIBS            },
    { "atomic_float",        BS_TEMPER_FEAT_ATOMIC_FLOAT        },
    { "atomic_u64_minmax",   BS_TEMPER_FEAT_ATOMIC_U64_MINMAX   },
    { "rgb_texbuf",          BS_TEMPER_FEAT_RGB_TEXBUF          },
    { "metal4_1",            BS_TEMPER_FEAT_METAL4_1            },
    { "alpha0_border_errata",BS_TEMPER_FEAT_ALPHA0_BORDER_ERRATA},
    { "lossy_compression",   BS_TEMPER_FEAT_LOSSY_COMPRESSION   },
};

static void temper_copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    if (!src || !src[0]) {
        dst[0] = '\0';
        return;
    }
    (void)snprintf(dst, cap, "%s", src);
}

static uint64_t temper_min_u64(uint64_t a, uint64_t b) {
    if (a == 0ull) return b;
    if (b == 0ull) return a;
    return (a < b) ? a : b;
}

static uint32_t temper_min_u32(uint32_t a, uint32_t b) {
    if (a == 0u) return b;
    if (b == 0u) return a;
    return (a < b) ? a : b;
}

static const temper_preset_t *temper_find_preset_id(const char *id) {
    if (!id || !id[0]) return nullptr;
    for (uint32_t i = 0u; i < kTemperCatalogCount; i++) {
        if (strcasecmp(kTemperCatalog[i].temper_id, id) == 0 ||
            strcasecmp(kTemperCatalog[i].display_name, id) == 0) {
            return &kTemperCatalog[i];
        }
    }
    return nullptr;
}

static const temper_preset_t *temper_match_chip_name(const char *chip_name) {
    if (!chip_name || !chip_name[0]) return nullptr;
    for (uint32_t i = 0u; i < kTemperCatalogCount; i++) {
        if (strcasecmp(chip_name, kTemperCatalog[i].display_name) == 0 ||
            strstr(chip_name, kTemperCatalog[i].display_name) != nullptr) {
            return &kTemperCatalog[i];
        }
    }
    return nullptr;
}

static const temper_preset_t *temper_find_family_preset(uint32_t family) {
    const temper_preset_t *best = nullptr;
    for (uint32_t i = 0u; i < kTemperCatalogCount; i++) {
        if (kTemperCatalog[i].apple_gpu_family == family) best = &kTemperCatalog[i];
    }
    return best;
}

static int temper_parse_feat_name(const char *name, bs_temper_feature_t *out) {
    if (!name || !name[0] || !out) return 0;
    size_t n = sizeof(kTemperFeatNames) / sizeof(kTemperFeatNames[0]);
    for (size_t i = 0u; i < n; i++) {
        if (strcasecmp(kTemperFeatNames[i].name, name) == 0) {
            *out = kTemperFeatNames[i].feat;
            return 1;
        }
    }
    return 0;
}

typedef struct temper_core_flag_map {
    uint32_t            src_bit;
    uint8_t             from_hw_feat; /* 0 = caps->flags, 1 = caps->hw_features */
    bs_temper_feature_t dst_feat;
} temper_core_flag_map_t;

static constexpr temper_core_flag_map_t kCoreFlagMap[] = {
    { BS_CORE_CAP_RT,                       0u, BS_TEMPER_FEAT_RAYTRACING_API       },
    { BS_CORE_CAP_MESH,                     0u, BS_TEMPER_FEAT_MESH_SHADERS         },
    { BS_CORE_CAP_TENSOR,                   0u, BS_TEMPER_FEAT_TENSOR_NEURAL        },
    { BS_CORE_CAP_SPARSE_RESOURCES,         0u, BS_TEMPER_FEAT_SPARSE_RESOURCES     },
    { BS_CORE_CAP_TILE_SHADERS,             0u, BS_TEMPER_FEAT_TILE_SHADERS         },
    { BS_CORE_CAP_VRS,                      0u, BS_TEMPER_FEAT_VRS                  },
    { BS_CORE_CAP_MULTIVIEW,                0u, BS_TEMPER_FEAT_MULTIVIEW            },
    { BS_CORE_CAP_RGB_TEXBUF,               0u, BS_TEMPER_FEAT_RGB_TEXBUF           },
    { BS_CORE_CAP_METAL4_1,                 0u, BS_TEMPER_FEAT_METAL4_1             },
    { BS_CORE_HW_FEAT_RT_FROM_RENDER,       1u, BS_TEMPER_FEAT_RT_FROM_RENDER       },
    { BS_CORE_HW_FEAT_PLACEMENT_SPARSE,     1u, BS_TEMPER_FEAT_PLACEMENT_SPARSE     },
    { BS_CORE_HW_FEAT_IMAGEBLOCKS,          1u, BS_TEMPER_FEAT_IMAGEBLOCKS          },
    { BS_CORE_HW_FEAT_BC_COMPRESSION,       1u, BS_TEMPER_FEAT_BC_COMPRESSION       },
    { BS_CORE_HW_FEAT_32BIT_FLOAT_FILTER,   1u, BS_TEMPER_FEAT_FLOAT32_FILTER       },
    { BS_CORE_HW_FEAT_32BIT_MSAA,           1u, BS_TEMPER_FEAT_FLOAT32_MSAA         },
    { BS_CORE_HW_FEAT_BARYCENTRIC_COORDS,   1u, BS_TEMPER_FEAT_BARYCENTRICS         },
    { BS_CORE_HW_FEAT_PULL_MODEL_INTERP,    1u, BS_TEMPER_FEAT_PULL_MODEL_INTERP    },
    { BS_CORE_HW_FEAT_FUNC_PTRS,            1u, BS_TEMPER_FEAT_FUNC_PTRS            },
    { BS_CORE_HW_FEAT_DYN_LIBS,             1u, BS_TEMPER_FEAT_DYN_LIBS             },
    { BS_CORE_HW_FEAT_ATOMIC_FLOAT,         1u, BS_TEMPER_FEAT_ATOMIC_FLOAT         },
    { BS_CORE_HW_FEAT_ATOMIC_U64_MINMAX,    1u, BS_TEMPER_FEAT_ATOMIC_U64_MINMAX    },
    { BS_CORE_HW_FEAT_ALPHA0_BORDER_ERRATA, 1u, BS_TEMPER_FEAT_ALPHA0_BORDER_ERRATA },
    { BS_CORE_HW_FEAT_LOSSY_COMPRESSION,    1u, BS_TEMPER_FEAT_LOSSY_COMPRESSION    },
};

static void temper_populate_os(bs_temper_profile_t *p, const bs_os_hw_info_t *hw) {
    temper_copy_str(p->model_id, sizeof(p->model_id), hw->model_id);
    temper_copy_str(p->chip_name, sizeof(p->chip_name), hw->cpu_brand);
    temper_copy_str(p->os_version, sizeof(p->os_version), hw->os_version);
    p->phys_mem_bytes      = hw->phys_mem_bytes;
    p->cache_line_bytes    = hw->cache_line_bytes ? hw->cache_line_bytes : 128u;
    p->total_physical_cpus = hw->physical_cpus;
    p->total_logical_cpus  = hw->logical_cpus;
    p->super_cores         = hw->super_cores;
    p->perf_cores          = hw->perf_cores;
    p->eff_cores           = hw->eff_cores;
    uint32_t pl_cnt = (hw->perf_level_count < BS_TEMPER_MAX_PERF_LEVELS)
                          ? hw->perf_level_count : BS_TEMPER_MAX_PERF_LEVELS;
    p->perf_level_count    = pl_cnt;
    for (uint32_t i = 0u; i < pl_cnt; i++) {
        temper_copy_str(p->perf_levels[i].name, sizeof(p->perf_levels[i].name), hw->perf_levels[i].name);
        p->perf_levels[i].physical_cpus = hw->perf_levels[i].physical_cpus;
        p->perf_levels[i].logical_cpus  = hw->perf_levels[i].logical_cpus;
    }
}

static void temper_populate_from_core(bs_temper_profile_t *p, const bs_core_caps_t *caps,
                                      const char *gpu_name, const char *gpu_arch) {
    const bs_core_hw_scope_t *hs = &caps->hw_scope;
    if (gpu_name && gpu_name[0] && p->chip_name[0] == '\0') {
        temper_copy_str(p->chip_name, sizeof(p->chip_name), gpu_name);
    }
    temper_copy_str(p->gpu_arch, sizeof(p->gpu_arch), gpu_arch);
    p->apple_gpu_family           = caps->gpu_family;
    p->max_buffer_bytes           = hs->max_buffer_bytes;
    p->recommended_working_set    = hs->recommended_working_set;
    p->max_tex_dim_2d             = hs->max_tex_dim_2d;
    p->max_tex_dim_3d             = hs->max_tex_dim_3d;
    p->max_tex_array_layers       = hs->max_tex_array_layers;
    p->max_color_atts             = hs->max_color_atts;
    p->max_color_bpp_per_sample   = hs->max_color_bpp_per_sample;
    p->max_tile_mem_bytes         = hs->max_tile_mem_bytes;
    p->max_tg_mem_bytes           = hs->max_tg_mem_bytes;
    p->max_threads_per_tg[0]      = hs->max_threads_per_tg[0];
    p->max_threads_per_tg[1]      = hs->max_threads_per_tg[1];
    p->max_threads_per_tg[2]      = hs->max_threads_per_tg[2];
    p->max_arg_buf_binds          = hs->max_arg_buf_binds;
    p->max_arg_tex_binds          = hs->max_arg_tex_binds;
    p->max_arg_smp_binds          = hs->max_arg_smp_binds;
    p->max_vtx_attrs              = hs->max_vtx_attrs;
    p->max_vtx_buf_layouts        = hs->max_vtx_buf_layouts;
    p->max_viewports              = hs->max_viewports;
    p->max_visibility_query_bytes = hs->max_visibility_query_bytes;
    p->max_argbuf_samplers        = hs->max_argbuf_samplers;
    p->max_tensor_rank            = hs->max_tensor_rank;
    p->arg_buf_tier               = hs->arg_buf_tier;
    p->read_write_tex_tier        = hs->read_write_tex_tier;

    uint64_t hw = 0ull;
    size_t n = sizeof(kCoreFlagMap) / sizeof(kCoreFlagMap[0]);
    for (size_t i = 0u; i < n; i++) {
        uint32_t word = kCoreFlagMap[i].from_hw_feat ? caps->hw_features : caps->flags;
        if ((word & kCoreFlagMap[i].src_bit) != 0u) hw |= T_BIT(kCoreFlagMap[i].dst_feat);
    }
    if (caps->gpu_family >= 9u) {
        hw |= T_BIT(BS_TEMPER_FEAT_DYNAMIC_CACHING);
        if ((caps->flags & BS_CORE_CAP_RT) != 0u) hw |= T_BIT(BS_TEMPER_FEAT_RAYTRACING_HW);
    } else if ((caps->flags & BS_CORE_CAP_RT) != 0u) {
        p->sw_emul_features |= T_BIT(BS_TEMPER_FEAT_RAYTRACING_HW);
    }
    if (caps->gpu_family >= 10u) hw |= T_BIT(BS_TEMPER_FEAT_TENSOR_NEURAL);
    p->hw_features = hw;
}

static void temper_populate_headless_defaults(bs_temper_profile_t *p, const temper_preset_t *pr) {
    if (!pr) pr = &kTemperCatalog[kTemperCatalogCount - 1u];
    p->apple_gpu_family           = pr->apple_gpu_family;
    p->max_buffer_bytes           = pr->max_buf_mb << 20;
    p->recommended_working_set    = pr->working_set_mb << 20;
    p->max_tex_dim_2d             = pr->max_tex_dim_2d;
    p->max_tex_dim_3d             = 2048u;
    p->max_tex_array_layers       = 2048u;
    p->max_color_atts             = 8u;
    p->max_color_bpp_per_sample   = pr->max_color_bpp;
    p->max_tile_mem_bytes         = 32768u;
    p->max_tg_mem_bytes           = 32768u;
    p->max_threads_per_tg[0]      = 1024u;
    p->max_threads_per_tg[1]      = 1024u;
    p->max_threads_per_tg[2]      = 1024u;
    p->max_arg_buf_binds          = 31u;
    p->max_arg_tex_binds          = 128u;
    p->max_arg_smp_binds          = 16u;
    p->max_vtx_attrs              = 31u;
    p->max_vtx_buf_layouts        = 31u;
    p->max_viewports              = 16u;
    p->max_visibility_query_bytes = pr->max_vis_bytes;
    p->max_argbuf_samplers        = 500000u;
    p->max_tensor_rank            = (pr->apple_gpu_family >= 10u) ? 16u : 0u;
    p->arg_buf_tier               = 2u;
    p->read_write_tex_tier        = 2u;
    p->hw_features                = pr->hw_mask;
    p->sw_emul_features           = pr->sw_emul_mask;
}

typedef struct temper_live_bounds {
    uint64_t hw_feats;
    uint32_t non_eff_cores;
    uint32_t physical_cpus;
    uint32_t logical_cpus;
} temper_live_bounds_t;

typedef struct temper_core_override {
    uint32_t super_cores;
    uint32_t perf_cores;
    uint32_t eff_cores;
    int      dirty;
} temper_core_override_t;

static void temper_clamp_core_clusters(bs_temper_profile_t *p, const temper_live_bounds_t *live,
                                       uint32_t want_s, uint32_t want_p, uint32_t want_e) {
    if (!p || !live) return;
    if (live->non_eff_cores > 0u) {
        if (want_s > live->non_eff_cores) want_s = live->non_eff_cores;
        uint32_t rem_non_eff = live->non_eff_cores - want_s;
        if (want_p > rem_non_eff) want_p = rem_non_eff;
    }
    uint32_t non_eff = want_s + want_p;
    if (live->physical_cpus > 0u) {
        if (non_eff > live->physical_cpus) {
            if (want_s > live->physical_cpus) {
                want_s = live->physical_cpus;
                want_p = 0u;
            } else {
                want_p = live->physical_cpus - want_s;
            }
            non_eff = want_s + want_p;
        }
        uint32_t rem_e = live->physical_cpus - non_eff;
        if (want_e > rem_e) want_e = rem_e;
    }
    uint32_t total = non_eff + want_e;
    p->super_cores         = want_s;
    p->perf_cores          = want_p;
    p->eff_cores           = want_e;
    p->total_physical_cpus = total;
    p->total_logical_cpus  = temper_min_u32(live->logical_cpus, total);
}

static void temper_apply_preset_clamp(bs_temper_profile_t *p, const temper_preset_t *pr,
                                      const temper_live_bounds_t *live) {
    if (!p || !pr || !live) return;
    temper_copy_str(p->temper_id, sizeof(p->temper_id), pr->temper_id);
    temper_copy_str(p->chip_name, sizeof(p->chip_name), pr->display_name);
    p->apple_gpu_family           = temper_min_u32(p->apple_gpu_family, pr->apple_gpu_family);
    p->phys_mem_bytes             = temper_min_u64(p->phys_mem_bytes, (uint64_t)pr->min_ram_gb << 30);
    p->max_buffer_bytes           = temper_min_u64(p->max_buffer_bytes, pr->max_buf_mb << 20);
    p->recommended_working_set    = temper_min_u64(p->recommended_working_set, pr->working_set_mb << 20);
    p->max_tex_dim_2d             = temper_min_u32(p->max_tex_dim_2d, pr->max_tex_dim_2d);
    p->max_color_bpp_per_sample   = temper_min_u32(p->max_color_bpp_per_sample, pr->max_color_bpp);
    p->max_visibility_query_bytes = temper_min_u32(p->max_visibility_query_bytes, pr->max_vis_bytes);
    if (p->apple_gpu_family < 10u) p->max_tensor_rank = 0u;

    temper_clamp_core_clusters(p, live, pr->super_cores, pr->perf_cores, pr->eff_cores);

    p->hw_features         = live->hw_feats & pr->hw_mask;
    p->fenced_off_features = live->hw_feats & ~p->hw_features;
    p->sw_emul_features    = pr->sw_emul_mask & ~p->hw_features;
}

typedef enum temper_kv_kind {
    TKV_U64_CLAMP = 0u,
    TKV_U32_CLAMP = 1u,
} temper_kv_kind_t;

typedef struct temper_kv_spec {
    const char *key;
    uint32_t    kind;
    size_t      offset;
} temper_kv_spec_t;

static const temper_kv_spec_t kTemperKvSpecs[] = {
    { "phys_mem_bytes",           TKV_U64_CLAMP, offsetof(bs_temper_profile_t, phys_mem_bytes)           },
    { "max_buffer_bytes",         TKV_U64_CLAMP, offsetof(bs_temper_profile_t, max_buffer_bytes)         },
    { "recommended_working_set",  TKV_U64_CLAMP, offsetof(bs_temper_profile_t, recommended_working_set)  },
    { "apple_gpu_family",         TKV_U32_CLAMP, offsetof(bs_temper_profile_t, apple_gpu_family)         },
    { "max_tex_dim_2d",           TKV_U32_CLAMP, offsetof(bs_temper_profile_t, max_tex_dim_2d)           },
    { "max_tex_dim_3d",           TKV_U32_CLAMP, offsetof(bs_temper_profile_t, max_tex_dim_3d)           },
    { "max_tex_array_layers",     TKV_U32_CLAMP, offsetof(bs_temper_profile_t, max_tex_array_layers)     },
    { "max_color_bpp_per_sample", TKV_U32_CLAMP, offsetof(bs_temper_profile_t, max_color_bpp_per_sample) },
    { "max_tile_mem_bytes",       TKV_U32_CLAMP, offsetof(bs_temper_profile_t, max_tile_mem_bytes)       },
    { "max_tg_mem_bytes",         TKV_U32_CLAMP, offsetof(bs_temper_profile_t, max_tg_mem_bytes)         },
};

static char *temper_trim(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t len = strlen(s);
    while (len > 0u && isspace((unsigned char)s[len - 1u])) s[--len] = '\0';
    return s;
}

static void temper_apply_feat_list(bs_temper_profile_t *p, uint64_t live_hw,
                                   const char *val, int is_sw_emul) {
    const char *cur = val;
    while (cur && *cur) {
        while (*cur && (isspace((unsigned char)*cur) || *cur == ',')) cur++;
        if (!*cur) break;
        const char *end = cur;
        while (*end && *end != ',') end++;
        const char *tok_end = end;
        while (tok_end > cur && isspace((unsigned char)tok_end[-1])) tok_end--;
        size_t n = (size_t)(tok_end - cur);
        if (n > 0u && n < 64u) {
            char tok[64];
            (void)bs_mem_copy(nullptr, tok, sizeof(tok), cur, n);
            tok[n] = '\0';
            bs_temper_feature_t f;
            if (temper_parse_feat_name(tok, &f)) {
                uint64_t bit = T_BIT(f);
                p->hw_features &= ~bit;
                if (live_hw & bit) p->fenced_off_features |= bit;
                if (is_sw_emul) p->sw_emul_features |= bit;
                else p->sw_emul_features &= ~bit;
            }
        }
        cur = (*end == ',') ? (end + 1) : end;
    }
}

static int temper_parse_u64_strict(const char *val, uint64_t *out) {
    if (!val || !val[0] || !out) return 0;
    while (*val && isspace((unsigned char)*val)) val++;
    if (!*val || *val == '-') return 0;
    errno = 0;
    char *end = nullptr;
    unsigned long long v = strtoull(val, &end, 0);
    if (end == val || errno == ERANGE) return 0;
    while (*end && isspace((unsigned char)*end)) end++;
    if (*end != '\0') return 0;
    *out = (uint64_t)v;
    return 1;
}

static void temper_apply_kv(bs_temper_profile_t *p, const temper_live_bounds_t *live,
                            temper_core_override_t *co, const char *key, const char *val) {
    if (strcasecmp(key, "base") == 0) {
        const temper_preset_t *pr = temper_find_preset_id(val);
        if (pr) {
            temper_apply_preset_clamp(p, pr, live);
            co->super_cores = p->super_cores;
            co->perf_cores  = p->perf_cores;
            co->eff_cores   = p->eff_cores;
            co->dirty       = 0;
        }
        return;
    }
    if (strcasecmp(key, "temper_id") == 0) {
        temper_copy_str(p->temper_id, sizeof(p->temper_id), val);
        return;
    }
    if (strcasecmp(key, "fence_off") == 0 || strcasecmp(key, "sw_emulate") == 0) {
        temper_apply_feat_list(p, live->hw_feats, val, strcasecmp(key, "sw_emulate") == 0 ? 1 : 0);
        return;
    }
    uint64_t parsed = 0ull;
    if (strcasecmp(key, "super_cores") == 0 || strcasecmp(key, "perf_cores") == 0 ||
        strcasecmp(key, "eff_cores") == 0) {
        if (!temper_parse_u64_strict(val, &parsed)) return;
        uint32_t v32 = (parsed > UINT32_MAX) ? UINT32_MAX : (uint32_t)parsed;
        if (strcasecmp(key, "super_cores") == 0) co->super_cores = v32;
        else if (strcasecmp(key, "perf_cores") == 0) co->perf_cores = v32;
        else co->eff_cores = v32;
        co->dirty = 1;
        return;
    }
    uint8_t *base = (uint8_t *)p;
    size_t n = sizeof(kTemperKvSpecs) / sizeof(kTemperKvSpecs[0]);
    for (size_t i = 0u; i < n; i++) {
        if (strcasecmp(kTemperKvSpecs[i].key, key) != 0) continue;
        if (!temper_parse_u64_strict(val, &parsed)) return;
        if (kTemperKvSpecs[i].kind == TKV_U64_CLAMP) {
            uint64_t cur = 0ull;
            (void)bs_mem_copy(nullptr, &cur, sizeof(cur), base + kTemperKvSpecs[i].offset, sizeof(cur));
            uint64_t next = temper_min_u64(cur, parsed);
            (void)bs_mem_copy(nullptr, base + kTemperKvSpecs[i].offset, sizeof(next), &next, sizeof(next));
        } else {
            uint32_t cur = 0u;
            uint32_t p32 = (parsed > UINT32_MAX) ? UINT32_MAX : (uint32_t)parsed;
            (void)bs_mem_copy(nullptr, &cur, sizeof(cur), base + kTemperKvSpecs[i].offset, sizeof(cur));
            uint32_t next = temper_min_u32(cur, p32);
            (void)bs_mem_copy(nullptr, base + kTemperKvSpecs[i].offset, sizeof(next), &next, sizeof(next));
            if (p->apple_gpu_family < 10u) p->max_tensor_rank = 0u;
        }
        return;
    }
}

static int temper_apply_file_override(bs_mem_t *mem, bs_temper_profile_t *p,
                                      const temper_live_bounds_t *live, const char *path) {
    size_t len = 0u;
    char *buf = (char *)bs_os_read_file_alloc(mem, path, 65536u, &len);
    if (!buf) return 0;
    temper_core_override_t co = { p->super_cores, p->perf_cores, p->eff_cores, 0 };
    char *cur = buf;
    while (cur && *cur) {
        char *nl = strchr(cur, '\n');
        if (nl) *nl++ = '\0';
        char *line = temper_trim(cur);
        cur = nl;
        if (line[0] == '\0' || line[0] == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq++ = '\0';
        temper_apply_kv(p, live, &co, temper_trim(line), temper_trim(eq));
    }
    if (co.dirty) {
        temper_clamp_core_clusters(p, live, co.super_cores, co.perf_cores, co.eff_cores);
    }
    bs_mem_host_free(mem, buf);
    return 1;
}

static void temper_apply_override(bs_mem_t *mem, bs_temper_profile_t *p,
                                  const temper_live_bounds_t *live, const char *spec) {
    if (!spec || !spec[0]) return;
    const temper_preset_t *pr = temper_find_preset_id(spec);
    if (!pr && strncasecmp(spec, "family:apple", 12u) == 0) {
        uint32_t fam = (uint32_t)strtoul(spec + 12u, nullptr, 10);
        pr = temper_find_family_preset(fam);
    }
    int applied = 0;
    if (pr) {
        temper_apply_preset_clamp(p, pr, live);
        applied = 1;
    } else if (bs_os_path_exists(spec)) {
        applied = temper_apply_file_override(mem, p, live, spec);
    }
    if (applied) {
        p->is_overridden = 1u;
        temper_copy_str(p->override_spec, sizeof(p->override_spec), spec);
    }
}

static const temper_win_gpu_spec_t *temper_find_win_gpu(const char *spec) {
    if (!spec || !spec[0] || strcasecmp(spec, "auto") == 0) return nullptr;
    for (uint32_t i = 0u; i < kWinGpuCatalogCount; i++) {
        if (strcasecmp(kWinGpuCatalog[i].id, spec) == 0 ||
            strcasecmp(kWinGpuCatalog[i].name, spec) == 0 ||
            strcasecmp(kWinGpuCatalog[i].alias, spec) == 0) return &kWinGpuCatalog[i];
    }
    return nullptr;
}

static const temper_win_gpu_spec_t *temper_pick_win_gpu_auto(const bs_temper_profile_t *p) {
    uint64_t ws = p->recommended_working_set;
    int ultra = (strstr(p->temper_id, "_ultra") != nullptr);
    int max_c = (strstr(p->temper_id, "_max")   != nullptr);
    int pro_c = (strstr(p->temper_id, "_pro")   != nullptr);
    if ((p->apple_gpu_family >= 9u && (max_c || ultra) && ws >= (24ull << 30)) ||
        (p->apple_gpu_family >= 8u && ultra && ws >= (40ull << 30))) return &kWinGpuCatalog[2];
    if ((p->apple_gpu_family >= 9u && (pro_c || ws >= (16ull << 30))) ||
        max_c || ultra) return &kWinGpuCatalog[1];
    return &kWinGpuCatalog[0];
}

static void temper_populate_win_gpu(bs_temper_profile_t *p, const char *override_or_null) {
    const char *spec = (override_or_null && override_or_null[0])
                           ? override_or_null : bs_forge_env_path("BLACKSMITH_WIN_GPU_TEMPER");
    const temper_win_gpu_spec_t *wg = temper_find_win_gpu(spec);
    uint32_t overridden = wg ? 1u : 0u;
    if (!wg) wg = temper_pick_win_gpu_auto(p);
    bs_temper_win_gpu_t *dst = &p->win_gpu;
    (void)bs_mem_zero(nullptr, dst, sizeof(*dst));
    temper_copy_str(dst->win_gpu_id, sizeof(dst->win_gpu_id), wg->id);
    temper_copy_str(dst->gpu_name, sizeof(dst->gpu_name), wg->name);
    temper_copy_str(dst->driver_name, sizeof(dst->driver_name), "NVIDIA");
    temper_copy_str(dst->driver_info, sizeof(dst->driver_info), "615.00 (Blacksmith Metal 4)");
    dst->vendor_id = 0x10DEu; dst->device_id = wg->device_id;
    dst->subsys_id = (wg->device_id << 16) | 0x10DEu; dst->revision = 0xA1u;
    dst->device_type = BS_TEMPER_GPU_TYPE_DISCRETE; dst->vk_driver_id = 4u;
    dst->vk_driver_version = (615u << 22);
    dst->win_driver_ver_hi = 0x00200000u; dst->win_driver_ver_lo = 0x000F1806u;
    dst->is_overridden = overridden;
    dst->nominal_vram_bytes = (uint64_t)wg->vram_gb << 30;
    dst->effective_vram_bytes = temper_min_u64(dst->nominal_vram_bytes, p->recommended_working_set);
}

bs_forge_temper_t *bs_forge_temper_create(bs_mem_t *mem, const struct bs_core *core,
                                          const char *override_or_null,
                                          const char *win_gpu_override_or_null) {
    bs_forge_temper_t *t = (bs_forge_temper_t *)bs_mem_host_calloc(mem, 1u, sizeof(*t));
    if (!t) return nullptr;
    t->mem                 = mem;
    t->profile.size        = (uint32_t)sizeof(t->profile);
    t->profile.abi_version = BS_TEMPER_ABI_VERSION;

    bs_os_hw_info_t hw;
    (void)bs_mem_zero(mem, &hw, sizeof(hw));
    if (bs_os_query_hw_info(&hw) == 0) {
        temper_populate_os(&t->profile, &hw);
    }

    const temper_preset_t *matched = temper_match_chip_name(t->profile.chip_name);
    if (core) {
        bs_core_caps_t caps;
        (void)bs_mem_zero(mem, &caps, sizeof(caps));
        bs_core_get_caps((struct bs_core *)core, &caps);
        char gpu_name[64] = { 0 }, gpu_arch[32] = { 0 };
        const bs_core_resource_contract_v1_t *rvt = bs_core_resource_get_contract_v1();
        bs_core_res_t *res = bs_core_get_res_lane((struct bs_core *)core);
        if (rvt && rvt->get_device_id && res) {
            (void)rvt->get_device_id(res, gpu_name, sizeof(gpu_name), gpu_arch, sizeof(gpu_arch));
        }
        temper_populate_from_core(&t->profile, &caps, gpu_name, gpu_arch);
        if (!matched) matched = temper_match_chip_name(gpu_name);
    } else {
        temper_populate_headless_defaults(&t->profile, matched);
    }

    if (matched) {
        temper_copy_str(t->profile.temper_id, sizeof(t->profile.temper_id), matched->temper_id);
    } else {
        (void)snprintf(t->profile.temper_id, sizeof(t->profile.temper_id),
                       "apple_family_%u", t->profile.apple_gpu_family);
    }

    const char *ov = (override_or_null && override_or_null[0])
                         ? override_or_null : bs_forge_env_path("BLACKSMITH_TEMPER");
    if (ov && ov[0]) {
        temper_live_bounds_t live = {
            .hw_feats      = t->profile.hw_features,
            .non_eff_cores = t->profile.super_cores + t->profile.perf_cores,
            .physical_cpus = t->profile.total_physical_cpus,
            .logical_cpus  = t->profile.total_logical_cpus,
        };
        temper_apply_override(mem, &t->profile, &live, ov);
    }
    temper_populate_win_gpu(&t->profile, win_gpu_override_or_null);
    return t;
}

void bs_forge_temper_destroy(bs_forge_temper_t *temper) {
    if (!temper) return;
    bs_mem_host_free(temper->mem, temper);
}

/* ---- Direct "forge.temper.v1" Contract Methods ---- */

static const bs_temper_profile_t *temper_vt_get_profile(const bs_forge_temper_t *t) {
    return t ? &t->profile : nullptr;
}

static bs_temper_exec_mode_t temper_vt_query_feature(const bs_forge_temper_t *t,
                                                     bs_temper_feature_t feat) {
    if (!t || (uint32_t)feat >= (uint32_t)BS_TEMPER_FEAT_COUNT) return BS_TEMPER_MODE_UNSUPPORTED;
    uint64_t bit = T_BIT(feat);
    if ((t->profile.hw_features & bit) != 0ull)      return BS_TEMPER_MODE_NATIVE_HW;
    if ((t->profile.sw_emul_features & bit) != 0ull) return BS_TEMPER_MODE_SW_EMULATE;
    return BS_TEMPER_MODE_UNSUPPORTED;
}

static int temper_vt_has_feature(const bs_forge_temper_t *t, bs_temper_feature_t feat) {
    return (temper_vt_query_feature(t, feat) != BS_TEMPER_MODE_UNSUPPORTED) ? 1 : 0;
}

static uint64_t temper_vt_clamp_buffer_bytes(const bs_forge_temper_t *t, uint64_t requested) {
    if (!t || requested == 0ull) return 0ull;
    uint64_t cap = t->profile.max_buffer_bytes;
    return (cap > 0ull && requested > cap) ? cap : requested;
}

static int temper_vt_validate_tex_dims(const bs_forge_temper_t *t, uint32_t dim_kind,
                                       uint32_t w, uint32_t h, uint32_t d_or_layers) {
    if (!t || w == 0u) return 0;
    const bs_temper_profile_t *p = &t->profile;
    switch (dim_kind) {
    case BS_TEMPER_TEX_DIM_1D:
        return (w <= p->max_tex_dim_2d && h <= 1u && d_or_layers <= 1u) ? 1 : 0;
    case BS_TEMPER_TEX_DIM_2D:
        return (h > 0u && w <= p->max_tex_dim_2d && h <= p->max_tex_dim_2d && d_or_layers <= 1u) ? 1 : 0;
    case BS_TEMPER_TEX_DIM_3D:
        return (h > 0u && d_or_layers > 0u &&
                w <= p->max_tex_dim_3d && h <= p->max_tex_dim_3d && d_or_layers <= p->max_tex_dim_3d) ? 1 : 0;
    case BS_TEMPER_TEX_DIM_CUBE:
        return (w == h && w <= p->max_tex_dim_2d &&
                (d_or_layers == 0u || d_or_layers == 6u ||
                 ((d_or_layers % 6u) == 0u && (d_or_layers / 6u) <= p->max_tex_array_layers))) ? 1 : 0;
    case BS_TEMPER_TEX_DIM_2D_ARRAY:
        return (h > 0u && d_or_layers > 0u &&
                w <= p->max_tex_dim_2d && h <= p->max_tex_dim_2d &&
                d_or_layers <= p->max_tex_array_layers) ? 1 : 0;
    default:
        return 0;
    }
}

static uint32_t temper_vt_recommend_workers(const bs_forge_temper_t *t, uint32_t desired) {
    if (!t) return 1u;
    uint32_t non_eff = t->profile.super_cores + t->profile.perf_cores;
    if (non_eff == 0u) non_eff = t->profile.total_physical_cpus;
    uint32_t cap = (non_eff > 1u) ? (non_eff - 1u) : 1u;
    if (cap > BS_FORGE_MAX_WORKERS) cap = BS_FORGE_MAX_WORKERS;
    if (desired == 0u || desired > cap) return cap;
    return desired;
}

static uint32_t temper_vt_list_presets(bs_temper_preset_info_t *out_items, uint32_t max_items) {
    if (!out_items || max_items == 0u) return kTemperCatalogCount;
    uint32_t n = (max_items < kTemperCatalogCount) ? max_items : kTemperCatalogCount;
    for (uint32_t i = 0u; i < n; i++) {
        (void)bs_mem_zero(nullptr, &out_items[i], sizeof(out_items[i]));
        temper_copy_str(out_items[i].temper_id, sizeof(out_items[i].temper_id),
                        kTemperCatalog[i].temper_id);
        temper_copy_str(out_items[i].display_name, sizeof(out_items[i].display_name),
                        kTemperCatalog[i].display_name);
        out_items[i].apple_gpu_family = kTemperCatalog[i].apple_gpu_family;
        out_items[i].min_ram_gb       = kTemperCatalog[i].min_ram_gb;
    }
    return n;
}

static uint32_t temper_vt_list_win_gpu_presets(bs_temper_win_gpu_preset_t *out_items, uint32_t max_items) {
    if (!out_items || max_items == 0u) return kWinGpuCatalogCount;
    uint32_t n = (max_items < kWinGpuCatalogCount) ? max_items : kWinGpuCatalogCount;
    for (uint32_t i = 0u; i < n; i++) {
        (void)bs_mem_zero(nullptr, &out_items[i], sizeof(out_items[i]));
        temper_copy_str(out_items[i].win_gpu_id, sizeof(out_items[i].win_gpu_id), kWinGpuCatalog[i].id);
        temper_copy_str(out_items[i].display_name, sizeof(out_items[i].display_name), kWinGpuCatalog[i].name);
        out_items[i].vendor_id = 0x10DEu;
        out_items[i].device_id = kWinGpuCatalog[i].device_id;
        out_items[i].vram_gb   = kWinGpuCatalog[i].vram_gb;
    }
    return n;
}

static int temper_vt_format_summary(const bs_forge_temper_t *t, char *out_buf, size_t cap) {
    if (!t || !out_buf || cap == 0u) return BS_FORGE_ERR_INVALID;
    const bs_temper_profile_t *p = &t->profile;
    const char *mode = p->is_overridden ? "override" : "live";
    (void)snprintf(out_buf, cap,
                   "%s (%s / Apple%u / %uS+%uP+%uE / %llu GiB / maxBuf=%llu MiB / tex2D=%u) [%s]",
                   p->temper_id, p->chip_name, p->apple_gpu_family,
                   p->super_cores, p->perf_cores, p->eff_cores,
                   (unsigned long long)(p->phys_mem_bytes >> 30),
                   (unsigned long long)(p->max_buffer_bytes >> 20),
                   p->max_tex_dim_2d, mode);
    return BS_FORGE_OK;
}

int bs_forge_temper_resolve_v1(bs_forge_temper_contract_v1_t *out) {
    if (!out) return BS_FORGE_ERR_INVALID;
    (void)bs_mem_zero(nullptr, out, sizeof(*out));
    out->size               = (uint32_t)sizeof(*out);
    out->abi_version        = BS_FORGE_TEMPER_CONTRACT_ABI_V1;
    out->get_profile        = temper_vt_get_profile;
    out->query_feature      = temper_vt_query_feature;
    out->has_feature        = temper_vt_has_feature;
    out->clamp_buffer_bytes = temper_vt_clamp_buffer_bytes;
    out->validate_tex_dims  = temper_vt_validate_tex_dims;
    out->recommend_workers  = temper_vt_recommend_workers;
    out->list_presets         = temper_vt_list_presets;
    out->format_summary       = temper_vt_format_summary;
    out->list_win_gpu_presets = temper_vt_list_win_gpu_presets;
    return BS_FORGE_OK;
}
