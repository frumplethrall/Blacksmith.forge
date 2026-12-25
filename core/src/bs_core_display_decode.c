/*
 * Blacksmith/core/src/bs_core_display_decode.c
 * Core Lane 6 (core_display, Layer 6.0): pure C23 (-std=c23 -Werror).
 *
 * Zero Metal, zero Objective-C, zero C++.
 * Owns table-driven pixel decoding, inspection region planning, BC/texel
 * statistics accumulation, and PNG/PPM snapshot encoding.
 */
#include "bs_core_display_internal.h"
#include "bs_bellows_hash.h"
#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define DISP_INSPECT_MAX_DIM_FULL 512u
#define DISP_INSPECT_CAP_DIM      256u
#define DISP_PNG_BLK_MAX          65535u

static uint16_t rd_u16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static float bits_to_f32(uint32_t bits) {
    float f = 0.0f;
    (void)bs_mem_copy(NULL, &f, sizeof(f), &bits, sizeof(bits));
    return f;
}

static float f16_to_f32(uint16_t h) {
    uint32_t s = ((uint32_t)(h & 0x8000u)) << 16;
    uint32_t e = (uint32_t)((h >> 10) & 0x1Fu);
    uint32_t m = (uint32_t)(h & 0x03FFu);
    if (e == 0u) {
        if (m == 0u) return bits_to_f32(s);
        while ((m & 0x0400u) == 0u) { m <<= 1; e++; }
        return bits_to_f32(s | ((127u - 14u - e) << 23) | ((m & 0x03FFu) << 13));
    }
    if (e == 31u) return bits_to_f32(s | 0x7F800000u | (m << 13));
    return bits_to_f32(s | ((e + (127u - 15u)) << 23) | (m << 13));
}

static float ufloat_to_f32(uint32_t v, uint32_t mbits) {
    uint32_t e = (v >> mbits) & 0x1Fu;
    uint32_t m = v & ((1u << mbits) - 1u);
    if (e == 0u) return (m == 0u) ? 0.0f : ldexpf((float)m, -14 - (int)mbits);
    if (e == 31u) return bits_to_f32(0x7F800000u | (m ? (1u << 22) : 0u));
    return ldexpf((float)((1u << mbits) | m), (int)e - 15 - (int)mbits);
}

static float snorm8_to_f32(uint8_t b) {
    float v = (float)(int8_t)b / 127.0f;
    return (v < -1.0f) ? -1.0f : v;
}

static float snorm16_to_f32(uint16_t u) {
    float v = (float)(int16_t)u / 32767.0f;
    return (v < -1.0f) ? -1.0f : v;
}

static void dec_r8u(const uint8_t *p, float o[4]) {
    o[0] = (float)p[0] / 255.0f; o[1] = 0.0f; o[2] = 0.0f; o[3] = 1.0f;
}
static void dec_r8s(const uint8_t *p, float o[4]) {
    o[0] = snorm8_to_f32(p[0]); o[1] = 0.0f; o[2] = 0.0f; o[3] = 1.0f;
}
static void dec_r8ui(const uint8_t *p, float o[4]) {
    o[0] = (float)p[0]; o[1] = 0.0f; o[2] = 0.0f; o[3] = 1.0f;
}
static void dec_rg8u(const uint8_t *p, float o[4]) {
    o[0] = (float)p[0] / 255.0f; o[1] = (float)p[1] / 255.0f; o[2] = 0.0f; o[3] = 1.0f;
}
static void dec_rg8s(const uint8_t *p, float o[4]) {
    o[0] = snorm8_to_f32(p[0]); o[1] = snorm8_to_f32(p[1]); o[2] = 0.0f; o[3] = 1.0f;
}
static void dec_rgba8u(const uint8_t *p, float o[4]) {
    o[0] = (float)p[0] / 255.0f; o[1] = (float)p[1] / 255.0f;
    o[2] = (float)p[2] / 255.0f; o[3] = (float)p[3] / 255.0f;
}
static void dec_rgba8s(const uint8_t *p, float o[4]) {
    o[0] = snorm8_to_f32(p[0]); o[1] = snorm8_to_f32(p[1]);
    o[2] = snorm8_to_f32(p[2]); o[3] = snorm8_to_f32(p[3]);
}
static void dec_rgba8ui(const uint8_t *p, float o[4]) {
    o[0] = (float)p[0]; o[1] = (float)p[1]; o[2] = (float)p[2]; o[3] = (float)p[3];
}
static void dec_bgra8u(const uint8_t *p, float o[4]) {
    o[0] = (float)p[2] / 255.0f; o[1] = (float)p[1] / 255.0f;
    o[2] = (float)p[0] / 255.0f; o[3] = (float)p[3] / 255.0f;
}
static void dec_r16u(const uint8_t *p, float o[4]) {
    o[0] = (float)rd_u16(p) / 65535.0f; o[1] = 0.0f; o[2] = 0.0f; o[3] = 1.0f;
}
static void dec_r16s(const uint8_t *p, float o[4]) {
    o[0] = snorm16_to_f32(rd_u16(p)); o[1] = 0.0f; o[2] = 0.0f; o[3] = 1.0f;
}
static void dec_r16ui(const uint8_t *p, float o[4]) {
    o[0] = (float)rd_u16(p); o[1] = 0.0f; o[2] = 0.0f; o[3] = 1.0f;
}
static void dec_r16f(const uint8_t *p, float o[4]) {
    o[0] = f16_to_f32(rd_u16(p)); o[1] = 0.0f; o[2] = 0.0f; o[3] = 1.0f;
}
static void dec_rg16u(const uint8_t *p, float o[4]) {
    o[0] = (float)rd_u16(p) / 65535.0f; o[1] = (float)rd_u16(p + 2) / 65535.0f;
    o[2] = 0.0f; o[3] = 1.0f;
}
static void dec_rg16ui(const uint8_t *p, float o[4]) {
    o[0] = (float)rd_u16(p); o[1] = (float)rd_u16(p + 2); o[2] = 0.0f; o[3] = 1.0f;
}
static void dec_rg16f(const uint8_t *p, float o[4]) {
    o[0] = f16_to_f32(rd_u16(p)); o[1] = f16_to_f32(rd_u16(p + 2));
    o[2] = 0.0f; o[3] = 1.0f;
}
static void dec_rgba16u(const uint8_t *p, float o[4]) {
    o[0] = (float)rd_u16(p) / 65535.0f;     o[1] = (float)rd_u16(p + 2) / 65535.0f;
    o[2] = (float)rd_u16(p + 4) / 65535.0f; o[3] = (float)rd_u16(p + 6) / 65535.0f;
}
static void dec_rgba16f(const uint8_t *p, float o[4]) {
    o[0] = f16_to_f32(rd_u16(p));     o[1] = f16_to_f32(rd_u16(p + 2));
    o[2] = f16_to_f32(rd_u16(p + 4)); o[3] = f16_to_f32(rd_u16(p + 6));
}
static void dec_r32f(const uint8_t *p, float o[4]) {
    o[0] = bits_to_f32(rd_u32(p)); o[1] = 0.0f; o[2] = 0.0f; o[3] = 1.0f;
}
static void dec_r32ui(const uint8_t *p, float o[4]) {
    o[0] = (float)rd_u32(p); o[1] = 0.0f; o[2] = 0.0f; o[3] = 1.0f;
}
static void dec_rg32f(const uint8_t *p, float o[4]) {
    o[0] = bits_to_f32(rd_u32(p)); o[1] = bits_to_f32(rd_u32(p + 4));
    o[2] = 0.0f; o[3] = 1.0f;
}
static void dec_rg32ui(const uint8_t *p, float o[4]) {
    o[0] = (float)rd_u32(p); o[1] = (float)rd_u32(p + 4); o[2] = 0.0f; o[3] = 1.0f;
}
static void dec_rgba32f(const uint8_t *p, float o[4]) {
    o[0] = bits_to_f32(rd_u32(p));     o[1] = bits_to_f32(rd_u32(p + 4));
    o[2] = bits_to_f32(rd_u32(p + 8)); o[3] = bits_to_f32(rd_u32(p + 12));
}
static void dec_rgba32ui(const uint8_t *p, float o[4]) {
    o[0] = (float)rd_u32(p);     o[1] = (float)rd_u32(p + 4);
    o[2] = (float)rd_u32(p + 8); o[3] = (float)rd_u32(p + 12);
}
static void dec_rgba32si(const uint8_t *p, float o[4]) {
    o[0] = (float)(int32_t)rd_u32(p);     o[1] = (float)(int32_t)rd_u32(p + 4);
    o[2] = (float)(int32_t)rd_u32(p + 8); o[3] = (float)(int32_t)rd_u32(p + 12);
}
static void dec_rgb10a2u(const uint8_t *p, float o[4]) {
    uint32_t v = rd_u32(p);
    o[0] = (float)(v & 0x3FFu) / 1023.0f;
    o[1] = (float)((v >> 10) & 0x3FFu) / 1023.0f;
    o[2] = (float)((v >> 20) & 0x3FFu) / 1023.0f;
    o[3] = (float)((v >> 30) & 0x3u) / 3.0f;
}
static void dec_rg11b10f(const uint8_t *p, float o[4]) {
    uint32_t v = rd_u32(p);
    o[0] = ufloat_to_f32(v & 0x7FFu, 6u);
    o[1] = ufloat_to_f32((v >> 11) & 0x7FFu, 6u);
    o[2] = ufloat_to_f32((v >> 22) & 0x3FFu, 5u);
    o[3] = 1.0f;
}
static void dec_rgb9e5f(const uint8_t *p, float o[4]) {
    uint32_t v = rd_u32(p);
    int e = (int)((v >> 27) & 0x1Fu);
    float s = ldexpf(1.0f, e - 24);
    o[0] = (float)(v & 0x1FFu) * s;
    o[1] = (float)((v >> 9) & 0x1FFu) * s;
    o[2] = (float)((v >> 18) & 0x1FFu) * s;
    o[3] = 1.0f;
}

/* Numeric MTLPixelFormat constants (parity-checked by static_assert in bs_core_display_inspect.m). */
static const core_disp_fmt_entry_t kDispFmtTable[] = {
    { 10u,  1u,  1u, 1u, dec_r8u,      CORE_DISP_SNAP_LINEAR     }, /* R8Unorm */
    { 12u,  1u,  1u, 1u, dec_r8s,      CORE_DISP_SNAP_LINEAR     }, /* R8Snorm */
    { 13u,  1u,  1u, 1u, dec_r8ui,     CORE_DISP_SNAP_UINT8      }, /* R8Uint */
    { 30u,  2u,  1u, 2u, dec_rg8u,     CORE_DISP_SNAP_LINEAR     }, /* RG8Unorm */
    { 32u,  2u,  1u, 2u, dec_rg8s,     CORE_DISP_SNAP_LINEAR     }, /* RG8Snorm */
    { 20u,  2u,  1u, 1u, dec_r16u,     CORE_DISP_SNAP_LINEAR     }, /* R16Unorm */
    { 22u,  2u,  1u, 1u, dec_r16s,     CORE_DISP_SNAP_LINEAR     }, /* R16Snorm */
    { 23u,  2u,  1u, 1u, dec_r16ui,    CORE_DISP_SNAP_UINT16     }, /* R16Uint */
    { 25u,  2u,  1u, 1u, dec_r16f,     CORE_DISP_SNAP_HDR_LINEAR }, /* R16Float */
    { 250u, 2u,  1u, 1u, dec_r16u,     CORE_DISP_SNAP_LINEAR     }, /* Depth16Unorm */
    { 60u,  4u,  1u, 2u, dec_rg16u,    CORE_DISP_SNAP_LINEAR     }, /* RG16Unorm */
    { 63u,  4u,  1u, 2u, dec_rg16ui,   CORE_DISP_SNAP_UINT16     }, /* RG16Uint */
    { 70u,  4u,  1u, 4u, dec_rgba8u,   CORE_DISP_SNAP_FAST_RGBA8 }, /* RGBA8Unorm */
    { 71u,  4u,  1u, 4u, dec_rgba8u,   CORE_DISP_SNAP_FAST_RGBA8 }, /* RGBA8Unorm_sRGB */
    { 72u,  4u,  1u, 4u, dec_rgba8s,   CORE_DISP_SNAP_LINEAR     }, /* RGBA8Snorm */
    { 73u,  4u,  1u, 4u, dec_rgba8ui,  CORE_DISP_SNAP_UINT8      }, /* RGBA8Uint */
    { 80u,  4u,  1u, 4u, dec_bgra8u,   CORE_DISP_SNAP_FAST_BGRA8 }, /* BGRA8Unorm */
    { 81u,  4u,  1u, 4u, dec_bgra8u,   CORE_DISP_SNAP_FAST_BGRA8 }, /* BGRA8Unorm_sRGB */
    { 90u,  4u,  1u, 4u, dec_rgb10a2u, CORE_DISP_SNAP_LINEAR     }, /* RGB10A2Unorm */
    { 92u,  4u,  1u, 3u, dec_rg11b10f, CORE_DISP_SNAP_HDR_LINEAR }, /* RG11B10Float */
    { 93u,  4u,  1u, 3u, dec_rgb9e5f,  CORE_DISP_SNAP_HDR_LINEAR }, /* RGB9E5Float */
    { 65u,  4u,  1u, 2u, dec_rg16f,    CORE_DISP_SNAP_HDR_LINEAR }, /* RG16Float */
    { 55u,  4u,  1u, 1u, dec_r32f,     CORE_DISP_SNAP_HDR_LINEAR }, /* R32Float */
    { 53u,  4u,  1u, 1u, dec_r32ui,    CORE_DISP_SNAP_UINT32     }, /* R32Uint */
    { 252u, 4u,  1u, 1u, dec_r32f,     CORE_DISP_SNAP_LINEAR     }, /* Depth32Float */
    { 110u, 8u,  1u, 4u, dec_rgba16u,  CORE_DISP_SNAP_LINEAR     }, /* RGBA16Unorm */
    { 115u, 8u,  1u, 4u, dec_rgba16f,  CORE_DISP_SNAP_HDR_LINEAR }, /* RGBA16Float */
    { 105u, 8u,  1u, 2u, dec_rg32f,    CORE_DISP_SNAP_HDR_LINEAR }, /* RG32Float */
    { 103u, 8u,  1u, 2u, dec_rg32ui,   CORE_DISP_SNAP_UINT32     }, /* RG32Uint */
    { 125u, 16u, 1u, 4u, dec_rgba32f,  CORE_DISP_SNAP_HDR_LINEAR }, /* RGBA32Float */
    { 123u, 16u, 1u, 4u, dec_rgba32ui, CORE_DISP_SNAP_UINT32     }, /* RGBA32Uint */
    { 124u, 16u, 1u, 4u, dec_rgba32si, CORE_DISP_SNAP_SINT32     }, /* RGBA32Sint */
    { 130u, 8u,  4u, 0u, NULL,         CORE_DISP_SNAP_LINEAR     }, /* BC1_RGBA */
    { 131u, 8u,  4u, 0u, NULL,         CORE_DISP_SNAP_LINEAR     }, /* BC1_RGBA_sRGB */
    { 132u, 16u, 4u, 0u, NULL,         CORE_DISP_SNAP_LINEAR     }, /* BC2_RGBA */
    { 133u, 16u, 4u, 0u, NULL,         CORE_DISP_SNAP_LINEAR     }, /* BC2_RGBA_sRGB */
    { 134u, 16u, 4u, 0u, NULL,         CORE_DISP_SNAP_LINEAR     }, /* BC3_RGBA */
    { 135u, 16u, 4u, 0u, NULL,         CORE_DISP_SNAP_LINEAR     }, /* BC3_RGBA_sRGB */
    { 140u, 8u,  4u, 0u, NULL,         CORE_DISP_SNAP_LINEAR     }, /* BC4_RUnorm */
    { 141u, 8u,  4u, 0u, NULL,         CORE_DISP_SNAP_LINEAR     }, /* BC4_RSnorm */
    { 142u, 16u, 4u, 0u, NULL,         CORE_DISP_SNAP_LINEAR     }, /* BC5_RGUnorm */
    { 143u, 16u, 4u, 0u, NULL,         CORE_DISP_SNAP_LINEAR     }, /* BC5_RGSnorm */
    { 150u, 16u, 4u, 0u, NULL,         CORE_DISP_SNAP_LINEAR     }, /* BC6H_RGBFloat */
    { 151u, 16u, 4u, 0u, NULL,         CORE_DISP_SNAP_LINEAR     }, /* BC6H_RGBUfloat */
    { 152u, 16u, 4u, 0u, NULL,         CORE_DISP_SNAP_LINEAR     }, /* BC7_RGBAUnorm */
    { 153u, 16u, 4u, 0u, NULL,         CORE_DISP_SNAP_LINEAR     }, /* BC7_RGBAUnorm_sRGB */
};

const core_disp_fmt_entry_t *core_disp_lookup_fmt(uint32_t mtl_fmt, int is_3d) {
    size_t n = sizeof(kDispFmtTable) / sizeof(kDispFmtTable[0]);
    for (size_t i = 0u; i < n; i++) {
        if (kDispFmtTable[i].mtl_fmt == mtl_fmt) {
            if (kDispFmtTable[i].block_dim > 1u && is_3d) return NULL;
            return &kDispFmtTable[i];
        }
    }
    return NULL;
}

typedef struct disp_axis_plan {
    uint32_t origin;
    uint32_t size;
    uint32_t cells;
    uint32_t step;
} disp_axis_plan_t;

static disp_axis_plan_t disp_plan_axis(uint32_t dim, int full, uint32_t max_cells, uint32_t mask) {
    if (full || dim <= DISP_INSPECT_CAP_DIM) {
        return (disp_axis_plan_t){ 0u, dim, 1u, 0u };
    }
    uint32_t cells = (max_cells > 1u) ? max_cells : 1u;
    uint32_t size  = DISP_INSPECT_CAP_DIM / cells;
    if (cells == 1u) {
        return (disp_axis_plan_t){ ((dim - size) / 2u) & ~mask, size, 1u, 0u };
    }
    return (disp_axis_plan_t){ 0u, size, cells, ((dim - size) / (cells - 1u)) & ~mask };
}

void core_disp_plan_region(uint32_t mw, uint32_t mh, const core_disp_fmt_entry_t *fe,
                           uint32_t max_cells, core_disp_region_plan_t *out) {
    int full = (mw <= DISP_INSPECT_MAX_DIM_FULL && mh <= DISP_INSPECT_MAX_DIM_FULL) ? 1 : 0;
    uint32_t mask = fe->block_dim - 1u;
    disp_axis_plan_t ax = disp_plan_axis(mw, full, max_cells, mask);
    disp_axis_plan_t ay = disp_plan_axis(mh, full, max_cells, mask);
    uint32_t rw = ax.size, rh = ay.size;
    if (ax.origin + rw < mw && (rw & mask) != 0u) rw &= ~mask;
    if (ay.origin + rh < mh && (rh & mask) != 0u) rh &= ~mask;
    if (rw == 0u) rw = mw;
    if (rh == 0u) rh = mh;
    uint32_t ux    = (rw + mask) / fe->block_dim;
    uint32_t uy    = (rh + mask) / fe->block_dim;
    uint64_t bpr64 = (((uint64_t)ux * (uint64_t)fe->unit_bytes) + 255ull) & ~255ull;
    uint64_t tot64 = bpr64 * (uint64_t)uy;
    uint32_t bpr   = (bpr64 <= (uint64_t)UINT32_MAX) ? (uint32_t)bpr64 : 0u;
    uint32_t bytes = (bpr != 0u && tot64 <= (uint64_t)UINT32_MAX) ? (uint32_t)tot64 : 0u;
    *out = (core_disp_region_plan_t){
        .xo = ax.origin, .yo = ay.origin, .rw = rw, .rh = rh,
        .ux = ux, .uy = uy, .bpr = bpr, .bytes = bytes,
        .nx = ax.cells, .ny = ay.cells, .step_x = ax.step, .step_y = ay.step,
    };
}

int core_disp_cell_has_data(const uint8_t *cell, const core_disp_region_plan_t *plan,
                            uint32_t unit_bytes) {
    for (uint32_t y = 0u; y < plan->uy; y++) {
        const uint8_t *row = cell + (size_t)y * (size_t)plan->bpr;
        for (uint32_t x = 0u; x < plan->ux * unit_bytes; x++) {
            if (row[x] != 0u) return 1;
        }
    }
    return 0;
}

static void record_raw_u32_unit(const uint32_t u[4], int is_allones,
                                bs_core_tex_stats_t *st, int *io_sample_tier) {
    int nz = ((u[0] | u[1] | u[2] | u[3]) != 0u) ? 1 : 0;
    if (nz)         st->raw_nonzero_units++;
    if (is_allones) st->raw_allones_units++;
    int tier = !nz ? 0 : (is_allones ? 1 : 2);
    if (tier > *io_sample_tier) {
        *io_sample_tier = tier;
        for (uint32_t k = 0u; k < 4u; k++) st->raw_sample_u32[k] = u[k];
    }
}

void core_disp_accumulate_bc_stats(const uint8_t *buf, uint32_t bx, uint32_t by, uint32_t bpr,
                                   uint32_t block_bytes, bs_core_tex_stats_t *st) {
    st->is_bc_raw = 1u;
    int sample_tier = 0;
    for (uint32_t y = 0u; y < by; y++) {
        const uint8_t *row = buf + (size_t)y * (size_t)bpr;
        for (uint32_t x = 0u; x < bx; x++) {
            const uint8_t *bp = row + (size_t)x * (size_t)block_bytes;
            uint32_t u[4] = { rd_u32(bp), rd_u32(bp + 4), 0u, 0u };
            if (block_bytes >= 16u) {
                u[2] = rd_u32(bp + 8);
                u[3] = rd_u32(bp + 12);
            }
            st->sampled_texels++;
            if ((u[0] | u[1] | u[2] | u[3]) == 0u) st->zero_texels++;
            int ff = (u[0] == 0xFFFFFFFFu && u[1] == 0xFFFFFFFFu &&
                      (block_bytes < 16u || (u[2] == 0xFFFFFFFFu && u[3] == 0xFFFFFFFFu))) ? 1 : 0;
            record_raw_u32_unit(u, ff, st, &sample_tier);
        }
    }
}

void core_disp_accumulate_tex_stats(const uint8_t *buf, uint32_t rw, uint32_t rh, uint32_t bpr,
                                    const core_disp_fmt_entry_t *fe, bs_core_tex_stats_t *st) {
    double sum[4] = { 0.0, 0.0, 0.0, 0.0 };
    uint32_t finite_cnt = 0u;
    int sample_tier = 0;
    int min_init = 0;
    for (uint32_t ch = 0u; ch < 4u; ch++) {
        st->min_rgba[ch] = 0.0f; st->max_rgba[ch] = 0.0f; st->mean_rgba[ch] = 0.0f;
    }
    for (uint32_t y = 0u; y < rh; y++) {
        const uint8_t *row = buf + (size_t)y * (size_t)bpr;
        for (uint32_t x = 0u; x < rw; x++) {
            const uint8_t *tp = row + (size_t)x * (size_t)fe->unit_bytes;
            if (fe->unit_bytes == 16u) {
                uint32_t u[4] = { rd_u32(tp), rd_u32(tp + 4), rd_u32(tp + 8), rd_u32(tp + 12) };
                int ff = (u[0] == 0xFFFFFFFFu && u[1] == 0xFFFFFFFFu &&
                          u[2] == 0xFFFFFFFFu && u[3] == 0xFFFFFFFFu) ? 1 : 0;
                record_raw_u32_unit(u, ff, st, &sample_tier);
            }
            float v[4];
            fe->dec(tp, v);
            st->sampled_texels++;
            int has_nan = 0, has_inf = 0, has_neg = 0, all_zero = 1;
            for (uint32_t ch = 0u; ch < fe->chans; ch++) {
                if (isnan(v[ch]))      has_nan = 1;
                else if (isinf(v[ch])) has_inf = 1;
                else {
                    if (v[ch] < 0.0f)  has_neg = 1;
                    if (v[ch] != 0.0f) all_zero = 0;
                }
            }
            if (has_nan)  { st->nan_texels++; continue; }
            if (has_inf)  { st->inf_texels++; continue; }
            if (has_neg)  st->neg_texels++;
            if (all_zero) st->zero_texels++;
            for (uint32_t ch = 0u; ch < 4u; ch++) {
                if (!min_init) {
                    st->min_rgba[ch] = v[ch]; st->max_rgba[ch] = v[ch];
                } else {
                    if (v[ch] < st->min_rgba[ch]) st->min_rgba[ch] = v[ch];
                    if (v[ch] > st->max_rgba[ch]) st->max_rgba[ch] = v[ch];
                }
                sum[ch] += (double)v[ch];
            }
            min_init = 1;
            finite_cnt++;
        }
    }
    if (finite_cnt > 0u) {
        double inv = 1.0 / (double)finite_cnt;
        for (uint32_t ch = 0u; ch < 4u; ch++) st->mean_rgba[ch] = (float)(sum[ch] * inv);
    }
}

static uint8_t snap_f32_to_u8(float v, bool apply_srgb) {
    if (!isfinite(v) || v <= 0.0f) return 0u;
    if (v >= 1.0f) return 255u;
    float s = apply_srgb
                  ? ((v <= 0.0031308f) ? (v * 12.92f)
                                       : (1.055f * powf(v, 1.0f / 2.4f) - 0.055f))
                  : v;
    int iv = (int)(s * 255.0f + 0.5f);
    return (uint8_t)((iv < 0) ? 0 : ((iv > 255) ? 255 : iv));
}

static uint8_t snap_norm_ch(float v, core_disp_snap_mode_t mode) {
    switch (mode) {
        case CORE_DISP_SNAP_UINT8:      return snap_f32_to_u8(v * (1.0f / 255.0f), false);
        case CORE_DISP_SNAP_UINT16:     return snap_f32_to_u8(v * (1.0f / 65535.0f), false);
        case CORE_DISP_SNAP_UINT32:     return snap_f32_to_u8(v * (1.0f / 4294967295.0f), false);
        case CORE_DISP_SNAP_SINT32:     return snap_f32_to_u8(v * (0.5f / 2147483647.0f) + 0.5f, false);
        case CORE_DISP_SNAP_HDR_LINEAR: return snap_f32_to_u8(v, true);
        default:                        return snap_f32_to_u8(v, false);
    }
}

static void snap_decode_row_rgb8(const uint8_t *src, uint32_t w,
                                 const core_disp_fmt_entry_t *fe, uint8_t *dst_rgb) {
    if (fe->snap_mode == CORE_DISP_SNAP_FAST_BGRA8) {
        for (uint32_t x = 0u; x < w; x++) {
            dst_rgb[x * 3u + 0u] = src[x * 4u + 2u];
            dst_rgb[x * 3u + 1u] = src[x * 4u + 1u];
            dst_rgb[x * 3u + 2u] = src[x * 4u + 0u];
        }
        return;
    }
    if (fe->snap_mode == CORE_DISP_SNAP_FAST_RGBA8) {
        for (uint32_t x = 0u; x < w; x++) {
            dst_rgb[x * 3u + 0u] = src[x * 4u + 0u];
            dst_rgb[x * 3u + 1u] = src[x * 4u + 1u];
            dst_rgb[x * 3u + 2u] = src[x * 4u + 2u];
        }
        return;
    }
    for (uint32_t x = 0u; x < w; x++) {
        float v[4];
        fe->dec(src + (size_t)x * (size_t)fe->unit_bytes, v);
        float r = v[0];
        float g = (fe->chans >= 2u) ? v[1] : v[0];
        float b = (fe->chans >= 3u) ? v[2] : ((fe->chans == 1u) ? v[0] : 0.0f);
        dst_rgb[x * 3u + 0u] = snap_norm_ch(r, fe->snap_mode);
        dst_rgb[x * 3u + 1u] = snap_norm_ch(g, fe->snap_mode);
        dst_rgb[x * 3u + 2u] = snap_norm_ch(b, fe->snap_mode);
    }
}

static void wr_be32(uint8_t out[4], uint32_t v) {
    out[0] = (uint8_t)(v >> 24); out[1] = (uint8_t)(v >> 16);
    out[2] = (uint8_t)(v >> 8);  out[3] = (uint8_t)(v & 0xFFu);
}

static int png_write_chunk(bs_os_file_t *fp, const char type[4], const uint8_t *data, uint32_t len) {
    uint8_t hdr[8];
    wr_be32(hdr, len);
    (void)bs_mem_copy(NULL, hdr + 4, 4u, type, 4u);
    uint32_t crc = bs_hash_crc32_bytes(BS_HASH_CRC32_SEED, type, 4u);
    if (len > 0u && data) crc = bs_hash_crc32_bytes(crc, data, len);
    uint8_t crc_be[4];
    wr_be32(crc_be, crc);
    if (bs_os_file_write(fp, hdr, 8u) != 8u) return 0;
    if (len > 0u && data && bs_os_file_write(fp, data, len) != len) return 0;
    return (bs_os_file_write(fp, crc_be, 4u) == 4u) ? 1 : 0;
}

static int png_flush_stored_block(bs_os_file_t *fp, const uint8_t *blk, uint32_t n, int is_final,
                                  uint32_t *io_crc, uint32_t *io_a1, uint32_t *io_a2) {
    uint8_t bhdr[5];
    bhdr[0] = is_final ? 1u : 0u;
    bhdr[1] = (uint8_t)(n & 0xFFu);
    bhdr[2] = (uint8_t)((n >> 8) & 0xFFu);
    bhdr[3] = (uint8_t)(~n & 0xFFu);
    bhdr[4] = (uint8_t)((~n >> 8) & 0xFFu);
    *io_crc = bs_hash_crc32_bytes(*io_crc, bhdr, 5u);
    if (bs_os_file_write(fp, bhdr, 5u) != 5u) return 0;
    if (n > 0u) {
        *io_crc = bs_hash_crc32_bytes(*io_crc, blk, n);
        if (bs_os_file_write(fp, blk, n) != n) return 0;
        uint32_t s1 = *io_a1, s2 = *io_a2;
        for (uint32_t i = 0u; i < n; i++) {
            s1 += blk[i];
            if (s1 >= 65521u) s1 -= 65521u;
            s2 += s1;
            if (s2 >= 65521u) s2 -= 65521u;
        }
        *io_a1 = s1; *io_a2 = s2;
    }
    return 1;
}

static int snap_write_png(bs_os_file_t *fp, const uint8_t *raw, uint32_t w, uint32_t h,
                          uint32_t bpr, const core_disp_fmt_entry_t *fe) {
    static const uint8_t kPngSig[8] = { 0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au };
    uint64_t row_bytes = 1ull + (uint64_t)w * 3ull;
    uint64_t raw_len   = (uint64_t)h * row_bytes;
    uint64_t nblocks   = (raw_len == 0ull) ? 1ull : ((raw_len + DISP_PNG_BLK_MAX - 1ull) / DISP_PNG_BLK_MAX);
    uint64_t idat_len  = 2ull + nblocks * 5ull + raw_len + 4ull;
    if (idat_len > 0x7FFFFFFFull) return BS_CORE_ERR_INVALID;

    uint8_t *row_buf = (uint8_t *)bs_mem_host_alloc(NULL, row_bytes, 16u);
    uint8_t *blk_buf = (uint8_t *)bs_mem_host_alloc(NULL, DISP_PNG_BLK_MAX, 16u);
    if (!row_buf || !blk_buf) {
        bs_mem_host_free(NULL, blk_buf);
        bs_mem_host_free(NULL, row_buf);
        return BS_CORE_ERR_DEVICE;
    }

    int ok = (bs_os_file_write(fp, kPngSig, 8u) == 8u);
    uint8_t ihdr[13] = { 0 };
    wr_be32(ihdr + 0, w);
    wr_be32(ihdr + 4, h);
    ihdr[8] = 8u; ihdr[9] = 2u;
    if (ok) ok = png_write_chunk(fp, "IHDR", ihdr, 13u);

    uint8_t idat_hdr[10];
    wr_be32(idat_hdr, (uint32_t)idat_len);
    (void)bs_mem_copy(NULL, idat_hdr + 4, 4u, "IDAT", 4u);
    idat_hdr[8] = 0x78u; idat_hdr[9] = 0x01u;
    uint32_t icrc = bs_hash_crc32_bytes(BS_HASH_CRC32_SEED, idat_hdr + 4, 6u);
    if (ok) ok = (bs_os_file_write(fp, idat_hdr, 10u) == 10u);

    uint32_t blk_pos = 0u, a1 = 1u, a2 = 0u;
    uint64_t rem = raw_len;
    for (uint32_t y = 0u; y < h && ok; y++) {
        row_buf[0] = 0u;
        snap_decode_row_rgb8(raw + (size_t)y * (size_t)bpr, w, fe, row_buf + 1);
        uint64_t off = 0u;
        while (off < row_bytes && ok) {
            uint64_t avail = (uint64_t)(DISP_PNG_BLK_MAX - blk_pos);
            uint32_t take  = (uint32_t)((row_bytes - off < avail) ? (row_bytes - off) : avail);
            (void)bs_mem_copy(NULL, blk_buf + blk_pos, DISP_PNG_BLK_MAX - blk_pos, row_buf + off, take);
            blk_pos += take; off += take; rem -= take;
            if (blk_pos == DISP_PNG_BLK_MAX || rem == 0ull) {
                ok = png_flush_stored_block(fp, blk_buf, blk_pos, (rem == 0ull) ? 1 : 0, &icrc, &a1, &a2);
                blk_pos = 0u;
            }
        }
    }
    if (ok && raw_len == 0ull) ok = png_flush_stored_block(fp, blk_buf, 0u, 1, &icrc, &a1, &a2);
    uint8_t tail[8];
    wr_be32(tail + 0, (a2 << 16) | a1);
    icrc = bs_hash_crc32_bytes(icrc, tail, 4u);
    wr_be32(tail + 4, icrc);
    if (ok) ok = (bs_os_file_write(fp, tail, 8u) == 8u);
    if (ok) ok = png_write_chunk(fp, "IEND", NULL, 0u);

    bs_mem_host_free(NULL, blk_buf);
    bs_mem_host_free(NULL, row_buf);
    return ok ? BS_CORE_OK : BS_CORE_ERR_DEVICE;
}

static int snap_write_ppm(bs_os_file_t *fp, const uint8_t *raw, uint32_t w, uint32_t h,
                          uint32_t bpr, const core_disp_fmt_entry_t *fe) {
    uint64_t row_bytes = (uint64_t)w * 3ull;
    uint8_t *row_buf = (uint8_t *)bs_mem_host_alloc(NULL, row_bytes, 16u);
    if (!row_buf) return BS_CORE_ERR_DEVICE;
    int ok = (bs_os_file_printf(fp, "P6\n%u %u\n255\n", w, h) > 0);
    for (uint32_t y = 0u; y < h && ok; y++) {
        snap_decode_row_rgb8(raw + (size_t)y * (size_t)bpr, w, fe, row_buf);
        ok = (bs_os_file_write(fp, row_buf, (size_t)row_bytes) == (size_t)row_bytes);
    }
    bs_mem_host_free(NULL, row_buf);
    return ok ? BS_CORE_OK : BS_CORE_ERR_DEVICE;
}

static bool snap_path_is_png(const char *path) {
    if (!path) return false;
    size_t n = strlen(path);
    if (n < 4u) return false;
    return (path[n - 4u] == '.' &&
            (path[n - 3u] == 'p' || path[n - 3u] == 'P') &&
            (path[n - 2u] == 'n' || path[n - 2u] == 'N') &&
            (path[n - 1u] == 'g' || path[n - 1u] == 'G'));
}

int core_disp_write_image_file(bs_nibbler_t *nibbler, const char *out_path, const uint8_t *raw,
                               uint32_t w, uint32_t h, uint32_t bpr,
                               const core_disp_fmt_entry_t *fe) {
    if (!out_path || out_path[0] == '\0' || !raw || !fe) return BS_CORE_ERR_INVALID;
    bs_os_file_t *fp = bs_os_file_open(out_path, BS_OS_FILE_WRITE_TRUNC);
    if (!fp) {
        bs_nibbler_fault(nibbler, "core.display", BS_NIB_LEVEL_ERROR,
                         "snap_file_open_fail", __func__, w, h,
                         BS_NIB_FMT_U32, "bpr", bpr);
        return BS_CORE_ERR_DEVICE;
    }
    int rc = snap_path_is_png(out_path)
                 ? snap_write_png(fp, raw, w, h, bpr, fe)
                 : snap_write_ppm(fp, raw, w, h, bpr, fe);
    if (bs_os_file_close(fp) != 0 && rc == BS_CORE_OK) rc = BS_CORE_ERR_DEVICE;
    if (rc != BS_CORE_OK) {
        bs_nibbler_fault(nibbler, "core.display", BS_NIB_LEVEL_ERROR,
                         "snap_file_write_fail", __func__, w, h,
                         BS_NIB_FMT_I32, "rc", (uint32_t)rc);
    }
    return rc;
}
