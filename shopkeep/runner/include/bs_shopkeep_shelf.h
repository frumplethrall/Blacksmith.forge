/*
 * Blacksmith/shopkeep/runner/include/bs_shopkeep_shelf.h
 * Sealed Pure-C23 Shopkeep Shelf Engine — declarative pre-launch environment
 * packages (`Shelves/shelf_<name>/shelf.conf`) for Runners (Wine/FEX),
 * Guest Libraries (DXVK), Framework Runtimes (Mono/.NET/Java/VC++), and
 * Storefront Bridges (Steam/GOG/Epic).
 *
 * ZERO Forge/Core/Metal/OS headers — depends strictly on Bellows + Shopkeep
 * runner headers (`bs_shopkeep_policy.h`, `bs_shopkeep_pe_probe.h`).
 */
#ifndef BS_SHOPKEEP_SHELF_H
#define BS_SHOPKEEP_SHELF_H

#include "bs_bellows_mem_ops.h"
#include "bs_shopkeep_pe_probe.h"
#include "bs_shopkeep_policy.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BS_SHELF_OK             0
#define BS_SHELF_ERR_INVALID    (-1)
#define BS_SHELF_ERR_NOENT      (-2)
#define BS_SHELF_ERR_ABI        (-3)
#define BS_SHELF_ERR_SHA256     (-4)
#define BS_SHELF_ERR_FULL       (-5)

#define BS_SHELF_MAX_STAGE_OPS  64u
#define BS_SHELF_MAX_RUNTIMES   16u
#define BS_SHELF_MAX_REG_OPS    32u
#define BS_SHELF_MAX_ENV_OPS    32u
#define BS_SHELF_MAX_REJECTED   16u

typedef struct bs_shelf_catalog bs_shelf_catalog_t;

typedef enum bs_shelf_kind {
    BS_SHELF_KIND_NONE       = 0,
    BS_SHELF_KIND_RUNNER     = 1,
    BS_SHELF_KIND_GUEST_LIBS = 2,
    BS_SHELF_KIND_RUNTIME    = 3,
    BS_SHELF_KIND_STOREFRONT = 4
} bs_shelf_kind_t;

typedef enum bs_shelf_abi_bits {
    BS_SHELF_ABI_NONE         = 0u,
    BS_SHELF_ABI_X86          = 1u << 0,
    BS_SHELF_ABI_X64          = 1u << 1,
    BS_SHELF_ABI_GUEST_WINDOW = 1u << 2,
    BS_SHELF_ABI_ARM64_X18    = 1u << 3,
    BS_SHELF_ABI_ARM64EC_X18  = 1u << 4,
    BS_SHELF_ABI_DARWIN_ARM64 = 1u << 5
} bs_shelf_abi_bits_t;

typedef struct bs_shelf_summary {
    char            id[48];
    char            title[96];
    char            family[32];
    char            version[32];
    bs_shelf_kind_t kind;
    uint32_t        abi_bits;
    uint32_t        requires_abi;
    uint32_t        forbids_abi;
    int             is_default;
} bs_shelf_summary_t;

typedef struct bs_shelf_stage_op {
    char dll_name[64];
    char src_path[512];
    int  is_wow64;  /* 0 = system32 (64-bit), 1 = syswow64 (32-bit WoW64) */
    int  copy_file; /* 0 = atomic symlink, 1 = atomic file copy */
} bs_shelf_stage_op_t;

typedef struct bs_shelf_runtime_op {
    char shelf_id[48];
    char family[32];
    char version[32];
    char detect_rel[256];
    char install_path[512];
    char install_args[128];
    char sha256[65];
    int  is_msi;
} bs_shelf_runtime_op_t;

typedef struct bs_shelf_reg_op {
    int  is_system_reg; /* 0 = user.reg, 1 = system.reg */
    char section[160];
    char value_name[64];
    char value_rhs[256];
} bs_shelf_reg_op_t;

typedef struct bs_shelf_env_op {
    char key[64];
    char value[512];
} bs_shelf_env_op_t;

typedef struct bs_shelf_reject_info {
    char shelf_id[48];
    char reason[160];
} bs_shelf_reject_info_t;

typedef struct bs_shelf_plan_req {
    const char                 *build_dir;         /* Blacksmith PE dir (arm64ec/, i386/, drv/) */
    const char                 *runner_id;         /* NULL -> first default runner shelf */
    const bs_pe_probe_info_t   *pe_info;           /* NULL -> default x64 probe */
    const bs_shopkeep_policy_t *policy;            /* NULL -> default empty policy */
    const char *const          *requested_shelves; /* optional explicit shelf IDs (e.g. shelf_dotnet48) */
    uint32_t                    requested_count;
    const char *const          *disabled_shelves;  /* optional explicitly suppressed shelf IDs */
    uint32_t                    disabled_count;
    int                         force_dlss;        /* 1 = force DLSS, -1 = disable DLSS, 0 = auto */
    int                         no_dxvk;           /* 1 = disable dxvk patron shelves */
    int                         no_vkd3d;          /* 1 = disable vkd3d patron shelves */
    const char                 *patrons_dir;       /* optional Patrons/ dir for dynamic .patron Wine DLLs */
    const char                 *install_path;      /* optional game install dir for wine_if_present checks */
} bs_shelf_plan_req_t;

typedef struct bs_shelf_plan {
    char                   runner_id[48];
    char                   runner_root[512];
    char                   loader_path[512];
    char                   wineserver_path[512];
    uint32_t               runner_abi;
    uint32_t               runner_forbids_abi;
    char                   pe_dir_64[512];
    char                   pe_dir_32[512];
    int                    dlss_active;
    int                    dxvk_active;
    int                    vkd3d_active;
    uint32_t               stage_count;
    bs_shelf_stage_op_t    stage_ops[BS_SHELF_MAX_STAGE_OPS];
    uint32_t               runtime_count;
    bs_shelf_runtime_op_t  runtime_ops[BS_SHELF_MAX_RUNTIMES];
    uint32_t               reg_count;
    bs_shelf_reg_op_t      reg_ops[BS_SHELF_MAX_REG_OPS];
    uint32_t               env_count;
    bs_shelf_env_op_t      env_ops[BS_SHELF_MAX_ENV_OPS];
    uint32_t               rejected_count;
    bs_shelf_reject_info_t rejected[BS_SHELF_MAX_REJECTED];
    char                   overrides[1024];
    char                   ngx_cert_path[512]; /* optional Patron-bundled NGX root cert JSON */
} bs_shelf_plan_t;

bs_shelf_catalog_t *bs_shopkeep_shelf_catalog_create(bs_mem_t *host_mem);
void                bs_shopkeep_shelf_catalog_destroy(bs_shelf_catalog_t *cat);

int      bs_shopkeep_shelf_catalog_load_dir(bs_shelf_catalog_t *cat, const char *shelves_dir);
int      bs_shopkeep_shelf_catalog_load_file(bs_shelf_catalog_t *cat, const char *manifest_path);
uint32_t bs_shopkeep_shelf_catalog_count(const bs_shelf_catalog_t *cat);
int      bs_shopkeep_shelf_catalog_get(const bs_shelf_catalog_t *cat, uint32_t idx,
                                       bs_shelf_summary_t *out);

int      bs_shopkeep_shelf_verify_sha256(const char *file_path, const char *expected_hex);
int      bs_shopkeep_shelf_plan_launch(const bs_shelf_catalog_t *cat,
                                       const bs_shelf_plan_req_t *req,
                                       bs_shelf_plan_t *out_plan,
                                       char *err_buf, size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif /* BS_SHOPKEEP_SHELF_H */
