/*
 * Blacksmith/abi/bs_abi_guest_rpc.h
 * Header-only pure-C23 generic Guest RPC capability contract.
 *
 * Allows any out-of-tree `.patron` plugin to register an optional high-speed
 * guest RPC service (under capability `"guest.rpc.<name>"`) that Shopkeep
 * Ingress binds once to an integer channel ID and dispatches in O(1) with
 * zero locks and zero string lookups on the hot path.
 *
 * ZERO functions, ZERO state, ZERO OS/Win32/Wine/Metal/Vulkan dependencies.
 */
#ifndef BS_ABI_GUEST_RPC_H
#define BS_ABI_GUEST_RPC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_GUEST_RPC_ABI_V1          1u
#define BS_GUEST_RPC_CAP_PREFIX      "guest.rpc."
#define BS_GUEST_RPC_BATCH_MAGIC     0x50525342u /* "BSRP" */
#define BS_GUEST_RPC_BATCH_HDR_ALIGN 8u

/* Header for each command record inside an 8-byte-aligned batch stream.
 * Each packet occupies sizeof(bs_guest_rpc_batch_hdr_t) + ((payload_bytes + 7u) & ~7u) bytes. */
typedef struct bs_guest_rpc_batch_hdr {
    uint32_t sub_op;
    uint32_t payload_bytes;
} bs_guest_rpc_batch_hdr_t;

typedef int (*bs_guest_rpc_call_fn_t)(void *ctx,
                                      uint32_t sub_op,
                                      const void *in_buf,
                                      uint32_t in_len,
                                      void *out_buf,
                                      uint32_t out_cap,
                                      uint32_t *out_len);

typedef int (*bs_guest_rpc_batch_fn_t)(void *ctx,
                                       const uint8_t *stream,
                                       uint32_t stream_bytes);

typedef struct bs_guest_rpc_service_v1 {
    uint32_t                size;        /* sizeof(bs_guest_rpc_service_v1_t) */
    uint32_t                abi_version; /* BS_GUEST_RPC_ABI_V1 */
    void                   *ctx;         /* Opaque Patron context pointer */
    bs_guest_rpc_call_fn_t  call;        /* Required: synchronous typed RPC handler */
    bs_guest_rpc_batch_fn_t exec_batch;  /* Optional: batched stream handler (NULL -> call replay) */
} bs_guest_rpc_service_v1_t;

#ifdef __cplusplus
}
#endif

#endif /* BS_ABI_GUEST_RPC_H */
