#!/bin/bash
# Blacksmith/scripts/build_lsteamclient.sh
#
# Builds a BlacksmithWINE guest_window-aware aarch64-unix/lsteamclient.so out-of-tree
# under build/lsteamclient/ from Valve's pinned Proton lsteamclient sources plus
# NotProton's pinned macOS overlay, patched to translate 32-bit WoW64 guest pointers
# through ntdll.so's __wine_guest_ptr / __wine_guest_u64_ptr (0x8000000000 window).
#
# Zero Valve SDK headers or C++ sources are committed into Blacksmith's repo tree,
# and NotProton's global bridge directory is never modified.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BS_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
WORKSPACE_ROOT="$(cd "$BS_ROOT/.." && pwd)"

WINE_SRC="${WINE_SRC:-$WORKSPACE_ROOT/deps/wine-11.23-patched}"
WINE_BUILD="${WINE_BUILD:-$WORKSPACE_ROOT/deps/wine-11.23-patched-build}"
OUT_ROOT="${OUT_ROOT:-$BS_ROOT/build/lsteamclient}"
MIN_VER="${MIN_VER:-15.0}"
JOBS="${JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || echo 8)}"

PROTON_COMMIT="164e0ccd2ea2b1ec2e5d08dc97f65b184c2539ca"
PROTON_DIGEST="b286df1df46a70d9e2cc674676afcc6e08b1a56ce472e5add0932b86940657bf"
NOTPROTON_COMMIT="674c94f10c202cd71a745417fd2cd0cf9003f78c"

FORCE=0
for arg in "$@"; do
    case "$arg" in
        --force) FORCE=1 ;;
        *) echo "build_lsteamclient.sh: unknown arg: $arg" >&2; exit 2 ;;
    esac
done

OUT_SO="$OUT_ROOT/aarch64-unix/lsteamclient.so"
STAMP_FILE="$OUT_ROOT/.build_stamp"
NTDLL_SO="$WINE_BUILD/dlls/ntdll/ntdll.so"

verify_lsteamclient_so() {
    local so="$1"
    [ -f "$so" ] || { echo "[FAIL] missing $so" >&2; return 1; }
    local arch size signing
    arch="$(lipo -archs "$so")"
    size="$(stat -f %z "$so")"
    signing="$(codesign -dv "$so" 2>&1 || true)"
    [ "$arch" = "arm64" ] || { echo "[FAIL] expected arm64, got $arch" >&2; return 1; }
    [ "$size" -gt 1000000 ] || { echo "[FAIL] lsteamclient.so too small ($size bytes)" >&2; return 1; }
    printf '%s\n' "$signing" | grep -q "linker-signed" || { echo "[FAIL] lsteamclient.so is not linker-signed" >&2; return 1; }
    nm -u "$so" | grep -q "___wine_guest_ptr" || { echo "[FAIL] missing ___wine_guest_ptr import" >&2; return 1; }
    nm -u "$so" | grep -q "___wine_guest_u64_ptr" || { echo "[FAIL] missing ___wine_guest_u64_ptr import" >&2; return 1; }
    otool -tV "$so" | awk '
        /^_wow64_steamclient_init:/ { p = 1; next }
        p && /^_[A-Za-z0-9_]+:/ { p = 0 }
        p { print }
    ' | grep -q "___wine_guest_ptr" \
        || { echo "[FAIL] _wow64_steamclient_init does not call ___wine_guest_ptr" >&2; return 1; }
}

WINE_APP_SO="$WORKSPACE_ROOT/BlacksmithWINE.app/Contents/SharedSupport/CrossOver/lib/wine/aarch64-unix/lsteamclient.so"

if [ "$FORCE" -eq 0 ] && { [ ! -f "$WINE_SRC/include/wine/guest_window.h" ] || [ ! -f "$WINE_BUILD/include/config.h" ] || [ ! -f "$NTDLL_SO" ]; }; then
    if [ -f "$OUT_SO" ]; then
        verify_lsteamclient_so "$OUT_SO"
        echo "[OK] lsteamclient.so prebuilt & verified (Wine source/build tree absent): $OUT_SO"
        exit 0
    elif [ -f "$WINE_APP_SO" ]; then
        verify_lsteamclient_so "$WINE_APP_SO"
        mkdir -p "$(dirname "$OUT_SO")"
        cp -f "$WINE_APP_SO" "$OUT_SO"
        echo "[OK] lsteamclient.so prebuilt & verified from BlacksmithWINE.app: $OUT_SO"
        exit 0
    fi
fi

if [ ! -f "$WINE_SRC/include/wine/guest_window.h" ]; then
    echo "[FAIL] build_lsteamclient.sh: missing Wine source tree at $WINE_SRC" >&2
    exit 1
fi
if [ ! -f "$WINE_BUILD/include/config.h" ] || [ ! -f "$NTDLL_SO" ]; then
    echo "[FAIL] build_lsteamclient.sh: missing Wine build tree or ntdll.so at $WINE_BUILD" >&2
    exit 1
fi
if ! nm -gU "$NTDLL_SO" | grep -q "___wine_guest_ptr"; then
    echo "[FAIL] build_lsteamclient.sh: $NTDLL_SO does not export ___wine_guest_ptr" >&2
    exit 1
fi
if [ "$(lipo -archs "$NTDLL_SO")" != "arm64" ]; then
    echo "[FAIL] build_lsteamclient.sh: $NTDLL_SO is not arm64" >&2
    exit 1
fi

WANT_STAMP="$(shasum -a 256 "$0" "$NTDLL_SO" "$WINE_SRC/include/wine/guest_window.h" | shasum -a 256 | awk '{print $1}')"

if [ "$FORCE" -eq 0 ] && [ -f "$OUT_SO" ] && [ -f "$STAMP_FILE" ] && [ "$(cat "$STAMP_FILE")" = "$WANT_STAMP" ]; then
    if nm -u "$OUT_SO" | grep -q "___wine_guest_ptr" && nm -u "$OUT_SO" | grep -q "___wine_guest_u64_ptr"; then
        echo "[OK] lsteamclient.so already up-to-date: $OUT_SO"
        exit 0
    fi
fi

DL_DIR="$OUT_ROOT/dl"
PROTON_BASE="$DL_DIR/proton-$PROTON_COMMIT"
NP_DIR="$DL_DIR/notproton-$NOTPROTON_COMMIT"
SRC_DIR="$OUT_ROOT/src"
OBJ_DIR="$OUT_ROOT/obj"

mkdir -p "$DL_DIR" "$NP_DIR/steamworks_sdk_165x" "$OUT_ROOT/aarch64-unix"

# 1. Fetch & SHA-256 verify Valve Proton lsteamclient baseline
if [ ! -d "$PROTON_BASE" ]; then
    TARBALL="$DL_DIR/proton-$PROTON_COMMIT.tar.gz"
    if [ ! -f "$TARBALL" ]; then
        echo "==> Fetching Valve Proton $PROTON_COMMIT lsteamclient..."
        curl -fsSL -o "$TARBALL.part" \
            "https://codeload.github.com/ValveSoftware/Proton/tar.gz/$PROTON_COMMIT"
        mv -f "$TARBALL.part" "$TARBALL"
    fi
    rm -rf "$PROTON_BASE.part"
    mkdir -p "$PROTON_BASE.part"
    tar xzf "$TARBALL" -C "$PROTON_BASE.part" --strip-components=2 "*/lsteamclient/"
    mv -f "$PROTON_BASE.part" "$PROTON_BASE"
fi

GOT_DIGEST="$(cd "$PROTON_BASE" && python3 - <<'PY'
import hashlib, pathlib
root = pathlib.Path(".")
h = hashlib.sha256()
for p in sorted(q for q in root.rglob("*") if q.is_file()):
    h.update(hashlib.sha256(str(p.relative_to(root)).encode()).digest())
    h.update(hashlib.sha256(p.read_bytes()).digest())
print(h.hexdigest())
PY
)"
if [ "$GOT_DIGEST" != "$PROTON_DIGEST" ]; then
    echo "[FAIL] Proton baseline digest mismatch (got $GOT_DIGEST, want $PROTON_DIGEST)" >&2
    exit 1
fi

# 2. Fetch & SHA-256 verify NotProton macOS overlay files
fetch_np_file() {
    rel="$1"
    want_sha="$2"
    dst="$NP_DIR/$rel"
    mkdir -p "$(dirname "$dst")"
    if [ ! -f "$dst" ] || [ "$(shasum -a 256 "$dst" | awk '{print $1}')" != "$want_sha" ]; then
        curl -fsSL -o "$dst.part" \
            "https://raw.githubusercontent.com/NotProtonNot/NotProton/$NOTPROTON_COMMIT/lsteamclient/$rel"
        got_sha="$(shasum -a 256 "$dst.part" | awk '{print $1}')"
        if [ "$got_sha" != "$want_sha" ]; then
            rm -f "$dst.part"
            echo "[FAIL] NotProton $rel SHA-256 mismatch (got $got_sha, want $want_sha)" >&2
            exit 1
        fi
        mv -f "$dst.part" "$dst"
    fi
}

fetch_np_file "steamclient_main.c"                                      "9c0762a90c3d32abf1a1f953da913913618acb138cabf1f4bca8628a0d3d4ab0"
fetch_np_file "unix_steam_input_manual.cpp"                             "3f9e3390a9c4b060a367a312d61f84fc3690141ef34811484b3c21481d7583a7"
fetch_np_file "unixlib.cpp"                                             "06b20682ed6427b0d8c32c7106715e25c8ced1dc72361ab15ea257696aceac0f"
fetch_np_file "serialized005.patch"                                     "16c63abe0c96d2292c6050d28195f56068cc5c241444ac89b3d4be2f6c08ef65"
fetch_np_file "steamworks_sdk_165x/isteamnetworkingsocketsserialized.h" "71f2ed5be9cac309e4b7ad6b8dee3864f520768098eb69dab9f9eec78f6cacd8"

# 3. Assemble clean patched source tree
rm -rf "$SRC_DIR" "$OBJ_DIR"
mkdir -p "$OBJ_DIR"
cp -cR "$PROTON_BASE" "$SRC_DIR" 2>/dev/null || cp -R "$PROTON_BASE" "$SRC_DIR"

for f in steamclient_main.c unix_steam_input_manual.cpp unixlib.cpp; do
    cp -f "$NP_DIR/$f" "$SRC_DIR/$f"
done

mkdir -p "$SRC_DIR/steamworks_sdk_165x"
for f in steamtypes.h steamclientpublic.h steamnetworkingtypes.h steamuniverse.h; do
    cp -f "$SRC_DIR/steamworks_sdk_165/$f" "$SRC_DIR/steamworks_sdk_165x/$f"
done
cp -f "$NP_DIR/steamworks_sdk_165x/isteamnetworkingsocketsserialized.h" "$SRC_DIR/steamworks_sdk_165x/"
patch -p1 -d "$SRC_DIR" --forward -s < "$NP_DIR/serialized005.patch"

# 4. Apply BlacksmithWINE guest_window patches (fail-closed on any missing anchor)
python3 - "$SRC_DIR" <<'PY'
import pathlib, sys

src_dir = pathlib.Path(sys.argv[1])

def replace_exact(path: pathlib.Path, old: str, new: str, count: int = 1) -> None:
    text = path.read_text(encoding="utf-8")
    n = text.count(old)
    if n != count:
        raise SystemExit(f"[FAIL] patch anchor mismatch in {path.name}: expected {count} hits, found {n}")
    path.write_text(text.replace(old, new, count), encoding="utf-8")

# Patch 1: steamclient_structs.h — route ptr32<T> through ntdll.so!__wine_guest_ptr
structs_h = src_dir / "steamclient_structs.h"
replace_exact(
    structs_h,
    '#include <windef.h>\n#include <winbase.h>\n',
    '#include <windef.h>\n#include <winbase.h>\n'
    '#if defined(WINE_UNIX_LIB)\n'
    '#ifdef __cplusplus\n'
    'extern "C" {\n'
    '#endif\n'
    '#include "wine/guest_window.h"\n'
    '#ifdef __cplusplus\n'
    '}\n'
    '#endif\n'
    '#endif\n',
)
replace_exact(
    structs_h,
    '    struct ptr32& operator=( const Type ptr )\n'
    '    {\n'
    '        assert( (UINT64)ptr == (UINT_PTR)ptr );\n'
    '        this->value = (UINT_PTR)ptr;\n'
    '        return *this;\n'
    '    }\n'
    '    operator Type() const\n'
    '    {\n'
    '        return (Type)(UINT_PTR)this->value;\n'
    '    }\n',
    '    struct ptr32& operator=( const Type ptr )\n'
    '    {\n'
    '#if defined(WINE_UNIX_LIB)\n'
    '        UINT_PTR raw = (UINT_PTR)ptr;\n'
    '        if (raw >= (UINT_PTR)WINE_GUEST_WINDOW_BASE &&\n'
    '            raw < (UINT_PTR)WINE_GUEST_WINDOW_BASE + 0x100000000ULL)\n'
    '            raw -= (UINT_PTR)WINE_GUEST_WINDOW_BASE;\n'
    '        assert( raw <= 0xffffffffULL );\n'
    '        this->value = (uint32_t)raw;\n'
    '#else\n'
    '        assert( (UINT64)ptr == (UINT_PTR)ptr );\n'
    '        this->value = (UINT_PTR)ptr;\n'
    '#endif\n'
    '        return *this;\n'
    '    }\n'
    '    operator Type() const\n'
    '    {\n'
    '#if defined(WINE_UNIX_LIB)\n'
    '        return (Type)__wine_guest_ptr( this->value );\n'
    '#else\n'
    '        return (Type)(UINT_PTR)this->value;\n'
    '#endif\n'
    '    }\n',
)

# Patch 2: unix_steam_matchmaking_manual.cpp — translate raw pointer union w_request->details
mm_cpp = src_dir / "unix_steam_matchmaking_manual.cpp"
replace_exact(
    mm_cpp,
    '    if (w_request && w_request->details)\n'
    '    {\n'
    '        /* request->details is array of the latest gameserveritem_t version but so far the newer structures only\n'
    '         * have added fields in the end. */\n'
    '        memset( &w_request->details[params->iServer], 0, sizeof(w_request->details[params->iServer]) );\n'
    '        memcpy( &w_request->details[params->iServer], item, sizeof(*item) );\n'
    '    }\n',
    '    gameserveritem_t_165 *details = w_request\n'
    '        ? (gameserveritem_t_165 *)__wine_guest_u64_ptr( (UINT_PTR)w_request->details )\n'
    '        : nullptr;\n'
    '    if (details)\n'
    '    {\n'
    '        /* request->details is array of the latest gameserveritem_t version but so far the newer structures only\n'
    '         * have added fields in the end. */\n'
    '        memset( &details[params->iServer], 0, sizeof(details[params->iServer]) );\n'
    '        memcpy( &details[params->iServer], item, sizeof(*item) );\n'
    '    }\n',
)

# Patch 3 & 4: unix_steam_networking_manual.cpp — WoW64 String config values + 32-bit callback slot read
net_cpp = src_dir / "unix_steam_networking_manual.cpp"
replace_exact(
    net_cpp,
    '        convert_SteamNetworkingConfigValue_t_array( const SteamNetworkingConfigValue_t *options, int count )\n'
    '            : converted_options((SteamNetworkingConfigValue_t *)options), converted(false)\n'
    '        {\n'
    '            void **wrap_callback_ptr;\n'
    '            void *u_fn;\n'
    '            int i;\n'
    '\n'
    '            if (!options || !count) return;\n'
    '\n'
    '            for (i = 0; i < count; ++i)\n'
    '            {\n'
    '                TRACE( "option eValue %d, type %d, value %s.\\n", options[i].m_eValue, options[i].m_eDataType, wine_dbgstr_longlong(*(int64_t *)&options[i].m_val) );\n'
    '                if (converted) converted_options[i] = options[i];\n'
    '                if ((u_fn = wrap_callback_cdecl<153>( options[i].m_eValue, &wrap_callback_ptr)))\n'
    '                {\n'
    '                    *wrap_callback_ptr = *(void **)&options[i].m_val;\n'
    '                    if (!converted)\n'
    '                    {\n'
    '                        converted_options = (SteamNetworkingConfigValue_t *)malloc( sizeof(*converted_options) * count );\n'
    '                        converted = true;\n'
    '                        memcpy( converted_options, options, (i + 1) * sizeof(*converted_options) );\n'
    '                    }\n'
    '                    *(void **)&converted_options[i].m_val = u_fn;\n'
    '                }\n'
    '            }\n'
    '        }\n',
    '        convert_SteamNetworkingConfigValue_t_array( const SteamNetworkingConfigValue_t *options, int count, bool wow64 = false )\n'
    '            : converted_options((SteamNetworkingConfigValue_t *)options), converted(false)\n'
    '        {\n'
    '            void **wrap_callback_ptr;\n'
    '            void *u_fn;\n'
    '            int i;\n'
    '\n'
    '            if (!options || !count) return;\n'
    '\n'
    '            for (i = 0; i < count; ++i)\n'
    '            {\n'
    '                TRACE( "option eValue %d, type %d, value %s.\\n", options[i].m_eValue, options[i].m_eDataType, wine_dbgstr_longlong(*(int64_t *)&options[i].m_val) );\n'
    '                if (converted) converted_options[i] = options[i];\n'
    '                if ((u_fn = wrap_callback_cdecl<153>( options[i].m_eValue, &wrap_callback_ptr)))\n'
    '                {\n'
    '                    if (wow64)\n'
    '                    {\n'
    '                        uint32_t gfn = 0;\n'
    '                        memcpy( &gfn, &options[i].m_val, sizeof(gfn) );\n'
    '                        *wrap_callback_ptr = (void *)(UINT_PTR)gfn;\n'
    '                    }\n'
    '                    else\n'
    '                    {\n'
    '                        *wrap_callback_ptr = *(void **)&options[i].m_val;\n'
    '                    }\n'
    '                    if (!converted)\n'
    '                    {\n'
    '                        converted_options = (SteamNetworkingConfigValue_t *)malloc( sizeof(*converted_options) * count );\n'
    '                        converted = true;\n'
    '                        memcpy( converted_options, options, (i + 1) * sizeof(*converted_options) );\n'
    '                    }\n'
    '                    *(void **)&converted_options[i].m_val = u_fn;\n'
    '                }\n'
    '                else if (wow64 && options[i].m_eDataType == 4 /* k_ESteamNetworkingConfig_String */)\n'
    '                {\n'
    '                    uint32_t gstr = 0;\n'
    '                    const char *hstr;\n'
    '                    memcpy( &gstr, &options[i].m_val, sizeof(gstr) );\n'
    '                    hstr = (const char *)__wine_guest_ptr( gstr );\n'
    '                    if (!converted)\n'
    '                    {\n'
    '                        converted_options = (SteamNetworkingConfigValue_t *)malloc( sizeof(*converted_options) * count );\n'
    '                        converted = true;\n'
    '                        memcpy( converted_options, options, (i + 1) * sizeof(*converted_options) );\n'
    '                    }\n'
    '                    memcpy( &converted_options[i].m_val, &hstr, sizeof(hstr) );\n'
    '                }\n'
    '            }\n'
    '        }\n',
)
replace_exact(
    net_cpp,
    '    convert_SteamNetworkingConfigValue_t_array conv( params->pOptions, params->nOptions );\n',
    '    convert_SteamNetworkingConfigValue_t_array conv( params->pOptions, params->nOptions, wow64 );\n',
    count=8,
)
replace_exact(
    net_cpp,
    '        if (!*(void **)(const void *)params->pArg) u_fn = NULL;\n'
    '        params->_ret = iface->SetConfigValue( params->eValue, params->eScopeType,\n'
    '                                              params->scopeObj, params->eDataType, &u_fn );\n'
    '        if (params->_ret) *w_callback_ptr = *(void **)(const void *)params->pArg;\n',
    '        void *guest_cb = wow64 ? (void *)(UINT_PTR)*(const uint32_t *)(const void *)params->pArg\n'
    '                               : *(void **)(const void *)params->pArg;\n'
    '        if (!guest_cb) u_fn = NULL;\n'
    '        params->_ret = iface->SetConfigValue( params->eValue, params->eScopeType,\n'
    '                                              params->scopeObj, params->eDataType, &u_fn );\n'
    '        if (params->_ret) *w_callback_ptr = guest_cb;\n',
    count=2,
)
print("[OK] Applied all 4 BlacksmithWINE guest_window patches cleanly")
PY

# 5. Compile all Makefile.in SOURCES (.cpp) in parallel for arm64
CPP_LIST="$(sed -n 's/^[[:space:]]*\([A-Za-z0-9_]*\.cpp\)[[:space:]]*\\*[[:space:]]*$/\1/p' "$SRC_DIR/Makefile.in")"
CPP_COUNT="$(printf '%s\n' "$CPP_LIST" | wc -l | tr -d ' ')"
echo "==> Compiling $CPP_COUNT lsteamclient C++ units for arm64 (-j$JOBS)..."

export BS_LSC_SRC="$SRC_DIR"
export BS_LSC_OBJ="$OBJ_DIR"
export BS_WINE_INC_BUILD="$WINE_BUILD/include"
export BS_WINE_INC_SRC="$WINE_SRC/include"
export BS_LSC_MIN_VER="$MIN_VER"

printf '%s\n' "$CPP_LIST" | xargs -P "$JOBS" -n 1 sh -c '
    set -eu
    cpp="$1"
    out="$BS_LSC_OBJ/${cpp%.cpp}.o"
    clang++ -arch arm64 -mmacosx-version-min="$BS_LSC_MIN_VER" \
        -Werror=unguarded-availability-new \
        -Wno-macro-redefined -Wno-deprecated-declarations -Wno-format \
        -I"$BS_LSC_SRC" -I"$BS_WINE_INC_BUILD" -I"$BS_WINE_INC_SRC" \
        -D__WINESRC__ -DSTEAM_API_EXPORTS -Dprivate=public -Dprotected=public -DWINE_UNIX_LIB \
        -fPIC -fasynchronous-unwind-tables -g -O2 \
        -c "$BS_LSC_SRC/$cpp" -o "$out"
' _

# 6. Link in exact Makefile.in SOURCES order against our patched ntdll.so
OBJ_ARGS=()
while IFS= read -r cpp; do
    [ -n "$cpp" ] || continue
    obj="$OBJ_DIR/${cpp%.cpp}.o"
    [ -f "$obj" ] || { echo "[FAIL] missing compiled object $obj" >&2; exit 1; }
    OBJ_ARGS+=("$obj")
done <<< "$CPP_LIST"

echo "==> Linking $OUT_SO..."
clang -arch arm64 -mmacosx-version-min="$MIN_VER" -dynamiclib \
    -install_name @rpath/lsteamclient.so -Wl,-rpath,@loader_path/ \
    "${OBJ_ARGS[@]}" "$NTDLL_SO" -lc++ -Wl,-undefined,dynamic_lookup \
    -o "$OUT_SO.part"
mv -f "$OUT_SO.part" "$OUT_SO"

# 7. Mechanical verification gates
verify_lsteamclient_so "$OUT_SO"
ARCH="$(lipo -archs "$OUT_SO")"
SIZE="$(stat -f %z "$OUT_SO")"

printf '%s\n' "$WANT_STAMP" > "$STAMP_FILE"
echo "[PASS] Built guest_window-aware $OUT_SO ($ARCH, $SIZE bytes, sha=$(shasum -a 256 "$OUT_SO" | cut -c1-16), linker-signed)"
