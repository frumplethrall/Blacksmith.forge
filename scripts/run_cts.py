#!/usr/bin/env python3
"""
Blacksmith C2 — Permanent Khronos Vulkan CTS Verification Gate (scripts/run_cts.py).

Runs curated Khronos dEQP-VK suites directly against Blacksmith's native macOS Vulkan 1.4 ICD
under MTL_DEBUG_LAYER=1, enforcing:
  - Exact ICD selection (#sessionInfo deviceName == "Blacksmith Apple Silicon (Metal 4)")
  - Zero crashes / signals (SIGABRT / SIGSEGV) and clean DONE! completion
  - Zero Metal validation assertions
  - Zero DirectAIR / Metal 4 shader or PSO compile failures
  - Zero Failed cases and Passed > 0 on every strict regression suite
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

EXPECTED_DEVICE_NAME = "Blacksmith Apple Silicon (Metal 4)"

QPA_DEV_RE = re.compile(r"^#sessionInfo\s+deviceName\s+(.+?)\s*$", re.M)
METAL_VAL_RE = re.compile(
    r"failed assertion|\bMTLDebug\w*.*(?:assert|error|invalid|fail|unrecognized)|validateWithDevice.*failed",
    re.I,
)
SHADER_ERR_RE = re.compile(r"compile failed|noop AIR fallback|\[BLACKSMITH ERROR\]", re.I)
TOTAL_FIELD_RE = {
    "passed": re.compile(r"^\s*Passed:\s+(\d+)/(\d+)", re.M),
    "failed": re.compile(r"^\s*Failed:\s+(\d+)/(\d+)", re.M),
    "not_supported": re.compile(r"^\s*Not supported:\s+(\d+)/(\d+)", re.M),
    "warnings": re.compile(r"^\s*Warnings:\s+(\d+)/(\d+)", re.M),
    "waived": re.compile(r"^\s*Waived:\s+(\d+)/(\d+)", re.M),
}


@dataclass(frozen=True)
class SuiteSpec:
    name: str
    pattern: str
    min_passed: int = 1
    min_total: int = 1


@dataclass(frozen=True)
class SuiteResult:
    spec: SuiteSpec
    rc: int
    device_name: str
    passed: int
    failed: int
    not_supported: int
    total: int
    elapsed_s: float
    errors: tuple[str, ...]


WAVE1_SUITES: tuple[SuiteSpec, ...] = (
    # 1A: Negative viewport height (32/32 strict PASS)
    SuiteSpec("1a_neg_viewport", "dEQP-VK.draw.*.negative_viewport_height.*", min_passed=32, min_total=32),
    # 1B: VK_EXT_sample_locations dynamic state compute/transfer safety (4/4 monolithic PASS, 4 shader_object NS)
    SuiteSpec("1b_sample_loc_dyn", "dEQP-VK.dynamic_state.*.sample_locations*", min_passed=4, min_total=4),
    # 1C: Integer MSAA resolve RP1 & RP2 across all uint/sint formats (18/27 PASS each, 0 Fail)
    SuiteSpec(
        "1c_int_msaa_rp1_uint",
        "dEQP-VK.renderpasses.renderpass1.suballocation.multisample_resolve.*_uint.compatibility_samples_*",
        min_passed=18,
        min_total=18,
    ),
    SuiteSpec(
        "1c_int_msaa_rp1_sint",
        "dEQP-VK.renderpasses.renderpass1.suballocation.multisample_resolve.*_sint.compatibility_samples_*",
        min_passed=18,
        min_total=18,
    ),
    SuiteSpec(
        "1c_int_msaa_rp2_uint",
        "dEQP-VK.renderpasses.renderpass2.suballocation.multisample_resolve.*_uint.compatibility_samples_*",
        min_passed=18,
        min_total=18,
    ),
    SuiteSpec(
        "1c_int_msaa_rp2_sint",
        "dEQP-VK.renderpasses.renderpass2.suballocation.multisample_resolve.*_sint.compatibility_samples_*",
        min_passed=18,
        min_total=18,
    ),
    # 1C: Integer RenderPass formats R16G16B16A16 UINT & SINT incl. *_ms (117/117 PASS each)
    SuiteSpec(
        "1c_rp1_rgba16_uint",
        "dEQP-VK.renderpasses.renderpass1.dedicated_allocation.formats.r16g16b16a16_uint.*",
        min_passed=117,
        min_total=117,
    ),
    SuiteSpec(
        "1c_rp1_rgba16_sint",
        "dEQP-VK.renderpasses.renderpass1.dedicated_allocation.formats.r16g16b16a16_sint.*",
        min_passed=117,
        min_total=117,
    ),
    # 1C: RenderPass attachment allocation + MSAA resolve renderArea + vkCmdResolveImage whole
    SuiteSpec(
        "1c_rp1_att_1_1",
        "dEQP-VK.renderpasses.renderpass1.dedicated_allocation.attachment.1.1*",
        min_passed=8,
        min_total=8,
    ),
    SuiteSpec(
        "1c_msaa_resolve_area",
        "dEQP-VK.pipeline.monolithic.multisample.resolve.*",
        min_passed=6,
        min_total=6,
    ),
    SuiteSpec(
        "1c_resolve_img_whole",
        "dEQP-VK.api.copy_and_blit.core.resolve_image.whole_*",
        min_passed=24,
        min_total=24,
    ),
    # P6C: Renderpasses complete regression lock (tile SRAM, DS resolve, shrink MRT, multiview, depth clear, FragDepth init, 3D layers, GS self-dep)
    SuiteSpec(
        "p6c_local_read_map",
        "dEQP-VK.renderpasses.dynamic_rendering.primary_cmd_buff.local_read.attachment_mapping_*",
        min_passed=15,
        min_total=20,
    ),
    SuiteSpec(
        "p6c_ds_resolve_ms4",
        "dEQP-VK.renderpasses.renderpass2.depth_stencil_resolve.image_2d_32_32.samples_4.*",
        min_passed=28,
        min_total=598,
    ),
    SuiteSpec(
        "p6c_att_alloc_shrink",
        "dEQP-VK.renderpasses.renderpass1.suballocation.attachment_allocation.shrink.*",
        min_passed=63,
        min_total=100,
    ),
    SuiteSpec(
        "p6c_dyn_random_mv",
        "dEQP-VK.renderpasses.dynamic_rendering.primary_cmd_buff.random.seed40*",
        min_passed=8,
        min_total=8,
    ),
    SuiteSpec(
        "p6c_clear_only_depth",
        "dEQP-VK.renderpasses.*.clear_some_attachments.clear_only_depth",
        min_passed=4,
        min_total=4,
    ),
    SuiteSpec(
        "p6c_fragdepth_init",
        "dEQP-VK.renderpasses.renderpass1.depth_stencil_write_conditions.depth_*_initialize_d32sf*",
        min_passed=12,
        min_total=12,
    ),
    SuiteSpec(
        "p6c_3d_layers",
        "dEQP-VK.renderpasses.*.remaining_array_layers.*",
        min_passed=26,
        min_total=26,
    ),
    SuiteSpec(
        "p6c_gs_self_dep",
        "dEQP-VK.renderpasses.*.self_dependency.*.geometry_to_indirectdraw",
        min_passed=6,
        min_total=6,
    ),
    # P6D: Ray query & ray tracing pipeline complete regression lock (padded AABBs, 24-bit SBT, watertightness, 65k AS, >256 MiB slab)
    SuiteSpec(
        "p6d_rt_aabb_flags",
        "dEQP-VK.ray_tracing_pipeline.acceleration_structures.flags.traditional_structures.gpu_built.aabbs.different_instances.nopadding.0_0_0_*",
        min_passed=8,
        min_total=8,
    ),
    SuiteSpec(
        "p6d_rt_24bit_sbt",
        "dEQP-VK.ray_query.builtin.getintersectioninstanceshaderbindingtablerecordoffset*",
        min_passed=48,
        min_total=48,
    ),
    SuiteSpec(
        "p6d_rt_rq_watertight",
        "dEQP-VK.ray_query.watertightness.*",
        min_passed=36,
        min_total=36,
    ),
    SuiteSpec(
        "p6d_rt_pipe_watertight",
        "dEQP-VK.ray_tracing_pipeline.watertightness.closedFan*",
        min_passed=10,
        min_total=10,
    ),
    SuiteSpec(
        "p6d_rt_65k_as",
        "dEQP-VK.ray_tracing_pipeline.build.gpu.level_instances.*_65536_1_1",
        min_passed=2,
        min_total=2,
    ),
    SuiteSpec(
        "p6d_rt_large_slab",
        "dEQP-VK.ray_tracing_pipeline.misc.recursiveTraces_*_15",
        min_passed=2,
        min_total=2,
    ),
)

FULL_EXTRA_SUITES: tuple[SuiteSpec, ...] = (
    SuiteSpec(
        "full_rp1_rgba8_uint",
        "dEQP-VK.renderpasses.renderpass1.dedicated_allocation.formats.r8g8b8a8_uint.*",
        min_passed=117,
        min_total=117,
    ),
    SuiteSpec(
        "full_rp1_rgba8_sint",
        "dEQP-VK.renderpasses.renderpass1.dedicated_allocation.formats.r8g8b8a8_sint.*",
        min_passed=117,
        min_total=117,
    ),
    SuiteSpec(
        "full_rp1_rgba32_uint",
        "dEQP-VK.renderpasses.renderpass1.dedicated_allocation.formats.r32g32b32a32_uint.*",
        min_passed=117,
        min_total=117,
    ),
    SuiteSpec(
        "full_rp1_rgba32_sint",
        "dEQP-VK.renderpasses.renderpass1.dedicated_allocation.formats.r32g32b32a32_sint.*",
        min_passed=117,
        min_total=117,
    ),
    SuiteSpec(
        "full_rp2_rgba16_uint",
        "dEQP-VK.renderpasses.renderpass2.dedicated_allocation.formats.r16g16b16a16_uint.*",
        min_passed=63,
        min_total=63,
    ),
    SuiteSpec(
        "full_rp2_rgba16_sint",
        "dEQP-VK.renderpasses.renderpass2.dedicated_allocation.formats.r16g16b16a16_sint.*",
        min_passed=63,
        min_total=63,
    ),
    SuiteSpec(
        "full_rp2_rgba32_uint",
        "dEQP-VK.renderpasses.renderpass2.dedicated_allocation.formats.r32g32b32a32_uint.*",
        min_passed=63,
        min_total=63,
    ),
    SuiteSpec(
        "full_rp2_rgba32_sint",
        "dEQP-VK.renderpasses.renderpass2.dedicated_allocation.formats.r32g32b32a32_sint.*",
        min_passed=63,
        min_total=63,
    ),
    SuiteSpec(
        "full_rp1_simple",
        "dEQP-VK.renderpasses.renderpass1.dedicated_allocation.simple.*",
        min_passed=5,
        min_total=5,
    ),
)


def discover_deqp_vk(repo_root: Path, explicit: str | None) -> Path:
    candidates: list[Path] = []
    if explicit:
        candidates.append(Path(explicit).expanduser())
    env_bin = os.environ.get("DEQP_VK")
    if env_bin:
        candidates.append(Path(env_bin).expanduser())
    candidates.append(
        repo_root.parent / "tools" / "vk-gl-cts" / "build-vk" / "external" / "vulkancts" / "modules" / "vulkan" / "deqp-vk"
    )
    which_bin = shutil.which("deqp-vk")
    if which_bin:
        candidates.append(Path(which_bin))
    for cand in candidates:
        resolved = cand.resolve()
        if resolved.is_file() and os.access(resolved, os.X_OK):
            return resolved
    tried = "\n  ".join(str(c) for c in candidates)
    sys.exit(f"[FAIL] CTS: deqp-vk binary not found. Pass --deqp-vk or set DEQP_VK. Tried:\n  {tried}")


def discover_icd_json(repo_root: Path, explicit: str | None) -> Path:
    cand = Path(explicit).expanduser() if explicit else (repo_root / "build" / "blacksmith_icd.json")
    resolved = cand.resolve()
    if not resolved.is_file():
        sys.exit(f"[FAIL] CTS: Blacksmith ICD JSON not found at {resolved} (build with `make vk-icd`).")
    return resolved


def discover_vk_lib_dir(explicit: str | None) -> Path | None:
    candidates: list[Path] = []
    if explicit:
        candidates.append(Path(explicit).expanduser())
    sdk = os.environ.get("VULKAN_SDK")
    if sdk:
        candidates.append(Path(sdk).expanduser() / "lib")
    sdk_dirs = sorted(Path.home().glob("VulkanSDK/*/macOS/lib"), reverse=True)
    candidates.extend(sdk_dirs)
    candidates.extend([Path("/usr/local/lib"), Path("/opt/homebrew/lib")])
    for cand in candidates:
        if (cand / "libvulkan.1.dylib").is_file():
            return cand.resolve()
    return None


def parse_totals(output: str) -> tuple[int, int, int, int]:
    vals: dict[str, int] = {}
    total = 0
    for key, rx in TOTAL_FIELD_RE.items():
        m = rx.search(output)
        if m:
            vals[key] = int(m.group(1))
            total = max(total, int(m.group(2)))
        else:
            vals[key] = 0
    return vals["passed"], vals["failed"], vals["not_supported"], total


def run_suite(
    deqp_vk: Path,
    icd_json: Path,
    vk_lib_dir: Path | None,
    spec: SuiteSpec,
    tmp_dir: Path,
) -> SuiteResult:
    qpa_path = tmp_dir / f"{spec.name}.qpa"
    env = os.environ.copy()
    env["VK_DRIVER_FILES"] = str(icd_json)
    env["VK_ICD_FILENAMES"] = str(icd_json)
    patrons_dir = icd_json.parent / "patrons"
    if patrons_dir.is_dir():
        env.setdefault("BLACKSMITH_PATRONS_DIR", str(patrons_dir))
    env["MTL_DEBUG_LAYER"] = "1"
    env["MTLF_VK_HEADLESS"] = "1"
    env["BS_CORE_STRICT"] = "1"
    env["BLACKSMITH_VK_STRICT"] = "1"
    if vk_lib_dir is not None:
        prev = env.get("DYLD_LIBRARY_PATH", "")
        env["DYLD_LIBRARY_PATH"] = f"{vk_lib_dir}:{prev}" if prev else str(vk_lib_dir)

    cmd = [
        str(deqp_vk),
        f"--deqp-case={spec.pattern}",
        f"--deqp-log-filename={qpa_path}",
        "--deqp-log-images=disable",
        "--deqp-log-shader-sources=disable",
    ]
    t0 = time.monotonic()
    proc = subprocess.run(
        cmd,
        cwd=str(deqp_vk.parent),
        env=env,
        capture_output=True,
        text=True,
        timeout=300,
    )
    elapsed = time.monotonic() - t0
    combined = f"{proc.stdout}\n{proc.stderr}"
    errs: list[str] = []

    dev_name = "<missing>"
    if qpa_path.is_file():
        qpa_text = qpa_path.read_text(errors="replace")
        m_dev = QPA_DEV_RE.search(qpa_text)
        if m_dev:
            dev_name = m_dev.group(1)
    if dev_name != EXPECTED_DEVICE_NAME:
        errs.append(f"ICD mismatch: got deviceName={dev_name!r}, expected {EXPECTED_DEVICE_NAME!r}")

    if proc.returncode < 0:
        errs.append(f"crashed with signal {-proc.returncode}")
    if "DONE!" not in proc.stdout:
        errs.append("dEQP did not reach DONE! (possible crash/abort)")

    mtl_hits = [ln.strip() for ln in combined.splitlines() if METAL_VAL_RE.search(ln)]
    if mtl_hits:
        errs.append(f"Metal validation assertion(s) ({len(mtl_hits)}): {mtl_hits[0][:160]}")

    sh_hits = [ln.strip() for ln in combined.splitlines() if SHADER_ERR_RE.search(ln)]
    if sh_hits:
        errs.append(f"shader/PSO compile failure(s) ({len(sh_hits)}): {sh_hits[0][:160]}")

    passed, failed, not_sup, total = parse_totals(proc.stdout)
    if total < spec.min_total:
        errs.append(f"expected >={spec.min_total} cases, ran {total}")

    if proc.returncode != 0:
        errs.append(f"non-zero exit code rc={proc.returncode}")
    if failed != 0:
        errs.append(f"Failed={failed}/{total} (strict 0 required)")
    if passed < spec.min_passed or passed <= 0:
        errs.append(f"Passed={passed} below floor {max(1, spec.min_passed)}")

    return SuiteResult(
        spec=spec,
        rc=proc.returncode,
        device_name=dev_name,
        passed=passed,
        failed=failed,
        not_supported=not_sup,
        total=total,
        elapsed_s=elapsed,
        errors=tuple(errs),
    )


def build_arg_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description="Blacksmith C2 Khronos Vulkan CTS Gate")
    mode = p.add_mutually_exclusive_group()
    mode.add_argument("--wave1", action="store_true", help="Run fast curated Wave 1 gate (default)")
    mode.add_argument("--full", action="store_true", help="Run broader Wave 1 + extended integer/RP suites")
    p.add_argument("--deqp-vk", default=None, help="Explicit path to deqp-vk binary")
    p.add_argument("--icd", default=None, help="Explicit path to blacksmith_icd.json")
    p.add_argument("--vk-lib-dir", default=None, help="Explicit directory containing libvulkan.1.dylib")
    return p


def main(argv: list[str] | None = None) -> int:
    args = build_arg_parser().parse_args(argv)
    repo_root = Path(__file__).resolve().parent.parent
    deqp_vk = discover_deqp_vk(repo_root, args.deqp_vk)
    icd_json = discover_icd_json(repo_root, args.icd)
    vk_lib_dir = discover_vk_lib_dir(args.vk_lib_dir)

    suites = WAVE1_SUITES + (FULL_EXTRA_SUITES if args.full else ())
    mode_label = "full" if args.full else "wave1"
    print(f"=== Blacksmith C2 Khronos CTS Gate ({mode_label}, MTL_DEBUG_LAYER=1) ===")
    print(f"  deqp-vk    : {deqp_vk}")
    print(f"  ICD JSON   : {icd_json}")
    print(f"  Vulkan lib : {vk_lib_dir if vk_lib_dir else '<system default>'}")

    results: list[SuiteResult] = []
    t_start = time.monotonic()
    with tempfile.TemporaryDirectory(prefix="bs_cts_") as tmp:
        tmp_dir = Path(tmp)
        for spec in suites:
            res = run_suite(deqp_vk, icd_json, vk_lib_dir, spec, tmp_dir)
            results.append(res)
            tag = "PASS" if not res.errors else "FAIL"
            print(
                f"[{tag}] {spec.name:<22} (STRICT  ) "
                f"pass={res.passed:<3} fail={res.failed:<2} ns={res.not_supported:<2} tot={res.total:<3} "
                f"({res.elapsed_s:.2f}s)"
            )
            for err in res.errors:
                print(f"       -> {err}", file=sys.stderr)

    wall = time.monotonic() - t_start
    s_pass = sum(r.passed for r in results)
    s_fail = sum(r.failed for r in results)
    s_ns = sum(r.not_supported for r in results)
    s_tot = sum(r.total for r in results)
    bad = [r for r in results if r.errors]

    print(
        f"=== CTS SUMMARY ({mode_label}): device='{EXPECTED_DEVICE_NAME}' | "
        f"strict: {s_pass}/{s_tot} passed, {s_fail} failed, {s_ns} not_supported | "
        f"suites: {len(results) - len(bad)}/{len(results)} passed | "
        f"wall={wall:.2f}s ==="
    )
    if bad:
        print(f"[FAIL] CTS Gate: {len(bad)}/{len(results)} suite(s) failed!", file=sys.stderr)
        return 1
    print(f"[PASS] CTS Gate: {len(results)}/{len(results)} suites verified (0 crashes, 0 MTL validation warnings, 0 shader errors)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
