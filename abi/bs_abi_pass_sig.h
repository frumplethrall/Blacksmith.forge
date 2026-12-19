/*
 * Blacksmith/abi/bs_abi_pass_sig.h
 * Pure-C23 Render-Pass & PSO Attachment Signature Fact (abi/, Rev 25 [A2]).
 *
 * Shared across Patrons, Smelter, Tongs, Anvil (pass fusion requires matching
 * pass signatures), core_shader, and core_command.
 *
 * ZERO functions, ZERO state, ZERO Metal/OS/guest headers.
 * Includes ONLY C standard headers (<stdint.h>).
 */
#ifndef BS_ABI_PASS_SIG_H
#define BS_ABI_PASS_SIG_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_ABI_MAX_COLOR_ATTS 8u

typedef struct bs_pass_sig {
    uint64_t hash;
    uint16_t color_fmts[BS_ABI_MAX_COLOR_ATTS];
    uint16_t depth_fmt;
    uint16_t stencil_fmt;
    uint8_t  sample_count;
    uint8_t  valid;
    uint8_t  no_rast;
    uint8_t  _pad;
} bs_pass_sig_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_ABI_PASS_SIG_H */
