#!/usr/bin/env python3
"""
Gate A19 — Smelter Anti-Boilerplate & Table-First Hygiene Ratchet.

Mechanically blocks across ALL smelter/src/*.cpp and *.hpp
(including inline class/struct methods and extern "C" blocks):
  1. Any NEW function > 80 lines (legacy >80L functions are strictly shrink-only).
  2. Any NEW switch with > 6 direct cases or growth of any existing legacy switch.
  3. Any NEW else-if ladder with > 4 arms (single- or multi-line) or growth of any legacy ladder.
  4. ANY slacked or stale legacy cap (auto-fails when actual < cap or <= limit so caps strictly tighten).

Reuses the shared non-brittle C/C++ parser & ratchet verifiers from audit_repo_hygiene.py.

Usage:
  python3 scripts/audit_smelter_hygiene.py              # Run Gate A19 audit
  python3 scripts/audit_smelter_hygiene.py --self-test  # Verify .hpp + slack-fail invariants
"""
import argparse
import glob
import os
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if SCRIPT_DIR not in sys.path:
    sys.path.insert(0, SCRIPT_DIR)

from audit_repo_hygiene import (  # noqa: E402
    scan_big_elseifs,
    scan_big_switches,
    scan_functions,
    strip_code,
    verify_fn_ratchets,
    verify_list_ratchets,
)

SMELTER_CPP_GLOBS = (
    "smelter/src/*.cpp",
)
SMELTER_HPP_GLOBS = (
    "smelter/contract/*.hpp",
    "smelter/src/*.hpp",
)
NEW_FN_LIMIT = 80
NEW_SW_CASES_LIMIT = 6
NEW_ELSEIF_LIMIT = 4

# Shrink-only legacy function line ceilings (> 80L). Auto-fails on growth OR slack.
LEGACY_FN_CAPS = {
    ("bs_smelter_bitcode.cpp", "BcEmitter::emit_globals_and_funcs"): 100,
    ("bs_smelter_cfg_clean.cpp", "clean_and_canonicalize_cfg"): 215,
    ("bs_smelter_dom_ssa.cpp", "build_dom_tree"): 84,
    ("bs_smelter_dom_ssa.cpp", "promote_allocas_to_ssa"): 239,
    ("bs_smelter_opt_scalar.cpp", "run_scalar_opt"): 98,
    ("bs_smelter_opt_scalar.cpp", "try_fold_or_simplify"): 131,
}

# Shrink-only legacy switch (> 6 direct cases) caps per file (sorted descending).
LEGACY_BIG_SWITCH_CAPS = {
    "bs_smelter_opt_scalar.cpp": [40, 13, 12, 10, 9, 7],
    "bs_smelter_verify.cpp": [19, 15, 11],
}

# Shrink-only legacy else-if (> 4 arms) caps per file (sorted descending).
LEGACY_ELSEIF_CAPS = {
    "bs_smelter_ops.cpp": [7],
}


def run_self_test() -> int:
    fails = []

    def expect(cond: bool, msg: str):
        if not cond:
            fails.append(msg)

    # 1. Inline .hpp class method > 80L must be caught
    body = "\n".join(f"        x += {i};" for i in range(85))
    hpp_src = f"struct BigInline {{\n    int work(int x) {{\n{body}\n        return x;\n    }}\n}};\n"
    fns = scan_functions(strip_code(hpp_src))
    expect(len(fns) == 1 and fns[0][0] == "BigInline::work" and fns[0][2] > NEW_FN_LIMIT,
           f"inline .hpp method not caught: {fns}")
    errs = verify_fn_ratchets({"test.hpp": fns}, {}, NEW_FN_LIMIT)
    expect(any("fn-limit" in e and "BigInline::work" in e for e in errs),
           f"new >80L inline .hpp method did not fail: {errs}")

    # 2. Slack auto-fail (+1 cap above actual)
    obs = {"bs_smelter_opt_scalar.cpp": [("run_scalar_opt", 508, 98)]}
    slack_errs = verify_fn_ratchets(obs, {("bs_smelter_opt_scalar.cpp", "run_scalar_opt"): 99}, NEW_FN_LIMIT)
    expect(any("fn-ratchet-slack" in e for e in slack_errs),
           f"fn cap +1 slack did not fail: {slack_errs}")

    # 3. Exact cap passes
    ok_errs = verify_fn_ratchets(obs, {("bs_smelter_opt_scalar.cpp", "run_scalar_opt"): 98}, NEW_FN_LIMIT)
    expect(ok_errs == [], f"exact cap failed: {ok_errs}")

    # 4. Stale / compliant cap auto-fails
    obs_small = {"bs_smelter_opt_scalar.cpp": [("run_scalar_opt", 508, 75)]}
    stale_errs = verify_fn_ratchets(obs_small, {("bs_smelter_opt_scalar.cpp", "run_scalar_opt"): 98}, NEW_FN_LIMIT)
    expect(any("fn-ratchet-stale" in e for e in stale_errs),
           f"now-compliant cap did not fail as stale: {stale_errs}")

    if fails:
        sys.stderr.write("[FAIL] Gate A19 self-test failed:\n  - " + "\n  - ".join(fails) + "\n")
        return 1
    print("[PASS] Gate A19 self-test verified (.hpp inline methods, growth, slack +1, and stale auto-fail)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Gate A19: Smelter anti-boilerplate & table-first hygiene ratchet.")
    ap.add_argument("--self-test", action="store_true", help="Run built-in self-test and exit.")
    args = ap.parse_args()
    if args.self_test:
        return run_self_test()

    cpp_files = sorted(f for g in SMELTER_CPP_GLOBS for f in glob.glob(g))
    hpp_files = sorted(f for g in SMELTER_HPP_GLOBS for f in glob.glob(g))
    if len(cpp_files) < 12:
        sys.exit(f"[FAIL] Gate A19: expected >=12 Smelter .cpp files, found {len(cpp_files)}")
    if len(hpp_files) < 4:
        sys.exit(f"[FAIL] Gate A19: expected >=4 Smelter .hpp files, found {len(hpp_files)}")

    files = sorted(cpp_files + hpp_files)
    obs_fns = {}
    obs_sws = {}
    obs_els = {}
    for path in files:
        bn = os.path.basename(path)
        clean = strip_code(open(path, encoding="utf-8", errors="replace").read())
        obs_fns[bn] = scan_functions(clean)
        sws = scan_big_switches(clean, NEW_SW_CASES_LIMIT)
        if sws:
            obs_sws[bn] = sws
        els = scan_big_elseifs(clean, NEW_ELSEIF_LIMIT)
        if els:
            obs_els[bn] = els

    errs = []
    errs.extend(verify_fn_ratchets(obs_fns, LEGACY_FN_CAPS, NEW_FN_LIMIT))
    errs.extend(verify_list_ratchets(obs_sws, LEGACY_BIG_SWITCH_CAPS, "switch", "use static constexpr table!"))
    errs.extend(verify_list_ratchets(obs_els, LEGACY_ELSEIF_CAPS, "else-if", "use static constexpr table!"))

    if errs:
        sys.exit("[FAIL] Gate A19: Smelter anti-boilerplate/table-first ratchet violated:\n" + "\n".join(errs))

    print(
        f"[PASS] Gate A19: Smelter anti-boilerplate ratchet clean "
        f"({len(cpp_files)} .cpp + {len(hpp_files)} .hpp: "
        f"{len(LEGACY_FN_CAPS)} >80L fns, "
        f"{sum(len(v) for v in LEGACY_BIG_SWITCH_CAPS.values())} >6-case switches, "
        f"{sum(len(v) for v in LEGACY_ELSEIF_CAPS.values())} >4-arm else-ifs — 0 growth, 0 slack)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
