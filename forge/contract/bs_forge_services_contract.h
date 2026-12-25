/*
 * Blacksmith/forge/contract/bs_forge_services_contract.h
 * Frozen Versioned Forge Services Contract (v1).
 *
 * Pure C23 standard types (<stdint.h>) only — ZERO Core, Metal, Objective-C,
 * AppKit, Win32, Vulkan, Direct3D, or Patron headers.
 *
 * Every Patron (living above Forge under patrons/) and external SDK
 * plugin implements bs_forge_services_contract_v1_t and receives the outbound
 * Forge services desk (bs_forge_services_v1_t) at init().
 */
#ifndef BS_FORGE_SERVICES_CONTRACT_H
#define BS_FORGE_SERVICES_CONTRACT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_FORGE_ABI_VERSION         1u
#define BS_FORGE_MAX_WORKERS         16u
#define BS_FORGE_DYNAMIC_ID_BASE     0x10000u

/* Declarative event dispatch priority (higher runs first; ties preserve registration order). */
enum bs_forge_event_priority {
    BS_FORGE_PRIO_OVERLAY  =  100, /* Overlays claim input/gamepad before game/display */
    BS_FORGE_PRIO_NORMAL   =    0, /* Standard Patrons and plugins */
    BS_FORGE_PRIO_FALLBACK = -100,
};

enum bs_forge_status {
    BS_FORGE_CONSUMED     =  1,  /* Event handled & swallowed by higher-priority client */
    BS_FORGE_OK           =  0,
    BS_FORGE_ERR_INVALID  = -30,
    BS_FORGE_ERR_DUP_ID   = -31,
    BS_FORGE_ERR_FULL     = -32,
    BS_FORGE_ERR_NOMEM    = -33,
    BS_FORGE_ERR_NOENT    = -34,
    BS_FORGE_ERR_CONFLICT = -35,
};

/* Standard host/lifecycle event kinds delivered through bs_forge_dispatch_event(). */
enum bs_forge_event_kind {
    BS_FORGE_EVENT_WINDOW    = 1u, /* Payload: bs_window_event_t  */
    BS_FORGE_EVENT_INPUT     = 2u, /* Payload: bs_input_event_t   */
    BS_FORGE_EVENT_GPU_FAULT = 3u, /* Payload: uint32_t fault_code */
    BS_FORGE_EVENT_SHUTDOWN  = 4u, /* Payload: none */
    BS_FORGE_EVENT_GAMEPAD   = 5u, /* Payload: bs_gamepad_event_t */
    BS_FORGE_EVENT_HOTKEY        = 6u, /* Payload: uint32_t hotkey_id (enum bs_window_hotkey_id) */
    BS_FORGE_EVENT_PATRON_HOTKEY = 7u, /* Payload: bs_patron_hotkey_event_t */
    BS_FORGE_EVENT_USER_BASE     = 0x1000u,
};

/* Unified drag-and-drop capability domains (Casts, Polishes, Drivers, Features). */
enum bs_cap_domain {
    BS_CAP_DOMAIN_ANY     = 0u, /* Wildcard filter for list_capabilities() only */
    BS_CAP_DOMAIN_CAST    = 1u, /* Optional Anvil scene passes (e.g. "cast.vol") */
    BS_CAP_DOMAIN_POLISH  = 2u, /* Upscalers & PostFX (e.g. "polish.fsr", "polish.postfx") */
    BS_CAP_DOMAIN_DRIVER  = 3u, /* Guest API / OS drivers (e.g. "driver.vk", "driver.gdi") */
    BS_CAP_DOMAIN_FEATURE = 4u, /* Host / UI extensions (e.g. "feature.overlay") */
};

/* Deterministic provider resolution priority (higher wins; ties broken by impl_version DESC). */
enum bs_cap_priority {
    BS_CAP_PRIO_FALLBACK = -100,
    BS_CAP_PRIO_BUILTIN  =    0,
    BS_CAP_PRIO_DROPIN   =  100,
    BS_CAP_PRIO_OVERRIDE =  200,
};

#define BS_CAP_NAME_MAX 48u
#define BS_CAP_VERSION(maj, min, pat) \
    ((((uint32_t)(maj) & 0xFFFFu) << 16) | (((uint32_t)(min) & 0xFFu) << 8) | ((uint32_t)(pat) & 0xFFu))

/* Descriptor passed to register_capability() by Patrons, Casts, or Shopkeep baselines. */
typedef struct bs_cap_desc_v1 {
    uint32_t    size;          /* sizeof(bs_cap_desc_v1_t) */
    uint32_t    domain;        /* enum bs_cap_domain (1..4) */
    const char *cap_name;      /* Capability key, e.g. "polish.fsr", "cast.vol", "driver.vk" */
    const char *provider_name; /* Implementation tag, e.g. "fsr.builtin.3.1", "fsr.dropin.4.0" */
    uint32_t    impl_version;  /* Packed BS_CAP_VERSION(maj, min, patch) */
    int32_t     priority;      /* enum bs_cap_priority (higher wins) */
    uint32_t    abi_version;   /* Service table ABI version */
    uint32_t    flags;
    void       *service_ptr;   /* Versioned service table exposed by this provider */
} bs_cap_desc_v1_t;

/* Resolved provider metadata returned by resolve_capability() / list_capabilities(). */
typedef struct bs_cap_info_v1 {
    uint32_t domain;
    uint32_t impl_version;
    int32_t  priority;
    uint32_t abi_version;
    uint32_t flags;
    uint32_t owner_service_id;
    char     cap_name[BS_CAP_NAME_MAX];
    char     provider_name[BS_CAP_NAME_MAX];
    void    *service_ptr;
} bs_cap_info_v1_t;

/* Outbound Forge services desk handed to every Patron/plugin at init() — the ONLY way out. */
typedef struct bs_forge_services_v1 {
    uint32_t                      size;
    uint32_t                      abi_version;
    void                         *host_ctx;

    /* Enqueue an async background job onto Forge's P-core worker pool (thread-safe). */
    int   (*submit_async)(void *host_ctx, uint32_t target_service_id, uint32_t job_kind,
                          const void *data, uint32_t len);

    /* Broadcast an event to all registered clients implementing on_event() (thread-safe). */
    int   (*emit_event)(void *host_ctx, uint32_t event_kind, const void *body, uint32_t len);

    /* Discover a versioned C contract table published by Forge or a peer (zero globals). */
    void *(*lookup_service)(void *host_ctx, const char *service_name);

    /* Claim / release private worker threads under Forge's hard 16-worker cap. */
    uint32_t (*claim_workers)(void *host_ctx, uint32_t desired_workers);
    void     (*release_workers)(void *host_ctx, uint32_t count);

    /* Effective service ID assigned to this Patron by Forge (auto-assigned if contract id == 0). */
    uint32_t  self_service_id;
    uint32_t  reserved_pad;

    /* Unified capability & provider registry (ABI-guarded via svc->size). */
    int      (*register_capability)(void *host_ctx, uint32_t owner_service_id,
                                    const bs_cap_desc_v1_t *desc);
    int      (*resolve_capability)(void *host_ctx, uint32_t domain, const char *cap_name,
                                   bs_cap_info_v1_t *out_info);
    uint32_t (*list_capabilities)(void *host_ctx, uint32_t domain, const char *cap_name_or_null,
                                  bs_cap_info_v1_t *out_items, uint32_t max_items);
} bs_forge_services_v1_t;

/* Versioned contract table implemented by every Patron and external Forge plugin. */
typedef struct bs_forge_services_contract_v1 {
    uint32_t    size;
    uint32_t    abi_version;
    uint32_t    service_id; /* Explicit unique ID, or 0 for Forge-assigned dynamic ID (>= 0x10000) */
    const char *name;       /* Unique human-readable tag, e.g. "vk.v1", "display.v1", "overlay.v1" */

    /* Lifecycle (required) */
    int  (*init)(const bs_forge_services_v1_t *svc, void **out_ctx);
    void (*shutdown)(void *ctx);

    /* Optional: receive host/window/input/lifecycle events. */
    int  (*on_event)(void *ctx, uint32_t event_kind, const void *body, uint32_t len);

    /* Optional: handle a background job on Forge's P-core async worker pool. */
    int  (*on_async_job)(void *ctx, uint32_t job_kind, const void *data, uint32_t len);

    /* Optional: return a versioned service struct for a named service (e.g. "vk.dispatch.v1"). */
    void *(*query_service)(void *ctx, const char *service_name);

    /* Optional (ABI v1 extension): declarative event priority (BS_FORGE_PRIO_*; higher runs first). */
    int32_t     event_priority;
    uint32_t    reserved_pad_;
    /* Optional (ABI v1 extension): human-readable UI title (e.g. "Blacksmith Vulkan 1.4 Patron"). */
    const char *display_name;
} bs_forge_services_contract_v1_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_FORGE_SERVICES_CONTRACT_H */
