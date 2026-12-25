/*
 * Blacksmith/wine/vk_pe/bs_vk_fe_debug.c
 * Standalone VK_EXT_debug_utils (v2) implementation for Win32 PE & Darwin ICD.
 *
 * Owns opaque per-instance messenger registry and per-device object-name/tag/label
 * state via DIP substate slots (BS_VK_FE_INST_SUB_DBG / BS_VK_FE_DEV_SUB_DBG).
 * Zero mutable globals, 100% bs_mem_ops-backed, zero silent stubs.
 */
#include "bs_vk_fe_core.h"
#include "bs_vk_fe_cmdbuf.h"
#include "bs_vk_os.h"
#include "bs_vk_wsi.h"
#include "bs_bellows_mem_ops.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define VK_TRACE(...) bs_vk_wsi_tracef(__VA_ARGS__)

#define VK_DBG_MESSENGER_MAGIC 0x4442474Du
#define VK_DBG_REPORT_MAGIC    0x44424752u
#define VK_DBG_MAX_SNAP        32u
#define VK_DBG_MAX_OBJECTS     64u
#define VK_DBG_NAME_CAP        64u
#define VK_DBG_TAG_CAP         64u
#define VK_DBG_LABEL_DEPTH     16u

typedef struct vk_dbg_messenger_node {
    uint32_t                             magic;
    uint32_t                             in_flight;
    uint8_t                              removing;
    VkDebugUtilsMessageSeverityFlagsEXT  severity;
    VkDebugUtilsMessageTypeFlagsEXT      types;
    PFN_vkDebugUtilsMessengerCallbackEXT callback;
    void                                *user_data;
    struct vk_dbg_messenger_node        *next;
} vk_dbg_messenger_node_t;

_Static_assert(offsetof(vk_dbg_messenger_node_t, magic) == 0u,
               "vk_dbg_messenger_node_t.magic must sit at offset 0");

typedef struct vk_dbg_report_node {
    uint32_t                     magic;
    uint32_t                     in_flight;
    uint8_t                      removing;
    VkDebugReportFlagsEXT        flags;
    PFN_vkDebugReportCallbackEXT callback;
    void                        *user_data;
    struct vk_dbg_report_node   *next;
} vk_dbg_report_node_t;

_Static_assert(offsetof(vk_dbg_report_node_t, magic) == 0u,
               "vk_dbg_report_node_t.magic must sit at offset 0");

typedef struct vk_dbg_inst_state {
    bs_vk_mutex_t            lock;
    bs_vk_cond_t             cv;
    vk_dbg_messenger_node_t *head;
    uint32_t                 count;
    vk_dbg_report_node_t    *rep_head;
    uint32_t                 rep_count;
} vk_dbg_inst_state_t;

typedef struct vk_dbg_obj_entry {
    uint32_t obj_type;
    uint64_t obj_handle;
    char     name[VK_DBG_NAME_CAP];
    uint64_t tag_name;
    uint32_t tag_size;
    uint8_t  tag_data[VK_DBG_TAG_CAP];
} vk_dbg_obj_entry_t;

typedef struct vk_dbg_label_slot {
    char  name[VK_DBG_NAME_CAP];
    float color[4];
} vk_dbg_label_slot_t;

typedef struct vk_dbg_dev_state {
    bs_vk_mutex_t       lock;
    uint32_t            obj_count;
    uint32_t            obj_evict;
    vk_dbg_obj_entry_t  objs[VK_DBG_MAX_OBJECTS];
    uint32_t            queue_depth;
    uint32_t            cmd_depth;
    uint64_t            queue_inserts;
    uint64_t            cmd_inserts;
    vk_dbg_label_slot_t queue_labels[VK_DBG_LABEL_DEPTH];
    vk_dbg_label_slot_t cmd_labels[VK_DBG_LABEL_DEPTH];
    vk_dbg_label_slot_t last_queue_label;
    vk_dbg_label_slot_t last_cmd_label;
} vk_dbg_dev_state_t;

static void *vk_dbg_inst_ctor(void) {
    vk_dbg_inst_state_t *st = (vk_dbg_inst_state_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*st));
    if (st) { bs_vk_mutex_init(&st->lock); bs_vk_cond_init(&st->cv); }
    return st;
}

static void vk_dbg_inst_dtor(void *p) {
    vk_dbg_inst_state_t *st = (vk_dbg_inst_state_t *)p;
    if (!st) return;
    bs_vk_mutex_lock(&st->lock);
    vk_dbg_messenger_node_t *cur = st->head;
    vk_dbg_report_node_t    *rc  = st->rep_head;
    st->head      = NULL;
    st->count     = 0u;
    st->rep_head  = NULL;
    st->rep_count = 0u;
    bs_vk_mutex_unlock(&st->lock);
    while (cur) {
        vk_dbg_messenger_node_t *next = cur->next;
        cur->magic = 0u;
        bs_mem_host_free(NULL, cur);
        cur = next;
    }
    while (rc) {
        vk_dbg_report_node_t *next = rc->next;
        rc->magic = 0u;
        bs_mem_host_free(NULL, rc);
        rc = next;
    }
    bs_vk_cond_destroy(&st->cv);
    bs_vk_mutex_destroy(&st->lock);
    bs_mem_host_free(NULL, st);
}

static vk_dbg_inst_state_t *vk_dbg_inst_state(VkInstance inst) {
    return (vk_dbg_inst_state_t *)bs_vk_fe_inst_substate(
        inst, BS_VK_FE_INST_SUB_DBG, vk_dbg_inst_ctor, vk_dbg_inst_dtor);
}

static void *vk_dbg_dev_ctor(void) {
    vk_dbg_dev_state_t *st = (vk_dbg_dev_state_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*st));
    if (st) bs_vk_mutex_init(&st->lock);
    return st;
}

static void vk_dbg_dev_dtor(void *p) {
    vk_dbg_dev_state_t *st = (vk_dbg_dev_state_t *)p;
    if (!st) return;
    bs_vk_mutex_destroy(&st->lock);
    bs_mem_host_free(NULL, st);
}

static vk_dbg_dev_state_t *vk_dbg_dev_state(VkDevice dev) {
    return (vk_dbg_dev_state_t *)bs_vk_fe_dev_substate(
        dev, BS_VK_FE_DEV_SUB_DBG, vk_dbg_dev_ctor, vk_dbg_dev_dtor);
}

static void vk_dbg_copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    if (n > 0u) (void)bs_mem_copy(NULL, dst, cap, src, n);
    dst[n] = '\0';
}

static void vk_dbg_fill_label(vk_dbg_label_slot_t *dst, const VkDebugUtilsLabelEXT *src) {
    if (!dst) return;
    bs_mem_zero(NULL, dst, sizeof(*dst));
    if (!src) return;
    vk_dbg_copy_str(dst->name, sizeof(dst->name), src->pLabelName);
    (void)bs_mem_copy(NULL, dst->color, sizeof(dst->color), src->color, sizeof(src->color));
}

static vk_dbg_obj_entry_t *vk_dbg_find_or_alloc_obj_locked(vk_dbg_dev_state_t *st,
                                                           VkObjectType obj_type,
                                                           uint64_t obj_handle) {
    for (uint32_t i = 0u; i < st->obj_count; i++) {
        if (st->objs[i].obj_type == (uint32_t)obj_type &&
            st->objs[i].obj_handle == obj_handle) {
            return &st->objs[i];
        }
    }
    uint32_t idx = (st->obj_count < VK_DBG_MAX_OBJECTS)
                       ? st->obj_count++
                       : (st->obj_evict++ % VK_DBG_MAX_OBJECTS);
    vk_dbg_obj_entry_t *e = &st->objs[idx];
    bs_mem_zero(NULL, e, sizeof(*e));
    e->obj_type   = (uint32_t)obj_type;
    e->obj_handle = obj_handle;
    return e;
}

/* ============================================================================
 * Instance-Scoped Messengers
 * ============================================================================ */
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDebugUtilsMessengerEXT(
    VkInstance instance,
    const VkDebugUtilsMessengerCreateInfoEXT *pCreateInfo,
    const VkAllocationCallbacks *pAllocator,
    VkDebugUtilsMessengerEXT *pMessenger) {
    (void)pAllocator;
    if (pMessenger) *pMessenger = VK_NULL_HANDLE;
    if (!instance || !pCreateInfo || !pCreateInfo->pfnUserCallback || !pMessenger) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    vk_dbg_inst_state_t *st = vk_dbg_inst_state(instance);
    if (!st) return VK_ERROR_OUT_OF_HOST_MEMORY;
    vk_dbg_messenger_node_t *node = (vk_dbg_messenger_node_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*node));
    if (!node) return VK_ERROR_OUT_OF_HOST_MEMORY;
    node->magic     = VK_DBG_MESSENGER_MAGIC;
    node->severity  = pCreateInfo->messageSeverity;
    node->types     = pCreateInfo->messageType;
    node->callback  = pCreateInfo->pfnUserCallback;
    node->user_data = pCreateInfo->pUserData;
    bs_vk_mutex_lock(&st->lock);
    node->next = st->head;
    st->head   = node;
    st->count++;
    uint32_t total = st->count;
    bs_vk_mutex_unlock(&st->lock);
    *pMessenger = (VkDebugUtilsMessengerEXT)(uintptr_t)node;
    VK_TRACE("vkCreateDebugUtilsMessengerEXT sev=0x%x type=0x%x count=%u",
             (unsigned)node->severity, (unsigned)node->types, total);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyDebugUtilsMessengerEXT(
    VkInstance instance,
    VkDebugUtilsMessengerEXT messenger,
    const VkAllocationCallbacks *pAllocator) {
    (void)pAllocator;
    if (!instance || messenger == VK_NULL_HANDLE) return;
    vk_dbg_inst_state_t *st = vk_dbg_inst_state(instance);
    if (!st) return;
    vk_dbg_messenger_node_t *target = (vk_dbg_messenger_node_t *)(uintptr_t)messenger;
    vk_dbg_messenger_node_t *found  = NULL;
    bs_vk_mutex_lock(&st->lock);
    vk_dbg_messenger_node_t *hit = NULL;
    for (vk_dbg_messenger_node_t *c = st->head; c; c = c->next) {
        if (c == target) { hit = c; c->removing = 1u; break; }
    }
    while (hit && hit->in_flight > 0u) {
        (void)bs_vk_cond_timedwait_ms(&st->cv, &st->lock, BS_VK_OS_WAIT_INFINITE);
    }
    vk_dbg_messenger_node_t **pp = &st->head;
    while (hit && *pp) {
        if (*pp == hit) { found = *pp; *pp = found->next; if (st->count > 0u) st->count--; break; }
        pp = &(*pp)->next;
    }
    bs_vk_mutex_unlock(&st->lock);
    if (found && bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)found, VK_DBG_MESSENGER_MAGIC)) {
        found->magic = 0u;
        bs_mem_host_free(NULL, found);
        VK_TRACE("vkDestroyDebugUtilsMessengerEXT destroyed");
    }
}

VKAPI_ATTR void VKAPI_CALL vkSubmitDebugUtilsMessageEXT(
    VkInstance instance,
    VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
    VkDebugUtilsMessageTypeFlagsEXT messageTypes,
    const VkDebugUtilsMessengerCallbackDataEXT *pCallbackData) {
    if (!instance || !pCallbackData) return;
    vk_dbg_inst_state_t *st = vk_dbg_inst_state(instance);
    vk_dbg_messenger_node_t *snap_s[VK_DBG_MAX_SNAP];
    vk_dbg_messenger_node_t **snap = snap_s;
    uint32_t snap_n = 0u, snap_cap = VK_DBG_MAX_SNAP;
    if (st) {
        bs_vk_mutex_lock(&st->lock);
        if (st->count > snap_cap) {
            vk_dbg_messenger_node_t **dyn = (vk_dbg_messenger_node_t **)bs_mem_host_alloc(NULL, (size_t)st->count * sizeof(*dyn), 16u);
            if (dyn) { snap = dyn; snap_cap = st->count; }
        }
        for (vk_dbg_messenger_node_t *cur = st->head; cur && snap_n < snap_cap; cur = cur->next) {
            if (!cur->removing && (cur->severity & (VkDebugUtilsMessageSeverityFlagsEXT)messageSeverity) != 0u &&
                (cur->types & messageTypes) != 0u && cur->callback) {
                cur->in_flight++;
                snap[snap_n++] = cur;
            }
        }
        bs_vk_mutex_unlock(&st->lock);
    }
    for (uint32_t i = 0u; i < snap_n; i++) {
        (void)snap[i]->callback(messageSeverity, messageTypes, pCallbackData, snap[i]->user_data);
    }
    if (st && snap_n > 0u) {
        bs_vk_mutex_lock(&st->lock);
        int wake = 0;
        for (uint32_t i = 0u; i < snap_n; i++) {
            if (snap[i]->in_flight > 0u) snap[i]->in_flight--;
            if (snap[i]->removing && snap[i]->in_flight == 0u) wake = 1;
        }
        bs_vk_mutex_unlock(&st->lock);
        if (wake) bs_vk_cond_broadcast(&st->cv);
    }
    if (snap != snap_s) bs_mem_host_free(NULL, snap);
    const char *id_name = pCallbackData->pMessageIdName ? pCallbackData->pMessageIdName : "-";
    const char *msg     = pCallbackData->pMessage ? pCallbackData->pMessage : "";
    if ((messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0u) {
        bs_vk_fe_nibbler_emit_inst(instance, VK_FE_NIB_DEBUG_ERR, VK_FE_OP_DEBUG_UTILS_MSG,
                                   (uint32_t)pCallbackData->messageIdNumber, (uint32_t)messageTypes,
                                   (uint32_t)messageSeverity);
    } else if ((messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0u) {
        bs_vk_fe_nibbler_emit_inst(instance, VK_FE_NIB_DEBUG_WARN, VK_FE_OP_DEBUG_UTILS_MSG,
                                   (uint32_t)pCallbackData->messageIdNumber, (uint32_t)messageTypes,
                                   (uint32_t)messageSeverity);
    }
    VK_TRACE("vkSubmitDebugUtilsMessageEXT sev=0x%x [%s] %s", (unsigned)messageSeverity, id_name, msg);
}

/* ============================================================================
 * Device Object Naming & Tagging
 * ============================================================================ */
VKAPI_ATTR VkResult VKAPI_CALL vkSetDebugUtilsObjectNameEXT(
    VkDevice device, const VkDebugUtilsObjectNameInfoEXT *pNameInfo) {
    if (!device || !pNameInfo || pNameInfo->objectType == VK_OBJECT_TYPE_UNKNOWN || pNameInfo->objectHandle == 0ull) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    vk_dbg_dev_state_t *st = vk_dbg_dev_state(device);
    if (!st) return VK_ERROR_OUT_OF_HOST_MEMORY;
    bs_vk_mutex_lock(&st->lock);
    vk_dbg_obj_entry_t *e = vk_dbg_find_or_alloc_obj_locked(st, pNameInfo->objectType, pNameInfo->objectHandle);
    vk_dbg_copy_str(e->name, sizeof(e->name), pNameInfo->pObjectName);
    bs_vk_mutex_unlock(&st->lock);
    VK_TRACE("vkSetDebugUtilsObjectNameEXT type=%u handle=0x%llx name=%s",
             (unsigned)pNameInfo->objectType,
             (unsigned long long)pNameInfo->objectHandle,
             pNameInfo->pObjectName ? pNameInfo->pObjectName : "");
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkSetDebugUtilsObjectTagEXT(
    VkDevice device, const VkDebugUtilsObjectTagInfoEXT *pTagInfo) {
    if (!device || !pTagInfo || pTagInfo->objectType == VK_OBJECT_TYPE_UNKNOWN ||
        pTagInfo->objectHandle == 0ull || (pTagInfo->tagSize > 0u && !pTagInfo->pTag)) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    vk_dbg_dev_state_t *st = vk_dbg_dev_state(device);
    if (!st) return VK_ERROR_OUT_OF_HOST_MEMORY;
    size_t copy_n = (pTagInfo->tagSize < VK_DBG_TAG_CAP) ? pTagInfo->tagSize : VK_DBG_TAG_CAP;
    bs_vk_mutex_lock(&st->lock);
    vk_dbg_obj_entry_t *e = vk_dbg_find_or_alloc_obj_locked(st, pTagInfo->objectType, pTagInfo->objectHandle);
    e->tag_name = pTagInfo->tagName;
    e->tag_size = (uint32_t)pTagInfo->tagSize;
    bs_mem_zero(NULL, e->tag_data, sizeof(e->tag_data));
    if (copy_n > 0u) (void)bs_mem_copy(NULL, e->tag_data, sizeof(e->tag_data), pTagInfo->pTag, copy_n);
    bs_vk_mutex_unlock(&st->lock);
    VK_TRACE("vkSetDebugUtilsObjectTagEXT type=%u handle=0x%llx tag=0x%llx size=%llu",
             (unsigned)pTagInfo->objectType,
             (unsigned long long)pTagInfo->objectHandle,
             (unsigned long long)pTagInfo->tagName,
             (unsigned long long)pTagInfo->tagSize);
    return VK_SUCCESS;
}

/* ============================================================================
 * Queue & CommandBuffer Debug Labels
 * ============================================================================ */
VKAPI_ATTR void VKAPI_CALL vkQueueBeginDebugUtilsLabelEXT(
    VkQueue queue, const VkDebugUtilsLabelEXT *pLabelInfo) {
    VkDevice dev = bs_vk_fe_queue_dev(queue);
    vk_dbg_dev_state_t *st = dev ? vk_dbg_dev_state(dev) : NULL;
    if (!st) return;
    bs_vk_mutex_lock(&st->lock);
    if (st->queue_depth < VK_DBG_LABEL_DEPTH) {
        vk_dbg_fill_label(&st->queue_labels[st->queue_depth], pLabelInfo);
    }
    st->queue_depth++;
    uint32_t depth = st->queue_depth;
    bs_vk_mutex_unlock(&st->lock);
    VK_TRACE("vkQueueBeginDebugUtilsLabelEXT depth=%u label=%s",
             depth, (pLabelInfo && pLabelInfo->pLabelName) ? pLabelInfo->pLabelName : "");
}

VKAPI_ATTR void VKAPI_CALL vkQueueEndDebugUtilsLabelEXT(VkQueue queue) {
    VkDevice dev = bs_vk_fe_queue_dev(queue);
    vk_dbg_dev_state_t *st = dev ? vk_dbg_dev_state(dev) : NULL;
    if (!st) return;
    bs_vk_mutex_lock(&st->lock);
    if (st->queue_depth > 0u) st->queue_depth--;
    uint32_t depth = st->queue_depth;
    bs_vk_mutex_unlock(&st->lock);
    VK_TRACE("vkQueueEndDebugUtilsLabelEXT depth=%u", depth);
}

VKAPI_ATTR void VKAPI_CALL vkQueueInsertDebugUtilsLabelEXT(
    VkQueue queue, const VkDebugUtilsLabelEXT *pLabelInfo) {
    VkDevice dev = bs_vk_fe_queue_dev(queue);
    vk_dbg_dev_state_t *st = dev ? vk_dbg_dev_state(dev) : NULL;
    if (!st) return;
    bs_vk_mutex_lock(&st->lock);
    vk_dbg_fill_label(&st->last_queue_label, pLabelInfo);
    st->queue_inserts++;
    bs_vk_mutex_unlock(&st->lock);
    VK_TRACE("vkQueueInsertDebugUtilsLabelEXT label=%s",
             (pLabelInfo && pLabelInfo->pLabelName) ? pLabelInfo->pLabelName : "");
}

VKAPI_ATTR void VKAPI_CALL vkCmdBeginDebugUtilsLabelEXT(
    VkCommandBuffer commandBuffer, const VkDebugUtilsLabelEXT *pLabelInfo) {
    VkDevice dev = bs_vk_fe_cmdbuf_dev(commandBuffer);
    vk_dbg_dev_state_t *st = dev ? vk_dbg_dev_state(dev) : NULL;
    if (!st) return;
    bs_vk_mutex_lock(&st->lock);
    if (st->cmd_depth < VK_DBG_LABEL_DEPTH) {
        vk_dbg_fill_label(&st->cmd_labels[st->cmd_depth], pLabelInfo);
    }
    st->cmd_depth++;
    uint32_t depth = st->cmd_depth;
    bs_vk_mutex_unlock(&st->lock);
    VK_TRACE("vkCmdBeginDebugUtilsLabelEXT depth=%u label=%s",
             depth, (pLabelInfo && pLabelInfo->pLabelName) ? pLabelInfo->pLabelName : "");
}

VKAPI_ATTR void VKAPI_CALL vkCmdEndDebugUtilsLabelEXT(VkCommandBuffer commandBuffer) {
    VkDevice dev = bs_vk_fe_cmdbuf_dev(commandBuffer);
    vk_dbg_dev_state_t *st = dev ? vk_dbg_dev_state(dev) : NULL;
    if (!st) return;
    bs_vk_mutex_lock(&st->lock);
    if (st->cmd_depth > 0u) st->cmd_depth--;
    uint32_t depth = st->cmd_depth;
    bs_vk_mutex_unlock(&st->lock);
    VK_TRACE("vkCmdEndDebugUtilsLabelEXT depth=%u", depth);
}

VKAPI_ATTR void VKAPI_CALL vkCmdInsertDebugUtilsLabelEXT(
    VkCommandBuffer commandBuffer, const VkDebugUtilsLabelEXT *pLabelInfo) {
    VkDevice dev = bs_vk_fe_cmdbuf_dev(commandBuffer);
    vk_dbg_dev_state_t *st = dev ? vk_dbg_dev_state(dev) : NULL;
    if (!st) return;
    bs_vk_mutex_lock(&st->lock);
    vk_dbg_fill_label(&st->last_cmd_label, pLabelInfo);
    st->cmd_inserts++;
    bs_vk_mutex_unlock(&st->lock);
    VK_TRACE("vkCmdInsertDebugUtilsLabelEXT label=%s",
             (pLabelInfo && pLabelInfo->pLabelName) ? pLabelInfo->pLabelName : "");
}

/* ============================================================================
 * VK_EXT_debug_report (real callback registry & message dispatch)
 * ============================================================================ */
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDebugReportCallbackEXT(
    VkInstance instance,
    const VkDebugReportCallbackCreateInfoEXT *pCreateInfo,
    const VkAllocationCallbacks *pAllocator,
    VkDebugReportCallbackEXT *pCallback) {
    (void)pAllocator;
    if (pCallback) *pCallback = VK_NULL_HANDLE;
    if (!instance || !pCreateInfo || !pCreateInfo->pfnCallback || !pCallback) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    vk_dbg_inst_state_t *st = vk_dbg_inst_state(instance);
    if (!st) return VK_ERROR_OUT_OF_HOST_MEMORY;
    vk_dbg_report_node_t *node = (vk_dbg_report_node_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*node));
    if (!node) return VK_ERROR_OUT_OF_HOST_MEMORY;
    node->magic     = VK_DBG_REPORT_MAGIC;
    node->flags     = pCreateInfo->flags;
    node->callback  = pCreateInfo->pfnCallback;
    node->user_data = pCreateInfo->pUserData;
    bs_vk_mutex_lock(&st->lock);
    node->next   = st->rep_head;
    st->rep_head = node;
    st->rep_count++;
    uint32_t total = st->rep_count;
    bs_vk_mutex_unlock(&st->lock);
    *pCallback = (VkDebugReportCallbackEXT)(uintptr_t)node;
    VK_TRACE("vkCreateDebugReportCallbackEXT flags=0x%x count=%u", (unsigned)node->flags, total);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyDebugReportCallbackEXT(
    VkInstance instance,
    VkDebugReportCallbackEXT callback,
    const VkAllocationCallbacks *pAllocator) {
    (void)pAllocator;
    if (!instance || callback == VK_NULL_HANDLE) return;
    vk_dbg_inst_state_t *st = vk_dbg_inst_state(instance);
    if (!st) return;
    vk_dbg_report_node_t *target = (vk_dbg_report_node_t *)(uintptr_t)callback;
    vk_dbg_report_node_t *found  = NULL;
    bs_vk_mutex_lock(&st->lock);
    vk_dbg_report_node_t *hit = NULL;
    for (vk_dbg_report_node_t *c = st->rep_head; c; c = c->next) {
        if (c == target) { hit = c; c->removing = 1u; break; }
    }
    while (hit && hit->in_flight > 0u) {
        (void)bs_vk_cond_timedwait_ms(&st->cv, &st->lock, BS_VK_OS_WAIT_INFINITE);
    }
    vk_dbg_report_node_t **pp = &st->rep_head;
    while (hit && *pp) {
        if (*pp == hit) { found = *pp; *pp = found->next; if (st->rep_count > 0u) st->rep_count--; break; }
        pp = &(*pp)->next;
    }
    bs_vk_mutex_unlock(&st->lock);
    if (found && bs_vk_fe_check_magic_handle((uint64_t)(uintptr_t)found, VK_DBG_REPORT_MAGIC)) {
        found->magic = 0u;
        bs_mem_host_free(NULL, found);
        VK_TRACE("vkDestroyDebugReportCallbackEXT destroyed");
    }
}

VKAPI_ATTR void VKAPI_CALL vkDebugReportMessageEXT(
    VkInstance instance,
    VkDebugReportFlagsEXT flags,
    VkDebugReportObjectTypeEXT objectType,
    uint64_t object,
    size_t location,
    int32_t messageCode,
    const char *pLayerPrefix,
    const char *pMessage) {
    if (!instance) return;
    vk_dbg_inst_state_t *st = vk_dbg_inst_state(instance);
    vk_dbg_report_node_t *snap_s[VK_DBG_MAX_SNAP];
    vk_dbg_report_node_t **snap = snap_s;
    uint32_t snap_n = 0u, snap_cap = VK_DBG_MAX_SNAP;
    if (st) {
        bs_vk_mutex_lock(&st->lock);
        if (st->rep_count > snap_cap) {
            vk_dbg_report_node_t **dyn = (vk_dbg_report_node_t **)bs_mem_host_alloc(NULL, (size_t)st->rep_count * sizeof(*dyn), 16u);
            if (dyn) { snap = dyn; snap_cap = st->rep_count; }
        }
        for (vk_dbg_report_node_t *cur = st->rep_head; cur && snap_n < snap_cap; cur = cur->next) {
            if (!cur->removing && (cur->flags & flags) != 0u && cur->callback) {
                cur->in_flight++;
                snap[snap_n++] = cur;
            }
        }
        bs_vk_mutex_unlock(&st->lock);
    }
    const char *pfx = pLayerPrefix ? pLayerPrefix : "-";
    const char *msg = pMessage ? pMessage : "";
    for (uint32_t i = 0u; i < snap_n; i++) {
        (void)snap[i]->callback(flags, objectType, object, location, messageCode, pfx, msg, snap[i]->user_data);
    }
    if (st && snap_n > 0u) {
        bs_vk_mutex_lock(&st->lock);
        int wake = 0;
        for (uint32_t i = 0u; i < snap_n; i++) {
            if (snap[i]->in_flight > 0u) snap[i]->in_flight--;
            if (snap[i]->removing && snap[i]->in_flight == 0u) wake = 1;
        }
        bs_vk_mutex_unlock(&st->lock);
        if (wake) bs_vk_cond_broadcast(&st->cv);
    }
    if (snap != snap_s) bs_mem_host_free(NULL, snap);
    if ((flags & VK_DEBUG_REPORT_ERROR_BIT_EXT) != 0u) {
        bs_vk_fe_nibbler_emit_inst(instance, VK_FE_NIB_DEBUG_ERR, VK_FE_OP_DEBUG_REPORT_MSG,
                                   (uint32_t)messageCode, (uint32_t)objectType, (uint32_t)flags);
    } else if ((flags & (VK_DEBUG_REPORT_WARNING_BIT_EXT | VK_DEBUG_REPORT_PERFORMANCE_WARNING_BIT_EXT)) != 0u) {
        bs_vk_fe_nibbler_emit_inst(instance, VK_FE_NIB_DEBUG_WARN, VK_FE_OP_DEBUG_REPORT_MSG,
                                   (uint32_t)messageCode, (uint32_t)objectType, (uint32_t)flags);
    }
    VK_TRACE("vkDebugReportMessageEXT flags=0x%x [%s] %s", (unsigned)flags, pfx, msg);
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceLayerProperties(uint32_t *pPropertyCount,
                                                                  VkLayerProperties *pProperties) {
    (void)pProperties;
    if (!pPropertyCount) return VK_ERROR_INITIALIZATION_FAILED;
    *pPropertyCount = 0u;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceLayerProperties(VkPhysicalDevice p, uint32_t *n,
                                                                VkLayerProperties *props) {
    (void)p; (void)props;
    if (n) *n = 0u;
    return VK_SUCCESS;
}
