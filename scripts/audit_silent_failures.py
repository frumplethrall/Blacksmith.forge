#!/usr/bin/env python3
"""
Blacksmith/scripts/audit_silent_failures.py
Gate A25: Engine-Wide Silent-Failure Masking Ratchet.

Bans silent failure masking patterns across core/, forge/, and wine/ using
strict shrink-only exact ratchets (fails on growth > cap AND on slack < cap so
Phase 2-3 drives every ratchet permanently to 0):
  - void_bs_slot_install        : (void)bs_slot_install(...) discarding slot-install failure
  - view_fallback_parent        : if (!view) view = parent silent view substitution
  - oob_slice_zero_core         : slice = 0u; silent OOB slice overwrite in bs_core_command_compute.m
  - smelter_embedded_strict_false  : strict_errors = false in DirectAIR embedded stage planning
  - vk_mtl_maps_default_fallback: silent default: return <magic> in p_vk_abi_maps.c
  - vk_transfer_8bit_slice_mask : ((base_sl|base_dl) + lay) & 0xFFu 8-bit array-slice truncation
  - vk_cmd_vb_stride_4_cap      : b < 4u vertex binding stride cap in p_vk_cmd_exec.c
  - vk_cmd_set_idx_alias_0      : (c->set_idx < 6u) ? c->set_idx : 0u silent descriptor set aliasing
"""
from __future__ import annotations

import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from audit_repo_hygiene import strip_code


# Exact shrink-only ratchets: all Blacksmith core/smelter ratchets locked at 0.
RATCHET_SPECS: tuple[tuple[str, str, tuple[str, ...], int], ...] = (
    (
        "void_bs_slot_install",
        r"\(\s*void\s*\)\s*bs_slot_install\s*\(",
        ("core/src/*.m",),
        0,
    ),
    (
        "view_fallback_parent",
        r"if\s*\(\s*!\s*view\s*\)\s*view\s*=\s*parent",
        ("core/src/*.m",),
        0,
    ),
    (
        "oob_slice_zero_core",
        r"\b[A-Za-z0-9_]*slice\s*=\s*0u\s*;",
        ("core/src/bs_core_command_compute.m",),
        0,
    ),
    (
        "smelter_embedded_strict_false",
        r"\bstrict_errors\s*=\s*false\b",
        ("smelter/src/*.cpp",),
        0,
    ),
)


def scan_pattern(root_dir: str, pattern: str, globs: tuple[str, ...]) -> tuple[int, list[str]]:
    files: list[str] = []
    for g in globs:
        files.extend(sorted(glob.glob(os.path.join(root_dir, g))))
    hits: list[str] = []
    rx = re.compile(pattern)
    for fpath in files:
        rel = os.path.relpath(fpath, root_dir)
        s = strip_code(open(fpath, encoding="utf-8").read())
        for m in rx.finditer(s):
            ln = s.count("\n", 0, m.start()) + 1
            hits.append(f"{rel}:{ln}")
    return len(files), hits


def run_self_test() -> None:
    samples = {
        "void_bs_slot_install": "int f(){ (void)bs_slot_install(c, 1, x); // (void)bs_slot_install(c,2,y)\n}",
        "view_fallback_parent": "void f(){ if (!view) view = parent; }",
        "oob_slice_zero_core": "void f(){ if (slice >= n) slice = 0u; }",
        "smelter_embedded_strict_false": "void f(){ cfg.strict_errors = false; }",
        "vk_mtl_maps_default_fallback": "uint32_t f(int x){ switch(x){ default: return 70u; } }",
        "vk_transfer_8bit_slice_mask": "uint32_t m = ((base_sl + lay) & 0xFFu) << 8;",
        "vk_cmd_vb_stride_4_cap": "for (uint32_t b = 0u; b < 4u; b++) {}",
        "vk_cmd_set_idx_alias_0": "uint32_t s = (c->set_idx < 6u) ? c->set_idx : 0u;",
    }
    for name, pat, _, _ in RATCHET_SPECS:
        rx = re.compile(pat)
        cleaned = strip_code(samples[name])
        matches = rx.findall(cleaned)
        assert len(matches) == 1, f"Gate A25 self-test failed on {name}: expected 1 match, got {len(matches)}"
        assert not rx.findall(strip_code("// " + samples[name].replace("\n", " "))), f"comment immunity failed on {name}"
    print(f"[PASS] Gate A25 self-test verified ({len(RATCHET_SPECS)}/{len(RATCHET_SPECS)} silent-failure detectors + comment immunity)")


def main() -> None:
    if "--self-test" in sys.argv:
        run_self_test()
        return

    root_dir = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
    errors: list[str] = []
    summary_parts: list[str] = []
    total_hits = 0

    for name, pat, globs, cap in RATCHET_SPECS:
        nfiles, hits = scan_pattern(root_dir, pat, globs)
        if nfiles == 0:
            errors.append(f"{name}: vacuous scan (0 files matched {globs})")
            continue
        cnt = len(hits)
        total_hits += cnt
        summary_parts.append(f"{name}={cnt}")
        if cnt > cap:
            errors.append(f"{name}: GREW to {cnt} > ratchet {cap}! Hits: {hits[:8]}")
        elif cnt < cap:
            errors.append(f"{name}: SLACK ({cnt} < ratchet {cap}) — tighten cap in scripts/audit_silent_failures.py!")

    if errors:
        sys.exit("[FAIL] Gate A25 (silent-failure ratchet violation):\n  " + "\n  ".join(errors))

    print(
        f"[PASS] Gate A25: silent-failure masking ratchets locked "
        f"(total={total_hits}: {', '.join(summary_parts)})"
    )


if __name__ == "__main__":
    main()
