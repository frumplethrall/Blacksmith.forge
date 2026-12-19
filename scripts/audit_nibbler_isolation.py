#!/usr/bin/env python3
"""
Blacksmith C2 — Gate A26: Standalone BS_NIBBLER Engine Isolation, Acyclic DAG,
Single-Owner Mach task_info, Zero Legacy Silos, and Rule #1 Zero-Boilerplate Lock.
"""
import collections
import glob
import os
import re
import subprocess
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if SCRIPT_DIR not in sys.path:
    sys.path.insert(0, SCRIPT_DIR)

from audit_repo_hygiene import strip_code, strip_comments_only  # noqa: E402

GETENV_RE = re.compile(r"\bgetenv\s*\(")
SYNC_POLL_RE = re.compile(r"\b(?:pthread_mutex_|pthread_cond_|(?:usleep|nanosleep)\b)")
CROSS_LAYER_INC_RE = re.compile(
    r'#\s*(?:include|import)\s*[<"](?:Metal|AppKit|Foundation|QuartzCore|'
    r'vulkan|windows\.h|bs_core|bs_window|bs_forge)'
)
HIGHER_LAYER_IN_NIBBLER_RE = re.compile(
    r"\b(?:BS_NIB_DOMAIN_\w*|subsys_vk|subsys_display|subsys_overlay|"
    r"patron_vk|patron_display|patron_overlay|"
    r"forge_\w+|bs_core_\w+|vk_fe_\w+)\b"
)
MACH_TASK_INFO_RE = re.compile(
    r"\b(TASK_VM_INFO|MACH_TASK_BASIC_INFO|TASK_THREAD_TIMES_INFO|TASK_BASIC_INFO_64|proc_pid_rusage)\b"
)
LEGACY_SILO_RE = re.compile(r"\b(?:bs_nibble_listener|bs_contract_watchdog)\w*|bs_nibble128\.h")

# Rule #1 Zero-Registration / Zero-Boilerplate Enforcement (Gate A26e)
PARALLEL_WRAPPER_FILE_RE = re.compile(r"(?:^|/)[^/]+_nibbler\.(?:h|hpp|c|cpp|mm|m)$")
FORBIDDEN_REG_OR_ENUM_RE = re.compile(
    r"\b(?:bs_nibbler_register_domain\s*\(|BS_NIB_DOMAIN_\w+|"
    r"bs_nibbler_code_desc_t|bs_nibbler_station_desc_t|bs_nibbler_domain_desc_t|"
    r"bs_nibbler_emit_fault\s*\()"
)
POSTHOC_SET_NIBBLER_RE = re.compile(r"\b[a-zA-Z_]\w*_set_nibbler\s*\(")
RAW_NOW_NS_RE = re.compile(r"\bbs_nibbler_now_ns\s*\(")
EXTERNAL_NIB_FMT_RE = re.compile(r"\b[a-zA-Z_]\w*_nib_fmt_detail\b")

DIRECT_EMIT_DOMAIN_RE = re.compile(
    r'\b(?:bs_nibbler_fault(?:_ex|_custom)?|bs_nibbler_station_end|bs_nibbler_emit_station)\s*\('
    r'[^,]+,\s*"([a-z0-9_.]+)"'
)
REQUIRED_DIRECT_DOMAINS = frozenset({
    "core.contract",
    "engine.dair",
    "engine.rg",
    "engine.desc",
    "core.polish",
    "engine.vol",
})


def check_nibbler_source_text(path: str, raw: str):
    errs = []
    code = strip_code(raw)
    nocom = strip_comments_only(raw)
    if GETENV_RE.search(code):
        errs.append(f"getenv() in {path}")
    if SYNC_POLL_RE.search(code):
        errs.append(f"forbidden sync/polling primitive in {path}")
    if CROSS_LAYER_INC_RE.search(nocom):
        errs.append(f"forbidden cross-layer include in {path}")
    m = HIGHER_LAYER_IN_NIBBLER_RE.search(code)
    if m:
        errs.append(f"higher-layer symbol '{m.group(0)}' inside Layer-0.5 nibbler/ ({path})")
    return errs


def check_nibbler_isolation():
    srcs = sorted(glob.glob("nibbler/src/*.c"))
    hdrs = sorted(glob.glob("nibbler/contract/*.h") + glob.glob("nibbler/src/*.h"))
    if len(srcs) < 4:
        sys.exit(f"[FAIL] Gate A26a: expected >=4 nibbler/src/*.c files, found {len(srcs)}")
    big = [(f, len(open(f).read().splitlines())) for f in srcs if len(open(f).read().splitlines()) > 1800]
    if big:
        sys.exit(f"[FAIL] Gate A26a: nibbler/src/*.c exceeds 1800L ceiling: {big}")
    incs = glob.glob("nibbler/**/*.inc", recursive=True)
    if incs:
        sys.exit(f"[FAIL] Gate A26a: unity-include .inc file in nibbler/: {incs}")
    errs = []
    for f in srcs + hdrs:
        errs.extend(check_nibbler_source_text(f, open(f).read()))
    if errs:
        sys.exit("[FAIL] Gate A26a: BS_NIBBLER isolation violations:\n  " + "\n  ".join(errs))
    return len(srcs)


def check_nibbler_dag():
    objs = sorted(glob.glob("build/obj/nib_*.o"))
    if len(objs) < 4:
        sys.exit(f"[FAIL] Gate A26b: expected >=4 build/obj/nib_*.o objects, found {len(objs)}")
    defs = {}
    uses = collections.defaultdict(set)
    for o in objs:
        name = os.path.basename(o)
        for line in subprocess.check_output(["nm", "-g", o], text=True).splitlines():
            p = line.split()
            if len(p) == 2 and p[0] == "U":
                uses[name].add(p[1])
            elif len(p) >= 3 and p[1] in ("T", "S", "D", "B"):
                defs[p[2]] = name
    edges = {
        os.path.basename(o): {
            defs[s] for s in uses[os.path.basename(o)]
            if s in defs and defs[s] != os.path.basename(o)
        }
        for o in objs
    }
    idx, low, st, on, cnt, sccs = {}, {}, [], set(), [0], []

    def strongconnect(v):
        idx[v] = low[v] = cnt[0]
        cnt[0] += 1
        st.append(v)
        on.add(v)
        for w in edges[v]:
            if w not in idx:
                strongconnect(w)
                low[v] = min(low[v], low[w])
            elif w in on:
                low[v] = min(low[v], idx[w])
        if low[v] == idx[v]:
            comp = []
            while True:
                w = st.pop()
                on.remove(w)
                comp.append(w)
                if w == v:
                    break
            if len(comp) > 1:
                sccs.append(comp)

    for n in edges:
        if n not in idx:
            strongconnect(n)
    if sccs:
        sys.exit(f"[FAIL] Gate A26b: nibbler/ internal call cycles detected: {sccs}")
    return len(objs)


def check_single_owner_mach_and_no_legacy():
    prod = [
        f
        for root in ("bellows/src", "nibbler/src", "smelter/src", "tongs/src", "anvil/src", "casts/src", "core/src", "core/polish", "window/src", "forge", "shopkeep", "wine")
        for ext in ("*.c", "*.cpp", "*.mm", "*.m", "*.h", "*.hpp")
        for f in sorted(glob.glob(f"{root}/**/{ext}", recursive=True))
        if "/tests/" not in f
    ]
    mach_dup = [
        f for f in prod
        if f != "bellows/src/bs_bellows_os_sys.c"
        and MACH_TASK_INFO_RE.search(strip_code(open(f, encoding="utf-8", errors="replace").read()))
    ]
    if mach_dup:
        sys.exit(
            "[FAIL] Gate A26c: duplicate Mach task_info outside single-owner "
            f"bellows/src/bs_bellows_os_sys.c: {mach_dup}"
        )

    all_files = [
        f
        for root in ("nibbler", "smelter", "tongs", "anvil", "casts", "core", "window", "forge", "shopkeep", "wine")
        for ext in ("*.c", "*.cpp", "*.mm", "*.m", "*.h", "*.hpp", "*.exp")
        for f in sorted(glob.glob(f"{root}/**/{ext}", recursive=True))
    ]
    legacy = [
        f for f in all_files
        if LEGACY_SILO_RE.search(strip_comments_only(open(f, encoding="utf-8", errors="replace").read()))
    ]
    if legacy:
        sys.exit(
            "[FAIL] Gate A26d: legacy bs_nibble_listener / bs_nibble128.h / "
            f"bs_contract_watchdog detected: {legacy}"
        )
    return len(prod)


def check_zero_boilerplate_rule1_in_map(file_texts: dict, require_coverage: bool = True):
    errs = []
    domains = set()
    for path, raw in sorted(file_texts.items()):
        if PARALLEL_WRAPPER_FILE_RE.search(path):
            errs.append(f"parallel *_nibbler.* wrapper outside nibbler/: {path}")
        code = strip_code(raw)
        nocom = strip_comments_only(raw)
        m = FORBIDDEN_REG_OR_ENUM_RE.search(code)
        if m:
            errs.append(f"forbidden registration/legacy API '{m.group(0)}' in {path}")
        m = POSTHOC_SET_NIBBLER_RE.search(code)
        if m:
            errs.append(f"post-hoc setter '{m.group(0)}' in {path} (use Constructor DI)")
        if RAW_NOW_NS_RE.search(code):
            errs.append(f"raw bs_nibbler_now_ns() outside nibbler/ in {path} (use bs_nibbler_station_begin/end)")
        m = EXTERNAL_NIB_FMT_RE.search(code)
        if m:
            errs.append(f"external Nibbler formatter '{m.group(0)}' in {path} (use BS_NIB_FMT_*)")
        for dm in DIRECT_EMIT_DOMAIN_RE.finditer(nocom):
            domains.add(dm.group(1))
    if require_coverage:
        missing = sorted(REQUIRED_DIRECT_DOMAINS - domains)
        if missing:
            errs.append(f"missing direct BS_NIBBLER emission for required domain(s): {missing}")
    return domains, errs


def check_rule1_zero_boilerplate():
    prod = [
        f
        for root in ("smelter/contract", "smelter/src", "tongs/contract", "tongs/src", "anvil/contract", "anvil/src", "casts/contract", "casts/src", "core/include", "core/src", "core/polish", "window/include", "window/src", "forge", "shopkeep", "wine")
        for ext in ("*.c", "*.cpp", "*.mm", "*.m", "*.h", "*.hpp")
        for f in sorted(glob.glob(f"{root}/**/{ext}", recursive=True))
        if "/tests/" not in f
    ]
    file_texts = {f: open(f, encoding="utf-8", errors="replace").read() for f in prod}
    domains, errs = check_zero_boilerplate_rule1_in_map(file_texts, require_coverage=True)
    if errs:
        sys.exit("[FAIL] Gate A26e: Rule #1 BS_NIBBLER zero-boilerplate violations:\n  " + "\n  ".join(errs))
    return len(domains & REQUIRED_DIRECT_DOMAINS)


def run_self_test():
    # Comment immunity: doc comment mentioning forbidden tokens must NOT fail
    clean = "/* ZERO getenv(), 0 pthread_mutex_t, ZERO BS_NIB_DOMAIN_VK or forge_rg */\nint ok(void) { return 0; }\n"
    if check_nibbler_source_text("t.c", clean):
        sys.exit("[FAIL] Gate A26 self-test: false positive on comments")
    # Real isolation violations inside nibbler/ must fail
    if not check_nibbler_source_text("t.c", 'const char *v = getenv("FOO");\n'):
        sys.exit("[FAIL] Gate A26 self-test: missed getenv()")
    if not check_nibbler_source_text("t.c", "pthread_mutex_lock(&m);\n"):
        sys.exit("[FAIL] Gate A26 self-test: missed pthread_mutex_")
    if not check_nibbler_source_text("t.c", '#include "bs_core.h"\n'):
        sys.exit("[FAIL] Gate A26 self-test: missed cross-layer #include")
    if not check_nibbler_source_text("t.c", "enum { X = BS_NIB_DOMAIN_VK };\n"):
        sys.exit("[FAIL] Gate A26 self-test: missed BS_NIB_DOMAIN_* inside nibbler/")
    if not check_nibbler_source_text("t.c", "int x = forge_rg_foo();\n"):
        sys.exit("[FAIL] Gate A26 self-test: missed higher-layer forge_* inside nibbler/")
    if not MACH_TASK_INFO_RE.search(strip_code("task_info(t, TASK_VM_INFO, p, &c);\n")):
        sys.exit("[FAIL] Gate A26 self-test: missed Mach TASK_VM_INFO")
    if not MACH_TASK_INFO_RE.search(strip_code("proc_pid_rusage(getpid(), RUSAGE_INFO_V4, &ri);\n")):
        sys.exit("[FAIL] Gate A26 self-test: missed proc_pid_rusage")
    if not LEGACY_SILO_RE.search(strip_comments_only('#include "bs_nibble128.h"\n')):
        sys.exit("[FAIL] Gate A26 self-test: missed legacy bs_nibble128.h")

    # Gate A26e Rule #1 Zero-Boilerplate self-tests
    _, e_wrap = check_zero_boilerplate_rule1_in_map(
        {"patrons/patron_vk/src/vk_nibbler.c": "int ok(void) { return 0; }\n"}, require_coverage=False
    )
    if not e_wrap:
        sys.exit("[FAIL] Gate A26 self-test: missed parallel *_nibbler.c wrapper")
    _, e_reg = check_zero_boilerplate_rule1_in_map(
        {"a.c": "bs_nibbler_register_domain(nib, 1u, &d);\n"}, require_coverage=False
    )
    if not e_reg:
        sys.exit("[FAIL] Gate A26 self-test: missed bs_nibbler_register_domain()")
    _, e_set = check_zero_boilerplate_rule1_in_map(
        {"a.c": "forge_rg_set_nibbler(rg, nib);\n"}, require_coverage=False
    )
    if not e_set:
        sys.exit("[FAIL] Gate A26 self-test: missed post-hoc *_set_nibbler()")
    _, e_now = check_zero_boilerplate_rule1_in_map(
        {"a.c": "uint64_t t = bs_nibbler_now_ns();\n"}, require_coverage=False
    )
    if not e_now:
        sys.exit("[FAIL] Gate A26 self-test: missed raw bs_nibbler_now_ns() outside nibbler/")
    _, e_fmt = check_zero_boilerplate_rule1_in_map(
        {"a.c": "static void rg_nib_fmt_detail(uint32_t c, uint32_t d, char *o, size_t n) {}\n"},
        require_coverage=False,
    )
    if not e_fmt:
        sys.exit("[FAIL] Gate A26 self-test: missed external *_nib_fmt_detail")
    doms, e_ok = check_zero_boilerplate_rule1_in_map(
        {
            "a.c": "/* bs_nibbler_register_domain() forge_rg_set_nibbler() bs_nibbler_now_ns() */\n"
                   "bs_core_set_nibbler_mode(c, BS_NIBBLER_CAPTURE);\n"
                   'bs_nibbler_fault(nib, "engine.rg", BS_NIB_LEVEL_WARN, "r", __func__, 1u, 1u, 0u, "k", 2u);\n'
                   'bs_nibbler_station_end(nib, "subsys.vk", "st", 2000u, t0, 0u, 0u, __func__);\n'
        },
        require_coverage=False,
    )
    if e_ok or doms != {"engine.rg", "subsys.vk"}:
        sys.exit(f"[FAIL] Gate A26 self-test: false positive or missed direct domains: {e_ok} {doms}")
    print(
        "[PASS] Gate A26 self-test verified (isolation, zero higher-layer names in nibbler/, "
        "Mach single-owner, zero legacy silos, Rule #1 zero-wrapper/zero-registration/zero-setter/zero-raw-now_ns & comment immunity)"
    )


def main():
    if "--self-test" in sys.argv:
        run_self_test()
        return
    ntus = check_nibbler_isolation()
    nobjs = check_nibbler_dag()
    nprod = check_single_owner_mach_and_no_legacy()
    ndoms = check_rule1_zero_boilerplate()
    print(
        f"[PASS] Gate A26: BS_NIBBLER Engine isolation & Rule #1 lock clean "
        f"({ntus} TUs <=1800L, {nobjs} objs acyclic DAG, 0 getenv/cross-layer/higher-layer/polling, "
        f"single-owner Mach task_info across {nprod} prod files, 0 legacy silos, "
        f"0 *_nibbler.* wrappers/registrations/*_set_nibbler/raw now_ns, {ndoms}/{len(REQUIRED_DIRECT_DOMAINS)} active direct domains)"
    )


if __name__ == "__main__":
    main()
