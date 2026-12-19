/*
 * Blacksmith/abi/bs_abi_binding.h
 * Pure-C23 Apple Metal 4 Hardware Binding-Scope & Spec-Constant ABI Facts (abi/, Rev 25 [A2]).
 *
 * Defines ONLY hardware scope bounds (Metal 4 ArgumentTable & vertex descriptor limits)
 * and hardware specialization-constant scalar types shared across Core, Spine, Forge, and Patrons.
 * Guest-specific binding indices and (set, binding) formulas live strictly inside their owning Patron.
 *
 * ZERO functions, ZERO state, ZERO Metal/OS/guest headers.
 * Includes ONLY C standard headers (<stdint.h>).
 */
#ifndef BS_ABI_BINDING_ABI_H
#define BS_ABI_BINDING_ABI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Apple Metal 4 hardware argument-table & vertex-descriptor scope ceilings
 * (verified against Apple Metal Feature Set Tables & MTL4ArgumentTable.h). */
#define BS_ABI_MAX_ARG_BUFS           31u  /* Buffer binding slots 0..30 */
#define BS_ABI_MAX_ARG_TEXS           128u /* Texture binding slots 0..127 */
#define BS_ABI_MAX_ARG_SMPS           16u  /* Sampler binding slots 0..15 */
#define BS_ABI_MAX_VTX_ATTRS          31u  /* Vertex attributes 0..30 */
#define BS_ABI_MAX_VTX_BINDS          31u  /* Vertex buffer layouts 0..30 */

/* Hardware specialization-constant scalar types & packed descriptor */
#define BS_SPEC_BOOL                  1u
#define BS_SPEC_INT8                  2u
#define BS_SPEC_UINT8                 3u
#define BS_SPEC_INT16                 4u
#define BS_SPEC_UINT16                5u
#define BS_SPEC_INT32                 6u
#define BS_SPEC_UINT32                7u
#define BS_SPEC_HALF                  8u
#define BS_SPEC_FLOAT                 9u

typedef struct bs_spec_const {
    uint32_t index;
    uint32_t type;     /* BS_SPEC_* */
    uint8_t  value[8]; /* Little-endian scalar payload */
} bs_spec_const_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_ABI_BINDING_ABI_H */
