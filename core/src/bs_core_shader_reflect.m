/*
 * Blacksmith/core/src/bs_core_shader_reflect.m
 * Core Lane 3 (core_shader, Layer 3.0a): plain Objective-C (-std=c23 -fno-objc-arc, zero C++).
 *
 * Single owner of Metal 4 shader reflection extraction (MTLRenderPipelineReflection /
 * MTLComputePipelineReflection -> bs_core_pso_manifest_t) and attachment pass signatures
 * (bs_pass_sig_t).
 */
#include "bs_core_shader_internal.h"
#include "bs_bellows_hash.h"
#include "bs_bellows_mem_ops.h"

_Static_assert(BS_CORE_MAX_COLOR_ATTS == BS_ABI_MAX_COLOR_ATTS, "color attachment cap mismatch");

/* Immutable LUT mapping MTLDataType (0..55) -> 2-bit dtype family (BS_CORE_DT_*). */
static const uint8_t kMtlDataTypeToDtype[56] = {
    /* 0..7   */ 0u, 0u, 0u, BS_CORE_DT_FLOAT, BS_CORE_DT_FLOAT, BS_CORE_DT_FLOAT, BS_CORE_DT_FLOAT, 0u,
    /* 8..15  */ 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u,
    /* 16..23 */ BS_CORE_DT_FLOAT, BS_CORE_DT_FLOAT, BS_CORE_DT_FLOAT, BS_CORE_DT_FLOAT, 0u, 0u, 0u, 0u,
    /* 24..31 */ 0u, 0u, 0u, 0u, 0u, BS_CORE_DT_SINT, BS_CORE_DT_SINT, BS_CORE_DT_SINT,
    /* 32..39 */ BS_CORE_DT_SINT, BS_CORE_DT_UINT, BS_CORE_DT_UINT, BS_CORE_DT_UINT, BS_CORE_DT_UINT,
                 BS_CORE_DT_SINT, BS_CORE_DT_SINT, BS_CORE_DT_SINT,
    /* 40..47 */ BS_CORE_DT_SINT, BS_CORE_DT_UINT, BS_CORE_DT_UINT, BS_CORE_DT_UINT, BS_CORE_DT_UINT,
                 BS_CORE_DT_SINT, BS_CORE_DT_SINT, BS_CORE_DT_SINT,
    /* 48..55 */ BS_CORE_DT_SINT, BS_CORE_DT_UINT, BS_CORE_DT_UINT, BS_CORE_DT_UINT, BS_CORE_DT_UINT,
                 0u, 0u, 0u
};

uint8_t core_shader_map_mtl_data_type(MTLDataType dt) {
    NSUInteger v = (NSUInteger)dt;
    return (v < 56u) ? kMtlDataTypeToDtype[v] : BS_CORE_DT_ANY;
}

void core_shader_copy_hw_scope(const bs_core_shader_t *sh, bs_core_hw_scope_t *out) {
    if (!out) return;
    if (!sh) {
        (void)bs_mem_zero(NULL, out, sizeof(*out));
        return;
    }
    bs_lock_t *lk = (bs_lock_t *)&sh->hw_scope_lock;
    bs_lock_lock(lk);
    (void)bs_mem_copy(NULL, out, sizeof(*out), &sh->hw_scope, sizeof(sh->hw_scope));
    bs_lock_unlock(lk);
}

void core_shader_pass_sig_finalize(bs_pass_sig_t *sig) {
    if (!sig) return;
    if (sig->sample_count == 0u) sig->sample_count = 1u;
    uint32_t words[6] = {
        (uint32_t)sig->color_fmts[0] | ((uint32_t)sig->color_fmts[1] << 16),
        (uint32_t)sig->color_fmts[2] | ((uint32_t)sig->color_fmts[3] << 16),
        (uint32_t)sig->color_fmts[4] | ((uint32_t)sig->color_fmts[5] << 16),
        (uint32_t)sig->color_fmts[6] | ((uint32_t)sig->color_fmts[7] << 16),
        (uint32_t)sig->depth_fmt     | ((uint32_t)sig->stencil_fmt   << 16),
        (uint32_t)sig->sample_count
    };
    uint64_t h = bs_hash_fnv64_u32s(BS_HASH_FNV64_SEED, words, 6u);
    sig->hash  = (h != 0ull) ? h : 1ull;
    sig->valid = 1u;
}

static void pass_sig_populate_common(bs_pass_sig_t *out, int no_rast,
                                     uint32_t color_format, uint32_t extra_count,
                                     const uint32_t *extra_formats,
                                     uint32_t depth_format, uint32_t sample_count) {
    out->no_rast = (uint8_t)no_rast;
    if (!no_rast) {
        out->color_fmts[0] = (color_format != 0xFFFFFFFFu) ? (uint16_t)color_format : 0u;
        uint32_t ec = extra_count;
        if (ec > BS_CORE_MAX_COLOR_ATTS - 1u) ec = BS_CORE_MAX_COLOR_ATTS - 1u;
        for (uint32_t i = 0u; i < ec; i++) {
            uint32_t ef = extra_formats[i];
            out->color_fmts[i + 1u] = (ef != 0xFFFFFFFFu) ? (uint16_t)ef : 0u;
        }
    }
    uint32_t df = (depth_format != 0xFFFFFFFFu) ? depth_format : 0u;
    int stencil_only = (df == (uint32_t)MTLPixelFormatStencil8 ||
                        df == (uint32_t)MTLPixelFormatX32_Stencil8) ? 1 : 0;
    out->depth_fmt    = stencil_only ? 0u : (uint16_t)df;
    out->stencil_fmt  = (stencil_only || df == (uint32_t)MTLPixelFormatDepth32Float_Stencil8)
                            ? (uint16_t)df : 0u;
    out->sample_count = (uint8_t)(sample_count ? sample_count : 1u);
    core_shader_pass_sig_finalize(out);
}

void core_shader_pass_sig_from_pso(const bs_core_pso_desc_t *pkt, bs_pass_sig_t *out) {
    if (!out) return;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    if (!pkt) return;
    int no_rast = ((pkt->pso_flags & BS_CORE_PSO_FLAG_RASTER_DISCARD) != 0u) ? 1 : 0;
    pass_sig_populate_common(out, no_rast, pkt->color_format, pkt->extra_color_count,
                             pkt->extra_color_formats, pkt->depth_format, pkt->sample_count);
}

void core_shader_pass_sig_from_mesh_pso(const bs_core_mesh_pso_desc_t *pkt, bs_pass_sig_t *out) {
    if (!out) return;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    if (!pkt) return;
    int no_rast = (pkt->raster_discard != 0u ||
                   (pkt->pso_flags & BS_CORE_PSO_FLAG_RASTER_DISCARD) != 0u ||
                   pkt->fs_entry[0] == '\0') ? 1 : 0;
    pass_sig_populate_common(out, no_rast, pkt->color_format, pkt->extra_color_count,
                             pkt->extra_color_formats, pkt->depth_format, pkt->sample_count);
}

void core_shader_attach_reflection(bs_nibbler_t *nibbler, MTL4PipelineDescriptor *pd) {
    if (!nibbler || bs_nibbler_get_mode(nibbler) != BS_NIBBLER_CAPTURE || !pd) return;
    MTL4PipelineOptions *opts = [[MTL4PipelineOptions alloc] init];
    opts.shaderReflection = MTL4ShaderReflectionBindingInfo;
    pd.options = opts;
    [opts release];
}

static void reflect_merge_bindings(NSArray<id<MTLBinding>> *bindings,
                                   const bs_core_hw_scope_t *scope,
                                   uint32_t draw_id_slot,
                                   bs_core_pso_manifest_t *out) {
    if (!bindings || !out) return;
    uint32_t max_bufs = (scope && scope->max_arg_buf_binds > 0u) ? scope->max_arg_buf_binds : 31u;
    uint32_t max_texs = (scope && scope->max_arg_tex_binds > 0u) ? scope->max_arg_tex_binds : 128u;
    uint32_t max_smps = (scope && scope->max_arg_smp_binds > 0u) ? scope->max_arg_smp_binds : 16u;
    if (max_bufs > 32u) max_bufs = 32u;
    if (max_texs > CORE_SH_MANIFEST_TEX_CHUNKS * 32u) max_texs = CORE_SH_MANIFEST_TEX_CHUNKS * 32u;
    if (max_smps > 16u) max_smps = 16u;
    for (id<MTLBinding> b in bindings) {
        if (!b.used || !b.argument) continue;
        NSUInteger idx = b.index;
        MTLBindingType bt = b.type;
        if (bt == MTLBindingTypeBuffer) {
            if (idx < max_bufs && (uint32_t)idx != draw_id_slot) {
                out->req_buf_mask |= (1u << (uint32_t)idx);
            }
        } else if (bt == MTLBindingTypeTexture) {
            if (idx < max_texs) {
                id<MTLTextureBinding> tb = (id<MTLTextureBinding>)b;
                uint8_t tk = core_resource_map_mtl_tex_kind(tb.textureType);
                if (tk != BS_CORE_TK_NONE) {
                    uint32_t ch = (uint32_t)idx >> 5;
                    uint32_t lo = (uint32_t)idx & 31u;
                    out->req_tex_mask[ch] |= (1u << lo);
                    bs_nibble128_set(&out->req_tk[ch], lo, tk);
                    uint8_t dt = core_shader_map_mtl_data_type(tb.textureDataType);
                    if (dt != BS_CORE_DT_ANY) {
                        bs_nibble2b64_set(&out->req_dt[ch], lo, dt);
                    }
                }
            }
        } else if (bt == MTLBindingTypeSampler) {
            if (idx < max_smps) out->req_smp_mask |= (uint16_t)(1u << (uint32_t)idx);
        }
    }
}

void core_shader_extract_render_manifest(MTLRenderPipelineReflection *ref,
                                         const bs_core_hw_scope_t *scope,
                                         uint32_t draw_id_slot,
                                         bs_core_pso_manifest_t *out) {
    if (!out) return;
    bs_pass_sig_t saved_sig;
    (void)bs_mem_copy(NULL, &saved_sig, sizeof(saved_sig), &out->pass_sig, sizeof(out->pass_sig));
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    (void)bs_mem_copy(NULL, &out->pass_sig, sizeof(out->pass_sig), &saved_sig, sizeof(saved_sig));
    if (!ref) return;
    reflect_merge_bindings(ref.vertexBindings, scope, draw_id_slot, out);
    reflect_merge_bindings(ref.fragmentBindings, scope, BS_CORE_SLOT_UNSET, out);
    reflect_merge_bindings(ref.objectBindings, scope, draw_id_slot, out);
    reflect_merge_bindings(ref.meshBindings, scope, draw_id_slot, out);
    out->valid = 1u;
}

void core_shader_extract_compute_manifest(MTLComputePipelineReflection *ref,
                                          const bs_core_hw_scope_t *scope,
                                          bs_core_pso_manifest_t *out) {
    if (!out) return;
    (void)bs_mem_zero(NULL, out, sizeof(*out));
    if (!ref) return;
    reflect_merge_bindings(ref.bindings, scope, BS_CORE_SLOT_UNSET, out);
    out->valid = 1u;
}
