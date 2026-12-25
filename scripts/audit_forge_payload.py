#!/usr/bin/env python3
"""
Blacksmith Forge — Gate A24: Sealed Core SDK Payload, Zero-Contamination,
Mach-O/Version Parity, and Standalone Header Hygiene Verifier.

Full SDK packaging, Wine Patron bridge codegen, zero-rot developer guides,
SDK examples, and out-of-tree `/tmp` `.patron` tests live in the standalone
`frumplethrall/Blacksmith.sdk` repository (`BlacksmithSDK/`).
"""
import glob
import os
import re
import subprocess
import sys
import tempfile

PAYLOAD_DIR = "build/sdk-payload"
HOST_ARCHIVE = "build/libbs_host.a"
HOST_DYLIB = os.path.join(PAYLOAD_DIR, "lib", "blacksmith.bsmith")
BELLOWS_ARCHIVE = os.path.join(PAYLOAD_DIR, "lib", "libbs_bellows.a")
KH_DYLIB = os.path.join(PAYLOAD_DIR, "lib", "blacksmith_vk_khronos.bsmith")

FORBIDDEN_SYMS = re.compile(
    r"(subsys_vk|subsys_gdi|subsys_display|subsys_xess|subsys_fsr|subsys_dlss|"
    r"patron_vk|patron_gdi|patron_display|patron_xess|patron_fsr|patron_dlss|"
    r"p_vk_kit_spirv|bs_forge_ingress|bs_ingress_|bs_shopkeep_ingress|"
    r"bs_shopkeep_gdi_window|bs_gdi_window_host|bs_wine_|vk_cmd_|vk_pso_|vk_tex_mgr)",
    re.IGNORECASE,
)

FORBIDDEN_HOST_PATRON_SYMS = re.compile(r"(p_overlay_|patron_overlay)", re.IGNORECASE)

FORBIDDEN_HDR_RE = re.compile(
    r"^[ \t]*#[ \t]*(?:include|import)[ \t]*[<\"](?:Metal|AppKit|Foundation|Cocoa|"
    r"IOSurface|GameController|CoreHaptics|QuartzCore|AudioToolbox|AudioUnit|"
    r"CoreAudio|vulkan|windows\.h|wine)",
    re.MULTILINE,
)

STATIC_INLINE_RE = re.compile(r"^[ \t]*static[ \t]+(?:inline[ \t]+)?[A-Za-z_]", re.MULTILINE)


def run_cmd(cmd, env=None):
    return subprocess.run(cmd, capture_output=True, text=True, env=env)


def check_zero_contamination():
    for path in (HOST_ARCHIVE, HOST_DYLIB, BELLOWS_ARCHIVE):
        if not os.path.isfile(path):
            sys.exit(f"[FAIL] Gate A24a: missing Forge SDK payload binary {path}")
        res = run_cmd(["nm", "-g", path])
        if res.returncode != 0:
            sys.exit(f"[FAIL] Gate A24a: nm failed on {path}: {res.stderr}")
        hits = [line.strip() for line in res.stdout.splitlines() if FORBIDDEN_SYMS.search(line)]
        if hits:
            sys.exit(f"[FAIL] Gate A24a: forbidden Wine/Vulkan/GDI symbol in {path}: {hits[:5]}")
        phits = [line.strip() for line in res.stdout.splitlines() if FORBIDDEN_HOST_PATRON_SYMS.search(line)]
        if phits:
            sys.exit(f"[FAIL] Gate A24a: forbidden Overlay Patron symbol in {path}: {phits[:5]}")

    stray_p_hdrs = sorted(glob.glob(os.path.join(PAYLOAD_DIR, "include", "p_*.h")))
    if stray_p_hdrs:
        sys.exit(f"[FAIL] Gate A24a: Patron header(s) leaked into Forge SDK payload: {stray_p_hdrs}")

    if not os.path.isfile(KH_DYLIB):
        sys.exit(f"[FAIL] Gate A24a: missing Khronos bridge dylib {KH_DYLIB}")
    kh_exp = run_cmd(["nm", "-gU", KH_DYLIB])
    kh_syms = [ln.split()[-1] for ln in kh_exp.stdout.splitlines() if len(ln.split()) >= 3]
    if kh_syms != ["_bs_vk_khronos_get_factory_v1"]:
        sys.exit(f"[FAIL] Gate A24a: unexpected exports in {KH_DYLIB}: {kh_syms}")


def check_dylib_deps_and_versions():
    for bsmith in (HOST_DYLIB, KH_DYLIB):
        hv = run_cmd(["otool", "-hv", bsmith])
        if hv.returncode != 0 or "DYLIB" not in hv.stdout:
            sys.exit(f"[FAIL] Gate A24b: {bsmith} must be Mach-O MH_DYLIB:\n{hv.stdout}")
        cs = run_cmd(["codesign", "--verify", "--strict", bsmith])
        if cs.returncode != 0:
            sys.exit(f"[FAIL] Gate A24b: codesign --verify --strict failed on {bsmith}:\n{cs.stderr}")

    res_h = run_cmd(["otool", "-L", HOST_DYLIB])
    if res_h.returncode != 0:
        sys.exit(f"[FAIL] Gate A24b: otool failed on {HOST_DYLIB}")
    for line in res_h.stdout.splitlines()[1:]:
        dep = line.strip().split(" ")[0]
        if dep and not dep.startswith(("/System/", "/usr/lib/", "@rpath/")):
            sys.exit(f"[FAIL] Gate A24b: non-system dependency in {HOST_DYLIB}: {dep}")
        if dep and dep.endswith(".dylib") and not dep.startswith(("/System/", "/usr/lib/")):
            sys.exit(f"[FAIL] Gate A24b: legacy non-system .dylib dependency in {HOST_DYLIB}: {dep}")

    res_k = run_cmd(["otool", "-L", KH_DYLIB])
    if res_k.returncode != 0:
        sys.exit(f"[FAIL] Gate A24b: otool failed on {KH_DYLIB}")
    for line in res_k.stdout.splitlines()[1:]:
        dep = line.strip().split(" ")[0]
        if dep and dep not in ("/usr/lib/libSystem.B.dylib", "@rpath/blacksmith_vk_khronos.bsmith"):
            sys.exit(f"[FAIL] Gate A24b: unexpected dependency in {KH_DYLIB}: {dep}")

    ver_hdr = open("abi/bs_abi_version.h", encoding="utf-8").read()
    m_vs = re.search(r'^#define\s+BS_VER_STRING\s+"([^"]+)"', ver_hdr, re.M)
    m_ag = re.search(r"^#define\s+BS_ABI_GEN\s+(\d+)u", ver_hdr, re.M)
    m_vf = re.search(r"^#define\s+BS_VER_FEATURE\s+(\d+)u", ver_hdr, re.M)
    m_vp = re.search(r"^#define\s+BS_VER_FIX\s+(\d+)u", ver_hdr, re.M)
    if not (m_vs and m_ag and m_vf and m_vp):
        sys.exit("[FAIL] Gate A24b: missing BS_VER_* / BS_ABI_GEN in abi/bs_abi_version.h")
    want_ver = m_vs.group(1)
    want_compat = f"{m_ag.group(1)}.0.0"
    want_cur = f"{m_ag.group(1)}.{min(int(m_vf.group(1)), 255)}.{min(int(m_vp.group(1)), 255)}"
    want_macho = f"(compatibility version {want_compat}, current version {want_cur})"

    for bsmith in (
        HOST_DYLIB,
        KH_DYLIB,
        "build/runtime/bin/blacksmith.bsmith",
        "build/runtime/bin/blacksmith_vk_icd.bsmith",
        "build/runtime/bin/blacksmith_vk_khronos.bsmith",
        "build/runtime/Casts/vol.bsmith",
        "build/runtime/bin/bs_forge_ingress.so",
    ):
        if not os.path.isfile(bsmith):
            continue
        ol = run_cmd(["otool", "-L", bsmith])
        if ol.returncode != 0 or want_macho not in ol.stdout:
            sys.exit(f"[FAIL] Gate A24b: {bsmith} missing Mach-O version {want_macho}:\n{ol.stdout}")

    if os.path.exists("build/runtime/bin/drv") or os.path.exists("build/runtime/Shelves/shelf_wine1123"):
        sys.exit("[FAIL] Gate A24b: Vineyard LGPL Wine driver or shelf_wine1123 leaked into Forge build/runtime/")

    vfile = os.path.join(PAYLOAD_DIR, "VERSION")
    if not os.path.isfile(vfile) or open(vfile, encoding="utf-8").read().strip() != want_ver:
        sys.exit(f"[FAIL] Gate A24b: {vfile} missing or != {want_ver}")


def verify_header_text(path, txt):
    if STATIC_INLINE_RE.search(txt):
        return f"static/static inline function in payload header {path}"
    if FORBIDDEN_HDR_RE.search(txt):
        return f"forbidden ObjC/Metal/Vulkan/Win32 include in payload header {path}"
    return None


def check_payload_headers():
    inc_dir = os.path.join(PAYLOAD_DIR, "include")
    hdrs = sorted(glob.glob(os.path.join(inc_dir, "*.h")))
    if len(hdrs) < 50:
        sys.exit(f"[FAIL] Gate A24c: expected >=50 C23 payload headers in {inc_dir}, found {len(hdrs)}")
    for h in hdrs:
        err = verify_header_text(h, open(h, encoding="utf-8").read())
        if err:
            sys.exit(f"[FAIL] Gate A24c: {err}")
        res = run_cmd(
            ["clang", "-arch", "arm64", "-std=c23", "-Wall", "-Wextra", "-Werror",
             "-x", "c", "-fsyntax-only", f"-I{inc_dir}", h]
        )
        if res.returncode != 0:
            sys.exit(f"[FAIL] Gate A24c: standalone C23 parse failed for {h}:\n{res.stderr}")

    hpps = sorted(glob.glob(os.path.join(inc_dir, "*.hpp")))
    if len(hpps) < 2:
        sys.exit(f"[FAIL] Gate A24c: expected >=2 C++20 payload headers in {inc_dir}, found {len(hpps)}")
    for hp in hpps:
        if FORBIDDEN_HDR_RE.search(open(hp, encoding="utf-8").read()):
            sys.exit(f"[FAIL] Gate A24c: forbidden ObjC/Metal/Vulkan/Win32 include in {hp}")
        res = run_cmd(
            ["clang++", "-arch", "arm64", "-std=c++20", "-Wall", "-Wextra", "-Werror",
             "-x", "c++", "-fsyntax-only", f"-I{inc_dir}", hp]
        )
        if res.returncode != 0:
            sys.exit(f"[FAIL] Gate A24c: standalone C++20 parse failed for {hp}:\n{res.stderr}")

    for req_rel in (
        "include/bs_abi_guest_rpc.h",
        "include/bs_abi_version.h",
        "include/bs_abi_config.h",
        "include/bs_forge_config_contract.h",
        "include/bs_shopkeep_config.h",
        "include/bs_shopkeep_patron_manifest.h",
        "include/bs_shopkeep_policy.h",
        "include/bs_shopkeep_hotkeys.h",
        "include/bs_shopkeep_version.h",
        "share/patrons.conf",
        "bin/bs-source-audit",
        "LICENSE",
        "NOTICE",
        "VERSION",
    ):
        req = os.path.join(PAYLOAD_DIR, req_rel)
        if not os.path.isfile(req):
            sys.exit(f"[FAIL] Gate A24c: missing Forge SDK payload artifact {req}")
    sa = run_cmd([sys.executable, os.path.join(PAYLOAD_DIR, "bin", "bs-source-audit"), "--self-test"])
    if sa.returncode != 0:
        sys.exit(f"[FAIL] Gate A24c: bs-source-audit --self-test failed:\n{sa.stdout}\n{sa.stderr}")
    return len(hdrs), len(hpps)


def run_self_test():
    if not verify_header_text("bad.h", "static inline int foo(void) { return 0; }\n"):
        sys.exit("[FAIL] Gate A24 self-test: failed to catch static inline in header")
    if not verify_header_text("bad_mtl.h", "#include <Metal/Metal.h>\n"):
        sys.exit("[FAIL] Gate A24 self-test: failed to catch forbidden Metal header include")
    if verify_header_text("good.h", "#include <stdint.h>\ntypedef struct bs_x bs_x_t;\n"):
        sys.exit("[FAIL] Gate A24 self-test: false positive on clean C23 header")
    with tempfile.TemporaryDirectory(prefix="bs_a24_st_"):
        pass
    print("[PASS] Gate A24 self-test verified (header hygiene + forbidden-include locks, 0 false positives)")


def main():
    if "--self-test" in sys.argv:
        run_self_test()
        return
    check_zero_contamination()
    check_dylib_deps_and_versions()
    nhdrs, nhpps = check_payload_headers()
    print(
        f"[PASS] Gate A24: Sealed Forge SDK payload verified "
        f"(0 Wine/Vulkan/GDI/Patron contamination, system-only dylibs, "
        f"{nhdrs} C23 + {nhpps} C++20 standalone headers, bs-source-audit OK)"
    )


if __name__ == "__main__":
    main()
