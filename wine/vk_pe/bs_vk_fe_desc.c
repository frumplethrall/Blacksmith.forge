/*
 * Blacksmith/wine/vk_pe/bs_vk_fe_desc.c
 * Standalone Vulkan 1.4 RenderPass, Framebuffer, DescriptorSetLayout,
 * DescriptorPool, DescriptorSet, and PipelineLayout translation unit.
 *
 * Owns private vk_dsl_obj_t and vk_pipe_layout_obj_t.
 * Communicates with lower frontend layers strictly through opaque bs_vk_fe_core.h / bs_vk_fe_resources.h.
 */
#include "bs_vk_fe_core.h"
#include "bs_vk_fe_resources.h"
#include "bs_vk_fe_desc.h"
#include "bs_vk_wsi.h"

#include <stdint.h>
#include <stdlib.h>
#include "bs_bellows_mem_ops.h"
#include <string.h>

#define VK_TRACE(...) bs_vk_wsi_tracef(__VA_ARGS__)

#define VK_DSL_MAGIC 0x44534C31u
#define VK_PL_MAGIC  0x504C4159u

typedef struct vk_dsl_obj {
    uint32_t magic;
    uint32_t dsl_id;
    uint32_t is_uab;
} vk_dsl_obj_t;

typedef struct vk_pipe_layout_obj {
    uint32_t magic;
    uint32_t pl_id;
    uint32_t ref_count;
    uint32_t app_destroyed;
} vk_pipe_layout_obj_t;

static int vk_send_rp_ctrl(VkDevice dev, uint32_t op, uint32_t id0,
                           uint32_t aux0, uint32_t aux1, uint32_t aux2, uint32_t aux3,
                           uint32_t total_bytes, const bs_vk_bulk_ref_t *ref) {
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(dev);
    if (!cli) return BS_VK_CLI_ERR_INVALID;
    vk_rp_ctrl_pkt_t pkt;
    bs_mem_zero(NULL, &pkt, sizeof(pkt));
    pkt.op          = op;
    pkt.id0         = id0;
    pkt.aux0        = aux0;
    pkt.aux1        = aux1;
    pkt.aux2        = aux2;
    pkt.aux3        = aux3;
    pkt.total_bytes = total_bytes;
    if (ref) pkt.data_ref = *ref;
    return bs_vk_client_send_pkt(cli, VK_KIND_RP_CTRL, &pkt, (uint32_t)sizeof(pkt));
}

static void vk_send_ds_ctrl(VkDevice dev, uint32_t op, uint32_t id0, uint32_t id1,
                            uint32_t aux, const bs_vk_bulk_ref_t *ref) {
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(dev);
    if (!cli) return;
    vk_ds_ctrl_pkt_t cp;
    bs_mem_zero(NULL, &cp, sizeof(cp));
    cp.op  = op;
    cp.id0 = id0;
    cp.id1 = id1;
    cp.aux = aux;
    if (ref) cp.data_ref = *ref;
    (void)bs_vk_client_send_pkt(cli, VK_KIND_DS_CTRL, &cp, (uint32_t)sizeof(cp));
}

static uint32_t vk_dsl_handle_id(VkDescriptorSetLayout h) {
    const vk_dsl_obj_t *dsl =
        (const vk_dsl_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)h, VK_DSL_MAGIC);
    return dsl ? dsl->dsl_id : 0u;
}

void bs_vk_fe_fb_fill_wire_att(vk_wire_fb_att_t *out, VkImageView view) {
    bs_mem_zero(NULL, out, sizeof(*out));
    uint32_t vid = (uint32_t)(uintptr_t)view;
    if (vid == 0u) return;
    out->tex_slot = vid;
    out->tex_gen  = 1u;
}

/* ============================================================================
 * RenderPass & Framebuffer (unified v1 + v2 wire serialization)
 * ============================================================================ */
static void vk_rp_sub_init_defaults(vk_wire_rp_sub_t *sub, uint32_t view_mask) {
    bs_mem_zero(NULL, sub, sizeof(*sub));
    for (uint32_t c = 0u; c < VK_WIRE_MAX_COLOR_ATTS; c++) {
        sub->color_atts[c]   = -1;
        sub->resolve_atts[c] = -1;
        sub->input_atts[c]   = -1;
    }
    sub->depth_att         = -1;
    sub->resolve_att       = -1;
    sub->depth_resolve_att = -1;
    sub->view_mask         = view_mask;
}

static void vk_rp_pack_sub_v1(vk_wire_rp_sub_t *sub, const VkSubpassDescription *sd, uint32_t att_cnt, uint32_t view_mask) {
    vk_rp_sub_init_defaults(sub, view_mask);
    if (sd->colorAttachmentCount > 0u && sd->pColorAttachments) {
        uint32_t cc = (sd->colorAttachmentCount > VK_WIRE_MAX_COLOR_ATTS)
                          ? VK_WIRE_MAX_COLOR_ATTS : sd->colorAttachmentCount;
        sub->color_count = cc;
        for (uint32_t c = 0u; c < cc; c++) {
            uint32_t ca = sd->pColorAttachments[c].attachment;
            if (ca != VK_ATTACHMENT_UNUSED && ca < att_cnt) sub->color_atts[c] = (int32_t)ca;
            if (sd->pResolveAttachments) {
                uint32_t ra = sd->pResolveAttachments[c].attachment;
                if (ra != VK_ATTACHMENT_UNUSED && ra < att_cnt) sub->resolve_atts[c] = (int32_t)ra;
            }
        }
        sub->resolve_att = sub->resolve_atts[0];
    }
    if (sd->inputAttachmentCount > 0u && sd->pInputAttachments) {
        uint32_t ic = (sd->inputAttachmentCount > VK_WIRE_MAX_COLOR_ATTS)
                          ? VK_WIRE_MAX_COLOR_ATTS : sd->inputAttachmentCount;
        sub->input_count = ic;
        for (uint32_t ii = 0u; ii < ic; ii++) {
            uint32_t ia = sd->pInputAttachments[ii].attachment;
            if (ia != VK_ATTACHMENT_UNUSED && ia < att_cnt) sub->input_atts[ii] = (int32_t)ia;
        }
    }
    if (sd->pDepthStencilAttachment) {
        uint32_t da = sd->pDepthStencilAttachment->attachment;
        if (da != VK_ATTACHMENT_UNUSED && da < att_cnt) sub->depth_att = (int32_t)da;
    }
}

static void vk_rp_pack_sub_v2(vk_wire_rp_sub_t *sub, const VkSubpassDescription2 *sd, uint32_t att_cnt) {
    vk_rp_sub_init_defaults(sub, sd->viewMask);
    if (sd->colorAttachmentCount > 0u && sd->pColorAttachments) {
        uint32_t cc = (sd->colorAttachmentCount > VK_WIRE_MAX_COLOR_ATTS)
                          ? VK_WIRE_MAX_COLOR_ATTS : sd->colorAttachmentCount;
        sub->color_count = cc;
        for (uint32_t c = 0u; c < cc; c++) {
            uint32_t ca = sd->pColorAttachments[c].attachment;
            if (ca != VK_ATTACHMENT_UNUSED && ca < att_cnt) sub->color_atts[c] = (int32_t)ca;
            if (sd->pResolveAttachments) {
                uint32_t ra = sd->pResolveAttachments[c].attachment;
                if (ra != VK_ATTACHMENT_UNUSED && ra < att_cnt) sub->resolve_atts[c] = (int32_t)ra;
            }
        }
        sub->resolve_att = sub->resolve_atts[0];
    }
    if (sd->inputAttachmentCount > 0u && sd->pInputAttachments) {
        uint32_t ic = (sd->inputAttachmentCount > VK_WIRE_MAX_COLOR_ATTS)
                          ? VK_WIRE_MAX_COLOR_ATTS : sd->inputAttachmentCount;
        sub->input_count = ic;
        for (uint32_t ii = 0u; ii < ic; ii++) {
            uint32_t ia = sd->pInputAttachments[ii].attachment;
            if (ia != VK_ATTACHMENT_UNUSED && ia < att_cnt) sub->input_atts[ii] = (int32_t)ia;
        }
    }
    if (sd->pDepthStencilAttachment) {
        uint32_t da = sd->pDepthStencilAttachment->attachment;
        if (da != VK_ATTACHMENT_UNUSED && da < att_cnt) sub->depth_att = (int32_t)da;
    }
    const VkSubpassDescriptionDepthStencilResolve *dsr =
        (const VkSubpassDescriptionDepthStencilResolve *)bs_vk_fe_find_pnext_const(
            sd->pNext, VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE);
    if (dsr) {
        sub->depth_resolve_mode   = (uint32_t)dsr->depthResolveMode;
        sub->stencil_resolve_mode = (uint32_t)dsr->stencilResolveMode;
        if (dsr->pDepthStencilResolveAttachment &&
            dsr->pDepthStencilResolveAttachment->attachment != VK_ATTACHMENT_UNUSED &&
            dsr->pDepthStencilResolveAttachment->attachment < att_cnt) {
            sub->depth_resolve_att = (int32_t)dsr->pDepthStencilResolveAttachment->attachment;
        }
    }
}

VkResult bs_vk_fe_rp_send_create(VkDevice dev, uint32_t rp_id, const bs_vk_fe_rp_desc_t *desc) {
    if (!bs_vk_fe_dev_cli(dev) || rp_id == 0u || !desc) return VK_ERROR_INITIALIZATION_FAILED;
    uint64_t att_b = (uint64_t)desc->att_cnt * sizeof(vk_wire_rp_att_t);
    uint64_t sub_b = (uint64_t)desc->sub_cnt * sizeof(vk_wire_rp_sub_t);
    uint64_t dep_b = (uint64_t)desc->dep_cnt * sizeof(vk_wire_rp_dep_t);
    if (att_b > 0x7FFFFFFFull || sub_b > 0x7FFFFFFFull || dep_b > 0x7FFFFFFFull ||
        att_b + sub_b + dep_b > 0xFFFFFFE0ull) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    uint32_t att_bytes = (uint32_t)att_b, sub_bytes = (uint32_t)sub_b, dep_bytes = (uint32_t)dep_b;
    uint32_t tot_bytes = (uint32_t)((att_b + sub_b + dep_b + 15ull) & ~15ull);
    bs_vk_bulk_ref_t ref;
    bs_mem_zero(NULL, &ref, sizeof(ref));
    if (tot_bytes > 0u) {
        uint8_t *dst = (uint8_t *)bs_vk_fe_staging_alloc(dev, tot_bytes, 16u, 1ull, 4u, &ref);
        if (!dst) return VK_ERROR_OUT_OF_HOST_MEMORY;
        if (att_bytes > 0u && desc->atts) bs_mem_copy(NULL, dst, att_bytes, desc->atts, att_bytes);
        if (sub_bytes > 0u && desc->subs) bs_mem_copy(NULL, dst + att_bytes, sub_bytes, desc->subs, sub_bytes);
        if (dep_bytes > 0u && desc->deps) bs_mem_copy(NULL, dst + att_bytes + sub_bytes, dep_bytes, desc->deps, dep_bytes);
    }
    return (vk_send_rp_ctrl(dev, VK_RP_CTRL_CREATE_RP, rp_id,
                            desc->att_cnt, desc->sub_cnt, desc->dep_cnt, 0u, tot_bytes, &ref) == BS_VK_CLI_OK)
               ? VK_SUCCESS : VK_ERROR_DEVICE_LOST;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateRenderPass(VkDevice d, const VkRenderPassCreateInfo *ci,
                                                  const VkAllocationCallbacks *a, VkRenderPass *rp) {
    (void)a;
    if (rp) *rp = VK_NULL_HANDLE;
    if (!bs_vk_fe_dev_cli(d) || !ci || !rp) return VK_ERROR_INITIALIZATION_FAILED;
    uint32_t rp_id = bs_vk_fe_alloc_id(d, VK_ALLOC_ID_RP);
    if (rp_id == 0u) return VK_ERROR_OUT_OF_HOST_MEMORY;
    uint32_t att_cnt = ci->pAttachments  ? ci->attachmentCount : 0u;
    uint32_t sub_cnt = ci->pSubpasses    ? ci->subpassCount    : 0u;
    uint32_t dep_cnt = ci->pDependencies ? ci->dependencyCount : 0u;
    vk_wire_rp_att_t atts_stack[16];
    vk_wire_rp_sub_t subs_stack[8];
    vk_wire_rp_dep_t deps_stack[16];
    vk_wire_rp_att_t *atts = (att_cnt <= 16u) ? atts_stack : (vk_wire_rp_att_t *)bs_mem_host_calloc(NULL, att_cnt, sizeof(*atts));
    vk_wire_rp_sub_t *subs = (sub_cnt <= 8u)  ? subs_stack : (vk_wire_rp_sub_t *)bs_mem_host_calloc(NULL, sub_cnt, sizeof(*subs));
    vk_wire_rp_dep_t *deps = (dep_cnt <= 16u) ? deps_stack : (vk_wire_rp_dep_t *)bs_mem_host_calloc(NULL, dep_cnt, sizeof(*deps));
    if (!atts || !subs || !deps) {
        if (atts != atts_stack) bs_mem_host_free(NULL, atts);
        if (subs != subs_stack) bs_mem_host_free(NULL, subs);
        if (deps != deps_stack) bs_mem_host_free(NULL, deps);
        vk_send_rp_ctrl(d, VK_RP_CTRL_DESTROY_RP, rp_id, 0u, 0u, 0u, 0u, 0u, NULL);
        *rp = VK_NULL_HANDLE;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    if (ci) {
        for (uint32_t i = 0u; i < att_cnt; i++) {
            bs_mem_zero(NULL, &atts[i], sizeof(atts[i]));
            atts[i].mtl_fmt          = (uint32_t)ci->pAttachments[i].format;
            atts[i].load_op          = (uint32_t)ci->pAttachments[i].loadOp;
            atts[i].store_op         = (uint32_t)ci->pAttachments[i].storeOp;
            atts[i].stencil_load_op  = (uint32_t)ci->pAttachments[i].stencilLoadOp;
            atts[i].stencil_store_op = (uint32_t)ci->pAttachments[i].stencilStoreOp;
            atts[i].initial_layout   = (uint32_t)ci->pAttachments[i].initialLayout;
            atts[i].final_layout     = (uint32_t)ci->pAttachments[i].finalLayout;
            atts[i].samples          = (uint32_t)ci->pAttachments[i].samples;
        }
        const VkRenderPassMultiviewCreateInfo *mv =
            (const VkRenderPassMultiviewCreateInfo *)bs_vk_fe_find_pnext_const(
                ci->pNext, VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO);
        for (uint32_t s = 0u; s < sub_cnt; s++) {
            uint32_t vm = (mv && mv->pViewMasks && s < mv->subpassCount) ? mv->pViewMasks[s] : 0u;
            vk_rp_pack_sub_v1(&subs[s], &ci->pSubpasses[s], att_cnt, vm);
        }
        for (uint32_t di = 0u; di < dep_cnt; di++) {
            deps[di].src_subpass     = ci->pDependencies[di].srcSubpass;
            deps[di].dst_subpass     = ci->pDependencies[di].dstSubpass;
            deps[di].src_stage_mask  = (uint32_t)ci->pDependencies[di].srcStageMask;
            deps[di].dst_stage_mask  = (uint32_t)ci->pDependencies[di].dstStageMask;
            deps[di].src_access_mask = (uint32_t)ci->pDependencies[di].srcAccessMask;
            deps[di].dst_access_mask = (uint32_t)ci->pDependencies[di].dstAccessMask;
            deps[di].dep_flags       = (uint32_t)ci->pDependencies[di].dependencyFlags;
            deps[di].view_offset     = (mv && mv->pViewOffsets && di < mv->dependencyCount) ? mv->pViewOffsets[di] : 0;
        }
        bs_vk_fe_rp_desc_t rpd = { atts, att_cnt, subs, sub_cnt, deps, dep_cnt };
        VkResult sr = bs_vk_fe_rp_send_create(d, rp_id, &rpd);
        if (atts != atts_stack) bs_mem_host_free(NULL, atts);
        if (subs != subs_stack) bs_mem_host_free(NULL, subs);
        if (deps != deps_stack) bs_mem_host_free(NULL, deps);
        if (sr != VK_SUCCESS) {
            (void)vk_send_rp_ctrl(d, VK_RP_CTRL_DESTROY_RP, rp_id, 0u, 0u, 0u, 0u, 0u, NULL);
            return sr;
        }
    }
    *rp = (VkRenderPass)(uintptr_t)rp_id;
    VK_TRACE("vkCreateRenderPass rp_id=%u atts=%u subs=%u deps=%u", rp_id, att_cnt, sub_cnt, dep_cnt);
    return VK_SUCCESS;
}

VkResult bs_vk_fe_rp_create_v2(VkDevice device, const VkRenderPassCreateInfo2 *ci, VkRenderPass *out_rp) {
    if (!ci || !out_rp) return VK_ERROR_INITIALIZATION_FAILED;
    uint32_t rp_id = bs_vk_fe_alloc_id(device, VK_ALLOC_ID_RP);
    if (rp_id == 0u) return VK_ERROR_OUT_OF_HOST_MEMORY;
    uint32_t att_cnt = ci->pAttachments  ? ci->attachmentCount : 0u;
    uint32_t sub_cnt = ci->pSubpasses    ? ci->subpassCount    : 0u;
    uint32_t dep_cnt = ci->pDependencies ? ci->dependencyCount : 0u;
    vk_wire_rp_att_t atts_stack[16];
    vk_wire_rp_sub_t subs_stack[8];
    vk_wire_rp_dep_t deps_stack[16];
    vk_wire_rp_att_t *atts = (att_cnt <= 16u) ? atts_stack : (vk_wire_rp_att_t *)bs_mem_host_calloc(NULL, att_cnt, sizeof(*atts));
    vk_wire_rp_sub_t *subs = (sub_cnt <= 8u)  ? subs_stack : (vk_wire_rp_sub_t *)bs_mem_host_calloc(NULL, sub_cnt, sizeof(*subs));
    vk_wire_rp_dep_t *deps = (dep_cnt <= 16u) ? deps_stack : (vk_wire_rp_dep_t *)bs_mem_host_calloc(NULL, dep_cnt, sizeof(*deps));
    if (!atts || !subs || !deps) {
        if (atts != atts_stack) bs_mem_host_free(NULL, atts);
        if (subs != subs_stack) bs_mem_host_free(NULL, subs);
        if (deps != deps_stack) bs_mem_host_free(NULL, deps);
        vk_send_rp_ctrl(device, VK_RP_CTRL_DESTROY_RP, rp_id, 0u, 0u, 0u, 0u, 0u, NULL);
        *out_rp = VK_NULL_HANDLE;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    for (uint32_t i = 0u; i < att_cnt; i++) {
        bs_mem_zero(NULL, &atts[i], sizeof(atts[i]));
        atts[i].mtl_fmt          = (uint32_t)ci->pAttachments[i].format;
        atts[i].load_op          = (uint32_t)ci->pAttachments[i].loadOp;
        atts[i].store_op         = (uint32_t)ci->pAttachments[i].storeOp;
        atts[i].stencil_load_op  = (uint32_t)ci->pAttachments[i].stencilLoadOp;
        atts[i].stencil_store_op = (uint32_t)ci->pAttachments[i].stencilStoreOp;
        atts[i].initial_layout   = (uint32_t)ci->pAttachments[i].initialLayout;
        atts[i].final_layout     = (uint32_t)ci->pAttachments[i].finalLayout;
        atts[i].samples          = (uint32_t)ci->pAttachments[i].samples;
    }
    for (uint32_t s = 0u; s < sub_cnt; s++) vk_rp_pack_sub_v2(&subs[s], &ci->pSubpasses[s], att_cnt);
    for (uint32_t di = 0u; di < dep_cnt; di++) {
        deps[di].src_subpass     = ci->pDependencies[di].srcSubpass;
        deps[di].dst_subpass     = ci->pDependencies[di].dstSubpass;
        deps[di].src_stage_mask  = (uint32_t)ci->pDependencies[di].srcStageMask;
        deps[di].dst_stage_mask  = (uint32_t)ci->pDependencies[di].dstStageMask;
        deps[di].src_access_mask = (uint32_t)ci->pDependencies[di].srcAccessMask;
        deps[di].dst_access_mask = (uint32_t)ci->pDependencies[di].dstAccessMask;
        deps[di].dep_flags       = (uint32_t)ci->pDependencies[di].dependencyFlags;
        deps[di].view_offset     = ci->pDependencies[di].viewOffset;
    }
    bs_vk_fe_rp_desc_t rpd = { atts, att_cnt, subs, sub_cnt, deps, dep_cnt };
    VkResult sr = bs_vk_fe_rp_send_create(device, rp_id, &rpd);
    if (atts != atts_stack) bs_mem_host_free(NULL, atts);
    if (subs != subs_stack) bs_mem_host_free(NULL, subs);
    if (deps != deps_stack) bs_mem_host_free(NULL, deps);
    if (sr != VK_SUCCESS) {
        (void)vk_send_rp_ctrl(device, VK_RP_CTRL_DESTROY_RP, rp_id, 0u, 0u, 0u, 0u, 0u, NULL);
        *out_rp = VK_NULL_HANDLE;
        return sr;
    }
    *out_rp = (VkRenderPass)(uintptr_t)rp_id;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyRenderPass(VkDevice d, VkRenderPass rp, const VkAllocationCallbacks *a) {
    (void)a;
    uint32_t rp_id = (uint32_t)(uintptr_t)rp;
    if (rp_id != 0u) vk_send_rp_ctrl(d, VK_RP_CTRL_DESTROY_RP, rp_id, 0u, 0u, 0u, 0u, 0u, NULL);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateFramebuffer(VkDevice d, const VkFramebufferCreateInfo *ci,
                                                   const VkAllocationCallbacks *a, VkFramebuffer *fb) {
    (void)a;
    if (!bs_vk_fe_dev_cli(d) || !fb) return VK_ERROR_INITIALIZATION_FAILED;
    uint32_t fb_id = bs_vk_fe_alloc_id(d, VK_ALLOC_ID_FB);
    if (fb_id == 0u) return VK_ERROR_OUT_OF_HOST_MEMORY;
    uint32_t att_cnt = 0u, width = 0u, height = 0u;
    if (ci) {
        width  = ci->width;
        height = ci->height;
        if (!(ci->flags & VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT) && ci->pAttachments) {
            att_cnt = ci->attachmentCount;
        }
    }
    uint32_t att_bytes = att_cnt * (uint32_t)sizeof(vk_wire_fb_att_t);
    uint32_t tot_bytes = (att_bytes + 15u) & ~15u;
    bs_vk_bulk_ref_t ref;
    bs_mem_zero(NULL, &ref, sizeof(ref));
    if (tot_bytes > 0u) {
        vk_wire_fb_att_t *dst = (vk_wire_fb_att_t *)bs_vk_fe_staging_alloc(d, tot_bytes, 16u, 1ull, 4u, &ref);
        if (!dst) {
            vk_send_rp_ctrl(d, VK_RP_CTRL_DESTROY_FB, fb_id, 0u, 0u, 0u, 0u, 0u, NULL);
            *fb = VK_NULL_HANDLE;
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        for (uint32_t i = 0u; i < att_cnt; i++) bs_vk_fe_fb_fill_wire_att(&dst[i], ci->pAttachments[i]);
    }
    vk_send_rp_ctrl(d, VK_RP_CTRL_CREATE_FB, fb_id, att_cnt,
                    (ci && ci->layers > 0u) ? ci->layers : 1u, width, height, tot_bytes, &ref);
    *fb = (VkFramebuffer)(uintptr_t)fb_id;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyFramebuffer(VkDevice d, VkFramebuffer fb, const VkAllocationCallbacks *a) {
    (void)a;
    uint32_t fb_id = (uint32_t)(uintptr_t)fb;
    if (fb_id != 0u) vk_send_rp_ctrl(d, VK_RP_CTRL_DESTROY_FB, fb_id, 0u, 0u, 0u, 0u, 0u, NULL);
}

/* ============================================================================
 * DescriptorSetLayout, DescriptorPool & DescriptorSet
 * ============================================================================ */
static void vk_dsl_count_bindings(const VkDescriptorSetLayoutCreateInfo *ci,
                                  const VkDescriptorSetLayoutBindingFlagsCreateInfo *bfci,
                                  int include_imm, uint32_t *out_decl_cnt,
                                  uint32_t *out_imm_cnt, uint32_t *out_is_uab) {
    uint32_t decl_cnt = 0u, imm_cnt = 0u, is_uab = 0u;
    if (ci && ci->pBindings) {
        for (uint32_t i = 0u; i < ci->bindingCount; i++) {
            const VkDescriptorSetLayoutBinding *b = &ci->pBindings[i];
            VkDescriptorBindingFlags bf = (bfci && bfci->pBindingFlags && i < bfci->bindingCount)
                                            ? bfci->pBindingFlags[i] : 0u;
            if (bf & VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT) is_uab = 1u;
            if (b->descriptorCount == 0u && !(bf & VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT)) continue;
            decl_cnt++;
            if (include_imm && b->pImmutableSamplers &&
                (b->descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER ||
                 b->descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)) {
                for (uint32_t j = 0u; j < b->descriptorCount; j++) {
                    if (b->pImmutableSamplers[j] != VK_NULL_HANDLE) imm_cnt++;
                }
            }
        }
    }
    *out_decl_cnt = decl_cnt;
    *out_imm_cnt  = imm_cnt;
    if (out_is_uab) *out_is_uab = is_uab;
}

int bs_vk_fe_dsl_stage_blob(VkDevice dev, const VkDescriptorSetLayoutCreateInfo *ci,
                            uint32_t dsl_id, int include_imm,
                            uint32_t *out_decl_cnt, uint32_t *out_is_uab,
                            bs_vk_bulk_ref_t *out_ref) {
    if (out_decl_cnt) *out_decl_cnt = 0u;
    if (out_is_uab)   *out_is_uab   = 0u;
    if (out_ref)      bs_mem_zero(NULL, out_ref, sizeof(*out_ref));
    if (!bs_vk_fe_dev_cli(dev) || !out_ref) return 0;

    const VkDescriptorSetLayoutBindingFlagsCreateInfo *bfci = ci
        ? (const VkDescriptorSetLayoutBindingFlagsCreateInfo *)bs_vk_fe_find_pnext_const(
              ci->pNext, VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO)
        : NULL;
    uint32_t decl_cnt = 0u, imm_cnt = 0u, is_uab = 0u;
    vk_dsl_count_bindings(ci, bfci, include_imm, &decl_cnt, &imm_cnt, &is_uab);
    if (out_decl_cnt) *out_decl_cnt = decl_cnt;
    if (out_is_uab)   *out_is_uab   = is_uab;

    size_t blob_sz = sizeof(vk_wire_dsl_hdr_t) +
                     (size_t)decl_cnt * sizeof(vk_wire_dsl_decl_t) +
                     (size_t)imm_cnt  * sizeof(vk_wire_dsl_imm_t);
    uint32_t alloc_sz = (uint32_t)((blob_sz + 15u) & ~15u);
    uint8_t *dst = (uint8_t *)bs_vk_fe_staging_alloc(dev, alloc_sz, 16u, 1ull, 4u, out_ref);
    if (!dst) return 0;

    vk_wire_dsl_hdr_t *hdr = (vk_wire_dsl_hdr_t *)dst;
    bs_mem_zero(NULL, hdr, sizeof(*hdr));
    hdr->dsl_id       = dsl_id;
    hdr->create_flags = ci ? (uint32_t)ci->flags : 0u;
    hdr->decl_count   = decl_cnt;
    hdr->imm_count    = 0u;

    vk_wire_dsl_decl_t *wd = (vk_wire_dsl_decl_t *)(dst + sizeof(vk_wire_dsl_hdr_t));
    vk_wire_dsl_imm_t  *wi = (vk_wire_dsl_imm_t *)(wd + decl_cnt);
    uint32_t di = 0u, ii = 0u;
    if (ci && ci->pBindings) {
        for (uint32_t i = 0u; i < ci->bindingCount; i++) {
            const VkDescriptorSetLayoutBinding *b = &ci->pBindings[i];
            VkDescriptorBindingFlags bf = (bfci && bfci->pBindingFlags && i < bfci->bindingCount)
                                            ? bfci->pBindingFlags[i] : 0u;
            if (b->descriptorCount == 0u && !(bf & VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT)) continue;
            bs_mem_zero(NULL, &wd[di], sizeof(wd[di]));
            wd[di].binding       = b->binding;
            wd[di].desc_type     = (uint32_t)b->descriptorType;
            wd[di].count         = b->descriptorCount;
            wd[di].stage_flags   = (uint32_t)b->stageFlags;
            wd[di].binding_flags = (uint32_t)bf;
            di++;
            if (include_imm && b->pImmutableSamplers &&
                (b->descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER ||
                 b->descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)) {
                for (uint32_t j = 0u; j < b->descriptorCount && ii < imm_cnt; j++) {
                    uint32_t sslot = 0u, sgen = 0u;
                    if (!bs_vk_fe_sampler_resolve(b->pImmutableSamplers[j], &sslot, &sgen)) continue;
                    wi[ii].binding    = b->binding;
                    wi[ii].array_elem = j;
                    wi[ii].desc_type  = (uint32_t)b->descriptorType;
                    wi[ii].smp_slot   = sslot;
                    wi[ii].smp_gen    = sgen;
                    wi[ii].reserved   = 0u;
                    ii++;
                }
            }
        }
    }
    hdr->imm_count = ii;
    return 1;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorSetLayout(VkDevice d, const VkDescriptorSetLayoutCreateInfo *ci,
                                                           const VkAllocationCallbacks *a, VkDescriptorSetLayout *l) {
    (void)a;
    if (!l) return VK_ERROR_INITIALIZATION_FAILED;
    *l = VK_NULL_HANDLE;
    vk_dsl_obj_t *dsl = (vk_dsl_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(vk_dsl_obj_t));
    if (!dsl) return VK_ERROR_OUT_OF_HOST_MEMORY;
    dsl->magic  = VK_DSL_MAGIC;
    dsl->dsl_id = bs_vk_fe_alloc_id(d, VK_ALLOC_ID_DSL);
    if (dsl->dsl_id == 0u) {
        dsl->magic = 0u;
        bs_mem_host_free(NULL, dsl);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    bs_vk_bulk_ref_t ref;
    if (!bs_vk_fe_dsl_stage_blob(d, ci, dsl->dsl_id, 1, NULL, &dsl->is_uab, &ref)) {
        vk_send_ds_ctrl(d, VK_DS_CTRL_DESTROY_DSL, dsl->dsl_id, 0u, 0u, NULL);
        dsl->magic = 0u;
        bs_mem_host_free(NULL, dsl);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    vk_send_ds_ctrl(d, VK_DS_CTRL_CREATE_DSL, dsl->dsl_id, 0u, 0u, &ref);
    *l = (VkDescriptorSetLayout)(uintptr_t)dsl;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorSetLayout(VkDevice d, VkDescriptorSetLayout l,
                                                        const VkAllocationCallbacks *a) {
    (void)a;
    vk_dsl_obj_t *dsl = (vk_dsl_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)l, VK_DSL_MAGIC);
    if (!dsl) return;
    if (dsl->dsl_id != 0u) vk_send_ds_ctrl(d, VK_DS_CTRL_DESTROY_DSL, dsl->dsl_id, 0u, 0u, NULL);
    dsl->magic = 0u;
    bs_mem_host_free(NULL, dsl);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorPool(VkDevice d, const VkDescriptorPoolCreateInfo *ci,
                                                      const VkAllocationCallbacks *a, VkDescriptorPool *p) {
    (void)a;
    if (!p) return VK_ERROR_INITIALIZATION_FAILED;
    *p = VK_NULL_HANDLE;
    vk_ans_cache_pkt_t ans;
    if (!bs_vk_fe_ask_cache_ok(d, VK_ASK_DESCPOOL_CREATE,
                               ci ? ci->maxSets : 0u, ci ? (uint32_t)ci->flags : 0u,
                               0ull, NULL, &ans) ||
        ans.entry_count == 0u) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    *p = (VkDescriptorPool)(uint64_t)ans.entry_count;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorPool(VkDevice d, VkDescriptorPool p, const VkAllocationCallbacks *a) {
    (void)a;
    uint32_t pool_id = (uint32_t)(uint64_t)p;
    if (pool_id != 0u) vk_send_ds_ctrl(d, VK_DS_CTRL_DESTROY_POOL, pool_id, 0u, 0u, NULL);
}

VKAPI_ATTR VkResult VKAPI_CALL vkAllocateDescriptorSets(VkDevice d, const VkDescriptorSetAllocateInfo *ai,
                                                        VkDescriptorSet *sets) {
    if (!ai || !sets) return VK_ERROR_OUT_OF_POOL_MEMORY;
    if (ai->descriptorSetCount == 0u) return VK_SUCCESS;
    uint32_t pool_id = (uint32_t)(uint64_t)ai->descriptorPool;
    if (!bs_vk_fe_dev_cli(d) || pool_id == 0u) return VK_ERROR_OUT_OF_POOL_MEMORY;

    const VkDescriptorSetVariableDescriptorCountAllocateInfo *vci =
        (const VkDescriptorSetVariableDescriptorCountAllocateInfo *)bs_vk_fe_find_pnext_const(
            ai->pNext, VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO);
    int has_var = (vci && vci->descriptorSetCount > 0u && vci->pDescriptorCounts) ? 1 : 0;

    uint32_t done = 0u;
    VkResult fail_res = VK_SUCCESS;
    while (done < ai->descriptorSetCount) {
        uint32_t chunk = ai->descriptorSetCount - done;
        if (chunk > VK_DS_ALLOC_INLINE_MAX) chunk = VK_DS_ALLOC_INLINE_MAX;
        uint64_t aux_u64 = 0ull;
        bs_vk_bulk_ref_t ref;
        const bs_vk_bulk_ref_t *ref_p = NULL;
        if (chunk == 1u) {
            uint32_t dslid = ai->pSetLayouts ? vk_dsl_handle_id(ai->pSetLayouts[done]) : 0u;
            uint32_t vcnt  = (has_var && done < vci->descriptorSetCount) ? vci->pDescriptorCounts[done] : 0u;
            aux_u64 = (uint64_t)dslid | (has_var ? ((uint64_t)vcnt << 32) : 0ull);
        } else {
            uint32_t words = has_var ? (chunk * 2u) : chunk;
            uint32_t bytes = (words * (uint32_t)sizeof(uint32_t) + 15u) & ~15u;
            uint32_t *dst = (uint32_t *)bs_vk_fe_staging_alloc(d, bytes, 16u, 1ull, 4u, &ref);
            if (!dst) { fail_res = VK_ERROR_OUT_OF_HOST_MEMORY; break; }
            for (uint32_t i = 0u; i < chunk; i++) {
                dst[i] = ai->pSetLayouts ? vk_dsl_handle_id(ai->pSetLayouts[done + i]) : 0u;
                if (has_var) dst[chunk + i] = ((done + i) < vci->descriptorSetCount) ? vci->pDescriptorCounts[done + i] : 0u;
            }
            ref_p = &ref;
        }
        vk_ans_ds_alloc_pkt_t ans;
        uint32_t req_arg1 = has_var ? (chunk | VK_DS_ALLOC_HAS_VAR_BIT) : chunk;
        if (!bs_vk_fe_ask_query(d, VK_ASK_DS_ALLOC, pool_id, req_arg1, aux_u64,
                                ref_p, &ans, (uint32_t)sizeof(ans))) {
            fail_res = VK_ERROR_OUT_OF_POOL_MEMORY;
            break;
        }
        if (ans.vk_result != 0 || ans.count != chunk) {
            fail_res = (ans.vk_result != 0) ? (VkResult)ans.vk_result : VK_ERROR_OUT_OF_POOL_MEMORY;
            break;
        }
        for (uint32_t i = 0u; i < chunk; i++) sets[done + i] = (VkDescriptorSet)(uint64_t)ans.ds_ids[i];
        done += chunk;
    }
    if (fail_res != VK_SUCCESS) {
        for (uint32_t i = 0u; i < done; i++) {
            uint32_t dsid = (uint32_t)(uint64_t)sets[i];
            sets[i] = VK_NULL_HANDLE;
            if (dsid != 0u) vk_send_ds_ctrl(d, VK_DS_CTRL_FREE_DS, dsid, pool_id, 0u, NULL);
        }
        return fail_res;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkFreeDescriptorSets(VkDevice d, VkDescriptorPool p, uint32_t c,
                                                    const VkDescriptorSet *sets) {
    uint32_t pool_id = (uint32_t)(uint64_t)p;
    if (!bs_vk_fe_dev_cli(d) || !sets) return VK_SUCCESS;
    for (uint32_t i = 0u; i < c; i++) {
        uint32_t dsid = (uint32_t)(uint64_t)sets[i];
        if (dsid != 0u) vk_send_ds_ctrl(d, VK_DS_CTRL_FREE_DS, dsid, pool_id, 0u, NULL);
    }
    return VK_SUCCESS;
}

static void vk_ds_flush_write_batch(VkDevice dev, const vk_ds_write_ent_t *ents, uint32_t ent_cnt,
                                    const uint8_t *iub_blob, uint32_t iub_bytes) {
    bs_vk_client_t *cli = bs_vk_fe_dev_cli(dev);
    if (!cli || ent_cnt == 0u) return;
    uint32_t ent_bytes = ent_cnt * (uint32_t)sizeof(vk_ds_write_ent_t);
    uint32_t tot_bytes = (ent_bytes + iub_bytes + 15u) & ~15u;
    bs_vk_bulk_ref_t ref;
    uint8_t *dst = (uint8_t *)bs_vk_fe_staging_alloc(dev, tot_bytes, 16u, 1ull, 4u, &ref);
    if (!dst) return;
    bs_mem_copy(NULL, dst, ent_bytes, ents, ent_bytes);
    if (iub_bytes > 0u && iub_blob) bs_mem_copy(NULL, dst + ent_bytes, iub_bytes, iub_blob, iub_bytes);
    if (iub_bytes > 0u) {
        vk_ds_write_ent_t *de = (vk_ds_write_ent_t *)dst;
        for (uint32_t k = 0u; k < ent_cnt; k++) {
            if (de[k].desc_type == (uint32_t)VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK) {
                de[k].gen += ent_bytes;
            }
        }
    }
    vk_ds_update_pkt_t up;
    bs_mem_zero(NULL, &up, sizeof(up));
    up.entry_count = ent_cnt;
    up.total_bytes = tot_bytes;
    up.data_ref    = ref;
    (void)bs_vk_client_send_pkt(cli, VK_KIND_DS_UPDATE, &up, (uint32_t)sizeof(up));
}

static void vk_ds_pack_buf_entry(vk_ds_write_ent_t *e, const VkDescriptorBufferInfo *bi) {
    uint32_t bslot = 0u, bgen = 0u, bsz = 0u;
    uint32_t boff = (uint32_t)bi->offset;
    VkDeviceSize r = bi->range;
    if (!bs_vk_fe_buf_resolve(bi->buffer, &bslot, &bgen, &bsz)) {
        e->flags |= VK_DS_WRITE_FLAG_EXPLICIT_NULL;
        return;
    }
    e->slot           = bslot;
    e->gen            = bgen;
    e->buf_offset     = boff;
    e->buf_total_size = bsz;
    e->buf_range      = (r == VK_WHOLE_SIZE)
                            ? 0xFFFFFFFFu
                            : ((r > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)r);
}

static void vk_ds_pack_as_entry(vk_ds_write_ent_t *e, const void *pNext, uint32_t j) {
    const VkWriteDescriptorSetAccelerationStructureKHR *was =
        (const VkWriteDescriptorSetAccelerationStructureKHR *)bs_vk_fe_find_pnext_const(
            pNext, VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR);
    if (was && was->pAccelerationStructures && j < was->accelerationStructureCount) {
        uint32_t as_slot = 0u, as_gen = 0u;
        bs_vk_fe_as_unpack(was->pAccelerationStructures[j], &as_slot, &as_gen);
        if (as_slot != 0u) { e->slot = as_slot; e->gen = as_gen; }
        else               { e->flags |= VK_DS_WRITE_FLAG_EXPLICIT_NULL; }
    }
}

void bs_vk_fe_ds_pack_write_entry(vk_ds_write_ent_t *e, const VkWriteDescriptorSet *w,
                                  uint32_t ds_id, uint32_t j) {
    bs_mem_zero(NULL, e, sizeof(*e));
    e->ds_id      = ds_id;
    e->binding    = w->dstBinding;
    e->array_elem = w->dstArrayElement + j;
    e->desc_type  = (uint32_t)w->descriptorType;
    switch (w->descriptorType) {
        case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
            if (w->pImageInfo) {
                uint32_t iv_id = (uint32_t)(uintptr_t)w->pImageInfo[j].imageView;
                if (iv_id != 0u) { e->slot = iv_id; e->gen = 1u; }
                else             { e->flags |= VK_DS_WRITE_FLAG_EXPLICIT_NULL; }
                if (w->pImageInfo[j].sampler != VK_NULL_HANDLE) {
                    uint32_t sslot = 0u, sgen = 0u;
                    if (bs_vk_fe_sampler_resolve(w->pImageInfo[j].sampler, &sslot, &sgen)) {
                        e->smp_slot = sslot; e->smp_gen = sgen;
                        e->flags |= VK_DS_WRITE_FLAG_HAS_SAMPLER;
                    }
                }
            }
            break;
        case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
        case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
        case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
            if (w->pImageInfo) {
                uint32_t iv_id = (uint32_t)(uintptr_t)w->pImageInfo[j].imageView;
                if (iv_id != 0u) { e->slot = iv_id; e->gen = 1u; }
                else             { e->flags |= VK_DS_WRITE_FLAG_EXPLICIT_NULL; }
            }
            break;
        case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
        case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
            if (w->pTexelBufferView) {
                uint32_t bv_id = (uint32_t)(uintptr_t)w->pTexelBufferView[j];
                if (bv_id != 0u) { e->slot = bv_id; e->gen = 1u; }
                else             { e->flags |= VK_DS_WRITE_FLAG_EXPLICIT_NULL; }
            }
            break;
        case VK_DESCRIPTOR_TYPE_SAMPLER:
            if (w->pImageInfo) {
                uint32_t sslot = 0u, sgen = 0u;
                if (bs_vk_fe_sampler_resolve(w->pImageInfo[j].sampler, &sslot, &sgen)) {
                    e->slot = sslot; e->gen = sgen;
                    e->smp_slot = sslot; e->smp_gen = sgen;
                    e->flags |= VK_DS_WRITE_FLAG_HAS_SAMPLER;
                } else if (w->pImageInfo[j].sampler == VK_NULL_HANDLE) {
                    e->flags |= VK_DS_WRITE_FLAG_EXPLICIT_NULL;
                }
            }
            break;
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:
            if (w->pBufferInfo) vk_ds_pack_buf_entry(e, &w->pBufferInfo[j]);
            break;
        case VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR:
            vk_ds_pack_as_entry(e, w->pNext, j);
            break;
        default:
            break;
    }
}

static void vk_ds_dispatch_writes(VkDevice d, uint32_t wc, const VkWriteDescriptorSet *w) {
    vk_ds_write_ent_t batch_stack[256];
    uint8_t           iub_stack[2048];
    uint32_t bcnt = 0u, iub_len = 0u;

    for (uint32_t i = 0u; i < wc; i++) {
        uint32_t ds_id = (uint32_t)(uint64_t)w[i].dstSet;
        if (ds_id == 0u) continue;
        if (w[i].descriptorType == VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK) {
            const VkWriteDescriptorSetInlineUniformBlock *wiub =
                (const VkWriteDescriptorSetInlineUniformBlock *)bs_vk_fe_find_pnext_const(
                    w[i].pNext, VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_INLINE_UNIFORM_BLOCK);
            if (wiub && wiub->pData && wiub->dataSize > 0u) {
                uint32_t sz = wiub->dataSize;
                if (sz > sizeof(iub_stack)) {
                    if (bcnt > 0u) {
                        vk_ds_flush_write_batch(d, batch_stack, bcnt, iub_stack, iub_len);
                        bcnt = 0u; iub_len = 0u;
                    }
                    vk_ds_write_ent_t big_e;
                    bs_mem_zero(NULL, &big_e, sizeof(big_e));
                    big_e.ds_id      = ds_id;
                    big_e.binding    = w[i].dstBinding;
                    big_e.array_elem = w[i].dstArrayElement;
                    big_e.desc_type  = (uint32_t)VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK;
                    big_e.slot       = sz;
                    vk_ds_flush_write_batch(d, &big_e, 1u, (const uint8_t *)wiub->pData, sz);
                    continue;
                }
                if (bcnt >= 256u || iub_len + sz > sizeof(iub_stack)) {
                    vk_ds_flush_write_batch(d, batch_stack, bcnt, iub_stack, iub_len);
                    bcnt = 0u; iub_len = 0u;
                }
                vk_ds_write_ent_t *e = &batch_stack[bcnt++];
                bs_mem_zero(NULL, e, sizeof(*e));
                e->ds_id      = ds_id;
                e->binding    = w[i].dstBinding;
                e->array_elem = w[i].dstArrayElement;
                e->desc_type  = (uint32_t)VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK;
                e->slot       = sz;
                e->gen        = iub_len;
                bs_mem_copy(NULL, iub_stack + iub_len, sz, wiub->pData, sz);
                iub_len += sz;
            }
            continue;
        }
        uint32_t dcnt = w[i].descriptorCount;
        for (uint32_t j = 0u; j < dcnt; j++) {
            if (bcnt >= 256u) {
                vk_ds_flush_write_batch(d, batch_stack, bcnt, iub_stack, iub_len);
                bcnt = 0u; iub_len = 0u;
            }
            bs_vk_fe_ds_pack_write_entry(&batch_stack[bcnt++], &w[i], ds_id, j);
        }
    }
    if (bcnt > 0u) vk_ds_flush_write_batch(d, batch_stack, bcnt, iub_stack, iub_len);
}

static void vk_ds_dispatch_copies(VkDevice d, uint32_t cc, const VkCopyDescriptorSet *c) {
    uint32_t alloc_sz = (uint32_t)((cc * sizeof(vk_wire_ds_copy_t) + 15u) & ~15u);
    bs_vk_bulk_ref_t ref;
    vk_wire_ds_copy_t *dst = (vk_wire_ds_copy_t *)bs_vk_fe_staging_alloc(d, alloc_sz, 16u, 1ull, 4u, &ref);
    if (!dst) return;
    uint32_t valid_cc = 0u;
    for (uint32_t i = 0u; i < cc; i++) {
        uint32_t sds_id = (uint32_t)(uint64_t)c[i].srcSet;
        uint32_t dds_id = (uint32_t)(uint64_t)c[i].dstSet;
        if (sds_id == 0u || dds_id == 0u || c[i].descriptorCount == 0u) continue;
        vk_wire_ds_copy_t *out = &dst[valid_cc++];
        out->src_ds_id      = sds_id;
        out->dst_ds_id      = dds_id;
        out->src_binding    = c[i].srcBinding;
        out->src_array_elem = c[i].srcArrayElement;
        out->dst_binding    = c[i].dstBinding;
        out->dst_array_elem = c[i].dstArrayElement;
        out->count          = c[i].descriptorCount;
        out->reserved       = 0u;
    }
    if (valid_cc > 0u) vk_send_ds_ctrl(d, VK_DS_CTRL_COPY_DS, 0u, 0u, valid_cc, &ref);
}

VKAPI_ATTR void VKAPI_CALL vkUpdateDescriptorSets(VkDevice d, uint32_t wc, const VkWriteDescriptorSet *w,
                                                  uint32_t cc, const VkCopyDescriptorSet *c) {
    if (cc > 0u) VK_TRACE("vkUpdateDescriptorSets COPY cc=%u", cc);
    if (!bs_vk_fe_dev_cli(d)) return;
    if (wc > 0u && w) vk_ds_dispatch_writes(d, wc, w);
    if (cc > 0u && c) vk_ds_dispatch_copies(d, cc, c);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreatePipelineLayout(VkDevice d, const VkPipelineLayoutCreateInfo *ci,
                                                      const VkAllocationCallbacks *a, VkPipelineLayout *l) {
    (void)a;
    if (!l) return VK_ERROR_INITIALIZATION_FAILED;
    *l = VK_NULL_HANDLE;
    vk_pipe_layout_obj_t *pl = (vk_pipe_layout_obj_t *)bs_mem_host_calloc(NULL, 1u, sizeof(vk_pipe_layout_obj_t));
    if (!pl) return VK_ERROR_OUT_OF_HOST_MEMORY;
    pl->magic     = VK_PL_MAGIC;
    pl->ref_count = 1u;
    pl->pl_id     = bs_vk_fe_alloc_id(d, VK_ALLOC_ID_PL);
    if (pl->pl_id == 0u) {
        pl->magic = 0u;
        bs_mem_host_free(NULL, pl);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    if (bs_vk_fe_dev_cli(d)) {
        bs_vk_bulk_ref_t ref;
        uint32_t alloc_sz = (uint32_t)((sizeof(vk_wire_pl_t) + 15u) & ~15u);
        vk_wire_pl_t *wp = (vk_wire_pl_t *)bs_vk_fe_staging_alloc(d, alloc_sz, 16u, 1ull, 4u, &ref);
        if (!wp) {
            vk_send_ds_ctrl(d, VK_DS_CTRL_DESTROY_PL, pl->pl_id, 0u, 0u, NULL);
            pl->magic = 0u;
            bs_mem_host_free(NULL, pl);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        bs_mem_zero(NULL, wp, sizeof(*wp));
        wp->pl_id = pl->pl_id;
        uint32_t sc = (ci && ci->pSetLayouts) ? ci->setLayoutCount : 0u;
        if (sc > 8u) sc = 8u;
        wp->set_count = sc;
        for (uint32_t si = 0u; si < sc; si++) wp->dsl_ids[si] = vk_dsl_handle_id(ci->pSetLayouts[si]);
        vk_send_ds_ctrl(d, VK_DS_CTRL_CREATE_PL, pl->pl_id, 0u, sc, &ref);
    }
    *l = (VkPipelineLayout)(uintptr_t)pl;
    return VK_SUCCESS;
}

static void vk_pipe_layout_release_obj(VkDevice d, vk_pipe_layout_obj_t *pl) {
    if (!pl) return;
    if (__atomic_sub_fetch(&pl->ref_count, 1u, __ATOMIC_ACQ_REL) != 0u) return;
    if (pl->pl_id != 0u && bs_vk_fe_dev_cli(d)) {
        vk_send_ds_ctrl(d, VK_DS_CTRL_DESTROY_PL, pl->pl_id, 0u, 0u, NULL);
    }
    pl->magic = 0u;
    bs_mem_host_free(NULL, pl);
}

VKAPI_ATTR void VKAPI_CALL vkDestroyPipelineLayout(VkDevice d, VkPipelineLayout l, const VkAllocationCallbacks *a) {
    (void)a;
    vk_pipe_layout_obj_t *pl =
        (vk_pipe_layout_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)l, VK_PL_MAGIC);
    if (!pl) return;
    if (__atomic_exchange_n(&pl->app_destroyed, 1u, __ATOMIC_ACQ_REL) != 0u) return;
    vk_pipe_layout_release_obj(d, pl);
}

VKAPI_ATTR VkResult VKAPI_CALL vkResetDescriptorPool(VkDevice d, VkDescriptorPool p, VkDescriptorPoolResetFlags f) {
    (void)f;
    uint32_t pool_id = (uint32_t)(uint64_t)p;
    if (pool_id != 0u) vk_send_ds_ctrl(d, VK_DS_CTRL_RESET_POOL, pool_id, 0u, 0u, NULL);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkGetRenderAreaGranularity(VkDevice d, VkRenderPass rp, VkExtent2D *g) {
    (void)rp;
    bs_vk_fe_dev_render_area_granularity(d, g);
}

uint32_t bs_vk_fe_pipe_layout_id(VkPipelineLayout layout) {
    const vk_pipe_layout_obj_t *pl =
        (const vk_pipe_layout_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)layout, VK_PL_MAGIC);
    return pl ? pl->pl_id : 0u;
}

uint32_t bs_vk_fe_pipe_layout_retain(VkPipelineLayout layout) {
    vk_pipe_layout_obj_t *pl =
        (vk_pipe_layout_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)layout, VK_PL_MAGIC);
    if (!pl) return 0u;
    __atomic_fetch_add(&pl->ref_count, 1u, __ATOMIC_RELAXED);
    return pl->pl_id;
}

void bs_vk_fe_pipe_layout_release(VkDevice d, VkPipelineLayout layout) {
    vk_pipe_layout_obj_t *pl =
        (vk_pipe_layout_obj_t *)bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)layout, VK_PL_MAGIC);
    if (pl) vk_pipe_layout_release_obj(d, pl);
}
