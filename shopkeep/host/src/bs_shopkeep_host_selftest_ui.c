/* Blacksmith/shopkeep/host/src/bs_shopkeep_host_selftest_ui.c — RGB triangle + Overlay HUD banner. */
#include "bs_shopkeep_host_selftest_ui.h"
#include <math.h>
#include <stddef.h>

static void st_fill(uint8_t *bgra, uint32_t w, uint32_t h, uint32_t pitch,
                    uint32_t rx, uint32_t ry, uint32_t rw, uint32_t rh, uint32_t col) {
    for (uint32_t y = ry; y < ry + rh && y < h; y++) {
        uint8_t *row = bgra + (size_t)y * pitch;
        for (uint32_t x = rx; x < rx + rw && x < w; x++) {
            uint8_t *p = row + (size_t)x * 4u;
            p[0] = (uint8_t)col; p[1] = (uint8_t)(col >> 8);
            p[2] = (uint8_t)(col >> 16); p[3] = (uint8_t)(col >> 24);
        }
    }
}

static uint32_t st_glyph(char c) {
    static const uint32_t kL[26] = {
        0x4A9F91u,0xE9E9E0u,0x788870u,0xE999E0u,0xF8E8F0u,0xF8E880u,0x78B970u,0x99F990u,0xE444E0u,
        0x722A40u,0x9AC990u,0x8888F0u,0x9FF990u,0x9DFB90u,0x699960u,0xE9E880u,0x699B70u,0xE9EA90u,
        0x7861E0u,0xF44440u,0x999960u,0x999660u,0x99FF90u,0x966690u,0x996220u,0xF248F0u };
    static const uint32_t kD[10] = {
        0x699960u,0x4C44E0u,0xE168F0u,0xE161E0u,0x99F110u,0xF8E1E0u,0x78E960u,0xF12440u,0x696960u,0x6971E0u };
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    if (c >= 'A' && c <= 'Z') return kL[(uint32_t)(c - 'A')];
    if (c >= '0' && c <= '9') return kD[(uint32_t)(c - '0')];
    return (c == '-') ? 0x00F000u : (c == '.') ? 0x000040u : (c == ':') ? 0x040400u : (c == '/') ? 0x124800u : 0u;
}

static void st_text(uint8_t *bgra, uint32_t w, uint32_t h, uint32_t pitch,
                    uint32_t x, uint32_t y, uint32_t sc, const char *s, uint32_t col) {
    for (uint32_t i = 0u; s && s[i] && x + 5u * sc < w; i++, x += 5u * sc) {
        uint32_t bits = st_glyph(s[i]);
        for (uint32_t r = 0u; r < 5u; r++)
            for (uint32_t c = 0u; c < 4u; c++)
                if (((bits >> ((4u - r) * 4u + 4u)) & 0xFu) & (8u >> c))
                    st_fill(bgra, w, h, pitch, x + c * sc, y + r * sc, sc, sc, col);
    }
}

void bs_selftest_draw_rgb_triangle(uint8_t *bgra, uint32_t w, uint32_t h, uint32_t pitch, float phase_rad) {
    if (!bgra || !w || !h) return;
    float cx = (float)w * 0.5f, cy = (float)h * 0.5f, rad = ((w < h) ? (float)w : (float)h) * 0.36f, vx[3], vy[3];
    for (uint32_t i = 0u; i < 3u; i++) {
        float a = phase_rad + (float)i * 2.0943951f - 1.5707963f;
        vx[i] = cx + cosf(a) * rad; vy[i] = cy + sinf(a) * rad;
    }
    float den = (vy[1] - vy[2]) * (vx[0] - vx[2]) + (vx[2] - vx[1]) * (vy[0] - vy[2]);
    if (den == 0.0f) return;
    float inv = 1.0f / den;
    for (uint32_t y = 0u; y < h; y++) {
        float py = (float)y + 0.5f;
        uint8_t *row = bgra + (size_t)y * pitch;
        for (uint32_t x = 0u; x < w; x++) {
            float px = (float)x + 0.5f;
            float w0 = ((vy[1] - vy[2]) * (px - vx[2]) + (vx[2] - vx[1]) * (py - vy[2])) * inv;
            float w1 = ((vy[2] - vy[0]) * (px - vx[2]) + (vx[0] - vx[2]) * (py - vy[2])) * inv;
            float w2 = 1.0f - w0 - w1;
            uint8_t *p = row + (size_t)x * 4u;
            if (w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) {
                p[0] = (uint8_t)(w2 * 255.0f); p[1] = (uint8_t)(w1 * 255.0f); p[2] = (uint8_t)(w0 * 255.0f); p[3] = 255u;
            } else {
                uint8_t gr = (((x & 31u) == 0u) || ((y & 31u) == 0u)) ? 34u : 22u;
                p[0] = (uint8_t)(gr + 10u); p[1] = gr; p[2] = (uint8_t)(gr - 4u); p[3] = 255u;
            }
        }
    }
}

void bs_selftest_draw_overlay_banner(uint8_t *bgra, uint32_t w, uint32_t h, uint32_t pitch,
                                     uint32_t stage_idx, uint32_t stage_total, uint32_t pass_mask,
                                     uint32_t fail_mask, float progress_01, const char *l1, const char *l2) {
    if (!bgra || w < 32u || h < 24u) return;
    st_fill(bgra, w, h, pitch, 0u, 0u, w, h, 0xE2141A22u);
    st_fill(bgra, w, h, pitch, 0u, 0u, w, 3u, 0xFF46AFF0u);
    st_fill(bgra, w, h, pitch, 0u, h - 2u, w, 2u, 0xFF3C4B5Au);
    st_text(bgra, w, h, pitch, 14u, 12u, 2u, l1, 0xFFEBF0F5u);
    st_text(bgra, w, h, pitch, 14u, 32u, 2u, l2, 0xFF78C8F5u);
    float cl = (progress_01 < 0.0f) ? 0.0f : ((progress_01 > 1.0f) ? 1.0f : progress_01);
    uint32_t bw = (w > 28u) ? (w - 28u) : 4u;
    st_fill(bgra, w, h, pitch, 14u, h - 14u, bw, 6u, 0xFF2D343Cu);
    st_fill(bgra, w, h, pitch, 14u, h - 14u, (uint32_t)((float)bw * cl), 6u, 0xFF5ADC78u);
    for (uint32_t i = 0u; i < stage_total && i < 16u; i++) {
        uint32_t dx = (w > 20u + i * 16u) ? (w - 20u - i * 16u) : 14u;
        uint32_t dc = (fail_mask & (1u << i)) ? 0xFFF04646u : (pass_mask & (1u << i)) ? 0xFF50E16Eu
                    : (i == stage_idx) ? 0xFF4BBEF5u : 0xFF6E7378u;
        st_fill(bgra, w, h, pitch, dx, 14u, 10u, 10u, dc);
    }
}
