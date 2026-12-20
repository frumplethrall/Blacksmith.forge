/* Blacksmith/shopkeep/host/src/bs_shopkeep_host_selftest_ui.h */
#ifndef BS_SHOPKEEP_HOST_SELFTEST_UI_H
#define BS_SHOPKEEP_HOST_SELFTEST_UI_H
#include <stdint.h>
void bs_selftest_draw_rgb_triangle(uint8_t *bgra, uint32_t w, uint32_t h, uint32_t pitch, float phase_rad);
void bs_selftest_draw_overlay_banner(uint8_t *bgra, uint32_t w, uint32_t h, uint32_t pitch,
                                     uint32_t stage_idx, uint32_t stage_total, uint32_t pass_mask,
                                     uint32_t fail_mask, float progress_01, const char *l1, const char *l2);
#endif
