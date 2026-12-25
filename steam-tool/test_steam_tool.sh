#!/bin/sh
# Blacksmith/steam-tool/test_steam_tool.sh
# End-to-end verification for Blacksmith's thin `steam-tool/run` -> `bs_shopkeep_runner`
# launcher (zero NotProton runner, zero Python, zero NOTPROTON_ENV_*):
#   T1: bs_display_seed publishes valid live macOS .display state
#   T2: getcompatpath & getnativepath verbs round-trip via steam-tool/run
#   T3: waitforexitandrun x64 staging, wineblacksmith registry, direct env & restore (+ DLSS opt-in)
#   T4: BLACKSMITH_CAPTURE=1 routes captures to <GameDir>/Blacksmith/Nibbler + fallback
#   T5: BLACKSMITH_WINDOWED=1 / BLACKSMITH_FULLSCREEN=0 / BLACKSMITH_HEADLESS=1 opt-outs
#   T6: Unified <GameDir>/Blacksmith/Cache layout, legacy migration & override precedence
#   T7: Steam Overlay env preservation, ISOLATE_OVERLAY=1 default, NO_OVERLAY=1 & passthrough
#   T8: DLSS auto-detection (nvngx_dlss.dll), system.reg NGXCore + root CA & byte-exact restore
#   T9: App-backed `app-root` launches directly from mock Blacksmith.app (incl. Patrons/ & Shelves/)
#   T10: 32-bit x86 WoW64 syswow64 staging, 64 MiB UMA default, fail-closed dxvk/x32 gating & restore
set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BS_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
RUN_SH="$SCRIPT_DIR/run"
SEED="$BS_ROOT/build/bs_display_seed"
SCENE_EXE="$BS_ROOT/benchmarks/scenes_vk/vk_compile_scene.exe"
X86_PE="$BS_ROOT/build/i386/vulkan-1.dll"

fails=0
TMP_DIR="$(mktemp -d /tmp/bs_steam_test.XXXXXX)"
trap 'rm -rf "$TMP_DIR"' EXIT

echo "=== T1: bs_display_seed publishes valid .display state ==="
if [ ! -x "$SEED" ]; then
    echo "[FAIL] T1: missing $SEED"
    exit 1
fi
"$SEED" "$TMP_DIR/bs_reg"
if [ ! -s "$TMP_DIR/bs_reg.display" ]; then
    echo "[FAIL] T1: $TMP_DIR/bs_reg.display not written"
    fails=$((fails + 1))
else
    echo "[PASS] T1: display state published ($(wc -c < "$TMP_DIR/bs_reg.display" | tr -d ' ') bytes)"
fi

echo "=== T2: steam-tool/run getcompatpath & getnativepath verbs ==="
t2_fails_before=$fails
MOCK_PFX="$TMP_DIR/compatdata"
mkdir -p "$MOCK_PFX/pfx/drive_c/windows/system32" "$MOCK_PFX/pfx/drive_c/windows/syswow64"
cp_bare="$(STEAM_COMPAT_DATA_PATH="$MOCK_PFX" "$RUN_SH" getcompatpath)"
cp_z="$(STEAM_COMPAT_DATA_PATH="$MOCK_PFX" "$RUN_SH" getcompatpath "/tmp/foo/game.exe")"
cp_c="$(STEAM_COMPAT_DATA_PATH="$MOCK_PFX" "$RUN_SH" getcompatpath "$MOCK_PFX/pfx/drive_c/app/bin.exe")"
np_c="$(STEAM_COMPAT_DATA_PATH="$MOCK_PFX" "$RUN_SH" getnativepath 'C:\app\bin.exe')"
np_z="$(STEAM_COMPAT_DATA_PATH="$MOCK_PFX" "$RUN_SH" getnativepath 'Z:\tmp\foo\game.exe')"
[ "$cp_bare" = "$MOCK_PFX" ] || { echo "[FAIL] T2a: bare=$cp_bare"; fails=$((fails + 1)); }
[ "$cp_z" = 'Z:\tmp\foo\game.exe' ] || { echo "[FAIL] T2b: z=$cp_z"; fails=$((fails + 1)); }
[ "$cp_c" = 'C:\app\bin.exe' ] || { echo "[FAIL] T2c: c=$cp_c"; fails=$((fails + 1)); }
[ "$np_c" = "$MOCK_PFX/pfx/drive_c/app/bin.exe" ] || { echo "[FAIL] T2d: np_c=$np_c"; fails=$((fails + 1)); }
[ "$np_z" = "/tmp/foo/game.exe" ] || { echo "[FAIL] T2e: np_z=$np_z"; fails=$((fails + 1)); }
[ "$fails" -eq "$t2_fails_before" ] && echo "[PASS] T2: getcompatpath & getnativepath round-trips verified"

echo "=== T3: waitforexitandrun staging, wineblacksmith registry, direct env & restore ==="
t3_fails_before=$fails
printf "STOCK_VK_ORIG" > "$MOCK_PFX/pfx/drive_c/windows/system32/vulkan-1.dll"
cat > "$MOCK_PFX/pfx/user.reg" <<'REG'
WINE REGISTRY Version 2

[Software\\Wine\\Drivers] 1700000000
"Graphics"="mac"
REG

MOCK_WINE="$TMP_DIR/mock_wine.sh"
cat > "$MOCK_WINE" <<'MW'
#!/bin/sh
set -eu
OUT="$MOCK_ASSERT_OUT"
SYS32="$WINEPREFIX/drive_c/windows/system32"
WOW64="$WINEPREFIX/drive_c/windows/syswow64"
{
    echo "ARG1=${1:-}"
    echo "VK_LINK=$(readlink "$SYS32/vulkan-1.dll" || echo NONE)"
    echo "ING_LINK=$(readlink "$SYS32/bs_forge_ingress.dll" || echo NONE)"
    echo "XESS_LINK=$(readlink "$SYS32/libxess.dll" || echo NONE)"
    echo "FSR_LINK=$(readlink "$SYS32/amd_fidelityfx_vk.dll" || echo NONE)"
    echo "NVNGX_LINK=$(readlink "$SYS32/_nvngx.dll" || echo NONE)"
    echo "SL_LINK=$(readlink "$SYS32/sl.interposer.dll" || echo NONE)"
    echo "DRV64_LINK=$(readlink "$SYS32/wineblacksmith.drv" || echo NONE)"
    echo "DRV32_LINK=$(readlink "$WOW64/wineblacksmith.drv" || echo NONE)"
    echo "GFX_REG=$(grep '"Graphics"=' "$WINEPREFIX/user.reg" || echo NONE)"
    echo "WINEDLLOVERRIDES=${WINEDLLOVERRIDES:-}"
    echo "WINEDLLPATH=${WINEDLLPATH:-}"
    echo "DISP_SEED_EXISTS=$(test -s "${MTLF_REGION:-}.display" && echo 1 || echo 0)"
    echo "DISABLE_VSYNC=${MTLF_DISABLE_VSYNC:-}"
    echo "FAKE_NV=${MTLF_FAKE_NV:-}"
    echo "FULLSCREEN=${BLACKSMITH_FULLSCREEN:-}"
    echo "NP_LEAK=$(env | grep -c '^NOTPROTON_ENV_' || true)"
} > "$OUT"
MW
chmod +x "$MOCK_WINE"

MOCK_PATRONS="$TMP_DIR/mock_patrons"
mkdir -p "$MOCK_PATRONS/xess.patron/Contents/MacOS" \
         "$MOCK_PATRONS/xess.patron/Contents/Resources/wine/arm64ec" \
         "$MOCK_PATRONS/fsr.patron/Contents/MacOS" \
         "$MOCK_PATRONS/fsr.patron/Contents/Resources/wine/arm64ec" \
         "$MOCK_PATRONS/dlss.patron/Contents/MacOS" \
         "$MOCK_PATRONS/dlss.patron/Contents/Resources/wine/arm64ec"
printf 'STUB' > "$MOCK_PATRONS/xess.patron/Contents/MacOS/xess"
printf 'schema = 1\nstem = xess\nexec = xess\nwine_dlls = libxess.dll, libxess_fg.dll\nwine_override = native\n' > "$MOCK_PATRONS/xess.patron/Contents/Resources/manifest.conf"
printf 'MZ' > "$MOCK_PATRONS/xess.patron/Contents/Resources/wine/arm64ec/libxess.dll"
printf 'MZ' > "$MOCK_PATRONS/xess.patron/Contents/Resources/wine/arm64ec/libxess_fg.dll"
printf 'STUB' > "$MOCK_PATRONS/fsr.patron/Contents/MacOS/fsr"
printf 'schema = 1\nstem = fsr\nexec = fsr\nwine_dlls = amd_fidelityfx_vk.dll\nwine_override = native\n' > "$MOCK_PATRONS/fsr.patron/Contents/Resources/manifest.conf"
printf 'MZ' > "$MOCK_PATRONS/fsr.patron/Contents/Resources/wine/arm64ec/amd_fidelityfx_vk.dll"
printf 'STUB' > "$MOCK_PATRONS/dlss.patron/Contents/MacOS/dlss"
printf 'schema = 1\nstem = dlss\nexec = dlss\nwine_gate = dlss\nwine_dlls = _nvngx.dll, sl.interposer.dll\nwine_dll_alias = nvngx.dll : _nvngx.dll\nwine_dll_alias = nvngx_dlss.dll : _nvngx.dll\nwine_dll_alias = nvngx_dlssg.dll : _nvngx.dll\nwine_dll_alias = nvngx_dlssd.dll : _nvngx.dll\nwine_cert = bs_ngx_root.json\nwine_override = native\n' > "$MOCK_PATRONS/dlss.patron/Contents/Resources/manifest.conf"
printf 'MZ' > "$MOCK_PATRONS/dlss.patron/Contents/Resources/wine/arm64ec/_nvngx.dll"
printf 'MZ' > "$MOCK_PATRONS/dlss.patron/Contents/Resources/wine/arm64ec/sl.interposer.dll"
printf '{\n  "sha1": "AABBCCDD11223344",\n  "blob_hex": "01,02,03,04"\n}\n' > "$MOCK_PATRONS/dlss.patron/Contents/Resources/wine/bs_ngx_root.json"

MOCK_DRV="$TMP_DIR/mock_drv"
mkdir -p "$MOCK_DRV/aarch64-unix" "$MOCK_DRV/aarch64-windows" "$MOCK_DRV/i386-windows"
printf 'DRVSO' > "$MOCK_DRV/aarch64-unix/wineblacksmith.so"
printf 'DRV64' > "$MOCK_DRV/aarch64-windows/wineblacksmith.drv"
printf 'DRV32' > "$MOCK_DRV/i386-windows/wineblacksmith.drv"

env -u BLACKSMITH_WINDOWED -u BLACKSMITH_FULLSCREEN -u BLACKSMITH_HEADLESS -u MTLF_ENABLE_DLSS -u MTLF_FAKE_NV -u BLACKSMITH_DLSS \
    BLACKSMITH_PATRONS_DIR="$MOCK_PATRONS" \
    BLACKSMITH_DRV_DIR="$MOCK_DRV" \
    STEAM_COMPAT_DATA_PATH="$MOCK_PFX" \
    STEAM_COMPAT_APP_ID="99999" \
    BLACKSMITH_WINE_LOADER="$MOCK_WINE" \
    MOCK_ASSERT_OUT="$TMP_DIR/t3.txt" \
    "$RUN_SH" --direct-wine --no-app-bundle waitforexitandrun "$SCENE_EXE" --headless

grep -q "VK_LINK=.*arm64ec/vulkan-1.dll" "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: vulkan-1.dll not linked"; fails=$((fails + 1)); }
grep -q "ING_LINK=.*arm64ec/bs_forge_ingress.dll" "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: bs_forge_ingress.dll not linked"; fails=$((fails + 1)); }
grep -q "XESS_LINK=.*arm64ec/libxess.dll" "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: libxess.dll not linked"; fails=$((fails + 1)); }
grep -q "FSR_LINK=.*arm64ec/amd_fidelityfx_vk.dll" "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: amd_fidelityfx_vk.dll not linked"; fails=$((fails + 1)); }
grep -q "NVNGX_LINK=NONE" "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: _nvngx.dll unexpectedly linked"; fails=$((fails + 1)); }
grep -q "SL_LINK=NONE" "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: sl.interposer.dll unexpectedly linked"; fails=$((fails + 1)); }
grep -q "FAKE_NV=$" "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: FAKE_NV should be unset by default"; fails=$((fails + 1)); }
grep -q "DRV64_LINK=.*aarch64-windows/wineblacksmith.drv" "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: wineblacksmith.drv (64) not linked"; fails=$((fails + 1)); }
grep -q "DRV32_LINK=.*i386-windows/wineblacksmith.drv" "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: wineblacksmith.drv (32) not linked"; fails=$((fails + 1)); }
grep -q 'GFX_REG="Graphics"="blacksmith"' "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: Graphics driver not blacksmith"; fails=$((fails + 1)); }
grep -q "WINEDLLOVERRIDES=.*vulkan-1=n" "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: missing vulkan-1=n"; fails=$((fails + 1)); }
grep -q "WINEDLLOVERRIDES=.*winevulkan=d" "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: missing winevulkan=d"; fails=$((fails + 1)); }
grep -q "WINEDLLOVERRIDES=.*bs_forge_ingress=n" "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: missing bs_forge_ingress=n"; fails=$((fails + 1)); }
grep -q "WINEDLLOVERRIDES=.*winemac.drv=d" "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: missing winemac.drv=d"; fails=$((fails + 1)); }
grep -q "WINEDLLPATH=.*\.blacksmith-app/dllpath" "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: missing arch-structured dllpath root"; fails=$((fails + 1)); }
! grep -q "WINEDLLPATH=.*Program Files (x86)/Steam" "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: flat 64-bit Steam dir leaked into WINEDLLPATH"; fails=$((fails + 1)); }
! grep -q "WINEDLLPATH=.*arm64ec" "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: flat arm64ec dir leaked into WINEDLLPATH"; fails=$((fails + 1)); }
[ -s "$MOCK_PFX/blacksmith-run.log" ] || { echo "[FAIL] T3: blacksmith-run.log missing"; fails=$((fails + 1)); }
grep -q "DISP_SEED_EXISTS=1" "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: display seed missing during run"; fails=$((fails + 1)); }
grep -q "DISABLE_VSYNC=1" "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: direct MTLF_DISABLE_VSYNC=1 not set"; fails=$((fails + 1)); }
grep -q "FULLSCREEN=1" "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: direct BLACKSMITH_FULLSCREEN=1 not set"; fails=$((fails + 1)); }
grep -qx "NP_LEAK=0" "$TMP_DIR/t3.txt" || { echo "[FAIL] T3: NOTPROTON_ENV_* leaked!"; fails=$((fails + 1)); }
[ "$(cat "$MOCK_PFX/pfx/drive_c/windows/system32/vulkan-1.dll")" = "STOCK_VK_ORIG" ] || { echo "[FAIL] T3: stock vulkan-1.dll not restored"; fails=$((fails + 1)); }
[ ! -e "$MOCK_PFX/pfx/drive_c/windows/system32/bs_forge_ingress.dll" ] || { echo "[FAIL] T3: bs_forge_ingress.dll leaked"; fails=$((fails + 1)); }
[ ! -e "$MOCK_PFX/pfx/drive_c/windows/system32/wineblacksmith.drv" ] || { echo "[FAIL] T3: wineblacksmith.drv leaked"; fails=$((fails + 1)); }
grep -q '"Graphics"="mac"' "$MOCK_PFX/pfx/user.reg" || { echo "[FAIL] T3: user.reg not restored to mac"; fails=$((fails + 1)); }

# T3b: Opt-in MTLF_ENABLE_DLSS=1
BLACKSMITH_PATRONS_DIR="$MOCK_PATRONS" \
STEAM_COMPAT_DATA_PATH="$MOCK_PFX" \
STEAM_COMPAT_APP_ID="99999" \
BLACKSMITH_WINE_LOADER="$MOCK_WINE" \
MTLF_ENABLE_DLSS=1 \
MOCK_ASSERT_OUT="$TMP_DIR/t3b.txt" \
"$RUN_SH" --direct-wine --no-app-bundle waitforexitandrun "$SCENE_EXE" --headless
grep -q "NVNGX_LINK=.*arm64ec/_nvngx.dll" "$TMP_DIR/t3b.txt" || { echo "[FAIL] T3b: _nvngx.dll not linked"; fails=$((fails + 1)); }
grep -q "SL_LINK=.*arm64ec/sl.interposer.dll" "$TMP_DIR/t3b.txt" || { echo "[FAIL] T3b: sl.interposer.dll not linked"; fails=$((fails + 1)); }
grep -q "FAKE_NV=1" "$TMP_DIR/t3b.txt" || { echo "[FAIL] T3b: direct MTLF_FAKE_NV=1 not set"; fails=$((fails + 1)); }
[ ! -e "$MOCK_PFX/pfx/drive_c/windows/system32/_nvngx.dll" ] || { echo "[FAIL] T3b: _nvngx.dll leaked"; fails=$((fails + 1)); }
[ "$fails" -eq "$t3_fails_before" ] && echo "[PASS] T3: waitforexitandrun direct staging, registry, zero NOTPROTON_ENV_* & restore verified"

echo "=== T4: BLACKSMITH_CAPTURE=1 routes captures to <GameDir>/Blacksmith/Nibbler + fallback ==="
t4_fails_before=$fails
MOCK_WINE_CAP="$TMP_DIR/mock_wine_cap.sh"
cat > "$MOCK_WINE_CAP" <<'MWC'
#!/bin/sh
set -eu
{
    echo "BS_CAP_DIR=${BS_CAPTURE_DIR:-}"
    echo "CAP_DIR=${MTLF_VK_CAPTURE_DIR:-}"
    echo "CAP_STATS=${MTLF_VK_STATS:-}"
    echo "CAP_STATS_PATH=${MTLF_VK_STATS_PATH:-}"
    echo "DATA_DIR=${BS_DATA_DIR:-}"
} > "$MOCK_T4_OUT"
MWC
chmod +x "$MOCK_WINE_CAP"
MOCK_GAME_T4="$TMP_DIR/mock_game_t4"
mkdir -p "$MOCK_GAME_T4"
env -u BS_CAPTURE_DIR -u MTLF_VK_CAPTURE_DIR -u BS_DATA_DIR -u BLACKSMITH_DATA_DIR \
    STEAM_COMPAT_INSTALL_PATH="$MOCK_GAME_T4" \
    STEAM_COMPAT_DATA_PATH="$MOCK_PFX" \
    STEAM_COMPAT_APP_ID="99999" \
    BLACKSMITH_WINE_LOADER="$MOCK_WINE_CAP" \
    BLACKSMITH_CAPTURE=1 \
    MOCK_T4_OUT="$TMP_DIR/t4a.txt" \
    "$RUN_SH" --direct-wine --no-app-bundle waitforexitandrun "$SCENE_EXE" --headless
grep -qx "BS_CAP_DIR=$MOCK_GAME_T4/Blacksmith/Nibbler" "$TMP_DIR/t4a.txt" || { echo "[FAIL] T4a: BS_CAPTURE_DIR mismatch"; fails=$((fails + 1)); }
grep -qx "CAP_DIR=$MOCK_GAME_T4/Blacksmith/Nibbler" "$TMP_DIR/t4a.txt" || { echo "[FAIL] T4a: MTLF_VK_CAPTURE_DIR mismatch"; fails=$((fails + 1)); }
grep -qx "CAP_STATS=1" "$TMP_DIR/t4a.txt" || { echo "[FAIL] T4a: MTLF_VK_STATS mismatch"; fails=$((fails + 1)); }
grep -qx "CAP_STATS_PATH=Z:$MOCK_GAME_T4/Blacksmith/Nibbler/vk_stats.txt" "$TMP_DIR/t4a.txt" || { echo "[FAIL] T4a: MTLF_VK_STATS_PATH mismatch"; fails=$((fails + 1)); }
[ -d "$MOCK_GAME_T4/Blacksmith/Nibbler" ] || { echo "[FAIL] T4a: Nibbler dir not created"; fails=$((fails + 1)); }

env -u STEAM_COMPAT_INSTALL_PATH -u BS_CAPTURE_DIR -u MTLF_VK_CAPTURE_DIR -u BS_DATA_DIR -u BLACKSMITH_DATA_DIR \
    STEAM_COMPAT_DATA_PATH="$MOCK_PFX" \
    STEAM_COMPAT_APP_ID="99999" \
    BLACKSMITH_WINE_LOADER="$MOCK_WINE_CAP" \
    BLACKSMITH_CAPTURE=1 \
    MOCK_T4_OUT="$TMP_DIR/t4b.txt" \
    "$RUN_SH" --direct-wine --no-app-bundle waitforexitandrun "$SCENE_EXE" --headless
grep -qx "CAP_DIR=$MOCK_PFX/Blacksmith/Nibbler" "$TMP_DIR/t4b.txt" || { echo "[FAIL] T4b: fallback capture dir mismatch"; fails=$((fails + 1)); }
[ "$fails" -eq "$t4_fails_before" ] && echo "[PASS] T4: BLACKSMITH_CAPTURE=1 routing + fallback verified"

echo "=== T5: BLACKSMITH_WINDOWED=1 / BLACKSMITH_FULLSCREEN=0 / BLACKSMITH_HEADLESS=1 opt-outs ==="
t5_fails_before=$fails
env -u BLACKSMITH_FULLSCREEN -u BLACKSMITH_HEADLESS STEAM_COMPAT_DATA_PATH="$MOCK_PFX" BLACKSMITH_WINE_LOADER="$MOCK_WINE" \
    BLACKSMITH_WINDOWED=1 MOCK_ASSERT_OUT="$TMP_DIR/t5a.txt" \
    "$RUN_SH" --direct-wine --no-app-bundle waitforexitandrun "$SCENE_EXE"
grep -qx "FULLSCREEN=" "$TMP_DIR/t5a.txt" || { echo "[FAIL] T5a: WINDOWED=1 did not suppress FULLSCREEN"; fails=$((fails + 1)); }

env -u BLACKSMITH_WINDOWED -u BLACKSMITH_HEADLESS STEAM_COMPAT_DATA_PATH="$MOCK_PFX" BLACKSMITH_WINE_LOADER="$MOCK_WINE" \
    BLACKSMITH_FULLSCREEN=0 MOCK_ASSERT_OUT="$TMP_DIR/t5b.txt" \
    "$RUN_SH" --direct-wine --no-app-bundle waitforexitandrun "$SCENE_EXE"
grep -qx "FULLSCREEN=0" "$TMP_DIR/t5b.txt" || { echo "[FAIL] T5b: FULLSCREEN=0 was overwritten"; fails=$((fails + 1)); }

env -u BLACKSMITH_WINDOWED -u BLACKSMITH_FULLSCREEN STEAM_COMPAT_DATA_PATH="$MOCK_PFX" BLACKSMITH_WINE_LOADER="$MOCK_WINE" \
    BLACKSMITH_HEADLESS=1 MOCK_ASSERT_OUT="$TMP_DIR/t5c.txt" \
    "$RUN_SH" --direct-wine --no-app-bundle waitforexitandrun "$SCENE_EXE"
grep -qx "FULLSCREEN=" "$TMP_DIR/t5c.txt" || { echo "[FAIL] T5c: HEADLESS=1 did not suppress FULLSCREEN"; fails=$((fails + 1)); }
[ "$fails" -eq "$t5_fails_before" ] && echo "[PASS] T5: auto-fullscreen opt-outs verified"

echo "=== T6: Unified <GameDir>/Blacksmith/Cache layout, legacy migration & override precedence ==="
t6_fails_before=$fails
MOCK_WINE_CACHE="$TMP_DIR/mock_wine_cache.sh"
cat > "$MOCK_WINE_CACHE" <<'MWCACHE'
#!/bin/sh
set -eu
{
    echo "DATA_DIR=${BS_DATA_DIR:-}"
    echo "BS_PSO_CACHE=${BS_CORE_PSO_CACHE_PATH:-}"
    echo "LEGACY_PSO_CACHE=${MTLF_CORE_PSO_CACHE_PATH:-}"
    echo "PFX_CACHE=${MTLF_VK_PFX_CACHE_PATH:-}"
} > "$MOCK_T6_OUT"
MWCACHE
chmod +x "$MOCK_WINE_CACHE"

MOCK_GAME_T6="$TMP_DIR/mock_game_t6"
MOCK_PFX_T6="$TMP_DIR/compat_t6"
mkdir -p "$MOCK_GAME_T6" "$MOCK_PFX_T6/pfx/drive_c/windows/system32" "$MOCK_PFX_T6/pfx/drive_c/windows/syswow64" \
         "$MOCK_PFX_T6/blacksmith_shader_cache"
printf 'MAIN_MTLB' > "$MOCK_PFX_T6/blacksmith_shader_cache/blacksmith-pso.metallib"
printf 'SHARD1'    > "$MOCK_PFX_T6/blacksmith_shader_cache/blacksmith-pso.1.metallib"
printf 'PFX_PAT'   > "$MOCK_PFX_T6/blacksmith-pfx-patterns.bin"
printf 'WINE REGISTRY Version 2\n' > "$MOCK_PFX_T6/pfx/system.reg"
env -u BS_CORE_PSO_CACHE_PATH -u MTLF_CORE_PSO_CACHE_PATH -u MTLF_VK_PFX_CACHE_PATH -u BS_DATA_DIR -u BLACKSMITH_DATA_DIR \
    STEAM_COMPAT_INSTALL_PATH="${MOCK_GAME_T6}/" \
    STEAM_COMPAT_DATA_PATH="$MOCK_PFX_T6" \
    BLACKSMITH_WINE_LOADER="$MOCK_WINE_CACHE" \
    MOCK_T6_OUT="$TMP_DIR/t6a.txt" \
    "$RUN_SH" --direct-wine --no-app-bundle waitforexitandrun "$SCENE_EXE"
grep -qx "DATA_DIR=$MOCK_GAME_T6/Blacksmith" "$TMP_DIR/t6a.txt" || { echo "[FAIL] T6a: DATA_DIR mismatch"; fails=$((fails + 1)); }
grep -qx "BS_PSO_CACHE=$MOCK_GAME_T6/Blacksmith/Cache/blacksmith-pso.metallib" "$TMP_DIR/t6a.txt" || { echo "[FAIL] T6a: PSO mismatch"; fails=$((fails + 1)); }
[ "$(cat "$MOCK_GAME_T6/Blacksmith/Cache/blacksmith-pso.metallib" 2>/dev/null)" = "MAIN_MTLB" ] || { echo "[FAIL] T6a: legacy PSO not migrated"; fails=$((fails + 1)); }
[ "$(cat "$MOCK_GAME_T6/Blacksmith/Cache/blacksmith-pso.1.metallib" 2>/dev/null)" = "SHARD1" ] || { echo "[FAIL] T6a: legacy shard not migrated"; fails=$((fails + 1)); }
[ "$(cat "$MOCK_GAME_T6/Blacksmith/Cache/blacksmith-pfx-patterns.bin" 2>/dev/null)" = "PFX_PAT" ] || { echo "[FAIL] T6a: legacy PFX not migrated"; fails=$((fails + 1)); }
[ ! -d "$MOCK_PFX_T6/blacksmith_shader_cache" ] || { echo "[FAIL] T6a: legacy cache dir not cleaned"; fails=$((fails + 1)); }

CUSTOM_PSO="$TMP_DIR/custom_pso_dir/custom.metallib"
env -u BS_DATA_DIR -u BLACKSMITH_DATA_DIR \
    STEAM_COMPAT_INSTALL_PATH="$MOCK_GAME_T6" \
    STEAM_COMPAT_DATA_PATH="$MOCK_PFX_T6" \
    BS_CORE_PSO_CACHE_PATH="$CUSTOM_PSO" \
    MTLF_CORE_PSO_CACHE_PATH="$TMP_DIR/ignored/old.metallib" \
    BLACKSMITH_WINE_LOADER="$MOCK_WINE_CACHE" \
    MOCK_T6_OUT="$TMP_DIR/t6b.txt" \
    "$RUN_SH" --direct-wine --no-app-bundle waitforexitandrun "$SCENE_EXE"
grep -qx "BS_PSO_CACHE=$CUSTOM_PSO" "$TMP_DIR/t6b.txt" || { echo "[FAIL] T6b: explicit PSO override mismatch"; fails=$((fails + 1)); }
grep -qx "LEGACY_PSO_CACHE=$CUSTOM_PSO" "$TMP_DIR/t6b.txt" || { echo "[FAIL] T6b: legacy PSO mirror mismatch"; fails=$((fails + 1)); }
[ -d "$TMP_DIR/custom_pso_dir" ] || { echo "[FAIL] T6b: custom parent dir not created"; fails=$((fails + 1)); }
[ "$fails" -eq "$t6_fails_before" ] && echo "[PASS] T6: unified cache layout, migration & override precedence verified"

echo "=== T7: Steam Overlay env preservation, ISOLATE_OVERLAY=1 default & NO_OVERLAY=1 ==="
t7_fails_before=$fails
MOCK_WINE_OV="$TMP_DIR/mock_wine_ov.sh"
cat > "$MOCK_WINE_OV" <<'MWOV'
#!/bin/sh
{
    echo "STEAM_DYLD=${STEAM_DYLD_INSERT_LIBRARIES:-}"
    echo "ISOLATE_OV=${BLACKSMITH_ISOLATE_OVERLAY:-}"
    echo "MAX_HZ=${BLACKSMITH_PRESENT_MAX_HZ:-}"
} > "$MOCK_T7_OUT"
MWOV
chmod +x "$MOCK_WINE_OV"
env -u BLACKSMITH_NO_OVERLAY -u BLACKSMITH_ISOLATE_OVERLAY -u BLACKSMITH_PRESENT_MAX_HZ \
    STEAM_COMPAT_DATA_PATH="$MOCK_PFX" \
    STEAM_DYLD_INSERT_LIBRARIES="/fake/gameoverlayrenderer.dylib" \
    BLACKSMITH_WINE_LOADER="$MOCK_WINE_OV" \
    MOCK_T7_OUT="$TMP_DIR/t7a.txt" \
    "$RUN_SH" --direct-wine --no-app-bundle waitforexitandrun "$SCENE_EXE"
grep -qx "STEAM_DYLD=/fake/gameoverlayrenderer.dylib" "$TMP_DIR/t7a.txt" || { echo "[FAIL] T7a: STEAM_DYLD stripped"; fails=$((fails + 1)); }
grep -qx "ISOLATE_OV=1" "$TMP_DIR/t7a.txt" || { echo "[FAIL] T7a: ISOLATE_OVERLAY=1 default missing"; fails=$((fails + 1)); }

env BLACKSMITH_NO_OVERLAY=1 BLACKSMITH_ISOLATE_OVERLAY=0 BLACKSMITH_PRESENT_MAX_HZ=144 \
    STEAM_COMPAT_DATA_PATH="$MOCK_PFX" \
    STEAM_DYLD_INSERT_LIBRARIES="/fake/gameoverlayrenderer.dylib" \
    BLACKSMITH_WINE_LOADER="$MOCK_WINE_OV" \
    MOCK_T7_OUT="$TMP_DIR/t7b.txt" \
    "$RUN_SH" --direct-wine --no-app-bundle waitforexitandrun "$SCENE_EXE"
grep -qx "STEAM_DYLD=" "$TMP_DIR/t7b.txt" || { echo "[FAIL] T7b: NO_OVERLAY=1 did not unset STEAM_DYLD"; fails=$((fails + 1)); }
grep -qx "ISOLATE_OV=0" "$TMP_DIR/t7b.txt" || { echo "[FAIL] T7b: ISOLATE_OVERLAY=0 did not pass through"; fails=$((fails + 1)); }
grep -qx "MAX_HZ=144" "$TMP_DIR/t7b.txt" || { echo "[FAIL] T7b: PRESENT_MAX_HZ=144 did not pass through"; fails=$((fails + 1)); }
[ "$fails" -eq "$t7_fails_before" ] && echo "[PASS] T7: Steam Overlay env & direct user passthrough verified"

echo "=== T8: DLSS auto-detection, nvngx.dll staging, system.reg NGXCore + root CA & byte-exact restore ==="
t8_fails_before=$fails
MOCK_DLSS_DIR="$TMP_DIR/mock_dlss_game"
MOCK_NODLSS_DIR="$TMP_DIR/mock_nodlss_game"
MOCK_PFX_T8="$TMP_DIR/mock_pfx_t8"
mkdir -p "$MOCK_DLSS_DIR" "$MOCK_NODLSS_DIR" "$MOCK_PFX_T8/pfx/drive_c/windows/system32"
cp "$SCENE_EXE" "$MOCK_DLSS_DIR/game_dlss.exe"
: > "$MOCK_DLSS_DIR/nvngx_dlss.dll"
cp "$SCENE_EXE" "$MOCK_NODLSS_DIR/q2rtx_mock.exe"
printf 'WINE REGISTRY Version 2\n\n[Software\\\\Wine\\\\Drivers] 1700000000\n"Graphics"="mac"\n' > "$MOCK_PFX_T8/pfx/user.reg"
printf 'WINE REGISTRY Version 2\n\n[System\\\\ControlSet001\\\\Services\\\\BITS] 1700000000\n"Start"=dword:00000003\n' > "$MOCK_PFX_T8/pfx/system.reg"
cp "$MOCK_PFX_T8/pfx/system.reg" "$TMP_DIR/t8_sysreg_orig.txt"

MOCK_WINE_T8="$TMP_DIR/mock_wine_t8.sh"
cat > "$MOCK_WINE_T8" <<'MWT8'
#!/bin/sh
SYS32="$WINEPREFIX/drive_c/windows/system32"
SREG="$WINEPREFIX/system.reg"
{
    echo "FAKE_NV=${MTLF_FAKE_NV:-}"
    echo "NVNGX_U_LINK=$(readlink "$SYS32/_nvngx.dll" || echo NONE)"
    echo "NVNGX_LINK=$(readlink "$SYS32/nvngx.dll" || echo NONE)"
    echo "HAS_CTL_NGX=$(grep -c 'ControlSet001\\\\Services\\\\nvlddmkm\\\\NGXCore' "$SREG" || true)"
    echo "HAS_SW_NGX=$(grep -c 'NVIDIA Corporation\\\\Global\\\\NGXCore' "$SREG" || true)"
    echo "HAS_ROOT_CA=$(grep -c 'SystemCertificates\\\\Root\\\\Certificates\\\\' "$SREG" || true)"
} > "$MOCK_T8_OUT"
MWT8
chmod +x "$MOCK_WINE_T8"

env -u BLACKSMITH_NO_DLSS -u BLACKSMITH_FAKE_NV -u BLACKSMITH_DLSS -u MTLF_FAKE_NV -u MTLF_ENABLE_DLSS \
    BLACKSMITH_PATRONS_DIR="$MOCK_PATRONS" \
    STEAM_COMPAT_DATA_PATH="$MOCK_PFX_T8" \
    BLACKSMITH_WINE_LOADER="$MOCK_WINE_T8" \
    MOCK_T8_OUT="$TMP_DIR/t8a.txt" \
    "$RUN_SH" --direct-wine --no-app-bundle waitforexitandrun "$MOCK_DLSS_DIR/game_dlss.exe"
grep -qx "FAKE_NV=1" "$TMP_DIR/t8a.txt" || { echo "[FAIL] T8a: FAKE_NV not auto-enabled"; fails=$((fails + 1)); }
grep -q "NVNGX_U_LINK=.*arm64ec/_nvngx.dll" "$TMP_DIR/t8a.txt" || { echo "[FAIL] T8a: _nvngx.dll not linked"; fails=$((fails + 1)); }
grep -q "NVNGX_LINK=.*arm64ec/nvngx.dll" "$TMP_DIR/t8a.txt" || grep -q "NVNGX_LINK=.*arm64ec/_nvngx.dll" "$TMP_DIR/t8a.txt" || { echo "[FAIL] T8a: nvngx.dll not linked"; fails=$((fails + 1)); }
grep -qx "HAS_CTL_NGX=1" "$TMP_DIR/t8a.txt" || { echo "[FAIL] T8a: NGXCore not seeded"; fails=$((fails + 1)); }
grep -qx "HAS_SW_NGX=1" "$TMP_DIR/t8a.txt" || { echo "[FAIL] T8a: Global NGXCore not seeded"; fails=$((fails + 1)); }
grep -qx "HAS_ROOT_CA=1" "$TMP_DIR/t8a.txt" || { echo "[FAIL] T8a: NGX root cert not seeded"; fails=$((fails + 1)); }
cmp -s "$MOCK_PFX_T8/pfx/system.reg" "$TMP_DIR/t8_sysreg_orig.txt" || { echo "[FAIL] T8a: system.reg not restored byte-for-byte"; fails=$((fails + 1)); }
[ ! -e "$MOCK_PFX_T8/pfx/drive_c/windows/system32/nvngx.dll" ] || { echo "[FAIL] T8a: nvngx.dll leaked"; fails=$((fails + 1)); }

env BLACKSMITH_NO_DLSS=1 \
    BLACKSMITH_PATRONS_DIR="$MOCK_PATRONS" \
    STEAM_COMPAT_DATA_PATH="$MOCK_PFX_T8" \
    BLACKSMITH_WINE_LOADER="$MOCK_WINE_T8" \
    MOCK_T8_OUT="$TMP_DIR/t8b.txt" \
    "$RUN_SH" --direct-wine --no-app-bundle waitforexitandrun "$MOCK_DLSS_DIR/game_dlss.exe"
grep -qx "FAKE_NV=" "$TMP_DIR/t8b.txt" || { echo "[FAIL] T8b: NO_DLSS=1 did not suppress FAKE_NV"; fails=$((fails + 1)); }
grep -qx "NVNGX_LINK=NONE" "$TMP_DIR/t8b.txt" || { echo "[FAIL] T8b: NO_DLSS=1 staged nvngx.dll"; fails=$((fails + 1)); }
[ "$fails" -eq "$t8_fails_before" ] && echo "[PASS] T8: DLSS auto-detection, NGXCore/CA seeding & byte-exact restore verified"

echo "=== T9: App-backed app-root enforces strict BLACKSMITH_APP_DATA_DIR isolation (zero Resources/Patrons or build/ leak) ==="
t9_fails_before=$fails
MOCK_APP="$TMP_DIR/MockBlacksmith.app/Contents/Resources"
MOCK_APP_RT="$MOCK_APP/runtime"
MOCK_APP_DATA_T9="$TMP_DIR/mock_app_data_t9"
MOCK_COMPAT_T9="$TMP_DIR/mock_compat_t9"
MOCK_PFX_T9="$TMP_DIR/mock_pfx_t9"
mkdir -p "$MOCK_APP/Patrons/mock.patron/Contents/MacOS" "$MOCK_APP/Patrons/mock.patron/Contents/Resources" \
         "$MOCK_APP_RT/bin/arm64ec" "$MOCK_APP_RT/bin/drv/aarch64-unix" \
         "$MOCK_APP_RT/bin/drv/aarch64-windows" "$MOCK_APP_RT/bin/drv/i386-windows" \
         "$MOCK_APP_DATA_T9/Patrons" "$MOCK_APP_DATA_T9/Shelves" "$MOCK_APP_DATA_T9/Casts" "$MOCK_APP_DATA_T9/Config" \
         "$MOCK_COMPAT_T9" \
         "$MOCK_PFX_T9/pfx/drive_c/windows/system32" "$MOCK_PFX_T9/pfx/drive_c/windows/syswow64"
printf 'stem = mock\nexec = mock\nname = Mock Patron\nversion = 0.1.0.0\n' > "$MOCK_APP/Patrons/mock.patron/Contents/Resources/manifest.conf"
printf 'MOCK' > "$MOCK_APP/Patrons/mock.patron/Contents/MacOS/mock"
cp "$BS_ROOT/build/bs_shopkeep_runner" "$MOCK_APP_RT/bin/bs_shopkeep_runner"
cp "$BS_ROOT/build/bs_forge_ingress.so" "$MOCK_APP_RT/bin/bs_forge_ingress.so"
cp "$BS_ROOT/build/bs_display_seed" "$MOCK_APP_RT/bin/bs_display_seed"
cp "$BS_ROOT/build/arm64ec/vulkan-1.dll" "$MOCK_APP_RT/bin/arm64ec/vulkan-1.dll"
cp "$BS_ROOT/build/arm64ec/bs_forge_ingress.dll" "$MOCK_APP_RT/bin/arm64ec/bs_forge_ingress.dll"
printf 'DRVSO' > "$MOCK_APP_RT/bin/drv/aarch64-unix/wineblacksmith.so"
printf 'DRV64' > "$MOCK_APP_RT/bin/drv/aarch64-windows/wineblacksmith.drv"
printf 'DRV32' > "$MOCK_APP_RT/bin/drv/i386-windows/wineblacksmith.drv"
cp -R "$BS_ROOT/shopkeep/runner/shelves/." "$MOCK_APP_DATA_T9/Shelves/"
cp "$RUN_SH" "$MOCK_COMPAT_T9/run"
chmod +x "$MOCK_COMPAT_T9/run" "$MOCK_APP_RT/bin/bs_shopkeep_runner"
printf '%s\n' "$MOCK_APP_RT" > "$MOCK_COMPAT_T9/app-root"
printf 'WINE REGISTRY Version 2\n[Software\\\\Wine\\\\Drivers] 1700000000\n"Graphics"="mac"\n' > "$MOCK_PFX_T9/pfx/user.reg"
printf 'WINE REGISTRY Version 2\n' > "$MOCK_PFX_T9/pfx/system.reg"

MOCK_WINE_T9="$TMP_DIR/mock_wine_t9.sh"
cat > "$MOCK_WINE_T9" <<'MWT9'
#!/bin/sh
set -eu
SYS32="$WINEPREFIX/drive_c/windows/system32"
{
    echo "VK_LINK=$(readlink "$SYS32/vulkan-1.dll" || echo NONE)"
    echo "DRV_LINK=$(readlink "$SYS32/wineblacksmith.drv" || echo NONE)"
    echo "PATRONS_DIR=${BLACKSMITH_PATRONS_DIR:-}"
    echo "GAME_NAME=${BLACKSMITH_GAME_NAME:-}"
} > "$MOCK_T9_OUT"
MWT9
chmod +x "$MOCK_WINE_T9"

# T9a: Empty App Data Root Patrons/ must stay pinned to App Data Root (never leak MockBlacksmith.app/Contents/Resources/Patrons)
env -u BLACKSMITH_PATRONS_DIR -u BLACKSMITH_GAME_NAME -u STEAM_COMPAT_INSTALL_PATH \
    BLACKSMITH_APP_DATA_DIR="$MOCK_APP_DATA_T9" \
    STEAM_COMPAT_DATA_PATH="$MOCK_PFX_T9" \
    STEAM_COMPAT_CLIENT_INSTALL_PATH="$TMP_DIR" \
    BLACKSMITH_WINE_LOADER="$MOCK_WINE_T9" \
    MOCK_T9_OUT="$TMP_DIR/t9.txt" \
    "$MOCK_COMPAT_T9/run" --direct-wine --no-app-bundle waitforexitandrun "$MOCK_NODLSS_DIR/q2rtx_mock.exe"
grep -q "VK_LINK=.*MockBlacksmith.app/Contents/Resources/runtime/bin/arm64ec/vulkan-1.dll" "$TMP_DIR/t9.txt" || { echo "[FAIL] T9: vulkan-1.dll not resolved from app-root ($(cat "$TMP_DIR/t9.txt"))"; fails=$((fails + 1)); }
grep -q "DRV_LINK=.*MockBlacksmith.app/Contents/Resources/runtime/bin/drv/aarch64-windows/wineblacksmith.drv" "$TMP_DIR/t9.txt" || { echo "[FAIL] T9: wineblacksmith.drv not resolved from app-root"; fails=$((fails + 1)); }
grep -q "PATRONS_DIR=.*mock_app_data_t9/Patrons$" "$TMP_DIR/t9.txt" || { echo "[FAIL] T9: empty App Data Root did not stay pinned to App Data Root ($(cat "$TMP_DIR/t9.txt"))"; fails=$((fails + 1)); }
! grep -q "MockBlacksmith.app/Contents/Resources/Patrons" "$TMP_DIR/t9.txt" || { echo "[FAIL] T9: leaked MockBlacksmith.app/Contents/Resources/Patrons ($(cat "$TMP_DIR/t9.txt"))"; fails=$((fails + 1)); }
grep -qx "GAME_NAME=q2rtx_mock" "$TMP_DIR/t9.txt" || { echo "[FAIL] T9: direct Wine BLACKSMITH_GAME_NAME fallback failed ($(cat "$TMP_DIR/t9.txt"))"; fails=$((fails + 1)); }
[ ! -e "$MOCK_PFX_T9/pfx/drive_c/windows/system32/vulkan-1.dll" ] || { echo "[FAIL] T9: vulkan-1.dll leaked"; fails=$((fails + 1)); }

# T9b: Populating App Data Root Patrons/ resolves strictly to BLACKSMITH_APP_DATA_DIR/Patrons
# (sibling <AppParent>/Patrons must not shadow App Data Root) & STEAM_COMPAT_INSTALL_PATH overrides GAME_NAME
mkdir -p "$TMP_DIR/Patrons"
cp -R "$MOCK_APP/Patrons/mock.patron" "$TMP_DIR/Patrons/"
cp -R "$MOCK_APP/Patrons/mock.patron" "$MOCK_APP_DATA_T9/Patrons/"
env -u BLACKSMITH_PATRONS_DIR -u BLACKSMITH_GAME_NAME \
    BLACKSMITH_APP_DATA_DIR="$MOCK_APP_DATA_T9" \
    STEAM_COMPAT_DATA_PATH="$MOCK_PFX_T9" \
    STEAM_COMPAT_INSTALL_PATH="$TMP_DIR/common/DOOM Eternal/" \
    BLACKSMITH_WINE_LOADER="$MOCK_WINE_T9" \
    MOCK_T9_OUT="$TMP_DIR/t9b.txt" \
    "$MOCK_COMPAT_T9/run" --direct-wine --no-app-bundle waitforexitandrun "$MOCK_NODLSS_DIR/q2rtx_mock.exe"
grep -q "PATRONS_DIR=.*mock_app_data_t9/Patrons$" "$TMP_DIR/t9b.txt" || { echo "[FAIL] T9b: BLACKSMITH_PATRONS_DIR did not resolve strictly to App Data Root ($(cat "$TMP_DIR/t9b.txt"))"; fails=$((fails + 1)); }
grep -qx "GAME_NAME=DOOM Eternal" "$TMP_DIR/t9b.txt" || { echo "[FAIL] T9b: STEAM_COMPAT_INSTALL_PATH BLACKSMITH_GAME_NAME failed ($(cat "$TMP_DIR/t9b.txt"))"; fails=$((fails + 1)); }
rm -rf "$TMP_DIR/Patrons"
[ "$fails" -eq "$t9_fails_before" ] && echo "[PASS] T9: App-backed app-root strict App Data Root isolation, BLACKSMITH_GAME_NAME & restore verified"

echo "=== T10: 32-bit x86 WoW64 syswow64 staging, 64 MiB UMA default, fail-closed dxvk/x32 gating & restore ==="
t10_fails_before=$fails
MOCK_PFX_T10="$TMP_DIR/mock_pfx_t10"
mkdir -p "$MOCK_PFX_T10/pfx/drive_c/windows/system32" "$MOCK_PFX_T10/pfx/drive_c/windows/syswow64"
printf "STOCK_VK64_T10" > "$MOCK_PFX_T10/pfx/drive_c/windows/system32/vulkan-1.dll"
printf "STOCK_VK32_T10" > "$MOCK_PFX_T10/pfx/drive_c/windows/syswow64/vulkan-1.dll"
printf "STOCK_D3D9_32"  > "$MOCK_PFX_T10/pfx/drive_c/windows/syswow64/d3d9.dll"
printf 'WINE REGISTRY Version 2\n[Software\\\\Wine\\\\Drivers] 1700000000\n"Graphics"="mac"\n' > "$MOCK_PFX_T10/pfx/user.reg"
printf 'WINE REGISTRY Version 2\n' > "$MOCK_PFX_T10/pfx/system.reg"

MOCK_PATRONS_T10="$TMP_DIR/mock_patrons_t10"
MOCK_DXVK_P="$MOCK_PATRONS_T10/dxvk.patron"
mkdir -p "$MOCK_DXVK_P/Contents/MacOS" "$MOCK_DXVK_P/Contents/Resources/wine/x64" "$MOCK_DXVK_P/Contents/Resources/wine/i386"
printf 'MOCK_DXVK' > "$MOCK_DXVK_P/Contents/MacOS/dxvk"
cat > "$MOCK_DXVK_P/Contents/Resources/manifest.conf" <<'DXVKMF'
schema = 1
stem = dxvk
exec = dxvk
provides = driver.d3d9, driver.d3d10, driver.d3d11
requires = driver.vk
wine_requires_staged = vulkan-1.dll
wine_override = native
wine_cap_dll = driver.d3d9 : d3d8.dll, d3d9.dll
wine_cap_dll = driver.d3d10 : d3d10core.dll, d3d10.dll, d3d10_1.dll
wine_cap_dll = driver.d3d11 : d3d11.dll
wine_aux_dll = dxgi.dll : driver.d3d10, driver.d3d11, driver.d3d12
DXVKMF
for _sub in x64 i386; do
    for _d in d3d8.dll d3d9.dll d3d10core.dll d3d11.dll dxgi.dll; do
        printf 'MOCK_DXVK_%s_%s' "$_sub" "$_d" > "$MOCK_DXVK_P/Contents/Resources/wine/$_sub/$_d"
    done
done

MOCK_WINE_T10="$TMP_DIR/mock_wine_t10.sh"
cat > "$MOCK_WINE_T10" <<'MWT10'
#!/bin/sh
set -eu
SYS32="$WINEPREFIX/drive_c/windows/system32"
WOW64="$WINEPREFIX/drive_c/windows/syswow64"
{
    echo "VK64_LINK=$(readlink "$SYS32/vulkan-1.dll" || echo NONE)"
    echo "ING64_LINK=$(readlink "$SYS32/bs_forge_ingress.dll" || echo NONE)"
    echo "VK32_LINK=$(readlink "$WOW64/vulkan-1.dll" || echo NONE)"
    echo "ING32_LINK=$(readlink "$WOW64/bs_forge_ingress.dll" || echo NONE)"
    echo "D3D9_32_LINK=$(readlink "$WOW64/d3d9.dll" || echo NONE)"
    echo "UMA_MB=${MTLF_INPROC_UMA_MB:-}"
} > "$MOCK_T10_OUT"
MWT10
chmod +x "$MOCK_WINE_T10"

env -u BLACKSMITH_UMA_MB -u BLACKSMITH_NO_DXVK \
    BLACKSMITH_PATRONS_DIR="$MOCK_PATRONS_T10" \
    STEAM_COMPAT_DATA_PATH="$MOCK_PFX_T10" \
    BLACKSMITH_WINE_LOADER="$MOCK_WINE_T10" \
    MOCK_T10_OUT="$TMP_DIR/t10a.txt" \
    "$RUN_SH" --direct-wine --no-app-bundle waitforexitandrun "$X86_PE"
grep -q "VK64_LINK=.*arm64ec/vulkan-1.dll" "$TMP_DIR/t10a.txt" || { echo "[FAIL] T10a: 64-bit vulkan-1.dll not staged"; fails=$((fails + 1)); }
grep -q "VK32_LINK=.*i386/vulkan-1.dll" "$TMP_DIR/t10a.txt" || { echo "[FAIL] T10a: 32-bit i386/vulkan-1.dll not staged"; fails=$((fails + 1)); }
grep -q "ING32_LINK=.*i386/bs_forge_ingress.dll" "$TMP_DIR/t10a.txt" || { echo "[FAIL] T10a: 32-bit bs_forge_ingress.dll not staged"; fails=$((fails + 1)); }
grep -q "D3D9_32_LINK=.*dxvk.patron/Contents/Resources/wine/i386/d3d9.dll" "$TMP_DIR/t10a.txt" || { echo "[FAIL] T10a: 32-bit dxvk.patron i386/d3d9.dll not staged ($(cat "$TMP_DIR/t10a.txt"))"; fails=$((fails + 1)); }
grep -qx "UMA_MB=64" "$TMP_DIR/t10a.txt" || { echo "[FAIL] T10a: expected UMA_MB=64 for x86 ($(cat "$TMP_DIR/t10a.txt"))"; fails=$((fails + 1)); }
[ "$(cat "$MOCK_PFX_T10/pfx/drive_c/windows/system32/vulkan-1.dll")" = "STOCK_VK64_T10" ] || { echo "[FAIL] T10a: stock system32/vulkan-1.dll not restored"; fails=$((fails + 1)); }
[ "$(cat "$MOCK_PFX_T10/pfx/drive_c/windows/syswow64/vulkan-1.dll")" = "STOCK_VK32_T10" ] || { echo "[FAIL] T10a: stock syswow64/vulkan-1.dll not restored"; fails=$((fails + 1)); }
[ "$(cat "$MOCK_PFX_T10/pfx/drive_c/windows/syswow64/d3d9.dll")" = "STOCK_D3D9_32" ] || { echo "[FAIL] T10a: stock syswow64/d3d9.dll not restored"; fails=$((fails + 1)); }

# T10b: Fail-closed dxvk.patron i386 gating when i386/vulkan-1.dll is absent
MOCK_NO32="$TMP_DIR/mock_no32_compat"
mkdir -p "$MOCK_NO32/bin/arm64ec" "$MOCK_NO32/Shelves"
cp "$RUN_SH" "$MOCK_NO32/run"
cp "$BS_ROOT/build/bs_shopkeep_runner" "$MOCK_NO32/bin/bs_shopkeep_runner"
cp "$BS_ROOT/build/bs_forge_ingress.so" "$MOCK_NO32/bin/"
cp "$BS_ROOT/build/arm64ec/vulkan-1.dll" "$MOCK_NO32/bin/arm64ec/"
cp "$BS_ROOT/build/arm64ec/bs_forge_ingress.dll" "$MOCK_NO32/bin/arm64ec/"
cp -R "$BS_ROOT/shopkeep/runner/shelves/." "$MOCK_NO32/Shelves/"
chmod +x "$MOCK_NO32/run" "$MOCK_NO32/bin/bs_shopkeep_runner"
env -u BLACKSMITH_UMA_MB -u BLACKSMITH_NO_DXVK \
    BLACKSMITH_PATRONS_DIR="$MOCK_PATRONS_T10" \
    STEAM_COMPAT_DATA_PATH="$MOCK_PFX_T10" \
    BLACKSMITH_WINE_LOADER="$MOCK_WINE_T10" \
    MOCK_T10_OUT="$TMP_DIR/t10b.txt" \
    "$MOCK_NO32/run" --direct-wine --no-app-bundle waitforexitandrun "$X86_PE"
grep -qx "VK32_LINK=NONE" "$TMP_DIR/t10b.txt" || { echo "[FAIL] T10b: unexpected syswow64/vulkan-1.dll link"; fails=$((fails + 1)); }
grep -qx "D3D9_32_LINK=NONE" "$TMP_DIR/t10b.txt" || { echo "[FAIL] T10b: dxvk.patron i386/d3d9.dll leaked without i386/vulkan-1.dll!"; fails=$((fails + 1)); }
[ "$fails" -eq "$t10_fails_before" ] && echo "[PASS] T10: 32-bit x86 WoW64 staging, 64 MiB UMA default, fail-closed dxvk.patron i386 gating & restore verified"

echo "BS_STEAM_TOOL_SUMMARY: fails=$fails"
exit "$fails"
