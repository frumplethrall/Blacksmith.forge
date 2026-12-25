#!/usr/bin/env python3
"""
Gate A27 — Declarative C4 Workshop Fence Table & Core MRC RetainCount Lock.

Single declarative source of truth enforcing Blacksmith C4 (Master Map rev 25):
  (a) 13-Box Domain Filename Law:
      Every production file across all 13 Blacksmith C4 boxes must declare its
      owning domain in its filename (`bs_<domain>_*`). Patrons live strictly in
      independent out-of-tree git repos built against the Blacksmith SDK.
  (b) Compile-Time `-I`, Direct `#include` & Transitive `clang -MM` Closure Fences:
      Recursively expands ALL non-test `INC_*` variables from Makefile
      (rejecting any unfenced `INC_*`), checks direct `#include`/`#import` lines
      across all 13 Blacksmith C4 boxes, and runs parallel `clang -MM` across
      all C/C++/ObjC C4 production TUs to block transitive cross-box header leakage.
  (c) Universal Bellows `F-OS` Strict Per-Box Allowlist:
      Automatically discovers ALL non-Bellows, non-Wine C4 production objects
      in `build/obj/` and requires every undefined symbol in `nm -u` to be
      either an internal C4/Bellows definition or on that box's strict pure-C /
      compiler-runtime / SDK-required allowlist (any unlisted OS, GCD, stdio,
      clock, exit, or Foundation filesystem symbol fails automatically).
  (d) Core Internal One-Way Lane DAG [A3]:
      Verifies strict downward call ranks across all 41 `core_bs_core*.o` objs:
      bs_core -> (core_polish, core_display) -> core_command -> core_shader
      -> core_resource -> core_sync (with core_polish <-> core_display banned).
  (e) Zero-Patrons-In-Tree, Kit-Only SPIR-V & Hard Plumbing Wall Fences:
      Verifies 0 SPIR-V/Kit symbols in `libbs_smelter.a` & `blacksmith.bsmith`,
      0 `_p_*` Patron symbols across Shopkeep/Host/Ingress/ICD (`[F-SHOPKEEP-PATRON]`),
      and 0 in-tree Patron sources, binaries, archives, SDK examples, or Makefile
      variables (`[F-ZERO-PATRONS-IN-TREE]`).
  (f) Framework (`F-FW`) & Language Policy (`F-SWIFT` / MRC `.m` / C++ debt):
      Verifies framework ownership via `otool -L` + `nm -u`, Swift strictly in
      `window/src/`, `.m` strictly in `core/src/`, 0 `.mm` in C4
      prod boxes, and C++ strictly grandfathered in `smelter/` and
      `bellows/contract/bs_bellows_mem_cpp.hpp`.
  (g) Parallel Core `.m` Static Analysis (`osx.cocoa.RetainCount`):
      Runs `clang --analyze` across all 32 `core/src/bs_core*.m` MRC files
      and enforces 0 retain/release leaks.
  (h) Constitutional DRY Locks:
      - `[F-LOG]`: Nibbler sole logger across all 9 runtime boxes (zero
        non-Nibbler stderr/stdout/NSLog/os_log/Swift print logging).
      - `[F-WINE-OUT]`: Zero Wine headers or symbols in Blacksmith boxes
        outside `shopkeep/`.
      - `[F-CTOR]`: Sole Constructor rule (zero box `*_create`/`*_destroy`
        calls outside Shopkeep / authorized Forge & standalone factories).
      - `[F-WINE-IN]`: Wine -> Shopkeep-only ingress seal (Constitutional Gate #9 —
        all 7 Wine `INC_*` fenced, zero `patrons/`/`forge/`/`core/`/`window/`/Spine/Casts/
        `shopkeep/host/`/`app/` includes or symbols across all Wine sources & Mach-O/PE objs).
      - `[F-ZERO-PATRONS-IN-TREE]`: Zero in-tree `patrons/`, `api_index/patrons.md`,
        Patron build artifacts, or Patron Makefile variables in Blacksmith.
      - `[F-ZERO-APP-IN-TREE]`: Zero in-tree `app/`, `build/Blacksmith.app`,
        `build/libbs_app.a`, `build/obj/app_*.o`, `build/dist/`, or App Makefile variables
        (`BlacksmithApp` lives in its own independent git repo linking `blacksmith.bsmith`).
      - `[F-ZERO-SDK-IN-TREE]`: Zero in-tree `sdk/`, `docs/`, `build/sdk/`,
        `scripts/bs_pack_patron.sh`, `scripts/bs_patron_winegen.py`, `scripts/audit_sdk_docs.py`,
        or `SDK_DIR`/`SDK_PREFIX` Makefile variables (`BlacksmithSDK` lives in its own independent
        git repo `frumplethrall/Blacksmith.sdk` consuming `make sdk-payload`).

Usage:
  python3 scripts/audit_c4_fences.py              # Run full Gate A27 audit
  python3 scripts/audit_c4_fences.py --self-test  # Run positive + negative self-tests
"""
import argparse
import concurrent.futures
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

# =============================================================================
# Declarative C4 Fence Tables (Rev 25)
# =============================================================================

# (a) 12-Box Canonical Domain Filename Law (Patrons & BlacksmithApp split into external git repos)
DOMAIN_FILENAME_RULES = (
    ("abi",      r"^bs_abi_.*\.h$"),
    ("bellows",  r"^bs_bellows_.*\.(h|hpp|c)$"),
    ("nibbler",  r"^bs_nibbler(_.*)?\.(h|c)$"),
    ("core",     r"^bs_core(_.*)?\.(h|c|m|metal)$"),
    ("window",   r"^(bs_window(_.*)?\.(h|swift)|module\.modulemap)$"),
    ("smelter",  r"^bs_smelter(_.*)?\.(h|hpp|cpp)$"),
    ("tongs",    r"^bs_tongs(_.*)?\.(h|c)$"),
    ("anvil",    r"^bs_anvil(_.*)?\.(h|c)$"),
    ("casts",    r"^bs_cast_.*\.(h|c|exp)$"),
    ("forge",    r"^bs_forge(_.*)?\.(h|c)$"),
    ("shopkeep", r"^bs_shopkeep_.*\.(h|c|exp)$"),
    ("tools",    r"^bs_tool_.*\.c$"),
)
FILENAME_EXTS = (".c", ".h", ".m", ".mm", ".cpp", ".hpp", ".swift", ".metal", ".exp", ".modulemap")

# (b) Compile-Time `-I` Include Fences (ALL C4 Makefile INC_* -> exact allowed `-I` set)
INC_FENCE_TABLE = (
    ("INC_ABI",              {"abi"}),
    ("INC_BELLOWS",          {"abi", "bellows/contract"}),
    ("INC_NIBBLER",          {"abi", "bellows/contract", "nibbler/contract"}),
    ("INC_CORE_CONTRACT",    {"abi", "core/contract"}),
    ("INC_CORE",             {"abi", "bellows/contract", "nibbler/contract", "core/contract", "core/include"}),
    ("INC_WINDOW",           {"abi", "bellows/contract", "window/include"}),
    ("INC_SMELTER",          {"abi", "bellows/contract", "nibbler/contract", "smelter/contract", "smelter/src"}),
    ("INC_SMELTER_PURE",     {"abi", "bellows/contract", "nibbler/contract", "smelter/contract"}),
    ("INC_SMELTER_PUB",      {"abi", "bellows/contract", "nibbler/contract", "core/contract", "core/include", "smelter/contract"}),
    ("INC_TONGS",            {"abi", "bellows/contract", "nibbler/contract", "core/contract", "core/include", "tongs/contract"}),
    ("INC_TONGS_PUB",        {"abi", "bellows/contract", "nibbler/contract", "core/contract", "core/include", "forge/contract", "forge/include", "tongs/contract"}),
    ("INC_ANVIL",            {"abi", "bellows/contract", "nibbler/contract", "core/contract", "core/include", "anvil/contract"}),
    ("INC_ANVIL_PUB",        {"abi", "bellows/contract", "nibbler/contract", "core/contract", "core/include", "forge/contract", "forge/include", "anvil/contract"}),
    ("INC_CASTS",            {"abi", "bellows/contract", "nibbler/contract", "anvil/contract", "casts/contract"}),
    ("INC_CASTS_PUB",        {"abi", "bellows/contract", "nibbler/contract", "core/contract", "core/include", "forge/contract", "forge/include", "anvil/contract", "casts/contract"}),
    ("INC_FORGE",            {"abi", "bellows/contract", "nibbler/contract", "core/contract", "core/include", "forge/contract", "forge/include"}),
    ("INC_SHOPKEEP_RUNNER",  {"abi", "bellows/contract", "shopkeep/runner/include"}),
    ("INC_FORGE_HOST",       {"abi", "bellows/contract", "nibbler/contract", "core/contract", "core/include", "forge/contract", "forge/include", "window/include", "anvil/contract", "smelter/contract", "shopkeep/host/include", "shopkeep/runner/include"}),
    ("INC_FORGE_GDI_HOST",   {"abi", "bellows/contract", "nibbler/contract", "core/contract", "core/include", "forge/contract", "forge/include", "window/include", "shopkeep/ingress/include"}),
    ("INC_FORGE_INGRESS",    {"abi", "bellows/contract", "nibbler/contract", "core/contract", "core/include", "forge/contract", "forge/include", "window/include", "anvil/contract", "smelter/contract", "shopkeep/host/include", "shopkeep/ingress/include"}),
    ("INC_WINE_UNIXLIB",     {"abi", "bellows/contract", "shopkeep/ingress/include", "wine/include"}),
    ("INC_PE_VK",            {"abi", "bellows/contract", "shopkeep/ingress/include", "wine/include", "wine/vk_pe"}),
    ("INC_VK_ICD",           {"abi", "bellows/contract", "shopkeep/ingress/include", "wine/vk_pe"}),
)
# Test-only INC_* vars exempt from INC_FENCE_TABLE;
# any OTHER INC_* var in Makefile fails Gate A27 automatically.
DEFERRED_OR_TEST_INC_VARS = frozenset()

# Direct `#include` / `#import` forbidden header patterns across ALL 13 Blacksmith C4 boxes
INCLUDE_BAN_TABLE = (
    ("abi",      re.compile(r'^(bs_(?!abi_)|p_|Metal|Foundation|AppKit|IOSurface|QuartzCore|AudioToolbox|AudioUnit|CoreAudio|sys/|pthread|dlfcn|unistd|fcntl|dirent)')),
    ("bellows",  re.compile(r'^(bs_core|bs_nibbler|bs_smelter|bs_tongs|bs_anvil|bs_cast|bs_forge|bs_window|bs_shopkeep|bs_app|p_|Metal/|MetalFX/|AppKit/)')),
    ("nibbler",  re.compile(r'^(bs_core|bs_smelter|bs_tongs|bs_anvil|bs_cast|bs_forge|bs_window|bs_shopkeep|bs_app|p_|Metal/|MetalFX/|IOSurface/|AppKit/|AudioToolbox/|AudioUnit/|CoreAudio/)')),
    ("core",     re.compile(r'^(bs_smelter|bs_tongs|bs_anvil|bs_cast|bs_forge|bs_window|bs_shopkeep|bs_app|p_|AppKit/|GameController/|CoreHaptics/|AudioToolbox/|AudioUnit/|CoreAudio/)')),
    ("window",   re.compile(r'^(bs_core|bs_nibbler|bs_smelter|bs_tongs|bs_anvil|bs_cast|bs_forge|bs_shopkeep|bs_app|p_|Metal/|MetalFX/|IOSurface/IOSurface\.h$|AudioToolbox/|AudioUnit/|CoreAudio/)')),
    ("smelter",  re.compile(r'^(bs_core|bs_tongs|bs_anvil|bs_cast|bs_forge|bs_window|bs_shopkeep|bs_app|p_|Metal/|MetalFX/|AudioToolbox/|AudioUnit/|CoreAudio/|spirv)')),
    ("tongs",    re.compile(r'^(bs_core\.h$|bs_core_(resource|shader|polish|display)_contract\.h$|bs_smelter|bs_anvil|bs_cast|bs_forge|bs_window|bs_shopkeep|bs_app|p_|Metal/|AudioToolbox/|AudioUnit/|CoreAudio/)')),
    ("anvil",    re.compile(r'^(bs_core\.h$|bs_core_(resource|shader|display)_contract\.h$|bs_smelter|bs_tongs|bs_cast|bs_forge|bs_window|bs_shopkeep|bs_app|p_|Metal/|AudioToolbox/|AudioUnit/|CoreAudio/)')),
    ("casts",    re.compile(r'^(bs_core|bs_smelter|bs_tongs|bs_anvil\.h$|bs_forge\.h$|bs_window|bs_shopkeep|bs_app|p_|Metal/|MetalFX/|AudioToolbox/|AudioUnit/|CoreAudio/)')),
    ("forge",    re.compile(r'^(bs_window|bs_shopkeep_|bs_app_|p_|Metal/|MetalFX/|AppKit/|IOSurface/|AudioToolbox/|AudioUnit/|CoreAudio/)')),
    ("shopkeep", re.compile(r'^(bs_core_[a-z_]+_(lane|internal)\.h$|bs_abi_vk_wire\.h$|bs_app_|p_|Metal/|MetalFX/|AppKit/|IOSurface/|AudioToolbox/|AudioUnit/|CoreAudio/)')),
    ("tools",    re.compile(r'^(bs_shopkeep_(?:host|ingress|gdi)|bs_app_|p_|Metal/|MetalFX/|AppKit/|IOSurface/|AudioToolbox/|AudioUnit/|CoreAudio/)')),
)

# Transitive preprocessor dependency bans (`clang -MM` repo-relative header paths)
TRANSITIVE_DEP_BAN_TABLE = {
    "bellows":      re.compile(r'^(core|nibbler|smelter|tongs|anvil|casts|forge|window|patrons|shopkeep|app)/'),
    "nibbler":      re.compile(r'^(core|smelter|tongs|anvil|casts|forge|window|patrons|shopkeep|app)/'),
    "core":         re.compile(r'^(smelter|tongs|anvil|casts|forge|window|patrons|shopkeep|app)/'),
    "smelter":      re.compile(r'^(core|tongs|anvil|casts|forge|window|patrons|shopkeep|app)/'),
    "tongs":        re.compile(r'^(core/include/bs_core\.h$|core/contract/bs_core_(resource|shader|polish|display)_contract\.h$|core/src/|smelter/|anvil/|casts/|forge/|window/|patrons/|shopkeep/|app/)'),
    "anvil":        re.compile(r'^(core/include/bs_core\.h$|core/contract/bs_core_(resource|shader|display)_contract\.h$|core/src/|smelter/|tongs/|casts/|forge/|window/|patrons/|shopkeep/|app/)'),
    "casts_core":   re.compile(r'^(core/|smelter/|tongs/|anvil/contract/bs_anvil\.h$|anvil/src/|forge/|window/|patrons/|shopkeep/|app/)'),
    "casts_plugin": re.compile(r'^(core/|smelter/|tongs/|anvil/contract/bs_anvil\.h$|anvil/src/|forge/include/|window/|patrons/|shopkeep/|app/)'),
    "forge":        re.compile(r'^(core/src/|window/|shopkeep/|app/|patrons/)'),
    "shopkeep":     re.compile(r'^(core/src/|patrons/|app/|abi/bs_abi_vk_wire\.h$)'),
    "tools_runner": re.compile(r'^(core/|nibbler/|smelter/|tongs/|anvil/|casts/|forge/|window/|patrons/|shopkeep/(host|ingress)/|app/)'),
    "wine_unixlib": re.compile(r'^(core/|window/|smelter/|tongs/|anvil/|casts/|forge/|patrons/|shopkeep/host/|app/|abi/bs_abi_vk_wire\.h$)'),
}

# (c) Universal Bellows F-OS Strict Per-Box External-Symbol Allowlist
WINE_OBJ_PREFIXES = (
    "icd_", "wine", "darwin_msync", "bs_drv_", "bs_wine_", "pe_", "pe32_", "ec_",
)
WINE_OR_BELLOWS_OBJ_PREFIXES = ("bellows_",) + WINE_OBJ_PREFIXES

# Pure-C23 buffer/string/ctype/math + Clang ARM64 stack-probe ABI (allowed in all C4 boxes;
# ZERO stdio/FILE/stdout/stderr, ZERO raw libc mem ops, ZERO OS syscalls, ZERO GCD/exit).
FOS_PURE_C_ALLOW = frozenset({
    "___chkstk_darwin", "___stack_chk_fail", "___stack_chk_guard",
    "_snprintf", "_vsnprintf", "___snprintf_chk", "___vsnprintf_chk", "___sprintf_chk",
    "_strlen", "_strnlen", "_strcmp", "_strncmp", "_strcasecmp", "_strncasecmp",
    "_strchr", "_strrchr", "_strstr",
    "___strcpy_chk", "___strncpy_chk", "___strcat_chk", "___strncat_chk",
    "_atoi", "_atol", "_strtol", "_strtoul", "_strtoll", "_strtoull", "_strtof", "_strtod",
    "_qsort", "__DefaultRuneLocale", "___maskrune", "___tolower", "___toupper", "___error",
    "_ceil", "_ceilf", "_floor", "_floorf", "_round", "_roundf",
    "_lround", "_lroundf", "_llround", "_llroundf",
    "_fabs", "_fabsf", "_fmod", "_fmodf", "_sqrt", "_sqrtf", "_pow", "_powf",
    "_log2", "_log2f", "_exp2", "_exp2f", "_sin", "_sinf", "_cos", "_cosf", "_tan", "_tanf",
    "_ldexp", "_ldexpf", "_frexp", "_frexpf", "_atan2", "_atan2f", "_isnan", "_isinf",
})

# Grandfathered C++20 unwinding ABI (strictly smelter/ and kit_spirv/ — zero STL/OS symbols).
FOS_CPP_ABI_ALLOW = frozenset({
    "__Unwind_Resume", "__ZSt9terminatev", "___cxa_begin_catch", "___gxx_personality_v0",
})

FOS_OBJC_RUNTIME_PREFIXES = (
    "_objc_", "__objc_", "__Block_", "__NSConcrete",
    "___CFConstantStringClassReference", "___NSArray0__struct", "___NSDictionary0__struct",
)
FOS_SWIFT_RUNTIME_PREFIXES = ("_$s", "_$S", "__swift", "_swift_", "___swift")

# Core (Metal 4 MRC `.m` only): exact Metal/CF/CG + Metal-SDK GCD + Foundation value classes.
# Bans CACurrentMediaTime, NSFileManager, NSTask, NSThread, NSProcessInfo, dispatch_semaphore, POSIX.
FOS_CORE_EXACT_ALLOW = frozenset({
    "_MTLCreateSystemDefaultDevice", "_MTLCopyAllDevices",
    "_CFRelease", "_CFRetain",
    "_CGColorSpaceCreateWithName", "_CGColorSpaceRelease",
    "_kCGColorSpaceExtendedLinearSRGB", "_kCGColorSpaceSRGB",
    "_dispatch_async", "_dispatch_async_f", "_dispatch_data_create", "_dispatch_get_global_queue",
    "_dispatch_queue_attr_make_with_qos_class", "_dispatch_queue_create",
    "_dispatch_release", "_dispatch_retain", "_dispatch_sync", "_dispatch_sync_f",
})
FOS_CORE_OBJC_CLASSES = frozenset({
    "NSObject", "NSString", "NSData", "NSArray", "NSMutableArray",
    "NSURL", "NSNumber", "NSDictionary", "NSMutableDictionary", "NSError",
})

# Window (Swift AppKit/QuartzCore/GameController/CoreHaptics/CoreGraphics/CoreText shell).
FOS_WINDOW_OBJC_CLASSES = frozenset({
    "NSApplication", "NSBitmapImageRep", "NSCursor", "NSEvent", "NSImage",
    "NSNotificationCenter", "NSNumber", "NSObject", "NSRunLoop", "NSScreen",
    "NSTimer", "NSTrackingArea", "NSView", "NSWindow", "OS_dispatch_queue",
})
FOS_WINDOW_C_PREFIXES = (
    "_CADynamicRange", "_CFArray", "_CFAttributedString", "_CFRunLoop",
    "_CG", "_CH", "_CT", "_GC",
    "_kCA", "_kCFAllocator", "_kCFBoolean", "_kCFRunLoop", "_kCG", "_kCT",
    "_NSApp", "_NSCalibrated", "_NSDefaultRunLoopMode", "_NSRunLoop", "_NSSelectorFromString",
)

# (d) Core Internal One-Way Lane DAG [A3]
CORE_LANE_RANK = {
    "core_sync": 0,
    "core_resource": 1,
    "core_shader": 2,
    "core_command": 3,
    "core_polish": 4,
    "core_display": 4,
    "bs_core": 5,
}

# (f) Framework Ownership (`F-FW`)
FW_PATTERNS = (
    ("Metal",             re.compile(r"(_OBJC_CLASS_\$_MTL|_MTLCreateSystemDefaultDevice|_MTLCopyAllDevices)")),
    ("MetalFX",           re.compile(r"(_OBJC_CLASS_\$_MTLFX|_OBJC_CLASS_\$_MTL4FX)")),
    ("AppKit",            re.compile(r"(_OBJC_CLASS_\$_NS(Window|Application|View|Screen|Event|Cursor|Menu|Panel|Alert)|_NSApp\b)")),
    ("QuartzCore",        re.compile(r"(_OBJC_CLASS_\$_CA(MetalLayer|Layer|Transaction|DisplayLink))")),
    ("GameController",    re.compile(r"(_OBJC_CLASS_\$_(GCController|CHHapticEngine))")),
    ("IOSurface",         re.compile(r"(_IOSurface|kIOSurface)")),
    ("AudioToolbox",      re.compile(r"(_AudioComponent|_AudioUnit|_AudioOutputUnit|_AudioQueue|_AudioDevice|_AudioObject)")),
    ("CoreFoundation",    re.compile(r"(_CF(String|Dictionary|Number|Release|Retain|RunLoop|MachPort)|_kCF)")),
    ("CoreGraphicsText",  re.compile(r"(_CG(MainDisplay|Display|Image|ColorSpace|BitmapContext|WarpMouse|AssociateMouse|Event)|_CT(Font|Line))")),
    ("ObjC",              re.compile(r"(_objc_msgSend|_objc_alloc|_objc_release|_objc_retain)")),
)

ARCHIVE_FW_FENCES = (
    ("build/libbs_bellows.a",     {"IOSurface", "CoreFoundation", "AudioToolbox"}),
    ("build/libbs_nibbler.a",     set()),
    ("build/libbs_smelter.a",     set()),
    ("build/libbs_tongs.a",       set()),
    ("build/libbs_anvil.a",       set()),
    ("build/libbs_casts.a",       set()),
    ("build/libbs_forge.a",       set()),
    ("build/libbs_host.a",        set()),
    ("build/libbs_ingress.a",     set()),
    ("build/libbs_shopkeep_runner.a", set()),
    ("build/libbs_core.a",        {"Metal", "MetalFX", "CoreFoundation", "CoreGraphicsText", "ObjC"}),
    ("build/libbs_window.a",      {"AppKit", "QuartzCore", "GameController", "CoreFoundation", "CoreGraphicsText", "ObjC"}),
)

CORE_LANE_FW_FENCES = (
    ("core_sync",     "build/obj/core_bs_core_sync*.o",     {"Metal", "ObjC"}),
    ("core_resource", "build/obj/core_bs_core_resource*.o", {"Metal", "ObjC"}),
    ("core_shader",   "build/obj/core_bs_core_shader*.o",   {"Metal", "ObjC"}),
    ("core_command",  "build/obj/core_bs_core_command*.o",  {"Metal", "ObjC"}),
    ("core_polish",   "build/obj/core_bs_core_polish*.o",   {"Metal", "MetalFX", "ObjC"}),
    ("core_display",  "build/obj/core_bs_core_display*.o",  {"Metal", "CoreFoundation", "CoreGraphicsText", "ObjC"}),
    ("bs_core",       "build/obj/core_bs_core.o",           {"Metal", "ObjC"}),
)

DYLIB_ZERO_FW_FENCES = (
    "build/blacksmith_vk_icd.bsmith",
    "build/casts/vol.bsmith",
    "build/bs_shopkeep_runner",
)

# Language-policy roots (excluding wine/ Deferred Kind 12, tests/, build/)
LANG_SCAN_ROOTS = tuple(box for box, _ in DOMAIN_FILENAME_RULES)
SWIFT_ALLOWED_DIRS = ("window/src/",)
OBJC_M_ALLOWED_DIRS = ("core/src/",)
METAL_ALLOWED_DIRS = ("core/shaders/",)
CPP_ALLOWED_PREFIXES = (
    "smelter/",
    "bellows/contract/bs_bellows_mem_cpp.hpp",
)

# (h) Constitutional DRY Locks: [F-LOG], [F-PATRON-X], [F-WINE-OUT], [F-CTOR]
LOG_RUNTIME_BOXES = frozenset({
    "abi", "core", "window", "smelter", "tongs", "anvil",
    "casts", "forge", "shopkeep",
})
LOG_STDERR_CALL_RE = re.compile(
    r"\bbs_os_file_(?:printf|puts|write|flush)\s*\(\s*(?:NULL|nullptr|nil|0)\b"
)
LOG_LEGACY_BS_LOG_RE = re.compile(
    r"\b(?:BS_LOG_[A-Z0-9_]*|bs_log_[a-z0-9_]*|bs_nibbler_log)\b"
)
LOG_LEGACY_BS_LOG_SYM_RE = re.compile(r"\b_?bs_log_")
LOG_DIRECT_CALL_RE = re.compile(
    r"(?<![.\w>])\b(?:bs_os_stdout_printf|NSLog|os_log(?:_info|_debug|_error|_fault|_with_type)?|"
    r"printf|vprintf|fprintf|vfprintf|puts|fputs|putchar|perror)\s*\("
)
LOG_STREAM_TOK_RE = re.compile(r"\b(?:stderr|stdout)\b")
LOG_SWIFT_PRINT_RE = re.compile(r"\b(?:print|debugPrint|NSLog|os_log)\s*\(")

WINE_FREE_BOXES = frozenset({
    "abi", "bellows", "nibbler", "core", "window", "smelter",
    "tongs", "anvil", "casts", "forge", "tools",
})
WINE_INC_BAN_RE = re.compile(
    r"(?:^|/)(?:wine|bs_wine_|bs_drv_|darwin_msync|ntdll|windows\.h|winbase\.h|windef\.h|vulkan_win32\.h)"
)
WINE_SYM_BAN_RE = re.compile(r"^_(?:wine_|bs_wine_|bs_drv_|darwin_msync|ntdll_|pe_|vk_pe_)")

# [F-WINE-IN] Constitutional Gate #9 (Inbound): Wine talks strictly to Shopkeep Ingress
# (`bs_shopkeep_ingress.h`), `abi/`, and Bellows (VK diagnostics travel via VK_KIND_NIBBLER_EVENT).
WINE_IN_INC_BAN_RE = re.compile(
    r"(?:^|/)(?:p_[a-z0-9_]+\.h$|bs_forge|bs_core|bs_window|bs_surface_window|"
    r"bs_smelter|bs_tongs|bs_anvil|bs_cast|bs_shopkeep_host|bs_shopkeep_gdi|"
    r"bs_app_|bs_nibbler|bs_log|"
    r"Metal/|MetalFX/|AppKit/|QuartzCore/|GameController/|CoreHaptics/|IOSurface/|AudioToolbox/|AudioUnit/|CoreAudio/)"
)
WINE_IN_SYM_BAN_RE = re.compile(
    r"^_?(?:bs_core_|core_(?:sync|resource|shader|cmd|polish|display)_|"
    r"bs_window_|bs_surface_window_|bs_forge_|bs_host_|bs_shopkeep_host_|bs_gdi_window_|"
    r"bs_smelter_|bs_tongs_|bs_anvil_|bs_cast_|bs_nibbler_|bs_log_|bs_app_|p_)"
)
WINE_RETIRED_INGRESS_RE = re.compile(
    r"\b(?:BS_INGRESS_OP_VK_[A-Z0-9_]*|BS_INGRESS_OP_CORE_READBACK_TEX|BS_INGRESS_MAX_PAR_RECS|"
    r"bs_ingress_vk_[a-z0-9_]*|bs_ingress_readback_tex(?:_t)?|"
    r"BS_INGRESS_OP_(?:XESS|FSR|DLSS)_[A-Z0-9_]*)\b"
)

CTOR_CREATE_BAN_RE = re.compile(
    r"^_(?:bs_(?:core|window|surface_window|nibbler|smelter_ctx|tongs|anvil|cast_vol|forge|host|ingress_rt)_create|"
    r"core_(?:sync|resource|shader|cmd|polish|display)_create)$"
)
CTOR_DESTROY_BAN_RE = re.compile(
    r"^_(?:bs_(?:core|window|surface_window|nibbler|smelter_ctx|tongs|anvil|cast_vol|forge|host|ingress_rt)_destroy|"
    r"core_(?:sync|resource|shader|cmd|polish|display)_destroy)$"
)
CTOR_AUTH_OBJS = frozenset({
    "core_bs_core.o",
    "core_bs_core_command_diag.o",
    "casts_bs_cast_vol_plugin.o",
    "forge_bs_forge_contracts.o",
    "forge_bs_forge_cast_contracts.o",
})
PATRON_NO_COMPILE_SYM_RE = re.compile(
    r"(?:promote_allocas_to_ssa|sroa_byte_allocas|build_dom_tree|"
    r"clean_and_canonicalize_cfg|prune_unreachable_blocks|"
    r"run_scalar_opt|is_pure_air_call|run_agx_opt|"
    r"verify_entry_report|verify_entry|link_gfx_air_pair|"
    r"emit_metallib|emit_entry_bitcode|build_util_|"
    r"air_record_reject|air_record_ok|air_dump_reject_stats|air_format_reject_stats|"
    r"^_bs_smelter_(?:ctx_create|ctx_destroy|mod_create|mod_destroy|mod_ops_ptr|"
    r"mod_emit_metallib|mod_compile|mod_compile_gfx_pair|note_reject|"
    r"get_util_air|get_stats|dump_reject_stats|format_reject_stats)$)"
)
# [F-PATRON-CONTRACT] Constitutional Gates #4 & #10: Patrons & Kits must call Spine/Casts
# strictly through Forge doorway tables & Cast service vtables — zero direct C Spine/Cast symbols.
PATRON_DIRECT_SPINE_CAST_SYM_RE = re.compile(r"^_bs_(?:anvil|tongs|cast|smelter)_")

# [F-SCOPE-ONLY] Below Patrons, Core/Smelter/Tongs/Anvil/Casts/Forge/Shopkeep/ABI define ONLY
# dynamic Apple Metal hardware-generation scope bounds and callable primitives — zero hardcoded
# guest slots, guest utility names, guest BDA VA layouts, or guest-named strict env vars.
SCOPE_ONLY_BOXES = frozenset({
    "core", "smelter", "tongs", "anvil", "casts", "forge", "shopkeep",
})
SCOPE_ONLY_TOKEN_RE = re.compile(
    r"\b(?:BS_BIND_[A-Z0-9_]*|BS_BDA_[A-Z0-9_]*|BS_CORE_BDA_[A-Z0-9_]*|"
    r"BLACKSMITH_VK_STRICT|strict_vk|CORE_RES_BINDLESS_SLOTS|"
    r"CORE_SYNC_MAX_EVENTS|CORE_RES_MAX_BUFFERS|CORE_RES_MAX_TEXTURES|CORE_RES_MAX_SAMPLERS|"
    r"CORE_RES_CAPS_MAX_PSOS|CORE_RES_CAPS_MAX_CPSOS|CORE_RES_CAPS_MAX_DS|"
    r"CORE_HEAP_MAX_SLOTS|CORE_IO_MAX_FILES|CORE_ML_MAX_TENSORS|"
    r"CORE_ASSETS_MAX_RATE_MAPS|CORE_ASSETS_MAX_VIEW_POOLS|"
    r"CORE_SH_MAX_LIBS|CORE_SH_MAX_PSOS|CORE_SH_MAX_CPSOS|CORE_SH_MAX_DS|"
    r"CORE_SH_MAX_TILE_PSOS|CORE_SH_MAX_ML_PSOS|CORE_POLISH_MAX_FX|"
    r"bs_forge_slot_budget|bs_forge_slot_broker|bs_forge_slots|bs_forge_lookup_slots_v1|"
    r"BS_INGRESS_OP_(?:XESS|FSR|DLSS)_[A-Z0-9_]*|p_(?:xess|fsr|dlss)_service_v1(?:_t)?|"
    r"P_(?:XESS|FSR|DLSS)_(?:PATRON_ID|SERVICE_NAME)|"
    r"BS_INGRESS_OP_VK_[A-Z0-9_]*|BS_INGRESS_OP_CORE_READBACK_TEX|BS_INGRESS_MAX_PAR_RECS|"
    r"bs_ingress_vk_[a-z0-9_]*|bs_ingress_readback_tex(?:_t)?|"
    r"vs_vk|fs_vk|cs_vk|obj_vk|mesh_vk|rt_dispatch_vk|src_vk_inst)\b"
)
SMELTER_UTIL_HARDCODED_SLOT_RE = re.compile(
    r"(?:\bmake_buf_pm\s*\(\s*(?:19|2[0-9]|30)u?\b|\.location\s*=\s*(?:19|2[0-9]|30)u?\b)"
)


# =============================================================================
# Pure Verification Helpers (Tested by --self-test)
# =============================================================================


def check_domain_filenames_list(entries: list[tuple[str, str]]) -> list[str]:
    """Validate `(box, rel_path)` pairs against DOMAIN_FILENAME_RULES."""
    rule_map = {b: re.compile(p) for b, p in DOMAIN_FILENAME_RULES}
    errs = []
    for box, rel in entries:
        pat = rule_map.get(box)
        fn = os.path.basename(rel)
        if pat and not pat.match(fn):
            errs.append(f"  [F-NAME] {rel}: filename `{fn}` violates box `{box}` pattern `{pat.pattern}`")
    return errs


def parse_makefile_inc_vars(makefile_text: str) -> dict[str, set[str]]:
    """Parse and recursively expand all `INC_*` variables from Makefile text."""
    # Join backslash-continued lines
    joined = re.sub(r"\\\n[ \t]*", " ", makefile_text)
    raw_vars = {}
    for m in re.finditer(r"^(INC_[A-Z0-9_]+)[ \t]*:?=[ \t]*(.*)$", joined, re.M):
        raw_vars[m.group(1)] = m.group(2).strip()

    resolved: dict[str, set[str]] = {}

    def expand(name: str, seen: set[str]) -> set[str]:
        if name in resolved:
            return resolved[name]
        if name in seen or name not in raw_vars:
            return set()
        seen.add(name)
        val = raw_vars[name]
        dirs = set(re.findall(r"-I([^\s$]+)", val))
        for ref in re.findall(r"\$\((INC_[A-Z0-9_]+)\)", val):
            dirs |= expand(ref, seen)
        resolved[name] = dirs
        return dirs

    for k in raw_vars:
        expand(k, set())
    return resolved


def verify_inc_fences(inc_map: dict[str, set[str]], check_complete: bool = True) -> list[str]:
    errs = []
    fenced = set()
    for var_name, allowed in INC_FENCE_TABLE:
        fenced.add(var_name)
        if var_name not in inc_map:
            errs.append(f"  [F-INC] missing Makefile variable `{var_name}`")
            continue
        extra = sorted(inc_map[var_name] - allowed)
        if extra:
            errs.append(f"  [F-INC] {var_name} exposes forbidden include path(s): {extra}")
    if check_complete:
        unfenced = sorted(set(inc_map.keys()) - fenced - DEFERRED_OR_TEST_INC_VARS)
        for u in unfenced:
            errs.append(f"  [F-INC] unfenced Makefile variable `{u}` (add to INC_FENCE_TABLE in audit_c4_fences.py)")
    return errs


def verify_transitive_deps(box: str, src: str, dep_paths: set[str]) -> list[str]:
    pat = TRANSITIVE_DEP_BAN_TABLE.get(box)
    if not pat:
        return [f"  [F-DEP] unrecognized transitive-dep box `{box}` for `{src}`"]
    errs = []
    for d in sorted(dep_paths):
        norm = os.path.normpath(d).replace("\\", "/")
        if norm.startswith("/") or norm == src:
            continue
        if pat.search(norm):
            errs.append(f"  [F-DEP] {src} [box={box}]: forbidden transitive header `{norm}` (clang -MM)")
    return errs


def run_clang_mm_one(item: tuple[str, str, list[str], list[str]]) -> tuple[str, str, str, set[str]]:
    box, src, inc_dirs, extra_flags = item
    cc = "clang++" if src.endswith(".cpp") else "clang"
    cmd = [cc, "-arch", "arm64", "-MM"] + extra_flags + [f"-I{d}" for d in inc_dirs] + [src]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        return (box, src, r.stderr.strip(), set())
    txt = re.sub(r"\\\n", " ", r.stdout)
    deps = set(txt.split(":", 1)[1].split()) if ":" in txt else set()
    return (box, src, "", deps)


def verify_include_lines(box: str, rel: str, text: str) -> list[str]:
    ban_map = dict(INCLUDE_BAN_TABLE)
    pat = ban_map.get(box)
    if not pat:
        return []
    errs = []
    for ln_no, line in enumerate(text.splitlines(), 1):
        m = re.match(r'^[ \t]*#[ \t]*(?:include|import)[ \t]*[<"]([^>"]+)[>"]', line)
        if m and pat.search(m.group(1)):
            errs.append(f"  [F-HDR] {rel}:{ln_no}: forbidden include `{m.group(1)}` in box `{box}`")
    return errs


def classify_c4_obj_box(obj_basename: str) -> str:
    if obj_basename.startswith("core_"):
        return "core"
    if obj_basename.startswith("bs_window"):
        return "window"
    if obj_basename.startswith("nib_"):
        return "nibbler"
    if obj_basename.startswith("smelter_"):
        return "smelter"
    if obj_basename.startswith("kitspv_"):
        return "kit_spirv"
    if obj_basename.startswith("tongs_"):
        return "tongs"
    if obj_basename.startswith("anvil_"):
        return "anvil"
    if obj_basename.startswith(("casts_", "c_entry_")):
        return "casts"
    if obj_basename.startswith("forge_"):
        return "forge"
    if obj_basename.startswith("p_"):
        return "patrons"
    if obj_basename.startswith("bs_shopkeep_"):
        return "shopkeep"
    if obj_basename.startswith("tool_"):
        return "tools"
    return "UNKNOWN"


def _extract_objc_class(sym: str) -> str | None:
    if sym.startswith("_OBJC_CLASS_$_"):
        return sym[len("_OBJC_CLASS_$_"):]
    if sym.startswith("_OBJC_METACLASS_$_"):
        return sym[len("_OBJC_METACLASS_$_"):]
    return None


def is_fos_symbol_allowed(box: str, sym: str) -> bool:
    if sym in FOS_PURE_C_ALLOW:
        return True
    if box in ("smelter", "kit_spirv"):
        return sym in FOS_CPP_ABI_ALLOW
    if box == "core":
        if sym in FOS_CORE_EXACT_ALLOW or sym.startswith(FOS_OBJC_RUNTIME_PREFIXES):
            return True
        cls = _extract_objc_class(sym)
        if cls is not None:
            return cls.startswith("MTL") or cls in FOS_CORE_OBJC_CLASSES
        return False
    if box == "window":
        if sym == "_dispatch_sync":
            return True
        if sym.startswith(FOS_SWIFT_RUNTIME_PREFIXES) or sym.startswith(FOS_OBJC_RUNTIME_PREFIXES):
            return True
        if sym.startswith(FOS_WINDOW_C_PREFIXES):
            return True
        cls = _extract_objc_class(sym)
        if cls is not None:
            return (
                cls.startswith(("CA", "CH", "GC", "_Tt"))
                or cls in FOS_WINDOW_OBJC_CLASSES
            )
        return False
    return False


def verify_fos_allowlist(obj_name: str, nm_u_text: str, internal_defs: set[str]) -> list[str]:
    base = os.path.basename(obj_name)
    box = classify_c4_obj_box(base)
    if box == "UNKNOWN":
        return [f"  [F-OS] {obj_name}: unrecognized non-Bellows C4 object (cannot classify allowlist box)"]
    errs = []
    for ln in nm_u_text.splitlines():
        parts = ln.strip().split()
        sym = parts[-1] if parts else ""
        if not sym or sym in internal_defs:
            continue
        if not is_fos_symbol_allowed(box, sym):
            errs.append(
                f"  [F-OS] {obj_name} [box={box}]: unlisted external OS/runtime symbol `{sym}` "
                f"(route through bellows/)"
            )
    return errs


def classify_core_lane(obj_basename: str) -> str:
    if obj_basename == "core_bs_core.o":
        return "bs_core"
    for lane in ("core_sync", "core_resource", "core_shader", "core_command", "core_polish", "core_display"):
        if obj_basename.startswith("core_bs_" + lane):
            return lane
    return "UNKNOWN:" + obj_basename


def verify_core_lane_dag(obj_nm_g: dict[str, str]) -> list[str]:
    """Verify Core [A3] strict one-way lane DAG from `{obj_basename: nm_g_output}`."""
    defs: dict[str, tuple[str, str]] = {}
    uses: dict[str, list[tuple[str, str]]] = {}
    errs = []
    for base, out in sorted(obj_nm_g.items()):
        lane = classify_core_lane(base)
        if lane not in CORE_LANE_RANK:
            errs.append(f"  [F-A3] unrecognized Core object `{base}`")
            continue
        uses.setdefault(lane, [])
        for ln in out.splitlines():
            p = ln.split()
            if len(p) == 2 and p[0] == "U":
                uses[lane].append((base, p[1]))
            elif len(p) >= 3 and p[1] in ("T", "S", "D", "B"):
                defs[p[2]] = (lane, base)

    for src_lane, syms in sorted(uses.items()):
        for src_obj, sym in syms:
            if sym not in defs:
                continue
            dst_lane, dst_obj = defs[sym]
            if dst_lane == src_lane:
                continue
            if CORE_LANE_RANK[src_lane] <= CORE_LANE_RANK[dst_lane]:
                errs.append(
                    f"  [F-A3] illegal Core cross-lane edge {src_lane} ({src_obj}) -> "
                    f"{dst_lane} ({dst_obj}) via `{sym}`"
                )
    return errs


def verify_fw_symbols(label: str, nm_u_text: str, allowed_fws: set[str]) -> list[str]:
    errs = []
    for fw_name, pat in FW_PATTERNS:
        if fw_name not in allowed_fws and pat.search(nm_u_text):
            errs.append(f"  [F-FW] {label}: forbidden Apple framework/runtime `{fw_name}` (allowed: {sorted(allowed_fws)})")
    return errs


def verify_language_paths(rel_paths: list[str]) -> list[str]:
    errs = []
    for rel in sorted(rel_paths):
        if rel.endswith(".swift") and not rel.startswith(SWIFT_ALLOWED_DIRS):
            errs.append(f"  [F-SWIFT] {rel}: Swift file outside window/src/")
        elif rel.endswith(".m") and not rel.startswith(OBJC_M_ALLOWED_DIRS):
            errs.append(f"  [F-LANG] {rel}: Objective-C .m file outside core/src/")
        elif rel.endswith(".metal") and not rel.startswith(METAL_ALLOWED_DIRS):
            errs.append(f"  [F-LANG] {rel}: AOT .metal shader source outside core/shaders/")
        elif rel.endswith(".mm"):
            errs.append(f"  [F-LANG] {rel}: Objective-C++ .mm file forbidden in C4 production boxes")
        elif rel.endswith((".cpp", ".hpp")) and not rel.startswith(CPP_ALLOWED_PREFIXES):
            errs.append(f"  [F-LANG] {rel}: C++ file outside grandfathered smelter/ + kit_spirv/ + bs_bellows_mem_cpp.hpp")
    return errs


def run_retain_count_one(path: str, extra_inc: list[str] | None = None) -> tuple[str, int, str]:
    cmd = [
        "clang", "-arch", "arm64", "-std=c23", "-fno-objc-arc", "-fno-builtin",
        "--analyze", "-Xanalyzer", "-analyzer-output=text",
        "-Xanalyzer", "-analyzer-checker=osx.cocoa.RetainCount",
        "-Icore/include", "-Icore/contract", "-Icore/polish", "-Icore/src",
        "-Iabi", "-Inibbler/contract", "-Ibellows/contract",
    ]
    if extra_inc:
        cmd.extend(extra_inc)
    cmd.extend([path, "-o", "/dev/null"])
    r = subprocess.run(cmd, capture_output=True, text=True)
    return (path, r.returncode, r.stderr.strip())


def strip_comments_and_strings(text: str, strip_strings: bool = True) -> str:
    """Strip C/ObjC/C++/Swift comments (and optionally double-quoted strings) while preserving line numbers."""
    out: list[str] = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] != "\n":
                i += 1
        elif c == "/" and i + 1 < n and text[i + 1] == "*":
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                if text[i] == "\n":
                    out.append("\n")
                i += 1
            i += 2
        elif text[i : i + 3] == '"""':
            start = i
            i += 3
            while i + 2 < n and text[i : i + 3] != '"""':
                if strip_strings and text[i] == "\n":
                    out.append("\n")
                i += 1
            i += 3
            out.append('""' if strip_strings else text[start:i])
        elif c == '"':
            start = i
            i += 1
            while i < n and text[i] != '"':
                if text[i] == "\\" and i + 1 < n:
                    if strip_strings and text[i + 1] == "\n":
                        out.append("\n")
                    i += 2
                else:
                    if strip_strings and text[i] == "\n":
                        out.append("\n")
                    i += 1
            i += 1
            out.append('""' if strip_strings else text[start:i])
        else:
            out.append(c)
            i += 1
    return "".join(out)


def verify_sole_logger(box: str, rel: str, text: str) -> list[str]:
    """[F-LOG] Enforce Nibbler sole logger across all runtime boxes and ban retired BS_LOG_* repo-wide."""
    errs: list[str] = []
    no_comments = strip_comments_and_strings(text, strip_strings=False)
    for ln_no, line in enumerate(no_comments.splitlines(), 1):
        m_leg = LOG_LEGACY_BS_LOG_RE.search(line)
        if m_leg:
            errs.append(
                f"  [F-LOG] {rel}:{ln_no}: retired legacy logger `{m_leg.group(0)}` "
                f"in box `{box}` (use nibbler/contract/bs_nibbler.h bs_nibbler_fault*)"
            )
    if box not in LOG_RUNTIME_BOXES:
        return errs
    is_swift = rel.endswith(".swift")
    cleaned = strip_comments_and_strings(text)
    for ln_no, line in enumerate(cleaned.splitlines(), 1):
        m = (
            LOG_STDERR_CALL_RE.search(line)
            or LOG_DIRECT_CALL_RE.search(line)
            or LOG_STREAM_TOK_RE.search(line)
            or (LOG_SWIFT_PRINT_RE.search(line) if is_swift else None)
        )
        if m:
            errs.append(
                f"  [F-LOG] {rel}:{ln_no}: non-Nibbler log/stdio `{m.group(0).strip()}` "
                f"in runtime box `{box}` (use nibbler/contract/bs_nibbler.h bs_nibbler_fault*)"
            )
    return errs


def _patron_own_prefixes(patron_name: str) -> tuple[str, ...]:
    if patron_name == "overlay":
        return ("p_overlay_", "p_ovl_")
    return (f"p_{patron_name}_",)


def patron_owner_from_path(rel: str) -> str | None:
    parts = rel.replace("\\", "/").split("/")
    if len(parts) >= 2 and parts[0] == "patrons" and parts[1].startswith("patron_"):
        return parts[1][len("patron_") :]
    return None


def patron_owner_from_bin(bin_path: str) -> str | None:
    norm = bin_path.replace("\\", "/")
    m_bundle = re.search(r"/([A-Za-z0-9_]+)\.patron/Contents/MacOS/\1$", norm)
    if m_bundle:
        return m_bundle.group(1)
    base = os.path.basename(norm)
    if base.startswith("kitspv_p_"):
        rest = base[len("kitspv_p_") :]
        return rest.split("_", 1)[0]
    if base.startswith("p_entry_") and base.endswith(".o"):
        return base[len("p_entry_") : -2]
    if base.startswith("p_") and base.endswith(".dylib"):
        return base[2 : -len(".dylib")]
    if base.startswith("p_") and base.endswith(".o"):
        rest = base[2:]
        return rest.split("_", 1)[0]
    return None


def verify_patron_cross_includes(rel: str, text: str) -> list[str]:
    """[F-PATRON-X] Patrons may include peer Patrons strictly via `p_<peer>_contract.h`."""
    owner = patron_owner_from_path(rel)
    if not owner:
        return []
    own_prefixes = _patron_own_prefixes(owner)
    errs: list[str] = []
    for ln_no, line in enumerate(text.splitlines(), 1):
        m = re.match(r'^[ \t]*#[ \t]*(?:include|import)[ \t]*[<"]([^>"]+)[>"]', line)
        if not m:
            continue
        hdr = os.path.basename(m.group(1))
        if hdr.startswith("p_") and not hdr.startswith(own_prefixes) and not hdr.endswith("_contract.h"):
            errs.append(
                f"  [F-PATRON-X] {rel}:{ln_no}: Patron `{owner}` includes non-contract peer header `{m.group(1)}`"
            )
    return errs


def verify_patron_cross_symbols(bin_path: str, nm_u_text: str) -> list[str]:
    """[F-PATRON-X] Patrons must never import direct `_p_<other>_*` symbols from peer Patrons."""
    owner = patron_owner_from_bin(bin_path)
    if not owner:
        return []
    own_sym_prefixes = tuple("_" + p for p in _patron_own_prefixes(owner))
    errs: list[str] = []
    for ln in nm_u_text.splitlines():
        parts = ln.strip().split()
        sym = parts[-1] if parts else ""
        if sym.startswith("_p_") and not sym.startswith(own_sym_prefixes):
            errs.append(
                f"  [F-PATRON-X] {bin_path}: Patron `{owner}` directly imports peer Patron symbol `{sym}` "
                f"(use svc->lookup_service / resolve_capability)"
            )
    return errs


def verify_wine_free_source(box: str, rel: str, text: str) -> list[str]:
    """[F-WINE-OUT] Blacksmith boxes outside `shopkeep/` must never include Wine headers."""
    if box not in WINE_FREE_BOXES:
        return []
    errs: list[str] = []
    for ln_no, line in enumerate(text.splitlines(), 1):
        m = re.match(r'^[ \t]*#[ \t]*(?:include|import)[ \t]*[<"]([^>"]+)[>"]', line)
        if m and WINE_INC_BAN_RE.search(m.group(1)):
            errs.append(f"  [F-WINE-OUT] {rel}:{ln_no}: forbidden Wine/Win32 include `{m.group(1)}` in `{box}`")
    return errs


def verify_wine_free_symbols(obj_path: str, nm_u_text: str) -> list[str]:
    """[F-WINE-OUT] Blacksmith objects outside `shopkeep/` must never import Wine symbols."""
    base = os.path.basename(obj_path)
    if base.startswith("bs_shopkeep_"):
        return []
    errs: list[str] = []
    for ln in nm_u_text.splitlines():
        parts = ln.strip().split()
        sym = parts[-1] if parts else ""
        if sym and WINE_SYM_BAN_RE.match(sym):
            errs.append(f"  [F-WINE-OUT] {obj_path}: forbidden Wine symbol `{sym}` outside shopkeep/")
    return errs


def verify_wine_inbound_includes(rel: str, text: str) -> list[str]:
    """[F-WINE-IN] Wine sources/headers may include only Shopkeep ingress, abi/, and Bellows."""
    errs: list[str] = []
    norm_rel = rel.replace("\\", "/")
    for ln_no, line in enumerate(text.splitlines(), 1):
        m = re.match(r'^[ \t]*#[ \t]*(?:include|import)[ \t]*[<"]([^>"]+)[>"]', line)
        if m and WINE_IN_INC_BAN_RE.search(m.group(1)):
            errs.append(
                f"  [F-WINE-IN] {rel}:{ln_no}: forbidden direct Blacksmith/Patron/framework include `{m.group(1)}` "
                f"in wine/ (use shopkeep/ingress/include/bs_shopkeep_ingress.h or abi/)"
            )
        elif m and norm_rel == "wine/src/bs_wine_unixlib.c" and os.path.basename(m.group(1)) == "bs_abi_vk_wire.h":
            errs.append(
                f"  [F-WINE-IN] {rel}:{ln_no}: forbidden Vulkan wire include `{m.group(1)}` in bs_wine_unixlib.c "
                f"(route Vulkan through generic BS_INGRESS_OP_PATRON_CALL + ptr_mask)"
            )
    no_comments = strip_comments_and_strings(text, strip_strings=False)
    for ln_no, line in enumerate(no_comments.splitlines(), 1):
        m_ret = WINE_RETIRED_INGRESS_RE.search(line)
        if m_ret:
            errs.append(
                f"  [F-WINE-IN] {rel}:{ln_no}: retired per-Patron ingress token `{m_ret.group(0)}` in wine/ "
                f"(route through BS_INGRESS_OP_PATRON_BIND / BS_INGRESS_OP_PATRON_CALL)"
            )
    return errs


def verify_wine_inbound_symbols(obj_path: str, nm_u_text: str) -> list[str]:
    """[F-WINE-IN] Wine Mach-O/PE objects must never import direct Patron/Forge/Core/Spine/Window symbols."""
    errs: list[str] = []
    for ln in nm_u_text.splitlines():
        parts = ln.strip().split()
        sym = parts[-1] if parts else ""
        if sym and WINE_IN_SYM_BAN_RE.match(sym):
            errs.append(
                f"  [F-WINE-IN] {obj_path}: forbidden direct Blacksmith/Patron symbol `{sym}` in wine/ "
                f"(route through shopkeep/ingress)"
            )
    return errs


def verify_sole_constructor(obj_path: str, nm_u_text: str) -> list[str]:
    """[F-CTOR] Enforce Sole Constructor rule: box create/destroy strictly in Shopkeep & authorized factories."""
    base = os.path.basename(obj_path)
    if base.startswith("bs_shopkeep_") or base in CTOR_AUTH_OBJS:
        return []
    errs: list[str] = []
    for ln in nm_u_text.splitlines():
        parts = ln.strip().split()
        sym = parts[-1] if parts else ""
        if not sym:
            continue
        if CTOR_CREATE_BAN_RE.match(sym):
            errs.append(f"  [F-CTOR] {obj_path}: unauthorized box constructor `{sym}` outside shopkeep/")
        elif CTOR_DESTROY_BAN_RE.match(sym):
            errs.append(f"  [F-CTOR] {obj_path}: unauthorized box destructor `{sym}` outside shopkeep/")
    return errs


def verify_patron_no_compile(bin_path: str, nm_g_text: str) -> list[str]:
    """[F-NO-COMPILE] Constitutional Gate #6: zero shader compilation on Patrons or Kits."""
    errs: list[str] = []
    for ln in nm_g_text.splitlines():
        parts = ln.strip().split()
        sym = parts[-1] if parts else ""
        if sym and PATRON_NO_COMPILE_SYM_RE.search(sym):
            errs.append(
                f"  [F-NO-COMPILE] {bin_path}: Patron/Kit references or defines Smelter compiler pass/op `{sym}` "
                f"(submit uncompiled neutral ops via forge/contract/bs_forge_shader_contract.h)"
            )
    return errs


INLINE_MSL_INC_RE = re.compile(r"#\s*include\s*<metal_")


def verify_no_runtime_msl(rel: str, text: str) -> list[str]:
    """[F-NO-RUNTIME-MSL] Ban runtime newLibraryWithSource:, MTL4LibraryDescriptor, and inline `#include <metal_` repo-wide."""
    stripped = strip_comments_and_strings(text)
    no_comments = strip_comments_and_strings(text, strip_strings=False)
    errs: list[str] = []
    for ln_no, line in enumerate(stripped.splitlines(), 1):
        if "newLibraryWithSource" in line:
            errs.append(
                f"  [F-NO-RUNTIME-MSL] {rel}:{ln_no}: forbidden runtime `newLibraryWithSource:` "
                f"(use build-time AOT AIR .metallib + core_shader_new_air_lib / newLibraryWithData:)"
            )
        if "MTL4LibraryDescriptor" in line:
            errs.append(
                f"  [F-NO-RUNTIME-MSL] {rel}:{ln_no}: forbidden runtime `MTL4LibraryDescriptor` "
                f"(use build-time AOT AIR .metallib + core_shader_new_air_lib / newLibraryWithData:)"
            )
    for ln_no, line in enumerate(no_comments.splitlines(), 1):
        if INLINE_MSL_INC_RE.search(line):
            errs.append(
                f"  [F-NO-RUNTIME-MSL] {rel}:{ln_no}: forbidden inline MSL `#include <metal_*>` "
                f"(move shader source to core/shaders/bs_core_*.metal or <box>/tests/shaders/test_*.metal and compile offline to AIR .metallib)"
            )
    return errs


def verify_patron_contract_only(bin_path: str, nm_u_text: str) -> list[str]:
    """[F-PATRON-CONTRACT] Constitutional Gates #4 & #10: zero direct C Spine/Cast symbols in Patrons/Kits."""
    errs: list[str] = []
    for ln in nm_u_text.splitlines():
        parts = ln.strip().split()
        sym = parts[-1] if parts else ""
        if sym and PATRON_DIRECT_SPINE_CAST_SYM_RE.match(sym):
            errs.append(
                f"  [F-PATRON-CONTRACT] {bin_path}: Patron/Kit imports direct Spine/Cast symbol `{sym}` "
                f"(route strictly through Forge doorway tables or Cast service contracts)"
            )
    return errs


SHOPKEEP_PATRON_SYM_RE = re.compile(r"^_p_[a-z0-9_]+")


def verify_shopkeep_zero_patrons(bin_path: str, nm_g_text: str) -> list[str]:
    """[F-SHOPKEEP-PATRON] Hard plumbing wall: Blacksmith core/host/ingress/ICD binaries carry zero `_p_*` Patron symbols."""
    errs: list[str] = []
    for ln in nm_g_text.splitlines():
        parts = ln.strip().split()
        sym = parts[-1] if parts else ""
        if sym and SHOPKEEP_PATRON_SYM_RE.match(sym):
            errs.append(
                f"  [F-SHOPKEEP-PATRON] {bin_path}: Blacksmith binary references or defines Patron symbol `{sym}` "
                f"(load Patrons dynamically via bs_host_load_patrons_dir + bs_abi_patron_services.h)"
            )
    return errs


ZERO_PATRON_PATH_BAN_RE = re.compile(
    r"^(?:patrons(?:/|$)|build/patrons(?:/|$)|api_index/patrons\.md$|"
    r"build/libpatrons\.a$|build/libp_overlay(?:\.a|_client\.dylib)$|"
    r"build/libp_vk_kit_spirv\.a$|build/obj/(?:p_|kitspv_)[^/]+\.o$|"
    r"sdk/examples/overlay_[^/]+(?:/|$)|tools/bs_tool_smelter_corpus_bench\.c$|"
    r"wine/(?:xess|fsr|dlss)_pe(?:/|$)|wine/(?:include|src)/bs_pe_interop_bind\.(?:h|c)$|"
    r"scripts/sign_pe_authenticode\.py$|build/ngx_cert(?:/|$)|"
    r"build/obj/(?:pe|ec)_bs_(?:xess|fsr|nvngx|ngx|streamline|pe_interop)[^/]*\.o$|"
    r"build/(?:arm64ec/)?(?:libxess(?:_fg)?|amd_fidelityfx_vk|_nvngx|sl\.interposer)\.dll$|"
    r"shopkeep/runner/shelves/shelf_dxvk(?:/|$)|build/dxvk(?:/|$))"
)
ZERO_PATRON_MK_VAR_BAN_RE = re.compile(
    r"^(INC_PATRON_[A-Z0-9_]*|INC_VK_KIT_SPIRV(?:_PUB)?|INC_OVL_CLIENT|"
    r"INC_FORGE_PATRON|LIB_PATRONS|LIB_PATRON_OVERLAY|LIB_OVL_CLIENT|"
    r"LIB_VK_KIT_SPIRV|PATRON_NAMES|PATRON_BUNDLES|"
    r"INC_PE_(?:XESS|FSR|DLSS)|WINE_(?:EC_)?(?:XESS(?:_FG)?|FSR|NVNGX|SL)_DLL|"
    r"NGX_CERT_DIR|NGX_ROOT_CERT|DXVK_UPSTREAM_[A-Z0-9_]*)[ \t]*:?=",
    re.M,
)


def verify_zero_patrons_in_tree(repo_paths: list[str], makefile_text: str) -> list[str]:
    """[F-ZERO-PATRONS-IN-TREE] Hard-fail if any Patron source/build/SDK/Makefile artifact re-enters Blacksmith."""
    errs: list[str] = []
    for p in sorted(set(repo_paths)):
        norm = p.replace("\\", "/").lstrip("./")
        if ZERO_PATRON_PATH_BAN_RE.search(norm):
            errs.append(
                f"  [F-ZERO-PATRONS-IN-TREE] forbidden in-tree Patron artifact `{norm}` "
                f"(Patrons live in independent git repos built strictly against the Blacksmith SDK)"
            )
    for m in ZERO_PATRON_MK_VAR_BAN_RE.finditer(makefile_text):
        errs.append(
            f"  [F-ZERO-PATRONS-IN-TREE] forbidden Patron Makefile variable `{m.group(1)}` "
            f"(Blacksmith builds standalone with 0 in-tree Patrons)"
        )
    return errs


ZERO_APP_PATH_BAN_RE = re.compile(
    r"^(?:app(?:/|$)|build/Blacksmith\.app(?:/|$)|build/libbs_app\.a$|"
    r"build/obj/app_[^/]+\.o$|build/dist(?:/|$))"
)
ZERO_APP_MK_VAR_BAN_RE = re.compile(
    r"^(INC_APP|LIB_APP|APP_LIB_OBJS|APP_SWIFT_SRCS|APP_MAIN_OBJ|"
    r"APP_BUNDLE|APP_BIN|SWIFTFLAGS_APP|FW_APP|DIST_DMG|DIST_THIN_DMG)[ \t]*:?=",
    re.M,
)


def verify_zero_app_in_tree(repo_paths: list[str], makefile_text: str) -> list[str]:
    """[F-ZERO-APP-IN-TREE] Hard-fail if Blacksmith.app sources/artifacts/Makefile vars re-enter Blacksmith."""
    errs: list[str] = []
    for p in sorted(set(repo_paths)):
        norm = p.replace("\\", "/").lstrip("./")
        if ZERO_APP_PATH_BAN_RE.search(norm):
            errs.append(
                f"  [F-ZERO-APP-IN-TREE] forbidden in-tree App artifact `{norm}` "
                f"(BlacksmithApp lives in its own independent git repo linking blacksmith.bsmith)"
            )
    for m in ZERO_APP_MK_VAR_BAN_RE.finditer(makefile_text):
        errs.append(
            f"  [F-ZERO-APP-IN-TREE] forbidden App Makefile variable `{m.group(1)}` "
            f"(Blacksmith builds App-free .bsmith libraries + SDK payload + runtime dist)"
        )
    return errs


ZERO_SDK_PATH_BAN_RE = re.compile(
    r"^(?:sdk(?:/|$)|docs(?:/|$)|build/sdk(?:/|$)|"
    r"scripts/bs_pack_patron\.sh$|scripts/bs_patron_winegen\.py$|scripts/audit_sdk_docs\.py$)"
)
ZERO_SDK_MK_VAR_BAN_RE = re.compile(r"^(SDK_DIR|SDK_PREFIX)[ \t]*:?=", re.M)


def verify_zero_sdk_in_tree(repo_paths: list[str], makefile_text: str) -> list[str]:
    """[F-ZERO-SDK-IN-TREE] Hard-fail if standalone BlacksmithSDK sources/tools/docs re-enter Blacksmith.forge."""
    errs: list[str] = []
    for p in sorted(set(repo_paths)):
        norm = p.replace("\\", "/").lstrip("./")
        if ZERO_SDK_PATH_BAN_RE.search(norm):
            errs.append(
                f"  [F-ZERO-SDK-IN-TREE] forbidden in-tree SDK artifact `{norm}` "
                f"(BlacksmithSDK lives in its own independent git repo frumplethrall/Blacksmith.sdk)"
            )
    for m in ZERO_SDK_MK_VAR_BAN_RE.finditer(makefile_text):
        errs.append(
            f"  [F-ZERO-SDK-IN-TREE] forbidden SDK Makefile variable `{m.group(1)}` "
            f"(Blacksmith.forge builds sdk-payload only; BlacksmithSDK packages the SDK)"
        )
    return errs


ZERO_VINEYARD_PATH_BAN_RE = re.compile(
    r"^(?:wine/drv(?:/|$)|wine/msync(?:/|$)|scripts/build_lsteamclient\.sh$|"
    r"shopkeep/runner/shelves/shelf_wine1123(?:/|$)|build/runtime/bin/drv(?:/|$)|"
    r"build/libbs_darwin_msync\.a$|build/obj/(?:bs_drv_|wineblacksmith_|darwin_msync))"
)
ZERO_VINEYARD_MK_VAR_BAN_RE = re.compile(
    r"^(INC_WINEDRV|WINE_DRV_SO|WINE_DRV_OBJS|CFLAGS_WINEDRV|LIB_MSYNC)[ \t]*:?=", re.M
)


def verify_zero_vineyard_in_tree(repo_paths: list[str], makefile_text: str) -> list[str]:
    """[F-ZERO-VINEYARD-IN-TREE] Hard-fail if LGPL Wine Vineyard sources/artifacts re-enter Blacksmith.forge."""
    errs: list[str] = []
    for p in sorted(set(repo_paths)):
        norm = p.replace("\\", "/").lstrip("./")
        if ZERO_VINEYARD_PATH_BAN_RE.search(norm):
            errs.append(
                f"  [F-ZERO-VINEYARD-IN-TREE] forbidden in-tree Vineyard LGPL artifact `{norm}` "
                f"(Wine driver, msync, lsteamclient, and shelf_wine1123 live in frumplethrall/Blacksmith.vineyard)"
            )
    for m in ZERO_VINEYARD_MK_VAR_BAN_RE.finditer(makefile_text):
        errs.append(
            f"  [F-ZERO-VINEYARD-IN-TREE] forbidden Vineyard Makefile variable `{m.group(1)}` "
            f"(Blacksmith.forge stays pure PolyForm-Strict-1.0.0; Vineyard builds Wine driver/msync out-of-tree)"
        )
    return errs


def verify_scope_only_source(box: str, rel: str, text: str) -> list[str]:
    """[F-SCOPE-ONLY] Ban guest binding slots, guest util names, guest BDA layouts, and retired slot-broker refs below Patrons."""
    is_abi_checked = (box == "abi" and os.path.basename(rel) != "bs_abi_vk_wire.h")
    if box not in SCOPE_ONLY_BOXES and not is_abi_checked:
        return []
    no_comments = strip_comments_and_strings(text, strip_strings=False)
    errs: list[str] = []
    check_smelter_slots = rel.startswith("smelter/src/bs_smelter_utils_")
    for ln_no, line in enumerate(no_comments.splitlines(), 1):
        m = SCOPE_ONLY_TOKEN_RE.search(line)
        if m:
            errs.append(
                f"  [F-SCOPE-ONLY] {rel}:{ln_no}: forbidden guest-specific token `{m.group(0)}` in `{box}` "
                f"(keep guest slots/names/BDA layouts strictly inside patrons/patron_<name>/ or abi/bs_abi_vk_wire.h)"
            )
        if check_smelter_slots:
            sm = SMELTER_UTIL_HARDCODED_SLOT_RE.search(line)
            if sm:
                errs.append(
                    f"  [F-SCOPE-ONLY] {rel}:{ln_no}: hardcoded high buffer slot `{sm.group(0)}` in Smelter utility "
                    f"(parameterize via util_buf_slot(cfg, idx))"
                )
    return errs


# =============================================================================
# Live Tree Runners
# =============================================================================


def audit_live_tree() -> tuple[list[str], dict[str, int]]:
    errs: list[str] = []
    stats: dict[str, int] = {}

    # (a) 14-Box Domain Filename Law + (b) Live `#include` Closure + (f) Language Policy
    fn_entries: list[tuple[str, str]] = []
    lang_paths: list[str] = []
    for box, _ in DOMAIN_FILENAME_RULES:
        if not os.path.isdir(box):
            errs.append(f"  [F-NAME] missing box directory `{box}`")
            continue
        for dp, dns, fns in os.walk(box):
            dns[:] = sorted(d for d in dns if d not in ("tests", "build", "__pycache__"))
            for fn in sorted(fns):
                rel = os.path.join(dp, fn).replace("\\", "/")
                if fn.endswith(FILENAME_EXTS):
                    fn_entries.append((box, rel))
                    lang_paths.append(rel)
                if fn.endswith((".c", ".h", ".m", ".mm", ".cpp", ".hpp")):
                    raw = open(rel, encoding="utf-8", errors="replace").read()
                    errs.extend(verify_include_lines(box, rel, raw))
                    errs.extend(verify_sole_logger(box, rel, raw))
                    errs.extend(verify_patron_cross_includes(rel, raw))
                    errs.extend(verify_wine_free_source(box, rel, raw))
                    errs.extend(verify_no_runtime_msl(rel, raw))
                    errs.extend(verify_scope_only_source(box, rel, raw))
                elif fn.endswith(".swift"):
                    raw = open(rel, encoding="utf-8", errors="replace").read()
                    errs.extend(verify_sole_logger(box, rel, raw))
                    errs.extend(verify_no_runtime_msl(rel, raw))
                    errs.extend(verify_scope_only_source(box, rel, raw))

    # [F-NO-RUNTIME-MSL] Repo-wide lock across all test suites (incl. core/tests/) and wine/
    msl_extra_roots = [b for b, _ in DOMAIN_FILENAME_RULES] + ["wine"]
    for root in msl_extra_roots:
        if not os.path.isdir(root):
            continue
        is_non_box = root == "wine"
        for dp, dns, fns in os.walk(root):
            dns[:] = sorted(d for d in dns if d not in ("build", "__pycache__"))
            rel_dp = dp.replace("\\", "/")
            if not is_non_box and "/tests" not in ("/" + rel_dp) and not rel_dp.endswith("/tests"):
                continue
            for fn in sorted(fns):
                if fn.endswith((".c", ".h", ".m", ".mm", ".cpp", ".hpp", ".swift")):
                    rel = os.path.join(dp, fn).replace("\\", "/")
                    raw = open(rel, encoding="utf-8", errors="replace").read()
                    errs.extend(verify_no_runtime_msl(rel, raw))

    if len(fn_entries) < 200:
        errs.append(f"  [F-NAME] vacuous filename check ({len(fn_entries)} files)")
    errs.extend(check_domain_filenames_list(fn_entries))
    errs.extend(verify_language_paths(lang_paths))
    stats["prod_files"] = len(fn_entries)
    stats["swift_files"] = sum(1 for p in lang_paths if p.endswith(".swift"))

    # (b) Makefile `-I` Fences + Parallel Transitive `clang -MM` Header Closure
    mk_text = open("Makefile", encoding="utf-8").read()
    inc_map = parse_makefile_inc_vars(mk_text)
    errs.extend(verify_inc_fences(inc_map, check_complete=True))
    stats["inc_fences"] = len(INC_FENCE_TABLE)

    mm_specs: list[tuple[str, str, list[str], list[str]]] = [
        ("bellows",      "INC_BELLOWS",          sorted(glob.glob("bellows/src/*.c")), ["-std=c23"]),
        ("nibbler",      "INC_NIBBLER",          sorted(glob.glob("nibbler/src/*.c")), ["-std=c23"]),
        ("core",         "INC_CORE",             sorted(glob.glob("core/src/*.c") + glob.glob("core/polish/*.c")), ["-std=c23", "-Icore/polish"]),
        ("core",         "INC_CORE",             sorted(glob.glob("core/src/*.m")), ["-std=c23", "-fno-objc-arc", "-Icore/polish"]),
        ("smelter",      "INC_SMELTER",          sorted(glob.glob("smelter/src/*.cpp")), ["-std=c++20"]),
        ("tongs",        "INC_TONGS",            sorted(glob.glob("tongs/src/*.c")), ["-std=c23"]),
        ("anvil",        "INC_ANVIL",            sorted(glob.glob("anvil/src/*.c")), ["-std=c23"]),
        ("casts_core",   "INC_CASTS",            ["casts/src/bs_cast_vol.c"], ["-std=c23"]),
        ("casts_plugin", "INC_CASTS",            [p for p in ("casts/src/bs_cast_vol_plugin.c", "casts/src/bs_cast_entry.c") if os.path.isfile(p)], ["-std=c23", "-Iforge/contract"]),
        ("forge",        "INC_FORGE",            sorted(glob.glob("forge/src/*.c")), ["-std=c23", "-Ismelter/contract", "-Itongs/contract", "-Ianvil/contract", "-Icasts/contract"]),
        ("shopkeep",     "INC_SHOPKEEP_RUNNER",  sorted(glob.glob("shopkeep/runner/src/*.c")), ["-std=c23"]),
        ("shopkeep",     "INC_FORGE_HOST",       sorted(glob.glob("shopkeep/host/src/*.c")), ["-std=c23"]),
        ("shopkeep",     "INC_FORGE_INGRESS",    sorted(glob.glob("shopkeep/ingress/src/*.c")), ["-std=c23"]),
        ("tools_runner", "INC_SHOPKEEP_RUNNER",  ["tools/bs_tool_shopkeep_runner.c"],      ["-std=c23"]),
        ("wine_unixlib", "INC_WINE_UNIXLIB",     ["wine/src/bs_wine_unixlib.c"], ["-std=c23"]),
    ]
    mm_jobs = [
        (box, src, sorted(inc_map.get(inc_var, set())), extra)
        for box, inc_var, srcs, extra in mm_specs
        for src in srcs
    ]
    if len(mm_jobs) < 100:
        errs.append(f"  [F-DEP] vacuous clang -MM closure scan (expected >=100 C4 TUs, found {len(mm_jobs)})")
    workers = min(8, os.cpu_count() or 4)
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as ex:
        for box, src, mm_err, deps in ex.map(run_clang_mm_one, mm_jobs):
            if mm_err:
                errs.append(f"  [F-DEP] {src}: clang -MM failed: {mm_err}")
            else:
                errs.extend(verify_transitive_deps(box, src, deps))
    stats["mm_tus"] = len(mm_jobs)

    # (c) Universal Bellows F-OS Strict Per-Box Allowlist across ALL non-Bellows, non-Wine C4 `.o` files
    all_objs = sorted(glob.glob("build/obj/*.o"))
    c4_plus_bellows_objs = [
        o for o in all_objs
        if not os.path.basename(o).startswith(WINE_OBJ_PREFIXES)
    ]
    internal_defs: set[str] = set()
    for o in c4_plus_bellows_objs:
        nm_def = subprocess.check_output(["nm", "-gU", o], text=True)
        for ln in nm_def.splitlines():
            parts = ln.split()
            if len(parts) >= 3:
                internal_defs.add(parts[2])
                if LOG_LEGACY_BS_LOG_SYM_RE.search(parts[2]):
                    errs.append(
                        f"  [F-LOG] {o}: forbidden retired legacy logger definition `{parts[2]}` "
                        f"(use nibbler/contract/bs_nibbler.h bs_nibbler_fault*)"
                    )
    c4_fos_objs = [
        o for o in all_objs
        if not os.path.basename(o).startswith(WINE_OR_BELLOWS_OBJ_PREFIXES)
    ]
    if len(c4_fos_objs) < 95:
        errs.append(f"  [F-OS] vacuous object check (expected >=95 non-Bellows C4 objs, found {len(c4_fos_objs)})")
    for o in c4_fos_objs:
        nm_u = subprocess.check_output(["nm", "-u", o], text=True)
        errs.extend(verify_fos_allowlist(o, nm_u, internal_defs))
        errs.extend(verify_patron_cross_symbols(o, nm_u))
        errs.extend(verify_wine_free_symbols(o, nm_u))
        errs.extend(verify_sole_constructor(o, nm_u))
        box = classify_c4_obj_box(os.path.basename(o))
        if LOG_LEGACY_BS_LOG_SYM_RE.search(nm_u):
            errs.append(
                f"  [F-LOG] {o} [box={box}]: forbidden retired `_bs_log_*` import "
                f"(use nibbler/contract/bs_nibbler.h bs_nibbler_fault*)"
            )
        if box in LOG_RUNTIME_BOXES and re.search(r"\b_bs_os_stdout_printf\b", nm_u):
            errs.append(
                f"  [F-LOG] {o} [box={box}]: forbidden `_bs_os_stdout_printf` in runtime box "
                f"(use nibbler/contract/bs_nibbler.h bs_nibbler_fault*)"
            )
        if box in ("patrons", "kit_spirv"):
            errs.extend(verify_patron_contract_only(o, nm_u))
            nm_g = subprocess.check_output(["nm", "-g", o], text=True)
            errs.extend(verify_patron_no_compile(o, nm_g))
    for o in [p for p in c4_plus_bellows_objs if os.path.basename(p).startswith("bellows_")]:
        nm_u = subprocess.check_output(["nm", "-u", o], text=True)
        errs.extend(verify_wine_free_symbols(o, nm_u))
        errs.extend(verify_sole_constructor(o, nm_u))
        if LOG_LEGACY_BS_LOG_SYM_RE.search(nm_u):
            errs.append(f"  [F-LOG] {o} [box=bellows]: forbidden retired `_bs_log_*` import")
    stats["fos_objs"] = len(c4_fos_objs)

    # (h-wine) [F-WINE-IN] Wine -> Shopkeep-only inbound source + Mach-O/PE binary fence
    wine_files: list[str] = []
    for dp, dns, fns in os.walk("wine"):
        dns[:] = sorted(d for d in dns if d not in ("tests", "build", "__pycache__"))
        for fn in sorted(fns):
            if fn.endswith((".c", ".h", ".m", ".mm", ".cpp", ".hpp")):
                rel = os.path.join(dp, fn).replace("\\", "/")
                wine_files.append(rel)
                raw = open(rel, encoding="utf-8", errors="replace").read()
                errs.extend(verify_wine_inbound_includes(rel, raw))
                errs.extend(verify_sole_logger("wine", rel, raw))
    if len(wine_files) < 35:
        errs.append(f"  [F-WINE-IN] vacuous wine/ source scan (expected >=35 files, found {len(wine_files)})")
    wine_macho_objs = [
        o for o in all_objs
        if os.path.basename(o).startswith(("bs_wine_", "icd_"))
    ]
    if len(wine_macho_objs) < 18:
        errs.append(f"  [F-WINE-IN] vacuous Wine Mach-O scan (expected >=18 objs, found {len(wine_macho_objs)})")
    wine_obj_checked = 0
    for o in wine_macho_objs:
        nm_u = subprocess.check_output(["nm", "-u", o], text=True)
        errs.extend(verify_wine_inbound_symbols(o, nm_u))
        wine_obj_checked += 1
    mingw64_nm = os.environ.get("MINGW64_NM") or shutil.which("x86_64-w64-mingw32-nm") or ""
    if mingw64_nm and os.path.isfile(mingw64_nm):
        for o in [p for p in all_objs if os.path.basename(p).startswith("pe_")]:
            nm_u = subprocess.check_output([mingw64_nm, "-u", o], text=True)
            errs.extend(verify_wine_inbound_symbols(o, nm_u))
            wine_obj_checked += 1
    mingw32_nm = os.environ.get("MINGW32_NM") or shutil.which("i686-w64-mingw32-nm") or ""
    if mingw32_nm and os.path.isfile(mingw32_nm):
        for o in [p for p in all_objs if os.path.basename(p).startswith("pe32_")]:
            nm_u = subprocess.check_output([mingw32_nm, "-u", o], text=True)
            errs.extend(verify_wine_inbound_symbols(o, nm_u))
            wine_obj_checked += 1
    ec_nm = os.environ.get("MINGW_ARM64EC_NM") or shutil.which("arm64ec-w64-mingw32-nm") or ""
    if ec_nm and os.path.isfile(ec_nm):
        for o in [p for p in all_objs if os.path.basename(p).startswith("ec_")]:
            nm_u = subprocess.check_output([ec_nm, "-u", o], text=True)
            errs.extend(verify_wine_inbound_symbols(o, nm_u))
            wine_obj_checked += 1
    stats["wine_in_files"] = len(wine_files)
    stats["wine_in_objs"] = wine_obj_checked

    # (d) Core Internal One-Way Lane DAG [A3]
    core_objs = sorted(glob.glob("build/obj/core_bs_core*.o"))
    if len(core_objs) < 41:
        errs.append(f"  [F-A3] vacuous Core lane check (expected >=41 objs, found {len(core_objs)})")
    core_nm_g = {
        os.path.basename(o): subprocess.check_output(["nm", "-g", o], text=True)
        for o in core_objs
    }
    errs.extend(verify_core_lane_dag(core_nm_g))
    stats["core_objs"] = len(core_objs)

    # (e) Zero-Patrons-In-Tree, Kit-Only SPIR-V & Hard Plumbing Wall Fences
    for host_bin in ("build/libbs_smelter.a", "build/blacksmith.bsmith"):
        if not os.path.exists(host_bin):
            errs.append(f"  [F-SPIRV] missing `{host_bin}`")
            continue
        nm_all = subprocess.check_output(["nm", "-g", host_bin], text=True)
        for ln in nm_all.splitlines():
            if re.search(r"p_vk_kit_spirv|spv_parse|spv_lower", ln, re.IGNORECASE):
                errs.append(f"  [F-SPIRV] {host_bin}: leaked SPIR-V/Kit symbol `{ln.strip()}`")

    for sk_bin in (
        "build/libbs_host.a",
        "build/libbs_ingress.a",
        "build/blacksmith.bsmith",
        "build/bs_forge_ingress.so",
        "build/blacksmith_vk_icd.bsmith",
    ):
        if not os.path.exists(sk_bin):
            errs.append(f"  [F-SHOPKEEP-PATRON] missing `{sk_bin}`")
            continue
        nm_all = subprocess.check_output(["nm", "-g", sk_bin], text=True)
        errs.extend(verify_shopkeep_zero_patrons(sk_bin, nm_all))

    patron_probe_paths: list[str] = []
    for fixed_p in (
        "patrons", "build/patrons", "api_index/patrons.md", "tools/bs_tool_smelter_corpus_bench.c",
        "wine/xess_pe", "wine/fsr_pe", "wine/dlss_pe",
        "wine/include/bs_pe_interop_bind.h", "wine/src/bs_pe_interop_bind.c",
        "scripts/sign_pe_authenticode.py", "build/ngx_cert",
        "shopkeep/runner/shelves/shelf_dxvk", "build/dxvk",
    ):
        if os.path.exists(fixed_p):
            patron_probe_paths.append(fixed_p)
    for pat in (
        "build/libpatrons*",
        "build/libp_*",
        "build/obj/p_*.o",
        "build/obj/kitspv_*.o",
        "build/obj/pe_bs_xess*.o",
        "build/obj/ec_bs_xess*.o",
        "build/obj/pe_bs_fsr*.o",
        "build/obj/ec_bs_fsr*.o",
        "build/obj/pe_bs_nvngx*.o",
        "build/obj/ec_bs_nvngx*.o",
        "build/obj/pe_bs_ngx*.o",
        "build/obj/ec_bs_ngx*.o",
        "build/obj/pe_bs_streamline*.o",
        "build/obj/ec_bs_streamline*.o",
        "build/obj/pe_bs_pe_interop*.o",
        "build/obj/ec_bs_pe_interop*.o",
        "build/libxess*.dll",
        "build/arm64ec/libxess*.dll",
        "build/amd_fidelityfx_vk.dll",
        "build/arm64ec/amd_fidelityfx_vk.dll",
        "build/_nvngx.dll",
        "build/arm64ec/_nvngx.dll",
        "build/sl.interposer.dll",
        "build/arm64ec/sl.interposer.dll",
        "sdk/examples/overlay_*",
    ):
        patron_probe_paths.extend(glob.glob(pat))
    errs.extend(verify_zero_patrons_in_tree(patron_probe_paths, mk_text))

    app_probe_paths: list[str] = []
    for fixed_a in ("app", "build/Blacksmith.app", "build/libbs_app.a", "build/dist"):
        if os.path.exists(fixed_a):
            app_probe_paths.append(fixed_a)
    app_probe_paths.extend(glob.glob("build/obj/app_*.o"))
    errs.extend(verify_zero_app_in_tree(app_probe_paths, mk_text))

    sdk_probe_paths: list[str] = []
    for fixed_s in (
        "sdk", "docs", "build/sdk",
        "scripts/bs_pack_patron.sh", "scripts/bs_patron_winegen.py", "scripts/audit_sdk_docs.py",
    ):
        if os.path.exists(fixed_s):
            sdk_probe_paths.append(fixed_s)
    errs.extend(verify_zero_sdk_in_tree(sdk_probe_paths, mk_text))

    vineyard_probe_paths: list[str] = []
    for fixed_v in (
        "wine/drv", "wine/msync", "scripts/build_lsteamclient.sh",
        "shopkeep/runner/shelves/shelf_wine1123", "build/runtime/bin/drv",
        "build/libbs_darwin_msync.a",
    ):
        if os.path.exists(fixed_v):
            vineyard_probe_paths.append(fixed_v)
    for pat in ("build/obj/bs_drv_*.o", "build/obj/wineblacksmith_*.o", "build/obj/darwin_msync.o"):
        vineyard_probe_paths.extend(glob.glob(pat))
    errs.extend(verify_zero_vineyard_in_tree(vineyard_probe_paths, mk_text))

    # (f) Framework Ownership (`F-FW`) across archives, Core lanes, and zero-framework dylibs
    for lib_path, allowed_fws in ARCHIVE_FW_FENCES:
        if not os.path.exists(lib_path):
            errs.append(f"  [F-FW] missing `{lib_path}`")
            continue
        nm_u = subprocess.check_output(["nm", "-u", lib_path], text=True)
        errs.extend(verify_fw_symbols(lib_path, nm_u, allowed_fws))

    for lane_name, glob_pat, allowed_fws in CORE_LANE_FW_FENCES:
        objs = sorted(glob.glob(glob_pat))
        if not objs:
            errs.append(f"  [F-FW] missing Core lane objs for `{lane_name}` (`{glob_pat}`)")
            continue
        nm_u = "\n".join(subprocess.check_output(["nm", "-u", o], text=True) for o in objs)
        errs.extend(verify_fw_symbols(f"core/{lane_name}", nm_u, allowed_fws))

    for dylib in DYLIB_ZERO_FW_FENCES:
        if not os.path.exists(dylib):
            errs.append(f"  [F-FW] missing `{dylib}`")
            continue
        otool_out = subprocess.check_output(["otool", "-L", dylib], text=True).splitlines()[1:]
        fws = [ln.strip().split()[0] for ln in otool_out if "/Frameworks/" in ln]
        if fws:
            errs.append(f"  [F-FW] {dylib}: unexpected Apple framework linkage: {fws}")

    # (g) Parallel Core `.m` Static Analysis (`osx.cocoa.RetainCount`)
    core_m = sorted(glob.glob("core/src/bs_core*.m"))
    if len(core_m) < 32:
        errs.append(f"  [F-MRC] vacuous RetainCount scan (expected >=32 core/src/bs_core*.m, found {len(core_m)})")
    workers = min(8, os.cpu_count() or 4)
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as ex:
        for path, rc, stderr in ex.map(run_retain_count_one, core_m):
            if rc != 0 or "warning:" in stderr or "error:" in stderr:
                errs.append(f"  [F-MRC] {path}: Clang RetainCount finding (rc={rc}):\n{stderr}")
    stats["core_m_files"] = len(core_m)

    return errs, stats


# =============================================================================
# Positive + Negative Self-Tests (--self-test)
# =============================================================================


def run_self_test() -> int:
    failures: list[str] = []

    def expect(cond: bool, msg: str):
        if not cond:
            failures.append(msg)

    # 1. Domain Filename Law
    expect(check_domain_filenames_list([("bellows", "bellows/src/bs_bellows_os_fs.c"), ("casts", "casts/src/bs_cast_vol.c")]) == [],
           "1a: valid domain filenames falsely rejected")
    expect(any("[F-NAME]" in e for e in check_domain_filenames_list([("bellows", "bellows/src/bs_os_fs.c")])),
           "1b: unprefixed bellows filename missed")
    expect(any("[F-NAME]" in e for e in check_domain_filenames_list([("casts", "casts/src/p_vol.c")])),
           "1c: non-bs_cast_* filename inside casts/ missed")

    # 2. `-I` Fence Expansion & Completeness
    fake_mk = (
        "INC_ABI := -Iabi\n"
        "INC_BELLOWS := -Ibellows/contract $(INC_ABI)\n"
        "INC_NIBBLER := -Inibbler/contract $(INC_BELLOWS)\n"
        "INC_CORE_CONTRACT := -Icore/contract $(INC_ABI)\n"
        "INC_CORE := -Icore/include $(INC_CORE_CONTRACT) $(INC_NIBBLER)\n"
        "INC_FORGE := -Iforge/contract -Iforge/include $(INC_CORE)\n"
        "INC_CASTS := -Icasts/contract $(INC_FORGE)\n"
        "INC_STRAY_NEW := -Icore/src\n"
    )
    inc_bad = parse_makefile_inc_vars(fake_mk)
    inc_errs = verify_inc_fences(inc_bad, check_complete=True)
    expect(any("INC_CASTS" in e and "core/contract" in e for e in inc_errs),
           "2a: leaked -Icore/contract into INC_CASTS missed")
    expect(any("INC_STRAY_NEW" in e and "unfenced" in e for e in inc_errs),
           "2b: unfenced new Makefile INC_* var missed")

    # 3. Direct `#include` & Transitive `clang -MM` Closure Fences
    expect(any("[F-HDR]" in e for e in verify_include_lines("casts", "casts/src/x.c", '#include "bs_core_resource_contract.h"\n')),
           "3a: Cast including Core contract missed")
    expect(any("[F-HDR]" in e for e in verify_include_lines("forge", "forge/src/x.c", '#include "bs_shopkeep_host.h"\n')),
           "3b: Forge including Shopkeep host missed")
    expect(any("[F-HDR]" in e for e in verify_include_lines("core", "core/src/x.m", '#import <AppKit/AppKit.h>\n')),
           "3c: Core importing AppKit missed")
    expect(verify_include_lines("shopkeep", "shopkeep/host/src/x.c", '#include "bs_forge_resource_contract.h"\n') == [],
           "3d: legal Shopkeep -> Forge contract falsely rejected")
    expect(any("[F-DEP]" in e and "core/contract/bs_core_resource_contract.h" in e
               for e in verify_transitive_deps("tongs", "tongs/src/bs_tongs.c", {"core/contract/bs_core_memory_contract.h", "core/contract/bs_core_resource_contract.h"})),
           "3f: transitive core_resource_contract leak into tongs missed")
    expect(verify_transitive_deps("casts_core", "casts/src/bs_cast_vol.c", {"abi/bs_abi_handles.h", "anvil/contract/bs_anvil_cast_contract.h"}) == [],
           "3g: legal casts_core transitive closure falsely rejected")
    expect(any("[F-DEP]" in e and "core/include/bs_core.h" in e
               for e in verify_transitive_deps("anvil", "anvil/src/bs_anvil.c", {"core/include/bs_core.h"})),
           "3h: transitive bs_core.h leak into anvil missed")
    expect(any("[F-DEP]" in e and "forge/include/bs_forge.h" in e
               for e in verify_transitive_deps("casts_plugin", "casts/src/bs_cast_vol_plugin.c", {"forge/include/bs_forge.h"})),
           "3i: transitive forge/include/bs_forge.h leak into casts_plugin missed")
    expect(any("[F-DEP]" in e and "window/include/bs_window.h" in e
               for e in verify_transitive_deps("forge", "forge/src/bs_forge_host.c", {"window/include/bs_window.h"})),
           "3j: transitive window/include/bs_window.h leak into forge missed")
    expect(verify_include_lines("abi", "abi/bs_abi_vk_wire.h", '#include "bs_abi_gpu_wire.h"\n') == [],
           "3l1: legal sibling abi/ include falsely rejected")
    expect(any("[F-HDR]" in e for e in verify_include_lines("abi", "abi/bs_abi_vk_wire.h", '#include "bs_core_abi.h"\n')),
           "3l2: non-abi include inside abi/ missed")
    expect(verify_include_lines("shopkeep", "shopkeep/runner/src/bs_shopkeep_cap_check.c", '#include "bs_shopkeep_patron_manifest.h"\n') == [],
           "3m1: legal shopkeep runner manifest header falsely rejected")
    expect(any("[F-HDR]" in e for e in verify_include_lines("shopkeep", "shopkeep/runner/src/bs_shopkeep_cap_check.c", '#include "bs_app_installer.h"\n')),
           "3m2: forbidden shopkeep -> bs_app_installer.h missed")

    # 4. Universal F-OS Strict Per-Box Allowlist
    fake_internal = {"_bs_ipc_listen", "_bs_os_uptime_ns", "_bs_os_exit", "_bs_os_stdout_printf"}
    expect(any("[F-OS]" in e and "_socket" in e for e in verify_fos_allowlist("build/obj/p_fake.o", "                 U _socket\n", fake_internal)),
           "4a: direct _socket in patrons missed")
    expect(any("[F-OS]" in e and "_gettimeofday" in e for e in verify_fos_allowlist("build/obj/p_fake.o", "                 U _gettimeofday\n                 U _mprotect\n", fake_internal)),
           "4b: unlisted OS syscall _gettimeofday/_mprotect missed by allowlist")
    expect(any("[F-OS]" in e and "_dispatch_queue_create" in e for e in verify_fos_allowlist("build/obj/bs_shopkeep_fake.o", "                 U _dispatch_queue_create\n", fake_internal)),
           "4c: GCD _dispatch_queue_create in shopkeep missed")
    expect(any("[F-OS]" in e and "_CACurrentMediaTime" in e for e in verify_fos_allowlist("build/obj/core_bs_core_fake.o", "                 U _CACurrentMediaTime\n", fake_internal)),
           "4d1: _CACurrentMediaTime in core missed")
    expect(any("[F-OS]" in e and "NSFileManager" in e for e in verify_fos_allowlist("build/obj/core_bs_core_fake.o", "                 U _OBJC_CLASS_$_NSFileManager\n", fake_internal)),
           "4d2: _OBJC_CLASS_$_NSFileManager in core missed")
    expect(any("[F-OS]" in e and "_printf" in e for e in verify_fos_allowlist("build/obj/tool_fake.o", "                 U _printf\n", fake_internal)),
           "4e1: _printf in tools missed")
    expect(any("[F-OS]" in e and "_exit" in e for e in verify_fos_allowlist("build/obj/bs_window_fake.o", "                 U _exit\n", fake_internal)),
           "4e2: _exit in window missed")
    expect(verify_fos_allowlist("build/obj/p_fake.o", "                 U _bs_ipc_listen\n                 U _snprintf\n", fake_internal) == [],
           "4f1: legal Bellows/pure-C symbols falsely rejected")
    expect(verify_fos_allowlist("build/obj/core_bs_core_fake.o", "                 U _MTLCreateSystemDefaultDevice\n                 U _dispatch_data_create\n                 U _OBJC_CLASS_$_MTLTextureDescriptor\n", fake_internal) == [],
           "4f2: legal Core Metal/GCD symbols falsely rejected")
    expect(verify_fos_allowlist("build/obj/smelter_fake.o", "                 U __Unwind_Resume\n                 U _atoi\n", fake_internal) == [],
           "4f3: legal Smelter C++ ABI symbol falsely rejected")

    # 5. Core A3 Lane DAG Fence (upward reversal + polish <-> display peer)
    bad_dag = {
        "core_bs_core_sync.o": "0000000000000000 T _sync_fn\n                 U _res_fn\n",
        "core_bs_core_resource.o": "0000000000000000 T _res_fn\n",
        "core_bs_core_polish.o": "                 U _disp_fn\n",
        "core_bs_core_display.o": "0000000000000000 T _disp_fn\n",
    }
    dag_errs = verify_core_lane_dag(bad_dag)
    expect(any("core_sync" in e and "core_resource" in e for e in dag_errs), "5a: upward Core A3 edge missed")
    expect(any("core_polish" in e and "core_display" in e for e in dag_errs), "5b: peer polish->display A3 edge missed")

    # 6. Framework & Language Policy Fences
    expect(any("[F-FW]" in e and "MetalFX" in e for e in verify_fw_symbols("core/core_shader", "U _OBJC_CLASS_$_MTLFXSpatialScalerDescriptor\n", {"Metal", "ObjC"})),
           "6a: MetalFX leak into core_shader missed")
    expect(any("[F-FW]" in e and "AudioToolbox" in e for e in verify_fw_symbols("build/libbs_forge.a", "U _AudioOutputUnitStart\n", set())),
           "6a2: AudioToolbox leak into libbs_forge.a missed")
    expect(verify_fw_symbols("build/libbs_bellows.a", "U _AudioOutputUnitStart\n", {"IOSurface", "CoreFoundation", "AudioToolbox"}) == [],
           "6a3: legal AudioToolbox in libbs_bellows.a falsely rejected")
    lang_errs = verify_language_paths([
        "forge/src/bad.swift", "anvil/src/bad.cpp", "core/src/bad.mm", "window/src/bs_window.swift",
    ])
    expect(any("[F-SWIFT]" in e for e in lang_errs), "6b: Swift outside window/ missed")
    expect(any("bad.cpp" in e for e in lang_errs), "6c: C++ outside grandfathered boxes missed")
    expect(any("bad.mm" in e for e in lang_errs), "6d: .mm in core/src missed")
    expect(not any("bs_window.swift" in e for e in lang_errs), "6e: valid window Swift falsely rejected")
    expect(any("[F-LANG]" in e for e in verify_language_paths(["patrons/patron_vk/src/bad.metal"])),
           "6f: .metal outside core/shaders missed")
    expect(not any("bs_core_display_flip.metal" in e for e in verify_language_paths(["core/shaders/bs_core_display_flip.metal"])),
           "6g: valid core/shaders .metal falsely rejected")
    expect(any("[F-NO-RUNTIME-MSL]" in e for e in verify_no_runtime_msl("core/src/x.m", "id lib = [dev newLibraryWithSource:s options:o error:&e];\n")),
           "6h: runtime newLibraryWithSource missed")
    expect(verify_no_runtime_msl("core/src/x.m", "/* newLibraryWithSource MTL4LibraryDescriptor #include <metal_stdlib> */\nid lib = [dev newLibraryWithData:d error:&e];\n") == [],
           "6i: comment/newLibraryWithData falsely rejected")
    expect(any("[F-NO-RUNTIME-MSL]" in e for e in verify_no_runtime_msl("core/polish/x.c", 'static const char kMsl[] = "#include <metal_stdlib>\\n";\n')),
           "6j: inline MSL string literal #include <metal_stdlib> missed")
    expect(any("[F-NO-RUNTIME-MSL]" in e for e in verify_no_runtime_msl("core/src/x.c", "#include <metal_atomic>\n")),
           "6k: raw #include <metal_atomic> in C source missed")
    expect(any("[F-NO-RUNTIME-MSL]" in e for e in verify_no_runtime_msl("core/src/x.m", "MTL4LibraryDescriptor *ld = [[MTL4LibraryDescriptor alloc] init];\n")),
           "6l: runtime MTL4LibraryDescriptor missed")

    # 7. Real Clang `osx.cocoa.RetainCount` Negative Leak Test
    with tempfile.NamedTemporaryFile(suffix=".m", mode="w", delete=False) as tf:
        tf.write(
            "#import <Foundation/Foundation.h>\n"
            "void synthetic_leak_test(void) {\n"
            "    NSObject *obj = [[NSObject alloc] init];\n"
            "    (void)obj;\n"
            "}\n"
        )
        tmp_m = tf.name
    try:
        _, rc, stderr = run_retain_count_one(tmp_m)
        expect("leak" in stderr.lower() or "warning:" in stderr.lower(),
               f"7a: Clang RetainCount did not catch synthetic MRC +1 leak (rc={rc}, stderr={stderr!r})")
    finally:
        os.unlink(tmp_m)

    # 8. Constitutional DRY Locks: [F-LOG], [F-PATRON-X], [F-WINE-OUT], [F-CTOR]
    expect(any("[F-LOG]" in e for e in verify_sole_logger("forge", "forge/src/x.c", 'bs_os_file_printf(NULL, "bad\\n");\n')),
           "8a1: bs_os_file_printf(NULL, ...) in forge missed")
    expect(any("[F-LOG]" in e for e in verify_sole_logger("core", "core/src/x.m", 'NSLog(@"bad");\n')),
           "8a2: NSLog in core missed")
    expect(any("[F-LOG]" in e for e in verify_sole_logger("window", "window/src/x.swift", 'print("bad")\n')),
           "8a3: Swift print() in window missed")
    expect(verify_sole_logger(
        "forge", "forge/src/x.c",
        '/* stderr printf("commented") */ bs_os_file_printf(out, "stderr %d\\n", 1); '
        'bs_nibbler_fault(nib, "forge", BS_NIB_LEVEL_INFO, "ok", __func__, 0u, 0u, BS_NIB_FMT_U32, "v", 1u);\n'
    ) == [], "8a4: legal file printf / comment / bs_nibbler_fault falsely rejected")
    expect(any("[F-LOG]" in e for e in verify_sole_logger("forge", "forge/src/x.c", 'BS_LOG_INFO("forge", "bad");\n')),
           "8a5: retired BS_LOG_INFO in forge missed")
    expect(any("[F-LOG]" in e for e in verify_sole_logger("nibbler", "nibbler/src/x.c", '#include "bs_nibbler_log.h"\n')),
           "8a6: retired bs_nibbler_log.h include in nibbler missed")

    expect(any("[F-PATRON-X]" in e for e in verify_patron_cross_includes("patrons/patron_gdi/src/p_gdi_core.c", '#include "p_vk_internal.h"\n')),
           "8b1: cross-Patron private header include missed")
    expect(verify_patron_cross_includes("patrons/patron_gdi/src/p_gdi_core.c", '#include "p_overlay_contract.h"\n#include "p_gdi_internal.h"\n') == [],
           "8b2: legal peer contract or own private include falsely rejected")
    expect(any("[F-PATRON-X]" in e for e in verify_patron_cross_symbols("build/patrons/gdi.patron/Contents/MacOS/gdi", "                 U _p_vk_shader_sched_init\n")),
           "8b3: cross-Patron direct symbol import missed")
    expect(verify_patron_cross_symbols("build/patrons/overlay.patron/Contents/MacOS/overlay", "                 U _p_ovl_wire_send\n") == [],
           "8b4: patron_overlay own _p_ovl_ symbol falsely rejected")

    expect(any("[F-WINE-OUT]" in e for e in verify_wine_free_source("forge", "forge/src/x.c", '#include "wine/bs_wine_abi.h"\n')),
           "8c1: Wine include in forge missed")
    expect(any("[F-WINE-OUT]" in e for e in verify_wine_free_symbols("build/obj/p_vk_core.o", "                 U _bs_wine_dispatch\n")),
           "8c2: Wine symbol in patrons missed")
    expect(verify_wine_free_symbols("build/obj/bs_shopkeep_ingress.o", "                 U _bs_wine_dispatch\n") == [],
           "8c3: shopkeep Wine boundary falsely rejected")

    expect(any("[F-CTOR]" in e for e in verify_sole_constructor("build/obj/p_gdi_core.o", "                 U _bs_core_create\n")),
           "8d1: unauthorized box constructor in patron missed")
    expect(any("[F-CTOR]" in e for e in verify_sole_constructor("build/obj/anvil_bs_anvil.o", "                 U _bs_nibbler_destroy\n")),
           "8d2: unauthorized box destructor in anvil missed")
    expect(verify_sole_constructor("build/obj/bs_shopkeep_host.o", "                 U _bs_core_create\n                 U _bs_anvil_destroy\n") == [],
           "8d3: authorized Shopkeep constructors falsely rejected")
    expect(any("[F-CTOR]" in e for e in verify_sole_constructor("build/obj/p_vk_core.o", "                 U _bs_anvil_destroy\n")),
           "8d4: retired G-2B p_vk_core.o _bs_anvil_destroy exemption not enforced")

    expect(any("[F-NO-COMPILE]" in e for e in verify_patron_no_compile("build/obj/kitspv_fake.o", "                 U __ZN2bs3mir13emit_metallibERKNS0_6ModuleE\n")),
           "8e1: Smelter emit_metallib import in kit_spirv missed")
    expect(any("[F-NO-COMPILE]" in e for e in verify_patron_no_compile("build/patrons/vk.patron/Contents/MacOS/vk", "0000000000001000 T __ZN2bs3mir22promote_allocas_to_ssaERNS0_6ModuleENS0_6FuncIdE\n")),
           "8e2: defined duplicate SSA compiler pass in Patron missed")
    expect(any("[F-NO-COMPILE]" in e for e in verify_patron_no_compile("build/obj/p_vk_stage_runner.o", "                 U _bs_smelter_get_util_air\n")),
           "8e3: direct _bs_smelter_get_util_air in Patron missed")
    expect(verify_patron_no_compile(
        "build/patrons/vk.patron/Contents/MacOS/vk",
        "                 U _bs_forge_shader_create_smelter_v1\n                 U __ZN2bs3mir7Builder9air_unaryEN6bs_mem7StrViewENS0_7ValueIdEb\n"
    ) == [], "8e4: legal Forge shader factory / neutral op builder falsely rejected")

    expect(any("[F-WINE-IN]" in e for e in verify_wine_inbound_includes("wine/vk_pe/bs_vulkan_pe.c", '#include "p_dlss_contract.h"\n')),
           "8f1: direct Patron include in wine/ missed")
    expect(any("[F-WINE-IN]" in e for e in verify_wine_inbound_includes("wine/include/bs_wine_abi.h", '#include "bs_core_abi.h"\n')),
           "8f2: direct Core include in wine/ missed")
    expect(any("[F-WINE-IN]" in e for e in verify_wine_inbound_includes("wine/src/x.c", '#include "bs_window.h"\n')),
           "8f3: direct Window include in wine/ missed")
    expect(verify_wine_inbound_includes(
        "wine/vk_pe/bs_vulkan_pe.c",
        '#include "bs_shopkeep_ingress.h"\n#include "bs_abi_vk_wire.h"\n#include "bs_bellows_mem_ops.h"\n'
    ) == [], "8f4: legal Shopkeep ingress / abi / Bellows includes in wine/ falsely rejected")
    expect(any("[F-WINE-IN]" in e for e in verify_wine_inbound_includes("wine/vk_pe/bs_vulkan_pe.c", '#include "bs_nibbler_log.h"\n')),
           "8f4b: retired bs_nibbler_log.h include in wine/ missed")
    expect(any("[F-WINE-IN]" in e for e in verify_wine_inbound_includes("wine/src/bs_wine_unixlib.c", '#include "bs_abi_vk_wire.h"\n')),
           "8f4c: bs_abi_vk_wire.h include in bs_wine_unixlib.c missed")
    expect(any("[F-WINE-IN]" in e for e in verify_wine_inbound_includes("wine/vk_pe/bs_vk_ingress_client.c", "op = BS_INGRESS_OP_VK_EXEC;\n")),
           "8f4d: retired BS_INGRESS_OP_VK_EXEC token in wine/ missed")
    expect(any("[F-DEP]" in e for e in verify_transitive_deps("wine_unixlib", "wine/src/bs_wine_unixlib.c", {"abi/bs_abi_vk_wire.h"})),
           "8f4e: transitive bs_abi_vk_wire.h leak into wine_unixlib missed")
    expect(any("[F-WINE-IN]" in e for e in verify_wine_inbound_symbols("build/obj/bs_wine_unixlib.o", "                 U _bs_core_create\n")),
           "8f5: direct Core symbol import in wine/ Mach-O missed")
    expect(any("[F-WINE-IN]" in e for e in verify_wine_inbound_symbols("build/obj/pe_vulkan_fe.o", "                 U p_vk_get_contract_v1\n")),
           "8f6: direct Patron symbol import in wine/ PE missed")
    expect(verify_wine_inbound_symbols(
        "build/obj/bs_wine_unixlib.o",
        "                 U _bs_ingress_dispatch\n                 U _bs_mem_zero\n"
    ) == [], "8f7: legal Shopkeep ingress / Bellows symbols in wine/ falsely rejected")
    expect(any("[F-WINE-IN]" in e for e in verify_wine_inbound_symbols("build/obj/pe_vulkan_fe.o", "                 U _bs_log_emit\n")),
           "8f7b: retired _bs_log_emit import in wine/ missed")

    expect(any("[F-PATRON-CONTRACT]" in e for e in verify_patron_contract_only("build/patrons/vk.patron/Contents/MacOS/vk", "                 U _bs_anvil_emit_begin_pass\n")),
           "8g1: direct _bs_anvil_* in Patron missed")
    expect(any("[F-PATRON-CONTRACT]" in e for e in verify_patron_contract_only("build/obj/p_vk_desc_layout.o", "                 U _bs_tongs_plan_layout\n")),
           "8g2: direct _bs_tongs_* in Patron missed")
    expect(any("[F-PATRON-CONTRACT]" in e for e in verify_patron_contract_only("build/obj/p_vk_images.o", "                 U _bs_cast_vol_register\n")),
           "8g3: direct _bs_cast_* in Patron missed")
    expect(any("[F-PATRON-CONTRACT]" in e for e in verify_patron_contract_only("build/obj/kitspv_p_vk_kit_spirv_res.o", "                 U _bs_smelter_mod_create\n")),
           "8g4: direct _bs_smelter_* in Kit missed")
    expect(verify_patron_contract_only(
        "build/patrons/vk.patron/Contents/MacOS/vk",
        "                 U _bs_forge_frame_resolve_v1\n                 U _bs_forge_binding_resolve_v1\n"
        "                 U _bs_forge_shader_resolve_v1\n                 U __ZN2bs3mir7Builder9air_unaryEN6bs_mem7StrViewENS0_7ValueIdEb\n"
    ) == [], "8g5: legal Forge doorway / grandfathered MIR symbols in Patron falsely rejected")

    # 8h. [F-SCOPE-ONLY] Hardware-scope-only Core/Smelter/Forge/Shopkeep/ABI fence
    expect(any("[F-SCOPE-ONLY]" in e for e in verify_scope_only_source("core", "core/src/x.m", "uint32_t s = BS_BIND_PUSH_BUF_IDX;\n")),
           "8h1: BS_BIND_* in core missed")
    expect(any("[F-SCOPE-ONLY]" in e for e in verify_scope_only_source("abi", "abi/bs_abi_binding.h", "#define BS_BDA_VA_BASE 0x4000ull\n")),
           "8h2a: BS_BDA_* in abi/bs_abi_binding.h missed")
    expect(verify_scope_only_source("abi", "abi/bs_abi_vk_wire.h", "#define BS_BDA_VA_BASE 0x4000ull\n") == [],
           "8h2b: legal BS_BDA_* in abi/bs_abi_vk_wire.h falsely rejected")
    expect(any("[F-SCOPE-ONLY]" in e for e in verify_scope_only_source("smelter", "smelter/src/bs_smelter_utils_air.cpp", 'mod.add_entry("vs_vk", Stage::Vertex);\n')),
           "8h3a: guest entry name vs_vk in Smelter missed")
    expect(any("[F-SCOPE-ONLY]" in e for e in verify_scope_only_source("smelter", "smelter/src/bs_smelter_utils_expand.cpp", 'mod.add_entry("rt_dispatch_vk", Stage::Kernel);\n')),
           "8h3b: guest entry name rt_dispatch_vk in Smelter missed")
    expect(any("[F-SCOPE-ONLY]" in e for e in verify_scope_only_source("smelter", "smelter/src/bs_smelter_utils_air.cpp", 'make_buf_pm(29u, 2u, false, 16u, 16u, "uint4", "pc");\n')),
           "8h4a: hardcoded high buffer slot make_buf_pm(29u) in Smelter util missed")
    expect(any("[F-SCOPE-ONLY]" in e for e in verify_scope_only_source("smelter", "smelter/src/bs_smelter_utils_air.cpp", 'pm_pc.location = 22u;\n')),
           "8h4b: hardcoded high buffer slot .location = 22u in Smelter util missed")
    expect(verify_scope_only_source(
        "smelter", "smelter/src/bs_smelter_utils_air.cpp",
        '/* vs_vk make_buf_pm(29u) */ mod.add_entry("vs_noop", Stage::Vertex); make_buf_pm(util_buf_slot(cfg, 0u), 2u, false, 16u, 16u, "uint4", "pc");\n'
    ) == [], "8h4c: legal neutral Smelter util code/comments falsely rejected")
    expect(any("[F-SCOPE-ONLY]" in e for e in verify_scope_only_source("core", "core/src/bs_core.m", 'const char *v = bs_os_getenv("BLACKSMITH_VK_STRICT");\n')),
           "8h5a: BLACKSMITH_VK_STRICT in core missed")
    expect(any("[F-SCOPE-ONLY]" in e for e in verify_scope_only_source("core", "core/src/bs_core_resource_slots.m", '#define CORE_RES_BINDLESS_SLOTS 524288u\n')),
           "8h5b: hardcoded CORE_RES_BINDLESS_SLOTS in core missed")
    expect(verify_scope_only_source("core", "core/src/bs_core.m", 'const char *v = bs_os_getenv("BS_CORE_STRICT");\n') == [],
           "8h5c: legal guest-neutral BS_CORE_STRICT falsely rejected")
    expect(any("[F-SCOPE-ONLY]" in e for e in verify_scope_only_source("core", "core/src/bs_core_sync.m", '#define CORE_SYNC_MAX_EVENTS 4096u\n')),
           "8h5d: retired fixed pool cap CORE_SYNC_MAX_EVENTS in core missed")
    expect(any("[F-SCOPE-ONLY]" in e for e in verify_scope_only_source("core", "core/src/bs_core_shader_slots.m", '#define CORE_SH_MAX_PSOS 2048u\n')),
           "8h5e: retired fixed pool cap CORE_SH_MAX_PSOS in core missed")
    expect(verify_scope_only_source("core", "core/src/bs_core_resource_slots.m", 'uint32_t m = CORE_SLOT_POOL_MAX_SLOTS;\n') == [],
           "8h5f: legal dynamic CORE_SLOT_POOL_MAX_SLOTS falsely rejected")
    expect(verify_scope_only_source("patrons", "patrons/patron_vk/src/p_vk_stage_runner.c", 'const char *e = "vs_vk"; uint64_t b = BS_BDA_VA_BASE;\n') == [],
           "8h6: legal Vulkan guest names/BDA inside patron_vk falsely rejected")

    # 8i. [F-SHOPKEEP-PATRON] Hard plumbing wall: zero Patron headers/symbols in Shopkeep/Host/Ingress/ICD
    expect(any("[F-HDR]" in e for e in verify_include_lines("shopkeep", "shopkeep/ingress/src/bs_shopkeep_ingress.c", '#include "p_vk_contract.h"\n')),
           "8i1: Patron header include inside shopkeep missed")
    expect(any("[F-DEP]" in e for e in verify_transitive_deps("shopkeep", "shopkeep/ingress/src/bs_shopkeep_ingress.c", {"patrons/patron_vk/include/p_vk_contract.h"})),
           "8i2: transitive Patron header leak into shopkeep missed")
    expect(any("[F-SHOPKEEP-PATRON]" in e for e in verify_shopkeep_zero_patrons("build/bs_forge_ingress.so", "                 U _p_vk_get_contract_v1\n")),
           "8i3: Patron symbol in bs_forge_ingress.so missed")
    expect(any("[F-SHOPKEEP-PATRON]" in e for e in verify_shopkeep_zero_patrons("build/blacksmith.bsmith", "0000000000001000 T _p_overlay_get_contract_v1\n")),
           "8i4: Patron symbol in blacksmith.bsmith missed")
    expect(verify_shopkeep_zero_patrons("build/bs_forge_ingress.so", "0000000000001000 T _bs_ingress_dispatch\n                 U _bs_host_create\n                 U _pthread_mutex_lock\n") == [],
           "8i5: legal Shopkeep/POSIX symbols falsely rejected")

    # 8j. [F-ZERO-PATRONS-IN-TREE] Zero in-tree Patrons lock
    expect(verify_zero_patrons_in_tree(["core/src/bs_core.m", "build/libbs_host.a"], "INC_FORGE := -Iforge/contract\n") == [],
           "8j1: clean Blacksmith paths/Makefile falsely rejected by F-ZERO-PATRONS-IN-TREE")
    expect(any("[F-ZERO-PATRONS-IN-TREE]" in e for e in verify_zero_patrons_in_tree(["patrons"], "")),
           "8j2: patrons/ directory re-entry missed")
    expect(any("[F-ZERO-PATRONS-IN-TREE]" in e for e in verify_zero_patrons_in_tree(["build/patrons/vk.patron/Contents/MacOS/vk"], "")),
           "8j3: build/patrons/ artifact missed")
    expect(any("[F-ZERO-PATRONS-IN-TREE]" in e for e in verify_zero_patrons_in_tree(["api_index/patrons.md", "build/obj/p_vk_core.o", "build/libpatrons.a"], "")),
           "8j4: api_index/patrons.md / build/obj/p_*.o / build/libpatrons.a missed")
    expect(any("[F-ZERO-PATRONS-IN-TREE]" in e for e in verify_zero_patrons_in_tree([], "INC_PATRON_VK := -Ifoo\nLIB_PATRONS := bar\n")),
           "8j5: Makefile Patron variable re-entry missed")
    expect(any("[F-ZERO-PATRONS-IN-TREE]" in e for e in verify_zero_patrons_in_tree(["wine/dlss_pe", "wine/include/bs_pe_interop_bind.h", "scripts/sign_pe_authenticode.py"], "")),
           "8j6: retired vendor upscaler PE / interop / signer path re-entry missed")
    expect(any("[F-ZERO-PATRONS-IN-TREE]" in e for e in verify_zero_patrons_in_tree([], "INC_PE_DLSS := -Ifoo\nWINE_EC_NVNGX_DLL := bar\n")),
           "8j7: retired vendor upscaler Makefile variable re-entry missed")
    expect(any("[F-SCOPE-ONLY]" in e for e in verify_scope_only_source("shopkeep", "shopkeep/ingress/src/bs_shopkeep_ingress.c", "case BS_INGRESS_OP_DLSS_GET_CAPS:\n")),
           "8j8: retired vendor upscaler ingress opcode re-entry missed")
    expect(any("[F-SCOPE-ONLY]" in e for e in verify_scope_only_source("shopkeep", "shopkeep/ingress/src/bs_shopkeep_ingress.c", "case BS_INGRESS_OP_VK_EXEC:\n")),
           "8j8b: retired VK ingress opcode re-entry in shopkeep missed")
    expect(any("[F-SCOPE-ONLY]" in e for e in verify_scope_only_source("shopkeep", "shopkeep/ingress/include/bs_shopkeep_ingress.h", "bs_ingress_readback_tex_t x;\n")),
           "8j8c: retired bs_ingress_readback_tex_t re-entry in shopkeep missed")
    expect(any("[F-DEP]" in e for e in verify_transitive_deps("shopkeep", "shopkeep/ingress/src/bs_shopkeep_ingress.c", {"abi/bs_abi_vk_wire.h"})),
           "8j8d: transitive bs_abi_vk_wire.h leak into shopkeep missed")
    expect(any("[F-ZERO-PATRONS-IN-TREE]" in e for e in verify_zero_patrons_in_tree(["shopkeep/runner/shelves/shelf_dxvk/shelf.conf", "build/dxvk/x64/d3d11.dll"], "")),
           "8j9: retired shelf_dxvk / build/dxvk path re-entry missed")
    expect(any("[F-ZERO-PATRONS-IN-TREE]" in e for e in verify_zero_patrons_in_tree([], "DXVK_UPSTREAM_VER := 3.2.1\n")),
           "8j10: retired DXVK_UPSTREAM_* Makefile variable re-entry missed")
    expect(verify_zero_patrons_in_tree(["shopkeep/runner/shelves/shelf_vkd3d/shelf.conf", "wine/vk_icd/tests/test_bs_vk_dxvk_exts_gpu.c"], "VKD3D_UPSTREAM_VER := 3.2\n") == [],
           "8j11: legal shelf_vkd3d / VK-ICD DXVK extension test falsely rejected")

    # 8k. [F-ZERO-APP-IN-TREE] Zero in-tree BlacksmithApp lock
    expect(verify_zero_app_in_tree(["core/src/bs_core.m", "build/blacksmith.bsmith"], "INC_FORGE := -Iforge/contract\n") == [],
           "8k1: clean Blacksmith paths/Makefile falsely rejected by F-ZERO-APP-IN-TREE")
    expect(any("[F-ZERO-APP-IN-TREE]" in e for e in verify_zero_app_in_tree(["app"], "")),
           "8k2: app/ directory re-entry missed")
    expect(any("[F-ZERO-APP-IN-TREE]" in e for e in verify_zero_app_in_tree(["build/Blacksmith.app", "build/libbs_app.a", "build/obj/app_bs_app_vdf.o"], "")),
           "8k3: build/Blacksmith.app / libbs_app.a / app_*.o missed")
    expect(any("[F-ZERO-APP-IN-TREE]" in e for e in verify_zero_app_in_tree([], "INC_APP := -Iapp/include\nAPP_BUNDLE := build/Blacksmith.app\n")),
           "8k4: Makefile App variable re-entry missed")

    # 8l. [F-ZERO-SDK-IN-TREE] Zero in-tree BlacksmithSDK lock
    expect(verify_zero_sdk_in_tree(["core/src/bs_core.m", "build/sdk-payload/VERSION"], "SDK_PAYLOAD_DIR := build/sdk-payload\n") == [],
           "8l1: clean Forge payload paths/Makefile falsely rejected by F-ZERO-SDK-IN-TREE")
    expect(any("[F-ZERO-SDK-IN-TREE]" in e for e in verify_zero_sdk_in_tree(["sdk", "docs"], "")),
           "8l2: sdk/ or docs/ directory re-entry missed")
    expect(any("[F-ZERO-SDK-IN-TREE]" in e for e in verify_zero_sdk_in_tree(["build/sdk", "scripts/bs_pack_patron.sh", "scripts/bs_patron_winegen.py"], "")),
           "8l3: build/sdk or SDK script re-entry missed")
    expect(any("[F-ZERO-SDK-IN-TREE]" in e for e in verify_zero_sdk_in_tree([], "SDK_DIR := build/sdk\nSDK_PREFIX ?= $(HOME)/Library/Application Support/Blacksmith/SDK\n")),
           "8l4: Makefile SDK variable re-entry missed")

    # 8m. [F-ZERO-VINEYARD-IN-TREE] Zero in-tree Blacksmith.vineyard LGPL lock
    expect(verify_zero_vineyard_in_tree(["wine/src/bs_wine_unixlib.c", "build/runtime/bin/bs_forge_ingress.so"], "VINEYARD_DRV_DIR ?= ../vineyard/drv\n") == [],
           "8m1: clean Forge Wine paths/Makefile falsely rejected by F-ZERO-VINEYARD-IN-TREE")
    expect(any("[F-ZERO-VINEYARD-IN-TREE]" in e for e in verify_zero_vineyard_in_tree(["wine/drv", "wine/msync"], "")),
           "8m2: wine/drv or wine/msync re-entry missed")
    expect(any("[F-ZERO-VINEYARD-IN-TREE]" in e for e in verify_zero_vineyard_in_tree(["scripts/build_lsteamclient.sh", "shopkeep/runner/shelves/shelf_wine1123", "build/runtime/bin/drv"], "")),
           "8m3: lsteamclient/shelf_wine1123/runtime drv re-entry missed")
    expect(any("[F-ZERO-VINEYARD-IN-TREE]" in e for e in verify_zero_vineyard_in_tree([], "INC_WINEDRV := $(INC_BELLOWS)\nWINE_DRV_SO := wine/drv/aarch64-unix/wineblacksmith.so\n")),
           "8m4: Makefile Vineyard variable re-entry missed")

    if failures:
        sys.stderr.write("[FAIL] Gate A27 self-test failed:\n  - " + "\n  - ".join(failures) + "\n")
        return 1

    print(
        "[PASS] Gate A27 self-test verified (12-box filename law, -I expansion, #include closure, "
        "F-OS, Core A3 DAG, F-FW, F-SWIFT/C++ policy, live Clang RetainCount, "
        "and Constitutional DRY locks F-LOG/F-WINE-OUT/F-WINE-IN/F-CTOR/F-NO-RUNTIME-MSL/F-SCOPE-ONLY/F-SHOPKEEP-PATRON/F-ZERO-PATRONS-IN-TREE/F-ZERO-APP-IN-TREE/F-ZERO-SDK-IN-TREE/F-ZERO-VINEYARD-IN-TREE)"
    )
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Gate A27: Declarative C4 Workshop Fence Table & Core MRC RetainCount.")
    ap.add_argument("--self-test", action="store_true", help="Run positive + negative self-tests and exit.")
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()

    errs, stats = audit_live_tree()
    if errs:
        sys.stderr.write("[FAIL] Gate A27: C4 fence table / RetainCount violation:\n")
        sys.stderr.write("\n".join(errs) + "\n")
        return 1

    print(
        f"[PASS] Gate A27: C4 declarative fence table verified "
        f"({stats['prod_files']}/{stats['prod_files']} 12-box filenames, "
        f"{stats['inc_fences']} -I fences + {stats['mm_tus']} TUs clang -MM transitive closure clean, "
        f"{stats['fos_objs']} non-Bellows C4 objs strict F-OS allowlist clean, "
        f"{stats['core_objs']} Core objs A3 DAG clean, F-FW + F-ZERO-PATRONS-IN-TREE + F-ZERO-APP-IN-TREE + F-ZERO-SDK-IN-TREE + F-ZERO-VINEYARD-IN-TREE + F-SHOPKEEP-PATRON + "
        f"F-SWIFT ({stats['swift_files']} files) + F-LOG/F-WINE-OUT/F-WINE-IN "
        f"({stats['wine_in_files']} files, {stats['wine_in_objs']} objs)/F-CTOR/F-NO-RUNTIME-MSL/F-SCOPE-ONLY clean, "
        f"0 Clang RetainCount findings across {stats['core_m_files']} core/src/bs_core*.m)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
