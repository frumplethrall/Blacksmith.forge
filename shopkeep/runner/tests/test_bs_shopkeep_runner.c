/*
 * Blacksmith/shopkeep/runner/tests/test_bs_shopkeep_runner.c
 * Real-boundary unit & integration tests for Shopkeep's Bellows-only pre-launch
 * library (`libbs_shopkeep_runner.a`):
 *   T1: bs_shopkeep_policy   (patrons.conf authority, disable, cap: pins, normalize)
 *   T2: bs_shopkeep_pe_probe (x86, >5 MiB x64 imports + DLSS marker, ARM64, ARM64EC CHPE)
 *   T3: bs_shopkeep_shelf    (canonical manifests, Patron Load Authority, per-arch gating)
 *   T4: bs_shopkeep_shelf    (ABI rejection of arm64ec_x18 on guest_window runner)
 *   T5: bs_shopkeep_shelf    (multi-framework coexistence/displacement + SHA-256 verify)
 */
#include "bs_shopkeep_cap_check.h"
#include "bs_bellows_hash.h"
#include "bs_shopkeep_patron_manifest.h"
#include "bs_shopkeep_pe_probe.h"
#include "bs_shopkeep_policy.h"
#include "bs_shopkeep_shelf.h"

#include "bs_bellows_mem_ops.h"
#include "bs_bellows_os.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fails = 0;

#define CHECK(cond, fmt, ...)                                                   \
    do {                                                                        \
        if (!(cond)) {                                                          \
            fprintf(stderr, "  [FAIL] L%d: " fmt "\n", __LINE__, ##__VA_ARGS__); \
            g_fails++;                                                          \
        }                                                                       \
    } while (0)

static void wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
}

static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
    p[2] = (uint8_t)((v >> 16u) & 0xFFu);
    p[3] = (uint8_t)((v >> 24u) & 0xFFu);
}

static void wr64(uint8_t *p, uint64_t v) {
    wr32(p, (uint32_t)(v & 0xFFFFFFFFu));
    wr32(p + 4u, (uint32_t)(v >> 32u));
}

static void write_text_file(const char *path, const char *text) {
    int rc = bs_os_write_file_atomic(path, text, strlen(text));
    CHECK(rc == 0, "write_text_file(%s) failed", path);
}

static void touch_empty(const char *dir, const char *rel) {
    char full[1024];
    snprintf(full, sizeof(full), "%s/%s", dir, rel);
    const char *slash = strrchr(full, '/');
    if (slash && slash > full) {
        char parent[1024];
        size_t len = (size_t)(slash - full);
        (void)bs_mem_copy(NULL, parent, sizeof(parent), full, len);
        parent[len] = '\0';
        (void)bs_os_mkdir_p(parent);
    }
    write_text_file(full, "MZ");
}

static void write_synth_pe(const char *path, uint16_t machine, int is_pe64,
                           int64_t idata_file_off, const char *const *dlls, uint32_t ndlls,
                           uint64_t chpe_ptr) {
    bs_os_file_t *f = bs_os_file_open(path, BS_OS_FILE_WRITE_TRUNC);
    CHECK(f != NULL, "open synth PE %s", path);
    if (!f) return;

    uint8_t hdr[0x400];
    (void)bs_mem_zero(NULL, hdr, sizeof(hdr));
    hdr[0] = 'M';
    hdr[1] = 'Z';
    wr32(hdr + 0x3Cu, 0x80u); /* e_lfanew */

    uint8_t *pe = hdr + 0x80u;
    pe[0] = 'P';
    pe[1] = 'E';
    wr16(pe + 4u, machine);
    uint16_t nsec = (chpe_ptr != 0ull) ? 2u : 1u;
    wr16(pe + 6u, nsec);
    uint16_t opt_sz = is_pe64 ? 0xF0u : 0xE0u;
    wr16(pe + 20u, opt_sz);

    uint8_t *opt = pe + 24u;
    wr16(opt + 0u, is_pe64 ? 0x20Bu : 0x10Bu);
    size_t num_dd_off = is_pe64 ? 108u : 92u;
    size_t dd_off     = is_pe64 ? 112u : 96u;
    wr32(opt + num_dd_off, 16u);
    if (ndlls > 0u) {
        wr32(opt + dd_off + 8u, 0x2000u);  /* Import directory RVA */
        wr32(opt + dd_off + 12u, 0x200u);
    }
    if (is_pe64 && chpe_ptr != 0ull) {
        wr32(opt + dd_off + 10u * 8u, 0x4000u);     /* LoadConfig RVA */
        wr32(opt + dd_off + 10u * 8u + 4u, 0x100u); /* LoadConfig size >= 0xD0 */
    }

    uint8_t *sec0 = opt + opt_sz;
    (void)bs_mem_copy(NULL, sec0, 8u, ".idata\0\0", 8u);
    wr32(sec0 + 12u, 0x2000u);                 /* VirtualAddress */
    wr32(sec0 + 16u, 0x1000u);                 /* SizeOfRawData */
    wr32(sec0 + 20u, (uint32_t)idata_file_off); /* PointerToRawData */

    if (nsec == 2u) {
        uint8_t *sec1 = sec0 + 40u;
        (void)bs_mem_copy(NULL, sec1, 8u, ".rdata\0\0", 8u);
        wr32(sec1 + 12u, 0x4000u);
        wr32(sec1 + 16u, 0x200u);
        wr32(sec1 + 20u, 0x400u);
    }

    (void)bs_os_file_write(f, hdr, sizeof(hdr));

    if (nsec == 2u) {
        uint8_t lc[0x200];
        (void)bs_mem_zero(NULL, lc, sizeof(lc));
        wr32(lc + 0u, 0x100u);
        wr64(lc + 0xC8u, chpe_ptr);
        (void)bs_os_file_seek(f, 0x400, BS_OS_SEEK_SET);
        (void)bs_os_file_write(f, lc, sizeof(lc));
    }

    uint8_t idata[0x1000];
    (void)bs_mem_zero(NULL, idata, sizeof(idata));
    uint32_t name_cursor = 0x400u;
    for (uint32_t i = 0u; i < ndlls; i++) {
        uint8_t *desc = idata + (size_t)i * 20u;
        wr32(desc + 0u, 0x2100u + i * 4u);
        wr32(desc + 12u, 0x2000u + name_cursor);
        wr32(desc + 16u, 0x2200u + i * 4u);
        size_t nlen = strlen(dlls[i]) + 1u;
        (void)bs_mem_copy(NULL, idata + name_cursor, sizeof(idata) - name_cursor, dlls[i], nlen);
        name_cursor += (uint32_t)nlen;
    }
    (void)bs_os_file_seek(f, idata_file_off, BS_OS_SEEK_SET);
    (void)bs_os_file_write(f, idata, sizeof(idata));
    (void)bs_os_file_close(f);
}

static void write_synth_pe_delay(const char *path, uint16_t machine, int is_pe64, int rva_based,
                                 const char *const *delay_dlls, uint32_t ndelay) {
    bs_os_file_t *f = bs_os_file_open(path, BS_OS_FILE_WRITE_TRUNC);
    CHECK(f != NULL, "open synth delay PE %s", path);
    if (!f) return;

    uint8_t hdr[0x400];
    (void)bs_mem_zero(NULL, hdr, sizeof(hdr));
    hdr[0] = 'M';
    hdr[1] = 'Z';
    wr32(hdr + 0x3Cu, 0x80u);

    uint8_t *pe = hdr + 0x80u;
    pe[0] = 'P';
    pe[1] = 'E';
    wr16(pe + 4u, machine);
    wr16(pe + 6u, 1u);
    uint16_t opt_sz = is_pe64 ? 0xF0u : 0xE0u;
    wr16(pe + 20u, opt_sz);

    uint8_t *opt = pe + 24u;
    wr16(opt + 0u, is_pe64 ? 0x20Bu : 0x10Bu);
    const uint32_t img_base32 = 0x00400000u;
    if (is_pe64) wr64(opt + 24u, 0x140000000ull);
    else         wr32(opt + 28u, img_base32);
    size_t num_dd_off = is_pe64 ? 108u : 92u;
    size_t dd_off     = is_pe64 ? 112u : 96u;
    wr32(opt + num_dd_off, 16u);
    if (ndelay > 0u) {
        wr32(opt + dd_off + 13u * 8u, 0x2000u);      /* Delay-Load Import RVA */
        wr32(opt + dd_off + 13u * 8u + 4u, 0x200u);
    }

    uint8_t *sec0 = opt + opt_sz;
    (void)bs_mem_copy(NULL, sec0, 8u, ".didat\0\0", 8u);
    wr32(sec0 + 12u, 0x2000u);
    wr32(sec0 + 16u, 0x1000u);
    wr32(sec0 + 20u, 0x800u);
    (void)bs_os_file_write(f, hdr, sizeof(hdr));

    uint8_t didat[0x1000];
    (void)bs_mem_zero(NULL, didat, sizeof(didat));
    uint32_t name_cursor = 0x400u;
    for (uint32_t i = 0u; i < ndelay; i++) {
        uint8_t *desc = didat + (size_t)i * 32u;
        uint32_t rva  = 0x2000u + name_cursor;
        wr32(desc + 0u, rva_based ? 1u : 0u);
        wr32(desc + 4u, rva_based ? rva : (img_base32 + rva));
        wr32(desc + 12u, 0x2100u + i * 4u);
        wr32(desc + 16u, 0x2200u + i * 4u);
        size_t nlen = strlen(delay_dlls[i]) + 1u;
        (void)bs_mem_copy(NULL, didat + name_cursor, sizeof(didat) - name_cursor, delay_dlls[i], nlen);
        name_cursor += (uint32_t)nlen;
    }
    (void)bs_os_file_seek(f, 0x800, BS_OS_SEEK_SET);
    (void)bs_os_file_write(f, didat, sizeof(didat));
    (void)bs_os_file_close(f);
}

static void write_synth_pe_icon(const char *path) {
    bs_os_file_t *f = bs_os_file_open(path, BS_OS_FILE_WRITE_TRUNC);
    CHECK(f != NULL, "create synth icon PE %s", path);
    uint8_t hdr[0x400], rsrc[0x400];
    (void)bs_mem_zero(NULL, hdr, sizeof(hdr));
    (void)bs_mem_zero(NULL, rsrc, sizeof(rsrc));
    hdr[0] = 'M'; hdr[1] = 'Z'; wr32(hdr + 0x3Cu, 0x80u);
    uint8_t *pe = hdr + 0x80u;
    pe[0] = 'P'; pe[1] = 'E'; wr16(pe + 4u, 0x014Cu); wr16(pe + 6u, 1u); wr16(pe + 20u, 0xE0u);
    uint8_t *opt = pe + 24u;
    wr16(opt, 0x10Bu); wr32(opt + 92u, 16u);
    wr32(opt + 96u + 2u * 8u, 0x2000u); wr32(opt + 96u + 2u * 8u + 4u, sizeof(rsrc));
    uint8_t *sec0 = opt + 0xE0u;
    (void)bs_mem_copy(NULL, sec0, 8u, ".rsrc\0\0\0", 8u);
    wr32(sec0 + 12u, 0x2000u); wr32(sec0 + 16u, sizeof(rsrc)); wr32(sec0 + 20u, 0x400u);
    /* Root dir @0x000 -> RT_ICON(3) @0x020, RT_GROUP_ICON(14) @0x050 */
    wr16(rsrc + 0x00Cu + 2u, 2u);
    wr32(rsrc + 0x010u, 3u);  wr32(rsrc + 0x014u, 0x80000020u);
    wr32(rsrc + 0x018u, 14u); wr32(rsrc + 0x01Cu, 0x80000050u);
    /* RT_ICON dir @0x020 -> id=1 @0x080, id=2 @0x0A0 */
    wr16(rsrc + 0x02Eu, 2u);
    wr32(rsrc + 0x030u, 1u); wr32(rsrc + 0x034u, 0x80000080u);
    wr32(rsrc + 0x038u, 2u); wr32(rsrc + 0x03Cu, 0x800000A0u);
    /* RT_GROUP_ICON dir @0x050 -> id=101 @0x0C0 */
    wr16(rsrc + 0x05Eu, 1u); wr32(rsrc + 0x060u, 101u); wr32(rsrc + 0x064u, 0x800000C0u);
    /* Lang dirs -> data entries @0x0E0, @0x0F0, @0x100 */
    wr16(rsrc + 0x08Eu, 1u); wr32(rsrc + 0x090u, 0x0409u); wr32(rsrc + 0x094u, 0x0E0u);
    wr16(rsrc + 0x0AEu, 1u); wr32(rsrc + 0x0B0u, 0x0409u); wr32(rsrc + 0x0B4u, 0x0F0u);
    wr16(rsrc + 0x0CEu, 1u); wr32(rsrc + 0x0D0u, 0x0409u); wr32(rsrc + 0x0D4u, 0x100u);
    /* Data entries: icon#1 (64B @0x200), icon#2 (120B @0x260), group (34B @0x120) */
    wr32(rsrc + 0x0E0u, 0x2200u); wr32(rsrc + 0x0E4u, 64u);
    wr32(rsrc + 0x0F0u, 0x2260u); wr32(rsrc + 0x0F4u, 120u);
    wr32(rsrc + 0x100u, 0x2120u); wr32(rsrc + 0x104u, 34u);
    /* GRPICONDIR @0x120: entry 0 = 2x2 8bpp (id 1), entry 1 = 4x4 32bpp (id 2) */
    wr16(rsrc + 0x122u, 1u); wr16(rsrc + 0x124u, 2u);
    rsrc[0x126u] = 2u; rsrc[0x127u] = 2u; wr16(rsrc + 0x12Au, 1u); wr16(rsrc + 0x12Cu, 8u);
    wr32(rsrc + 0x12Eu, 64u);  wr16(rsrc + 0x132u, 1u);
    rsrc[0x134u] = 4u; rsrc[0x135u] = 4u; wr16(rsrc + 0x138u, 1u); wr16(rsrc + 0x13Au, 32u);
    wr32(rsrc + 0x13Cu, 120u); wr16(rsrc + 0x140u, 2u);
    /* Valid 2x2 DIB @0x200 and valid 4x4 32bpp DIB @0x260 */
    wr32(rsrc + 0x200u, 40u); wr32(rsrc + 0x204u, 2u); wr32(rsrc + 0x208u, 4u);
    wr16(rsrc + 0x20Cu, 1u);  wr16(rsrc + 0x20Eu, 8u); rsrc[0x228u] = 0x11u;
    wr32(rsrc + 0x260u, 40u); wr32(rsrc + 0x264u, 4u); wr32(rsrc + 0x268u, 8u);
    wr16(rsrc + 0x26Cu, 1u);  wr16(rsrc + 0x26Eu, 32u);
    (void)bs_mem_fill(NULL, rsrc + 0x288u, 0xFFu, 64u);
    (void)bs_os_file_write(f, hdr, sizeof(hdr));
    (void)bs_os_file_write(f, rsrc, sizeof(rsrc));
    (void)bs_os_file_close(f);
}

static int plan_has_stage(const bs_shelf_plan_t *p, const char *dll, int is_wow64) {
    for (uint32_t i = 0u; i < p->stage_count; i++) {
        if (p->stage_ops[i].is_wow64 == is_wow64 &&
            strcasecmp(p->stage_ops[i].dll_name, dll) == 0) {
            return 1;
        }
    }
    return 0;
}

static int plan_has_runtime(const bs_shelf_plan_t *p, const char *id) {
    for (uint32_t i = 0u; i < p->runtime_count; i++) {
        if (strcmp(p->runtime_ops[i].shelf_id, id) == 0) return 1;
    }
    return 0;
}

static int plan_has_env(const bs_shelf_plan_t *p, const char *key, const char *val) {
    for (uint32_t i = 0u; i < p->env_count; i++) {
        if (strcmp(p->env_ops[i].key, key) == 0 && strcmp(p->env_ops[i].value, val) == 0) {
            return 1;
        }
    }
    return 0;
}

static void test_t1_policy(const char *tmp_dir) {
    char norm[32];
    CHECK(bs_shopkeep_policy_normalize("/opt/Patrons/p_DXVK.dylib", norm, sizeof(norm)) == 1 &&
          strcmp(norm, "dxvk") == 0, "normalize dylib got '%s'", norm);
    CHECK(bs_shopkeep_policy_normalize("/opt/Patrons/DXVK.patron/", norm, sizeof(norm)) == 1 &&
          strcmp(norm, "dxvk") == 0, "normalize .patron/ got '%s'", norm);
    CHECK(bs_shopkeep_policy_normalize("vk.patron", norm, sizeof(norm)) == 1 &&
          strcmp(norm, "vk") == 0, "normalize vk.patron got '%s'", norm);
    CHECK(bs_shopkeep_policy_normalize("/opt/Casts/vol.bsmith", norm, sizeof(norm)) == 1 &&
          strcmp(norm, "vol") == 0, "normalize vol.bsmith got '%s'", norm);
    CHECK(bs_shopkeep_policy_normalize("patron_VK.v1.so", norm, sizeof(norm)) == 1 &&
          strcmp(norm, "vk") == 0, "normalize patron_.v1.so got '%s'", norm);
    CHECK(bs_shopkeep_policy_normalize("p_fsr.v2", norm, sizeof(norm)) == 1 &&
          strcmp(norm, "fsr") == 0, "normalize p_fsr.v2 got '%s'", norm);

    char conf_path[1024];
    snprintf(conf_path, sizeof(conf_path), "%s/patrons.conf", tmp_dir);
    write_text_file(conf_path,
                    "# comment\n"
                    "p_vk.dylib // inline comment\n"
                    "patron_d3d10\n"
                    "dxvk\n"
                    "-spotify\n"
                    "!xess\n"
                    "cap:driver.d3d11 = native\n");

    bs_shopkeep_policy_t *pol = bs_shopkeep_policy_create(NULL);
    CHECK(pol != NULL, "policy_create");
    CHECK(bs_shopkeep_policy_load_file(pol, conf_path) == BS_POLICY_OK, "policy_load_file");
    CHECK(bs_shopkeep_policy_ordered_count(pol) == 3u, "ordered_count=%u",
          bs_shopkeep_policy_ordered_count(pol));
    CHECK(bs_shopkeep_policy_rank(pol, "vk") == 0u, "vk rank=0");
    CHECK(bs_shopkeep_policy_rank(pol, "d3d10") == 1u, "d3d10 rank=1");
    CHECK(bs_shopkeep_policy_rank(pol, "dxvk") == 2u, "dxvk rank=2");
    CHECK(bs_shopkeep_policy_rank(pol, "unknown") == UINT32_MAX, "unknown unranked");
    CHECK(bs_shopkeep_policy_is_disabled(pol, "p_spotify.dylib") == 1, "spotify disabled");
    CHECK(bs_shopkeep_policy_is_disabled(pol, "xess") == 1, "xess disabled");
    CHECK(bs_shopkeep_policy_is_disabled(pol, "dxvk") == 0, "dxvk enabled");

    char pin[32];
    CHECK(bs_shopkeep_policy_get_pin(pol, "driver.d3d11", pin, sizeof(pin)) == 1 &&
          strcmp(pin, "native") == 0, "pin driver.d3d11 got '%s'", pin);
    CHECK(bs_shopkeep_policy_pin_count(pol) == 1u, "pin_count=1");

    char resolved[1024];
    (void)bs_os_setenv("BLACKSMITH_PATRONS_CONF", conf_path, 1);
    CHECK(bs_shopkeep_policy_resolve_path(NULL, resolved, sizeof(resolved)) == BS_POLICY_OK &&
          strcmp(resolved, conf_path) == 0, "resolve_path via env");
    (void)bs_os_unsetenv("BLACKSMITH_PATRONS_CONF");

    bs_shopkeep_policy_destroy(pol);
    printf("[PASS] T1: bs_shopkeep_policy normalize, order, disable, cap: pins, resolve_path\n");
}

static void test_t2_pe_probe(const char *tmp_dir) {
    char pe_dir[1024];
    snprintf(pe_dir, sizeof(pe_dir), "%s/pe_cases", tmp_dir);
    (void)bs_os_mkdir_p(pe_dir);

    /* 1. Pure x86 PE32 */
    char p_x86[1024];
    snprintf(p_x86, sizeof(p_x86), "%s/game32.exe", pe_dir);
    static const char *const kX86Dlls[2] = { "d3d8.dll", "D3D9.DLL" };
    write_synth_pe(p_x86, 0x014Cu, 0, 0x800, kX86Dlls, 2u, 0ull);
    bs_pe_probe_info_t info;
    CHECK(bs_shopkeep_pe_probe(p_x86, &info) == 0, "probe x86");
    CHECK(info.arch == BS_PE_ARCH_X86 && info.is_hybrid == 0, "x86 arch=%d hybrid=%d",
          info.arch, info.is_hybrid);
    CHECK(info.api_mask == (BS_PE_API_D3D8 | BS_PE_API_D3D9), "x86 api_mask=0x%x", info.api_mask);
    CHECK(info.import_count == 2u && info.has_dlss_marker == 0, "x86 imp=%u dlss=%d",
          info.import_count, info.has_dlss_marker);

    /* 2. >5 MiB sparse x64 PE32+ with sibling DLSS marker */
    char dlss_dir[1024], p_x64[1024];
    snprintf(dlss_dir, sizeof(dlss_dir), "%s/dlss_game", pe_dir);
    (void)bs_os_mkdir_p(dlss_dir);
    touch_empty(dlss_dir, "nvngx_dlss.dll");
    snprintf(p_x64, sizeof(p_x64), "%s/big64.exe", dlss_dir);
    static const char *const kX64Dlls[4] = {
        "vulkan-1.dll", "d3d11.dll", "dxgi.dll", "opengl32.dll"
    };
    write_synth_pe(p_x64, 0x8664u, 1, 0x520000, kX64Dlls, 4u, 0ull);
    CHECK(bs_shopkeep_pe_probe(p_x64, &info) == 0, "probe >5MiB x64");
    CHECK(info.arch == BS_PE_ARCH_X64 && info.is_hybrid == 0, "x64 arch=%d", info.arch);
    CHECK(info.import_count == 4u && info.has_dlss_marker == 1, "x64 imp=%u dlss=%d",
          info.import_count, info.has_dlss_marker);
    CHECK(info.api_mask == (BS_PE_API_VULKAN | BS_PE_API_D3D11 | BS_PE_API_DXGI | BS_PE_API_OPENGL32),
          "x64 api_mask=0x%x", info.api_mask);

    /* 3. Pure ARM64 */
    char p_arm64[1024];
    snprintf(p_arm64, sizeof(p_arm64), "%s/arm64.exe", pe_dir);
    write_synth_pe(p_arm64, 0xAA64u, 1, 0x800, NULL, 0u, 0ull);
    CHECK(bs_shopkeep_pe_probe(p_arm64, &info) == 0, "probe arm64");
    CHECK(info.arch == BS_PE_ARCH_ARM64 && info.is_hybrid == 0, "arm64 arch=%d", info.arch);

    /* 4. ARM64EC hybrid PE (Machine=0x8664 + non-zero LoadConfig.CHPEMetadataPointer) */
    char p_ec[1024];
    snprintf(p_ec, sizeof(p_ec), "%s/installinf-arm64ec.exe", pe_dir);
    write_synth_pe(p_ec, 0x8664u, 1, 0x800, NULL, 0u, 0x1400073C0ull);
    CHECK(bs_shopkeep_pe_probe(p_ec, &info) == 0, "probe arm64ec");
    CHECK(info.arch == BS_PE_ARCH_ARM64EC && info.is_hybrid == 1, "arm64ec arch=%d hybrid=%d",
          info.arch, info.is_hybrid);
    CHECK(strcmp(bs_shopkeep_pe_arch_str(info.arch), "arm64ec") == 0, "arch str arm64ec");

    /* 5. Standard D3D12Core + PE32+ RVA delay-load + PE32 legacy VA delay-load */
    char p_d12[1024], p_dly64[1024], p_dly32[1024];
    snprintf(p_d12, sizeof(p_d12), "%s/dx12core.exe", pe_dir);
    static const char *const kD12Dlls[1] = { "D3D12Core.dll" };
    write_synth_pe(p_d12, 0x8664u, 1, 0x800, kD12Dlls, 1u, 0ull);
    CHECK(bs_shopkeep_pe_probe(p_d12, &info) == 0 && info.api_mask == BS_PE_API_D3D12 &&
          info.import_count == 1u && info.delay_import_count == 0u,
          "d3d12core mask=0x%x imp=%u dly=%u", info.api_mask, info.import_count, info.delay_import_count);

    snprintf(p_dly64, sizeof(p_dly64), "%s/delay64.exe", pe_dir);
    static const char *const kDly64Dlls[2] = { "d3d12.dll", "vulkan-1.dll" };
    write_synth_pe_delay(p_dly64, 0x8664u, 1, 1, kDly64Dlls, 2u);
    CHECK(bs_shopkeep_pe_probe(p_dly64, &info) == 0 &&
          info.api_mask == (BS_PE_API_D3D12 | BS_PE_API_VULKAN) &&
          info.import_count == 0u && info.delay_import_count == 2u,
          "delay64 mask=0x%x imp=%u dly=%u", info.api_mask, info.import_count, info.delay_import_count);

    snprintf(p_dly32, sizeof(p_dly32), "%s/delay32_va.exe", pe_dir);
    static const char *const kDly32Dlls[1] = { "d3d9.dll" };
    write_synth_pe_delay(p_dly32, 0x014Cu, 0, 0, kDly32Dlls, 1u);
    CHECK(bs_shopkeep_pe_probe(p_dly32, &info) == 0 &&
          info.api_mask == BS_PE_API_D3D9 &&
          info.import_count == 0u && info.delay_import_count == 1u,
          "delay32 VA mask=0x%x imp=%u dly=%u", info.api_mask, info.import_count, info.delay_import_count);

    /* 6. PE RT_GROUP_ICON extraction, resolution/bpp sorting, and idempotent caching */
    char p_ico_pe[1024], ico_none[1024], ico_out[1024];
    snprintf(p_ico_pe, sizeof(p_ico_pe), "%s/with_icon.exe", pe_dir);
    snprintf(ico_none, sizeof(ico_none), "%s/none.ico", pe_dir);
    snprintf(ico_out, sizeof(ico_out), "%s/extracted.ico", pe_dir);
    write_synth_pe_icon(p_ico_pe);
    CHECK(bs_shopkeep_pe_extract_icon_ico(p_x86, ico_none) == -1, "iconless PE returns -1");
    CHECK(bs_shopkeep_pe_extract_icon_ico(p_ico_pe, ico_out) == 1, "extract icon first write == 1");
    CHECK(bs_shopkeep_pe_extract_icon_ico(p_ico_pe, ico_out) == 0, "extract icon unchanged == 0");
    size_t ico_sz = 0u;
    uint8_t *ico_buf = (uint8_t *)bs_os_read_file_alloc(NULL, ico_out, 4096u, &ico_sz);
    CHECK(ico_buf != NULL && ico_sz == 6u + 32u + 120u + 64u, "ico size=%zu", ico_sz);
    CHECK(ico_buf[2] == 1u && ico_buf[4] == 2u, "ico header count=%u", ico_buf[4]);
    CHECK(ico_buf[6] == 4u && ico_buf[7] == 4u && ico_buf[12] == 32u,
          "largest 4x4 32bpp sorted first: %ux%u %ubpp", ico_buf[6], ico_buf[7], ico_buf[12]);
    CHECK(ico_buf[22] == 2u && ico_buf[23] == 2u && ico_buf[28] == 8u,
          "smaller 2x2 8bpp sorted second: %ux%u %ubpp", ico_buf[22], ico_buf[23], ico_buf[28]);
    bs_mem_host_free(NULL, ico_buf);

    printf("[PASS] T2: bs_shopkeep_pe_probe x86, >5 MiB x64+DLSS, ARM64, ARM64EC CHPE, D3D12, delay-load & icon\n");
}

static void mk_wine_patron_raw(const char *pdir, const char *stem, const char *conf_extra) {
    char b[1024], res[1024], f[1024], body[1024];
    snprintf(b, sizeof(b), "%s/%s.patron", pdir, stem);
    touch_empty(b, "Contents/MacOS/bin_stub");
    snprintf(res, sizeof(res), "%s/Contents/Resources", b);
    (void)bs_os_mkdir_p(res);
    snprintf(f, sizeof(f), "%s/manifest.conf", res);
    snprintf(body, sizeof(body),
             "schema = 1\nstem = %s\nexec = bin_stub\n%s",
             stem, conf_extra ? conf_extra : "");
    write_text_file(f, body);
}

static void populate_fake_build_dir(const char *build_dir) {
    touch_empty(build_dir, "arm64ec/vulkan-1.dll");
    touch_empty(build_dir, "arm64ec/bs_forge_ingress.dll");
    touch_empty(build_dir, "i386/vulkan-1.dll");
    touch_empty(build_dir, "i386/bs_forge_ingress.dll");
    touch_empty(build_dir, "vkd3d/x64/d3d12.dll");
    touch_empty(build_dir, "vkd3d/x64/d3d12core.dll");
    touch_empty(build_dir, "vkd3d/x86/d3d12.dll");
    touch_empty(build_dir, "vkd3d/x86/d3d12core.dll");
    touch_empty(build_dir, "steam_bridge/x86_64-windows/lsteamclient.dll");
    touch_empty(build_dir, "steam_bridge/i386-windows/lsteamclient.dll");
}

static void write_temp_wine_runner_shelf(const char *tmp_dir, char *out_conf, size_t cap) {
    char sdir[1024];
    snprintf(sdir, sizeof(sdir), "%s/shelves_runner/shelf_wine1123", tmp_dir);
    (void)bs_os_mkdir_p(sdir);
    snprintf(out_conf, cap, "%s/shelf.conf", sdir);
    write_text_file(out_conf,
                    "id = shelf_wine1123\n"
                    "title = Wine 11.23 + FEX-Emu (BlacksmithWINE)\n"
                    "family = wine\n"
                    "version = 11.23\n"
                    "kind = runner\n"
                    "default = 1\n"
                    "abi = x86,x64,guest_window\n"
                    "forbids_abi = arm64_x18,arm64ec_x18\n"
                    "root = BlacksmithWINE.app/Contents/SharedSupport/CrossOver\n"
                    "loader = lib/wine/aarch64-unix/wine.app/Contents/MacOS/wine\n"
                    "wineserver = bin/wineserver\n");
}

static void test_t3_canonical_shelves_and_authority(const char *tmp_dir) {
    char bdir[1024], pdir[1024], p[1024];
    snprintf(bdir, sizeof(bdir), "%s/fake_build", tmp_dir);
    snprintf(pdir, sizeof(pdir), "%s/t3_patrons", tmp_dir);
    populate_fake_build_dir(bdir);
    (void)bs_os_mkdir_p(pdir);

    /* Self-contained dxvk.patron + competing d3d10.patron alongside untouched canonical shelf_vkd3d */
    mk_wine_patron_raw(pdir, "dxvk",
                       "provides = driver.d3d9, driver.d3d10, driver.d3d11\n"
                       "requires = driver.vk\n"
                       "wine_requires_staged = vulkan-1.dll\n"
                       "wine_override = native\n"
                       "wine_cap_dll = driver.d3d9 : d3d8.dll, d3d9.dll\n"
                       "wine_cap_dll = driver.d3d10 : d3d10core.dll, d3d10.dll, d3d10_1.dll\n"
                       "wine_cap_dll = driver.d3d11 : d3d11.dll\n"
                       "wine_aux_dll = dxgi.dll : driver.d3d10, driver.d3d11, driver.d3d12\n");
    snprintf(p, sizeof(p), "%s/dxvk.patron", pdir);
    touch_empty(p, "Contents/Resources/wine/x64/d3d8.dll");
    touch_empty(p, "Contents/Resources/wine/x64/d3d9.dll");
    touch_empty(p, "Contents/Resources/wine/x64/d3d10core.dll");
    touch_empty(p, "Contents/Resources/wine/x64/d3d11.dll");
    touch_empty(p, "Contents/Resources/wine/x64/dxgi.dll");
    touch_empty(p, "Contents/Resources/wine/i386/d3d8.dll");
    touch_empty(p, "Contents/Resources/wine/i386/d3d9.dll");
    touch_empty(p, "Contents/Resources/wine/i386/d3d10core.dll");
    touch_empty(p, "Contents/Resources/wine/i386/d3d11.dll");
    touch_empty(p, "Contents/Resources/wine/i386/dxgi.dll");
    mk_wine_patron_raw(pdir, "d3d10", "provides = driver.d3d10\n");

    bs_shelf_catalog_t *cat = bs_shopkeep_shelf_catalog_create(NULL);
    CHECK(cat != NULL, "catalog_create");
    CHECK(bs_shopkeep_shelf_catalog_load_dir(cat, "shopkeep/runner/shelves") == BS_SHELF_OK,
          "load canonical shopkeep/runner/shelves");
    CHECK(bs_shopkeep_shelf_catalog_count(cat) == 3u, "canonical shelf count=%u (want 3)",
          bs_shopkeep_shelf_catalog_count(cat));
    char wine_conf[1024];
    write_temp_wine_runner_shelf(tmp_dir, wine_conf, sizeof(wine_conf));
    CHECK(bs_shopkeep_shelf_catalog_load_file(cat, wine_conf) == BS_SHELF_OK,
          "load external Vineyard shelf_wine1123 fixture");

    /* T3a: Default policy (dxvk ranked ahead of d3d10) -> x64 + i386 dxvk.patron, vkd3d, Steamworks, Mono */
    char pconf[1024];
    snprintf(pconf, sizeof(pconf), "%s/t3a_patrons.conf", tmp_dir);
    write_text_file(pconf, "vk\ndxvk\nd3d10\nvkd3d\n");
    bs_shopkeep_policy_t *pol = bs_shopkeep_policy_create(NULL);
    CHECK(bs_shopkeep_policy_load_file(pol, pconf) == BS_POLICY_OK, "T3a load policy");
    bs_shelf_plan_req_t req;
    (void)bs_mem_zero(NULL, &req, sizeof(req));
    req.build_dir   = bdir;
    req.patrons_dir = pdir;
    req.policy      = pol;
    bs_shelf_plan_t plan;
    char err[256];
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_OK,
          "T3a plan failed: %s", err);
    CHECK(strcmp(plan.runner_id, "shelf_wine1123") == 0, "runner=%s", plan.runner_id);
    CHECK(plan.dxvk_active == 1 && plan.vkd3d_active == 1, "T3a dxvk_active + vkd3d_active");
    CHECK(plan_has_stage(&plan, "vulkan-1.dll", 0) && plan_has_stage(&plan, "vulkan-1.dll", 1),
          "T3a vulkan-1 64+32 staged");
    CHECK(plan_has_stage(&plan, "d3d9.dll", 0) && plan_has_stage(&plan, "d3d9.dll", 1),
          "T3a d3d9 64+32 staged");
    CHECK(plan_has_stage(&plan, "d3d10core.dll", 0) && plan_has_stage(&plan, "d3d11.dll", 0) &&
          plan_has_stage(&plan, "d3d12.dll", 0) && plan_has_stage(&plan, "d3d12core.dll", 0) &&
          plan_has_stage(&plan, "d3d12.dll", 1) && plan_has_stage(&plan, "d3d12core.dll", 1) &&
          plan_has_stage(&plan, "dxgi.dll", 0), "T3a dxvk.patron d3d10/11/dxgi + vkd3d d3d12 64+32 staged");
    CHECK(plan_has_stage(&plan, "lsteamclient.dll", 0) && plan_has_stage(&plan, "lsteamclient.dll", 1),
          "T3a steam bridge 64+32 staged");
    CHECK(strstr(plan.overrides, "winevulkan=d") != NULL &&
          strstr(plan.overrides, "lsteamclient=b") != NULL, "T3a overrides=%s", plan.overrides);
    CHECK(plan_has_runtime(&plan, "shelf_mono") && plan.runtime_ops[0].is_msi == 1 &&
          strcmp(plan.runtime_ops[0].sha256,
                 "df2dfc1665c2511882e7cabd56eafd0c0a3d94e5a7e86f969277f6c189d418d3") == 0,
          "T3a mono runtime sha256");

    /* T3b: Native d3d10 ranked above dxvk + cap:driver.d3d11 = native pin:
     * vkd3d still owns driver.d3d12 -> cross-shelf dxgi.dll stays staged;
     * once driver.d3d12 is also yielded -> dxgi.dll is suppressed. */
    snprintf(pconf, sizeof(pconf), "%s/t3b_patrons.conf", tmp_dir);
    write_text_file(pconf, "vk\nd3d10\ndxvk\nvkd3d\ncap:driver.d3d11 = native\n");
    CHECK(bs_shopkeep_policy_load_file(pol, pconf) == BS_POLICY_OK, "T3b load policy");
    req.policy = pol;
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_OK,
          "T3b plan failed: %s", err);
    CHECK(plan_has_stage(&plan, "d3d9.dll", 0) == 1, "T3b d3d9 still owned by dxvk");
    CHECK(plan_has_stage(&plan, "d3d10core.dll", 0) == 0, "T3b d3d10core yielded to d3d10");
    CHECK(plan_has_stage(&plan, "d3d11.dll", 0) == 0, "T3b d3d11 pinned to native");
    CHECK(plan_has_stage(&plan, "d3d12.dll", 0) == 1 && plan_has_stage(&plan, "dxgi.dll", 0) == 1,
          "T3b dxgi aux co-staged cross-shelf while vkd3d owns d3d12");

    write_text_file(pconf, "vk\nd3d10\ndxvk\nvkd3d\ncap:driver.d3d11 = native\ncap:driver.d3d12 = native\n");
    CHECK(bs_shopkeep_policy_load_file(pol, pconf) == BS_POLICY_OK, "T3b2 load policy");
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_OK,
          "T3b2 plan failed: %s", err);
    CHECK(plan_has_stage(&plan, "d3d12.dll", 0) == 0 && plan_has_stage(&plan, "dxgi.dll", 0) == 0,
          "T3b2 dxgi aux suppressed when d3d10+d3d11+d3d12 all yielded");

    /* T3c: -dxvk disable */
    write_text_file(pconf, "vk\n-dxvk\n");
    CHECK(bs_shopkeep_policy_load_file(pol, pconf) == BS_POLICY_OK, "T3c load policy");
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_OK,
          "T3c plan failed: %s", err);
    CHECK(plan.dxvk_active == 0 && plan_has_stage(&plan, "d3d9.dll", 0) == 0,
          "T3c -dxvk disables all DXVK staging");

    /* T3d: Fail-closed per-arch requires_staged = vulkan-1.dll */
    write_text_file(pconf, "vk\ndxvk\nd3d10\nvkd3d\n");
    CHECK(bs_shopkeep_policy_load_file(pol, pconf) == BS_POLICY_OK, "T3d load policy");
    char i386_vk[1024];
    snprintf(i386_vk, sizeof(i386_vk), "%s/i386/vulkan-1.dll", bdir);
    CHECK(bs_os_unlink(i386_vk) == 0, "unlink i386/vulkan-1.dll");
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_OK,
          "T3d plan failed: %s", err);
    CHECK(plan_has_stage(&plan, "d3d9.dll", 0) == 1 && plan_has_stage(&plan, "d3d11.dll", 0) == 1,
          "T3d x64 DXVK still staged");
    CHECK(plan_has_stage(&plan, "d3d9.dll", 1) == 0 && plan_has_stage(&plan, "d3d11.dll", 1) == 0 &&
          plan_has_stage(&plan, "dxgi.dll", 1) == 0,
          "T3d i386 DXVK blocked when i386 vulkan-1.dll missing");

    bs_shopkeep_policy_destroy(pol);
    bs_shopkeep_shelf_catalog_destroy(cat);
    printf("[PASS] T3: Canonical shelves, Patron Load Authority, and per-arch fail-closed gating\n");
}

static void test_t4_abi_enforcement(const char *tmp_dir) {
    char bad_dir[1024], bad_conf[1024];
    snprintf(bad_dir, sizeof(bad_dir), "%s/shelves_abi/shelf_mono_arm64_bad", tmp_dir);
    (void)bs_os_mkdir_p(bad_dir);
    snprintf(bad_conf, sizeof(bad_conf), "%s/shelf.conf", bad_dir);
    write_text_file(bad_conf,
                    "id = shelf_mono_arm64_bad\n"
                    "family = dotnet\n"
                    "kind = runtime\n"
                    "default = 1\n"
                    "abi = arm64ec_x18\n"
                    "install_msi = bad-arm64.msi\n");

    bs_shelf_catalog_t *cat = bs_shopkeep_shelf_catalog_create(NULL);
    char wine_conf[1024];
    write_temp_wine_runner_shelf(tmp_dir, wine_conf, sizeof(wine_conf));
    CHECK(bs_shopkeep_shelf_catalog_load_file(cat, wine_conf) ==
          BS_SHELF_OK, "load runner");
    CHECK(bs_shopkeep_shelf_catalog_load_file(cat, bad_conf) == BS_SHELF_OK, "load bad abi shelf");

    /* T4a: Default soft-reject recorded in plan.rejected[] */
    bs_shelf_plan_req_t req;
    (void)bs_mem_zero(NULL, &req, sizeof(req));
    bs_shelf_plan_t plan;
    char err[256];
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_OK,
          "T4a soft-reject returns OK");
    CHECK(plan_has_runtime(&plan, "shelf_mono_arm64_bad") == 0, "T4a bad shelf omitted");
    CHECK(plan.rejected_count == 1u &&
          strcmp(plan.rejected[0].shelf_id, "shelf_mono_arm64_bad") == 0 &&
          strstr(plan.rejected[0].reason, "forbidden") != NULL,
          "T4a rejected[0]=%s (%s)", plan.rejected[0].shelf_id, plan.rejected[0].reason);

    /* T4b: Explicit request fails closed with BS_SHELF_ERR_ABI */
    const char *want[1] = { "shelf_mono_arm64_bad" };
    req.requested_shelves = want;
    req.requested_count   = 1u;
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_ERR_ABI,
          "T4b explicit bad ABI fails closed");
    CHECK(strstr(err, "forbidden") != NULL, "T4b err=%s", err);

    bs_shopkeep_shelf_catalog_destroy(cat);
    printf("[PASS] T4: Shelf ABI enforcement blocks arm64ec_x18 on guest_window runner\n");
}

static void test_t5_multiframework_and_sha256(const char *tmp_dir) {
    char sroot[1024], c_dn48[1024], c_j17[1024];
    snprintf(sroot, sizeof(sroot), "%s/shelves_multi", tmp_dir);
    snprintf(c_dn48, sizeof(c_dn48), "%s/shelf_dotnet48/shelf.conf", sroot);
    snprintf(c_j17, sizeof(c_j17), "%s/shelf_java17/shelf.conf", sroot);
    char d1[1024], d2[1024];
    snprintf(d1, sizeof(d1), "%s/shelf_dotnet48", sroot);
    snprintf(d2, sizeof(d2), "%s/shelf_java17", sroot);
    (void)bs_os_mkdir_p(d1);
    (void)bs_os_mkdir_p(d2);

    write_text_file(c_dn48,
                    "id = shelf_dotnet48\n"
                    "family = dotnet\n"
                    "version = 4.8\n"
                    "kind = runtime\n"
                    "default = 0\n"
                    "abi = x86,x64\n"
                    "conflicts_family = dotnet\n"
                    "detect_rel = drive_c/windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll\n"
                    "install_exe = ndp48-web.exe\n"
                    "install_args = /q /norestart\n"
                    "reg_user = Software\\\\Wine\\\\DllOverrides | mscoree | \"native\"\n"
                    "env = COMPlus_EnableDiagnostics=0\n");

    write_text_file(c_j17,
                    "id = shelf_java17\n"
                    "family = java\n"
                    "version = 17.0\n"
                    "kind = runtime\n"
                    "default = 0\n"
                    "abi = x64\n"
                    "detect_rel = drive_c/java17/bin/java.exe\n"
                    "install_msi = temurin17.msi\n"
                    "reg_sys = System\\\\CurrentControlSet\\\\Control\\\\Session Manager\\\\Environment | JAVA_HOME | \"C:\\\\java17\"\n"
                    "env = JAVA_HOME=C:\\\\java17\n");

    bs_shelf_catalog_t *cat = bs_shopkeep_shelf_catalog_create(NULL);
    CHECK(bs_shopkeep_shelf_catalog_load_dir(cat, "shopkeep/runner/shelves") == BS_SHELF_OK,
          "T5 load canonical");
    CHECK(bs_shopkeep_shelf_catalog_load_dir(cat, sroot) == BS_SHELF_OK, "T5 load extra runtimes");

    /* T5a: Default -> Mono active, dotnet48 & java17 dormant */
    bs_shelf_plan_req_t req;
    (void)bs_mem_zero(NULL, &req, sizeof(req));
    bs_shelf_plan_t plan;
    char err[256];
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_OK, "T5a");
    CHECK(plan_has_runtime(&plan, "shelf_mono") == 1 &&
          plan_has_runtime(&plan, "shelf_dotnet48") == 0 &&
          plan_has_runtime(&plan, "shelf_java17") == 0, "T5a default runtimes");

    /* T5b: Request dotnet48 + java17 -> dotnet48 displaces Mono, java17 coexists */
    const char *want_multi[2] = { "shelf_dotnet48", "shelf_java17" };
    req.requested_shelves = want_multi;
    req.requested_count   = 2u;
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_OK,
          "T5b plan failed: %s", err);
    CHECK(plan_has_runtime(&plan, "shelf_mono") == 0, "T5b Mono displaced by dotnet48");
    CHECK(plan_has_runtime(&plan, "shelf_dotnet48") == 1 &&
          plan_has_runtime(&plan, "shelf_java17") == 1, "T5b dotnet48+java17 active");
    CHECK(plan_has_env(&plan, "COMPlus_EnableDiagnostics", "0") == 1 &&
          plan_has_env(&plan, "JAVA_HOME", "C:\\\\java17") == 1, "T5b env ops");
    CHECK(plan.reg_count == 2u && plan.reg_ops[0].is_system_reg == 0 &&
          plan.reg_ops[1].is_system_reg == 1, "T5b reg_user + reg_sys ops");

    /* T5c: Conflicting explicit requests fail closed */
    const char *want_conflict[2] = { "shelf_mono", "shelf_dotnet48" };
    req.requested_shelves = want_conflict;
    req.requested_count   = 2u;
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_ERR_INVALID,
          "T5c conflicting explicit requests fail closed");

    /* T5d: Missing explicit request fails closed */
    const char *want_missing[1] = { "shelf_does_not_exist" };
    req.requested_shelves = want_missing;
    req.requested_count   = 1u;
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_ERR_NOENT,
          "T5d missing explicit request fails closed");

    /* T5e: SHA-256 verification via Bellows */
    char hash_file[1024];
    snprintf(hash_file, sizeof(hash_file), "%s/abc.bin", tmp_dir);
    write_text_file(hash_file, "abc");
    CHECK(bs_shopkeep_shelf_verify_sha256(
              hash_file,
              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == BS_SHELF_OK,
          "T5e sha256 match");
    CHECK(bs_shopkeep_shelf_verify_sha256(
              hash_file,
              "0000000000000000000000000000000000000000000000000000000000000000") == BS_SHELF_ERR_SHA256,
          "T5e sha256 mismatch rejected");
    CHECK(bs_shopkeep_shelf_verify_sha256(
              "/nonexistent/bs_shelf_missing.bin",
              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == BS_SHELF_ERR_NOENT,
          "T5e missing file returns NOENT");

    bs_shopkeep_shelf_catalog_destroy(cat);
    printf("[PASS] T5: Multi-framework displacement/coexistence, conflict fail-closed, and SHA-256\n");
}

static void test_t6_cross_shelf_aux_staging(const char *tmp_dir) {
    char bdir[1024], sdir[1024], pconf[1024], path[1024];
    snprintf(bdir, sizeof(bdir), "%s/t6_build", tmp_dir);
    snprintf(sdir, sizeof(sdir), "%s/t6_shelves", tmp_dir);
    touch_empty(bdir, "arm64ec/vulkan-1.dll");
    touch_empty(bdir, "i386/vulkan-1.dll");
    touch_empty(bdir, "dxvk/x64/d3d11.dll");
    touch_empty(bdir, "dxvk/x64/dxgi.dll");
    touch_empty(bdir, "dxvk/x32/dxgi.dll");
    touch_empty(bdir, "vkd3d/x64/d3d12.dll");
    touch_empty(bdir, "vkd3d/x64/d3d12core.dll");
    touch_empty(bdir, "vkd3d/x86/d3d12.dll");
    touch_empty(bdir, "vkd3d/x86/d3d12core.dll");

    snprintf(path, sizeof(path), "%s/shelf_a_dxvk", sdir);
    (void)bs_os_mkdir_p(path);
    snprintf(path, sizeof(path), "%s/shelf_a_dxvk/shelf.conf", sdir);
    write_text_file(path,
                    "id = shelf_a_dxvk\nkind = guest_libs\ndefault = 1\nabi = x86,x64\n"
                    "patron = dxvk\nrequires_staged = vulkan-1.dll\npayload_dir_fallback = dxvk\n"
                    "sys32_dir = x64\nsyswow64_dir = x32\noverride = native\n"
                    "cap_dll = driver.d3d11 : d3d11.dll : d3d11\n"
                    "cap_aux_if_any = dxgi.dll : driver.d3d11,driver.d3d12\n");
    snprintf(path, sizeof(path), "%s/shelf_z_vkd3d", sdir);
    (void)bs_os_mkdir_p(path);
    snprintf(path, sizeof(path), "%s/shelf_z_vkd3d/shelf.conf", sdir);
    write_text_file(path,
                    "id = shelf_z_vkd3d\nkind = guest_libs\ndefault = 1\nabi = x86,x64\n"
                    "patron = vkd3d\nrequires_staged = vulkan-1.dll\npayload_dir_fallback = vkd3d\n"
                    "sys32_dir = x64\nsyswow64_dir = x86\noverride = native\n"
                    "cap_dll = driver.d3d12 : d3d12.dll,d3d12core.dll : d3d12\n");

    bs_shelf_catalog_t *cat = bs_shopkeep_shelf_catalog_create(NULL);
    CHECK(cat != NULL && bs_shopkeep_shelf_catalog_load_dir(cat, sdir) == BS_SHELF_OK, "T6 load");

    /* T6a: Pin d3d11 away from dxvk -> vkd3d wins d3d12 (loaded AFTER shelf_a_dxvk) -> dxgi.dll still co-staged */
    snprintf(pconf, sizeof(pconf), "%s/t6_patrons.conf", tmp_dir);
    write_text_file(pconf, "vk\ndxvk\nvkd3d\ncap:driver.d3d11 = native\n");
    bs_shopkeep_policy_t *pol = bs_shopkeep_policy_create(NULL);
    CHECK(bs_shopkeep_policy_load_file(pol, pconf) == BS_POLICY_OK, "T6a policy");

    bs_shelf_plan_req_t req;
    bs_shelf_plan_t plan;
    char err[256];
    (void)bs_mem_zero(NULL, &req, sizeof(req));
    req.build_dir = bdir;
    req.policy    = pol;
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_OK,
          "T6a plan failed: %s", err);
    CHECK(plan.vkd3d_active == 1 && plan.dxvk_active == 1, "T6a vkd3d_active + dxvk_active");
    CHECK(plan_has_stage(&plan, "d3d11.dll", 0) == 0, "T6a d3d11 yielded");
    CHECK(plan_has_stage(&plan, "d3d12.dll", 0) == 1 && plan_has_stage(&plan, "d3d12core.dll", 0) == 1 &&
          plan_has_stage(&plan, "d3d12.dll", 1) == 1 && plan_has_stage(&plan, "d3d12core.dll", 1) == 1,
          "T6a d3d12 + d3d12core x64+x86 staged");
    CHECK(plan_has_stage(&plan, "dxgi.dll", 0) == 1 && plan_has_stage(&plan, "dxgi.dll", 1) == 1,
          "T6a dxgi.dll co-staged cross-shelf for driver.d3d12");

    /* T6b: no_vkd3d=1 suppresses d3d12 AND cross-shelf dxgi.dll */
    req.no_vkd3d = 1;
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_OK,
          "T6b plan failed: %s", err);
    CHECK(plan.vkd3d_active == 0 && plan_has_stage(&plan, "d3d12.dll", 0) == 0 &&
          plan_has_stage(&plan, "dxgi.dll", 0) == 0, "T6b no_vkd3d suppresses d3d12 + dxgi");

    bs_shopkeep_policy_destroy(pol);
    bs_shopkeep_shelf_catalog_destroy(cat);
    printf("[PASS] T6: Cross-shelf cap_aux_if_any (DXGI co-staging for D3D12) and no_vkd3d toggle\n");
}

typedef struct t7_scan_acc {
    uint32_t             count;
    bs_patron_manifest_t items[8];
} t7_scan_acc_t;

static int t7_scan_cb(const bs_patron_manifest_t *m, const char *entry_path, void *ctx) {
    (void)entry_path;
    t7_scan_acc_t *a = (t7_scan_acc_t *)ctx;
    if (a->count < 8u) a->items[a->count++] = *m;
    return 0;
}

static void test_t7_patron_manifest(const char *tmp_dir) {
    char pdir[1024], bdir[1024], macos_dir[1024], res_dir[1024], conf[1024], execp[1024];
    snprintf(pdir, sizeof(pdir), "%s/patrons_scan", tmp_dir);
    snprintf(bdir, sizeof(bdir), "%s/dxvk.patron", pdir);
    snprintf(macos_dir, sizeof(macos_dir), "%s/Contents/MacOS", bdir);
    snprintf(res_dir, sizeof(res_dir), "%s/Contents/Resources", bdir);
    CHECK(bs_os_mkdir_p(macos_dir) == 0 && bs_os_mkdir_p(res_dir) == 0, "T7 mkdir bundle");

    snprintf(execp, sizeof(execp), "%s/dxvk", macos_dir);
    write_text_file(execp, "MH_BUNDLE_PLACEHOLDER");
    snprintf(conf, sizeof(conf), "%s/manifest.conf", res_dir);
    write_text_file(conf,
                    "# DXVK bundle manifest\n"
                    "schema = 1\n"
                    "stem = dxvk\n"
                    "title = DXVK (D3D9 / D3D10 / D3D11 over Vulkan)\n"
                    "version = 2.7.1\n"
                    "sdk_abi = 1\n"
                    "exec = dxvk\n"
                    "provides = driver.d3d9, driver.d3d10, driver.d3d11\n"
                    "requires = driver.vk\n");

    /* Also create a flat .dylib, a flat .bsmith Cast, a hidden .patron (must skip), and a broken .patron. */
    touch_empty(pdir, "p_legacy.dylib");
    touch_empty(pdir, "vol.bsmith");
    char hid_dir[1024], broken_dir[1024];
    snprintf(hid_dir, sizeof(hid_dir), "%s/.hidden.patron/Contents/MacOS", pdir);
    snprintf(broken_dir, sizeof(broken_dir), "%s/broken.patron/Contents/Resources", pdir);
    (void)bs_os_mkdir_p(hid_dir);
    (void)bs_os_mkdir_p(broken_dir);
    touch_empty(hid_dir, ".hidden");

    char resolved[1024];
    char bdir_slash[1024];
    snprintf(bdir_slash, sizeof(bdir_slash), "%s/", bdir);
    CHECK(bs_shopkeep_patron_resolve_exec(bdir_slash, resolved, sizeof(resolved)) == BS_PATRON_MANIFEST_OK &&
          strcmp(resolved, execp) == 0, "T7 resolve_exec '%s'", resolved);

    bs_patron_manifest_t m;
    CHECK(bs_shopkeep_patron_inspect(bdir, &m) == BS_PATRON_MANIFEST_OK, "T7 inspect dxvk.patron");
    CHECK(m.is_bundle == 1u && strcmp(m.stem, "dxvk") == 0 && strcmp(m.exec_name, "dxvk") == 0 &&
          strcmp(m.version, "2.7.1") == 0 && m.sdk_abi == 1u &&
          strcmp(m.display_name, "DXVK (D3D9 / D3D10 / D3D11 over Vulkan)") == 0,
          "T7 metadata stem='%s' ver='%s' title='%s'", m.stem, m.version, m.display_name);
    CHECK(m.provides_count == 3u && strcmp(m.provides[0], "driver.d3d9") == 0 &&
          strcmp(m.provides[1], "driver.d3d10") == 0 && strcmp(m.provides[2], "driver.d3d11") == 0 &&
          m.requires_count == 1u && strcmp(m.requires[0], "driver.vk") == 0,
          "T7 provides=%u requires=%u", m.provides_count, m.requires_count);

    t7_scan_acc_t acc;
    (void)bs_mem_zero(NULL, &acc, sizeof(acc));
    int n = bs_shopkeep_patron_scan_dir(pdir, t7_scan_cb, &acc);
    CHECK(n == 3 && acc.count == 3u && strcmp(acc.items[0].stem, "dxvk") == 0 &&
          acc.items[0].is_bundle == 1u && strcmp(acc.items[1].stem, "legacy") == 0 &&
          acc.items[1].is_bundle == 0u && strcmp(acc.items[2].stem, "vol") == 0 &&
          acc.items[2].is_bundle == 0u,
          "T7 multi-format scan n=%d items='%s','%s','%s'", n,
          acc.items[0].stem, acc.items[1].stem, acc.items[2].stem);
    printf("[PASS] T7: bs_shopkeep_patron_manifest (.patron bundle + manifest.conf + dual scan)\n");
}

static void make_mock_patron_bundle(const char *pdir, const char *stem, const char *provides,
                                    const char *requires) {
    char macos[1024], res[1024], execp[1024], conf[1024], body[512];
    snprintf(macos, sizeof(macos), "%s/%s.patron/Contents/MacOS", pdir, stem);
    snprintf(res, sizeof(res), "%s/%s.patron/Contents/Resources", pdir, stem);
    (void)bs_os_mkdir_p(macos);
    (void)bs_os_mkdir_p(res);
    snprintf(execp, sizeof(execp), "%s/%s", macos, stem);
    write_text_file(execp, "MH_BUNDLE_PLACEHOLDER");
    snprintf(conf, sizeof(conf), "%s/manifest.conf", res);
    snprintf(body, sizeof(body),
             "schema = 1\nstem = %s\ntitle = %s Patron\nversion = 1.0.0\nsdk_abi = 1\n"
             "exec = %s\nprovides = %s\nrequires = %s\n",
             stem, stem, stem, provides ? provides : "", requires ? requires : "");
    write_text_file(conf, body);
}

static void test_t8_cap_check(const char *tmp_dir) {
    char pdir_vk[1024], pdir_dxvk_only[1024], pdir_full[1024], pconf[1024];
    snprintf(pdir_vk, sizeof(pdir_vk), "%s/t8_vk_only", tmp_dir);
    snprintf(pdir_dxvk_only, sizeof(pdir_dxvk_only), "%s/t8_dxvk_only", tmp_dir);
    snprintf(pdir_full, sizeof(pdir_full), "%s/t8_full", tmp_dir);
    (void)bs_os_mkdir_p(pdir_vk);
    (void)bs_os_mkdir_p(pdir_dxvk_only);
    (void)bs_os_mkdir_p(pdir_full);

    make_mock_patron_bundle(pdir_vk, "vk", "driver.vk", "");
    make_mock_patron_bundle(pdir_dxvk_only, "dxvk", "driver.d3d9, driver.d3d10, driver.d3d11", "driver.vk");
    make_mock_patron_bundle(pdir_full, "vk", "driver.vk", "");
    make_mock_patron_bundle(pdir_full, "dxvk", "driver.d3d9, driver.d3d10, driver.d3d11", "driver.vk");
    make_mock_patron_bundle(pdir_full, "vkd3d", "driver.d3d12", "driver.vk");
    make_mock_patron_bundle(pdir_full, "overlay", "feature.overlay", "");

    bs_cap_check_result_t r;
    char msg[512], apis[128], miss[256], dis[256];

    /* 1. DX9 game with only vk.patron installed -> missing driver.d3d9 */
    CHECK(bs_shopkeep_cap_check(BS_PE_API_D3D9, pdir_vk, NULL, &r) == BS_CAP_CHECK_MISSING, "T8a missing dx9");
    CHECK(r.required_count == 1u && r.missing_count == 1u && r.disabled_count == 0u &&
          r.overlay_installed == 0 && r.gap_count == 1u &&
          strcmp(r.gaps[0].capability, "driver.d3d9") == 0,
          "T8a gaps miss=%u dis=%u ovl=%d", r.missing_count, r.disabled_count, r.overlay_installed);
    bs_shopkeep_cap_format_summary(&r, msg, sizeof(msg));
    CHECK(strstr(msg, "DirectX 9") != NULL && strstr(msg, "driver.d3d9") != NULL, "T8a msg='%s'", msg);

    /* 2. DX9 game with dxvk.patron installed but vk.patron missing -> transitive driver.vk missing */
    CHECK(bs_shopkeep_cap_check(BS_PE_API_D3D9, pdir_dxvk_only, NULL, &r) == BS_CAP_CHECK_MISSING,
          "T8b transitive vk missing");
    CHECK(r.missing_count == 1u && r.gap_count == 1u &&
          strcmp(r.gaps[0].capability, "driver.vk") == 0 &&
          strcmp(r.gaps[0].via_patron, "dxvk") == 0,
          "T8b via='%s' cap='%s'", r.gaps[0].via_patron, r.gaps[0].capability);

    /* 3. Full Patrons installed, but dxvk disabled in patrons.conf -> disabled_count == 1 */
    snprintf(pconf, sizeof(pconf), "%s/t8_patrons.conf", tmp_dir);
    write_text_file(pconf, "vk\n-dxvk\nvkd3d\noverlay\n");
    bs_shopkeep_policy_t *pol = bs_shopkeep_policy_create(NULL);
    CHECK(bs_shopkeep_policy_load_file(pol, pconf) == BS_POLICY_OK, "T8c load policy");
    CHECK(bs_shopkeep_cap_check(BS_PE_API_D3D9, pdir_full, pol, &r) == BS_CAP_CHECK_MISSING,
          "T8c disabled dxvk");
    CHECK(r.missing_count == 0u && r.disabled_count == 1u && r.overlay_installed == 1 &&
          strcmp(r.gaps[0].disabled_stem, "dxvk") == 0,
          "T8c dis=%u stem='%s'", r.disabled_count, r.gaps[0].disabled_stem);
    bs_shopkeep_cap_format_csv(&r, apis, sizeof(apis), miss, sizeof(miss), dis, sizeof(dis));
    CHECK(strcmp(apis, "DirectX 9") == 0 && miss[0] == '\0' && strstr(dis, "driver.d3d9 (dxvk)") != NULL,
          "T8c csv apis='%s' miss='%s' dis='%s'", apis, miss, dis);
    bs_shopkeep_policy_destroy(pol);

    /* 4. Full Patrons enabled -> DX9 + D3D12 + Vulkan all satisfied */
    CHECK(bs_shopkeep_cap_check(BS_PE_API_D3D9 | BS_PE_API_D3D12 | BS_PE_API_VULKAN,
                                pdir_full, NULL, &r) == BS_CAP_CHECK_OK, "T8d all satisfied");
    CHECK(r.required_count == 3u && r.missing_count == 0u && r.disabled_count == 0u &&
          r.overlay_installed == 1, "T8d req=%u ovl=%d", r.required_count, r.overlay_installed);

    /* 5. DXGI PE import requires agnostic driver.dxgi (satisfied by display.patron) */
    CHECK(bs_shopkeep_cap_check(BS_PE_API_DXGI, pdir_full, NULL, &r) == BS_CAP_CHECK_MISSING &&
          r.missing_count == 1u && strcmp(r.gaps[0].capability, "driver.dxgi") == 0,
          "T8e missing driver.dxgi");
    make_mock_patron_bundle(pdir_full, "display", "driver.display, driver.dxgi", "");
    CHECK(bs_shopkeep_cap_check(BS_PE_API_DXGI | BS_PE_API_D3D12, pdir_full, NULL, &r) == BS_CAP_CHECK_OK &&
          r.required_count == 2u, "T8e dxgi satisfied by display.patron");
    printf("[PASS] T8: bs_shopkeep_cap_check missing, transitive requires, disabled policy, DXGI & full pass\n");
}

static void test_t9_patron_wine_spec(const char *tmp_dir) {
    char pdir[1024], b_wine[1024], b_plain[1024], d[1024], f[1024];
    snprintf(pdir, sizeof(pdir), "%s/t9_patrons", tmp_dir);
    snprintf(b_wine, sizeof(b_wine), "%s/demo_wine.patron", pdir);
    snprintf(b_plain, sizeof(b_plain), "%s/plain.patron", pdir);

    snprintf(d, sizeof(d), "%s/Contents/MacOS", b_wine); (void)bs_os_mkdir_p(d);
    snprintf(d, sizeof(d), "%s/Contents/Resources/wine/arm64ec", b_wine); (void)bs_os_mkdir_p(d);
    snprintf(d, sizeof(d), "%s/Contents/Resources/wine/i386", b_wine); (void)bs_os_mkdir_p(d);
    snprintf(f, sizeof(f), "%s/Contents/MacOS/demo_wine", b_wine); write_text_file(f, "BIN");
    snprintf(f, sizeof(f), "%s/Contents/Resources/manifest.conf", b_wine);
    write_text_file(f,
                    "schema = 1\nstem = demo_wine\nexec = demo_wine\n"
                    "wine_dlls = Demo_Api.DLL, ../evil.dll, bad_no_ext, helper.dll\n"
                    "wine_cap_dll = driver.d3d11 : d3d11.dll, ../bad.dll\n"
                    "wine_fallback_cap_dll = driver.dxgi : dxgi.dll\n"
                    "wine_aux_dll = dxgi.dll : driver.d3d10, driver.d3d11, driver.d3d12\n"
                    "wine_dll_alias = nvngx_dlss.dll : _nvngx.dll\n"
                    "wine_dll_alias = ../bad.dll : _nvngx.dll\n"
                    "wine_requires_staged = Vulkan-1.DLL\n"
                    "wine_cert = bs_ngx_root.json\n"
                    "wine_gate = DLSS\n"
                    "wine_override = native,builtin\n"
                    "wine_if_present = game_marker.dat\n"
                    "wine_copy = 1\n");

    make_mock_patron_bundle(pdir, "plain", "feature.plain", "");

    bs_patron_wine_spec_t ws;
    CHECK(bs_shopkeep_patron_inspect_wine(b_wine, &ws) == BS_PATRON_MANIFEST_OK, "T9a inspect wine bundle");
    CHECK(ws.dll_count == 2u && strcmp(ws.dlls[0], "demo_api.dll") == 0 &&
          strcmp(ws.dlls[1], "helper.dll") == 0 &&
          strcmp(ws.override_mode, "native,builtin") == 0 &&
          strcmp(ws.if_present, "game_marker.dat") == 0 &&
          ws.has_arm64ec == 1u && ws.has_x64 == 0u && ws.has_i386 == 1u && ws.copy_file == 1u &&
          ws.cap_dll_count == 2u && strcmp(ws.cap_dlls[0].cap_name, "driver.d3d11") == 0 &&
          ws.cap_dlls[0].dll_count == 1u && strcmp(ws.cap_dlls[0].dlls[0], "d3d11.dll") == 0 &&
          strcmp(ws.cap_dlls[1].cap_name, "driver.dxgi") == 0 &&
          ws.cap_dlls[1].dll_count == 1u && strcmp(ws.cap_dlls[1].dlls[0], "dxgi.dll") == 0 &&
          ws.cap_fallback_mask == (1u << 1u) &&
          ws.aux_dll_count == 1u && strcmp(ws.aux_dlls[0].dll_name, "dxgi.dll") == 0 &&
          ws.aux_dlls[0].trigger_count == 3u && strcmp(ws.aux_dlls[0].triggers[2], "driver.d3d12") == 0 &&
          ws.alias_count == 1u && strcmp(ws.aliases[0].dst_dll, "nvngx_dlss.dll") == 0 &&
          strcmp(ws.aliases[0].src_dll, "_nvngx.dll") == 0 &&
          strcmp(ws.requires_staged, "vulkan-1.dll") == 0 &&
          strcmp(ws.cert_file, "bs_ngx_root.json") == 0 &&
          strcmp(ws.gate, "dlss") == 0,
          "T9a spec cnt=%u cap=%u aux=%u alias=%u req='%s' cert='%s' gate='%s'",
          ws.dll_count, ws.cap_dll_count, ws.aux_dll_count, ws.alias_count,
          ws.requires_staged, ws.cert_file, ws.gate);

    CHECK(bs_shopkeep_patron_inspect_wine(b_plain, &ws) == BS_PATRON_MANIFEST_OK &&
          ws.dll_count == 0u && ws.cap_dll_count == 0u && ws.cap_fallback_mask == 0u &&
          ws.aux_dll_count == 0u &&
          ws.alias_count == 0u && ws.requires_staged[0] == '\0' && ws.cert_file[0] == '\0' &&
          ws.gate[0] == '\0' && strcmp(ws.override_mode, "native") == 0 &&
          ws.has_arm64ec == 0u && ws.has_x64 == 0u && ws.has_i386 == 0u,
          "T9b plain bundle has 0 wine rules");
    CHECK(bs_shopkeep_patron_inspect_wine("/nonexistent/path.patron", &ws) == BS_PATRON_MANIFEST_ERR_NOENT,
          "T9c missing path returns NOENT");
    printf("[PASS] T9: bs_shopkeep_patron_inspect_wine (dlls, cap_dll, aux_dll, alias, req, cert, gate)\n");
}

static const char *plan_stage_src(const bs_shelf_plan_t *plan, const char *dll, int is_wow64) {
    for (uint32_t i = 0u; i < plan->stage_count; i++) {
        if (plan->stage_ops[i].is_wow64 == is_wow64 &&
            strcasecmp(plan->stage_ops[i].dll_name, dll) == 0) {
            return plan->stage_ops[i].src_path;
        }
    }
    return NULL;
}

static void test_t10_unified_patron_wine_planner(const char *tmp_dir) {
    char pdir[1024], bdir[1024], sdir[1024], pconf[1024], p[1024];
    snprintf(pdir, sizeof(pdir), "%s/t10_patrons", tmp_dir);
    snprintf(bdir, sizeof(bdir), "%s/t10_build", tmp_dir);
    snprintf(sdir, sizeof(sdir), "%s/t10_shelves", tmp_dir);
    (void)bs_os_mkdir_p(pdir);
    (void)bs_os_mkdir_p(bdir);
    (void)bs_os_mkdir_p(sdir);

    /* Foundation vk.patron (no legacy vulkan-1.dll in build_dir!) */
    mk_wine_patron_raw(pdir, "vk", "provides = driver.vk\nwine_dlls = vulkan-1.dll\n");
    snprintf(p, sizeof(p), "%s/vk.patron", pdir);
    touch_empty(p, "Contents/Resources/wine/arm64ec/vulkan-1.dll");
    touch_empty(p, "Contents/Resources/wine/i386/vulkan-1.dll");

    /* Dependent dxvk.patron with wine_cap_dll + wine_aux_dll + wine_requires_staged */
    mk_wine_patron_raw(pdir, "dxvk",
                       "provides = driver.d3d9, driver.d3d10, driver.d3d11\n"
                       "requires = driver.vk\n"
                       "wine_requires_staged = vulkan-1.dll\n"
                       "wine_cap_dll = driver.d3d9 : d3d9.dll\n"
                       "wine_cap_dll = driver.d3d10 : d3d10core.dll\n"
                       "wine_cap_dll = driver.d3d11 : d3d11.dll\n"
                       "wine_aux_dll = dxgi.dll : driver.d3d10, driver.d3d11, driver.d3d12\n");
    snprintf(p, sizeof(p), "%s/dxvk.patron", pdir);
    touch_empty(p, "Contents/Resources/wine/x64/d3d9.dll");
    touch_empty(p, "Contents/Resources/wine/x64/d3d10core.dll");
    touch_empty(p, "Contents/Resources/wine/x64/d3d11.dll");
    touch_empty(p, "Contents/Resources/wine/x64/dxgi.dll");
    touch_empty(p, "Contents/Resources/wine/i386/d3d9.dll");
    touch_empty(p, "Contents/Resources/wine/i386/d3d11.dll");
    touch_empty(p, "Contents/Resources/wine/i386/dxgi.dll");

    /* Competing alt_d3d.patron claiming driver.d3d11 (zero hardcoded competitor names!) */
    mk_wine_patron_raw(pdir, "alt_d3d",
                       "provides = driver.d3d11\n"
                       "wine_requires_staged = vulkan-1.dll\n"
                       "wine_cap_dll = driver.d3d11 : d3d11.dll\n");
    snprintf(p, sizeof(p), "%s/alt_d3d.patron", pdir);
    touch_empty(p, "Contents/Resources/wine/x64/d3d11.dll");

    /* Gated dlss.patron with alias + cert */
    mk_wine_patron_raw(pdir, "dlss",
                       "provides = polish.dlss\n"
                       "wine_gate = dlss\n"
                       "wine_dlls = _nvngx.dll, sl.interposer.dll\n"
                       "wine_dll_alias = nvngx_dlss.dll : _nvngx.dll\n"
                       "wine_cert = bs_ngx_root.json\n");
    snprintf(p, sizeof(p), "%s/dlss.patron", pdir);
    touch_empty(p, "Contents/Resources/wine/arm64ec/_nvngx.dll");
    touch_empty(p, "Contents/Resources/wine/arm64ec/sl.interposer.dll");
    touch_empty(p, "Contents/Resources/wine/bs_ngx_root.json");

    /* Untouched shelf_vkd3d (driver.d3d12) coexisting in Shelves/ */
    touch_empty(bdir, "vkd3d/x64/d3d12.dll");
    touch_empty(bdir, "vkd3d/x64/d3d12core.dll");
    snprintf(p, sizeof(p), "%s/shelf_vkd3d", sdir);
    (void)bs_os_mkdir_p(p);
    snprintf(p, sizeof(p), "%s/shelf_vkd3d/shelf.conf", sdir);
    write_text_file(p,
                    "id = shelf_vkd3d\nkind = guest_libs\ndefault = 1\nabi = x86,x64\n"
                    "patron = vkd3d\nrequires_staged = vulkan-1.dll\npayload_dir_fallback = vkd3d\n"
                    "sys32_dir = x64\noverride = native\n"
                    "cap_dll = driver.d3d12 : d3d12.dll,d3d12core.dll : d3d12\n");

    bs_shelf_catalog_t *cat = bs_shopkeep_shelf_catalog_create(NULL);
    CHECK(bs_shopkeep_shelf_catalog_load_dir(cat, sdir) == BS_SHELF_OK, "T10 load shelves");
    bs_shopkeep_policy_t *pol = bs_shopkeep_policy_create(NULL);
    snprintf(pconf, sizeof(pconf), "%s/t10_patrons.conf", tmp_dir);

    /* T10a: dxvk ranked ahead of alt_d3d; force_dlss = -1 suppresses dlss; vk satisfies dxvk + shelf_vkd3d */
    write_text_file(pconf, "vk\ndxvk\nalt_d3d\nvkd3d\ndlss\n");
    CHECK(bs_shopkeep_policy_load_file(pol, pconf) == BS_POLICY_OK, "T10a policy");
    bs_shelf_plan_req_t req;
    bs_shelf_plan_t plan;
    char err[256];
    (void)bs_mem_zero(NULL, &req, sizeof(req));
    req.build_dir   = bdir;
    req.patrons_dir = pdir;
    req.policy      = pol;
    req.force_dlss  = -1;
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_OK,
          "T10a plan: %s", err);
    CHECK(plan.dxvk_active == 1 && plan.vkd3d_active == 1 && plan.dlss_active == 0,
          "T10a flags dxvk=%d vkd3d=%d dlss=%d", plan.dxvk_active, plan.vkd3d_active, plan.dlss_active);
    CHECK(strstr(plan.overrides, "winevulkan=d") != NULL, "T10a winevulkan=d");
    const char *s11 = plan_stage_src(&plan, "d3d11.dll", 0);
    CHECK(s11 && strstr(s11, "dxvk.patron") != NULL, "T10a dxvk wins d3d11 (%s)", s11 ? s11 : "null");
    CHECK(plan_has_stage(&plan, "dxgi.dll", 0) == 1 && plan_has_stage(&plan, "dxgi.dll", 1) == 1,
          "T10a dxgi 64+32 staged");
    CHECK(plan_has_stage(&plan, "_nvngx.dll", 0) == 0 && plan.ngx_cert_path[0] == '\0',
          "T10a dlss gated off");

    /* T10b: Rank alt_d3d above dxvk + force_dlss = 1 -> alt_d3d wins d3d11, dlss alias + cert active */
    write_text_file(pconf, "vk\nalt_d3d\ndxvk\nvkd3d\ndlss\n");
    CHECK(bs_shopkeep_policy_load_file(pol, pconf) == BS_POLICY_OK, "T10b policy");
    req.force_dlss = 1;
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_OK, "T10b plan");
    s11 = plan_stage_src(&plan, "d3d11.dll", 0);
    CHECK(s11 && strstr(s11, "alt_d3d.patron") != NULL, "T10b alt_d3d wins d3d11 (%s)", s11 ? s11 : "null");
    CHECK(plan_has_stage(&plan, "d3d9.dll", 0) == 1 && plan_has_stage(&plan, "dxgi.dll", 0) == 1,
          "T10b dxvk still wins d3d9 + dxgi");
    const char *sdlss = plan_stage_src(&plan, "nvngx_dlss.dll", 0);
    CHECK(sdlss && strstr(sdlss, "dlss.patron/Contents/Resources/wine/arm64ec/_nvngx.dll") != NULL &&
          strstr(plan.ngx_cert_path, "dlss.patron/Contents/Resources/wine/bs_ngx_root.json") != NULL,
          "T10b dlss alias='%s' cert='%s'", sdlss ? sdlss : "null", plan.ngx_cert_path);

    /* T10c: Pin d3d10+d3d11 to native -> untouched shelf_vkd3d wins driver.d3d12 -> dxvk.patron STILL stages dxgi.dll */
    write_text_file(pconf, "vk\ndxvk\nalt_d3d\nvkd3d\ncap:driver.d3d10 = native\ncap:driver.d3d11 = native\n");
    CHECK(bs_shopkeep_policy_load_file(pol, pconf) == BS_POLICY_OK, "T10c policy");
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_OK, "T10c plan");
    CHECK(plan_has_stage(&plan, "d3d11.dll", 0) == 0 && plan_has_stage(&plan, "d3d12.dll", 0) == 1 &&
          plan_has_stage(&plan, "dxgi.dll", 0) == 1,
          "T10c cross-shelf vkd3d driver.d3d12 triggers dxvk.patron dxgi.dll");

    /* T10d: Per-arch fail-closed: unlink i386/vulkan-1.dll -> 32-bit dxvk blocked, 64-bit still staged */
    snprintf(p, sizeof(p), "%s/vk.patron/Contents/Resources/wine/i386/vulkan-1.dll", pdir);
    CHECK(bs_os_unlink(p) == 0, "T10d unlink i386 vulkan-1.dll");
    write_text_file(pconf, "vk\ndxvk\nvkd3d\n");
    CHECK(bs_shopkeep_policy_load_file(pol, pconf) == BS_POLICY_OK, "T10d policy");
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_OK, "T10d plan");
    CHECK(plan_has_stage(&plan, "d3d11.dll", 0) == 1 && plan_has_stage(&plan, "dxgi.dll", 0) == 1 &&
          plan_has_stage(&plan, "d3d11.dll", 1) == 0 && plan_has_stage(&plan, "dxgi.dll", 1) == 0,
          "T10d per-arch requires_staged blocks 32-bit dxvk while allowing 64-bit");

    /* T10e: Disabling -vk transitively blocks dxvk.patron and shelf_vkd3d */
    write_text_file(pconf, "-vk\ndxvk\nvkd3d\n");
    CHECK(bs_shopkeep_policy_load_file(pol, pconf) == BS_POLICY_OK, "T10e policy");
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_OK, "T10e plan");
    CHECK(plan_has_stage(&plan, "vulkan-1.dll", 0) == 0 && plan_has_stage(&plan, "d3d11.dll", 0) == 0 &&
          plan_has_stage(&plan, "d3d12.dll", 0) == 0 && plan_has_stage(&plan, "dxgi.dll", 0) == 0,
          "T10e -vk fails closed on all dependent Patrons + Shelves");

    bs_shopkeep_policy_destroy(pol);
    bs_shopkeep_shelf_catalog_destroy(cat);
    printf("[PASS] T10: Unified 3-pass Patron Wine planner (rank/pin, alias/cert/gate, cross-Shelf aux, fail-closed)\n");
}

static void test_t11_fallback_cap_dll(const char *tmp_dir) {
    char pdir[1024], pconf[1024], p[1024];
    snprintf(pdir, sizeof(pdir), "%s/t11_patrons", tmp_dir);
    (void)bs_os_mkdir_p(pdir);

    mk_wine_patron_raw(pdir, "vk", "provides = driver.vk\nwine_dlls = vulkan-1.dll\n");
    snprintf(p, sizeof(p), "%s/vk.patron", pdir);
    touch_empty(p, "Contents/Resources/wine/arm64ec/vulkan-1.dll");
    touch_empty(p, "Contents/Resources/wine/i386/vulkan-1.dll");

    mk_wine_patron_raw(pdir, "dxvk",
                       "provides = driver.d3d9, driver.d3d10, driver.d3d11\n"
                       "requires = driver.vk\n"
                       "wine_requires_staged = vulkan-1.dll\n"
                       "wine_cap_dll = driver.d3d11 : d3d11.dll\n"
                       "wine_aux_dll = dxgi.dll : driver.d3d10, driver.d3d11, driver.d3d12\n");
    snprintf(p, sizeof(p), "%s/dxvk.patron", pdir);
    touch_empty(p, "Contents/Resources/wine/x64/d3d11.dll");
    touch_empty(p, "Contents/Resources/wine/x64/dxgi.dll");
    touch_empty(p, "Contents/Resources/wine/i386/d3d11.dll");
    touch_empty(p, "Contents/Resources/wine/i386/dxgi.dll");

    mk_wine_patron_raw(pdir, "display",
                       "provides = driver.display, driver.dxgi\n"
                       "wine_override = native\n"
                       "wine_fallback_cap_dll = driver.dxgi : dxgi.dll\n");
    snprintf(p, sizeof(p), "%s/display.patron", pdir);
    touch_empty(p, "Contents/Resources/wine/arm64ec/dxgi.dll");
    touch_empty(p, "Contents/Resources/wine/i386/dxgi.dll");

    bs_shelf_catalog_t *cat = bs_shopkeep_shelf_catalog_create(NULL);
    bs_shopkeep_policy_t *pol = bs_shopkeep_policy_create(NULL);
    snprintf(pconf, sizeof(pconf), "%s/t11_patrons.conf", tmp_dir);
    bs_shelf_plan_req_t req;
    bs_shelf_plan_t plan;
    char err[256];
    (void)bs_mem_zero(NULL, &req, sizeof(req));
    req.patrons_dir = pdir;
    req.policy      = pol;

    /* T11a: Default vk + dxvk + display (even with display ranked first) -> dxvk owns dxgi.dll */
    write_text_file(pconf, "display\nvk\ndxvk\n");
    CHECK(bs_shopkeep_policy_load_file(pol, pconf) == BS_POLICY_OK, "T11a policy");
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_OK, "T11a plan");
    const char *dx64 = plan_stage_src(&plan, "dxgi.dll", 0);
    const char *dx32 = plan_stage_src(&plan, "dxgi.dll", 1);
    CHECK(dx64 && strstr(dx64, "dxvk.patron") != NULL &&
          dx32 && strstr(dx32, "dxvk.patron") != NULL,
          "T11a dxvk keeps coupled dxgi.dll (64='%s' 32='%s')",
          dx64 ? dx64 : "null", dx32 ? dx32 : "null");

    /* T11b: -dxvk -> display.patron fallback supplies dxgi.dll (64+32) */
    write_text_file(pconf, "display\nvk\n-dxvk\n");
    CHECK(bs_shopkeep_policy_load_file(pol, pconf) == BS_POLICY_OK, "T11b policy");
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_OK, "T11b plan");
    dx64 = plan_stage_src(&plan, "dxgi.dll", 0);
    dx32 = plan_stage_src(&plan, "dxgi.dll", 1);
    CHECK(dx64 && strstr(dx64, "display.patron") != NULL &&
          dx32 && strstr(dx32, "display.patron") != NULL,
          "T11b display fallback stages dxgi.dll when dxvk disabled (64='%s' 32='%s')",
          dx64 ? dx64 : "null", dx32 ? dx32 : "null");

    /* T11c: Explicit cap:driver.dxgi = display pin overrides dxvk aux in Pass 0 */
    write_text_file(pconf, "display\nvk\ndxvk\ncap:driver.dxgi = display\n");
    CHECK(bs_shopkeep_policy_load_file(pol, pconf) == BS_POLICY_OK, "T11c policy");
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_OK, "T11c plan");
    dx64 = plan_stage_src(&plan, "dxgi.dll", 0);
    dx32 = plan_stage_src(&plan, "dxgi.dll", 1);
    CHECK(dx64 && strstr(dx64, "display.patron") != NULL &&
          dx32 && strstr(dx32, "display.patron") != NULL,
          "T11c explicit pin promotes display fallback ahead of dxvk (64='%s' 32='%s')",
          dx64 ? dx64 : "null", dx32 ? dx32 : "null");

    /* T11d: Explicit cap:driver.dxgi = native suppresses display fallback */
    write_text_file(pconf, "display\nvk\n-dxvk\ncap:driver.dxgi = native\n");
    CHECK(bs_shopkeep_policy_load_file(pol, pconf) == BS_POLICY_OK, "T11d policy");
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_OK, "T11d plan");
    CHECK(plan_has_stage(&plan, "dxgi.dll", 0) == 0 && plan_has_stage(&plan, "dxgi.dll", 1) == 0,
          "T11d native pin suppresses display fallback");

    /* T11e: Primary wine_cap_dll beats higher-ranked fallback wine_fallback_cap_dll */
    mk_wine_patron_raw(pdir, "primary_dxgi",
                       "provides = driver.dxgi\n"
                       "wine_cap_dll = driver.dxgi : dxgi.dll\n");
    snprintf(p, sizeof(p), "%s/primary_dxgi.patron", pdir);
    touch_empty(p, "Contents/Resources/wine/arm64ec/dxgi.dll");
    write_text_file(pconf, "display\nprimary_dxgi\n-dxvk\n");
    CHECK(bs_shopkeep_policy_load_file(pol, pconf) == BS_POLICY_OK, "T11e policy");
    CHECK(bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err)) == BS_SHELF_OK, "T11e plan");
    dx64 = plan_stage_src(&plan, "dxgi.dll", 0);
    CHECK(dx64 && strstr(dx64, "primary_dxgi.patron") != NULL,
          "T11e primary cap_dll beats higher-ranked fallback (%s)", dx64 ? dx64 : "null");

    bs_shopkeep_policy_destroy(pol);
    bs_shopkeep_shelf_catalog_destroy(cat);
    printf("[PASS] T11: Fallback capability DLL staging (dxvk aux priority, fallback, pin, primary beat)\n");
}

static void test_t12_kind5c_hardening(const char *tmp_dir) {
    /* T12a: Multi-chunk streaming SHA-256 verification (>128 KiB) */
    char big_path[512];
    snprintf(big_path, sizeof(big_path), "%s/t12_stream.bin", tmp_dir);
    size_t big_len = 140000u;
    uint8_t *big_buf = (uint8_t *)bs_mem_host_alloc(NULL, big_len, 16u);
    CHECK(big_buf != NULL, "T12a alloc big_buf");
    if (big_buf) {
        for (size_t i = 0u; i < big_len; i++) big_buf[i] = (uint8_t)((i * 37u + 13u) & 0xFFu);
        CHECK(bs_os_write_file_atomic(big_path, big_buf, big_len) == 0, "T12a write big_path");
        uint8_t dig[BS_HASH_SHA256_LEN];
        bs_hash_sha256(big_buf, big_len, dig);
        static const char kHex[17] = "0123456789abcdef";
        char hex[65];
        for (size_t i = 0u; i < BS_HASH_SHA256_LEN; i++) {
            hex[i * 2u]      = kHex[(dig[i] >> 4u) & 0xFu];
            hex[i * 2u + 1u] = kHex[dig[i] & 0xFu];
        }
        hex[64] = '\0';
        CHECK(bs_shopkeep_shelf_verify_sha256(big_path, hex) == BS_SHELF_OK, "T12a streaming SHA-256 matches");
        bs_mem_host_free(NULL, big_buf);
    }

    /* T12b: cap_check D3D8 coverage, cap: pin enforcement, and multi-API transitive labels */
    char pdir[512], pconf[512];
    snprintf(pdir, sizeof(pdir), "%s/t12_patrons", tmp_dir);
    snprintf(pconf, sizeof(pconf), "%s/t12_patrons.conf", tmp_dir);
    (void)bs_os_mkdir_p(pdir);
    make_mock_patron_bundle(pdir, "dxvk", "driver.d3d9, driver.d3d10, driver.d3d11", "driver.vk");
    make_mock_patron_bundle(pdir, "alt", "driver.d3d9", "");
    write_text_file(pconf, "cap:driver.d3d9 = alt\n-alt\ndxvk\n");
    bs_shopkeep_policy_t *pol = bs_shopkeep_policy_create(NULL);
    CHECK(bs_shopkeep_policy_load_file(pol, pconf) == BS_POLICY_OK, "T12b load policy");
    bs_cap_check_result_t r;
    CHECK(bs_shopkeep_cap_check(BS_PE_API_D3D8, pdir, NULL, &r) == BS_CAP_CHECK_MISSING &&
          r.missing_count == 1u && strcmp(r.gaps[0].capability, "driver.d3d8") == 0,
          "T12b D3D8 requires driver.d3d8");
    CHECK(bs_shopkeep_cap_check(BS_PE_API_D3D9, pdir, pol, &r) == BS_CAP_CHECK_MISSING &&
          r.disabled_count == 1u && strcmp(r.gaps[0].disabled_stem, "alt") == 0,
          "T12b cap: pin reports disabled pinned provider");
    CHECK(bs_shopkeep_cap_check(BS_PE_API_D3D10 | BS_PE_API_D3D11, pdir, NULL, &r) == BS_CAP_CHECK_MISSING &&
          r.gap_count == 1u && strstr(r.gaps[0].api_label, "DirectX 10") != NULL &&
          strstr(r.gaps[0].api_label, "DirectX 11") != NULL,
          "T12b shared transitive gap preserves both API labels ('%s')", r.gaps[0].api_label);
    bs_shopkeep_policy_destroy(pol);

    /* T12c: Symmetric Shelf conflict check & policy long normalize / resolve_path overflow */
    char sdir[512];
    snprintf(sdir, sizeof(sdir), "%s/t12_shelves", tmp_dir);
    char sa[560], sb[560];
    snprintf(sa, sizeof(sa), "%s/shelf_a/shelf.conf", sdir);
    snprintf(sb, sizeof(sb), "%s/shelf_b/shelf.conf", sdir);
    (void)bs_os_mkdir_p(sdir);
    char dsa[560], dsb[560];
    snprintf(dsa, sizeof(dsa), "%s/shelf_a", sdir);
    snprintf(dsb, sizeof(dsb), "%s/shelf_b", sdir);
    (void)bs_os_mkdir_p(dsa);
    (void)bs_os_mkdir_p(dsb);
    write_text_file(sa, "id = shelf_a\nkind = guest_libs\ndefault = 1\nabi = x64\nconflicts = shelf_b\n");
    write_text_file(sb, "id = shelf_b\nkind = guest_libs\ndefault = 0\nabi = x64\n");
    bs_shelf_catalog_t *cat = bs_shopkeep_shelf_catalog_create(NULL);
    CHECK(bs_shopkeep_shelf_catalog_load_dir(cat, sdir) == BS_SHELF_OK, "T12c load conflict shelves");
    const char *both[2] = { "shelf_b", "shelf_a" };
    bs_shelf_plan_req_t sreq;
    (void)bs_mem_zero(NULL, &sreq, sizeof(sreq));
    sreq.requested_shelves = both;
    sreq.requested_count   = 2u;
    bs_shelf_plan_t *splan = (bs_shelf_plan_t *)bs_mem_host_calloc(NULL, 1u, sizeof(*splan));
    char err[160];
    CHECK(splan && bs_shopkeep_shelf_plan_launch(cat, &sreq, splan, err, sizeof(err)) == BS_SHELF_ERR_INVALID,
          "T12c symmetric requested shelf conflict rejected");
    bs_mem_host_free(NULL, splan);
    bs_shopkeep_shelf_catalog_destroy(cat);

    char norm64[64];
    CHECK(bs_shopkeep_policy_normalize(
              "abcdefghijklmnopqrstuvwxyz0123456789_0123456789_0123456789.patron",
              norm64, sizeof(norm64)) == 1 && strstr(norm64, ".pat") == NULL,
          "T12c >63-char basename strips .patron suffix ('%s')", norm64);
    (void)bs_os_setenv("BLACKSMITH_PATRONS_CONF", "/tmp/a_very_long_patrons_conf_path.conf", 1);
    char tiny[8];
    CHECK(bs_shopkeep_policy_resolve_path(NULL, tiny, sizeof(tiny)) == BS_POLICY_ERR_INVALID,
          "T12c policy_resolve_path rejects tiny cap");
    (void)bs_os_unsetenv("BLACKSMITH_PATRONS_CONF");

    /* T12d: .test manifest boolean show_huds=true and <stem>.test priority */
    char tbundle[512], bdir[560], rdir[560], binp[600], t_aaa[600], t_stem[600];
    snprintf(tbundle, sizeof(tbundle), "%s/t12_demo.patron", tmp_dir);
    snprintf(bdir, sizeof(bdir), "%s/Contents/MacOS", tbundle);
    snprintf(rdir, sizeof(rdir), "%s/Contents/Resources", tbundle);
    snprintf(binp, sizeof(binp), "%s/t12_demo", bdir);
    snprintf(t_aaa, sizeof(t_aaa), "%s/aaa_other.test", rdir);
    snprintf(t_stem, sizeof(t_stem), "%s/t12_demo.test", rdir);
    (void)bs_os_mkdir_p(bdir);
    (void)bs_os_mkdir_p(rdir);
    write_text_file(binp, "BIN");
    write_text_file(t_aaa, "schema = 1\nname = Wrong\nkind = gpu\nshow_huds = false\n");
    write_text_file(t_stem, "schema = 1\nname = StemMatch\nkind = gpu\nshow_huds = true\n");
    bs_patron_test_spec_t tspec;
    CHECK(bs_shopkeep_patron_inspect_test(tbundle, &tspec) == BS_PATRON_MANIFEST_OK &&
          tspec.has_test == 1u && strcmp(tspec.name, "StemMatch") == 0 && tspec.show_huds == 1u,
          "T12d <stem>.test prioritized & show_huds=true parsed (%s/%u)", tspec.name, tspec.show_huds);
    printf("[PASS] T12: Kind 5C hardening (streaming SHA-256, cap_check D3D8/pins, symmetric conflicts, .test)\n");
}

static void test_t13_darwin_arm64_native_runner_shelf(const char *tmp_dir) {
    char sdir[512], bdir[512], d1[512], d2[512], d3[512], c1[512], c2[512], c3[512], dll[512];
    snprintf(sdir, sizeof(sdir), "%s/t13_shelves", tmp_dir);
    snprintf(bdir, sizeof(bdir), "%s/t13_build", tmp_dir);
    snprintf(d1, sizeof(d1), "%s/shelf_wine1123", sdir);
    snprintf(d2, sizeof(d2), "%s/shelf_native_darwin", sdir);
    snprintf(d3, sizeof(d3), "%s/shelf_win_dxvk", sdir);
    snprintf(c1, sizeof(c1), "%s/shelf.conf", d1);
    snprintf(c2, sizeof(c2), "%s/shelf.conf", d2);
    snprintf(c3, sizeof(c3), "%s/shelf.conf", d3);
    snprintf(dll, sizeof(dll), "%s/vulkan-1.dll", bdir);
    (void)bs_os_mkdir_p(bdir);
    (void)bs_os_mkdir_p(d1);
    (void)bs_os_mkdir_p(d2);
    (void)bs_os_mkdir_p(d3);
    write_text_file(dll, "PE");
    write_text_file(c1, "id = shelf_wine1123\nkind = runner\ndefault = 1\nabi = x86,x64,guest_window\nloader = wine\n");
    write_text_file(c2, "id = shelf_native_darwin\ntitle = Native macOS\nkind = runner\nabi = darwin_arm64\n"
                        "env = BS_NATIVE_TEST=1\n");
    write_text_file(c3, "id = shelf_win_dxvk\nkind = guest_libs\ndefault = 1\nsys32_dll = d3d11.dll\n");

    bs_shelf_catalog_t *cat = bs_shopkeep_shelf_catalog_create(NULL);
    CHECK(cat != NULL && bs_shopkeep_shelf_catalog_load_dir(cat, sdir) == BS_SHELF_OK, "T13a load catalog");
    bs_shelf_plan_req_t req;
    bs_mem_zero(NULL, &req, sizeof(req));
    req.build_dir = bdir;
    req.runner_id = "shelf_native_darwin";
    bs_shelf_plan_t plan;
    char err[128];
    int rc = bs_shopkeep_shelf_plan_launch(cat, &req, &plan, err, sizeof(err));
    CHECK(rc == BS_SHELF_OK, "T13b plan native darwin_arm64 runner (%s)", err);
    CHECK(strcmp(plan.runner_id, "shelf_native_darwin") == 0 &&
          (plan.runner_abi & BS_SHELF_ABI_DARWIN_ARM64) != 0u, "T13c darwin_arm64 ABI bit parsed");
    CHECK(plan.stage_count == 0u && plan.overrides[0] == '\0' && plan.dlss_active == 0,
          "T13d zero Windows PE/guest-lib staging on native runner (stage=%u)", plan.stage_count);
    CHECK(plan.env_count == 1u && strcmp(plan.env_ops[0].key, "BS_NATIVE_TEST") == 0 &&
          strcmp(plan.env_ops[0].value, "1") == 0, "T13e runner env preserved");
    bs_shopkeep_shelf_catalog_destroy(cat);
    printf("[PASS] T13: darwin_arm64 native runner shelf planning (zero Wine staging + runner env)\n");
}

int main(void) {
    char tmp_dir[512];
    snprintf(tmp_dir, sizeof(tmp_dir), "/tmp/bs_test_shopkeep_runner_%d", bs_os_pid());
    (void)bs_os_remove_tree(tmp_dir);
    CHECK(bs_os_mkdir_p(tmp_dir) == 0, "mkdir tmp_dir");

    test_t1_policy(tmp_dir);
    test_t2_pe_probe(tmp_dir);
    test_t3_canonical_shelves_and_authority(tmp_dir);
    test_t4_abi_enforcement(tmp_dir);
    test_t5_multiframework_and_sha256(tmp_dir);
    test_t6_cross_shelf_aux_staging(tmp_dir);
    test_t7_patron_manifest(tmp_dir);
    test_t8_cap_check(tmp_dir);
    test_t9_patron_wine_spec(tmp_dir);
    test_t10_unified_patron_wine_planner(tmp_dir);
    test_t11_fallback_cap_dll(tmp_dir);
    test_t12_kind5c_hardening(tmp_dir);
    test_t13_darwin_arm64_native_runner_shelf(tmp_dir);

    (void)bs_os_remove_tree(tmp_dir);
    if (g_fails != 0) {
        fprintf(stderr, "[FAIL] test_bs_shopkeep_runner: %d failure(s)\n", g_fails);
        return 1;
    }
    printf("ALL 13 SHOPKEEP RUNNER TESTS PASSED\n");
    return 0;
}
