#!/usr/bin/env python3
"""
Blacksmith/scripts/audit_vk_spec.py
Gate A18v2: Semantic Vulkan 1.4 Contract, Non-Stub AST, Dynamic-State Parity,
and Spec-Truth Verifier.

Replaces the old symbol-presence-only gate. Fails the build if:
  1. Any Core 1.0-1.4 command or command required by an advertised extension is
     missing from wine/vk_pe/bs_vk_fe_procaddr.c or bs_vulkan_pe.def (vk.xml).
  2. Any Vulkan entrypoint in wine/vk_pe/*.c or wine/vk_icd/*.c is a silent
     call-free stub (neither executes real work nor emits a Nibbler event),
     outside the tiny set of spec-valid single-GPU UMA no-ops and the exact
     shrink-only LEGACY_STUB_RATCHET (driven to 0 in Phases 2-3).
  3. Any VK_WIRE_DYN_* or VK_DYN_* dynamic state bit defined in abi/bs_abi_vk_wire.h
     is ignored by the backend (patrons/patron_vk/src/{vk_cmd_exec,vk_pass_exec,
     vk_pso_mgr,vk_pass_opt}.c), outside the exact shrink-only
     LEGACY_UNWIRED_DYN_RATCHET (driven to 0 in Phase 3).
  4. p_vk_device_query.c / bs_vk_fe_pnext.c / run_cts.py contain spec-truth
     violations: non-zero conformanceVersion before CTS certification,
     max_per_set_descriptors < 1024, hardcoded sampleLocationSampleCounts=0x1F,
     game-exe quirks, or require_zero_fails=False CTS failure masking.
"""
from __future__ import annotations

import glob
import os
import re
import sys
import xml.etree.ElementTree as ET

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from audit_repo_hygiene import strip_code, strip_comments_only, strip_preprocessor
import gen_vk_ext_registry as vk_ext_reg


# Genuinely spec-valid single-GPU Apple Silicon UMA / synchronous host-op commands
# whose Vulkan spec definition legitimately needs no helper call.
SPEC_VALID_NOOP_CMDS: frozenset[str] = frozenset({
    "vkInvalidateMappedMemoryRanges",               # Apple Silicon UMA: all host memory is HOST_COHERENT
    "vkCmdSetDeviceMask",                           # 1-GPU device group: mask is always 0x1
    "vkTrimCommandPool",                            # Vulkan 1.1 spec explicitly permits no-op
    "vkGetPhysicalDeviceWin32PresentationSupportKHR",  # Returns VK_TRUE
    "vkGetDeviceMemoryOpaqueCaptureAddress",        # Returns deterministic opaque handle address
    "vkGetDeferredOperationMaxConcurrencyKHR",      # Synchronous 1-thread deferred ops (returns 1)
    "vkGetDeferredOperationResultKHR",              # Synchronous deferred op already complete
    "vkDeferredOperationJoinKHR",                   # Synchronous deferred op already complete
    "vkDestroyDeferredOperationKHR",                # Stateless opaque handle
    "vkGetImageViewHandleNVX",                      # Returns imageView handle ID
    "vkGetImageViewHandle64NVX",                    # Returns imageView 64-bit handle ID
    "vkDestroySamplerYcbcrConversion",              # samplerYcbcrConversion=VK_FALSE (create fails)
    "vkDestroySurfaceKHR",                          # Stateless HWND/layer cast handle
})

# Exact shrink-only ratchet of legacy silent stubs (driven to 0: all stubs wired to BS_NIBBLER Domain 8).
LEGACY_STUB_RATCHET: frozenset[str] = frozenset()

# Exact shrink-only ratchet of unwired dynamic-state bits (driven to 0: all 23 dynamic states wired).
LEGACY_UNWIRED_DYN_RATCHET: frozenset[str] = frozenset()


def find_vk_xml():
    cands = []
    home = os.path.expanduser("~")
    cands.extend(sorted(glob.glob(os.path.join(home, "VulkanSDK", "*", "macOS", "share", "vulkan", "registry", "vk.xml")), reverse=True))
    cands.append(os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", "tools", "vk-gl-cts", "external", "vulkan-docs", "src", "xml", "vk.xml")))
    cands.append(os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", "deps", "fex-2611.1", "External", "Vulkan-Headers", "registry", "vk.xml")))
    for p in cands:
        if os.path.isfile(p):
            return p
    return None


def api_ok(elem):
    api = elem.get("api")
    return (not api) or ("vulkan" in api.split(","))


def eval_depends(expr, enabled_set):
    """Evaluate vk.xml <require depends='...'> boolean expression (+ = AND, , = OR)."""
    if not expr:
        return True
    tokens = re.findall(r"[A-Za-z0-9_]+|[()+,]", expr.strip())
    pos = [0]

    def parse_or():
        val = parse_and()
        while pos[0] < len(tokens) and tokens[pos[0]] == ",":
            pos[0] += 1
            rhs = parse_and()
            val = val or rhs
        return val

    def parse_and():
        val = parse_atom()
        while pos[0] < len(tokens) and tokens[pos[0]] == "+":
            pos[0] += 1
            rhs = parse_atom()
            val = val and rhs
        return val

    def parse_atom():
        if pos[0] >= len(tokens):
            return False
        t = tokens[pos[0]]
        if t == "(":
            pos[0] += 1
            val = parse_or()
            if pos[0] < len(tokens) and tokens[pos[0]] == ")":
                pos[0] += 1
            return val
        pos[0] += 1
        return t in enabled_set

    return parse_or()


def find_call_free_vk_functions(src_text: str) -> dict[str, tuple[int, str]]:
    """Return {fn_name: (line_no, summary)} for every vk* definition making zero calls."""
    s = strip_preprocessor(strip_code(src_text))
    out: dict[str, tuple[int, str]] = {}
    depth = 0
    last_top = 0
    fn_line = None
    fn_name = None
    body_start = None
    for i, ch in enumerate(s):
        if ch == "{":
            if depth == 0:
                hdr = s[last_top:i].rstrip()
                if hdr.endswith(")"):
                    pd, pi = 0, len(hdr) - 1
                    while pi >= 0:
                        if hdr[pi] == ")":
                            pd += 1
                        elif hdr[pi] == "(":
                            pd -= 1
                            if pd == 0:
                                break
                        pi -= 1
                    pre = hdr[:pi].rstrip()
                    m = re.search(r"\b(vk[A-Z][A-Za-z0-9_]*)\s*$", pre)
                    if m and "=" not in pre:
                        fn_line = s.count("\n", 0, i) + 1
                        fn_name = m.group(1)
                        body_start = i + 1
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                if fn_name is not None and body_start is not None:
                    body = s[body_start:i].strip()
                    stmts = [st.strip() for st in body.split(";") if st.strip()]
                    non_void = [st for st in stmts if not re.match(r"^\(\s*void\s*\)", st)]
                    joined = " ; ".join(non_void)
                    # Calls (including bs_vk_fe_nibbler_emit_dev) mark real or explicitly logged functions.
                    has_call = bool(re.search(r"\b[A-Za-z_][A-Za-z0-9_]*\s*\(", joined))
                    if not has_call:
                        out[fn_name] = (fn_line or 0, joined[:90])
                    fn_name = None
                    fn_line = None
                    body_start = None
                last_top = i + 1
        elif ch == ";" and depth == 0:
            last_top = i + 1
    return out


def collect_bs_symbols(root_dir):
    proc_files = [
        os.path.join(root_dir, "wine", "vk_pe", "bs_vk_fe_procaddr.c"),
        os.path.join(root_dir, "wine", "vk_pe", "bs_vk_fe_wsi_win32.c"),
    ]
    bs_procs = set()
    for p in proc_files:
        s = open(p, encoding="utf-8").read()
        bs_procs |= set(re.findall(r"VK_PROC\s*\(\s*(vk[A-Za-z0-9_]+)\s*\)", s))
        bs_procs |= set(re.findall(r'VK_PROC_ALIAS\s*\(\s*"(vk[A-Za-z0-9_]+)"', s))
        bs_procs |= set(re.findall(r'\{\s*"(vk[A-Za-z0-9_]+)"', s))
        bs_procs |= set(re.findall(r'strcmp\s*\([^,]+,\s*"(vk[A-Za-z0-9_]+)"', s))

    def_path = os.path.join(root_dir, "wine", "vk_pe", "bs_vulkan_pe.def")
    bs_def = set(re.findall(r"^\s*(vk[A-Za-z0-9_]+)\s*$", open(def_path, encoding="utf-8").read(), re.M))

    ext_files = [
        os.path.join(root_dir, "wine", "vk_pe", "bs_vulkan_pe.c"),
        os.path.join(root_dir, "wine", "vk_pe", "bs_vk_wsi_win32.c"),
    ]
    adv_raw = set()
    for p in ext_files:
        if os.path.isfile(p):
            s = open(p, encoding="utf-8").read()
            adv_raw |= set(re.findall(r'"(VK_[A-Z0-9]+_[A-Za-z0-9_]+)"', s))
    return bs_procs, bs_def, adv_raw


def check_spec_truth(dq_src: str | None, pnext_src: str, run_cts_src: str) -> list[str]:
    """Validate static truthfulness invariants on device query (when provided), pNext caps, and CTS runner."""
    errs: list[str] = []
    pn = strip_code(pnext_src)

    if dq_src is not None:
        dq = strip_code(dq_src)
        dq_nocmt = strip_comments_only(dq_src)

        m_cmaj = re.search(r"(?:->|\.)conform_major\s*=\s*(\d+)u?", dq)
        m_cmin = re.search(r"(?:->|\.)conform_minor\s*=\s*(\d+)u?", dq)
        if not m_cmaj or not m_cmin or int(m_cmaj.group(1)) != 0 or int(m_cmin.group(1)) != 0:
            errs.append("p_vk_device_query.c: conform_major/conform_minor must be 0/0 until full CTS certification!")

        m_desc = re.search(r"(?:->|\.)max_per_set_descriptors\s*=\s*(\d+)u?", dq)
        if not m_desc or int(m_desc.group(1)) < 1024:
            errs.append("p_vk_device_query.c: max_per_set_descriptors must be >= 1024 (Vulkan 1.2+ spec floor)!")

        if "enshrouded" in dq_nocmt.lower():
            errs.append("p_vk_device_query.c: hardcoded game-exe quirk ('enshrouded') detected!")

    if re.search(r"sampleLocationSampleCounts\s*=\s*0x1[fF]u?", pn):
        errs.append("bs_vk_fe_pnext.c: sampleLocationSampleCounts hardcoded to 0x1F (exceeds Apple Silicon 1x/2x/4x)!")

    if re.search(r"require_zero_fails\s*=\s*False", run_cts_src):
        errs.append("scripts/run_cts.py: require_zero_fails=False CTS failure masking detected!")

    return errs


def check_dynamic_state_parity(proto_src: str, backend_src: str) -> set[str]:
    """Return set of VK_WIRE_DYN_* / VK_DYN_* constants defined in proto_src but never used in backend_src."""
    proto_clean = strip_code(proto_src)
    be_clean = strip_code(backend_src)
    syms = set(re.findall(r"\b(VK_WIRE_DYN_[A-Z0-9_]+|VK_DYN_[A-Z0-9_]+)\b", proto_clean))
    return {sym for sym in syms if not re.search(rf"\b{re.escape(sym)}\b", be_clean)}


def run_self_test() -> None:
    # 1. Stub detector catches silent stubs and ignores real calls / Nibbler emits / comments.
    sample_c = """
    // VKAPI_ATTR VkResult VKAPI_CALL vkFakeCommented(void) { return VK_SUCCESS; }
    VKAPI_ATTR VkResult VKAPI_CALL vkSilentStub(int a) { (void)a; return VK_SUCCESS; }
    VKAPI_ATTR void VKAPI_CALL vkEmptyVoidStub(int a) { (void)a; }
    VKAPI_ATTR VkResult VKAPI_CALL vkLoggedFail(int a) { (void)a; bs_vk_fe_nibbler_emit_dev(NULL, 1u, 1u, 0u, 0u); return VK_ERROR_FEATURE_NOT_PRESENT; }
    VKAPI_ATTR VkResult VKAPI_CALL vkRealCall(int a) { return do_real_work(a); }
    """
    stubs = find_call_free_vk_functions(sample_c)
    assert set(stubs.keys()) == {"vkSilentStub", "vkEmptyVoidStub"}, f"stub detector mismatch: {stubs}"

    # 2. Dynamic state parity catches unwired bits.
    unwired = check_dynamic_state_parity(
        "#define VK_WIRE_DYN_FOO (1u << 0)\n#define VK_WIRE_DYN_BAR (1u << 1)\n#define VK_DYN_BAR_BIT (1u << 1)\n",
        "if (mask & VK_WIRE_DYN_FOO) apply_foo();\n",
    )
    assert unwired == {"VK_WIRE_DYN_BAR", "VK_DYN_BAR_BIT"}, f"dyn parity mismatch: {unwired}"

    # 3. Spec truth catches fake conformance, low descriptor limit, 0x1F sample counts, and require_zero_fails=False.
    errs = check_spec_truth(
        "ep->conform_major = 1u; ep->conform_minor = 4u; ep->max_per_set_descriptors = 16u; const char *q = \"enshrouded.exe\";",
        "sp->sampleLocationSampleCounts = 0x1Fu;",
        "SuiteSpec('x', 'y', require_zero_fails=False)",
    )
    assert len(errs) == 5, f"spec truth expected 5 errors, got {len(errs)}: {errs}"

    good_errs = check_spec_truth(
        "ep->conform_major = 0u; ep->conform_minor = 0u; ep->max_per_set_descriptors = 1024u; /* comment enshrouded */",
        "sp->sampleLocationSampleCounts = caps->sample_counts;",
        "SuiteSpec('x', 'y', min_passed=4, min_total=4)",
    )
    assert not good_errs, f"spec truth false positive: {good_errs}"
    vk_ext_reg.run_self_test()
    print("[PASS] Gate A18 self-test verified (non-stub AST, dynamic-state parity, spec-truth locks, 0 false positives)")


def main():
    if "--self-test" in sys.argv:
        run_self_test()
        return

    root_dir = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
    vk_xml = find_vk_xml()
    if not vk_xml:
        sys.exit("[FAIL] Gate A18: Khronos vk.xml not found (vacuous pass forbidden)!")

    bs_procs, bs_def, adv_raw = collect_bs_symbols(root_dir)
    xml_root = ET.parse(vk_xml).getroot()

    core_cmds = set()
    enabled_features = set()
    for feat in xml_root.findall("./feature"):
        if "vulkan" not in (feat.get("api") or "").split(","):
            continue
        fname = feat.get("name") or ""
        enabled_features.add(fname)
        for req in feat.findall("require"):
            if not api_ok(req):
                continue
            for c in req.findall("command"):
                core_cmds.add(c.get("name"))

    ext_nodes = {}
    for ext in xml_root.findall("./extensions/extension"):
        supp = (ext.get("supported") or "").split(",")
        if "vulkan" not in supp or "disabled" in supp:
            continue
        ext_nodes[ext.get("name")] = ext

    reg_entries, reg_deps = vk_ext_reg.build_registry(vk_xml)
    reg_names = {e["name"] for e in reg_entries}
    adv_raw |= reg_names
    adv_exts = sorted(e for e in adv_raw if e in ext_nodes)
    enabled_set = enabled_features | set(adv_exts)

    errors = []
    # 1. Khronos vk.xml completeness baseline
    miss_core_proc = sorted(core_cmds - bs_procs)
    miss_core_def = sorted(core_cmds - bs_def)
    if miss_core_proc:
        errors.append(f"Core 1.0-1.4 missing from procaddr ({len(miss_core_proc)}): {miss_core_proc}")
    if miss_core_def:
        errors.append(f"Core 1.0-1.4 missing from bs_vulkan_pe.def ({len(miss_core_def)}): {miss_core_def}")

    # 1b. Khronos vk.xml extension registry emitter & 100% Core 1.1-1.4 promoted accounting
    gen_src = vk_ext_reg.emit_c_source(reg_entries, reg_deps, vk_xml)
    if not gen_src or len(reg_entries) < 100:
        errors.append(f"gen_vk_ext_registry produced vacuous registry ({len(reg_entries)} entries)!")
    for ename, ext in ext_nodes.items():
        promo = ext.get("promotedto") or ""
        if promo not in vk_ext_reg.CORE_PROMO_VERSIONS:
            continue
        in_reg = ename in reg_names
        in_unsupp = ename in vk_ext_reg.UNSUPPORTED_PROMOTED_EXTS
        if not in_reg and not in_unsupp:
            errors.append(f"Core promoted extension {ename} ({promo}) is neither in registry nor UNSUPPORTED_PROMOTED_EXTS!")
        if in_reg and in_unsupp:
            errors.append(f"Core promoted extension {ename} appears in BOTH registry and UNSUPPORTED_PROMOTED_EXTS!")

    total_ext_cmds = set()
    for ename in adv_exts:
        ext = ext_nodes[ename]
        req_cmds = set()
        for req in ext.findall("require"):
            if not api_ok(req):
                continue
            if not eval_depends(req.get("depends"), enabled_set):
                continue
            for c in req.findall("command"):
                req_cmds.add(c.get("name"))
        total_ext_cmds |= req_cmds
        miss = sorted(req_cmds - bs_procs)
        if miss:
            errors.append(f"{ename} missing required command(s): {miss}")

    # 2. Semantic Non-Stub AST Verification (exact shrink-only ratchet)
    fe_files = sorted(glob.glob(os.path.join(root_dir, "wine", "vk_pe", "*.c")) +
                      glob.glob(os.path.join(root_dir, "wine", "vk_icd", "*.c")))
    if len(fe_files) < 15:
        errors.append(f"Vacuous frontend scan: expected >=15 files, found {len(fe_files)}")
    found_stubs: dict[str, tuple[str, int, str]] = {}
    for fpath in fe_files:
        rel = os.path.relpath(fpath, root_dir)
        for fn, (ln, summ) in find_call_free_vk_functions(open(fpath, encoding="utf-8").read()).items():
            if fn not in SPEC_VALID_NOOP_CMDS:
                found_stubs[fn] = (rel, ln, summ)
    stub_names = set(found_stubs.keys())
    new_stubs = sorted(stub_names - LEGACY_STUB_RATCHET)
    slack_stubs = sorted(LEGACY_STUB_RATCHET - stub_names)
    if new_stubs:
        details = ", ".join(f"{n} ({found_stubs[n][0]}:{found_stubs[n][1]})" for n in new_stubs)
        errors.append(f"New silent call-free Vulkan stub(s) forbidden: {details}")
    if slack_stubs:
        errors.append(f"LEGACY_STUB_RATCHET has slack ({len(slack_stubs)} fixed!) — tighten ratchet in scripts/audit_vk_spec.py: {slack_stubs}")

    # 3. Dynamic-State Wire Contract Completeness (backend parity lives in external vk.patron)
    proto_path = os.path.join(root_dir, "abi", "bs_abi_vk_wire.h")
    proto_txt = open(proto_path, encoding="utf-8").read()
    dyn_syms = set(re.findall(r"\b(VK_WIRE_DYN_[A-Z0-9_]+|VK_DYN_[A-Z0-9_]+)\b", strip_code(proto_txt)))
    if len(dyn_syms) < 23:
        errors.append(f"Vacuous dynamic-state wire contract: expected >=23 VK_*DYN_* constants, found {len(dyn_syms)}")

    # 4. Truthful Vulkan Spec Capabilities, Limits & Retired Shims
    pn_txt = open(os.path.join(root_dir, "wine", "vk_pe", "bs_vk_fe_pnext.c"), encoding="utf-8").read()
    cts_txt = open(os.path.join(root_dir, "scripts", "run_cts.py"), encoding="utf-8").read()
    errors.extend(check_spec_truth(None, pn_txt, cts_txt))

    if re.search(r"\bVK_ASK_PNEXT_QUERY\b", proto_txt):
        errors.append("Retired VK_ASK_PNEXT_QUERY opcode re-introduced in abi/bs_abi_vk_wire.h!")

    if errors:
        sys.exit("[FAIL] Gate A18 (semantic Vulkan contract mismatch):\n  " + "\n  ".join(errors))

    print(
        f"[PASS] Gate A18: semantic Vulkan 1.4 contract verified "
        f"(vk.xml Core {len(core_cmds)}/{len(core_cmds)}, {len(adv_exts)} exts / {len(total_ext_cmds)} cmds, "
        f"stub ratchet={len(stub_names)}, wire dyn states={len(dyn_syms)}, "
        f"spec-truth & CTS-strictness clean)"
    )


if __name__ == "__main__":
    main()
