/*
 * Blacksmith/core/src/bs_core_polish.m
 * Core Lane 5 (core_polish): plain Objective-C (-std=c23 -fno-objc-arc, zero C++).
 *
 * Sole owner of <MetalFX/MetalFX.h>: Metal 4 Spatial, Temporal, Temporal-Denoised,
 * and Frame Interpolation scalers behind Option A bs_fx_id handles.
 *
 * Calls strictly downward in Core DAG (Rev 25 [A3]):
 *   core_polish -> core_command -> core_shader -> core_resource -> core_sync.
 * Zero bs_core_t dependency, zero core_display dependency, zero mutable globals.
 */
#include "bs_core_polish_lane.h"
#include "bs_core_polish_pfx_internal.h"
#include "bs_core_sync_pool.h"
#include "bs_core_sync_profiler.h"
#include "bs_bellows_mem_ops.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#include "bs_bellows_lock.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CORE_POLISH_STRIPES     16u
#define CORE_POLISH_KIND_COUNT  4u

#define CORE_POLISH_PACK_ID(slot, gen) (((uint64_t)(gen) << 32) | (uint64_t)(slot))
#define CORE_POLISH_ID_SLOT(raw)       ((uint32_t)((raw) & 0xFFFFFFFFull))
#define CORE_POLISH_ID_GEN(raw)        ((uint32_t)((raw) >> 32))

static_assert(BS_CORE_FX_SPATIAL == 0u && BS_CORE_FX_TEMPORAL == 1u &&
              BS_CORE_FX_TEMPORAL_DENOISED == 2u && BS_CORE_FX_FRAME_INTERP == 3u,
              "MetalFX kind enum order drifted");

typedef struct polish_fx_slot {
    id                obj;
    uint32_t          gen;
    uint32_t          kind;
    bs_lock_t         enc_lock;
    bs_core_fx_desc_t desc;
} polish_fx_slot_t;

struct bs_core_polish {
    id<MTLDevice>      device;
    bs_core_sync_t    *sync;
    bs_core_res_t     *res;
    bs_core_shader_t  *shader;
    bs_nibbler_t      *nibbler;
    core_polish_pfx_t *pfx;
    uint32_t           caps_flags;
    core_padded_lock_t slot_locks[CORE_POLISH_STRIPES];
    core_slot_pool_t   fx_pool;
};

typedef struct polish_enc_texs {
    id<MTLTexture> col;
    id<MTLTexture> out;
    id<MTLTexture> prev;
    id<MTLTexture> dep;
    id<MTLTexture> mot;
    id<MTLTexture> dal;
    id<MTLTexture> sal;
    id<MTLTexture> nrm;
    id<MTLTexture> rgh;
} polish_enc_texs_t;

typedef struct polish_encode_ctx {
    id<MTL4CommandBuffer>     cb;
    const bs_core_fx_encode_t *p;
    const polish_enc_texs_t   *t;
    uint32_t                  in_cw;
    uint32_t                  in_ch;
    uint32_t                  force_reset;
} polish_encode_ctx_t;

typedef id (*polish_build_fn_t)(id<MTLDevice> dev, id<MTL4Compiler> comp,
                                const bs_core_fx_desc_t *desc) NS_RETURNS_RETAINED;
typedef void (*polish_clear_fn_t)(id fx_obj);
typedef int (*polish_encode_fn_t)(id fx_obj, const polish_encode_ctx_t *ctx);

static uint32_t polish_next_gen(uint32_t g) {
    uint32_t n = g + 1u;
    return (n == 0u) ? 1u : n;
}

static bool polish_is_valid_color_fmt(MTLPixelFormat fmt) {
    uint32_t raw = (uint32_t)fmt;
    if (fmt == MTLPixelFormatInvalid) return false;
    if (fmt == MTLPixelFormatDepth16Unorm || fmt == MTLPixelFormatDepth32Float ||
        fmt == MTLPixelFormatStencil8 || fmt == MTLPixelFormatDepth32Float_Stencil8 ||
        fmt == MTLPixelFormatX32_Stencil8 || raw == 255u || raw == 262u) {
        return false;
    }
    return core_resource_fmt_is_integer(fmt) == 0;
}

/* ============================================================================
 * Per-Kind MetalFX Builders, Reference Clearers & Encoders (Table-Driven)
 * ============================================================================ */

static void polish_clear_spatial(id fx_obj) {
    if (@available(macOS 26.0, *)) {
        id<MTL4FXSpatialScaler> sc = (id<MTL4FXSpatialScaler>)fx_obj;
        sc.colorTexture  = nil;
        sc.outputTexture = nil;
    }
}

static void polish_clear_temporal(id fx_obj) {
    if (@available(macOS 26.0, *)) {
        id<MTL4FXTemporalScaler> sc = (id<MTL4FXTemporalScaler>)fx_obj;
        sc.colorTexture  = nil;
        sc.depthTexture  = nil;
        sc.motionTexture = nil;
        sc.outputTexture = nil;
    }
}

static void polish_clear_denoised(id fx_obj) {
    if (@available(macOS 26.0, *)) {
        id<MTL4FXTemporalDenoisedScaler> sc = (id<MTL4FXTemporalDenoisedScaler>)fx_obj;
        sc.colorTexture          = nil;
        sc.depthTexture          = nil;
        sc.motionTexture         = nil;
        sc.diffuseAlbedoTexture  = nil;
        sc.specularAlbedoTexture = nil;
        sc.normalTexture         = nil;
        sc.roughnessTexture      = nil;
        sc.outputTexture         = nil;
    }
}

static void polish_clear_interp(id fx_obj) {
    if (@available(macOS 26.0, *)) {
        id<MTL4FXFrameInterpolator> fi = (id<MTL4FXFrameInterpolator>)fx_obj;
        fi.colorTexture     = nil;
        fi.prevColorTexture = nil;
        fi.depthTexture     = nil;
        fi.motionTexture    = nil;
        fi.outputTexture    = nil;
    }
}

static id NS_RETURNS_RETAINED polish_build_spatial(id<MTLDevice> dev, id<MTL4Compiler> comp,
                                                   const bs_core_fx_desc_t *desc) {
    if (@available(macOS 26.0, *)) {
        MTLFXSpatialScalerDescriptor *d = [[MTLFXSpatialScalerDescriptor alloc] init];
        if (!d) return nil;
        d.inputWidth          = desc->input_w;
        d.inputHeight         = desc->input_h;
        d.outputWidth         = desc->output_w;
        d.outputHeight        = desc->output_h;
        d.colorTextureFormat  = (MTLPixelFormat)desc->color_format;
        d.outputTextureFormat = (MTLPixelFormat)desc->output_format;
        d.colorProcessingMode = (desc->color_processing_mode == 1u)
                                    ? MTLFXSpatialScalerColorProcessingModeLinear
                              : (desc->color_processing_mode == 2u)
                                    ? MTLFXSpatialScalerColorProcessingModeHDR
                                    : MTLFXSpatialScalerColorProcessingModePerceptual;
        id obj = [d newSpatialScalerWithDevice:dev compiler:comp];
        [d release];
        return obj;
    }
    return nil;
}

static id NS_RETURNS_RETAINED polish_build_temporal(id<MTLDevice> dev, id<MTL4Compiler> comp,
                                                    const bs_core_fx_desc_t *desc) {
    if (@available(macOS 26.0, *)) {
        MTLFXTemporalScalerDescriptor *d = [[MTLFXTemporalScalerDescriptor alloc] init];
        if (!d) return nil;
        d.inputWidth                        = desc->input_w;
        d.inputHeight                       = desc->input_h;
        d.outputWidth                       = desc->output_w;
        d.outputHeight                      = desc->output_h;
        d.colorTextureFormat                = (MTLPixelFormat)desc->color_format;
        d.depthTextureFormat                = (MTLPixelFormat)desc->depth_format;
        d.motionTextureFormat               = (MTLPixelFormat)desc->motion_format;
        d.outputTextureFormat               = (MTLPixelFormat)desc->output_format;
        d.autoExposureEnabled               = desc->auto_exposure ? YES : NO;
        d.requiresSynchronousInitialization = desc->sync_init ? YES : NO;
        float min_s = [MTLFXTemporalScalerDescriptor supportedInputContentMinScaleForDevice:dev];
        float max_s = [MTLFXTemporalScalerDescriptor supportedInputContentMaxScaleForDevice:dev];
        if (min_s > 0.0f && max_s >= min_s) {
            d.inputContentPropertiesEnabled = YES;
            d.inputContentMinScale          = min_s;
            d.inputContentMaxScale          = max_s;
        }
        id obj = [d newTemporalScalerWithDevice:dev compiler:comp];
        [d release];
        return obj;
    }
    return nil;
}

static id NS_RETURNS_RETAINED polish_build_denoised(id<MTLDevice> dev, id<MTL4Compiler> comp,
                                                    const bs_core_fx_desc_t *desc) {
    if (@available(macOS 26.0, *)) {
        MTLFXTemporalDenoisedScalerDescriptor *d = [[MTLFXTemporalDenoisedScalerDescriptor alloc] init];
        if (!d) return nil;
        d.inputWidth                        = desc->input_w;
        d.inputHeight                       = desc->input_h;
        d.outputWidth                       = desc->output_w;
        d.outputHeight                      = desc->output_h;
        d.colorTextureFormat                = (MTLPixelFormat)desc->color_format;
        d.depthTextureFormat                = (MTLPixelFormat)desc->depth_format;
        d.motionTextureFormat               = (MTLPixelFormat)desc->motion_format;
        d.diffuseAlbedoTextureFormat        = (MTLPixelFormat)desc->diffuse_albedo_format;
        d.specularAlbedoTextureFormat       = (MTLPixelFormat)desc->specular_albedo_format;
        d.normalTextureFormat               = (MTLPixelFormat)desc->normal_format;
        d.roughnessTextureFormat            = (MTLPixelFormat)desc->roughness_format;
        d.outputTextureFormat               = (MTLPixelFormat)desc->output_format;
        d.autoExposureEnabled               = desc->auto_exposure ? YES : NO;
        d.requiresSynchronousInitialization = desc->sync_init ? YES : NO;
        id obj = [d newTemporalDenoisedScalerWithDevice:dev compiler:comp];
        [d release];
        return obj;
    }
    return nil;
}

static id NS_RETURNS_RETAINED polish_build_interp(id<MTLDevice> dev, id<MTL4Compiler> comp,
                                                  const bs_core_fx_desc_t *desc) {
    if (@available(macOS 26.0, *)) {
        MTLFXFrameInterpolatorDescriptor *d = [[MTLFXFrameInterpolatorDescriptor alloc] init];
        if (!d) return nil;
        d.inputWidth          = desc->input_w;
        d.inputHeight         = desc->input_h;
        d.outputWidth         = desc->output_w;
        d.outputHeight        = desc->output_h;
        d.colorTextureFormat  = (MTLPixelFormat)desc->color_format;
        d.outputTextureFormat = (MTLPixelFormat)desc->output_format;
        d.depthTextureFormat  = (MTLPixelFormat)desc->depth_format;
        d.motionTextureFormat = (MTLPixelFormat)desc->motion_format;
        id obj = [d newFrameInterpolatorWithDevice:dev compiler:comp];
        [d release];
        return obj;
    }
    return nil;
}

static int polish_encode_spatial(id fx_obj, const polish_encode_ctx_t *ctx) {
    if (@available(macOS 26.0, *)) {
        id<MTL4FXSpatialScaler> sc = (id<MTL4FXSpatialScaler>)fx_obj;
        sc.colorTexture       = ctx->t->col;
        sc.outputTexture      = ctx->t->out;
        sc.inputContentWidth  = ctx->in_cw;
        sc.inputContentHeight = ctx->in_ch;
        [sc encodeToCommandBuffer:ctx->cb];
        return 1;
    }
    return 0;
}

static int polish_encode_temporal(id fx_obj, const polish_encode_ctx_t *ctx) {
    if (@available(macOS 26.0, *)) {
        const bs_core_fx_encode_t *p = ctx->p;
        id<MTL4FXTemporalScaler> sc = (id<MTL4FXTemporalScaler>)fx_obj;
        sc.colorTexture       = ctx->t->col;
        sc.depthTexture       = ctx->t->dep;
        sc.motionTexture      = ctx->t->mot;
        sc.outputTexture      = ctx->t->out;
        sc.inputContentWidth  = ctx->in_cw;
        sc.inputContentHeight = ctx->in_ch;
        sc.jitterOffsetX      = p->jitter_x;
        sc.jitterOffsetY      = p->jitter_y;
        sc.motionVectorScaleX = p->motion_scale_x;
        sc.motionVectorScaleY = p->motion_scale_y;
        sc.preExposure        = (p->pre_exposure > 0.0f) ? p->pre_exposure : 1.0f;
        sc.depthReversed      = p->depth_reversed ? YES : NO;
        sc.reset              = (p->reset_history || ctx->force_reset) ? YES : NO;
        [sc encodeToCommandBuffer:ctx->cb];
        return 1;
    }
    return 0;
}

static int polish_encode_denoised(id fx_obj, const polish_encode_ctx_t *ctx) {
    if (@available(macOS 26.0, *)) {
        const bs_core_fx_encode_t *p = ctx->p;
        id<MTL4FXTemporalDenoisedScaler> sc = (id<MTL4FXTemporalDenoisedScaler>)fx_obj;
        sc.colorTexture          = ctx->t->col;
        sc.depthTexture          = ctx->t->dep;
        sc.motionTexture         = ctx->t->mot;
        sc.diffuseAlbedoTexture  = ctx->t->dal;
        sc.specularAlbedoTexture = ctx->t->sal;
        sc.normalTexture         = ctx->t->nrm;
        sc.roughnessTexture      = ctx->t->rgh;
        sc.outputTexture         = ctx->t->out;
        sc.jitterOffsetX         = p->jitter_x;
        sc.jitterOffsetY         = p->jitter_y;
        sc.motionVectorScaleX    = p->motion_scale_x;
        sc.motionVectorScaleY    = p->motion_scale_y;
        sc.preExposure           = (p->pre_exposure > 0.0f) ? p->pre_exposure : 1.0f;
        sc.depthReversed         = p->depth_reversed ? YES : NO;
        sc.shouldResetHistory    = (p->reset_history || ctx->force_reset) ? YES : NO;
        [sc encodeToCommandBuffer:ctx->cb];
        return 1;
    }
    return 0;
}

static int polish_encode_interp(id fx_obj, const polish_encode_ctx_t *ctx) {
    if (@available(macOS 26.0, *)) {
        const bs_core_fx_encode_t *p = ctx->p;
        id<MTL4FXFrameInterpolator> fi = (id<MTL4FXFrameInterpolator>)fx_obj;
        fi.colorTexture       = ctx->t->col;
        fi.prevColorTexture   = ctx->t->prev;
        fi.depthTexture       = ctx->t->dep;
        fi.motionTexture      = ctx->t->mot;
        fi.outputTexture      = ctx->t->out;
        fi.jitterOffsetX      = p->jitter_x;
        fi.jitterOffsetY      = p->jitter_y;
        fi.motionVectorScaleX = p->motion_scale_x;
        fi.motionVectorScaleY = p->motion_scale_y;
        fi.deltaTime          = (p->delta_time > 0.0f) ? p->delta_time : (1.0f / 60.0f);
        fi.nearPlane          = (p->near_plane > 0.0f) ? p->near_plane : 0.1f;
        fi.farPlane           = (p->far_plane > 0.0f) ? p->far_plane : 1000.0f;
        fi.fieldOfView        = (p->fov_rad > 0.0f) ? p->fov_rad : 1.0472f;
        fi.aspectRatio        = (p->aspect_ratio > 0.0f) ? p->aspect_ratio : 1.0f;
        fi.depthReversed      = p->depth_reversed ? YES : NO;
        fi.shouldResetHistory = (p->reset_history || ctx->force_reset) ? YES : NO;
        [fi encodeToCommandBuffer:ctx->cb];
        return 1;
    }
    return 0;
}

typedef struct polish_kind_ops {
    polish_build_fn_t  build;
    polish_clear_fn_t  clear_refs;
    polish_encode_fn_t encode;
} polish_kind_ops_t;

static const polish_kind_ops_t kPolishKindOps[CORE_POLISH_KIND_COUNT] = {
    [BS_CORE_FX_SPATIAL]           = { polish_build_spatial,  polish_clear_spatial,  polish_encode_spatial  },
    [BS_CORE_FX_TEMPORAL]          = { polish_build_temporal, polish_clear_temporal, polish_encode_temporal },
    [BS_CORE_FX_TEMPORAL_DENOISED] = { polish_build_denoised, polish_clear_denoised, polish_encode_denoised },
    [BS_CORE_FX_FRAME_INTERP]      = { polish_build_interp,   polish_clear_interp,   polish_encode_interp   },
};

static void polish_clear_tex_refs(id fx_obj, uint32_t kind) {
    if (!fx_obj || kind >= CORE_POLISH_KIND_COUNT) return;
    kPolishKindOps[kind].clear_refs(fx_obj);
}

static id NS_RETURNS_RETAINED polish_build_obj(bs_core_polish_t *p, const bs_core_fx_desc_t *desc) {
    id<MTL4Compiler> compiler = (p && p->shader) ? core_shader_compiler(p->shader) : nil;
    if (!p || !p->device || !compiler || !desc || desc->kind >= CORE_POLISH_KIND_COUNT) return nil;
    if (!polish_is_valid_color_fmt((MTLPixelFormat)desc->color_format) ||
        !polish_is_valid_color_fmt((MTLPixelFormat)desc->output_format)) {
        return nil;
    }
    id fx_obj = nil;
    @autoreleasepool {
        fx_obj = kPolishKindOps[desc->kind].build(p->device, compiler, desc);
    }
    return fx_obj;
}

/* ============================================================================
 * Descriptor Reconcile & Texture Resolution Helpers
 * ============================================================================ */

static bool polish_desc_matches(const bs_core_fx_desc_t *a, const bs_core_fx_desc_t *b) {
    return a->kind == b->kind &&
           a->input_w == b->input_w && a->input_h == b->input_h &&
           a->output_w == b->output_w && a->output_h == b->output_h &&
           a->color_format == b->color_format && a->output_format == b->output_format &&
           a->depth_format == b->depth_format && a->motion_format == b->motion_format &&
           a->diffuse_albedo_format == b->diffuse_albedo_format &&
           a->specular_albedo_format == b->specular_albedo_format &&
           a->normal_format == b->normal_format &&
           a->roughness_format == b->roughness_format;
}

static int polish_reconcile_slot(bs_core_polish_t *p, uint32_t slot, uint32_t gen,
                                 const bs_core_fx_desc_t *cur_desc,
                                 const bs_core_fx_desc_t *want_desc,
                                 id *io_obj, uint32_t *io_force_reset) {
    if (polish_desc_matches(cur_desc, want_desc)) return BS_CORE_OK;
    id new_obj = polish_build_obj(p, want_desc);
    if (!new_obj) return BS_CORE_ERR_DEVICE;

    polish_fx_slot_t *e = (polish_fx_slot_t *)core_slot_pool_at(&p->fx_pool, slot);
    if (!e) {
        [new_obj release];
        return BS_CORE_ERR_INVALID;
    }
    id old_obj = nil;
    id prev_caller_ref = nil;
    int installed = 0;
    bs_lock_t *lk = &p->slot_locks[slot & (CORE_POLISH_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    if (e->gen == gen && e->obj != nil) {
        old_obj         = e->obj;
        e->obj          = new_obj; /* transfers +1 */
        e->desc         = *want_desc;
        prev_caller_ref = *io_obj;
        *io_obj         = [new_obj retain];
        *io_force_reset = 1u;
        installed       = 1;
    }
    bs_lock_unlock(lk);

    if (!installed) {
        [new_obj release];
        return BS_CORE_ERR_INVALID;
    }
    [prev_caller_ref release];
    if (old_obj) {
        bs_lock_lock(&e->enc_lock);
        polish_clear_tex_refs(old_obj, cur_desc->kind);
        bs_lock_unlock(&e->enc_lock);
        core_resource_commit_install(p->res, BS_CORE_SLOT_FX_SCALER, slot, gen,
                                     new_obj, old_obj, gen);
        [old_obj release];
    }
    return BS_CORE_OK;
}

static uint32_t polish_clamp_content_dim(uint32_t req, NSUInteger tex_dim) {
    if (tex_dim == 0u) return 1u;
    if (req == 0u || (NSUInteger)req > tex_dim) return (uint32_t)tex_dim;
    return req;
}

static void polish_release_texs(polish_enc_texs_t *t) {
    [t->col release];
    [t->out release];
    [t->prev release];
    [t->dep release];
    [t->mot release];
    [t->dal release];
    [t->sal release];
    [t->nrm release];
    [t->rgh release];
    (void)bs_mem_zero(NULL, t, sizeof(*t));
}

static int polish_resolve_texs(bs_core_polish_t *p, uint32_t kind,
                               const bs_core_polish_fx_ids_t *ids,
                               polish_enc_texs_t *t, bs_core_fx_desc_t *want_desc) {
    t->col = core_resource_copy_tex(p->res, ids->color_id);
    t->out = core_resource_copy_tex(p->res, ids->output_id);
    if (t->out) core_resource_tex_mark_written(p->res, ids->output_id);
    if (!t->col || !t->out) return BS_CORE_ERR_INVALID;

    want_desc->input_w       = (uint32_t)t->col.width;
    want_desc->input_h       = (uint32_t)t->col.height;
    want_desc->output_w      = (uint32_t)t->out.width;
    want_desc->output_h      = (uint32_t)t->out.height;
    want_desc->color_format  = (uint32_t)t->col.pixelFormat;
    want_desc->output_format = (uint32_t)t->out.pixelFormat;
    if (kind != BS_CORE_FX_SPATIAL) {
        t->dep = core_resource_copy_tex(p->res, ids->depth_id);
        t->mot = core_resource_copy_tex(p->res, ids->motion_id);
        if (!t->dep || !t->mot) return BS_CORE_ERR_INVALID;
        want_desc->depth_format  = (uint32_t)t->dep.pixelFormat;
        want_desc->motion_format = (uint32_t)t->mot.pixelFormat;
    }
    if (kind == BS_CORE_FX_TEMPORAL_DENOISED) {
        t->dal = core_resource_copy_tex(p->res, ids->diffuse_albedo_id);
        t->sal = core_resource_copy_tex(p->res, ids->specular_albedo_id);
        t->nrm = core_resource_copy_tex(p->res, ids->normal_id);
        t->rgh = core_resource_copy_tex(p->res, ids->roughness_id);
        if (!t->dal || !t->sal || !t->nrm || !t->rgh) return BS_CORE_ERR_INVALID;
        want_desc->diffuse_albedo_format  = (uint32_t)t->dal.pixelFormat;
        want_desc->specular_albedo_format = (uint32_t)t->sal.pixelFormat;
        want_desc->normal_format          = (uint32_t)t->nrm.pixelFormat;
        want_desc->roughness_format       = (uint32_t)t->rgh.pixelFormat;
    }
    if (kind == BS_CORE_FX_FRAME_INTERP && BS_TEX_ID_IS_VALID(ids->prev_color_id)) {
        t->prev = core_resource_copy_tex(p->res, ids->prev_color_id);
        if (!t->prev) return BS_CORE_ERR_INVALID;
    }
    return BS_CORE_OK;
}

/* ============================================================================
 * Lifecycle, Caps & Pure-C23 Contract Entry Points
 * ============================================================================ */

void core_polish_populate_caps(id<MTLDevice> device, uint32_t *io_cap_flags) {
    if (!device || !io_cap_flags) return;
    if (@available(macOS 26.0, *)) {
        if ([MTLFXSpatialScalerDescriptor supportsMetal4FX:device]) {
            *io_cap_flags |= BS_CORE_CAP_METALFX_SPATIAL;
        }
        if ([MTLFXTemporalScalerDescriptor supportsMetal4FX:device]) {
            *io_cap_flags |= BS_CORE_CAP_METALFX_TEMPORAL;
        }
        if ([MTLFXFrameInterpolatorDescriptor supportsMetal4FX:device]) {
            *io_cap_flags |= BS_CORE_CAP_METALFX_FRAME_INTERP;
        }
    }
}

bs_core_polish_t *core_polish_create(id<MTLDevice> device, bs_core_sync_t *sync,
                                     bs_core_res_t *res, bs_core_shader_t *shader,
                                     bs_nibbler_t *nibbler) {
    if (!device || !sync || !res || !shader) return NULL;
    bs_core_polish_t *p = (bs_core_polish_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*p));
    if (!p) return NULL;
    p->pfx = core_polish_pfx_create(sync, res, shader, nibbler);
    if (!p->pfx) {
        bs_mem_host_free(NULL, p);
        return NULL;
    }
    p->device     = [device retain];
    p->sync       = sync;
    p->res        = res;
    p->shader     = shader;
    p->nibbler    = nibbler;
    core_polish_populate_caps(device, &p->caps_flags);
    core_slot_pool_init(&p->fx_pool, (uint32_t)sizeof(polish_fx_slot_t), 5u, BS_CORE_SLOT_FX_SCALER);
    for (uint32_t i = 0u; i < CORE_POLISH_STRIPES; i++) {
        p->slot_locks[i].lock = (bs_lock_t)BS_LOCK_INIT;
    }
    return p;
}

void core_polish_destroy(bs_core_polish_t *p) {
    if (!p) return;
    @autoreleasepool {
        uint32_t hw = core_slot_pool_high_water(&p->fx_pool);
        for (uint32_t i = 1u; i < hw; i++) {
            polish_fx_slot_t *e = (polish_fx_slot_t *)core_slot_pool_at(&p->fx_pool, i);
            if (!e) continue;
            bs_lock_t *lk = &p->slot_locks[i & (CORE_POLISH_STRIPES - 1u)].lock;
            bs_lock_lock(lk);
            id obj = e->obj;
            uint32_t kind = e->kind;
            e->obj = nil;
            bs_lock_unlock(lk);
            if (obj) {
                bs_lock_lock(&e->enc_lock);
                polish_clear_tex_refs(obj, kind);
                bs_lock_unlock(&e->enc_lock);
                core_resource_release_on_teardown(p->res, BS_CORE_SLOT_FX_SCALER, obj);
                [obj release];
            }
        }
    }
    core_slot_pool_destroy(&p->fx_pool);
    core_polish_pfx_destroy(p->pfx);
    p->pfx = NULL;
    [p->device release];
    p->device = nil;
    bs_mem_host_free(NULL, p);
}

static uint32_t polish_vt_fx_get_caps(const bs_core_polish_t *p) {
    return p ? p->caps_flags : 0u;
}

static bs_core_fx_desc_t polish_apply_desc_defaults(const bs_core_fx_desc_t *desc) {
    bs_core_fx_desc_t d = *desc;
    if (d.color_format == 0u)  d.color_format  = BS_CORE_FMT_RGBA8_UNORM;
    if (d.output_format == 0u) d.output_format = d.color_format;
    if (d.kind != BS_CORE_FX_SPATIAL) {
        if (d.depth_format == 0u)  d.depth_format  = 55u; /* R32Float */
        if (d.motion_format == 0u) d.motion_format = 65u; /* RG16Float */
    }
    if (d.kind == BS_CORE_FX_TEMPORAL_DENOISED) {
        if (d.diffuse_albedo_format == 0u)  d.diffuse_albedo_format  = BS_CORE_FMT_RGBA8_UNORM;
        if (d.specular_albedo_format == 0u) d.specular_albedo_format = BS_CORE_FMT_RGBA8_UNORM;
        if (d.normal_format == 0u)          d.normal_format          = 115u; /* RGBA16Float */
        if (d.roughness_format == 0u)       d.roughness_format       = 25u;  /* R16Float */
    }
    return d;
}

static bs_fx_id polish_vt_fx_create(bs_core_polish_t *p, const bs_core_fx_desc_t *desc) {
    bs_fx_id invalid = { 0ull };
    if (!p || !desc || desc->kind >= CORE_POLISH_KIND_COUNT ||
        desc->input_w == 0u || desc->input_h == 0u ||
        desc->output_w == 0u || desc->output_h == 0u) {
        bs_nibbler_fault(p ? p->nibbler : NULL, "core.polish", BS_NIB_LEVEL_WARN,
                         "polish_invalid_arg", __func__, desc ? desc->kind : 0u, 0u,
                         BS_NIB_FMT_U32, "code", 1u);
        return invalid;
    }
    if (desc->kind == BS_CORE_FX_FRAME_INTERP &&
        (p->caps_flags & BS_CORE_CAP_METALFX_FRAME_INTERP) == 0u) {
        bs_nibbler_fault(p->nibbler, "core.polish", BS_NIB_LEVEL_ERROR,
                         "polish_create_fail", __func__, desc->kind, 0u,
                         BS_NIB_FMT_I32, "rc", (uint32_t)BS_CORE_ERR_INVALID);
        return invalid;
    }
    bs_core_fx_desc_t d = polish_apply_desc_defaults(desc);
    id fx_obj = polish_build_obj(p, &d);
    if (!fx_obj) {
        bs_nibbler_fault(p->nibbler, "core.polish", BS_NIB_LEVEL_ERROR,
                         "polish_create_fail", __func__, d.kind, 0u,
                         BS_NIB_FMT_I32, "rc", (uint32_t)BS_CORE_ERR_DEVICE);
        return invalid;
    }

    uint32_t slot = core_slot_pool_alloc(&p->fx_pool);
    polish_fx_slot_t *e = (polish_fx_slot_t *)core_slot_pool_at(&p->fx_pool, slot);
    if (slot == 0u || !e) {
        if (slot != 0u) core_slot_pool_free(&p->fx_pool, slot);
        [fx_obj release];
        bs_nibbler_fault(p->nibbler, "core.polish", BS_NIB_LEVEL_ERROR,
                         "polish_slots_full", __func__, d.kind, CORE_SLOT_POOL_MAX_SLOTS,
                         BS_NIB_FMT_U32, "kind", d.kind);
        return invalid;
    }

    bs_lock_t *lk = &p->slot_locks[slot & (CORE_POLISH_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    uint32_t gen = polish_next_gen(e->gen);
    e->obj  = fx_obj; /* transfers +1 */
    e->gen  = gen;
    e->kind = d.kind;
    e->desc = d;
    bs_lock_unlock(lk);

    core_resource_commit_install(p->res, BS_CORE_SLOT_FX_SCALER, slot, gen, fx_obj, nil, 0u);
    return (bs_fx_id){ CORE_POLISH_PACK_ID(slot, gen) };
}

static void polish_vt_fx_destroy(bs_core_polish_t *p, bs_fx_id fx_id, uint64_t retire_serial) {
    if (!p || !BS_FX_ID_IS_VALID(fx_id)) return;
    uint32_t slot = CORE_POLISH_ID_SLOT(fx_id.raw);
    uint32_t gen  = CORE_POLISH_ID_GEN(fx_id.raw);
    polish_fx_slot_t *e = (gen != 0u) ? (polish_fx_slot_t *)core_slot_pool_at(&p->fx_pool, slot) : NULL;
    if (!e) return;

    id obj = nil;
    uint32_t kind = 0u;
    int freed = 0;
    bs_lock_t *lk = &p->slot_locks[slot & (CORE_POLISH_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    if (e->gen == gen) {
        obj    = e->obj;
        kind   = e->kind;
        e->obj = nil;
        e->gen = polish_next_gen(gen);
        freed  = 1;
    }
    bs_lock_unlock(lk);
    if (obj) {
        bs_lock_lock(&e->enc_lock);
        polish_clear_tex_refs(obj, kind);
        bs_lock_unlock(&e->enc_lock);
    }
    if (freed) core_slot_pool_free(&p->fx_pool, slot);
    if (obj) {
        core_resource_retire_obj(p->res, obj, BS_CORE_SLOT_FX_SCALER, slot, gen, retire_serial);
        [obj release];
    }
}

static int polish_encode_slot_locked(bs_core_cmd_enc_t *enc, polish_fx_slot_t *e, id fx_obj,
                                     uint32_t kind, const bs_core_polish_fx_ids_t *tex_ids,
                                     const polish_encode_ctx_t *ectx) {
    int fx_encoded = 0;
    @autoreleasepool {
        const bs_core_fx_encode_t *params = ectx->p;
        uint32_t cslot = params->color_slot ? params->color_slot : CORE_POLISH_ID_SLOT(tex_ids->color_id.raw);
        uint32_t oslot = params->output_slot ? params->output_slot : CORE_POLISH_ID_SLOT(tex_ids->output_id.raw);
        uint32_t dslot = (kind == BS_CORE_FX_SPATIAL) ? 0u
                       : (params->depth_slot ? params->depth_slot : CORE_POLISH_ID_SLOT(tex_ids->depth_id.raw));
        core_cmd_enc_begin_external_profiler_pass(enc, ectx->cb, BS_CORE_PROF_KIND_FX, cslot, oslot, dslot,
                                                  (uint32_t)ectx->t->out.width, (uint32_t)ectx->t->out.height);
        bs_lock_lock(&e->enc_lock);
        fx_encoded = kPolishKindOps[kind].encode(fx_obj, ectx);
        polish_clear_tex_refs(fx_obj, kind);
        bs_lock_unlock(&e->enc_lock);
        core_cmd_enc_end_external_profiler_pass(enc, ectx->cb, fx_encoded ? 1u : 0u);
    }
    return fx_encoded;
}

static int polish_vt_fx_encode(bs_core_polish_t *p, bs_core_cmd_enc_t *enc, bs_fx_id fx_id,
                               const bs_core_polish_fx_ids_t *tex_ids,
                               const bs_core_fx_encode_t *params) {
    if (!p || !enc || !BS_FX_ID_IS_VALID(fx_id) || !tex_ids || !params) return BS_CORE_ERR_INVALID;
    uint32_t slot = CORE_POLISH_ID_SLOT(fx_id.raw);
    uint32_t gen  = CORE_POLISH_ID_GEN(fx_id.raw);
    polish_fx_slot_t *e =
        (gen != 0u) ? (polish_fx_slot_t *)core_slot_pool_at(&p->fx_pool, slot) : NULL;
    if (!e) return BS_CORE_ERR_INVALID;

    id fx_obj = nil;
    uint32_t kind = 0u;
    bs_core_fx_desc_t cur_desc = { 0 };
    bs_lock_t *lk = &p->slot_locks[slot & (CORE_POLISH_STRIPES - 1u)].lock;
    bs_lock_lock(lk);
    if (e->gen == gen && e->obj != nil) {
        fx_obj   = [e->obj retain];
        kind     = e->kind;
        cur_desc = e->desc;
    }
    bs_lock_unlock(lk);
    if (!fx_obj || kind >= CORE_POLISH_KIND_COUNT) {
        [fx_obj release];
        return BS_CORE_ERR_INVALID;
    }

    polish_enc_texs_t texs = { 0 };
    bs_core_fx_desc_t want_desc = cur_desc;
    int rc = polish_resolve_texs(p, kind, tex_ids, &texs, &want_desc);
    if (rc != BS_CORE_OK) {
        polish_release_texs(&texs);
        [fx_obj release];
        bs_nibbler_fault(p->nibbler, "core.polish", BS_NIB_LEVEL_ERROR,
                         "polish_encode_fail", __func__, slot, gen,
                         BS_NIB_FMT_I32, "rc", (uint32_t)rc);
        return rc;
    }

    uint32_t in_cw = polish_clamp_content_dim(params->input_content_w, texs.col.width);
    uint32_t in_ch = polish_clamp_content_dim(params->input_content_h, texs.col.height);
    uint32_t force_reset = 0u;
    rc = polish_reconcile_slot(p, slot, gen, &cur_desc, &want_desc, &fx_obj, &force_reset);
    if (rc != BS_CORE_OK) {
        polish_release_texs(&texs);
        [fx_obj release];
        bs_nibbler_fault(p->nibbler, "core.polish", BS_NIB_LEVEL_ERROR,
                         "polish_encode_fail", __func__, slot, gen,
                         BS_NIB_FMT_I32, "rc", (uint32_t)rc);
        return rc;
    }

    id<MTL4CommandBuffer> cb = core_cmd_enc_prepare_external_pass(
        enc, MTLStageDispatch | MTLStageBlit | MTLStageFragment);
    if (!cb) {
        polish_release_texs(&texs);
        [fx_obj release];
        bs_nibbler_fault(p->nibbler, "core.polish", BS_NIB_LEVEL_ERROR,
                         "polish_encode_fail", __func__, slot, gen,
                         BS_NIB_FMT_I32, "rc", (uint32_t)BS_CORE_ERR_DEVICE);
        return BS_CORE_ERR_DEVICE;
    }

    uint64_t t0 = bs_nibbler_station_begin(p->nibbler);
    polish_encode_ctx_t ectx = {
        .cb = cb, .p = params, .t = &texs,
        .in_cw = in_cw, .in_ch = in_ch, .force_reset = force_reset,
    };
    int fx_encoded = polish_encode_slot_locked(enc, e, fx_obj, kind, tex_ids, &ectx);
    if (t0) {
        bs_nibbler_station_end(p->nibbler, "core.polish", "polish_encode", 2000u, t0,
                               slot, gen, __func__);
    }
    core_cmd_enc_finish_external_pass(enc, MTLStageDispatch | MTLStageFragment | MTLStageBlit,
                                      fx_encoded ? 1 : 0);
    polish_release_texs(&texs);
    [fx_obj release];
    if (!fx_encoded) {
        bs_nibbler_fault(p->nibbler, "core.polish", BS_NIB_LEVEL_ERROR,
                         "polish_encode_fail", __func__, slot, gen,
                         BS_NIB_FMT_I32, "rc", (uint32_t)BS_CORE_ERR_DEVICE);
        return BS_CORE_ERR_DEVICE;
    }
    return BS_CORE_OK;
}

static int polish_vt_pfx_plan_frame(const bs_core_polish_t *p, uint32_t phase,
                                    uint32_t input_space, uint32_t output_space,
                                    bs_polish_pfx_exec_plan_t *out_plan) {
    return (p && p->pfx) ? core_polish_pfx_plan_frame(p->pfx, phase, input_space, output_space, out_plan)
                         : BS_CORE_ERR_INVALID;
}

static int polish_vt_pfx_register_stage(bs_core_polish_t *p, const bs_polish_pfx_stage_desc_t *desc,
                                        uint32_t *out_stage_id) {
    return (p && p->pfx) ? core_polish_pfx_register_stage(p->pfx, desc, out_stage_id) : BS_CORE_ERR_INVALID;
}

static int polish_vt_pfx_unregister_stage(bs_core_polish_t *p, uint32_t stage_id) {
    return (p && p->pfx) ? core_polish_pfx_unregister_stage(p->pfx, stage_id) : BS_CORE_ERR_INVALID;
}

static int polish_vt_pfx_set_stage_enabled(bs_core_polish_t *p, uint32_t stage_id, uint32_t enabled) {
    return (p && p->pfx) ? core_polish_pfx_set_stage_enabled(p->pfx, stage_id, enabled) : BS_CORE_ERR_INVALID;
}

static int polish_vt_pfx_update_stage_params(bs_core_polish_t *p, uint32_t stage_id,
                                             const bs_polish_pfx_stage_params_t *params) {
    return (p && p->pfx) ? core_polish_pfx_update_stage_params(p->pfx, stage_id, params) : BS_CORE_ERR_INVALID;
}

static int polish_vt_pfx_upload_lut3d(bs_core_polish_t *p, uint32_t dim,
                                      const float *rgba_or_rgb_f32, uint32_t is_rgba,
                                      uint32_t *out_lut_id) {
    return (p && p->pfx) ? core_polish_pfx_upload_lut3d(p->pfx, dim, rgba_or_rgb_f32, is_rgba, out_lut_id)
                         : BS_CORE_ERR_INVALID;
}

static int polish_vt_pfx_destroy_lut3d(bs_core_polish_t *p, uint32_t lut_id, uint64_t retire_serial) {
    return (p && p->pfx) ? core_polish_pfx_destroy_lut3d(p->pfx, lut_id, retire_serial) : BS_CORE_ERR_INVALID;
}

static int polish_vt_pfx_register_custom_point_op(bs_core_polish_t *p, const char *func_name,
                                                  const void *air_bytes, uint32_t air_len,
                                                  uint32_t *out_custom_fn_id) {
    return (p && p->pfx)
        ? core_polish_pfx_register_custom_point_op(p->pfx, func_name, air_bytes, air_len, out_custom_fn_id)
        : BS_CORE_ERR_INVALID;
}

static int polish_vt_pfx_configure_stage(bs_core_polish_t *p, uint32_t kind, uint32_t enabled,
                                         const bs_polish_pfx_stage_params_t *params) {
    return (p && p->pfx) ? core_polish_pfx_configure_stage(p->pfx, kind, enabled, params) : BS_CORE_ERR_INVALID;
}

static int polish_vt_pfx_load_cube_lut_text(bs_core_polish_t *p, const char *cube_text,
                                            uint32_t byte_len, float strength) {
    return (p && p->pfx) ? core_polish_pfx_load_cube_lut_text(p->pfx, cube_text, byte_len, strength)
                         : BS_CORE_ERR_INVALID;
}

static int polish_vt_pfx_set_lut_enabled(bs_core_polish_t *p, uint32_t enabled, float strength) {
    return (p && p->pfx) ? core_polish_pfx_set_lut_enabled(p->pfx, enabled, strength) : BS_CORE_ERR_INVALID;
}

static int polish_vt_pfx_get_cas_state(const bs_core_polish_t *p, uint32_t *out_enabled,
                                       float *out_sharpness) {
    return (p && p->pfx) ? core_polish_pfx_get_cas_state(p->pfx, out_enabled, out_sharpness) : BS_CORE_ERR_INVALID;
}

static int polish_vt_pfx_set_owner_cas(bs_core_polish_t *p, uint32_t owner_subsys_id,
                                       uint32_t enabled, float sharpness) {
    return (p && p->pfx) ? core_polish_pfx_set_owner_cas(p->pfx, owner_subsys_id, enabled, sharpness)
                         : BS_CORE_ERR_INVALID;
}

static void polish_vt_pfx_set_user_bypass(bs_core_polish_t *p, uint32_t bypassed) {
    if (p && p->pfx) core_polish_pfx_set_user_bypass(p->pfx, bypassed);
}

static uint32_t polish_vt_pfx_get_user_bypass(const bs_core_polish_t *p) {
    return (p && p->pfx) ? core_polish_pfx_get_user_bypass(p->pfx) : 0u;
}

static void polish_vt_pfx_get_stats(const bs_core_polish_t *p, bs_polish_pfx_stats_t *out_stats) {
    core_polish_pfx_get_stats(p ? p->pfx : NULL, out_stats);
}

static int polish_vt_pfx_execute(bs_core_polish_t *p, bs_core_cmd_enc_t *enc, uint32_t phase,
                                 const bs_polish_pfx_ids_t *tex_ids,
                                 const bs_polish_pfx_frame_desc_t *frame) {
    return (p && p->pfx) ? core_polish_pfx_execute(p->pfx, enc, phase, tex_ids, frame) : BS_CORE_ERR_INVALID;
}

static int polish_vt_pfx_execute_takeover(bs_core_polish_t *p, bs_core_cmd_enc_t *enc,
                                          const bs_polish_takeover_ids_t *tex_ids,
                                          const bs_polish_pfx_takeover_desc_t *desc) {
    return (p && p->pfx) ? core_polish_pfx_execute_takeover(p->pfx, enc, tex_ids, desc) : BS_CORE_ERR_INVALID;
}

static int polish_vt_pfx_run_alias_selftest(bs_core_polish_t *p, bs_core_cmd_enc_t *enc,
                                            bs_tex_id out_a_id, bs_tex_id out_b_id,
                                            uint32_t width, uint32_t height) {
    return (p && p->pfx) ? core_polish_pfx_run_alias_selftest(p->pfx, enc, out_a_id, out_b_id, width, height)
                         : BS_CORE_ERR_INVALID;
}

static const bs_core_polish_contract_v1_t kCorePolishContractV1 = {
    .size                         = (uint32_t)sizeof(bs_core_polish_contract_v1_t),
    .abi_version                  = BS_CORE_POLISH_CONTRACT_ABI_V1,
    .fx_get_caps                  = polish_vt_fx_get_caps,
    .fx_create                    = polish_vt_fx_create,
    .fx_destroy                   = polish_vt_fx_destroy,
    .fx_encode                    = polish_vt_fx_encode,
    .calc_render_size             = core_polish_calc_render_size,
    .jitter_phase_count           = core_polish_jitter_phase_count,
    .halton_jitter                = core_polish_halton_jitter,
    .mip_bias                     = core_polish_mip_bias,
    .normalize_fx_encode          = core_polish_normalize_fx_encode,
    .pfx_plan_heap_lifetimes      = core_polish_pfx_plan_heap_lifetimes,
    .pfx_plan_frame               = polish_vt_pfx_plan_frame,
    .pfx_register_stage           = polish_vt_pfx_register_stage,
    .pfx_unregister_stage         = polish_vt_pfx_unregister_stage,
    .pfx_set_stage_enabled        = polish_vt_pfx_set_stage_enabled,
    .pfx_update_stage_params      = polish_vt_pfx_update_stage_params,
    .pfx_upload_lut3d             = polish_vt_pfx_upload_lut3d,
    .pfx_destroy_lut3d            = polish_vt_pfx_destroy_lut3d,
    .pfx_register_custom_point_op = polish_vt_pfx_register_custom_point_op,
    .pfx_configure_stage          = polish_vt_pfx_configure_stage,
    .pfx_load_cube_lut_text       = polish_vt_pfx_load_cube_lut_text,
    .pfx_set_lut_enabled          = polish_vt_pfx_set_lut_enabled,
    .pfx_get_cas_state            = polish_vt_pfx_get_cas_state,
    .pfx_set_owner_cas            = polish_vt_pfx_set_owner_cas,
    .pfx_set_user_bypass          = polish_vt_pfx_set_user_bypass,
    .pfx_get_user_bypass          = polish_vt_pfx_get_user_bypass,
    .pfx_get_stats                = polish_vt_pfx_get_stats,
    .pfx_execute                  = polish_vt_pfx_execute,
    .pfx_execute_takeover         = polish_vt_pfx_execute_takeover,
    .pfx_run_alias_selftest       = polish_vt_pfx_run_alias_selftest,
};

const bs_core_polish_contract_v1_t *bs_core_polish_get_contract_v1(void) {
    return &kCorePolishContractV1;
}
