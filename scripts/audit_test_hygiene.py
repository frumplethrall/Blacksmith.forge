#!/usr/bin/env python3
"""
Gate A20 — Test Suite Architecture-First & Public-API Boundary Hygiene Ratchet.
Mechanically enforces:
  1. Zero orphan test files (every test_*.{c,cpp,mm,sh} must be wired in Makefile)
     AND zero dangling Makefile test source paths.
  2. Zero private include flags in Makefile test recipes (-I*/src, -Iwine/vk_pe,
     INC_SMELTER, INC_PATRON_VK).
  3. Zero private internal #include headers inside test files.
  4. Zero internal $(OBJ)/*.o linkages in Makefile test recipes.
  5. Zero engine-test taxonomy leaks (bs_forge.h / p_*_contract.h / $(LIB_PATRONS)
     in smelter/tongs/anvil/casts tests or their Makefile recipes).
  6. Zero mock theater (fake HAL stubs, transport interposers, (bs_core_t *)& casts),
     zero private ObjC class/selector swizzles, and zero hardcoded private VK
     internal texture slots (3800u/3804u) in forge/ tests.
  7. Test file size ceiling (<= 2200L for new/touched files; shrink-only caps for legacy).

All LEGACY_* allowlists below are STRICTLY SHRINK-ONLY and must empty to {} by Step T6.
"""
import argparse
import os
import re
import subprocess
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if SCRIPT_DIR not in sys.path:
    sys.path.insert(0, SCRIPT_DIR)

from audit_repo_hygiene import (  # noqa: E402
    strip_code,
    strip_comments_only,
    verify_count_ratchets,
)

NEW_TEST_MAX_LINES = 2200

# Strictly shrink-only legacy allowlists — ALL EMPTIED AT ZERO EXCEPTIONS!
LEGACY_SIZE_CAPS = {}

# Strictly shrink-only exact-count ratchet for copy-init HAL structs
# (`bs_core_hal_v[12]_t name = *src`). Auto-fails on growth OR slack so ZERO new
# HAL spy interposers can enter anywhere while legacy spies shrink to 0.
LEGACY_HAL_COPY_INIT_CAPS = {}

# Strictly shrink-only legacy allowlists — ALL EMPTIED AT ZERO EXCEPTIONS!
LEGACY_PRIV_INC_FILES = set()

LEGACY_ENG_SUBSYS_FILES = set()

LEGACY_MOCK_OR_SWIZZLE_FILES = set()

LEGACY_MAKEFILE_BAD_RECIPES = set()

PRIV_INC_RE = re.compile(
    r'#include\s+"([^"]*(?:'
    r'_internal\.h|smelter_ir\.h|bs_smelter_ops_cpp\.hpp|bs_smelter_compiler_internal\.hpp|bs_smelter_utils_internal\.hpp|'
    r'p_vk_kit_spirv_internal\.hpp|p_vk_kit_spirv_fp64\.hpp|'
    r'smelter_cfg_clean\.hpp|smelter_dom_ssa\.hpp|'
    r'smelter_opt_scalar\.hpp|smelter_opt_agx\.hpp|smelter_link_opt\.hpp|smelter_spv_fp64\.hpp|'
    r'bs_shopkeep_gdi_window\.h|'
    r'bs_core_sync_profiler\.h|bs_core_sync_lane\.h|bs_core_resource_lane\.h|bs_core_resource_internal\.h|bs_core_shader_lane\.h|bs_core_shader_internal\.h|bs_core_command_lane\.h|bs_core_command_internal\.h|bs_core_polish_lane\.h|bs_core_display_lane\.h|bs_core_display_internal\.h|bs_window_common\.h|'
    r'p_vk_internal\.h|p_vk_abi_maps\.h|p_vk_kit_buffer\.h|p_vk_kit_pipe\.h|p_vk_kit_image\.h|p_vk_kit_sampler\.h|p_vk_kit_sync\.h|p_vk_id_pool\.h|p_vk_slot_lru\.h|'
    r'p_vk_disk_cache\.h|p_vk_util_pipes\.h|p_vk_shader_sched\.h|p_vk_stage_runner\.h|'
    r'p_vk_gfx_pipes\.h|p_vk_comp_pipes\.h|p_vk_rt_pipes\.h|p_vk_mesh_shader\.h|'
    r'p_vk_images\.h|p_vk_image_layout\.h|p_vk_renderpass\.h|p_vk_bindless\.h|p_vk_desc_|p_vk_descriptors\.h|'
    r'p_vk_cmd_|p_vk_pass_|p_vk_xfb\.h|p_vk_khronos\.h|p_vk_transfer_exec\.h|p_vk_parallel_rec\.h|p_vk_ext_ops\.h|'
    r'p_vk_device_query\.h|p_vk_ext_registry\.h|p_vk_diag_capture\.h|p_vk_postfx_takeover\.h|'
    r'bs_vk_fe_|bs_vk_id_pool\.h|bs_vk_ingress_client\.h|bs_vk_transport\.h|'
    r'bs_vk_os\.h|bs_drv_[^"]+\.h'
    r')[^"]*)"'
)

ENG_SUBSYS_INC_RE = re.compile(r'#include\s+"(bs_forge\.h|bs_forge_services_contract\.h|p_[a-z]+_contract\.h|bs_patron_[^"]+\.h|bs_subsys_[^"]+\.h)"')
HAL_COPY_INIT_PAT = r'\b(?:(?:static|const)\s+)*bs_core_hal_v[12]_t\s+[A-Za-z0-9_]+\s*=\s*\*'
HAL_COPY_INIT_RE = re.compile(HAL_COPY_INIT_PAT)
MOCK_OR_INTERPOSER_STRICT_PAT = (
    r'\bbs_vk_transport_default_ops\b|\(bs_core_t\s*\*\)\s*&|'
    r'\b(mock_hal|fake_hal|mock_wait_state|mock_get_stats|mock_wait_frame)\b|'
    r'\bstatic\s+(?:const\s+)?bs_core_hal_v[12]_t\s+[A-Za-z0-9_]+\s*=\s*\{|'
    r'\bbs_core_hal_v[12]_t\s+[A-Za-z0-9_]+\s*;'
)
MOCK_OR_INTERPOSER_STRICT_RE = re.compile(MOCK_OR_INTERPOSER_STRICT_PAT)
MOCK_OR_INTERPOSER_RE = re.compile(MOCK_OR_INTERPOSER_STRICT_PAT + "|" + HAL_COPY_INIT_PAT)
OBJC_PRIV_SWIZZLE_RE = re.compile(
    r'\b(BSMetalHostView|syncGameCursorFromInproc)\b|'
    r'setGameFocusedEnabled:|setMouseCaptureEnabled:'
)
FORGE_PRIV_SLOT_RE = re.compile(r'\b(3800|3804)u?\b')


def join_makefile_continuations(text: str):
    out = []
    buf = ""
    start_ln = 1
    for idx, raw in enumerate(text.splitlines(), 1):
        if not buf:
            start_ln = idx
        if raw.endswith("\\"):
            buf += raw[:-1] + " "
        else:
            buf += raw
            out.append((start_ln, buf))
            buf = ""
    if buf:
        out.append((start_ln, buf))
    return out


def run_self_test() -> int:
    fails = []

    def expect(cond: bool, msg: str):
        if not cond:
            fails.append(msg)

    samples = [
        ("bs_core_hal_v1_t spy = *real_v1;\n", 1),
        ("static bs_core_hal_v2_t spy2 = *real_v2;\n", 1),
        ("static const bs_core_hal_v1_t cspy = *real_v1;\n", 1),
        ("const bs_core_hal_v2_t cspy2 =   *h2;\n", 1),
        ("// bs_core_hal_v1_t commented = *real_v1;\n", 0),
        ('const char *s = "bs_core_hal_v1_t str = *real_v1;";\n', 0),
    ]
    for src, exp in samples:
        clean = strip_code(src)
        got = len(HAL_COPY_INIT_RE.findall(clean))
        expect(got == exp, f"HAL_COPY_INIT_RE mismatch on {src!r}: got={got}, exp={exp}")
        if exp > 0:
            expect(bool(MOCK_OR_INTERPOSER_RE.search(clean)),
                   f"MOCK_OR_INTERPOSER_RE missed copy-init HAL: {src!r}")

    expect(verify_count_ratchets({"t.c": 10}, {"t.c": 10}, "hal-copy-init") == [],
           "exact hal-copy-init ratchet failed")
    expect(len(verify_count_ratchets({"t.c": 11}, {"t.c": 10}, "hal-copy-init")) == 1,
           "hal-copy-init growth (11 > 10) did not fail")
    expect(len(verify_count_ratchets({"t.c": 9}, {"t.c": 10}, "hal-copy-init")) == 1,
           "hal-copy-init slack (9 < 10) did not auto-fail")
    expect(len(verify_count_ratchets({"new.c": 1}, {}, "hal-copy-init")) == 1,
           "new unratcheted hal-copy-init did not fail")

    if fails:
        sys.stderr.write("[FAIL] Gate A20 self-test failed:\n  - " + "\n  - ".join(fails) + "\n")
        return 1
    print("[PASS] Gate A20 self-test verified (HAL copy-init spy detection, comment immunity, growth + slack auto-fail)")
    return 0


def main():
    ap = argparse.ArgumentParser(description="Gate A20: Test Suite Architecture-First & Public-API Boundary Hygiene Ratchet.")
    ap.add_argument("--self-test", action="store_true", help="Run built-in self-test and exit.")
    args = ap.parse_args()
    if args.self_test:
        sys.exit(run_self_test())

    mk_text = open("Makefile").read()
    mk_lines = join_makefile_continuations(mk_text)

    out = subprocess.check_output(
        [
            "find", ".", "-maxdepth", "5", "-not", "-path", "./build/*", "-type", "f",
            "(", "-name", "test_*.c", "-o", "-name", "test_*.cpp",
            "-o", "-name", "test_*.mm", "-o", "-name", "test_*.sh", ")"
        ],
        text=True,
    )
    tests = sorted(p[2:] if p.startswith("./") else p for p in out.splitlines())
    if len(tests) < 40:
        sys.exit(f"[FAIL] Gate A20: expected >=40 test files, found {len(tests)}")

    errs = []

    # 1a. Zero orphan test files
    for t in tests:
        if os.path.basename(t) not in mk_text:
            errs.append(f"  [orphan] {t} is not referenced in Makefile")

    # 1b. Zero dangling Makefile test source paths
    for ln_no, ln in mk_lines:
        for m in re.finditer(r'(?:^|\s)((?:bellows|nibbler|smelter|tongs|anvil|casts|core|window|forge|patrons|shopkeep|wine|steam-tool)/[^\s"\']*/test_[A-Za-z0-9_]+\.(?:c|cpp|mm|sh))\b', ln):
            src = m.group(1)
            if not os.path.isfile(src):
                errs.append(f"  [dangling] Makefile:{ln_no} references missing test file {src}")

    # 2, 3, 5, 6, 7 on every test source file
    seen_priv = set()
    seen_eng = set()
    seen_mock = set()
    seen_hal_copy_counts = {}
    for t in tests:
        raw = open(t, encoding="utf-8", errors="replace").read()
        no_comments = strip_comments_only(raw)
        code = strip_code(raw)
        nlines = len(raw.splitlines())

        cap = LEGACY_SIZE_CAPS.get(t, NEW_TEST_MAX_LINES)
        if nlines > cap:
            errs.append(f"  [size] {t} is {nlines}L (cap={cap}L)")
        elif t in LEGACY_SIZE_CAPS:
            if nlines <= NEW_TEST_MAX_LINES:
                errs.append(f"  [size-ratchet-stale] {t} is now compliant ({nlines}L <= {NEW_TEST_MAX_LINES}L) — remove from LEGACY_SIZE_CAPS!")
            elif nlines < cap:
                errs.append(f"  [size-ratchet-slack] {t} shrunk to {nlines}L < cap={cap}L — tighten LEGACY_SIZE_CAPS to {nlines}!")

        priv = PRIV_INC_RE.findall(no_comments)
        if priv:
            seen_priv.add(t)
            if t not in LEGACY_PRIV_INC_FILES:
                errs.append(f"  [priv-include] {t}: {priv}")

        if t.startswith(("smelter/", "tongs/", "anvil/", "casts/")):
            es = ENG_SUBSYS_INC_RE.findall(no_comments)
            if es:
                seen_eng.add(t)
                if t not in LEGACY_ENG_SUBSYS_FILES:
                    errs.append(f"  [eng->subsys] {t}: {es}")

        bad_kinds = []
        if MOCK_OR_INTERPOSER_STRICT_RE.search(code):
            bad_kinds.append("fake_hal_or_interposer")
        if OBJC_PRIV_SWIZZLE_RE.search(code):
            bad_kinds.append("objc_priv_swizzle")
        if t.startswith(("forge/", "patrons/", "shopkeep/")) and FORGE_PRIV_SLOT_RE.search(code):
            bad_kinds.append("hardcoded_vk_slot_3800_3804")
        if bad_kinds:
            seen_mock.add(t)
            if t not in LEGACY_MOCK_OR_SWIZZLE_FILES:
                errs.append(f"  [mock/swizzle/slot] {t}: {bad_kinds}")

        copy_hits = len(HAL_COPY_INIT_RE.findall(code))
        if copy_hits > 0:
            seen_hal_copy_counts[t] = copy_hits

    errs.extend(verify_count_ratchets(seen_hal_copy_counts, LEGACY_HAL_COPY_INIT_CAPS, "hal-copy-init"))

    # 2, 4, 5 on Makefile test build recipes
    bad_mk_flags = [
        "-Icore/src", "-Iwindow/src", "-Ipatrons/patron_vk/src",
        "-Ipatrons/patron_vk/kit_spirv/src", "-Ishopkeep/host/src", "-Ishopkeep/ingress/src", "-Iwine/vk_pe", "-Iwine/drv/src",
        "$(INC_SMELTER)", "$(INC_VK_KIT_SPIRV)", "$(INC_PATRON_VK)", "$(INC_VK_ICD)", "$(OBJ)/",
    ]
    seen_mk = set()
    for ln_no, ln in mk_lines:
        if "$(TBIN)/" not in ln or " -o " not in ln:
            continue
        m = re.search(r'-o\s+\$\(TBIN\)/([^\s&;]+)', ln)
        if not m:
            continue
        tgt = m.group(1)
        bad = [fl for fl in bad_mk_flags if fl in ln]
        # Check if recipe compiles an engine/smelter test source and links $(LIB_PATRONS)
        if re.search(r'\b(?:smelter|tongs|anvil|casts)/tests/test_', ln) and "$(LIB_PATRONS)" in ln:
            bad.append("eng_test->LIB_PATRONS")
        if bad:
            seen_mk.add(tgt)
            if tgt not in LEGACY_MAKEFILE_BAD_RECIPES:
                errs.append(f"  [makefile] {tgt} (L{ln_no}): {bad}")

    # Verify allowlists have no stale entries (forces shrink-only tightening!)
    for label, allowed, seen in [
        ("LEGACY_PRIV_INC_FILES", LEGACY_PRIV_INC_FILES, seen_priv),
        ("LEGACY_ENG_SUBSYS_FILES", LEGACY_ENG_SUBSYS_FILES, seen_eng),
        ("LEGACY_MOCK_OR_SWIZZLE_FILES", LEGACY_MOCK_OR_SWIZZLE_FILES, seen_mock),
        ("LEGACY_MAKEFILE_BAD_RECIPES", LEGACY_MAKEFILE_BAD_RECIPES, seen_mk),
    ]:
        stale = sorted(allowed - seen)
        if stale:
            errs.append(f"  [ratchet-stale] {label} contains cleaned entries (remove them now!): {stale}")
    for fpath in sorted(LEGACY_SIZE_CAPS):
        if not os.path.isfile(fpath):
            errs.append(f"  [ratchet-stale] LEGACY_SIZE_CAPS references deleted file {fpath}")

    if errs:
        sys.exit("[FAIL] Gate A20: test hygiene / boundary violations:\n" + "\n".join(errs))

    rem = len(LEGACY_PRIV_INC_FILES) + len(LEGACY_ENG_SUBSYS_FILES) + len(LEGACY_MOCK_OR_SWIZZLE_FILES) + len(LEGACY_MAKEFILE_BAD_RECIPES)
    hal_copy_total = sum(LEGACY_HAL_COPY_INIT_CAPS.values())
    print(
        f"[PASS] Gate A20: test hygiene verified ({len(tests)} tests, 0 orphans, "
        f"0 new violations; legacy ratchet={rem}, hal-copy-init={hal_copy_total} across {len(LEGACY_HAL_COPY_INIT_CAPS)} files)"
    )


if __name__ == "__main__":
    main()
