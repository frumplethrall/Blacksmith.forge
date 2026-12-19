/*
 * Blacksmith/casts/src/bs_cast_vol.c
 * Casts (Rev 25 Kind 11): Volumetric & Block-Compressed Storage Aliasing Cast.
 *
 * Pure C23 — depends ONLY on bs_anvil_cast_contract.h, Bellows (bs_bellows_mem_ops.h),
 * Nibbler write-only taps ("engine.vol"), and abi/bs_abi_handles.h.
 * ZERO core/ headers, ZERO Metal/ObjC/OS/guest-API symbols, ZERO mutable globals.
 */
#include "bs_cast_vol.h"
#include "bs_bellows_mem_ops.h"
#include "bs_nibbler.h"

typedef struct cast_vol_bc_props {
    uint32_t is_bc;
    uint32_t block_bytes;
    uint32_t block_w;
    uint32_t block_h;
    uint32_t shadow_mtl_fmt;
} cast_vol_bc_props_t;

struct bs_cast_vol_entry {
    uint8_t   active;
    uint8_t   is_3d;
    uint8_t   block_bytes;
    uint8_t   owns_shadow_tex;
    uint8_t   block_w;
    uint8_t   block_h;
    uint64_t  parent_tag;
    bs_tex_id parent_tex;
    uint32_t  parent_mtl_fmt;
    uint64_t  shadow_tag;
    bs_tex_id shadow_tex;
    uint32_t  shadow_mtl_fmt;
    uint32_t  width;
    uint32_t  height;
    uint32_t  depth;
    uint32_t  array_layers;
    uint32_t  parent_base_mip;
    uint32_t  mip_levels;
    uint32_t  shadow_width;
    uint32_t  shadow_height;
    uint32_t  shadow_depth;
    uint32_t  dirty_shadow_mips;
    uint32_t  dirty_parent_mips;
};

struct bs_cast_vol {
    struct bs_anvil                   *anvil;
    const bs_anvil_cast_contract_v1_t *cast_vt;
    bs_nibbler_t                      *nibbler;
    bs_mem_t                          *host_mem;
    bs_buf_id                          scratch_buf;
    uint32_t                           scratch_bytes;
    uint8_t                            any_shadow_dirty;
    uint8_t                            any_parent_dirty;
    uint32_t                           active_count;
    uint32_t                           high_water;
    bs_cast_vol_stats_t                stats;
    bs_cast_vol_entry_t                entries[BS_CAST_VOL_MAX_VOLUMES];
};

static uint32_t cast_vol_max_mips(uint32_t w, uint32_t h, uint32_t d) {
    uint32_t m = w;
    if (h > m) m = h;
    if (d > m) m = d;
    uint32_t levels = 1u;
    while (m > 1u) {
        m >>= 1u;
        levels++;
    }
    return levels;
}

static uint32_t cast_vol_mip_mask(uint32_t base_mip, uint32_t mip_count, uint32_t max_mips) {
    if (base_mip >= 32u || base_mip >= max_mips) return 0u;
    uint32_t cnt = mip_count ? mip_count : 1u;
    if (cnt > max_mips - base_mip) cnt = max_mips - base_mip;
    if (base_mip + cnt >= 32u) cnt = 32u - base_mip;
    return (cnt >= 32u) ? 0xFFFFFFFFu : (((1u << cnt) - 1u) << base_mip);
}

static cast_vol_bc_props_t cast_vol_bc_info(const bs_anvil_cast_contract_v1_t *vt, uint32_t mtl_fmt) {
    cast_vol_bc_props_t p = { 0u, 0u, 1u, 1u, 0u };
    if (!vt || !vt->fmt_block_info) return p;
    uint32_t bw = 1u, bh = 1u;
    uint32_t bb = vt->fmt_block_info(mtl_fmt, &bw, &bh);
    if (bb == 8u) {
        p.is_bc          = 1u;
        p.block_bytes    = 8u;
        p.block_w        = bw;
        p.block_h        = bh;
        p.shadow_mtl_fmt = BS_CAST_VOL_MTL_RG32_UINT;
    } else if (bb == 16u) {
        p.is_bc          = 1u;
        p.block_bytes    = 16u;
        p.block_w        = bw;
        p.block_h        = bh;
        p.shadow_mtl_fmt = BS_CAST_VOL_MTL_RGBA32_UINT;
    }
    return p;
}

int bs_cast_vol_is_block_texel_alias(const bs_anvil_cast_contract_v1_t *cast_vt,
                                     uint32_t parent_mtl_fmt, uint32_t view_mtl_fmt) {
    if (!cast_vt || !cast_vt->fmt_bpp) return 0;
    cast_vol_bc_props_t p = cast_vol_bc_info(cast_vt, parent_mtl_fmt);
    if (!p.is_bc) return 0;
    uint32_t tb = cast_vt->fmt_bpp(view_mtl_fmt);
    return (tb != 0u && tb == p.block_bytes) ? 1 : 0;
}

bs_cast_vol_t *bs_cast_vol_create(const bs_cast_vol_deps_t *deps) {
    if (!deps || !deps->cast_vt ||
        deps->cast_vt->abi_version != BS_ANVIL_CAST_CONTRACT_ABI_V1 ||
        deps->cast_vt->size < (uint32_t)sizeof(bs_anvil_cast_contract_v1_t)) {
        return NULL;
    }
    bs_cast_vol_t *v = (bs_cast_vol_t *)bs_mem_host_calloc(deps->host_mem, 1u, sizeof(*v));
    if (!v) return NULL;
    v->anvil         = deps->anvil;
    v->cast_vt       = deps->cast_vt;
    v->nibbler       = deps->nibbler;
    v->host_mem      = deps->host_mem;
    v->scratch_bytes = (deps->scratch_bytes >= 65536u) ? deps->scratch_bytes
                                                       : BS_CAST_VOL_DEFAULT_SCRATCH_SZ;
    return v;
}

void bs_cast_vol_destroy(bs_cast_vol_t *v) {
    if (!v) return;
    if (v->anvil && v->cast_vt) {
        if (v->cast_vt->destroy_tex) {
            for (uint32_t i = 0u; i < v->high_water; i++) {
                const bs_cast_vol_entry_t *e = &v->entries[i];
                if (e->active && e->owns_shadow_tex && BS_TEX_ID_IS_VALID(e->shadow_tex)) {
                    v->cast_vt->destroy_tex(v->anvil, e->shadow_tex, 0ull);
                }
            }
        }
        if (BS_BUF_ID_IS_VALID(v->scratch_buf) && v->cast_vt->destroy_buf) {
            v->cast_vt->destroy_buf(v->anvil, v->scratch_buf, 0ull);
        }
    }
    bs_mem_t *mem = v->host_mem;
    bs_mem_host_free(mem, v);
}

int bs_cast_vol_has_volumes(const bs_cast_vol_t *v) {
    return (v && v->active_count != 0u) ? 1 : 0;
}

int bs_cast_vol_is_scratch_ready(const bs_cast_vol_t *v) {
    return (v && BS_BUF_ID_IS_VALID(v->scratch_buf)) ? 1 : 0;
}

int bs_cast_vol_get_shadow_info(const bs_cast_vol_entry_t *e, bs_cast_vol_shadow_info_t *out) {
    if (!e || !out || !e->active) return 0;
    out->shadow_tag     = e->shadow_tag;
    out->shadow_tex     = e->shadow_tex;
    out->shadow_mtl_fmt = e->shadow_mtl_fmt;
    out->shadow_width   = e->shadow_width;
    out->shadow_height  = e->shadow_height;
    out->depth          = e->shadow_depth;
    out->array_layers   = e->array_layers;
    out->mip_levels     = e->mip_levels;
    out->block_bytes    = e->block_bytes;
    out->is_3d          = e->is_3d;
    return 1;
}

void bs_cast_vol_get_stats(const bs_cast_vol_t *v, bs_cast_vol_stats_t *out) {
    if (!out) return;
    if (!v) {
        (void)bs_mem_zero(NULL, out, sizeof(*out));
        return;
    }
    *out = v->stats;
    out->active_volumes = v->active_count;
}

int bs_cast_vol_build_shadow_tex_desc(const bs_anvil_cast_contract_v1_t *cast_vt,
                                      const bs_cast_vol_desc_t *desc,
                                      bs_anvil_cast_tex_desc_t *out_desc) {
    if (!cast_vt || !desc || !out_desc || desc->width == 0u || desc->height == 0u ||
        desc->base_mip >= 32u) return 0;
    cast_vol_bc_props_t bc = cast_vol_bc_info(cast_vt, desc->parent_mtl_fmt);
    if (!bc.is_bc) return 0;
    uint32_t bm     = desc->base_mip;
    uint32_t mw     = desc->width  >> bm; if (mw == 0u) mw = 1u;
    uint32_t mh     = desc->height >> bm; if (mh == 0u) mh = 1u;
    uint32_t bw     = bc.block_w ? bc.block_w : 4u;
    uint32_t bh     = bc.block_h ? bc.block_h : 4u;
    uint32_t sh_w   = (mw + bw - 1u) / bw; if (sh_w == 0u) sh_w = 1u;
    uint32_t sh_h   = (mh + bh - 1u) / bh; if (sh_h == 0u) sh_h = 1u;
    uint32_t is_3d  = desc->is_3d ? 1u : 0u;
    uint32_t depth  = (is_3d && desc->depth > 0u) ? (desc->depth >> bm) : 1u;
    if (depth == 0u) depth = 1u;
    uint32_t layers = (!is_3d && desc->array_layers > 0u) ? desc->array_layers : 1u;
    uint32_t want_m = desc->mip_levels ? desc->mip_levels : 1u;
    uint32_t max_m  = cast_vol_max_mips(sh_w, sh_h, is_3d ? depth : 1u);
    if (want_m > max_m) want_m = max_m;
    if (want_m > 32u) want_m = 32u;

    (void)bs_mem_zero(NULL, out_desc, sizeof(*out_desc));
    out_desc->width        = sh_w;
    out_desc->height       = sh_h;
    out_desc->depth        = depth;
    out_desc->array_layers = layers;
    out_desc->mip_levels   = want_m;
    out_desc->pixel_format = bc.shadow_mtl_fmt;
    out_desc->usage_flags  = BS_ANVIL_CAST_TEX_SHADER_READ |
                             BS_ANVIL_CAST_TEX_SHADER_WRITE |
                             BS_ANVIL_CAST_TEX_FORMAT_VIEW;
    out_desc->is_3d        = is_3d;
    return 1;
}

bs_cast_vol_entry_t *bs_cast_vol_find_by_parent(bs_cast_vol_t *v, uint64_t parent_tag) {
    if (!v || parent_tag == 0ull || v->active_count == 0u) return NULL;
    for (uint32_t i = 0u; i < v->high_water; i++) {
        bs_cast_vol_entry_t *e = &v->entries[i];
        if (e->active && e->parent_tag == parent_tag) return e;
    }
    return NULL;
}

bs_cast_vol_entry_t *bs_cast_vol_find_by_parent_mip(bs_cast_vol_t *v, uint64_t parent_tag,
                                                    uint32_t base_mip, uint32_t mip_levels) {
    if (!v || parent_tag == 0ull || v->active_count == 0u) return NULL;
    for (uint32_t i = 0u; i < v->high_water; i++) {
        bs_cast_vol_entry_t *e = &v->entries[i];
        if (e->active && e->parent_tag == parent_tag && e->parent_base_mip == base_mip &&
            (mip_levels == 0u || e->mip_levels == mip_levels)) {
            return e;
        }
    }
    return NULL;
}

static bs_cast_vol_entry_t *cast_vol_find_by_shadow(bs_cast_vol_t *v, uint64_t shadow_tag) {
    if (!v || shadow_tag == 0ull || v->active_count == 0u) return NULL;
    for (uint32_t i = 0u; i < v->high_water; i++) {
        bs_cast_vol_entry_t *e = &v->entries[i];
        if (e->active && e->shadow_tag == shadow_tag) return e;
    }
    return NULL;
}

static void cast_vol_populate_entry(bs_cast_vol_t *v, bs_cast_vol_entry_t *e,
                                    const bs_cast_vol_desc_t *desc,
                                    const bs_anvil_cast_tex_desc_t *td,
                                    const cast_vol_bc_props_t *bc,
                                    uint64_t parent_tag, bs_tex_id parent_tex,
                                    uint64_t shadow_tag, bs_tex_id ext_shadow) {
    (void)bs_mem_zero(v->host_mem, e, sizeof(*e));
    e->active         = 1u;
    e->is_3d          = (uint8_t)td->is_3d;
    e->block_bytes    = (uint8_t)bc->block_bytes;
    e->block_w        = (uint8_t)(bc->block_w ? bc->block_w : 4u);
    e->block_h        = (uint8_t)(bc->block_h ? bc->block_h : 4u);
    e->parent_tag     = parent_tag;
    e->parent_tex     = parent_tex;
    e->parent_mtl_fmt = desc->parent_mtl_fmt;
    e->shadow_tag     = shadow_tag;
    e->shadow_tex     = ext_shadow;
    e->shadow_mtl_fmt = td->pixel_format;
    e->width           = desc->width;
    e->height          = desc->height;
    e->depth           = (td->is_3d && desc->depth > 0u) ? desc->depth : 1u;
    e->array_layers    = td->array_layers;
    e->parent_base_mip = desc->base_mip;
    e->mip_levels      = td->mip_levels;
    e->shadow_width    = td->width;
    e->shadow_height   = td->height;
    e->shadow_depth    = td->depth;
}

bs_cast_vol_entry_t *bs_cast_vol_register(bs_cast_vol_t *v,
                                          const bs_cast_vol_desc_t *desc,
                                          uint64_t parent_tag,
                                          bs_tex_id parent_tex,
                                          uint64_t shadow_tag,
                                          bs_tex_id opt_ext_shadow_tex,
                                          int *out_reused) {
    if (out_reused) *out_reused = 0;
    if (!v || !desc || desc->width == 0u || desc->height == 0u) return NULL;
    uint64_t ptag = parent_tag ? parent_tag : parent_tex.raw;
    if (ptag == 0ull) return NULL;

    cast_vol_bc_props_t bc = cast_vol_bc_info(v->cast_vt, desc->parent_mtl_fmt);
    bs_anvil_cast_tex_desc_t td;
    if (!bc.is_bc || !bs_cast_vol_build_shadow_tex_desc(v->cast_vt, desc, &td)) return NULL;

    bs_cast_vol_entry_t *existing = bs_cast_vol_find_by_parent_mip(v, ptag, desc->base_mip, td.mip_levels);
    if (existing) {
        if (out_reused) *out_reused = 1;
        return existing;
    }

    bs_cast_vol_entry_t *slot_e = NULL;
    uint32_t slot_idx = 0u;
    for (uint32_t i = 0u; i < BS_CAST_VOL_MAX_VOLUMES; i++) {
        if (!v->entries[i].active) {
            slot_e   = &v->entries[i];
            slot_idx = i;
            break;
        }
    }
    if (!slot_e) {
        bs_nibbler_fault(v->nibbler, "engine.vol", BS_NIB_LEVEL_ERROR, "vol_table_full", __func__,
                         (uint32_t)(ptag >> 32), (uint32_t)ptag, BS_NIB_FMT_U32,
                         "max_volumes", BS_CAST_VOL_MAX_VOLUMES);
        return NULL;
    }

    cast_vol_populate_entry(v, slot_e, desc, &td, &bc, ptag, parent_tex, shadow_tag, opt_ext_shadow_tex);
    if (!BS_TEX_ID_IS_VALID(opt_ext_shadow_tex) && v->anvil && v->cast_vt->alloc_tex) {
        bs_tex_id stex = v->cast_vt->alloc_tex(v->anvil, &td);
        if (!BS_TEX_ID_IS_VALID(stex)) {
            bs_nibbler_fault(v->nibbler, "engine.vol", BS_NIB_LEVEL_ERROR, "vol_shadow_create_fail",
                             __func__, (uint32_t)(ptag >> 32), (uint32_t)ptag, BS_NIB_FMT_U32,
                             "fmt", td.pixel_format);
            (void)bs_mem_zero(v->host_mem, slot_e, sizeof(*slot_e));
            return NULL;
        }
        slot_e->shadow_tex      = stex;
        slot_e->owns_shadow_tex = 1u;
        if (slot_e->shadow_tag == 0ull) slot_e->shadow_tag = stex.raw;
    } else if (slot_e->shadow_tag == 0ull) {
        slot_e->shadow_tag = opt_ext_shadow_tex.raw;
    }
    if (slot_idx + 1u > v->high_water) v->high_water = slot_idx + 1u;
    v->active_count++;
    v->stats.volumes_registered++;
    return slot_e;
}

int bs_cast_vol_unregister_parent(bs_cast_vol_t *v, uint64_t parent_tag,
                                  uint64_t *out_shadow_tag, bs_tex_id *out_shadow_tex) {
    if (out_shadow_tag) *out_shadow_tag = 0ull;
    if (out_shadow_tex) *out_shadow_tex = (bs_tex_id){ 0ull };
    if (!v || parent_tag == 0ull || v->active_count == 0u) return 0;
    for (uint32_t i = 0u; i < v->high_water; i++) {
        bs_cast_vol_entry_t *e = &v->entries[i];
        if (e->active && e->parent_tag == parent_tag) {
            if (out_shadow_tag) *out_shadow_tag = e->shadow_tag;
            if (out_shadow_tex) *out_shadow_tex = e->shadow_tex;
            if (e->owns_shadow_tex && BS_TEX_ID_IS_VALID(e->shadow_tex) &&
                v->anvil && v->cast_vt && v->cast_vt->destroy_tex) {
                v->cast_vt->destroy_tex(v->anvil, e->shadow_tex, 0ull);
            }
            (void)bs_mem_zero(v->host_mem, e, sizeof(*e));
            if (v->active_count > 0u) v->active_count--;
            while (v->high_water > 0u && !v->entries[v->high_water - 1u].active) v->high_water--;
            return 1;
        }
    }
    return 0;
}

void bs_cast_vol_mark_shadow_written(bs_cast_vol_t *v, uint64_t shadow_tag,
                                     uint32_t base_mip, uint32_t mip_count) {
    bs_cast_vol_entry_t *e = cast_vol_find_by_shadow(v, shadow_tag);
    if (!e) return;
    uint32_t mask = cast_vol_mip_mask(base_mip, mip_count, e->mip_levels);
    if (mask) {
        e->dirty_shadow_mips |= mask;
        e->dirty_parent_mips &= ~mask;
        v->any_shadow_dirty = 1u;
    }
}

void bs_cast_vol_mark_parent_written(bs_cast_vol_t *v, uint64_t parent_tag,
                                     uint32_t base_mip, uint32_t mip_count) {
    if (!v || parent_tag == 0ull || base_mip >= 32u || v->active_count == 0u) return;
    uint32_t cnt = mip_count ? mip_count : 1u;
    uint32_t req_end = (cnt <= 32u - base_mip) ? (base_mip + cnt) : 32u;
    for (uint32_t i = 0u; i < v->high_water; i++) {
        bs_cast_vol_entry_t *e = &v->entries[i];
        if (!e->active || e->parent_tag != parent_tag) continue;
        uint32_t e_lo = e->parent_base_mip;
        uint32_t e_hi = e_lo + e->mip_levels;
        uint32_t ov_lo = (base_mip > e_lo) ? base_mip : e_lo;
        uint32_t ov_hi = (req_end < e_hi) ? req_end : e_hi;
        if (ov_lo >= ov_hi) continue;
        uint32_t mask = cast_vol_mip_mask(ov_lo - e_lo, ov_hi - ov_lo, e->mip_levels);
        if (mask) {
            e->dirty_parent_mips |= mask;
            e->dirty_shadow_mips &= ~mask;
            v->any_parent_dirty = 1u;
        }
    }
}

static int cast_vol_ensure_scratch(bs_cast_vol_t *v) {
    if (!v || !v->anvil || !v->cast_vt || !v->cast_vt->alloc_buf) return 0;
    if (BS_BUF_ID_IS_VALID(v->scratch_buf)) return 1;
    v->scratch_buf = v->cast_vt->alloc_buf(v->anvil, (uint64_t)v->scratch_bytes);
    if (!BS_BUF_ID_IS_VALID(v->scratch_buf)) {
        bs_nibbler_fault(v->nibbler, "engine.vol", BS_NIB_LEVEL_ERROR, "vol_scratch_fail", __func__,
                         0u, 0u, BS_NIB_FMT_U32, "bytes", v->scratch_bytes);
        return 0;
    }
    return 1;
}

static uint32_t cast_vol_stream_mip(bs_cast_vol_t *v, struct bs_core_cmd_enc *enc,
                                    const bs_cast_vol_entry_t *e, uint32_t mip,
                                    int shadow_to_parent) {
    if (!v || !v->anvil || !v->cast_vt->emit_copy || !BS_BUF_ID_IS_VALID(v->scratch_buf)) return 0u;
    bs_tex_id src_tid = shadow_to_parent ? e->shadow_tex : e->parent_tex;
    bs_tex_id dst_tid = shadow_to_parent ? e->parent_tex : e->shadow_tex;
    if (!BS_TEX_ID_IS_VALID(src_tid) || !BS_TEX_ID_IS_VALID(dst_tid)) return 0u;

    uint32_t par_mip = e->parent_base_mip + mip;
    if (par_mip >= 32u) return 0u;
    uint32_t bc_w = e->width  >> par_mip; if (bc_w == 0u) bc_w = 1u;
    uint32_t bc_h = e->height >> par_mip; if (bc_h == 0u) bc_h = 1u;
    uint32_t fbw  = e->block_w ? (uint32_t)e->block_w : 4u;
    uint32_t fbh  = e->block_h ? (uint32_t)e->block_h : 4u;
    uint32_t sh_w = (bc_w + fbw - 1u) / fbw; if (sh_w == 0u) sh_w = 1u;
    uint32_t sh_h = (bc_h + fbh - 1u) / fbh; if (sh_h == 0u) sh_h = 1u;
    uint32_t slices = e->is_3d ? (e->depth >> par_mip) : e->array_layers;
    if (slices == 0u) slices = 1u;

    uint32_t bpr          = sh_w * (uint32_t)e->block_bytes;
    uint32_t slice_bytes  = bpr * sh_h;
    uint32_t slice_stride = (slice_bytes + 255u) & ~255u;
    if (slice_stride == 0u || slice_stride > v->scratch_bytes) {
        bs_nibbler_fault(v->nibbler, "engine.vol", BS_NIB_LEVEL_ERROR, "vol_scratch_fail", __func__,
                         (uint32_t)(e->parent_tag >> 32), par_mip, BS_NIB_FMT_U32, "bytes", slice_stride);
        return 0u;
    }
    uint32_t max_chunk = v->scratch_bytes / slice_stride;
    if (max_chunk == 0u) max_chunk = 1u;

    uint32_t src_w   = shadow_to_parent ? sh_w : bc_w;
    uint32_t src_h   = shadow_to_parent ? sh_h : bc_h;
    uint32_t dst_w   = shadow_to_parent ? bc_w : sh_w;
    uint32_t dst_h   = shadow_to_parent ? bc_h : sh_h;
    uint32_t src_mip = shadow_to_parent ? mip     : par_mip;
    uint32_t dst_mip = shadow_to_parent ? par_mip : mip;

    for (uint32_t z = 0u; z < slices; ) {
        uint32_t chunk = slices - z;
        if (chunk > max_chunk) chunk = max_chunk;
        for (uint32_t i = 0u; i < chunk; i++) {
            bs_anvil_cast_copy_t cp = {
                .copy_kind     = BS_ANVIL_CAST_COPY_TEX_TO_BUF,
                .dst_offset    = i * slice_stride,
                .byte_size     = slice_bytes,
                .width         = src_w,
                .height        = src_h,
                .bytes_per_row = bpr,
                .mip           = src_mip,
                .slice         = z + i,
                .src_tex       = src_tid,
                .dst_buf       = v->scratch_buf,
            };
            (void)v->cast_vt->emit_copy(v->anvil, enc, &cp);
        }
        for (uint32_t i = 0u; i < chunk; i++) {
            bs_anvil_cast_copy_t cp = {
                .copy_kind     = BS_ANVIL_CAST_COPY_BUF_TO_TEX,
                .src_offset    = i * slice_stride,
                .byte_size     = slice_bytes,
                .width         = dst_w,
                .height        = dst_h,
                .bytes_per_row = bpr,
                .mip           = dst_mip,
                .slice         = z + i,
                .dst_tex       = dst_tid,
                .src_buf       = v->scratch_buf,
            };
            (void)v->cast_vt->emit_copy(v->anvil, enc, &cp);
        }
        z += chunk;
    }
    return slices;
}

static uint32_t cast_vol_sync_dir(bs_cast_vol_t *v, struct bs_core_cmd_enc *enc, int to_parent) {
    if (!v || !enc || !v->anvil) return 0u;
    uint8_t *any_dirty = to_parent ? &v->any_shadow_dirty : &v->any_parent_dirty;
    if (!*any_dirty) return 0u;

    uint32_t total_slices = 0u;
    for (uint32_t i = 0u; i < v->high_water; i++) {
        bs_cast_vol_entry_t *e = &v->entries[i];
        uint32_t *dirty_mips = to_parent ? &e->dirty_shadow_mips : &e->dirty_parent_mips;
        if (!e->active || *dirty_mips == 0u) continue;
        if (!cast_vol_ensure_scratch(v)) break;
        uint32_t mips = *dirty_mips;
        *dirty_mips = 0u;
        while (mips != 0u) {
            uint32_t m = (uint32_t)__builtin_ctz(mips);
            mips &= (mips - 1u);
            total_slices += cast_vol_stream_mip(v, enc, e, m, to_parent);
        }
        if (to_parent) v->stats.syncs_to_parent++;
        else           v->stats.syncs_to_shadow++;
    }
    *any_dirty = 0u;
    if (to_parent) v->stats.slices_copied_to_parent += total_slices;
    else           v->stats.slices_copied_to_shadow += total_slices;
    return total_slices;
}

uint32_t bs_cast_vol_sync_to_parent_all(bs_cast_vol_t *v, struct bs_core_cmd_enc *enc) {
    return cast_vol_sync_dir(v, enc, 1);
}

uint32_t bs_cast_vol_sync_to_shadow_all(bs_cast_vol_t *v, struct bs_core_cmd_enc *enc) {
    return cast_vol_sync_dir(v, enc, 0);
}

uint32_t bs_cast_vol_sync_for_compute(bs_cast_vol_t *v, struct bs_core_cmd_enc *enc,
                                      int has_bound_vol_shadow) {
    if (!v || !enc) return 0u;
    if (v->any_parent_dirty != 0u) {
        return bs_cast_vol_sync_to_shadow_all(v, enc);
    }
    if (v->any_shadow_dirty != 0u && !has_bound_vol_shadow) {
        return bs_cast_vol_sync_to_parent_all(v, enc);
    }
    return 0u;
}
