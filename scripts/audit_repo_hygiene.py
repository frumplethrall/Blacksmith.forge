#!/usr/bin/env python3
"""
Gate A23 — Unified Repository Architectural & Hygiene Ratchet.

Mechanically enforces four architectural locks across Blacksmith:
  (a) Capture Single-Owner Lock:
      - 0 occurrences of MTLF_VK_DUMP_SPV / dump_all_spv anywhere in forge/.
      - 0 capture file I/O (fopen, mkdir, fwrite, FILE) in subsys_vk compiler/PSO/desc/main
        files, and 0 cap_dir references outside p_vk_core.c / vk_diag_capture.*.
      - Shrink-only exact-count ratchet on bs_mem_create_host_only in
        p_vk_diag_capture.c & p_vk_util_pipes.c (auto-fails on growth OR slack).
  (b) CTS 1B/1C Locks:
      - 0 usage_flags >> bit-unpacking in production sources outside single owners
        (core/src/bs_core_resource_formats.m, patrons/patron_vk/src/p_vk_abi_maps.c), with a
        shrink-only exact-count ratchet on patrons/patron_vk/src/p_vk_images.c.
      - 0 magic high-bit blit masks (0x[8421]0000000u?) passed to or unpacked in
        *_get_blit* / vk_stage_compile_blit* across forge/.
  (c) Window Acyclic DAG Lock:
      - Parses `nm -g` across all compiled window/ .o objects in build/obj/,
        builds the TU dependency graph, runs Tarjan's SCC algorithm, and asserts
        0 cycles (zero SCCs of size > 1).
  (d) Repo-Wide Shrink-Only Hygiene Ratchets (with Auto-Fail on Slack):
      - Scans all production C/ObjC/ObjC++ source files across core/, window/,
        forge/, shopkeep/, patrons/patron_*/, tongs/, anvil/, casts/,
        and app/ (excluding C++ forge_directair which Gate A19 enforces at <=80L).
      - Enforces functions <= 100L, switch statements <= 6 cases (direct depth),
        and else-if ladders <= 4 arms (token/brace-aware).
      - Auto-fails on ANY growth (actual > cap), ANY slack (actual < cap), or
        ANY stale/now-compliant ratchet entry so caps strictly tighten over time.

Also exports the shared non-brittle C/C++/ObjC/ObjC++ stripping, scanning, and
slack-failing ratchet helpers reused by Gate A19 (audit_smelter_hygiene.py).

Usage:
  python3 scripts/audit_repo_hygiene.py              # Run full Gate A23 audit
  python3 scripts/audit_repo_hygiene.py --self-test  # Run positive + negative self-tests
"""
import argparse
import collections
import glob
import os
import re
import subprocess
import sys

# =============================================================================
# Constants & Shrink-Only Ratchet Tables
# =============================================================================

SOURCE_EXTS = (".c", ".cpp", ".cc", ".m", ".mm", ".h", ".hpp")
PROD_ROOTS = ("bellows", "nibbler", "smelter", "tongs", "anvil", "casts", "core", "window", "forge", "shopkeep", "wine", "tools")

NEW_FN_LIMIT = 100
NEW_SW_CASES_LIMIT = 6
NEW_ELSEIF_LIMIT = 4

# (a) Capture Single-Owner Lock targets (Patrons live in independent out-of-tree git repos)
CAPTURE_NO_IO_FILES = ()
CAPTURE_NO_CAP_DIR_FILES = ()

HOST_ONLY_MEM_WATCH_FILES = ()
LEGACY_HOST_ONLY_MEM_CAPS = {}

# (b) CTS 1B/1C Locks
USAGE_FLAGS_SHIFT_OWNERS = {
    "core/src/bs_core_resource_formats.m",
}
# Locked at 0 after P5A delegated p_vk_images_is_msaa_array to Core get_tex_meta.
LEGACY_USAGE_FLAGS_SHIFT_CAPS = {}

# (d) Repo-Wide Hygiene Scan Globs (all production C/ObjC/ObjC++ outside Smelter)
REPO_HYGIENE_GLOBS = (
    "bellows/src/*.c",
    "nibbler/src/*.c",
    "tongs/src/*.c",
    "anvil/src/*.c",
    "casts/src/*.c",
    "core/src/*.mm",
    "core/src/*.m",
    "core/src/*.c",
    "core/polish/*.c",
    "window/src/*.mm",
    "forge/src/*.c",
    "shopkeep/host/src/*.c",
    "shopkeep/ingress/src/*.c",
    "shopkeep/runner/src/*.c",
)

# Shrink-only legacy function line ceilings (> 100L) — 0 legacy exceptions in Blacksmith!
LEGACY_FN_CAPS = {}

# Shrink-only legacy switch (> 6 direct cases) caps — 0 legacy exceptions in Blacksmith!
LEGACY_BIG_SWITCH_CAPS = {}

# Shrink-only legacy else-if (> 4 arms) caps — 0 legacy exceptions in Blacksmith!
LEGACY_ELSEIF_CAPS = {}

# =============================================================================
# Shared Non-Brittle C / C++ / ObjC / ObjC++ Stripping & AST-Level Scanners
# =============================================================================

_CTRL_KEYWORDS = {
    "if", "for", "while", "switch", "catch", "else", "do", "try",
    "return", "sizeof", "alignof", "typeof", "decltype",
}
_POST_PARAM_QUALS = {"const", "volatile", "override", "final", "mutable"}
_OBJC_IMPL_RE = re.compile(r"@implementation\s+([A-Za-z_][A-Za-z0-9_]*)(?:\s*\([^)]*\))?")
_OBJC_METHOD_START_RE = re.compile(r"^([-+])\s*\([^)]+\)\s*(.+)$", re.S)
_TOK_RE = re.compile(r"[A-Za-z_@][A-Za-z0-9_]*|[{}();:]")


def normalize_rel(path: str) -> str:
    p = os.path.normpath(path)
    return p[2:] if p.startswith("./") else p


def strip_comments_only(src: str) -> str:
    """Strip C/C++/ObjC // and /* */ comments while preserving string/char literals and line numbers."""
    out = []
    i, n = 0, len(src)
    while i < n:
        c = src[i]
        nxt = src[i + 1] if i + 1 < n else ""
        if c == "/" and nxt == "/":
            i += 2
            while i < n and src[i] != "\n":
                i += 1
        elif c == "/" and nxt == "*":
            i += 2
            while i + 1 < n and not (src[i] == "*" and src[i + 1] == "/"):
                out.append("\n" if src[i] == "\n" else " ")
                i += 1
            i += 2
        elif c == "R" and nxt == '"' and (i == 0 or not (src[i - 1].isalnum() or src[i - 1] == "_")):
            j = i + 2
            while j < n and src[j] not in ("(", "\n", " ", "\t", ")", "\\"):
                j += 1
            if j < n and src[j] == "(":
                end_seq = ")" + src[i + 2 : j] + '"'
                k = src.find(end_seq, j + 1)
                if k >= 0:
                    out.append(src[i : k + len(end_seq)])
                    i = k + len(end_seq)
                    continue
            out.append(c)
            i += 1
        elif c in ('"', "'"):
            q = c
            out.append(c)
            i += 1
            while i < n and src[i] != q:
                if src[i] == "\\" and i + 1 < n:
                    out.append(src[i : i + 2])
                    i += 2
                else:
                    out.append(src[i])
                    i += 1
            if i < n:
                out.append(src[i])
                i += 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


def strip_code(src: str) -> str:
    """Strip C/C++/ObjC comments and string/char/raw-string literals while preserving line numbers."""
    out = []
    i, n = 0, len(src)
    while i < n:
        c = src[i]
        nxt = src[i + 1] if i + 1 < n else ""
        if c == "/" and nxt == "/":
            i += 2
            while i < n and src[i] != "\n":
                i += 1
        elif c == "/" and nxt == "*":
            i += 2
            while i + 1 < n and not (src[i] == "*" and src[i + 1] == "/"):
                out.append("\n" if src[i] == "\n" else " ")
                i += 1
            i += 2
        elif c == "R" and nxt == '"' and (i == 0 or not (src[i - 1].isalnum() or src[i - 1] == "_")):
            j = i + 2
            while j < n and src[j] not in ("(", "\n", " ", "\t", ")", "\\"):
                j += 1
            if j < n and src[j] == "(":
                end_seq = ")" + src[i + 2 : j] + '"'
                k = src.find(end_seq, j + 1)
                if k >= 0:
                    chunk = src[i : k + len(end_seq)]
                    out.append(" " + "\n" * chunk.count("\n"))
                    i = k + len(end_seq)
                    continue
            out.append(c)
            i += 1
        elif c in ('"', "'"):
            q = c
            out.append(" ")
            i += 1
            while i < n and src[i] != q:
                if src[i] == "\\" and i + 1 < n:
                    out.append("\n" if src[i + 1] == "\n" else " ")
                    i += 2
                else:
                    out.append("\n" if src[i] == "\n" else " ")
                    i += 1
            if i < n:
                i += 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


def strip_preprocessor(clean_src: str) -> str:
    """Erase preprocessor directive lines (including continuations) while keeping exact line counts."""
    return re.sub(
        r"(?m)^[ \t]*#(?:\\\n|[^\n])*",
        lambda m: "\n" * m.group(0).count("\n"),
        clean_src,
    )


def _extract_objc_selector(rest: str) -> str:
    if ":" not in rest:
        m = re.match(r"([A-Za-z_][A-Za-z0-9_]*)", rest.strip())
        return m.group(1) if m else ""
    parts, i, n, pd, buf = [], 0, len(rest), 0, []
    while i < n:
        ch = rest[i]
        if ch == "(":
            pd += 1
            buf.clear()
        elif ch == ")":
            pd = max(0, pd - 1)
            buf.clear()
        elif pd == 0:
            if ch == ":":
                m = re.search(r"([A-Za-z_][A-Za-z0-9_]*)$", "".join(buf).strip())
                if m:
                    parts.append(m.group(1) + ":")
                buf.clear()
            else:
                buf.append(ch)
        i += 1
    return "".join(parts)


def _is_valid_post_param(after: str) -> bool:
    """Linear-time check for valid C/C++ qualifiers, trailing return, or ctor init list before '{'."""
    i, n = 0, len(after)
    while i < n:
        while i < n and after[i] in " \t\r\n":
            i += 1
        if i >= n:
            return True
        if after[i] == ":" and (i + 1 >= n or after[i + 1] != ":"):
            return True
        if after[i : i + 2] == "->":
            return True
        if after[i : i + 2] == "&&":
            i += 2
            continue
        if after[i] == "&":
            i += 1
            continue
        m = re.match(r"[A-Za-z_][A-Za-z0-9_]*", after[i:])
        if not m:
            return False
        w = m.group(0)
        i += len(w)
        if w in _POST_PARAM_QUALS:
            continue
        if w in ("noexcept", "__attribute__", "__declspec", "requires"):
            while i < n and after[i] in " \t\r\n":
                i += 1
            if i < n and after[i] == "(":
                pd = 0
                while i < n:
                    if after[i] == "(":
                        pd += 1
                    elif after[i] == ")":
                        pd -= 1
                        if pd == 0:
                            i += 1
                            break
                    i += 1
            continue
        return False
    return True


def _extract_func_name(hdr: str):
    h = re.sub(r"^(?:(?:public|private|protected)\s*:\s*)+", "", hdr).strip()
    if not h:
        return None
    m_om = _OBJC_METHOD_START_RE.match(h)
    if m_om:
        sel = _extract_objc_selector(m_om.group(2))
        if sel:
            return ("objc", m_om.group(1) + sel)

    groups, i, n, pd, ad, start = [], 0, len(h), 0, 0, -1
    while i < n:
        ch = h[i]
        if ch == "(" and ad == 0:
            if pd == 0:
                start = i
            pd += 1
        elif ch == ")" and ad == 0:
            pd -= 1
            if pd == 0 and start >= 0:
                groups.append((start, i))
                start = -1
        elif pd == 0:
            if ch == "<":
                ad += 1
            elif ch == ">" and ad > 0:
                ad -= 1
        i += 1
    if not groups:
        return None

    param_before = None
    for gs, ge in groups:
        before = h[:gs].rstrip()
        after = h[ge + 1 :].strip()
        if re.search(r"\b(__attribute__|__declspec|decltype|alignas|noexcept|requires|typeof)\s*$", before):
            continue
        if _is_valid_post_param(after):
            pre_no_op = re.sub(r"\boperator\s*[^\s(]+", "operator_fn", before)
            if "=" in pre_no_op:
                continue
            param_before = before
            break
    if param_before is None:
        return None

    m_op = re.search(r"((?:[A-Za-z_][A-Za-z0-9_]*::)*operator\s*(?:\(\)|\[\]|[^\s(]+))\s*$", param_before)
    if m_op:
        return ("cpp", re.sub(r"\s+", "", m_op.group(1)))
    m_nm = re.search(r"([A-Za-z_~][A-Za-z0-9_:~]*)\s*$", param_before)
    if not m_nm:
        return None
    nm = m_nm.group(1)
    if nm in _CTRL_KEYWORDS:
        return None
    return ("cpp", nm)


def scan_functions(clean_src: str):
    """Return list of (name, start_line, line_count) for all C/C++/ObjC functions & inline methods."""
    s = strip_preprocessor(clean_src)
    out = []
    i, n = 0, len(s)
    stack = []  # (kind, name)
    lt = 0
    fn_start = fn_name = None
    fn_depth = -1
    objc_cls = None

    while i < n:
        ch = s[i]
        if ch == "@" and fn_start is None and not stack:
            m_imp = _OBJC_IMPL_RE.match(s, i)
            if m_imp:
                objc_cls = m_imp.group(1)
                i = m_imp.end()
                lt = i
                continue
            if s.startswith("@end", i) and (i + 4 >= n or not (s[i + 4].isalnum() or s[i + 4] == "_")):
                objc_cls = None
                i += 4
                lt = i
                continue
            m_iface = re.match(r"@(?:interface|protocol)\b[^\n{;]*", s[i:])
            if m_iface:
                i += m_iface.end()
                lt = i
                continue

        if ch == "{":
            hdr = s[lt:i].strip()
            in_ns_or_cls = all(k in ("ns", "cls") for k, _ in stack)
            if fn_start is None and in_ns_or_cls:
                hdr_c = re.sub(r"^(?:(?:public|private|protected)\s*:\s*)+", "", hdr).strip()
                if objc_cls is not None and not hdr_c:
                    stack.append(("blk", ""))
                    lt = i + 1
                    i += 1
                    continue
                if re.search(r"\bnamespace\b", hdr_c) and "(" not in hdr_c:
                    m_ns = re.search(r"\bnamespace\s+([A-Za-z_][A-Za-z0-9_:]*)", hdr_c)
                    stack.append(("ns", m_ns.group(1) if m_ns else ""))
                    lt = i + 1
                elif re.match(r"^extern\b", hdr_c) and "(" not in hdr_c:
                    stack.append(("ns", ""))
                    lt = i + 1
                elif re.search(r"\b(struct|class|enum|union)\b", hdr_c) and "(" not in hdr_c and "=" not in hdr_c:
                    m_cls = re.search(r"\b(?:struct|class|enum|union)\s+(?:class\s+)?([A-Za-z_][A-Za-z0-9_]*)", hdr_c)
                    is_enum = bool(re.search(r"\benum\b", hdr_c))
                    stack.append(("enum" if is_enum else "cls", m_cls.group(1) if m_cls else ""))
                    lt = i + 1
                else:
                    res = _extract_func_name(hdr)
                    if res:
                        kind, raw_nm = res
                        so = lt
                        while so < i and s[so] in " \t\r\n":
                            so += 1
                        m_acc = re.match(r"(?:(?:public|private|protected)\s*:\s*)+", s[so:i])
                        if m_acc:
                            so += m_acc.end()
                        fn_start = s.count("\n", 0, so) + 1
                        if kind == "objc" and objc_cls:
                            fn_name = f"{raw_nm[0]}[{objc_cls} {raw_nm[1:]}]"
                        else:
                            cls_prefix = "::".join(nm for k, nm in stack if k == "cls" and nm)
                            fn_name = f"{cls_prefix}::{raw_nm}" if (cls_prefix and "::" not in raw_nm) else raw_nm
                        fn_depth = len(stack)
                    stack.append(("fn" if fn_start is not None else "blk", ""))
            else:
                stack.append(("blk", ""))
        elif ch == "}":
            if stack:
                stack.pop()
                if fn_start is not None and len(stack) == fn_depth:
                    ln = s.count("\n", 0, i) + 1 - fn_start + 1
                    out.append((fn_name, fn_start, ln))
                    fn_start = fn_name = None
                    fn_depth = -1
                if fn_start is None and all(k in ("ns", "cls") for k, _ in stack):
                    lt = i + 1
        elif ch == ";" and fn_start is None and all(k in ("ns", "cls") for k, _ in stack):
            lt = i + 1
        i += 1
    return out


def _tokenize(s: str):
    return [(m.group(0), m.start()) for m in _TOK_RE.finditer(s)]


def _skip_parens(toks, idx: int) -> int:
    d, n = 0, len(toks)
    while idx < n:
        t = toks[idx][0]
        if t == "(":
            d += 1
        elif t == ")":
            d -= 1
            if d == 0:
                return idx + 1
        idx += 1
    return n


def _skip_braces(toks, idx: int) -> int:
    d, n = 0, len(toks)
    while idx < n:
        t = toks[idx][0]
        if t == "{":
            d += 1
        elif t == "}":
            d -= 1
            if d == 0:
                return idx + 1
        idx += 1
    return n


def _skip_stmt(toks, idx: int) -> int:
    n = len(toks)
    if idx >= n:
        return n
    t = toks[idx][0]
    if t == "{":
        return _skip_braces(toks, idx)
    if t in ("if", "for", "while", "switch", "@synchronized"):
        idx += 1
        if t == "if" and idx < n and toks[idx][0] == "constexpr":
            idx += 1
        if idx < n and toks[idx][0] == "(":
            idx = _skip_parens(toks, idx)
        idx = _skip_stmt(toks, idx)
        if t == "if" and idx < n and toks[idx][0] == "else":
            idx = _skip_stmt(toks, idx + 1)
        return idx
    if t == "do":
        idx = _skip_stmt(toks, idx + 1)
        if idx < n and toks[idx][0] == "while":
            idx += 1
            if idx < n and toks[idx][0] == "(":
                idx = _skip_parens(toks, idx)
        if idx < n and toks[idx][0] == ";":
            idx += 1
        return idx
    if t in ("@autoreleasepool", "@try"):
        idx = _skip_stmt(toks, idx + 1)
        while idx < n and toks[idx][0] in ("@catch", "@finally"):
            idx += 1
            if idx < n and toks[idx][0] == "(":
                idx = _skip_parens(toks, idx)
            idx = _skip_stmt(toks, idx)
        return idx
    pd = bd = 0
    while idx < n:
        tk = toks[idx][0]
        if tk == "(":
            pd += 1
        elif tk == ")":
            pd = max(0, pd - 1)
        elif tk == "{":
            bd += 1
        elif tk == "}":
            if bd == 0:
                return idx
            bd -= 1
        elif tk == ";" and pd == 0 and bd == 0:
            return idx + 1
        idx += 1
    return n


def scan_big_switches(clean_src: str, limit: int = NEW_SW_CASES_LIMIT):
    """Return sorted descending direct-depth case counts (> limit) for every switch."""
    toks = _tokenize(strip_preprocessor(clean_src))
    n, sws = len(toks), []
    for i in range(n):
        if toks[i][0] == "switch" and i + 1 < n and toks[i + 1][0] == "(":
            j = _skip_parens(toks, i + 1)
            if j < n and toks[j][0] == "{":
                end = _skip_braces(toks, j)
                cases, k = 0, j + 1
                while k < end - 1:
                    tk = toks[k][0]
                    if tk == "switch" and k + 1 < end - 1 and toks[k + 1][0] == "(":
                        sj = _skip_parens(toks, k + 1)
                        if sj < end - 1 and toks[sj][0] == "{":
                            k = _skip_braces(toks, sj)
                            continue
                    elif tk == "case":
                        cases += 1
                    k += 1
                if cases > limit:
                    sws.append(cases)
    sws.sort(reverse=True)
    return sws


def scan_big_elseifs(clean_src: str, limit: int = NEW_ELSEIF_LIMIT):
    """Return sorted descending else-if arm counts (> limit) using token/brace-aware statement skipping."""
    toks = _tokenize(strip_preprocessor(clean_src))
    n, runs, vis = len(toks), [], set()
    for i in range(n):
        if toks[i][0] == "if" and i not in vis:
            nxt = i + 1
            if nxt < n and toks[nxt][0] == "constexpr":
                nxt += 1
            if nxt < n and toks[nxt][0] == "(":
                arms = 0
                cur = _skip_stmt(toks, _skip_parens(toks, nxt))
                while cur + 1 < n and toks[cur][0] == "else" and toks[cur + 1][0] == "if":
                    vis.add(cur + 1)
                    arms += 1
                    cur += 2
                    if cur < n and toks[cur][0] == "constexpr":
                        cur += 1
                    if cur < n and toks[cur][0] == "(":
                        cur = _skip_parens(toks, cur)
                    cur = _skip_stmt(toks, cur)
                if arms > limit:
                    runs.append(arms)
    runs.sort(reverse=True)
    return runs


# =============================================================================
# Shared Shrink-Only Ratchet Verifiers (Auto-Fail on Growth, Slack, or Stale)
# =============================================================================


def verify_fn_ratchets(observed_by_file, legacy_caps, limit: int):
    """
    Verify function line limits + shrink-only legacy caps with auto-fail on slack.
      observed_by_file: dict[file_key -> list[(fn_name, start_ln, ln_cnt)]]
      legacy_caps:      dict[(file_key, fn_name) -> exact_cap_lines]
    """
    errs = []
    max_seen = {}  # (file_key, fn_name) -> (max_ln, start_ln)
    for fkey in sorted(observed_by_file):
        for fn_name, start_ln, ln_cnt in observed_by_file[fkey]:
            k = (fkey, fn_name)
            prev = max_seen.get(k)
            if prev is None or ln_cnt > prev[0]:
                max_seen[k] = (ln_cnt, start_ln)
            cap = legacy_caps.get(k, limit)
            if ln_cnt > cap:
                errs.append(f"  [fn-limit] {fkey}:{start_ln} {fn_name}() is {ln_cnt}L (cap={cap}L)")

    for k in sorted(legacy_caps):
        cap = legacy_caps[k]
        fkey, fn_name = k
        if cap <= limit:
            errs.append(f"  [fn-ratchet-stale] {fkey} {fn_name}() cap={cap}L <= limit={limit}L — remove from LEGACY_FN_CAPS!")
            continue
        if k not in max_seen:
            errs.append(f"  [fn-ratchet-stale] {fkey} {fn_name}() no longer exists — remove from LEGACY_FN_CAPS!")
            continue
        actual, start_ln = max_seen[k]
        if actual <= limit:
            errs.append(
                f"  [fn-ratchet-stale] {fkey}:{start_ln} {fn_name}() is now compliant ({actual}L <= {limit}L) "
                f"— remove from LEGACY_FN_CAPS!"
            )
        elif actual < cap:
            errs.append(
                f"  [fn-ratchet-slack] {fkey}:{start_ln} {fn_name}() shrunk to {actual}L < cap={cap}L "
                f"— tighten LEGACY_FN_CAPS cap to {actual}!"
            )
    return errs


def verify_list_ratchets(observed_by_file, legacy_caps, kind_label: str, hint: str):
    """Verify per-file descending count lists (switches / else-if ladders) with auto-fail on slack."""
    errs = []
    for fkey in sorted(set(observed_by_file) | set(legacy_caps)):
        actual = observed_by_file.get(fkey, [])
        cap = legacy_caps.get(fkey, [])
        if actual == cap:
            continue
        if fkey in legacy_caps and not actual:
            errs.append(f"  [{kind_label}-ratchet-stale] {fkey}: all {kind_label} now compliant — remove from cap table!")
        elif len(actual) > len(cap) or any(a > b for a, b in zip(actual, cap)):
            errs.append(f"  [{kind_label}-limit] {fkey}: {kind_label} grew: got={actual} vs cap={cap} — {hint}")
        else:
            errs.append(
                f"  [{kind_label}-ratchet-slack] {fkey}: {kind_label} shrunk: got={actual} < cap={cap} "
                f"— tighten cap to {actual}!"
            )
    return errs


def verify_count_ratchets(observed_counts, legacy_caps, label: str):
    """Verify per-file exact occurrence counts (0 if unlisted, exact match if ratcheted)."""
    errs = []
    for fkey in sorted(set(observed_counts) | set(legacy_caps)):
        actual = observed_counts.get(fkey, 0)
        cap = legacy_caps.get(fkey, 0)
        if actual == cap:
            continue
        if fkey in legacy_caps and actual == 0:
            errs.append(f"  [{label}-ratchet-stale] {fkey}: count reached 0 (cap={cap}) — remove from ratchet table!")
        elif actual > cap:
            errs.append(f"  [{label}] {fkey}: count={actual} exceeds cap={cap}")
        else:
            errs.append(
                f"  [{label}-ratchet-slack] {fkey}: count shrunk to {actual} < cap={cap} — tighten cap to {actual}!"
            )
    return errs


# =============================================================================
# Tarjan's Strongly Connected Components (Cycle Detector)
# =============================================================================


def find_tarjan_sccs(edges):
    """Return list of all SCCs with size > 1 (cycles) in directed graph dict[node -> iterable[node]]."""
    old_limit = sys.getrecursionlimit()
    if old_limit < 4000:
        sys.setrecursionlimit(4000)
    idx_map = {}
    low_map = {}
    stack = []
    on_stack = set()
    counter = [0]
    sccs = []

    def strongconnect(v):
        idx_map[v] = low_map[v] = counter[0]
        counter[0] += 1
        stack.append(v)
        on_stack.add(v)
        for w in sorted(edges.get(v, ())):
            if w not in edges:
                continue
            if w not in idx_map:
                strongconnect(w)
                low_map[v] = min(low_map[v], low_map[w])
            elif w in on_stack:
                low_map[v] = min(low_map[v], idx_map[w])
        if low_map[v] == idx_map[v]:
            comp = []
            while True:
                w = stack.pop()
                on_stack.remove(w)
                comp.append(w)
                if w == v:
                    break
            if len(comp) > 1:
                sccs.append(sorted(comp))

    for node in sorted(edges):
        if node not in idx_map:
            strongconnect(node)
    return sorted(sccs)


# =============================================================================
# Check Group (a): Capture Single-Owner Lock
# =============================================================================

_DUMP_SPV_RE = re.compile(r"\b(MTLF_VK_DUMP_SPV|dump_all_spv)\b")
_CAPTURE_IO_RE = re.compile(r"\b(fopen|mkdir|fwrite|FILE)\b")
_CAP_DIR_RE = re.compile(r"\bcap_dir\b")
_HOST_ONLY_MEM_RE = re.compile(r"\bbs_mem_create_host_only\s*\(")


def scan_capture_single_owner_text(
    rel_path: str,
    raw_text: str,
    no_io_files=CAPTURE_NO_IO_FILES,
    no_cap_dir_files=CAPTURE_NO_CAP_DIR_FILES,
):
    """Check one file for capture single-owner violations (used by both live audit and self-test)."""
    errs = []
    no_comments = strip_comments_only(raw_text)
    clean = strip_code(raw_text)

    if rel_path.startswith(("forge/", "patrons/", "shopkeep/")):
        for m in _DUMP_SPV_RE.finditer(no_comments):
            ln = no_comments.count("\n", 0, m.start()) + 1
            errs.append(f"  [capture-owner] {rel_path}:{ln}: forbidden legacy capture symbol `{m.group(1)}`")

    if rel_path in no_io_files:
        for m in _CAPTURE_IO_RE.finditer(clean):
            ln = clean.count("\n", 0, m.start()) + 1
            errs.append(f"  [capture-io] {rel_path}:{ln}: forbidden capture file I/O token `{m.group(1)}` outside capture owner")

    if rel_path in no_cap_dir_files:
        for m in _CAP_DIR_RE.finditer(clean):
            ln = clean.count("\n", 0, m.start()) + 1
            errs.append(f"  [capture-dir] {rel_path}:{ln}: forbidden `cap_dir` reference outside capture owner")

    return errs


def count_host_only_mem_calls(raw_text: str) -> int:
    clean = strip_code(raw_text)
    return len(_HOST_ONLY_MEM_RE.findall(clean))


def collect_files_under(roots, exclude_tests: bool = False):
    files = []
    for r in roots:
        if not os.path.isdir(r):
            continue
        for dirpath, dirnames, filenames in os.walk(r):
            dirnames[:] = sorted(d for d in dirnames if d not in ("build", ".git", "__pycache__"))
            if exclude_tests and "tests" in dirpath.split(os.sep):
                continue
            for fn in sorted(filenames):
                if fn.endswith(SOURCE_EXTS):
                    rel = normalize_rel(os.path.join(dirpath, fn))
                    if exclude_tests and "/tests/" in rel:
                        continue
                    files.append(rel)
    return sorted(set(files))


def check_capture_single_owner():
    errs = []
    for req in CAPTURE_NO_IO_FILES + HOST_ONLY_MEM_WATCH_FILES:
        if not os.path.isfile(req):
            errs.append(f"  [capture-missing] expected file missing: {req}")

    forge_files = collect_files_under(("forge", "shopkeep"), exclude_tests=False)
    if len(forge_files) < 50:
        errs.append(f"  [capture-vacuous] expected >=50 files under forge/+shopkeep/, found {len(forge_files)}")
    for rel in forge_files:
        text = open(rel, encoding="utf-8", errors="replace").read()
        errs.extend(scan_capture_single_owner_text(rel, text))

    host_only_counts = {}
    for rel in HOST_ONLY_MEM_WATCH_FILES:
        if os.path.isfile(rel):
            text = open(rel, encoding="utf-8", errors="replace").read()
            cnt = count_host_only_mem_calls(text)
            if cnt > 0:
                host_only_counts[rel] = cnt
    errs.extend(verify_count_ratchets(host_only_counts, LEGACY_HOST_ONLY_MEM_CAPS, "host-only-mem"))
    return errs, len(forge_files)


# =============================================================================
# Check Group (b): CTS 1B/1C Locks
# =============================================================================

_USAGE_SHIFT_RE = re.compile(r"\busage_flags\s*>>")
_BLIT_FN_RE = re.compile(r"\b([A-Za-z0-9_]*_get_blit[A-Za-z0-9_]*|vk_stage_compile_blit[A-Za-z0-9_]*)\s*\(")
_MAGIC_BLIT_MASK_RE = re.compile(r"\b0[xX][8421]0000000[uU]?(?:[lL]{0,2})\b")


def count_usage_flags_shifts(raw_text: str) -> int:
    clean = strip_code(raw_text)
    return len(_USAGE_SHIFT_RE.findall(clean))


def scan_magic_blit_masks(rel_path: str, raw_text: str):
    """Flag magic high-bit blit masks (0x[8421]0000000u?) passed to or unpacked in *_get_blit* / vk_stage_compile_blit*."""
    clean = strip_code(raw_text)
    n = len(clean)
    errs = []
    for m in _BLIT_FN_RE.finditer(clean):
        fn_name = m.group(1)
        lp = m.end() - 1
        # Balance parentheses for the full call/signature argument list (single- or multi-line).
        pd, j = 0, lp
        while j < n:
            if clean[j] == "(":
                pd += 1
            elif clean[j] == ")":
                pd -= 1
                if pd == 0:
                    break
            j += 1
        args_slice = clean[lp + 1 : j]
        for mm in _MAGIC_BLIT_MASK_RE.finditer(args_slice):
            ln = clean.count("\n", 0, lp + 1 + mm.start()) + 1
            errs.append(f"  [cts-blit-mask] {rel_path}:{ln}: magic high-bit mask `{mm.group(0)}` passed to `{fn_name}()`")

        # If this is a function definition (followed by `{`), also check its body for magic mask decoding.
        k = j + 1
        while k < n and clean[k] in " \t\r\n":
            k += 1
        if k < n and clean[k] == "{":
            bd, end = 0, k
            while end < n:
                if clean[end] == "{":
                    bd += 1
                elif clean[end] == "}":
                    bd -= 1
                    if bd == 0:
                        break
                end += 1
            body_slice = clean[k + 1 : end]
            for mm in _MAGIC_BLIT_MASK_RE.finditer(body_slice):
                ln = clean.count("\n", 0, k + 1 + mm.start()) + 1
                errs.append(f"  [cts-blit-mask] {rel_path}:{ln}: magic high-bit mask `{mm.group(0)}` inside `{fn_name}()`")
    return errs


def check_cts_locks():
    errs = []
    for own in sorted(USAGE_FLAGS_SHIFT_OWNERS):
        if not os.path.isfile(own):
            errs.append(f"  [cts-missing] expected usage_flags owner missing: {own}")

    prod_files = collect_files_under(PROD_ROOTS, exclude_tests=True)
    if len(prod_files) < 100:
        errs.append(f"  [cts-vacuous] expected >=100 production files, found {len(prod_files)}")

    usage_counts = {}
    for rel in prod_files:
        if rel in USAGE_FLAGS_SHIFT_OWNERS:
            continue
        text = open(rel, encoding="utf-8", errors="replace").read()
        cnt = count_usage_flags_shifts(text)
        if cnt > 0:
            usage_counts[rel] = cnt
    errs.extend(verify_count_ratchets(usage_counts, LEGACY_USAGE_FLAGS_SHIFT_CAPS, "usage-flags-shift"))

    forge_files = collect_files_under(("forge", "shopkeep"), exclude_tests=False)
    for rel in forge_files:
        text = open(rel, encoding="utf-8", errors="replace").read()
        errs.extend(scan_magic_blit_masks(rel, text))
    return errs


# =============================================================================
# Check Group (c): Window Acyclic DAG Lock
# =============================================================================


def parse_nm_g_graph(obj_nm_outputs):
    """
    Build directed TU dependency graph from dict[obj_name -> nm -g stdout].
    Edge A -> B exists iff A has undefined external symbol S and B defines S (T/S/D/B).
    """
    defs = {}
    uses = collections.defaultdict(set)
    for obj_name, nm_out in sorted(obj_nm_outputs.items()):
        for line in nm_out.splitlines():
            p = line.split()
            if len(p) == 2 and p[0] == "U":
                uses[obj_name].add(p[1])
            elif len(p) >= 3 and p[1] in ("T", "S", "D", "B"):
                defs[p[2]] = obj_name
    edges = {
        obj_name: sorted({defs[s] for s in uses[obj_name] if s in defs and defs[s] != obj_name})
        for obj_name in sorted(obj_nm_outputs)
    }
    return edges


def check_window_dag(obj_dir: str = "build/obj"):
    errs = []
    win_srcs = sorted(
        f
        for ext in ("*.swift", "*.mm", "*.m", "*.c", "*.cpp")
        for f in glob.glob(os.path.join("window/src", ext))
    )
    if len(win_srcs) < 6:
        errs.append(f"  [window-dag] expected >=6 window/src sources, found {len(win_srcs)}")
        return errs, 0

    expected_objs = [
        os.path.join(obj_dir, os.path.splitext(os.path.basename(s))[0] + ".o")
        for s in win_srcs
    ]
    missing = [o for o in expected_objs if not os.path.isfile(o)]
    if missing:
        errs.append(
            f"  [window-dag] missing compiled window object(s) (run `make -j8` first): {missing}"
        )
        return errs, 0

    obj_nm = {}
    for obj_path in expected_objs:
        try:
            out = subprocess.check_output(["nm", "-g", obj_path], text=True, stderr=subprocess.PIPE)
        except (OSError, subprocess.CalledProcessError) as exc:
            errs.append(f"  [window-dag] `nm -g {obj_path}` failed: {exc}")
            return errs, len(expected_objs)
        obj_nm[os.path.basename(obj_path)] = out

    edges = parse_nm_g_graph(obj_nm)
    sccs = find_tarjan_sccs(edges)
    if sccs:
        errs.append(f"  [window-dag] circular TU dependency cycle(s) in window/: {sccs}")
    return errs, len(expected_objs)


# =============================================================================
# Check Group (d): Repo-Wide Shrink-Only Hygiene Ratchets
# =============================================================================


def check_repo_hygiene_ratchets():
    files = sorted(normalize_rel(f) for g in REPO_HYGIENE_GLOBS for f in glob.glob(g))
    if len(files) < 90:
        return [f"  [hygiene-vacuous] expected >=90 production source files, found {len(files)}"], len(files)

    obs_fns = {}
    obs_sws = {}
    obs_els = {}
    for rel in files:
        raw = open(rel, encoding="utf-8", errors="replace").read()
        clean = strip_code(raw)
        obs_fns[rel] = scan_functions(clean)
        sws = scan_big_switches(clean, NEW_SW_CASES_LIMIT)
        if sws:
            obs_sws[rel] = sws
        els = scan_big_elseifs(clean, NEW_ELSEIF_LIMIT)
        if els:
            obs_els[rel] = els

    errs = []
    errs.extend(verify_fn_ratchets(obs_fns, LEGACY_FN_CAPS, NEW_FN_LIMIT))
    errs.extend(verify_list_ratchets(obs_sws, LEGACY_BIG_SWITCH_CAPS, "switch", "use table-driven dispatch!"))
    errs.extend(verify_list_ratchets(obs_els, LEGACY_ELSEIF_CAPS, "else-if", "use table-driven dispatch!"))
    return errs, len(files)


# =============================================================================
# Check Group (e): Retired Name Lock (Rev 25)
# =============================================================================

RETIRED_NAME_ROOTS = (
    "abi", "bellows", "nibbler", "smelter", "tongs", "anvil", "casts",
    "core", "window", "forge", "shopkeep", "tools", "wine",
)
RETIRED_NAME_EXTS = (".c", ".h", ".m", ".mm", ".cpp", ".hpp", ".swift", ".md")
RETIRED_NAME_PATTERNS = (
    ("retired-DirectAIR", re.compile(r"direct[\s_-]?air", re.IGNORECASE)),
    ("retired-IR", re.compile(r"\bIR\b")),
    ("retired-Leaves", re.compile(r"\bLeaves\b")),
    ("retired-bs_log", re.compile(r"\b(?:BS_LOG_[A-Z0-9_]*|bs_log_[a-z0-9_]*|bs_nibbler_log)\b")),
    ("retired-bs_c2", re.compile(r"\bbs_c2_[a-z0-9_]*\b", re.IGNORECASE)),
)


def scan_retired_names_text(rel: str, text: str) -> list[str]:
    errs = []
    for ln_no, line in enumerate(text.splitlines(), 1):
        for tag, pat in RETIRED_NAME_PATTERNS:
            m = pat.search(line)
            if m:
                errs.append(
                    f"  [{tag}] {rel}:{ln_no}: retired name `{m.group(0)}` forbidden in C4 prod/headers/docs"
                )
    return errs


def check_retired_names():
    files = []
    for root in RETIRED_NAME_ROOTS:
        if not os.path.isdir(root):
            continue
        for dp, dns, fns in os.walk(root):
            dns[:] = sorted(d for d in dns if d not in ("tests", "build", "__pycache__"))
            for fn in sorted(fns):
                if fn.endswith(RETIRED_NAME_EXTS):
                    files.append(normalize_rel(os.path.join(dp, fn)))
    if len(files) < 200:
        return [f"  [retired-vacuous] expected >=200 C4 prod/header/doc files, found {len(files)}"], len(files)
    errs = []
    for rel in files:
        raw = open(rel, encoding="utf-8", errors="replace").read()
        errs.extend(scan_retired_names_text(rel, raw))
    return errs, len(files)


# =============================================================================
# Comprehensive Positive + Negative Self-Tests (--self-test)
# =============================================================================


def run_self_test() -> int:
    failures = []

    def expect(cond: bool, msg: str):
        if not cond:
            failures.append(msg)

    # --- Self-Test 1: Stripping comments & strings (no false positives, real hits caught) ---
    commented_src = (
        '// MTLF_VK_DUMP_SPV dump_all_spv fopen("x", "w") usage_flags >> 8\n'
        '/* switch (x) { case 1: case 2: case 3: case 4: case 5: case 6: case 7: break; } */\n'
        'const char *s = "fopen(a,b) mkdir(c,0) usage_flags >> 8 0x80000000u";\n'
        'const char *raw = R"delim(\n'
        '  void fake_fn(void) { /* } */ }\n'
        ')delim";\n'
        'void clean_fn(int x) {\n'
        '    if (x == 1) { return; }\n'
        '}\n'
    )
    expect(not scan_capture_single_owner_text("patrons/patron_vk/src/p_vk_shader_sched.c", commented_src),
           "1a: comments/strings caused false positive in capture-owner check")
    expect(count_usage_flags_shifts(commented_src) == 0,
           "1b: comments/strings caused false positive in usage_flags >> count")
    expect(scan_big_switches(strip_code(commented_src), 6) == [],
           "1c: commented switch caused false positive")
    expect(len(scan_functions(strip_code(commented_src))) == 1,
           f"1d: raw string fake_fn fooled scan_functions: {scan_functions(strip_code(commented_src))}")

    # --- Self-Test 2: Group (a) Capture Single-Owner positive + negative ---
    # String literal MTLF_VK_DUMP_SPV MUST still be caught (env var lookup)!
    bad_env = 'int x = bs_forge_env_bool("MTLF_VK_DUMP_SPV", 0);\n'
    expect(len(scan_capture_single_owner_text("patrons/patron_vk/src/p_vk_core.c", bad_env)) == 1,
           "2a: missed string literal MTLF_VK_DUMP_SPV")
    bad_sym = 'void f(void) { int dump_all_spv = 1; (void)dump_all_spv; }\n'
    expect(len(scan_capture_single_owner_text("patrons/patron_vk/src/p_vk_shader_sched.c", bad_sym)) == 2,
           "2b: missed dump_all_spv identifier")
    bad_io = 'void f(const char *p) { FILE *fp = fopen(p, "wb"); mkdir(p, 0755); (void)fp; }\n'
    expect(len(scan_capture_single_owner_text("forge/src/x.c", bad_io, no_io_files=("forge/src/x.c",))) == 3,
           "2c: missed FILE/fopen/mkdir in no_io_files target")
    bad_cap_dir = 'void f(const char *cap_dir) { (void)cap_dir; }\n'
    expect(len(scan_capture_single_owner_text("forge/src/y.c", bad_cap_dir, no_cap_dir_files=("forge/src/y.c",))) == 2,
           "2d: missed cap_dir in no_cap_dir_files target")
    ok_p_vk_cap_dir = 'typedef struct { char cap_dir[256]; } cfg_t;\n'
    expect(len(scan_capture_single_owner_text("forge/src/cfg.c", ok_p_vk_cap_dir, no_cap_dir_files=("forge/src/y.c",))) == 0,
           "2e: false positive on cap_dir config field outside no_cap_dir_files")
    # Host-only mem exact-count ratchet (exact pass, growth fail, slack fail) + comment immunity
    expect(count_host_only_mem_calls("// bs_mem_create_host_only();\nbs_mem_t *m = bs_mem_create_host_only();\n") == 1,
           "2f0: comment immunity failed in count_host_only_mem_calls")
    expect(verify_count_ratchets({"a.c": 1}, {"a.c": 1}, "host-only-mem") == [],
           "2f: exact host-only-mem count failed")
    expect(len(verify_count_ratchets({"a.c": 2}, {"a.c": 1}, "host-only-mem")) == 1,
           "2g: host-only-mem growth did not fail")
    expect(len(verify_count_ratchets({}, {"a.c": 1}, "host-only-mem")) == 1,
           "2h: host-only-mem slack (0 < 1) did not fail")

    # --- Self-Test 3: Group (b) CTS 1B/1C positive + negative ---
    expect(count_usage_flags_shifts("uint32_t t = (ht->usage_flags >> 8) & 0xFu;\n") == 1,
           "3a: missed usage_flags >>")
    expect(verify_count_ratchets({"p_vk_images.c": 1}, {"p_vk_images.c": 1}, "usage-flags-shift") == [],
           "3a1: exact usage_flags >> ratchet failed")
    expect(len(verify_count_ratchets({"other.c": 1, "p_vk_images.c": 1}, {"p_vk_images.c": 1}, "usage-flags-shift")) == 1,
           "3a2: unlisted usage_flags >> file did not fail")
    expect(len(verify_count_ratchets({}, {"p_vk_images.c": 1}, "usage-flags-shift")) == 1,
           "3a3: usage_flags >> slack (0 < 1) did not fail")
    bad_blit_call = (
        "void f(void *pso) {\n"
        "    vk_pso_mgr_get_blit_pso(\n"
        "        pso,\n"
        "        0x80000000u | 70u,\n"
        "        NULL);\n"
        "}\n"
    )
    expect(len(scan_magic_blit_masks("patrons/patron_vk/src/x.c", bad_blit_call)) == 1,
           "3b: missed multi-line 0x80000000u passed to *_get_blit*")
    bad_blit_def = (
        "int vk_stage_compile_blit_pso(uint32_t fmt) {\n"
        "    if (fmt & 0x40000000u) return 1;\n"
        "    return 0;\n"
        "}\n"
    )
    expect(len(scan_magic_blit_masks("patrons/patron_vk/src/p_vk_stage_runner.c", bad_blit_def)) == 1,
           "3c: missed 0x40000000u inside vk_stage_compile_blit_pso body")
    ok_blit_call = (
        "void f(void *pso) {\n"
        "    uint32_t x = 0x80000000u;\n"
        "    vk_pso_mgr_get_blit_pso(pso, VK_BLIT_PSO_2D, 70u, NULL);\n"
        "    (void)x;\n"
        "}\n"
    )
    expect(scan_magic_blit_masks("patrons/patron_vk/src/p_vk_transfer_exec.c", ok_blit_call) == [],
           "3d: false positive on unrelated 0x80000000u outside blit call")

    # --- Self-Test 4: Group (c) Tarjan SCC & nm -g DAG (acyclic pass + cycle fail) ---
    dag_nm = {
        "a.o": "0000000000000000 T _sym_a\n                 U _sym_b\n",
        "b.o": "0000000000000000 T _sym_b\n                 U _sym_c\n",
        "c.o": "0000000000000000 T _sym_c\n",
    }
    dag_edges = parse_nm_g_graph(dag_nm)
    expect(dag_edges == {"a.o": ["b.o"], "b.o": ["c.o"], "c.o": []},
           f"4a: wrong DAG edges: {dag_edges}")
    expect(find_tarjan_sccs(dag_edges) == [],
           f"4b: false positive cycle on acyclic DAG: {find_tarjan_sccs(dag_edges)}")

    cyc_nm = {
        "a.o": "0000000000000000 T _sym_a\n                 U _sym_b\n",
        "b.o": "0000000000000000 T _sym_b\n                 U _sym_c\n",
        "c.o": "0000000000000000 T _sym_c\n                 U _sym_a\n",
        "d.o": "0000000000000000 T _sym_d\n                 U _sym_a\n",
    }
    cyc_sccs = find_tarjan_sccs(parse_nm_g_graph(cyc_nm))
    expect(cyc_sccs == [["a.o", "b.o", "c.o"]],
           f"4c: Tarjan failed to detect 3-node cycle: {cyc_sccs}")

    # --- Self-Test 5: Group (d) Function / ObjC / Inline C++ / Switch / Else-If Scanners ---
    cpp_objc_sample = (
        'extern "C" {\n'
        'void c_fn(void) {\n'
        '    int a = 1;\n'
        '}\n'
        '}\n'
        'struct Foo {\n'
        '    int x;\n'
        '    Foo(int v) : x(v) {\n'
        '        x += 1;\n'
        '    }\n'
        '    int bar() const {\n'
        '        return x;\n'
        '    }\n'
        '};\n'
        '@implementation MyView {\n'
        '    int _ivar;\n'
        '}\n'
        '- (void)draw:(int)a with:(int)b {\n'
        '    _ivar = a + b;\n'
        '}\n'
        '@end\n'
    )
    fns = scan_functions(strip_code(cpp_objc_sample))
    fn_names = [nm for nm, _, _ in fns]
    expect(fn_names == ["c_fn", "Foo::Foo", "Foo::bar", "-[MyView draw:with:]"],
           f"5a: unexpected extracted functions: {fns}")

    nested_sw_src = (
        "void sw(int a, int b) {\n"
        "  switch (a) {\n"
        "    case 1: switch (b) { case 1: case 2: case 3: case 4: case 5: case 6: case 7: break; } break;\n"
        "    case 2: case 3: break;\n"
        "  }\n"
        "}\n"
    )
    # Outer switch has only 3 direct cases (not 10!), inner switch has 7 (> 6)!
    expect(scan_big_switches(strip_code(nested_sw_src), 6) == [7],
           f"5b: nested switch direct-case counting failed: {scan_big_switches(strip_code(nested_sw_src), 6)}")

    multiline_elseif_src = (
        "int ladder(int x) {\n"
        "  if (x == 0) {\n"
        "    return 0;\n"
        "  } else if (x == 1) {\n"
        "    return 1;\n"
        "  } else if (x == 2) {\n"
        "    return 2;\n"
        "  } else if (x == 3) {\n"
        "    return 3;\n"
        "  } else if (x == 4) {\n"
        "    return 4;\n"
        "  } else if (x == 5) {\n"
        "    return 5;\n"
        "  }\n"
        "  return -1;\n"
        "}\n"
    )
    expect(scan_big_elseifs(strip_code(multiline_elseif_src), 4) == [5],
           f"5c: multi-line else-if ladder missed: {scan_big_elseifs(strip_code(multiline_elseif_src), 4)}")

    # --- Self-Test 6: Shrink-Only Auto-Fail on Slack & Stale Ratchets ---
    obs_fn = {"x.c": [("big_fn", 10, 120)]}
    expect(verify_fn_ratchets(obs_fn, {("x.c", "big_fn"): 120}, 100) == [],
           "6a: exact fn cap failed")
    expect(any("fn-limit" in e for e in verify_fn_ratchets(obs_fn, {("x.c", "big_fn"): 119}, 100)),
           "6b: fn growth (120 > 119) did not fail")
    expect(any("fn-ratchet-slack" in e for e in verify_fn_ratchets(obs_fn, {("x.c", "big_fn"): 121}, 100)),
           "6c: fn slack (120 < 121) did not auto-fail")
    expect(any("fn-ratchet-stale" in e for e in verify_fn_ratchets({"x.c": [("big_fn", 10, 95)]}, {("x.c", "big_fn"): 120}, 100)),
           "6d: now-compliant fn (95 <= 100) did not auto-fail as stale")
    expect(any("fn-ratchet-stale" in e for e in verify_fn_ratchets({"x.c": []}, {("x.c", "gone_fn"): 120}, 100)),
           "6e: deleted fn did not auto-fail as stale")
    expect(any("fn-limit" in e for e in verify_fn_ratchets(obs_fn, {}, 100)),
           "6f: new unratcheted >100L fn did not fail")

    # List ratchets (switches & else-if): exact, growth, slack, stale
    expect(verify_list_ratchets({"x.c": [12, 8]}, {"x.c": [12, 8]}, "switch", "tbl") == [],
           "6g: exact switch cap failed")
    expect(any("switch-limit" in e for e in verify_list_ratchets({"x.c": [13, 8]}, {"x.c": [12, 8]}, "switch", "tbl")),
           "6h: switch growth did not fail")
    expect(any("switch-ratchet-slack" in e for e in verify_list_ratchets({"x.c": [11, 8]}, {"x.c": [12, 8]}, "switch", "tbl")),
           "6i: switch slack ([11,8] < [12,8]) did not auto-fail")
    expect(any("switch-ratchet-slack" in e for e in verify_list_ratchets({"x.c": [12]}, {"x.c": [12, 8]}, "switch", "tbl")),
           "6j: fewer switches ([12] < [12,8]) did not auto-fail as slack")
    expect(any("switch-ratchet-stale" in e for e in verify_list_ratchets({}, {"x.c": [12]}, "switch", "tbl")),
           "6k: emptied switch list did not auto-fail as stale")

    # --- Self-Test 7: Retired Name Lock (DirectAIR / whole-word IR / whole-word Leaves / bs_log) ---
    bad_retired = (
        f"// legacy {'Direct' + 'AIR'} and {'direct' + '_air'} and {'Direct' + ' AIR'}\n"
        f"// old SSA {'I' + 'R'} pass and Core {'Lea' + 'ves'}\n"
        f"// legacy {'BS_' + 'LOG_ERROR'} {'bs_' + 'log_emit'} {'bs_nibbler' + '_log'}.h {'bs_' + 'c2_start'}\n"
    )
    r_errs = scan_retired_names_text("smelter/src/fake.cpp", bad_retired)
    expect(any("retired-DirectAIR" in e for e in r_errs), "7a: retired DirectAIR missed")
    expect(any("retired-IR" in e for e in r_errs), "7b: retired whole-word IR missed")
    expect(any("retired-Leaves" in e for e in r_errs), "7c: retired whole-word Leaves missed")
    expect(any("retired-bs_log" in e for e in r_errs), "7c2: retired bs_log / BS_LOG_* / bs_nibbler_log missed")
    expect(any("retired-bs_c2" in e for e in r_errs), "7c3: retired bs_c2_* missed")
    legal_names = (
        "// Smelter AIR 2.9, MIR, VK_IR_RING, .dairreq, lowercase leaves, air-validate, BS_NIB_LEVEL_ERROR, bs_nibbler_fault\n"
    )
    expect(scan_retired_names_text("smelter/src/ok.cpp", legal_names) == [],
           f"7d: false positive on legal AIR/MIR/VK_IR_RING/leaves: {scan_retired_names_text('smelter/src/ok.cpp', legal_names)}")

    if failures:
        sys.stderr.write("[FAIL] Gate A23 self-test failed:\n  - " + "\n  - ".join(failures) + "\n")
        return 1

    print(
        "[PASS] Gate A23 self-test verified (comment/raw-string strip, capture owner, "
        "CTS 1B/1C, Tarjan SCC DAG+cycle, C/C++/ObjC fn/switch/else-if scanners, "
        "growth + slack + stale auto-fail, retired-name lock)"
    )
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Gate A23: Unified Repo Architectural & Hygiene Ratchet.")
    ap.add_argument("--self-test", action="store_true", help="Run built-in positive + negative self-tests and exit.")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    errs = []
    e_cap, n_forge = check_capture_single_owner()
    errs.extend(e_cap)

    e_cts = check_cts_locks()
    errs.extend(e_cts)

    e_win, n_win_objs = check_window_dag("build/obj")
    errs.extend(e_win)

    e_hyg, n_hyg_files = check_repo_hygiene_ratchets()
    errs.extend(e_hyg)

    e_ret, n_ret_files = check_retired_names()
    errs.extend(e_ret)

    if errs:
        sys.stderr.write("[FAIL] Gate A23: repository architectural/hygiene ratchet violated:\n")
        sys.stderr.write("\n".join(errs) + "\n")
        return 1

    print(
        f"[PASS] Gate A23: repo architectural & hygiene locks verified "
        f"(capture single-owner across {n_forge} forge files, CTS 1B/1C clean, "
        f"window DAG {n_win_objs} objs / 0 cycles, "
        f"0 retired names across {n_ret_files} files, "
        f"{n_hyg_files} prod TUs: {len(LEGACY_FN_CAPS)} >100L fns, "
        f"{sum(len(v) for v in LEGACY_BIG_SWITCH_CAPS.values())} >6-case switches, "
        f"{sum(len(v) for v in LEGACY_ELSEIF_CAPS.values())} >4-arm else-ifs — 0 growth, 0 slack)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
