#!/bin/sh
# Blacksmith/scripts/run_c2.sh
# Clean, self-contained launcher for Parallel In-Process Blacksmith C2 on BlacksmithWINE.app.
# Zero wayback/ or c2-prototype/ dependencies.
#
# Usage:
#   ./scripts/run_c2.sh [--headless] [--dxvk] [--vkd3d] [--use-build] [--prefix DIR] <app.exe> [args...]
set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BS_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
WINE_APP="${BS_WINE_APP:-$BS_ROOT/../BlacksmithWINE.app}"
CX_ROOT="$WINE_APP/Contents/SharedSupport/CrossOver"
WINE_BIN="$CX_ROOT/bin/wine"
WINE_LIB="$CX_ROOT/lib/wine"

HEADLESS=0
USE_DXVK=0
USE_VKD3D=0
USE_BUILD=0
PREFIX="${WINEPREFIX:-$BS_ROOT/build/c2_prefix}"

while [ $# -gt 0 ]; do
    case "$1" in
        --headless)  HEADLESS=1; shift ;;
        --dxvk)      USE_DXVK=1; shift ;;
        --vkd3d)     USE_VKD3D=1; shift ;;
        --use-build) USE_BUILD=1; shift ;;
        --prefix)    PREFIX="$2"; shift 2 ;;
        --help|-h)
            echo "Usage: $0 [--headless] [--dxvk] [--vkd3d] [--use-build] [--prefix DIR] <app.exe> [args...]"
            exit 0 ;;
        *) break ;;
    esac
done

if [ $# -lt 1 ]; then
    echo "Error: missing executable path" >&2
    exit 1
fi

if [ ! -x "$WINE_BIN" ]; then
    echo "Error: BlacksmithWINE.app not found at $WINE_APP" >&2
    exit 1
fi

# Ensure Blacksmith C2 ARM64 UnixLib + ARM64EC/i386 PE DLLs are available.
PE_SRC_DIR="$WINE_LIB/aarch64-windows"
PE32_SRC_DIR="$WINE_LIB/i386-windows"
if [ "$USE_BUILD" = "1" ] && [ -f "$BS_ROOT/build/bs_forge_ingress.so" ] && [ -f "$BS_ROOT/build/arm64ec/vulkan-1.dll" ]; then
    PE_SRC_DIR="$BS_ROOT/build/arm64ec"
    if [ -f "$BS_ROOT/build/i386/vulkan-1.dll" ]; then
        PE32_SRC_DIR="$BS_ROOT/build/i386"
    fi
elif [ ! -f "$WINE_LIB/aarch64-unix/bs_forge_ingress.so" ] || \
     [ ! -f "$WINE_LIB/aarch64-windows/bs_forge_ingress.dll" ] || \
     [ ! -f "$WINE_LIB/aarch64-windows/vulkan-1.dll" ]; then
    make -C "$BS_ROOT" install-wine
fi

# Canonicalize prefix to an absolute path (Wine requires absolute WINEPREFIX)
mkdir -p "$PREFIX"
PREFIX="$(cd "$PREFIX" && pwd)"

# Initialize a fresh Wine prefix BEFORE staging Blacksmith/DXVK DLLs so wineboot
# does not overwrite staged system32/syswow64 DLLs with stock Wine builtins.
if [ ! -f "$PREFIX/system.reg" ]; then
    WINEPREFIX="$PREFIX" WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml=d" \
        "$WINE_BIN" wineboot --init >/dev/null 2>&1 || true
    WINEPREFIX="$PREFIX" "$CX_ROOT/bin/wineserver" -w >/dev/null 2>&1 || true
fi

if [ "$USE_BUILD" = "1" ] && [ -f "$BS_ROOT/build/bs_forge_ingress.so" ]; then
    BS_UNIX_STAGE="$PREFIX/.bs_build_unix"
    mkdir -p "$BS_UNIX_STAGE/aarch64-unix"
    ln -sfn "$BS_ROOT/build/bs_forge_ingress.so" "$BS_UNIX_STAGE/aarch64-unix/bs_forge_ingress.so"
    ln -sfn "$BS_ROOT/build/bs_forge_ingress.so" "$BS_UNIX_STAGE/bs_forge_ingress.so"
    if [ -f "$BS_ROOT/build/blacksmith.bsmith" ]; then
        ln -sfn "$BS_ROOT/build/blacksmith.bsmith" "$BS_UNIX_STAGE/aarch64-unix/blacksmith.bsmith"
        ln -sfn "$BS_ROOT/build/blacksmith.bsmith" "$BS_UNIX_STAGE/blacksmith.bsmith"
    fi
    export BS_UNIXLIB_PATH="$BS_ROOT/build/bs_forge_ingress.so"
    if [ -d "$BS_ROOT/build/i386" ]; then
        export WINEDLLPATH="$BS_UNIX_STAGE:$BS_ROOT/build/arm64ec:$BS_ROOT/build/i386${WINEDLLPATH:+:$WINEDLLPATH}"
    else
        export WINEDLLPATH="$BS_UNIX_STAGE:$BS_ROOT/build/arm64ec${WINEDLLPATH:+:$WINEDLLPATH}"
    fi
fi

# Stage ARM64EC PE DLLs into system32 and i386 WoW64 PE DLLs into syswow64 (non-destructively).
SYS32="$PREFIX/drive_c/windows/system32"
WOW64="$PREFIX/drive_c/windows/syswow64"
mkdir -p "$SYS32" "$WOW64"
cp -f "$PE_SRC_DIR/bs_forge_ingress.dll" "$SYS32/bs_forge_ingress.dll"
cp -f "$PE_SRC_DIR/vulkan-1.dll"         "$SYS32/vulkan-1.dll"
if [ -f "$PE32_SRC_DIR/bs_forge_ingress.dll" ]; then
    cp -f "$PE32_SRC_DIR/bs_forge_ingress.dll" "$WOW64/bs_forge_ingress.dll"
fi
if [ -f "$PE32_SRC_DIR/vulkan-1.dll" ]; then
    cp -f "$PE32_SRC_DIR/vulkan-1.dll" "$WOW64/vulkan-1.dll"
fi

# Stage self-contained .patron Wine PE DLLs, overrides, aliases, and Authenticode root certs
NGX_ROOT_JSON=""
PATRON_OVERRIDES=""
PATRONS_SCAN_DIR="${BLACKSMITH_PATRONS_DIR:-$HOME/Library/Application Support/Blacksmith/Patrons}"
if [ -d "$PATRONS_SCAN_DIR" ]; then
    for _pb in "$PATRONS_SCAN_DIR"/*.patron; do
        [ -d "$_pb/Contents/Resources/wine" ] || continue
        _mf="$_pb/Contents/Resources/manifest.conf"
        _ov="n"
        _req=""
        if [ -f "$_mf" ]; then
            _ov_raw="$(grep -E '^[[:space:]]*wine_override[[:space:]]*=' "$_mf" 2>/dev/null | head -n 1 | sed 's/^[^=]*=//' | tr -d ' \t\r' || true)"
            case "$_ov_raw" in
                native)         _ov="n" ;;
                builtin)        _ov="b" ;;
                disabled)       _ov="d" ;;
                native,builtin) _ov="n,b" ;;
                builtin,native) _ov="b,n" ;;
            esac
            _req="$(grep -E '^[[:space:]]*wine_requires_staged[[:space:]]*=' "$_mf" 2>/dev/null | head -n 1 | sed 's/^[^=]*=//' | tr -d ' \t\r' || true)"
        fi
        _ok64=1
        _ok32=1
        if [ -n "$_req" ]; then
            [ -f "$SYS32/$_req" ] || _ok64=0
            [ -f "$WOW64/$_req" ] || _ok32=0
        fi
        _p64=""
        if [ -d "$_pb/Contents/Resources/wine/arm64ec" ]; then
            _p64="$_pb/Contents/Resources/wine/arm64ec"
        elif [ -d "$_pb/Contents/Resources/wine/x64" ]; then
            _p64="$_pb/Contents/Resources/wine/x64"
        fi
        if [ "$_ok64" = "1" ] && [ -n "$_p64" ]; then
            for _dll in "$_p64"/*.dll; do
                if [ -f "$_dll" ]; then
                    _bn="$(basename "$_dll")"
                    cp -f "$_dll" "$SYS32/$_bn"
                    _st="${_bn%.dll}"
                    PATRON_OVERRIDES="${PATRON_OVERRIDES:+${PATRON_OVERRIDES};}${_st}=${_ov}"
                fi
            done
        fi
        if [ "$_ok32" = "1" ] && [ -d "$_pb/Contents/Resources/wine/i386" ]; then
            for _dll in "$_pb/Contents/Resources/wine/i386"/*.dll; do
                if [ -f "$_dll" ]; then
                    _bn="$(basename "$_dll")"
                    cp -f "$_dll" "$WOW64/$_bn"
                    _st="${_bn%.dll}"
                    case ";${PATRON_OVERRIDES};" in
                        *";${_st}="*) ;;
                        *) PATRON_OVERRIDES="${PATRON_OVERRIDES:+${PATRON_OVERRIDES};}${_st}=${_ov}" ;;
                    esac
                fi
            done
        fi
        if [ "$_ok64" = "1" ] && [ -f "$_mf" ] && [ -n "$_p64" ]; then
            _aliases="$(grep -E '^[[:space:]]*wine_dll_alias[[:space:]]*=' "$_mf" 2>/dev/null | sed 's/^[^=]*=//' | tr -d ' \t\r' || true)"
            for _val in $_aliases; do
                _dst="${_val%%:*}"
                _src="${_val#*:}"
                if [ -n "$_dst" ] && [ -n "$_src" ] && [ -f "$_p64/$_src" ]; then
                    cp -f "$_p64/$_src" "$SYS32/$_dst"
                    _st="${_dst%.dll}"
                    PATRON_OVERRIDES="${PATRON_OVERRIDES:+${PATRON_OVERRIDES};}${_st}=${_ov}"
                fi
            done
        fi
        if [ -z "$NGX_ROOT_JSON" ] && [ -f "$_pb/Contents/Resources/wine/bs_ngx_root.json" ]; then
            NGX_ROOT_JSON="$_pb/Contents/Resources/wine/bs_ngx_root.json"
        fi
    done
fi

DXVK_OVERRIDES=""
if [ "$USE_DXVK" = "1" ]; then
    if [ -n "${BLACKSMITH_DXVK_DIR:-}" ] && [ -d "$BLACKSMITH_DXVK_DIR" ]; then
        for _dn in d3d8.dll d3d9.dll d3d10.dll d3d10_1.dll d3d10core.dll d3d11.dll dxgi.dll; do
            if [ -f "$BLACKSMITH_DXVK_DIR/x64/$_dn" ]; then
                cp -f "$BLACKSMITH_DXVK_DIR/x64/$_dn" "$SYS32/$_dn"
                _st="${_dn%.dll}"
                DXVK_OVERRIDES="${DXVK_OVERRIDES:+${DXVK_OVERRIDES};}${_st}=n"
            fi
            if [ -f "$PE32_SRC_DIR/vulkan-1.dll" ] && [ -f "$BLACKSMITH_DXVK_DIR/x32/$_dn" ]; then
                cp -f "$BLACKSMITH_DXVK_DIR/x32/$_dn" "$WOW64/$_dn"
            fi
        done
    elif [ ! -f "$SYS32/d3d11.dll" ] || [ ! -f "$SYS32/dxgi.dll" ]; then
        echo "Error: --dxvk requires dxvk.patron in BLACKSMITH_PATRONS_DIR ($PATRONS_SCAN_DIR)" >&2
        exit 1
    fi
    if [ -z "${BLACKSMITH_PATRONS_CONF:-}" ] && [ -f "$BS_ROOT/shopkeep/runner/patrons.conf" ]; then
        export BLACKSMITH_PATRONS_CONF="$BS_ROOT/shopkeep/runner/patrons.conf"
    fi
fi

if [ "$USE_VKD3D" = "1" ]; then
    VKD3D_DIR="${BLACKSMITH_VKD3D_DIR:-$BS_ROOT/build/vkd3d}"
    if [ ! -f "$SYS32/dxgi.dll" ] && [ -n "${BLACKSMITH_DXVK_DIR:-}" ] && [ -f "$BLACKSMITH_DXVK_DIR/x64/dxgi.dll" ]; then
        cp -f "$BLACKSMITH_DXVK_DIR/x64/dxgi.dll" "$SYS32/dxgi.dll"
        DXVK_OVERRIDES="${DXVK_OVERRIDES:+${DXVK_OVERRIDES};}dxgi=n"
        if [ -f "$PE32_SRC_DIR/vulkan-1.dll" ] && [ -f "$BLACKSMITH_DXVK_DIR/x32/dxgi.dll" ]; then
            cp -f "$BLACKSMITH_DXVK_DIR/x32/dxgi.dll" "$WOW64/dxgi.dll"
        fi
    fi
    for _dn in d3d12.dll d3d12core.dll; do
        if [ -f "$VKD3D_DIR/x64/$_dn" ]; then
            cp -f "$VKD3D_DIR/x64/$_dn" "$SYS32/$_dn"
            _st="${_dn%.dll}"
            DXVK_OVERRIDES="${DXVK_OVERRIDES:+${DXVK_OVERRIDES};}${_st}=n"
        fi
        if [ -f "$PE32_SRC_DIR/vulkan-1.dll" ] && [ -f "$VKD3D_DIR/x86/$_dn" ]; then
            cp -f "$VKD3D_DIR/x86/$_dn" "$WOW64/$_dn"
        fi
    done
    if [ -z "${BLACKSMITH_PATRONS_CONF:-}" ] && [ -f "$BS_ROOT/shopkeep/runner/patrons.conf" ]; then
        export BLACKSMITH_PATRONS_CONF="$BS_ROOT/shopkeep/runner/patrons.conf"
    fi
fi

export WINEPREFIX="$PREFIX"
export WINEDLLOVERRIDES="vulkan-1=n;winevulkan=d;bs_forge_ingress=n${PATRON_OVERRIDES:+;$PATRON_OVERRIDES}${DXVK_OVERRIDES:+;$DXVK_OVERRIDES};mscoree,mshtml=${WINEDLLOVERRIDES:+;$WINEDLLOVERRIDES}"

# When DLSS/FAKE_NV is active, ensure wintrust SIP + Blacksmith NGX Authenticode root CA are seeded in system.reg
if [ "${MTLF_FAKE_NV:-0}" = "1" ] && [ -n "$NGX_ROOT_JSON" ] && [ -f "$NGX_ROOT_JSON" ]; then
    if [ ! -f "$PREFIX/system.reg" ] || ! grep -qi 'C689AAB8-8E78-11D0-8C47-00C04FC295EE' "$PREFIX/system.reg" 2>/dev/null; then
        "$WINE_BIN" regsvr32 /s wintrust.dll >/dev/null 2>&1 || true
    fi
    if [ -f "$PREFIX/system.reg" ]; then
        "$CX_ROOT/bin/wineserver" -k >/dev/null 2>&1 || true
        "$CX_ROOT/bin/wineserver" -w >/dev/null 2>&1 || true
        /usr/bin/python3 - "$PREFIX/system.reg" "$NGX_ROOT_JSON" <<'PY' 2>/dev/null || true
import json, os, re, sys, time
reg_path, root_json = sys.argv[1], sys.argv[2]
with open(root_json, "r", encoding="ascii") as rf:
    meta = json.load(rf)
sha1, blob_hex = meta.get("sha1", ""), meta.get("blob_hex", "")
if sha1 and blob_hex:
    with open(reg_path, "r", encoding="utf-8", errors="surrogateescape") as f:
        lines = f.readlines()
    sec_key = f"Software\\\\Microsoft\\\\SystemCertificates\\\\Root\\\\Certificates\\\\{sha1}"
    hdr_re = re.compile(r'^\[' + re.escape(sec_key) + r'\](?:\s|$)', re.I)
    if not any(hdr_re.match(ln) for ln in lines):
        if lines and not lines[-1].endswith("\n"):
            lines[-1] += "\n"
        lines.extend(["\n", f"[{sec_key}] {int(time.time())}\n", f'"Blob"=hex:{blob_hex}\n', "\n"])
        tmp = reg_path + ".bs.tmp"
        with open(tmp, "w", encoding="utf-8", errors="surrogateescape") as f:
            f.writelines(lines)
        os.replace(tmp, reg_path)
PY
    fi
fi
if [ "$HEADLESS" = "1" ]; then
    export MTLF_VK_HEADLESS=1
fi
if [ "${BLACKSMITH_CAPTURE:-0}" = "1" ] || [ "${Blacksmith_Capture:-0}" = "1" ]; then
    BS_CAP_DIR="${BLACKSMITH_CAPTURE_DIR:-$PREFIX/blacksmith-capture}"
    mkdir -p "$BS_CAP_DIR"
    export BS_CAPTURE_DIR="$BS_CAP_DIR"
    export MTLF_VK_CAPTURE_DIR="$BS_CAP_DIR"
    export MTLF_VK_STATS=1
    export MTLF_VK_STATS_PATH="Z:${BS_CAP_DIR}/vk_stats.txt"
fi

exec "$WINE_BIN" "$@"
