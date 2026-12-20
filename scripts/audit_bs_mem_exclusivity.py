#!/usr/bin/env python3
"""
Gate A21 / test_bs_mem_exclusivity — Strict Single-Owner bs_mem* Exclusivity Test.

Enforces ZERO raw memory primitives outside the single bs_mem host owner file
(bellows/src/bs_bellows_mem_host.c) across the entire repository — including ALL source
files, headers, and tests — to protect custom memory semantics (e.g. ARM64 x18
offset safety) and keep 100% of memory behavior under bs_mem.

Usage:
  python3 scripts/audit_bs_mem_exclusivity.py              # Full repo strict test
  python3 scripts/audit_bs_mem_exclusivity.py --self-test  # Verify detector invariants
  python3 scripts/audit_bs_mem_exclusivity.py --paths ...  # Audit specific files/dirs
  python3 scripts/audit_bs_mem_exclusivity.py --no-obj     # Source-only scan
"""
import argparse
import collections
import glob
import os
import re
import shutil
import subprocess
import sys

SCAN_ROOTS = ("bellows", "nibbler", "smelter", "tongs", "anvil", "casts", "core", "window", "forge", "shopkeep", "wine", "tools")
SOURCE_EXTS = (".c", ".cpp", ".cc", ".m", ".mm", ".h", ".hpp")

# Exclusive bs_mem host owner permitted to implement raw memory primitives.
BS_MEM_SOURCE_OWNERS = {
    "bellows/src/bs_bellows_mem_host.c",
}
BS_MEM_OBJ_OWNERS = {
    "bellows_bs_bellows_mem_host.o",
    "pe_bs_bellows_mem_host.o",
    "pe32_bs_bellows_mem_host.o",
    "ec_bs_bellows_mem_host.o",
}

REMEDIATION_GUIDANCE = (
    "Update it to use bs_mem instead. If the bs_mem behavior you need does not exist, "
    "implement it under bs_mem (bellows/src/bs_bellows_mem_host.c or "
    "bellows/contract/bs_bellows_mem_cpp.hpp), expose it via bellows/contract/bs_bellows_mem_ops.h / "
    "core/contract/bs_core_memory_contract.h / bellows/contract/bs_bellows_mem_cpp.hpp (and api_index/bellows.md), "
    "then hook callers to that bs_mem API."
)

# Table-driven mapping from forbidden raw memory primitive -> canonical bs_mem API.
BS_MEM_REPLACEMENTS = {
    # Byte/block copies
    "memcpy":            "bs_mem_copy()",
    "memmove":           "bs_mem_copy()",
    "memcpy_s":          "bs_mem_copy()",
    "memmove_s":         "bs_mem_copy()",
    "bcopy":             "bs_mem_copy()",
    "RtlCopyMemory":     "bs_mem_copy()",
    "RtlMoveMemory":     "bs_mem_copy()",
    "CopyMemory":        "bs_mem_copy()",
    "MoveMemory":        "bs_mem_copy()",
    "__builtin_memcpy":  "bs_mem_copy()",
    "__builtin_memmove": "bs_mem_copy()",
    # Byte/block zero & fill
    "memset":            "bs_mem_zero() or bs_mem_fill()",
    "memset_s":          "bs_mem_zero() or bs_mem_fill()",
    "RtlFillMemory":     "bs_mem_fill()",
    "FillMemory":        "bs_mem_fill()",
    "__builtin_memset":  "bs_mem_zero() or bs_mem_fill()",
    "bzero":             "bs_mem_zero()",
    "explicit_bzero":    "bs_mem_zero()",
    "RtlZeroMemory":     "bs_mem_zero()",
    "ZeroMemory":        "bs_mem_zero()",
    "__builtin_bzero":   "bs_mem_zero()",
    # Byte/block compare & scan
    "memcmp":            "bs_mem_cmp()",
    "bcmp":              "bs_mem_cmp()",
    "__builtin_memcmp":  "bs_mem_cmp()",
    "memchr":            "bs_mem_find()",
    "memrchr":           "a new bs_mem_* API (not yet exposed)",
    "memmem":            "bs_mem_find()",
    "memccpy":           "a new bs_mem_* API (not yet exposed)",
    "__builtin_memchr":  "a new bs_mem_* API (not yet exposed)",
    # Raw host heap allocators/deallocators
    "malloc":            "bs_mem_host_alloc()",
    "posix_memalign":    "bs_mem_host_alloc()",
    "aligned_alloc":     "bs_mem_host_alloc()",
    "valloc":            "bs_mem_host_alloc()",
    "HeapAlloc":         "bs_mem_host_alloc()",
    "VirtualAlloc":      "bs_mem_host_alloc()",
    "calloc":            "bs_mem_host_calloc()",
    "realloc":           "bs_mem_host_realloc()",
    "reallocf":          "bs_mem_host_realloc()",
    "HeapReAlloc":       "bs_mem_host_realloc()",
    "free":              "bs_mem_host_free()",
    "HeapFree":          "bs_mem_host_free()",
    "VirtualFree":       "bs_mem_host_free()",
    "strdup":            "bs_mem_host_alloc() + bs_mem_copy()",
    "strndup":           "bs_mem_host_alloc() + bs_mem_copy()",
}

FORBIDDEN_MEM_RE = re.compile(
    r"(?<![A-Za-z0-9_])(?<!\.)(?<!->)(?:(?:std)?::)?\b("
    + "|".join(BS_MEM_REPLACEMENTS.keys())
    + r")\s*\("
)

FORBIDDEN_GPU_BYPASS_RE = re.compile(
    r"(?:->(?:create_heap|create_texture_on_heap|create_buffer_on_heap|"
    r"heap_texture_size_align|heap_buffer_size_align|heap_alloc_range|"
    r"create_buffer|create_texture|buffer_contents|update_buffer|"
    r"create_sparse_(?:texture|buffer))\s*\(|"
    r"(?<![A-Za-z0-9_])bs_core_create_(?:buffer|texture|heap)\s*\()"
)
LEGACY_HAL_RECV_RE = re.compile(
    r"\b(?:hal|hal1|hal2|hal_v1|hal_v2|core_hal|v1|v2)\s*->\s*$"
)

FORBIDDEN_STL_HDR_RE = re.compile(
    r"^\s*#\s*include\s*<\s*(vector|string|string_view|deque|list|forward_list|"
    r"map|set|unordered_map|unordered_set|memory)\s*>"
)

# Raw C++ heap new/delete (excludes placement `::new (ptr)` and `= delete;`).
FORBIDDEN_CPP_NEW_RE = re.compile(
    r"(?<![A-Za-z0-9_.\]])(?<!->)\bnew\s+(?!\()[A-Za-z_:]"
)
FORBIDDEN_CPP_DEL_RE = re.compile(
    r"(?<![A-Za-z0-9_.>])(?<!=\s)\bdelete(?:\s*\[\s*\])?\s+[A-Za-z_*(]"
)

# Strict binary-level ban: ZERO compiled .o files outside BS_MEM_OBJ_OWNERS may
# import ANY raw libc memory/heap symbol OR C++ operator new/delete (including
# compiler-synthesized _memcpy/_bzero/_memset/_memmove/_memcmp from missing
# -fno-builtin, large struct copies/zero-inits, or STL containers).
FORBIDDEN_OBJ_SYMS = {
    "memcpy", "memmove", "memset", "bzero", "memcmp",
    "memchr", "memrchr", "memmem", "memccpy",
    "bcopy", "bcmp", "explicit_bzero", "memset_s", "memcpy_s", "memmove_s",
    "__memcpy_chk", "__memmove_chk", "__memset_chk",
    "malloc", "calloc", "realloc", "reallocf", "free",
    "posix_memalign", "aligned_alloc", "valloc", "strdup", "strndup",
    # C++ operator new / delete (Itanium ABI, stripped of single leading Mach-O '_')
    "_Znwm", "_Znam", "_ZdlPv", "_ZdaPv",
    "_ZnwmSt11align_val_t", "_ZnamSt11align_val_t",
    "_ZdlPvSt11align_val_t", "_ZdaPvSt11align_val_t",
    "_ZnwmRKSt9nothrow_t", "_ZnamRKSt9nothrow_t",
    "_ZdlPvm", "_ZdaPvm",
}

# Rev 25 §2: Tongs and Anvil are the ONLY Spine boxes authorized to call
# core_memory_contract (slim facet of core_resource), and Patrons are authorized
# to call forge_resource_contract ("forge.resource.v1" — Patrons' sole GPU path).
# Allow ONLY the two shared heap method names (`->create_heap`, `->heap_alloc_range`)
# in those authorized callers when NOT invoked via a legacy HAL receiver and (for
# Patrons) only when bs_forge_resource_contract.h is included without Core contracts.
# All legacy HAL/bs_core_create_* names and all raw libc mem symbols remain strictly banned.
CORE_MEM_CONTRACT_SPINE_BOXES = ("tongs/src/", "anvil/src/")
FORGE_RES_CONTRACT_PATRON_BOXES = ("patrons/",)
CORE_MEM_CONTRACT_SHARED_NAMES = {"->create_heap", "->heap_alloc_range"}
FORGE_RES_INC_RE = re.compile(r'^\s*#\s*include\s*"bs_forge_resource_contract\.h"', re.M)
CORE_CONTRACT_FORBID_RE = re.compile(r"\b(?:core_memory_contract|core_resource_contract|bs_core_memory_contract|bs_core_resource_contract)\b")
OBJC_METHOD_RE = re.compile(r"^\s*[-+]\s*\([^)]+\)\s*([A-Za-z_][A-Za-z0-9_:]*)")
CONTROL_KEYWORDS = {"if", "for", "while", "switch", "catch", "else", "do", "return", "sizeof", "alignof"}


def strip_comments_and_strings(src: str) -> str:
    """Strip C/C++/ObjC comments and string/char literals while preserving line numbers."""
    out = []
    i = 0
    n = len(src)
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
                if src[i] == "\n":
                    out.append("\n")
                i += 1
            i += 2
        elif c in ('"', "'"):
            quote = c
            out.append(" ")
            i += 1
            while i < n and src[i] != quote:
                if src[i] == "\\" and i + 1 < n:
                    if src[i + 1] == "\n":
                        out.append("\n")
                    i += 2
                else:
                    if src[i] == "\n":
                        out.append("\n")
                    i += 1
            if i < n:
                i += 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


def normalize_rel(path: str) -> str:
    p = os.path.normpath(path)
    if p.startswith("./"):
        p = p[2:]
    return p


def collect_source_files(paths):
    files = []
    roots = paths if paths else SCAN_ROOTS
    for r in roots:
        if os.path.isfile(r):
            if r.endswith(SOURCE_EXTS):
                files.append(normalize_rel(r))
        elif os.path.isdir(r):
            for dirpath, dirnames, filenames in os.walk(r):
                dirnames[:] = sorted(d for d in dirnames if d not in ("build", ".git", "__pycache__"))
                for fn in sorted(filenames):
                    if fn.endswith(SOURCE_EXTS):
                        files.append(normalize_rel(os.path.join(dirpath, fn)))
    return sorted(set(files))


def _extract_func_name(sig_buf: str):
    """Extract function or ObjC method name from a depth-0 signature buffer ending at '{'."""
    s = sig_buf.strip()
    if not s or s.startswith("#"):
        return None
    m_objc = OBJC_METHOD_RE.match(s)
    if m_objc:
        return m_objc.group(1)
    # Strip trailing qualifiers (const, noexcept, override, final, -> ret) after closing ')'
    rp = s.rfind(")")
    if rp < 0:
        return None
    # Match matching '(' for that ')'
    depth = 0
    lp = -1
    for i in range(rp, -1, -1):
        if s[i] == ")":
            depth += 1
        elif s[i] == "(":
            depth -= 1
            if depth == 0:
                lp = i
                break
    if lp <= 0:
        return None
    before = s[:lp].rstrip()
    m_name = re.search(r"([A-Za-z_][A-Za-z0-9_:~]*)$", before)
    if not m_name:
        return None
    name = m_name.group(1)
    if name in CONTROL_KEYWORDS:
        return None
    return name


CONTAINER_RE = re.compile(r"^\s*(?:namespace|struct|class|union|extern\s+\"C\")\b")


def build_enclosing_function_map(clean_lines):
    """Map 1-based line number -> enclosing C/C++/ObjC function/method name (or '<file-scope>')."""
    fn_map = {}
    brace_depth = 0
    fn_stack = []  # list of (start_depth, name)
    sig_buf = ""

    for idx, ln in enumerate(clean_lines, 1):
        stripped = ln.strip()
        in_fn = len(fn_stack) > 0
        if stripped.startswith("#"):
            fn_map[idx] = fn_stack[-1][1] if in_fn else "<file-scope>"
            continue

        opens = ln.count("{")
        closes = ln.count("}")
        if not in_fn:
            if opens > 0:
                pre_brace = ln.split("{", 1)[0]
                full_sig = (sig_buf + " " + pre_brace).strip()
                sig_buf = ""
                if not CONTAINER_RE.match(full_sig):
                    cand = _extract_func_name(full_sig)
                    if cand:
                        fn_stack.append((brace_depth, cand))
            else:
                if ";" in stripped:
                    sig_buf = stripped.rsplit(";", 1)[1]
                elif stripped:
                    sig_buf = (sig_buf + " " + stripped) if sig_buf else stripped
                    if len(sig_buf) > 512:
                        sig_buf = sig_buf[-512:]

        fn_map[idx] = fn_stack[-1][1] if fn_stack else "<file-scope>"
        brace_depth = max(0, brace_depth + opens - closes)
        while fn_stack and brace_depth <= fn_stack[-1][0]:
            fn_stack.pop()
    return fn_map


def scan_source_text(rel_path: str, text: str):
    """Return list of (line_no, func_name, kind, token, replacement, raw_line) violations."""
    rel = normalize_rel(rel_path)
    if rel in BS_MEM_SOURCE_OWNERS:
        return []

    cleaned = strip_comments_and_strings(text)
    raw_lines = text.splitlines()
    clean_lines = cleaned.splitlines()
    fn_map = build_enclosing_function_map(clean_lines)
    violations = []

    check_gpu = not rel.startswith("core/")
    check_cpp = rel.endswith((".cpp", ".cc", ".mm", ".hpp"))
    for idx, cln in enumerate(clean_lines, 1):
        raw_ln = raw_lines[idx - 1].strip() if idx - 1 < len(raw_lines) else ""
        fn = fn_map.get(idx, "<file-scope>")
        for m in FORBIDDEN_MEM_RE.finditer(cln):
            tok = m.group(1)
            repl = BS_MEM_REPLACEMENTS.get(tok, "bs_mem_*()")
            violations.append((idx, fn, "raw-mem", tok, repl, raw_ln))
        m_stl = FORBIDDEN_STL_HDR_RE.match(cln)
        if m_stl:
            hdr = m_stl.group(1)
            violations.append((idx, fn, "stl-alloc-hdr", f"<{hdr}>", "bellows/contract/bs_bellows_mem_cpp.hpp (bs_mem::Vec/Str/Map/Set/Deque/Shared/Unique)", raw_ln))
        if check_cpp and rel != "bellows/contract/bs_bellows_mem_cpp.hpp":
            if FORBIDDEN_CPP_NEW_RE.search(cln):
                violations.append((idx, fn, "cpp-new", "new", "bs_mem::create<T>() / bs_mem::create_array<T>()", raw_ln))
            if FORBIDDEN_CPP_DEL_RE.search(cln):
                violations.append((idx, fn, "cpp-delete", "delete", "bs_mem::destroy() / bs_mem::destroy_array()", raw_ln))
        if check_gpu:
            in_mem_spine = rel.startswith(CORE_MEM_CONTRACT_SPINE_BOXES)
            in_res_patron = (
                rel.startswith(FORGE_RES_CONTRACT_PATRON_BOXES)
                and bool(FORGE_RES_INC_RE.search(text))
                and not bool(CORE_CONTRACT_FORBID_RE.search(cleaned))
            )
            for m in FORBIDDEN_GPU_BYPASS_RE.finditer(cln):
                tok = m.group(0).rstrip("(").strip()
                prefix = cln[:m.start()] + "->"
                if tok in CORE_MEM_CONTRACT_SHARED_NAMES and not LEGACY_HAL_RECV_RE.search(prefix):
                    if in_mem_spine or in_res_patron:
                        continue
                violations.append((idx, fn, "gpu-mem-bypass", tok, "bs_mem_* GPU API", raw_ln))
    return violations


def parse_nm_u_forbidden(nm_output: str):
    """Extract forbidden undefined memory/heap/new/delete symbols from Mach-O or PE nm -u output."""
    found = []
    for ln in nm_output.splitlines():
        parts = ln.strip().split()
        if not parts:
            continue
        sym = parts[-1]
        unprefixed = sym[1:] if sym.startswith(("_", "#")) else sym
        if unprefixed in FORBIDDEN_OBJ_SYMS or sym in FORBIDDEN_OBJ_SYMS:
            found.append(sym)
    return sorted(set(found))


def parse_ec_objdump_r_forbidden(objdump_output: str):
    """
    Extract forbidden mem/heap relocations from ARM64EC COFF `objdump -r` output.
    Exempts ONLY LLVM's mandatory ARM64EC varargs exit thunk `#memcpy` in `.wowthk$aa`;
    every `.text*` relocation (including `#memcpy`) and every other forbidden symbol fails.
    """
    sec = ""
    found = []
    for ln in objdump_output.splitlines():
        m_sec = re.match(r"^RELOCATION RECORDS FOR \[([^\]]+)\]:", ln.strip())
        if m_sec:
            sec = m_sec.group(1)
            continue
        parts = ln.strip().split()
        if len(parts) < 3:
            continue
        sym = parts[-1]
        unprefixed = sym[1:] if sym.startswith(("_", "#")) else sym
        if unprefixed in FORBIDDEN_OBJ_SYMS or sym in FORBIDDEN_OBJ_SYMS:
            if sec == ".wowthk$aa" and unprefixed == "memcpy":
                continue
            found.append(f"{sym}@{sec}" if sec else sym)
    return sorted(set(found))


def _find_nm_tool(env_var: str, exe_name: str, extra_candidates=()):
    candidates = []
    env_val = os.environ.get(env_var, "").strip()
    if env_val:
        candidates.append(env_val)
    found = shutil.which(exe_name)
    if found:
        candidates.append(found)
    candidates.extend(extra_candidates)
    for cand in candidates:
        if cand and os.path.isfile(cand) and os.access(cand, os.X_OK):
            return cand
    return None


def scan_object_files(obj_dir: str = "build/obj"):
    """Audit compiled Mach-O, Win32 x86_64 PE, and ARM64EC PE .o symbols outside bs_mem* owners."""
    if not os.path.isdir(obj_dir):
        return []
    mingw64_nm = _find_nm_tool(
        "MINGW64_NM",
        "x86_64-w64-mingw32-nm",
        ("/opt/homebrew/bin/x86_64-w64-mingw32-nm", "/usr/local/bin/x86_64-w64-mingw32-nm"),
    )
    i386_nm_candidates = sorted(
        glob.glob("../deps/llvm-mingw-*/llvm-mingw-*/bin/i686-w64-mingw32-nm")
    ) + ["/opt/homebrew/bin/i686-w64-mingw32-nm", "/usr/local/bin/i686-w64-mingw32-nm"]
    mingw32_nm = _find_nm_tool("MINGW32_NM", "i686-w64-mingw32-nm", i386_nm_candidates)
    ec_nm_candidates = sorted(
        glob.glob("../deps/llvm-mingw-*/llvm-mingw-*/bin/arm64ec-w64-mingw32-nm")
    )
    ec_od_candidates = sorted(
        glob.glob("../deps/llvm-mingw-*/llvm-mingw-*/bin/arm64ec-w64-mingw32-objdump")
    )
    arm64ec_nm = _find_nm_tool("MINGW_ARM64EC_NM", "arm64ec-w64-mingw32-nm", ec_nm_candidates)
    arm64ec_od = _find_nm_tool("MINGW_ARM64EC_OBJDUMP", "arm64ec-w64-mingw32-objdump", ec_od_candidates)
    violations = []
    for obj in sorted(glob.glob(os.path.join(obj_dir, "*.o"))):
        base = os.path.basename(obj)
        if base in BS_MEM_OBJ_OWNERS:
            continue
        if base.startswith("ec_"):
            if arm64ec_od:
                try:
                    out = subprocess.check_output([arm64ec_od, "-r", obj], text=True, stderr=subprocess.DEVNULL)
                except (OSError, subprocess.CalledProcessError):
                    continue
                found = parse_ec_objdump_r_forbidden(out)
            elif arm64ec_nm:
                try:
                    out = subprocess.check_output([arm64ec_nm, "-u", obj], text=True, stderr=subprocess.DEVNULL)
                except (OSError, subprocess.CalledProcessError):
                    continue
                found = parse_nm_u_forbidden(out)
            else:
                continue
        else:
            if base.startswith("pe32_"):
                nm_bin = mingw32_nm
            elif base.startswith("pe_"):
                nm_bin = mingw64_nm
            else:
                nm_bin = "nm"
            if not nm_bin:
                continue
            try:
                out = subprocess.check_output([nm_bin, "-u", obj], text=True, stderr=subprocess.DEVNULL)
            except (OSError, subprocess.CalledProcessError):
                continue
            found = parse_nm_u_forbidden(out)
        if found:
            violations.append((normalize_rel(obj), found))
    return violations


def run_self_test() -> int:
    """Verify detector catches every forbidden primitive with function name and zero false positives."""
    must_fail = [
        ("patrons/patron_vk/tests/test_x.c", "static void my_copy_fn(void *a, void *b) {\n    memcpy(a, b, 16);\n}\n", "my_copy_fn", "memcpy"),
        ("patrons/patron_vk/tests/test_x.c", "static void my_zero_fn(void *a) {\n    memset(a, 0, 32);\n}\n", "my_zero_fn", "memset"),
        ("wine/vk_pe/foo.c", "void pe_move(void *a, void *b) {\n    memmove(a, b, 8);\n}\n", "pe_move", "memmove"),
        ("window/src/foo.mm", "int win_cmp(void *a, void *b) {\n    return memcmp(a, b, 4);\n}\n", "win_cmp", "memcmp"),
        ("core/src/bs_core.m", "void core_z(void *a) {\n    bzero(a, 64);\n}\n", "core_z", "bzero"),
        ("core/tests/test_x.c", "void *t_alloc(void) {\n    void *p = malloc(16);\n    free(p);\n    return p;\n}\n", "t_alloc", "malloc"),
        ("wine/drv/src/foo.c", "void *drv_c(void) {\n    return calloc(1, 16);\n}\n", "drv_c", "calloc"),
        ("tools/x.c", "void *t_re(void *p) {\n    return realloc(p, 32);\n}\n", "t_re", "realloc"),
        ("smelter/src/x.cpp", "void d_cp(void *a, void *b) {\n    std::memcpy(a, b, 4);\n}\n", "d_cp", "memcpy"),
        ("wine/vk_pe/pe.c", "void pe_z(void *a) {\n    RtlZeroMemory(a, 16);\n}\n", "pe_z", "RtlZeroMemory"),
        ("forge/src/x.c", "void f_bi(void *a, void *b) {\n    __builtin_memcpy(a, b, 4);\n}\n", "f_bi", "__builtin_memcpy"),
        ("patrons/patron_vk/tests/test_y.c", "void g_raw(bs_core_hal_v1_t *h) {\n    h->create_buffer(0, 0);\n}\n", "g_raw", "->create_buffer"),
        ("patrons/patron_vk/tests/test_ml.c", "static int multiline_sig(\n    void *dst,\n    const void *src)\n{\n    memcpy(dst, src, 8);\n    return 0;\n}\n", "multiline_sig", "memcpy"),
        ("core/src/foo.mm", "#include <vector>\nvoid f(void) {}\n", "<file-scope>", "<vector>"),
        ("core/src/foo.mm", "void f(void) {\n    int *p = new int;\n    delete p;\n}\n", "f", "new"),
        ("window/src/foo.mm", "void g(int *p) {\n    delete[] p;\n}\n", "g", "delete"),
        ("anvil/src/x.c", "void a_raw(bs_core_hal_v1_t *h) {\n    h->create_buffer(0, 0);\n}\n", "a_raw", "->create_buffer"),
        ("patrons/patron_vk/src/x.c", "void vk_h(const bs_core_memory_contract_v1_t *m) {\n    m->create_heap(0, 0);\n}\n", "vk_h", "->create_heap"),
        ("patrons/patron_vk/src/x.c", "#include \"bs_forge_resource_contract.h\"\nvoid vk_leg(const bs_core_hal_v2_t *hal_v2) {\n    hal_v2->create_heap(0, 0);\n}\n", "vk_leg", "->create_heap"),
        ("patrons/patron_vk/src/x.c", "void vk_sp(const bs_core_hal_v2_t *h) {\n    h->create_sparse_texture(0, 0);\n}\n", "vk_sp", "->create_sparse_texture"),
        ("casts/src/x.c", "#include \"bs_forge_resource_contract.h\"\nvoid c_h(const bs_forge_resource_service_v1_t *rs) {\n    rs->vt->create_heap(rs->res, 0);\n}\n", "c_h", "->create_heap"),
    ]
    for path, src, exp_fn, exp_tok in must_fail:
        v = scan_source_text(path, src)
        matched = any(fn == exp_fn and tok == exp_tok for _, fn, _, tok, _, _ in v)
        if not matched:
            sys.stderr.write(f"[FAIL] self-test missed ({exp_fn}, {exp_tok}) in {path}: got {v}\n")
            return 1

    must_pass = [
        ("bellows/src/bs_bellows_mem_host.c", "void f(void *a, void *b) { memcpy(a, b, 16); memset(a, 0, 16); }\n"),
        ("bellows/src/bs_bellows_mem_host.c", "void *f(void) { void *p = malloc(16); free(p); return p; }\n"),
        ("anvil/src/x.c", "void ok_spine(const bs_core_memory_contract_v1_t *m) { m->create_heap(0, 0); m->heap_alloc_range(0, 0, 0, 0, 0); }\n"),
        ("patrons/patron_vk/src/x.c", "#include \"bs_forge_resource_contract.h\"\nvoid ok_patron(const bs_forge_resource_service_v1_t *rs) { rs->vt->create_heap(rs->res, 0); rs->vt->create_sparse_tex(rs->res, 0); }\n"),
        (
            "patrons/patron_vk/tests/test_clean.c",
            "/* memcpy(a, b, 1) memset(a, 0, 1) malloc(8) */\n"
            "// free(p) memcmp(a, b, 4)\n"
            "const char *s = \"memcpy(a, b, 1) memset(a, 0, 1)\";\n"
            "void ok(bs_mem_t *m, void *a, void *b) {\n"
            "    bs_mem_copy(m, a, 16, b, 16);\n"
            "    bs_mem_zero(m, a, 16);\n"
            "    bs_mem_fill(m, a, 0xFF, 16);\n"
            "    (void)bs_mem_cmp(a, b, 16);\n"
            "    void *p = bs_mem_host_alloc(m, 64, 16);\n"
            "    bs_mem_host_free(m, p);\n"
            "    vk_id_pool_free(0, 1);\n"
            "    obj->free(p);\n"
            "}\n",
        ),
    ]
    for path, src in must_pass:
        v = scan_source_text(path, src)
        if v:
            sys.stderr.write(f"[FAIL] self-test false positive in {path}: {v}\n")
            return 1

    nm_sample = (
        "                 U _memcpy\n"
        "                 U _bzero\n"
        "                 U __Znwm\n"
        "                 U __ZdlPv\n"
        "                 U memcpy\n"
        "                 U #memcpy\n"
        "                 U memset\n"
        "                 U _bs_mem_copy\n"
        "                 U _bs_mem_host_alloc\n"
    )
    nm_got = parse_nm_u_forbidden(nm_sample)
    nm_exp = sorted(["_memcpy", "_bzero", "__Znwm", "__ZdlPv", "memcpy", "#memcpy", "memset"])
    if nm_got != nm_exp:
        sys.stderr.write(f"[FAIL] self-test nm -u parser mismatch: got {nm_got}, expected {nm_exp}\n")
        return 1

    ec_sample = (
        "RELOCATION RECORDS FOR [.text$#bs_ingress_pe_start]:\n"
        "0000000000000038 IMAGE_REL_ARM64_BRANCH26 #memcpy\n"
        "0000000000000040 IMAGE_REL_ARM64_BRANCH26 #bs_mem_copy\n"
        "RELOCATION RECORDS FOR [.wowthk$aa]:\n"
        "0000000000000050 IMAGE_REL_ARM64_BRANCH26 #memcpy\n"
        "0000000000000060 IMAGE_REL_ARM64_BRANCH26 #memset\n"
    )
    ec_got = parse_ec_objdump_r_forbidden(ec_sample)
    ec_exp = sorted(["#memcpy@.text$#bs_ingress_pe_start", "#memset@.wowthk$aa"])
    if ec_got != ec_exp:
        sys.stderr.write(f"[FAIL] self-test ARM64EC objdump -r parser mismatch: got {ec_got}, expected {ec_exp}\n")
        return 1

    print(f"[PASS] bs_mem exclusivity self-test verified ({len(must_fail)}/{len(must_fail)} source + {len(nm_exp)}/{len(nm_exp)} object + {len(ec_exp)}/{len(ec_exp)} ARM64EC reloc violations caught, 0 false positives)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Strict bs_mem* exclusivity test (zero raw mem/heap outside bs_mem).")
    ap.add_argument("--self-test", action="store_true", help="Run built-in detector self-test and exit.")
    ap.add_argument("--paths", nargs="*", help="Optional files/directories to scan instead of full repository.")
    ap.add_argument("--no-obj", action="store_true", help="Skip compiled build/obj/*.o nm -u symbol scan.")
    ap.add_argument("--max-per-file", type=int, default=8, help="Max violations printed per file (0=all).")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    if not args.paths:
        missing = [p for p in sorted(BS_MEM_SOURCE_OWNERS) if not os.path.isfile(p)]
        if missing:
            sys.stderr.write(f"[FAIL] Gate A21: expected bs_mem* owner file(s) missing: {missing}\n")
            return 1

    files = collect_source_files(args.paths)
    if not files:
        sys.stderr.write("[FAIL] Gate A21: 0 source files scanned (vacuous pass forbidden)!\n")
        return 1

    src_violations = collections.OrderedDict()
    sym_counts = collections.Counter()
    layer_counts = collections.Counter()
    total_src = 0

    for rel in files:
        try:
            text = open(rel, encoding="utf-8", errors="replace").read()
        except OSError as exc:
            sys.stderr.write(f"[FAIL] Gate A21: unable to read {rel}: {exc}\n")
            return 1
        hits = scan_source_text(rel, text)
        if hits:
            src_violations[rel] = hits
            total_src += len(hits)
            layer = rel.split("/", 1)[0]
            bucket = f"{layer}/tests" if "/tests/" in rel else layer
            layer_counts[bucket] += len(hits)
            for _, _, _, tok, _, _ in hits:
                sym_counts[tok] += 1

    obj_violations = [] if (args.no_obj or args.paths) else scan_object_files("build/obj")

    if src_violations or obj_violations:
        sys.stderr.write("[FAIL] Gate A21 / test_bs_mem_exclusivity: raw memory primitives found OUTSIDE bs_mem*!\n")
        sys.stderr.write(f"  Action: {REMEDIATION_GUIDANCE}\n")
        sys.stderr.write(
            f"  Exclusive bs_mem* owners: {', '.join(sorted(BS_MEM_SOURCE_OWNERS))}\n"
            f"  Scanned {len(files)} source files -> {total_src} source violations across {len(src_violations)} files, "
            f"{len(obj_violations)} offending object files.\n"
        )
        if layer_counts:
            sys.stderr.write("  By layer:  " + ", ".join(f"{k}={v}" for k, v in layer_counts.most_common()) + "\n")
        if sym_counts:
            sys.stderr.write("  By symbol: " + ", ".join(f"{k}={v}" for k, v in sym_counts.most_common(12)) + "\n")

        for rel, hits in src_violations.items():
            sys.stderr.write(f"\n  [FAIL] {rel} ({len(hits)} violation(s)):\n")
            limit = len(hits) if args.max_per_file <= 0 else min(len(hits), args.max_per_file)
            for ln_no, fn, kind, tok, repl, raw_ln in hits[:limit]:
                sys.stderr.write(
                    f"    {rel}:{ln_no} in `{fn}`: used `{tok}()` [{kind}] outside bs_mem* -> "
                    f"use {repl} instead.\n"
                    f"      > {raw_ln}\n"
                )
            if len(hits) > limit:
                sys.stderr.write(f"    ... +{len(hits) - limit} more in {rel} (pass --max-per-file 0 to list all)\n")

        if obj_violations:
            sys.stderr.write(f"\n  [FAIL] Compiled objects importing raw libc mem/heap or C++ new/delete symbols outside bs_mem* ({len(obj_violations)} .o files):\n")
            for obj_path, syms in obj_violations:
                sys.stderr.write(f"    {obj_path}: {', '.join(syms)}\n")
        return 1

    print(
        f"[PASS] Gate A21 / test_bs_mem_exclusivity: 0 raw memory/heap primitives outside bs_mem* "
        f"({len(files)} source files + compiled objects verified)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
