/*
 * Blacksmith/core/src/bs_core_command_pass.m
 * Core Lane 4 (core_command), Layer 4.2: plain Objective-C (-std=c23 -fno-objc-arc)
 * Metal 4 render-pass lifecycle: Option A TBDR pass coalescing, attachment &
 * extended pass descriptor setup, pass-signature capture, entry barriers,
 * and render command encoder open.
 *
 * Strictly depends downward on bs_core_command_enc.m, core_shader_reflect,
 * core_resource, and bs_core_profiler (zero bs_core_t, zero C++, zero ARC).
 */
#include "bs_core_command_internal.h"
#include "bs_bellows_hash.h"

#include <math.h>

static MTLLoadAction cmd_map_load(uint32_t a) {
    if (a == BS_CORE_LOAD_CLEAR) return MTLLoadActionClear;
    if (a == BS_CORE_LOAD_LOAD)  return MTLLoadActionLoad;
    return MTLLoadActionDontCare;
}

static MTLStoreAction cmd_map_store(uint32_t a) {
    if (a == BS_CORE_STORE_STORE)   return MTLStoreActionStore;
    if (a == BS_CORE_STORE_RESOLVE) return MTLStoreActionMultisampleResolve;
    return MTLStoreActionDontCare;
}

static MTLClearColor cmd_pass_clear_color(id<MTLTexture> tex, const float rgba[4]) {
    if (tex) {
        uint8_t dt = core_resource_map_mtl_fmt_dtype(tex.pixelFormat);
        if (dt == BS_CORE_DT_UINT) {
            uint32_t u[4];
            (void)bs_mem_copy(NULL, u, sizeof(u), rgba, sizeof(u));
            return MTLClearColorMake((double)u[0], (double)u[1], (double)u[2], (double)u[3]);
        }
        if (dt == BS_CORE_DT_SINT) {
            int32_t s[4];
            (void)bs_mem_copy(NULL, s, sizeof(s), rgba, sizeof(s));
            return MTLClearColorMake((double)s[0], (double)s[1], (double)s[2], (double)s[3]);
        }
    }
    return MTLClearColorMake((double)rgba[0], (double)rgba[1], (double)rgba[2], (double)rgba[3]);
}

static NSUInteger cmd_tex_max_slice(id<MTLTexture> t) {
    uint32_t n = core_resource_tex_slice_count(t, 0u);
    return (n > 0u) ? (NSUInteger)(n - 1u) : 0u;
}

static int cmd_store_compatible(uint8_t open_store, uint32_t req_store) {
    return (req_store == BS_CORE_STORE_DONT_CARE || (uint32_t)open_store == req_store) ? 1 : 0;
}

static uint32_t cmd_pass_stencil_store(const bs_core_pass_desc_t *p) {
    return (p->depth_store_action & 0x100u) ? ((p->depth_store_action >> 4) & 3u)
                                            : (p->depth_store_action & 3u);
}

static uint8_t cmd_pass_ext_non_coalescable(const bs_core_pass_ext_t *ext,
                                            const bs_core_cmd_pass_ids_t *ids) {
    if (ids && (BS_TEX_ID_IS_VALID(ids->depth_resolve_id) || BS_BUF_ID_IS_VALID(ids->vis_buf_id))) {
        return 1u;
    }
    if (!ext) return 0u;
    return (ext->sample_pos_count > 0u || ext->depth_resolve_tex_slot > 0u ||
            ext->visibility_buf_slot > 0u ||
            ext->imageblock_sample_length > 0u || ext->tile_width > 0u ||
            ext->tile_height > 0u || ext->threadgroup_memory_length > 0u ||
            ext->render_encoder_options != 0u) ? 1u : 0u;
}

static uint64_t cmd_pass_stitch_desc_hash(const bs_core_pass_desc_t *p,
                                          const bs_core_pass_ext_t *ext,
                                          const bs_core_cmd_pass_ids_t *ids) {
    struct {
        uint64_t c0, d, r0, dr, vb, rm;
        uint64_t ec[BS_CORE_MAX_COLOR_ATTS - 1u];
        uint64_t er[BS_CORE_MAX_COLOR_ATTS - 1u];
        uint32_t flags, rms, c0_ls, d_ls, ec_cnt, clear_st;
        float    c0_clr[4], d_clr;
        uint32_t e_meta[BS_CORE_MAX_COLOR_ATTS - 1u][4];
        float    e_clr[BS_CORE_MAX_COLOR_ATTS - 1u][4];
        uint32_t ext_meta[11];
        uint8_t  c0_dr;
    } key;
    (void)bs_mem_zero(NULL, &key, sizeof(key));
    key.c0 = ids->color_id.raw; key.d = ids->depth_id.raw; key.r0 = ids->resolve_id.raw;
    key.dr = ids->depth_resolve_id.raw; key.vb = ids->vis_buf_id.raw; key.rm = ids->rate_map_id.raw;
    key.c0_dr = ids->color_is_drawable ? 1u : 0u;
    key.flags = p->flags; key.rms = p->resolve_mip_slice;
    if (ids->color_id.raw != 0ull || ids->color_is_drawable) {
        key.c0_ls = (p->load_action & 3u) | ((p->store_action & 3u) << 4);
        (void)bs_mem_copy(NULL, key.c0_clr, sizeof(key.c0_clr), p->clear_rgba, sizeof(key.c0_clr));
    }
    if (ids->depth_id.raw != 0ull) {
        key.d_ls     = p->depth_load_action & 0x00FF07FFu;
        key.clear_st = p->depth_store_action & 0x1FFu;
        key.d_clr    = p->clear_depth;
    }
    uint32_t ec = (p->extra_color_count < BS_CORE_MAX_COLOR_ATTS)
                      ? p->extra_color_count : (BS_CORE_MAX_COLOR_ATTS - 1u);
    key.ec_cnt = ec;
    for (uint32_t i = 0u; i < ec; i++) {
        key.ec[i] = ids->extra_ids[i].raw; key.er[i] = ids->extra_resolve_ids[i].raw;
        key.e_meta[i][0] = p->extra_colors[i].load_action & 3u;
        key.e_meta[i][1] = p->extra_colors[i].store_action & 3u;
        key.e_meta[i][2] = ((uint32_t)p->extra_colors[i].level) | ((uint32_t)p->extra_colors[i].slice << 16);
        key.e_meta[i][3] = p->extra_colors[i].resolve_mip_slice;
        (void)bs_mem_copy(NULL, key.e_clr[i], sizeof(key.e_clr[i]),
                          p->extra_colors[i].clear_rgba, sizeof(key.e_clr[i]));
    }
    if (ext) {
        key.ext_meta[0] = ext->visibility_type;         key.ext_meta[1] = ext->render_target_array_length;
        key.ext_meta[2] = ext->sample_pos_count;        key.ext_meta[3] = ext->imageblock_sample_length;
        key.ext_meta[4] = ext->tile_width;              key.ext_meta[5] = ext->tile_height;
        key.ext_meta[6] = ext->threadgroup_memory_length; key.ext_meta[7] = ext->render_target_width;
        key.ext_meta[8] = ext->render_target_height;    key.ext_meta[9] = ext->default_raster_sample_count;
        key.ext_meta[10] = (ext->support_color_attachment_map ? 1u : 0u) |
                           ((ext->depth_resolve_mode & 3u) << 4) | ((ext->stencil_resolve_mode & 3u) << 8) |
                           ((ext->depth_resolve_level & 0xFu) << 12) | ((ext->depth_resolve_slice & 0xFFFu) << 16);
    }
    uint64_t h = bs_hash_fnv64_bytes(BS_HASH_FNV64_SEED, &key, sizeof(key));
    return h ? h : 1ull;
}

static MTL4RenderEncoderOptions cmd_pass_prepare_stitch_opts(bs_core_cmd_enc_t *e,
                                                             const bs_core_pass_desc_t *p,
                                                             const bs_core_pass_ext_t *ext,
                                                             const bs_core_cmd_pass_ids_t *ids) {
    uint32_t raw = ext ? ext->render_encoder_options : 0u;
    if (raw & ~(BS_CORE_PASS_OPT_SUSPENDING | BS_CORE_PASS_OPT_RESUMING)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_MALFORMED_STATE, 0u, 0u,
                            BS_CORE_MALF_DETAIL(BS_CORE_MALF_SUSPEND_RESUME, 1u), __func__);
        raw &= (BS_CORE_PASS_OPT_SUSPENDING | BS_CORE_PASS_OPT_RESUMING);
    }
    int want_susp = (raw & BS_CORE_PASS_OPT_SUSPENDING) != 0u;
    int want_res  = (raw & BS_CORE_PASS_OPT_RESUMING)   != 0u;
    if (e->cb_stitch.ends_suspending) {
        e->cb_stitch.has_violation   = 1u;
        e->cb_stitch.ends_suspending = 0u;
        core_cmd_enc_report(e, BS_CORE_CONTRACT_MALFORMED_STATE, 0u, 0u,
                            BS_CORE_MALF_DETAIL(BS_CORE_MALF_SUSPEND_RESUME, 2u), __func__);
        want_susp = 0; want_res = 0;
    }
    if (want_res && (e->cb_stitch.pass_count > 0u || e->cb_stitch.has_non_render)) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_MALFORMED_STATE, 0u, 0u,
                            BS_CORE_MALF_DETAIL(BS_CORE_MALF_SUSPEND_RESUME, 3u), __func__);
        want_res = 0; want_susp = 0;
    }
    if (want_susp && !want_res && e->cb_stitch.starts_resuming) {
        core_cmd_enc_report(e, BS_CORE_CONTRACT_MALFORMED_STATE, 0u, 0u,
                            BS_CORE_MALF_DETAIL(BS_CORE_MALF_SUSPEND_RESUME, 4u), __func__);
        want_susp = 0;
    }
    uint64_t dh = (want_susp || want_res) ? cmd_pass_stitch_desc_hash(p, ext, ids) : 0ull;
    if (want_res && e->cb_stitch.pass_count == 0u && !e->cb_stitch.has_non_render) {
        e->cb_stitch.starts_resuming     = 1u;
        e->cb_stitch.first_resuming_hash = dh;
    }
    e->cb_stitch.ends_suspending      = want_susp ? 1u : 0u;
    e->cb_stitch.last_suspending_hash = want_susp ? dh : 0ull;
    e->cb_stitch.pass_count++;
    MTL4RenderEncoderOptions opts = MTL4RenderEncoderOptionNone;
    if (want_susp) opts |= MTL4RenderEncoderOptionSuspending;
    if (want_res)  opts |= MTL4RenderEncoderOptionResuming;
    return opts;
}

static int cmd_pass_ext_matches(const core_cmd_pass_key_t *k, const bs_core_pass_ext_t *ext,
                                const bs_core_cmd_pass_ids_t *ids) {
    if (k->ext_non_coalescable || cmd_pass_ext_non_coalescable(ext, ids)) return 0;
    uint64_t vid = ids ? ids->vis_buf_id.raw  : 0ull;
    uint64_t rid = ids ? ids->rate_map_id.raw : 0ull;
    uint32_t vt  = ext ? ext->visibility_type             : 0u;
    uint32_t al  = ext ? ext->render_target_array_length  : 0u;
    uint32_t rw  = ext ? ext->render_target_width         : 0u;
    uint32_t rh  = ext ? ext->render_target_height        : 0u;
    uint32_t dsc = ext ? ext->default_raster_sample_count : 0u;
    uint8_t  scm = (ext && ext->support_color_attachment_map != 0u) ? 1u : 0u;
    return (k->vis_buf_id.raw == vid && k->vis_type == vt && k->rt_array_len == al &&
            k->rate_map_id.raw == rid && k->rt_width == rw && k->rt_height == rh &&
            k->def_sample_cnt == dsc && k->support_color_map == scm) ? 1 : 0;
}

static int cmd_pass_try_coalesce(bs_core_cmd_enc_t *e, const bs_core_pass_desc_t *p,
                                 const bs_core_pass_ext_t *ext, const bs_core_cmd_pass_ids_t *ids,
                                 uint32_t extra_cnt, uint32_t c0_lvl, uint32_t c0_slc,
                                 uint32_t d_lvl, uint32_t d_slc,
                                 uint32_t c0_load_op, uint32_t d_load_op, int s_has_clear) {
    if (!e->pass_key.active ||
        !cmd_pass_ext_matches(&e->pass_key, ext, ids) ||
        c0_load_op == BS_CORE_LOAD_CLEAR || d_load_op == BS_CORE_LOAD_CLEAR || s_has_clear ||
        e->pass_key.color_is_drawable != ids->color_is_drawable ||
        e->pass_key.color_id.raw      != ids->color_id.raw ||
        e->pass_key.depth_id.raw      != ids->depth_id.raw ||
        e->pass_key.color_level       != c0_lvl ||
        e->pass_key.color_slice       != c0_slc ||
        e->pass_key.depth_level       != d_lvl ||
        e->pass_key.depth_slice       != d_slc ||
        e->pass_key.ds_aspect_omit    != (uint8_t)((p->depth_load_action >> 9) & 3u) ||
        e->pass_key.resolve_id.raw    != ids->resolve_id.raw ||
        e->pass_key.resolve_mip_slice != p->resolve_mip_slice ||
        e->pass_key.extra_count       != extra_cnt ||
        !cmd_store_compatible(e->pass_key.color_store, p->store_action & 3u) ||
        !cmd_store_compatible(e->pass_key.depth_store, p->depth_store_action & 3u) ||
        !cmd_store_compatible(e->pass_key.stencil_store, cmd_pass_stencil_store(p))) {
        return 0;
    }
    for (uint32_t i = 0u; i < extra_cnt; i++) {
        if ((p->extra_colors[i].load_action & 3u) == BS_CORE_LOAD_CLEAR ||
            e->pass_key.extra_ids[i].raw != ids->extra_ids[i].raw ||
            e->pass_key.extra_resolve_ids[i].raw != ids->extra_resolve_ids[i].raw ||
            e->pass_key.extra_resolve_mip_slice[i] != p->extra_colors[i].resolve_mip_slice ||
            e->pass_key.extra_levels[i]  != p->extra_colors[i].level ||
            e->pass_key.extra_slices[i]  != p->extra_colors[i].slice ||
            !cmd_store_compatible(e->pass_key.extra_store[i],
                                  p->extra_colors[i].store_action & 3u)) {
            return 0;
        }
    }
    if (e->cmd && e->cmd->cfg.stat_passes_coalesced) {
        __atomic_fetch_add(e->cmd->cfg.stat_passes_coalesced, 1ull, __ATOMIC_RELAXED);
    }
    return 1;
}

static void cmd_pass_bind_color_target(MTLRenderPassColorAttachmentDescriptor *ca,
                                       id<MTLTexture> tex, uint32_t lvl, uint32_t slc) {
    ca.texture = tex;
    if (!tex) {
        ca.level      = 0u;
        ca.slice      = 0u;
        ca.depthPlane = 0u;
        return;
    }
    NSUInteger max_l = tex.mipmapLevelCount ? tex.mipmapLevelCount - 1u : 0u;
    ca.level         = (lvl <= max_l) ? lvl : 0u;
    if (tex.textureType == MTLTextureType3D) {
        NSUInteger mip_d = tex.depth >> ca.level;
        NSUInteger max_d = (mip_d > 0u) ? (mip_d - 1u) : 0u;
        ca.slice         = 0u;
        ca.depthPlane    = (slc <= max_d) ? slc : 0u;
    } else {
        NSUInteger max_s = cmd_tex_max_slice(tex);
        ca.slice         = (slc <= max_s) ? slc : 0u;
        ca.depthPlane    = 0u;
    }
}

static void cmd_pass_bind_color_resolve(bs_core_cmd_enc_t *e, uint32_t att_idx,
                                        MTLRenderPassColorAttachmentDescriptor *ca,
                                        id<MTLTexture> color_tex, uint32_t base_lvl, uint32_t base_slc,
                                        uint32_t store_action, bs_tex_id resolve_id,
                                        uint8_t resolve_requested, uint32_t resolve_mip_slice,
                                        uint32_t diag_slot, uint32_t diag_gen) {
    bs_core_cmd_t *cmd = e->cmd;
    uint8_t bit        = (uint8_t)(1u << att_idx);
    if (__builtin_expect(!BS_TEX_ID_IS_VALID(resolve_id) && !resolve_requested, 1)) {
        if (__builtin_expect((e->rpd_resolve_state_dirty & bit) != 0u, 0)) {
            ca.resolveTexture    = nil;
            ca.resolveLevel      = 0u;
            ca.resolveSlice      = 0u;
            ca.resolveDepthPlane = 0u;
            e->rpd_resolve_state_dirty &= (uint8_t)~bit;
        }
        ca.storeAction = color_tex ? cmd_map_store(store_action) : MTLStoreActionDontCare;
        return;
    }

    id<MTLTexture> resolve_tex = nil;
    if (BS_TEX_ID_IS_VALID(resolve_id)) {
        resolve_tex = core_resource_copy_tex(cmd->res, resolve_id);
        if (!resolve_tex) {
            bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                             "pass_missing_resolve_tex", __func__, diag_slot, diag_gen,
                             BS_NIB_FMT_U32, "requested", resolve_requested);
        }
    } else if (resolve_requested) {
        bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "pass_missing_resolve_tex", __func__, diag_slot, diag_gen,
                         BS_NIB_FMT_U32, "requested", resolve_requested);
    }

    int int_msaa_resolve = (resolve_tex && color_tex && color_tex.sampleCount > 1u &&
                            (core_resource_fmt_is_integer(color_tex.pixelFormat) ||
                             core_resource_fmt_is_integer(resolve_tex.pixelFormat)));
    if (int_msaa_resolve) {
        [resolve_tex release];
        resolve_tex = nil;
    }
    if (resolve_tex) {
        ca.resolveTexture = resolve_tex;
        e->rpd_dirty_resolve_mask  |= bit;
        e->rpd_resolve_state_dirty |= bit;
        uint32_t rl = (resolve_mip_slice & 0x80000000u) ? (resolve_mip_slice & 0xFu) : base_lvl;
        uint32_t rs = (resolve_mip_slice & 0x80000000u)
                          ? ((resolve_mip_slice >> 4) & 0xFFFu) : base_slc;
        NSUInteger max_rl = resolve_tex.mipmapLevelCount ? resolve_tex.mipmapLevelCount - 1u : 0u;
        ca.resolveLevel   = (rl <= max_rl) ? rl : 0u;
        if (resolve_tex.textureType == MTLTextureType3D) {
            NSUInteger mip_d     = resolve_tex.depth >> ca.resolveLevel;
            NSUInteger max_d     = (mip_d > 0u) ? (mip_d - 1u) : 0u;
            ca.resolveSlice      = 0u;
            ca.resolveDepthPlane = (rs <= max_d) ? rs : 0u;
        } else {
            NSUInteger max_rs    = cmd_tex_max_slice(resolve_tex);
            ca.resolveSlice      = (rs <= max_rs) ? rs : 0u;
            ca.resolveDepthPlane = 0u;
        }
        core_resource_tex_mark_written(cmd->res, resolve_id);
    } else if (e->rpd_resolve_state_dirty & bit) {
        ca.resolveTexture    = nil;
        ca.resolveLevel      = 0u;
        ca.resolveSlice      = 0u;
        ca.resolveDepthPlane = 0u;
        e->rpd_resolve_state_dirty &= (uint8_t)~bit;
    }
    if (resolve_tex && color_tex && color_tex.sampleCount > 1u) {
        ca.storeAction = (store_action == BS_CORE_STORE_STORE)
                             ? MTLStoreActionStoreAndMultisampleResolve
                             : MTLStoreActionMultisampleResolve;
    } else if (int_msaa_resolve && color_tex) {
        ca.storeAction = MTLStoreActionStore;
    } else {
        ca.storeAction = color_tex ? cmd_map_store(store_action) : MTLStoreActionDontCare;
    }
    [resolve_tex release];
}

static int cmd_pass_setup_color0(bs_core_cmd_enc_t *e, const bs_core_pass_desc_t *p,
                                 const bs_core_cmd_pass_ids_t *ids, uint32_t c0_lvl,
                                 uint32_t c0_slc, uint32_t c0_load_op,
                                 uint32_t *out_w, uint32_t *out_h, uint8_t *out_sc) {
    bs_core_cmd_t *cmd       = e->cmd;
    id<MTLTexture> color_tex = nil;
    if (ids->color_is_drawable && cmd->dops.copy_acquire_tex) {
        color_tex = cmd->dops.copy_acquire_tex(cmd->dops.ctx);
    } else if (BS_TEX_ID_IS_VALID(ids->color_id)) {
        color_tex = core_resource_copy_tex(cmd->res, ids->color_id);
        if (!color_tex) {
            bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                             "pass_missing_color0_tex", __func__, p->color_tex_slot, p->color_tex_gen,
                             BS_NIB_FMT_U32, "requested", ids->color_requested);
        }
    } else if (ids->color_requested) {
        bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "pass_missing_color0_tex", __func__, p->color_tex_slot, p->color_tex_gen,
                         BS_NIB_FMT_U32, "requested", ids->color_requested);
    }

    MTLRenderPassColorAttachmentDescriptor *ca = e->reusable_pass_desc.colorAttachments[0];
    cmd_pass_bind_color_target(ca, color_tex, c0_lvl, c0_slc);
    ca.loadAction = color_tex ? cmd_map_load(c0_load_op) : MTLLoadActionDontCare;
    cmd_pass_bind_color_resolve(e, 0u, ca, color_tex, c0_lvl, c0_slc, p->store_action,
                                ids->resolve_id, ids->resolve_requested, p->resolve_mip_slice,
                                p->resolve_tex_slot, p->resolve_tex_gen);
    if (color_tex && c0_load_op == BS_CORE_LOAD_CLEAR) {
        ca.clearColor = cmd_pass_clear_color(color_tex, p->clear_rgba);
    }

    int has_color = (color_tex != nil) ? 1 : 0;
    if (color_tex) {
        e->rpd_dirty_color_mask       |= 1u;
        e->open_pass_sig.color_fmts[0] = (uint16_t)color_tex.pixelFormat;
        if (*out_sc == 0u) *out_sc = (uint8_t)color_tex.sampleCount;
        *out_w = (uint32_t)color_tex.width;
        *out_h = (uint32_t)color_tex.height;
        if (BS_TEX_ID_IS_VALID(ids->color_id)) {
            core_resource_tex_mark_written(cmd->res, ids->color_id);
        }
    }
    [color_tex release];
    return has_color;
}

static int cmd_pass_setup_extra_colors(bs_core_cmd_enc_t *e, const bs_core_pass_desc_t *p,
                                       const bs_core_cmd_pass_ids_t *ids, uint32_t extra_cnt,
                                       uint32_t *out_w, uint32_t *out_h, uint8_t *out_sc) {
    if (__builtin_expect(extra_cnt == 0u && e->rpd_extra_state_dirty == 0u, 1)) return 0;
    bs_core_cmd_t *cmd = e->cmd;
    int has_extra      = 0;
    for (uint32_t i = 0u; i < BS_CORE_MAX_COLOR_ATTS - 1u; i++) {
        uint8_t ebit = (uint8_t)(1u << i);
        if (i < extra_cnt) {
            MTLRenderPassColorAttachmentDescriptor *eca =
                e->reusable_pass_desc.colorAttachments[i + 1u];
            id<MTLTexture> etex = nil;
            if (BS_TEX_ID_IS_VALID(ids->extra_ids[i])) {
                etex = core_resource_copy_tex(cmd->res, ids->extra_ids[i]);
                if (!etex) {
                    bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                                     "pass_missing_extra_color_tex", __func__,
                                     p->extra_colors[i].tex_slot, p->extra_colors[i].tex_gen,
                                     BS_NIB_FMT_U32, "att_idx", i + 1u);
                }
            } else if (ids->extra_requested[i]) {
                bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                                 "pass_missing_extra_color_tex", __func__,
                                 p->extra_colors[i].tex_slot, p->extra_colors[i].tex_gen,
                                 BS_NIB_FMT_U32, "att_idx", i + 1u);
            }
            if (etex) {
                e->rpd_dirty_color_mask             |= (uint8_t)(1u << (i + 1u));
                e->open_pass_sig.color_fmts[i + 1u]  = (uint16_t)etex.pixelFormat;
                if (*out_sc == 0u) *out_sc = (uint8_t)etex.sampleCount;
                if (!has_extra) {
                    has_extra = 1;
                    if (*out_w == 0u && *out_h == 0u) {
                        *out_w = (uint32_t)etex.width;
                        *out_h = (uint32_t)etex.height;
                    }
                }
                core_resource_tex_mark_written(cmd->res, ids->extra_ids[i]);
            }
            e->rpd_extra_state_dirty |= ebit;
            cmd_pass_bind_color_target(eca, etex, p->extra_colors[i].level, p->extra_colors[i].slice);
            uint32_t eload = p->extra_colors[i].load_action & 3u;
            eca.loadAction = etex ? cmd_map_load(eload) : MTLLoadActionDontCare;
            cmd_pass_bind_color_resolve(e, i + 1u, eca, etex, p->extra_colors[i].level,
                                        p->extra_colors[i].slice, p->extra_colors[i].store_action,
                                        ids->extra_resolve_ids[i], ids->extra_resolve_requested[i],
                                        p->extra_colors[i].resolve_mip_slice,
                                        p->extra_colors[i].resolve_tex_slot,
                                        p->extra_colors[i].resolve_tex_gen);
            if (etex && eload == BS_CORE_LOAD_CLEAR) {
                eca.clearColor = cmd_pass_clear_color(etex, p->extra_colors[i].clear_rgba);
            }
            [etex release];
        } else if (e->rpd_extra_state_dirty & ebit) {
            MTLRenderPassColorAttachmentDescriptor *eca =
                e->reusable_pass_desc.colorAttachments[i + 1u];
            cmd_pass_bind_color_target(eca, nil, 0u, 0u);
            eca.resolveTexture    = nil;
            eca.resolveLevel      = 0u;
            eca.resolveSlice      = 0u;
            eca.resolveDepthPlane = 0u;
            eca.loadAction        = MTLLoadActionDontCare;
            eca.storeAction       = MTLStoreActionDontCare;
            e->rpd_extra_state_dirty   &= (uint8_t)~ebit;
            e->rpd_resolve_state_dirty &= (uint8_t)~(1u << (i + 1u));
        }
    }
    return has_extra;
}

static void cmd_pass_reset_ds_att(MTLRenderPassDepthAttachmentDescriptor *da,
                                  MTLRenderPassStencilAttachmentDescriptor *sa) {
    if (da) {
        da.texture = nil; da.level = 0u; da.slice = 0u;
        da.loadAction = MTLLoadActionDontCare; da.storeAction = MTLStoreActionDontCare;
    }
    if (sa) {
        sa.texture = nil; sa.level = 0u; sa.slice = 0u;
        sa.loadAction = MTLLoadActionDontCare; sa.storeAction = MTLStoreActionDontCare;
    }
}

static int cmd_pass_setup_depth_stencil(bs_core_cmd_enc_t *e, const bs_core_pass_desc_t *p,
                                        const bs_core_cmd_pass_ids_t *ids,
                                        uint32_t d_lvl, uint32_t d_slc,
                                        uint32_t *out_w, uint32_t *out_h, uint8_t *out_sc) {
    bs_core_cmd_t *cmd       = e->cmd;
    id<MTLTexture> depth_tex = nil;
    if (BS_TEX_ID_IS_VALID(ids->depth_id)) {
        depth_tex = core_resource_copy_tex(cmd->res, ids->depth_id);
        if (!depth_tex) {
            bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                             "pass_missing_depth_tex", __func__, p->depth_tex_slot, p->depth_tex_gen,
                             BS_NIB_FMT_U32, "requested", ids->depth_requested);
        }
    } else if (ids->depth_requested) {
        bs_nibbler_fault(cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                         "pass_missing_depth_tex", __func__, p->depth_tex_slot, p->depth_tex_gen,
                         BS_NIB_FMT_U32, "requested", ids->depth_requested);
    }

    if (!depth_tex) {
        if (__builtin_expect(e->rpd_ds_state_dirty != 0u, 0)) {
            cmd_pass_reset_ds_att(
                (e->rpd_ds_state_dirty & 1u) ? e->reusable_pass_desc.depthAttachment : nil,
                (e->rpd_ds_state_dirty & 2u) ? e->reusable_pass_desc.stencilAttachment : nil);
            e->rpd_ds_state_dirty = 0u;
        }
        return 0;
    }

    MTLPixelFormat dfmt = depth_tex.pixelFormat;
    uint8_t dsc         = (uint8_t)depth_tex.sampleCount;
    NSUInteger max_l    = depth_tex.mipmapLevelCount ? depth_tex.mipmapLevelCount - 1u : 0u;
    NSUInteger eff_lvl  = (d_lvl <= max_l) ? d_lvl : 0u;
    NSUInteger eff_slc  = (d_slc <= cmd_tex_max_slice(depth_tex)) ? d_slc : 0u;
    MTLLoadAction  d_la = cmd_map_load(p->depth_load_action & 3u);
    MTLStoreAction d_sa = cmd_map_store(p->depth_store_action & 3u);
    int omit_depth      = (p->depth_load_action & BS_CORE_DS_LOAD_NO_DEPTH)   ? 1 : 0;
    int omit_stencil    = (p->depth_load_action & BS_CORE_DS_LOAD_NO_STENCIL) ? 1 : 0;
    int depth_has_stencil = !omit_stencil &&
                            (dfmt == MTLPixelFormatDepth32Float_Stencil8 ||
                             dfmt == MTLPixelFormatStencil8);
    int bind_depth = (!omit_depth && dfmt != MTLPixelFormatStencil8) ? 1 : 0;

    if (bind_depth) {
        MTLRenderPassDepthAttachmentDescriptor *da = e->reusable_pass_desc.depthAttachment;
        da.texture     = depth_tex;
        da.level       = eff_lvl;
        da.slice       = eff_slc;
        da.loadAction  = d_la;
        da.storeAction = d_sa;
        if (d_la == MTLLoadActionClear) {
            double cd = (double)p->clear_depth;
            da.clearDepth = isfinite(cd) ? ((cd < 0.0) ? 0.0 : ((cd > 1.0) ? 1.0 : cd)) : 1.0;
        }
        e->rpd_dirty_ds_mask     |= 1u;
        e->rpd_ds_state_dirty    |= 1u;
        e->open_pass_sig.depth_fmt = (uint16_t)dfmt;
        if (*out_sc == 0u) *out_sc = dsc;
    } else if (e->rpd_ds_state_dirty & 1u) {
        cmd_pass_reset_ds_att(e->reusable_pass_desc.depthAttachment, nil);
        e->rpd_ds_state_dirty &= (uint8_t)~1u;
    }

    if (depth_has_stencil) {
        MTLRenderPassStencilAttachmentDescriptor *sa = e->reusable_pass_desc.stencilAttachment;
        sa.texture = depth_tex;
        sa.level   = eff_lvl;
        sa.slice   = eff_slc;
        if (p->depth_load_action & BS_CORE_DS_LOAD_STENCIL_VALID) {
            sa.loadAction   = cmd_map_load((p->depth_load_action >> 4) & 3u);
            sa.clearStencil = (p->depth_load_action >> 16) & 0xFFu;
        } else {
            sa.loadAction   = d_la;
            sa.clearStencil = 0u;
        }
        sa.storeAction = (p->depth_store_action & BS_CORE_DS_LOAD_STENCIL_VALID)
                             ? cmd_map_store((p->depth_store_action >> 4) & 3u) : d_sa;
        e->rpd_dirty_ds_mask       |= 4u;
        e->rpd_ds_state_dirty      |= 2u;
        e->open_pass_sig.stencil_fmt = (uint16_t)dfmt;
        if (*out_sc == 0u) *out_sc = dsc;
    } else if (e->rpd_ds_state_dirty & 2u) {
        cmd_pass_reset_ds_att(nil, e->reusable_pass_desc.stencilAttachment);
        e->rpd_ds_state_dirty &= (uint8_t)~2u;
    }

    if (*out_w == 0u && *out_h == 0u) {
        *out_w = (uint32_t)depth_tex.width;
        *out_h = (uint32_t)depth_tex.height;
    }
    core_resource_tex_mark_written(cmd->res, ids->depth_id);
    [depth_tex release];
    return 1;
}

static void cmd_pass_finalize_sig(bs_core_cmd_enc_t *e, const bs_core_pass_ext_t *ext, uint8_t sc) {
    if (sc == 0u) {
        sc = (uint8_t)((ext && ext->default_raster_sample_count > 0u)
                           ? ext->default_raster_sample_count : 1u);
    }
    e->open_pass_sig.sample_count = sc;
    core_shader_pass_sig_finalize(&e->open_pass_sig);
}

static uint32_t cmd_tex_layered_avail(id<MTLTexture> t, NSUInteger lvl, NSUInteger slc,
                                      NSUInteger dp) {
    if (t.textureType == MTLTextureType3D) {
        return (dp > 0u) ? 0u : core_resource_tex_slice_count(t, (uint32_t)lvl);
    }
    if (t.textureType == MTLTextureType2DArray || t.textureType == MTLTextureTypeCube ||
        t.textureType == MTLTextureTypeCubeArray ||
        t.textureType == MTLTextureType2DMultisampleArray) {
        uint32_t av = core_resource_tex_slice_count(t, (uint32_t)lvl);
        return (slc < av) ? (av - (uint32_t)slc) : 0u;
    }
    return 0u;
}

static uint32_t cmd_clamp_rt_array_len(MTL4RenderPassDescriptor *pd, uint32_t req) {
    if (req <= 1u) return 0u;
    uint32_t lim = req;
    int any      = 0;
    for (uint32_t i = 0u; i < BS_CORE_MAX_COLOR_ATTS; i++) {
        MTLRenderPassColorAttachmentDescriptor *ca = pd.colorAttachments[i];
        if (!ca.texture) continue;
        any = 1;
        uint32_t av = cmd_tex_layered_avail(ca.texture, ca.level, ca.slice, ca.depthPlane);
        if (av < lim) lim = av;
    }
    MTLRenderPassDepthAttachmentDescriptor *da   = pd.depthAttachment;
    MTLRenderPassStencilAttachmentDescriptor *sa = pd.stencilAttachment;
    id<MTLTexture> dt = da.texture ? da.texture : sa.texture;
    if (dt) {
        any = 1;
        uint32_t av = cmd_tex_layered_avail(dt, da.texture ? da.level : sa.level,
                                            da.texture ? da.slice : sa.slice, 0u);
        if (av < lim) lim = av;
    }
    return any ? ((lim > 1u) ? lim : 0u) : req;
}

static void cmd_pass_reset_ext_desc(bs_core_cmd_enc_t *e, MTL4RenderPassDescriptor *pd) {
    pd.visibilityResultBuffer           = nil;
    pd.visibilityResultType             = MTLVisibilityResultTypeReset;
    pd.rasterizationRateMap             = nil;
    pd.renderTargetArrayLength          = 0u;
    pd.imageblockSampleLength           = 0u;
    pd.tileWidth                        = 0u;
    pd.tileHeight                       = 0u;
    pd.threadgroupMemoryLength          = 0u;
    pd.renderTargetWidth                = 0u;
    pd.renderTargetHeight               = 0u;
    pd.defaultRasterSampleCount         = 0u;
    pd.supportColorAttachmentMapping    = NO;
    [pd setSamplePositions:NULL count:0u];
    pd.depthAttachment.resolveTexture   = nil;
    pd.stencilAttachment.resolveTexture = nil;
    e->pass_ext_dirty                   = 0u;
}

static void cmd_pass_apply_sample_pos(id<MTLDevice> dev, MTL4RenderPassDescriptor *pd,
                                      const bs_core_pass_ext_t *ext) {
    if (!(ext->sample_pos_count == 2u || ext->sample_pos_count == 4u ||
          ext->sample_pos_count == 8u) ||
        ![dev areProgrammableSamplePositionsSupported]) {
        return;
    }
    MTLSamplePosition sp[8];
    int sp_valid = 1;
    for (uint32_t i = 0u; i < ext->sample_pos_count; i++) {
        float sx = ext->sample_positions[i].x;
        float sy = ext->sample_positions[i].y;
        if (!isfinite(sx) || !isfinite(sy) || sx < 0.0f || sx >= 1.0f || sy < 0.0f || sy >= 1.0f) {
            sp_valid = 0;
            break;
        }
        sp[i] = MTLSamplePositionMake(sx, sy);
    }
    if (sp_valid) [pd setSamplePositions:sp count:ext->sample_pos_count];
}

static void cmd_pass_apply_ds_resolve(bs_core_cmd_enc_t *e, MTL4RenderPassDescriptor *pd,
                                      const bs_core_pass_ext_t *ext,
                                      const bs_core_cmd_pass_ids_t *ids) {
    if (!BS_TEX_ID_IS_VALID(ids->depth_resolve_id)) return;
    id<MTLTexture> dr = core_resource_copy_tex(e->cmd->res, ids->depth_resolve_id);
    if (!dr) return;
    core_resource_tex_mark_written(e->cmd->res, ids->depth_resolve_id);
    NSUInteger ml = dr.mipmapLevelCount ? dr.mipmapLevelCount - 1u : 0u;
    NSUInteger rl = (ext->depth_resolve_level <= ml) ? ext->depth_resolve_level : 0u;
    NSUInteger rs = (ext->depth_resolve_slice <= cmd_tex_max_slice(dr)) ? ext->depth_resolve_slice : 0u;
    MTLRenderPassDepthAttachmentDescriptor *da = pd.depthAttachment;
    if (da.texture && da.texture.sampleCount > 1u &&
        ext->depth_resolve_mode != BS_CORE_DS_RESOLVE_NONE) {
        if (da.texture.pixelFormat != dr.pixelFormat) {
            uint32_t pair = (((uint32_t)da.texture.pixelFormat & 0xFFFFu) << 16) |
                            ((uint32_t)dr.pixelFormat & 0xFFFFu);
            bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                             "depth_resolve_fmt_mismatch", __func__, 0u, 0u,
                             BS_NIB_FMT_U16_PAIR, "att_res_fmt", pair);
        } else if (da.storeAction == MTLStoreActionStore) {
            core_cmd_enc_queue_ds_resolve(e, dr, rl, rs, da.texture, da.level, da.slice,
                                          ext->depth_resolve_mode, 0);
        } else {
            da.resolveTexture     = dr;
            da.resolveLevel       = rl;
            da.resolveSlice       = rs;
            da.depthResolveFilter = core_cmd_enc_map_dres_filter(ext->depth_resolve_mode);
            da.storeAction        = MTLStoreActionMultisampleResolve;
            e->rpd_dirty_ds_mask |= 2u;
        }
    }
    MTLRenderPassStencilAttachmentDescriptor *sa = pd.stencilAttachment;
    if (sa.texture && sa.texture.sampleCount > 1u &&
        ext->stencil_resolve_mode != BS_CORE_DS_RESOLVE_NONE) {
        if (sa.texture.pixelFormat != dr.pixelFormat) {
            uint32_t pair = (((uint32_t)sa.texture.pixelFormat & 0xFFFFu) << 16) |
                            ((uint32_t)dr.pixelFormat & 0xFFFFu);
            bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                             "stencil_resolve_fmt_mismatch", __func__, 0u, 0u,
                             BS_NIB_FMT_U16_PAIR, "att_res_fmt", pair);
        } else if (sa.storeAction == MTLStoreActionStore) {
            core_cmd_enc_queue_ds_resolve(e, dr, rl, rs, sa.texture, sa.level, sa.slice,
                                          ext->stencil_resolve_mode, 1);
        } else {
            sa.resolveTexture       = dr;
            sa.resolveLevel         = rl;
            sa.resolveSlice         = rs;
            sa.stencilResolveFilter = MTLMultisampleStencilResolveFilterSample0;
            sa.storeAction          = MTLStoreActionMultisampleResolve;
            e->rpd_dirty_ds_mask   |= 8u;
        }
    }
    [dr release];
}

static void cmd_pass_apply_ext_desc(bs_core_cmd_enc_t *e, const bs_core_pass_ext_t *ext,
                                    const bs_core_cmd_pass_ids_t *ids) {
    bs_core_cmd_t *cmd           = e->cmd;
    MTL4RenderPassDescriptor *pd = e->reusable_pass_desc;
    if (e->pass_ext_dirty) cmd_pass_reset_ext_desc(e, pd);
    if (!ext) return;
    e->pass_ext_dirty = 1u;
    if (BS_BUF_ID_IS_VALID(ids->vis_buf_id)) {
        id<MTLBuffer> vbuf = core_resource_copy_buf(cmd->res, ids->vis_buf_id);
        if (vbuf) {
            pd.visibilityResultBuffer = vbuf;
            e->rpd_dirty_ext_refs    |= 1u;
            pd.visibilityResultType   = (ext->visibility_type == BS_CORE_VIS_TYPE_ACCUMULATE)
                                            ? MTLVisibilityResultTypeAccumulate
                                            : MTLVisibilityResultTypeReset;
            [vbuf release];
        }
    }
    if (ext->render_target_array_length > 0u) {
        pd.renderTargetArrayLength = cmd_clamp_rt_array_len(pd, ext->render_target_array_length);
    }
    if (BS_RATE_MAP_ID_IS_VALID(ids->rate_map_id)) {
        id<MTLRasterizationRateMap> rm = core_resource_copy_rate_map(cmd->res, ids->rate_map_id);
        if (rm) {
            pd.rasterizationRateMap = rm;
            e->rpd_dirty_ext_refs  |= 2u;
            [rm release];
        }
    }
    if (ext->imageblock_sample_length > 0u)    pd.imageblockSampleLength   = ext->imageblock_sample_length;
    if (ext->tile_width > 0u)                  pd.tileWidth                = ext->tile_width;
    if (ext->tile_height > 0u)                 pd.tileHeight               = ext->tile_height;
    if (ext->threadgroup_memory_length > 0u)   pd.threadgroupMemoryLength  = ext->threadgroup_memory_length;
    if (ext->render_target_width > 0u)         pd.renderTargetWidth        = ext->render_target_width;
    if (ext->render_target_height > 0u)        pd.renderTargetHeight       = ext->render_target_height;
    if (ext->default_raster_sample_count > 0u) pd.defaultRasterSampleCount = ext->default_raster_sample_count;
    pd.supportColorAttachmentMapping = (ext->support_color_attachment_map != 0u) ? YES : NO;
    cmd_pass_apply_sample_pos(cmd->device, pd, ext);
    cmd_pass_apply_ds_resolve(e, pd, ext, ids);
}

static void cmd_pass_emit_entry_barrier(bs_core_cmd_enc_t *e, int no_auto_barrier,
                                        int frag_only_barrier) {
    uint32_t ps_raw       = core_cmd_enc_pending_load(e);
    int cross_frame       = (ps_raw & 0x80000000u) != 0u;
    MTLStages after       = (MTLStages)(ps_raw & ~0x80000000u);
    MTLStages req_before  = (MTLStages)e->pending_before_stages;
    MTL4VisibilityOptions vis = MTL4VisibilityOptionDevice | (MTL4VisibilityOptions)e->pending_vis_opts;
    int has_alias         = ((vis & MTL4VisibilityOptionResourceAlias) != 0) ? 1 : 0;
    MTLStages forced_after = MTLStageBlit | MTLStageDispatch | MTLStageResourceState |
                             MTLStageAccelerationStructure | MTLStageMachineLearning;
    if (after == 0 || (!has_alias && no_auto_barrier && !cross_frame &&
                       (after & forced_after) == 0 && req_before == 0)) {
        return;
    }
    MTLStages rmask    = core_cmd_enc_render_stages(e);
    MTLStages pre_mask = core_cmd_enc_pre_frag_stages(e);
    MTLStages before   = MTLStageFragment | (req_before & rmask);
    uint32_t bar_kind  = 1u;
    if (has_alias ||
        ((after & forced_after) != 0 &&
         (!frag_only_barrier || cross_frame || e->pending_icb_encode ||
          (after & MTLStageResourceState) != 0)) ||
        (before & pre_mask) != 0) {
        before |= pre_mask;
        e->enc_barriers_vtx++;
        bar_kind = 2u;
    } else {
        e->enc_barriers_frag++;
    }
    if (__builtin_expect(e->profiler != NULL, 0)) {
        bs_core_profiler_tag_pass_barrier(e->profiler, bar_kind);
    }
    [e->render_enc barrierAfterQueueStages:after
                              beforeStages:before
                         visibilityOptions:vis];
    e->render_consumed_comp_blit |= (uint32_t)(after & (MTLStageDispatch | MTLStageBlit |
                                                        MTLStageAccelerationStructure));
    core_cmd_enc_pending_and_not(e, ps_raw);
    e->pending_before_stages = 0u;
    e->pending_vis_opts      = 0u;
    e->pending_icb_encode    = 0u;
    e->last_written_tex_cnt  = 0u;
    e->last_written_stage    = 0u;
}

static void cmd_pass_record_key(bs_core_cmd_enc_t *e, const bs_core_pass_desc_t *p,
                                const bs_core_pass_ext_t *ext, const bs_core_cmd_pass_ids_t *ids,
                                uint32_t extra_cnt, uint32_t c0_lvl, uint32_t c0_slc,
                                uint32_t d_lvl, uint32_t d_slc,
                                uint32_t c0_load_op, uint32_t d_load_op) {
    core_cmd_pass_key_t *k = &e->pass_key;
    k->color_id          = ids->color_id;
    k->color_is_drawable = ids->color_is_drawable;
    k->depth_id          = ids->depth_id;
    k->resolve_id        = ids->resolve_id;
    k->diag_color_slot   = p->color_tex_slot ? p->color_tex_slot : CORE_CMD_ID_SLOT(ids->color_id.raw);
    k->diag_color_gen    = p->color_tex_gen  ? p->color_tex_gen  : CORE_CMD_ID_GEN(ids->color_id.raw);
    k->color_level       = c0_lvl;
    k->color_slice       = c0_slc;
    k->depth_level       = d_lvl;
    k->depth_slice       = d_slc;
    k->resolve_mip_slice = p->resolve_mip_slice;
    k->color_load        = (uint8_t)(c0_load_op & 3u);
    k->depth_load        = (uint8_t)(d_load_op & 3u);
    k->ds_aspect_omit    = (uint8_t)((p->depth_load_action >> 9) & 3u);
    k->color_store       = (uint8_t)(p->store_action & 3u);
    k->depth_store       = (uint8_t)(p->depth_store_action & 3u);
    k->stencil_store     = (uint8_t)cmd_pass_stencil_store(p);
    k->extra_count       = extra_cnt;
    for (uint32_t i = 0u; i < extra_cnt; i++) {
        k->extra_ids[i]               = ids->extra_ids[i];
        k->extra_resolve_ids[i]       = ids->extra_resolve_ids[i];
        k->extra_resolve_mip_slice[i] = p->extra_colors[i].resolve_mip_slice;
        k->extra_levels[i]            = p->extra_colors[i].level;
        k->extra_slices[i]            = p->extra_colors[i].slice;
        k->extra_store[i]             = (uint8_t)(p->extra_colors[i].store_action & 3u);
    }
    k->vis_buf_id          = ids->vis_buf_id;
    k->vis_type            = ext ? ext->visibility_type             : 0u;
    k->rt_array_len        = ext ? ext->render_target_array_length  : 0u;
    k->rate_map_id         = ids->rate_map_id;
    k->rt_width            = ext ? ext->render_target_width         : 0u;
    k->rt_height           = ext ? ext->render_target_height        : 0u;
    k->def_sample_cnt      = ext ? ext->default_raster_sample_count : 0u;
    k->support_color_map   = (ext && ext->support_color_attachment_map != 0u) ? 1u : 0u;
    k->ext_non_coalescable = cmd_pass_ext_non_coalescable(ext, ids);
    k->active              = 1u;
}

static void cmd_pass_init_open_encoder(bs_core_cmd_enc_t *e, const bs_core_pass_desc_t *p,
                                       const bs_core_pass_ext_t *ext,
                                       const bs_core_cmd_pass_ids_t *ids,
                                       uint32_t extra_cnt, uint32_t c0_lvl, uint32_t c0_slc,
                                       uint32_t d_lvl, uint32_t d_slc,
                                       uint32_t c0_load_op, uint32_t d_load_op, int s_has_clear,
                                       int no_auto_barrier, int frag_only_barrier) {
    bs_core_cmd_t *cmd = e->cmd;
    cmd_pass_emit_entry_barrier(e, no_auto_barrier, frag_only_barrier);

    e->pass_draw_count          = 0u;
    e->pass_had_resolve         = (BS_TEX_ID_IS_VALID(ids->resolve_id) ||
                                   BS_TEX_ID_IS_VALID(ids->depth_resolve_id)) ? 1u : 0u;
    for (uint32_t i = 0u; i < extra_cnt; i++) {
        if (BS_TEX_ID_IS_VALID(ids->extra_resolve_ids[i])) e->pass_had_resolve = 1u;
    }
    e->intra_pass_barrier       = 0u;
    e->cross_frame_frag_swapped = 0u;
    e->last_rt_only_tex.raw =
        (BS_TEX_ID_IS_VALID(ids->color_id) && extra_cnt == 0u &&
         !BS_TEX_ID_IS_VALID(ids->resolve_id) &&
         (!BS_TEX_ID_IS_VALID(ids->depth_id) ||
          (p->depth_store_action & 3u) == BS_CORE_STORE_DONT_CARE))
            ? ids->color_id.raw : 0ull;
    e->pass_had_clear = (c0_load_op == BS_CORE_LOAD_CLEAR || d_load_op == BS_CORE_LOAD_CLEAR ||
                         s_has_clear) ? 1u : 0u;
    for (uint32_t i = 0u; i < extra_cnt; i++) {
        if ((p->extra_colors[i].load_action & 3u) == BS_CORE_LOAD_CLEAR) e->pass_had_clear = 1u;
    }

    cmd_pass_record_key(e, p, ext, ids, extra_cnt, c0_lvl, c0_slc, d_lvl, d_slc,
                        c0_load_op, d_load_op);
    e->pass_open_ns = bs_nibbler_station_begin(cmd->nibbler);
    e->receipts.passes_opened++;
    if (cmd->cfg.stat_passes_opened) {
        __atomic_fetch_add(cmd->cfg.stat_passes_opened, 1ull, __ATOMIC_RELAXED);
    }
    core_cmd_enc_trace_render_pass(e);

    e->bound_pso_id.raw         = 0ull;
    e->bound_pso_diag_slot      = 0u;
    e->bound_pso_diag_gen       = 0u;
    e->bound_pso_draw_id_slot   = BS_CORE_SLOT_UNSET;
    e->bound_pso_icb_ok         = 0u;
    e->bound_pso_uses_disc_ts   = 1u;
    e->bound_pso_manifest.valid = 0u;
    e->bound_ds_id.raw          = 0ull;
    e->bound_stencil_valid      = 0u;
    e->bound_vp_valid           = 0u;
    e->bound_sc_valid           = 0u;
    e->bound_cull_valid         = 0u;
    e->bound_bias_valid         = 0u;
    e->bound_clip_valid         = 0u;
    e->bound_blend_valid        = 0u;
    e->bound_fill_valid         = 0u;
    e->bound_dbounds_valid      = 0u;
    e->pass_supports_color_map  = (ext && ext->support_color_attachment_map != 0u) ? 1u : 0u;
    e->color_map_valid          = 0u;
    for (uint32_t i = 0u; i < BS_CORE_MAX_COLOR_ATTS; i++) e->color_map[i] = (uint8_t)i;

    [e->render_enc setArgumentTable:e->arg_tables[e->cur_slot]
                           atStages:core_cmd_enc_arg_render_stages(e)];
    e->render_arg_table_bound = 1u;
    e->arg_table_dirty        = CORE_CMD_DIRTY_MANIFEST;
}

void core_cmd_pass_begin(bs_core_cmd_enc_t *e, const bs_core_pass_desc_t *p,
                         const bs_core_pass_ext_t *ext, const bs_core_cmd_pass_ids_t *ids) {
    if (!e || !e->cmd || !p || !ids) return;
    uint32_t extra_cnt = p->extra_color_count;
    if (extra_cnt > BS_CORE_MAX_COLOR_ATTS - 1u) extra_cnt = BS_CORE_MAX_COLOR_ATTS - 1u;
    uint32_t c0_lvl      = p->flags & 0xFu;
    uint32_t c0_slc      = (p->flags >> 4) & 0xFFFu;
    uint32_t d_lvl       = (p->flags >> 16) & 0xFu;
    uint32_t d_slc       = (p->flags >> 20) & 0xFFFu;
    uint32_t c0_load_op  = p->load_action & 3u;
    int no_auto_barrier   = (p->load_action & BS_CORE_LOAD_NO_AUTO_BARRIER) != 0u;
    int frag_only_barrier = (p->load_action & BS_CORE_LOAD_FRAG_ONLY_BARRIER) != 0u;
    uint32_t d_load_op   = p->depth_load_action & 3u;
    int s_has_clear      = ((p->depth_load_action & 0x100u) != 0u) &&
                           (((p->depth_load_action >> 4) & 3u) == BS_CORE_LOAD_CLEAR);

    if (e->pass_key.active &&
        cmd_pass_try_coalesce(e, p, ext, ids, extra_cnt, c0_lvl, c0_slc, d_lvl, d_slc,
                              c0_load_op, d_load_op, s_has_clear)) {
        return;
    }

    @autoreleasepool {
        core_cmd_enc_ensure_cmdbuf(e);
        if (!e->cmdbuf_open) return;
        core_cmd_enc_close_encoders(e);
        uint32_t att_w = 0u, att_h = 0u;
        uint8_t sig_sc = 0u;
        (void)bs_mem_zero(NULL, &e->open_pass_sig, sizeof(e->open_pass_sig));
        int has_c0    = cmd_pass_setup_color0(e, p, ids, c0_lvl, c0_slc, c0_load_op,
                                              &att_w, &att_h, &sig_sc);
        int has_extra = cmd_pass_setup_extra_colors(e, p, ids, extra_cnt,
                                                    &att_w, &att_h, &sig_sc);
        int has_depth = cmd_pass_setup_depth_stencil(e, p, ids, d_lvl, d_slc,
                                                     &att_w, &att_h, &sig_sc);
        int has_att   = (has_c0 || has_extra || has_depth) ? 1 : 0;
        int is_noatt  = (!has_att && ext && ext->render_target_width > 0u &&
                         ext->render_target_height > 0u);
        if (!has_att && !is_noatt) {
            bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                             "pass_dropped_no_attachments", __func__,
                             p->color_tex_slot, p->depth_tex_slot,
                             BS_NIB_FMT_U32, "extra_cnt", extra_cnt);
            core_cmd_enc_clear_pass_desc_refs(e);
            return;
        }

        if (__builtin_expect(bs_core_profiler_is_recording(e->profiler), 0)) {
            uint32_t pw = (att_w > 0u) ? att_w : (ext ? ext->render_target_width  : 0u);
            uint32_t ph = (att_h > 0u) ? att_h : (ext ? ext->render_target_height : 0u);
            uint32_t ls = (p->load_action & 3u) | ((p->store_action & 3u) << 4) |
                          ((p->depth_load_action & 3u) << 8) | ((p->depth_store_action & 3u) << 12);
            uint32_t c1 = (extra_cnt >= 1u) ? p->extra_colors[0].tex_slot : 0u;
            uint32_t c2 = (extra_cnt >= 2u) ? p->extra_colors[1].tex_slot : 0u;
            bs_core_profiler_begin_pass(e->profiler, e->cmd_bufs[e->cur_slot], 0u,
                                        p->color_tex_slot, c1, c2, p->depth_tex_slot, pw, ph, ls);
        }

        cmd_pass_apply_ext_desc(e, ext, ids);
        cmd_pass_finalize_sig(e, ext, sig_sc);
        MTL4RenderEncoderOptions enc_opts = cmd_pass_prepare_stitch_opts(e, p, ext, ids);
        id<MTL4RenderCommandEncoder> renc = (enc_opts != MTL4RenderEncoderOptionNone)
            ? [e->cmd_bufs[e->cur_slot] renderCommandEncoderWithDescriptor:e->reusable_pass_desc
                                                                   options:enc_opts]
            : [e->cmd_bufs[e->cur_slot] renderCommandEncoderWithDescriptor:e->reusable_pass_desc];
        core_cmd_enc_clear_pass_desc_refs(e);
        if (ext && (ext->sample_pos_count == 2u || ext->sample_pos_count == 4u ||
                    ext->sample_pos_count == 8u)) {
            [e->reusable_pass_desc release];
            e->reusable_pass_desc      = [[MTL4RenderPassDescriptor alloc] init];
            e->pass_ext_dirty          = 0u;
            e->rpd_extra_state_dirty   = 0u;
            e->rpd_resolve_state_dirty = 0u;
            e->rpd_ds_state_dirty      = 0u;
        }
        if (!renc) {
            e->cb_stitch.ends_suspending = 0u;
            e->pass_is_stitched          = 0u;
            bs_nibbler_fault(e->cmd->nibbler, "core.command", BS_NIB_LEVEL_ERROR,
                             "render_encoder_nil", __func__,
                             p->color_tex_slot, p->depth_tex_slot,
                             BS_NIB_FMT_U32, "color_gen", p->color_tex_gen);
            if (e->profiler) bs_core_profiler_end_pass(e->profiler, e->cmd_bufs[e->cur_slot], 0u);
            return;
        }
        e->pass_is_stitched = (enc_opts != MTL4RenderEncoderOptionNone) ? 1u : 0u;
        e->render_enc = [renc retain];
        cmd_pass_init_open_encoder(e, p, ext, ids, extra_cnt, c0_lvl, c0_slc, d_lvl, d_slc,
                                   c0_load_op, d_load_op, s_has_clear,
                                   no_auto_barrier, frag_only_barrier);
    }
}
